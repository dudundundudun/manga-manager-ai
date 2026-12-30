#include "core/analysis_queue.hpp"
#include "core/ai_cluster.hpp"
#include "core/authors.hpp"
#include "core/visual_similarity.hpp"

#include <QDateTime>
#include <QElapsedTimer>
#include <QThread>

namespace mma::core {
namespace {
const QString queueKey = "analysis.v1";
const QString progressKey = "analysis.progress";
const QString requestKey = "analysis.last_request";
QString resultKey(const JsonObject& row) {
    return "analysis.item." + identifier({row.value(u"uid"),row.value(u"digest")});
}

bool onlineAllowed(Store& store) {
    return !store.getOr("config", {}).asObject().value(u"offline_only").toBool() &&
        isExternalNetworkAllowed(store.getOr("ai_assistant", {}).asObject());
}
struct Pause : diag::CancelledError {};

void addFingerprint(JsonObject& row, const Item& item, const VisionCheck& check) {
    const auto data = computeItemVisualSignature(item, 4, true, check);
    JsonArray prints;
    for (const auto& p : data.internalPages)
        prints.emplace_back(JsonArray{p.pageIndex, quint64(p.fp.dhash), quint64(p.fp.phash)});
    row.insert("pages",std::move(prints));
    row.insert("cover",JsonArray{quint64(data.cover.dhash), quint64(data.cover.phash)});
    row.insert("color",data.quality.colorLabel());
}

void lookup(JsonObject& row, const Item& item, const AnalysisOptions& options,
            const HttpTransport& network, const VisionCheck& check) {
    const auto query = cleanLookupQuery(item);
    if (query.isEmpty()) return;
    for (int site = 0; site < 2; ++site) {
        if (!(site == 0 ? options.dlsite : options.ehentai)) continue;
        const auto hits = site == 0 ? searchDlsite(query, 5, check, network) : searchEHentai(query, 5, check, network);
        for (const auto& hit : hits) {
            const auto score = defaultVerifyOnlineCandidate(item, hit);
            if (!score.accepted || score.uncertain) continue;
            row.insert("catalog",hit.source + " · " + hit.title + " · " + hit.author + " " + hit.url);
            if (!hit.author.isEmpty() || !hit.artist.isEmpty()) {
                row.insert("resolved",true);
                return;
            }
        }
    }
}
}  // namespace

AnalysisReport analysisStatus(Store& store) {
    const auto job = store.getOr(queueKey, {}).asObject();
    const auto cursor = store.getOr(progressKey, {}).asObject();
    const auto entries = job.value(u"items").asArray();
    AnalysisReport report{cursor.value(u"state").toString(),int(cursor.value(u"done").toInt64()),int(entries.size())*3,{}};
    for (const auto& entry : entries) {
        const auto& row = entry.asObject();
        const auto result = store.getOr(resultKey(row), {}).asObject();
        QStringList line{row.value(u"title").toString()};
        if (job.value(u"id") == result.value(u"id")) {
            for (const auto key : {u"color",u"catalog",u"vision",u"skip"}) {
                const auto part = result.value(key).toString();
                if (!part.isEmpty()) line << part;
            }
        }
        report.lines << line.join("  ·  ");
    }
    if (!cursor.value(u"error").toString().isEmpty()) report.lines.prepend(cursor.value(u"error").toString());
    return report;
}

AnalysisReport runAnalysis(Store& store, const std::vector<Item>& selected, const AnalysisOptions& options,
                           bool resume, const std::function<bool()>& paused, const VisionCheck& check,
                           const std::function<void(int,int,const QString&)>& progress, const VisionAsk& mock) {
    auto job = store.getOr(queueKey, {}).asObject();
    if (!resume) {
        JsonArray entries;
        for (const auto& item : selected) {
            if (!item.offline && !item.pages.empty())
                entries.emplace_back(JsonObject{{"uid",item.uid},{"digest",item.digest},{"title",item.title}});
        }
        const bool online = onlineAllowed(store);
        job = {{"id",diag::newId()},{"items",std::move(entries)},{"dlsite",options.dlsite && online},
               {"ehentai",options.ehentai && online},{"profile",options.profile}};
        store.set(queueKey,job);
    }
    const auto entries = job.value(u"items").asArray();
    if (entries.empty()) throw diag::AppError("Нет доступных изданий для анализа.");
    const auto cursor = store.getOr(progressKey, {}).asObject();
    int done = resume && cursor.value(u"id") == job.value(u"id") ? int(cursor.value(u"done").toInt64()) : 0;
    const int count = int(entries.size());
    const auto save = [&](const QString& state, const QString& error = {}) {
        store.set(progressKey, JsonObject{{"id",job.value(u"id")},{"state",state},{"done",done},{"error",error}});
    };
    const VisionCheck stop = [&] {
        if (check) check();
        if (paused && paused()) throw Pause();
    };
    // Throttle the transport itself, including retries and detail requests.
    QElapsedTimer lastReqTimer;
    bool hasReqTimer = false;
    const HttpTransport transport = [&](const HttpRequest& request, const OnlineCancelCheck&) {
        const auto last = store.getOr(requestKey, 0).toInt64();
        while (true) {
            stop();
            const auto wallWait = last + 1000 - QDateTime::currentMSecsSinceEpoch();
            const auto monoWait = hasReqTimer ? 1000 - lastReqTimer.elapsed() : qint64{0};
            const auto wait = qMax(wallWait > 1000 ? qint64{0} : wallWait, monoWait);
            if (wait <= 0) break;
            QThread::msleep(unsigned(qMin<qint64>(wait, 30)));
        }
        if (!onlineAllowed(store)) throw Pause();
        store.set(requestKey, QDateTime::currentMSecsSinceEpoch());
        struct RateStamp {
            Store& db;
            QElapsedTimer& timer;
            bool& active;
            ~RateStamp() {
                timer.restart();
                active = true;
                try {
                    db.set(requestKey, QDateTime::currentMSecsSinceEpoch());
                } catch (...) {
                }
            }
        } stamp{store, lastReqTimer, hasReqTimer};
        return httpExecuteRaw(request, stop);
    };
    const AnalysisOptions prefs{job.value(u"dlsite").toBool(),job.value(u"ehentai").toBool(),job.value(u"profile").toString()};
    std::unique_ptr<VisionSession> session;
    const VisionAsk ask = [&](const QImage& image,const QString& prompt,const VisionCheck& cancel) {
        if (mock) return mock(image,prompt,cancel);
        if (!session) session = std::make_unique<VisionSession>(visionPair(selectLocalModel(prefs.profile)),cancel);
        return session->ask(image,prompt,cancel);
    };
    QMap<QString,Item> books;
    for (const auto& item : applyEffectiveItems(store.items(),store.decisions())) books.insert(item.uid,item);
    save("running");
    try {
        while (done < 3*count) {
            stop();
            const auto& entry = entries.at(std::size_t(done % count)).asObject();
            const auto key = resultKey(entry);
            const int stage = done/count;
            const auto item = books.value(entry.value(u"uid").toString());
            auto row = stage ? store.getOr(key,{}).asObject() : JsonObject{{"id",job.value(u"id")}};
            if (item.uid.isEmpty() || item.offline || item.digest != entry.value(u"digest").toString()) {
                row.insert("skip","Глава изменилась или недоступна");
            } else if (stage == 0) {
                addFingerprint(row,item,stop);
            } else if (stage == 1 && onlineAllowed(store)) {
                lookup(row,item,prefs,transport,stop);
            } else if (stage == 2 && !prefs.profile.isEmpty() && !row.value(u"resolved").toBool() &&
                       (item.author.isEmpty() || item.title.isEmpty() || !item.conflicts.isEmpty())) {
                const auto hint = readCover(item,ask,false,false,stop);
                QStringList parts;
                for (const auto& s : {hint.titleJp, hint.circle, hint.author}) {
                    if (!s.isEmpty()) parts << s;
                }
                if (!parts.isEmpty()) row.insert("vision", parts.join(" · "));
            }
            store.set(key,row);
            ++done;
            save("running");
            if (progress) progress(done,3*count,stage == 0 ? "Отпечатки и цветность" : stage == 1 ? "Каталоги" : "Локальное зрение");
        }
        save("done");
    } catch (const Pause&) { save("paused"); }
      catch (const diag::CancelledError&) { save("cancelled"); }
      catch (const OnlineError& e) { save("vpn",QString::fromUtf8(e.what())); }
      catch (const std::exception& e) { save("error",QString::fromUtf8(e.what())); }
    return analysisStatus(store);
}
}  // namespace mma::core
