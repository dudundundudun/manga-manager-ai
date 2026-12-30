#include "core/harvester_events.hpp"
#include "core/diagnostics.hpp"
#include "core/win_paths.hpp"

#include <QFile>
#include <QRegularExpression>
#include <QTemporaryFile>

namespace mma::core {
namespace {
void demand(bool valid, const char* why) {
    if (!valid) throw diag::AppError(why);
}

DownloadEvent decode(const WinDirEntry& entry, const QStringList& roots) {
    QFile file(entry.fullPath);
    demand(entry.isRegularFile() && !entry.isLink() && entry.size <= 16384 &&
           lstatWin(entry.fullPath).linkCount == 1 && file.open(QIODevice::ReadOnly), "Недопустимый файл запроса");
    const auto bytes = file.read(16385);
    const auto obj = parseJson(bytes);
    demand(bytes.size() <= 16384 && obj && obj->isObject(), "Неверный JSON");
    const auto& data = obj->asObject();
    const auto version = data.value(u"version");
    demand(version.isInteger() && version.toInt64() == 1, "Неизвестная версия запроса");
    DownloadEvent event;
    event.id = data.value(u"event_id").toString();
    static const QRegularExpression token(QStringLiteral("\\A[a-z0-9][a-z0-9_-]{0,63}\\z"));
    static const QRegularExpression device(QStringLiteral("\\A(?:con|prn|aux|nul|com\\d|lpt\\d)\\z"));
    demand(token.match(event.id).hasMatch() && !device.match(event.id).hasMatch(), "Неверный event_id");
    const auto provider = data.value(u"provider").toString();
    const auto publication = data.value(u"publication_id").toString();
    static const QRegularExpression gid(QStringLiteral("\\A[1-9]\\d{0,18}\\z"));
    static const QRegularExpression uuid(QStringLiteral("\\A[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}\\z"),
                                         QRegularExpression::CaseInsensitiveOption);
    if (provider == "gallery" && gid.match(publication).hasMatch()) event.publication = "gid:" + publication;
    else if (provider == "mangadex" && uuid.match(publication).hasMatch()) event.publication = "md:" + publication.toLower();
    else throw diag::AppError("Неизвестный провайдер или ID публикации");
    event.fingerprint = identifier({data});
    const auto type = data.value(u"type").toString();
    if (type == "exists") return event;
    demand(type == "completed", "Неизвестное событие");
    const auto count = data.value(u"expected_pages");
    demand(count.isInteger() && count.toInt64() > 0 && count.toInt64() <= 20000, "Неверное число страниц");
    event.pages = int(count.toInt64());
    const auto root = data.value(u"root").toString();
    QString allowed;
    for (const auto& r : roots) if (winPathsEqual(root, r)) allowed = r;
    demand(isAbsoluteWinPath(root) && !allowed.isEmpty(), "Не разрешена папка загрузок");
    const auto relative = data.value(u"path").toString();
    static const QRegularExpression bad(QStringLiteral("[\\\\:*?\"<>|\\x00-\\x1F]"));
    demand(!bad.match(relative).hasMatch(), "Ожидался относительный путь с разделителем /");
    auto path = realDir(allowed);
    for (const auto& part : relative.split('/')) {
        demand(!part.isEmpty() && !part.startsWith('.') && !part.endsWith('.') && !part.endsWith(' ') &&
               !device.match(part.section('.', 0, 0).toLower()).hasMatch(), "Небезопасный путь");
        path = winJoinPath(path, part);
        const auto stat = lstatWin(path);
        demand(!stat.isLink() && (stat.isDir() || (stat.isRegularFile() && stat.linkCount == 1)), "Ссылка в пути");
    }
    demand(isRelativeTo(path, allowed) && !winPathsEqual(path, allowed), "Выход из папки загрузок");
    event.pathKey = winPathKey(path);
    return event;
}
QString receiptKey(const DownloadEvent& event) { return "harvester.v1." + event.id; }
}  // namespace

DownloadInbox DownloadInbox::read(Store& store, const QStringList& roots, DownloadReport& report,
                                  const std::function<void()>& check) {
    DownloadInbox inbox;
    if (roots.isEmpty()) return inbox;
    const auto chosen = store.getOr(QStringLiteral("harvester_inbox"), {}).toString();
    if (chosen.isEmpty()) return inbox;
    try {
        const auto folder = realDir(chosen);
        const auto cfg = store.getOr(QStringLiteral("config"), JsonObject{}).asObject();
        const auto reserved = roots + toStringList(cfg.value(u"sources")) +
                              QStringList{winParentPath(store.path()), cfg.value(u"target").toString()};
        for (const auto& r : reserved)
            demand(r.isEmpty() || (!isRelativeTo(folder, r) && !isRelativeTo(r, folder)), "Для сигналов нужна отдельная папка");
        inbox.folder = folder;
        QMap<QString, DownloadEvent> unique;
        for (const auto& entry : enumerateDirectory(folder)) {
            if (check) check();
            if (!entry.name.endsWith(".request.json")) continue;
            try {
                auto event = decode(entry, roots);
                const auto saved = store.getOr(receiptKey(event), JsonObject{}).asObject();
                demand(saved.empty() || saved.value(u"fingerprint").toString() == event.fingerprint,
                       "Этот event_id уже занят другим запросом");
                if (unique.contains(event.id)) {
                    auto& old = unique[event.id];
                    if (old.fingerprint != event.fingerprint) {
                        old.fingerprint.clear();
                        throw diag::AppError("Повтор event_id с изменёнными полями");
                    }
                } else unique.insert(event.id, event);
            } catch (const diag::AppError& e) {
                report.review.append(entry.name + " — " + QString::fromUtf8(e.what()));
            }
        }
        for (const auto& event : unique) {
            if (event.fingerprint.isEmpty()) continue;
            if (event.pages) {
                if (inbox.completed.contains(event.pathKey)) {
                    report.review.append(event.id + " — для этого пути уже есть сигнал");
                    continue;
                }
                inbox.completed.insert(event.pathKey, event);
            } else inbox.queries.append(event);
        }
    } catch (const diag::AppError& e) {
        report.review.append(chosen + " — " + QString::fromUtf8(e.what()));
    }
    return inbox;
}

void DownloadInbox::reply(Store& store, const DownloadEvent& event, bool downloaded, const QString& signature) const {
    const auto key = receiptKey(event);
    auto receipt = store.getOr(key, JsonObject{}).asObject();
    if (receipt.empty()) {
        receipt = JsonObject{{"fingerprint", event.fingerprint}, {"signature", signature}, {"downloaded", downloaded}};
        store.set(key, receipt);
    }
    const auto dir = realDir(folder);
    const auto path = winJoinPath(dir, event.id + ".reply.json");
    if (tryLstatWin(path)) return;  // Never replace a foreign file, link or previous reply.
    QTemporaryFile temp(winJoinPath(dir, ".reply-XXXXXX"));
    const auto bytes = dumpJsonUtf8(JsonObject{{"version", 1}, {"event_id", event.id},
                                              {"downloaded", receipt.value(u"downloaded")}});
    demand(temp.open() && temp.write(bytes) == bytes.size() && temp.flush(), "Не удалось записать ответ");
    temp.close();
    demand(temp.rename(path), "Не удалось сохранить ответ");
    temp.setAutoRemove(false);
}
}  // namespace mma::core
