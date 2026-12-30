#include "core/order_verify.hpp"

#include "core/parser.hpp"
#include "core/search.hpp"
#include "core/win_paths.hpp"

#include <QDate>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QThread>

#include <algorithm>
#include <array>
#include <cmath>
#include <tuple>

namespace mma::core {

namespace {

const QRegularExpression& hasJpRe() {
    static const QRegularExpression re(QStringLiteral("[\\x{3040}-\\x{30ff}\\x{4e00}-\\x{9fff}]"));
    return re;
}

const QRegularExpression& comiketRe() {
    static const QRegularExpression re(
        QStringLiteral("(?:^|[\\s(\\[\\x{3010}\\x{ff08}])C(\\d{2,3})(?=[\\s)\\]\\x{3011}\\x{ff09}]|$)"),
        QRegularExpression::CaseInsensitiveOption);
    return re;
}

const QRegularExpression& comitiaRe() {
    static const QRegularExpression re(
        QStringLiteral("\\bCOMITIA\\s*(\\d{2,3})\\b"),
        QRegularExpression::CaseInsensitiveOption);
    return re;
}

const QRegularExpression& comic1Re() {
    static const QRegularExpression re(
        QStringLiteral("\\bCOMIC1\\s*[\\x{2606}\\x{2605}]?\\s*(\\d{1,2})\\b"),
        QRegularExpression::CaseInsensitiveOption);
    return re;
}

const QRegularExpression& explicitDateRe() {
    static const QRegularExpression re(
        QStringLiteral("\\b(20\\d{2})[-./](\\d{1,2})(?:[-./](\\d{1,2}))?\\b"));
    return re;
}

const QRegularExpression& yearTagRe() {
    static const QRegularExpression re(
        QStringLiteral("[\\[(\\x{ff08}](20\\d{2}|199\\d)[\\])\\x{ff09}]"));
    return re;
}

const QRegularExpression& compilationRe() {
    static const QRegularExpression re(
        QStringLiteral("(?:soushuuhen|soshuhen|\\x{7dcf}\\x{96c6}\\x{7de8}|compilation|omnibus|complete\\s+collection|all[\\s-]*in[\\s-]*one)"),
        QRegularExpression::CaseInsensitiveOption);
    return re;
}

const QRegularExpression& extraRe() {
    static const QRegularExpression re(
        QStringLiteral("(?:\\bomake\\b|\\bextra\\b|\\bbangai\\b|\\bgaiden\\b|\\bspin[\\s-]*off\\b|\\x{756a}\\x{5916}\\x{7de8}|\\x{304a}\\x{307e}\\x{3051}|\\x{5916}\\x{4f1d})"),
        QRegularExpression::CaseInsensitiveOption);
    return re;
}

const QRegularExpression& zenpenRe() {
    static const QRegularExpression re(
        QStringLiteral("(?:\\bzenpen\\b|\\x{524d}\\x{7de8}|\\bpart\\s*1\\b|\\bvol\\.?\\s*1\\b)"),
        QRegularExpression::CaseInsensitiveOption);
    return re;
}

const QRegularExpression& chuhenRe() {
    static const QRegularExpression re(
        QStringLiteral("(?:\\bchu+hen\\b|\\x{4e2d}\\x{7de8}|\\bpart\\s*2\\b|\\bvol\\.?\\s*2\\b)"),
        QRegularExpression::CaseInsensitiveOption);
    return re;
}

const QRegularExpression& kouhenRe() {
    static const QRegularExpression re(
        QStringLiteral("(?:\\bkouhen\\b|\\bkohen\\b|\\x{5f8c}\\x{7de8}|\\bpart\\s*3\\b|\\bvol\\.?\\s*3\\b)"),
        QRegularExpression::CaseInsensitiveOption);
    return re;
}

const QRegularExpression& trailingNumRe() {
    static const QRegularExpression re(QStringLiteral("(?:^|[\\s#~:-])(\\d{1,3}(?:\\.\\d)?)(?:\\s|$)"));
    return re;
}

const QRegularExpression& rjFullRe() {
    static const QRegularExpression re(
        QStringLiteral("^(?:RJ|VJ|BJ)\\d{5,9}$"),
        QRegularExpression::CaseInsensitiveOption);
    return re;
}

struct ComitiaAnchor {
    int num;
    int year;
    int month;
};

constexpr std::array<ComitiaAnchor, 18> kComitiaAnchors{{
    {90, 2009, 11},  {95, 2011, 2},   {100, 2012, 5},  {104, 2013, 5},
    {108, 2014, 5},  {112, 2015, 5},  {116, 2016, 5},  {120, 2017, 5},
    {124, 2018, 5},  {128, 2019, 5},  {131, 2020, 2},  {134, 2020, 11},
    {138, 2021, 11}, {142, 2022, 11}, {146, 2023, 11}, {150, 2024, 11},
    {154, 2025, 11}, {158, 2026, 11},
}};

std::optional<std::tuple<int, int, int>> parseDateTuple(const QString& d) {
    if (d.trimmed().isEmpty()) {
        return std::nullopt;
    }
    static const QRegularExpression re(QStringLiteral("^(\\d{4})(?:-(\\d{1,2})(?:-(\\d{1,2}))?)?"));
    const auto m = re.match(d.trimmed());
    if (!m.hasMatch()) {
        return std::nullopt;
    }
    const int y = m.captured(1).toInt();
    const int mo = m.captured(2).isEmpty() ? 6 : m.captured(2).toInt();
    const int dy = m.captured(3).isEmpty() ? 15 : m.captured(3).toInt();
    if (mo < 1 || mo > 12 || dy < 1 || dy > 31) {
        return std::nullopt;
    }
    return std::make_tuple(y, mo, dy);
}

std::optional<int> dateDiffDays(const QString& d1, const QString& d2) {
    const auto t1 = parseDateTuple(d1);
    const auto t2 = parseDateTuple(d2);
    if (!t1.has_value() || !t2.has_value()) {
        return std::nullopt;
    }
    const QDate dt1(std::get<0>(*t1), std::get<1>(*t1), std::get<2>(*t1));
    const QDate dt2(std::get<0>(*t2), std::get<1>(*t2), std::get<2>(*t2));
    if (!dt1.isValid() || !dt2.isValid()) {
        return std::nullopt;
    }
    return static_cast<int>(std::abs(dt1.daysTo(dt2)));
}

double tokenOverlap(const QString& a, const QString& b) {
    QSet<QString> ta;
    for (const QString& w : key(a).split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
        if (w.size() >= 2) ta.insert(w);
    }
    QSet<QString> tb;
    for (const QString& w : key(b).split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
        if (w.size() >= 2) tb.insert(w);
    }
    if (ta.isEmpty() || tb.isEmpty()) {
        return 0.0;
    }
    int inter = 0;
    for (const QString& w : ta) {
        if (tb.contains(w)) ++inter;
    }
    const int denom = std::max(1, static_cast<int>(std::min(ta.size(), tb.size())));
    return static_cast<double>(inter) / static_cast<double>(denom);
}

QString itemStemOrName(const Item& item) {
    const QString name = winFileName(item.path);
    if (!item.isArchive) {
        return name;
    }
    const QString stem = QFileInfo(name).completeBaseName();
    return stem.isEmpty() ? name : stem;
}

bool isCancelError(const OnlineError& exc) {
    const QString msg = QString::fromUtf8(exc.what()).toLower();
    return msg.contains(QStringLiteral("остановлен")) || msg.contains(QStringLiteral("отменен"));
}

bool isStoreSeriesSource(const QString& sid) {
    return sid == QLatin1String("dlsite_series") ||
           sid == QLatin1String("bookwalker_series") ||
           sid == QLatin1String("kobo_series");
}

QString extractJpLookupQuery(const Item& it, const ItemEvidence& ev, const QString& qBase) {
    if (!ev.titleJp.isEmpty()) {
        const QString clean = extractCleanJpTitle(ev.titleJp);
        if (clean.size() >= 2) return clean;
    }
    if (hasJpRe().match(qBase).hasMatch()) {
        return qBase;
    }
    for (const QString& v : it.parsed.variants) {
        if (hasJpRe().match(v).hasMatch()) {
            const QString clean = extractCleanJpTitle(v);
            if (clean.size() >= 2) return clean;
        }
    }
    return {};
}

}  // namespace

// ============================================================================
// Source metadata & ItemEvidence / OrderReport methods
// ============================================================================

SourceMetaInfo sourceMetaForId(const QString& sourceId) {
    // Tier 1: Japanese retail store official series listings (site release order + appearance date)
    if (sourceId == QLatin1String("dlsite_series")) {
        return {sourceId, QStringLiteral("DLsite (официальная серия)"), 380, true, true};
    }
    if (sourceId == QLatin1String("bookwalker_series")) {
        return {sourceId, QStringLiteral("BookWalker JP (официальная серия)"), 360, true, true};
    }
    if (sourceId == QLatin1String("kobo_series")) {
        return {sourceId, QStringLiteral("Rakuten Kobo JP (официальная серия)"), 350, true, true};
    }
    // Tier 2: Japanese retail store product pages (date the manga appeared on the Japanese store)
    if (sourceId == QLatin1String("dlsite")) {
        return {sourceId, QStringLiteral("DLsite (дата в магазине)"), 300, true, true};
    }
    if (sourceId == QLatin1String("bookwalker")) {
        return {sourceId, QStringLiteral("BookWalker JP (дата в магазине)"), 280, true, true};
    }
    if (sourceId == QLatin1String("kobo")) {
        return {sourceId, QStringLiteral("Rakuten Kobo JP (дата в магазине)"), 270, true, true};
    }
    if (sourceId == QLatin1String("melonbooks")) {
        return {sourceId, QStringLiteral("Melonbooks (дата в магазине)"), 260, true, true};
    }
    if (sourceId == QLatin1String("doujinlabo")) {
        return {sourceId, QStringLiteral("DoujinLabo / FANZA (дата в магазине)"), 250, true, true};
    }
    // Tier 3: Local print event tags & explicit sequel numbers
    if (sourceId == QLatin1String("events_titles")) {
        return {sourceId, QStringLiteral("События и номера (Comiket / части)"), 82, true, false};
    }
    // Tier 4: International manga encyclopedias
    if (sourceId == QLatin1String("anilist")) {
        return {sourceId, QStringLiteral("AniList (даты и связи)"), 70, true, false};
    }
    if (sourceId == QLatin1String("mangaupdates")) {
        return {sourceId, QStringLiteral("MangaUpdates"), 68, true, false};
    }
    // Tier 5: Fan/scanlation upload sites (lowest priority — never outvote a Japanese retail store)
    if (sourceId == QLatin1String("exhentai")) {
        return {sourceId, QStringLiteral("ExHentai (дата загрузки)"), 25, false, false};
    }
    if (sourceId == QLatin1String("ehentai")) {
        return {sourceId, QStringLiteral("E-Hentai (дата загрузки)"), 24, false, false};
    }
    if (sourceId == QLatin1String("chaika")) {
        return {sourceId, QStringLiteral("Chaika Archive (дата загрузки)"), 24, false, false};
    }
    return {sourceId, sourceId, 50, false, false};
}

QPair<QString, QString> ItemEvidence::bestJpStoreDate() const {
    static const QStringList kJpStoreOrder = {
        QStringLiteral("dlsite_series"), QStringLiteral("bookwalker_series"),
        QStringLiteral("kobo_series"),   QStringLiteral("dlsite"),
        QStringLiteral("bookwalker"),    QStringLiteral("kobo"),
        QStringLiteral("melonbooks"),    QStringLiteral("doujinlabo"),
    };
    for (const QString& sid : kJpStoreOrder) {
        const auto it = findings.constFind(sid);
        if (it != findings.constEnd() && !it->date.isEmpty()) {
            return {it->date, it->sourceLabel};
        }
    }
    return {};
}

bool ItemEvidence::hasJpStoreEvidence() const {
    for (auto it = findings.constBegin(); it != findings.constEnd(); ++it) {
        if (sourceMetaForId(it.key()).jpStore && (it->position > 0 || !it->date.isEmpty())) {
            return true;
        }
    }
    return false;
}

QPair<QString, QString> ItemEvidence::bestOfficialDate() const {
    const auto jp = bestJpStoreDate();
    if (!jp.first.isEmpty()) {
        return jp;
    }
    static const QStringList kOtherOfficialOrder = {
        QStringLiteral("events_titles"), QStringLiteral("anilist"),
        QStringLiteral("mangaupdates"),
    };
    for (const QString& sid : kOtherOfficialOrder) {
        const auto it = findings.constFind(sid);
        if (it != findings.constEnd() && !it->date.isEmpty()) {
            return {it->date, it->sourceLabel};
        }
    }
    return {};
}

QPair<QString, QString> ItemEvidence::bestAnyDate() const {
    const auto off = bestOfficialDate();
    if (!off.first.isEmpty()) {
        return off;
    }
    static const QStringList kUploadOrder = {
        QStringLiteral("exhentai"), QStringLiteral("ehentai"), QStringLiteral("chaika"),
    };
    for (const QString& sid : kUploadOrder) {
        const auto it = findings.constFind(sid);
        if (it != findings.constEnd() && !it->date.isEmpty()) {
            return {it->date, it->sourceLabel};
        }
    }
    return {};
}

std::vector<Item> OrderReport::orderedItems(const QString& sourceId) const {
    QHash<QString, const Item*> byUid;
    for (const Item& it : items) {
        byUid.insert(it.uid, &it);
    }
    if (sourceId.isEmpty() || sourceId == QLatin1String("consensus")) {
        std::vector<Item> out;
        out.reserve(recommendedUids.size());
        for (const QString& u : recommendedUids) {
            if (const Item* p = byUid.value(u, nullptr); p != nullptr) {
                out.push_back(*p);
            }
        }
        return out;
    }
    const SourceOrder* found = nullptr;
    for (const SourceOrder& so : sourceOrders) {
        if (so.sourceId == sourceId) {
            found = &so;
            break;
        }
    }
    if (found == nullptr) {
        return orderedItems(QStringLiteral("consensus"));
    }

    QSet<QString> seen;
    std::vector<Item> out;
    out.reserve(items.size());
    for (const QString& u : found->orderedUids) {
        if (!seen.contains(u)) {
            if (const Item* p = byUid.value(u, nullptr); p != nullptr) {
                seen.insert(u);
                out.push_back(*p);
            }
        }
    }
    for (const QString& u : recommendedUids) {
        if (!seen.contains(u)) {
            if (const Item* p = byUid.value(u, nullptr); p != nullptr) {
                seen.insert(u);
                out.push_back(*p);
            }
        }
    }
    return out;
}

QSet<QString> OrderReport::conflictUids() const {
    QSet<QString> bad;
    for (const OrderWarning& w : warnings) {
        if (w.severity == QLatin1String("conflict")) {
            for (const QString& u : w.uids) {
                bad.insert(u);
            }
        }
    }
    return bad;
}

JsonObject OrderReport::toAiPayload() const {
    QHash<QString, const Item*> byUid;
    for (const Item& it : items) {
        byUid.insert(it.uid, &it);
    }

    JsonArray chaptersArr;
    int idx = 1;
    for (const QString& uid : recommendedUids) {
        const Item* it = byUid.value(uid, nullptr);
        const auto evIt = evidence.constFind(uid);
        if (it == nullptr || evIt == evidence.constEnd()) {
            continue;
        }
        const ItemEvidence& ev = evIt.value();
        JsonObject siteData;
        for (auto fIt = ev.findings.constBegin(); fIt != ev.findings.constEnd(); ++fIt) {
            const SourceFinding& f = fIt.value();
            JsonObject entry;
            if (!f.date.isEmpty()) entry.insert(QStringLiteral("date"), JsonValue(f.date));
            if (f.position > 0) entry.insert(QStringLiteral("series_pos"), JsonValue(f.position));
            if (!f.series.isEmpty()) entry.insert(QStringLiteral("series"), JsonValue(f.series));
            if (!f.titleJp.isEmpty()) entry.insert(QStringLiteral("title_jp"), JsonValue(f.titleJp));
            if (!f.rjCode.isEmpty()) entry.insert(QStringLiteral("rj_code"), JsonValue(f.rjCode));
            if (!f.relations.isEmpty()) {
                JsonArray rels;
                for (int r = 0; r < std::min<int>(4, static_cast<int>(f.relations.size())); ++r) {
                    rels.push_back(JsonValue(f.relations[r]));
                }
                entry.insert(QStringLiteral("relations"), JsonValue(std::move(rels)));
            }
            if (!f.note.isEmpty()) entry.insert(QStringLiteral("note"), JsonValue(f.note));
            if (sourceMetaForId(f.sourceId).jpStore) {
                entry.insert(QStringLiteral("jp_store"), JsonValue(true));
            }
            if (!entry.empty()) {
                siteData.insert(f.sourceLabel, JsonValue(std::move(entry)));
            }
        }

        JsonObject chapObj;
        chapObj.insert(QStringLiteral("id"), JsonValue(idx++));
        chapObj.insert(QStringLiteral("uid"), JsonValue(uid));
        chapObj.insert(QStringLiteral("folder"), JsonValue(ev.folderName));
        chapObj.insert(QStringLiteral("title"), JsonValue(ev.title));
        chapObj.insert(QStringLiteral("title_jp"), JsonValue(ev.titleJp));
        chapObj.insert(QStringLiteral("author"), JsonValue(ev.author));
        chapObj.insert(QStringLiteral("lang"), JsonValue(ev.lang));
        chapObj.insert(QStringLiteral("pages"), JsonValue(ev.pages));
        chapObj.insert(QStringLiteral("event"), JsonValue(ev.eventLabel));
        chapObj.insert(QStringLiteral("is_compilation"), JsonValue(ev.isCompilation));
        chapObj.insert(QStringLiteral("is_extra"), JsonValue(ev.isExtra));
        chapObj.insert(QStringLiteral("sites"), JsonValue(std::move(siteData)));
        chaptersArr.push_back(JsonValue(std::move(chapObj)));
    }

    JsonArray warnArr;
    for (const OrderWarning& w : warnings) {
        JsonObject wo;
        wo.insert(QStringLiteral("severity"), JsonValue(w.severity));
        wo.insert(QStringLiteral("kind"), JsonValue(w.kind));
        wo.insert(QStringLiteral("title"), JsonValue(w.title));
        wo.insert(QStringLiteral("detail"), JsonValue(w.detail));
        warnArr.push_back(JsonValue(std::move(wo)));
    }

    JsonArray ordersArr;
    for (const SourceOrder& so : sourceOrders) {
        JsonArray folders;
        for (const QString& u : so.orderedUids) {
            const auto evIt = evidence.constFind(u);
            if (evIt != evidence.constEnd()) {
                folders.push_back(JsonValue(evIt->folderName));
            }
        }
        JsonObject oo;
        oo.insert(QStringLiteral("source"), JsonValue(so.label));
        oo.insert(QStringLiteral("official"), JsonValue(so.official));
        oo.insert(QStringLiteral("jp_store"), JsonValue(so.jpStore));
        oo.insert(QStringLiteral("order_folders"), JsonValue(std::move(folders)));
        ordersArr.push_back(JsonValue(std::move(oo)));
    }

    JsonObject out;
    out.insert(QStringLiteral("series_title_hint"), JsonValue(seriesTitle));
    out.insert(QStringLiteral("author_hint"), JsonValue(author));
    out.insert(QStringLiteral("summary"), JsonValue(summary));
    out.insert(QStringLiteral("warnings"), JsonValue(std::move(warnArr)));
    out.insert(QStringLiteral("source_orders"), JsonValue(std::move(ordersArr)));
    out.insert(QStringLiteral("chapters"), JsonValue(std::move(chaptersArr)));
    return out;
}

// ============================================================================
// Event, Date & Title Parsers
// ============================================================================

QPair<QString, QString> extractEventDate(const QString& text) {
    const QString raw = norm(text);
    if (raw.isEmpty()) {
        return {};
    }

    if (const auto m = comiketRe().match(raw); m.hasMatch()) {
        const int n = m.captured(1).toInt();
        if (n >= 50 && n <= 115) {
            if (n == 98) {
                return {QStringLiteral("2020-05"), QStringLiteral("C98")};
            }
            const int year = (n <= 97) ? (1971 + (n / 2)) : (1972 + (n / 2));
            const int month = (n % 2 == 0) ? 8 : 12;
            return {QStringLiteral("%1-%2").arg(year, 4, 10, QLatin1Char('0')).arg(month, 2, 10, QLatin1Char('0')),
                    QStringLiteral("C%1").arg(n)};
        }
    }

    if (const auto m = comitiaRe().match(raw); m.hasMatch()) {
        const int n = m.captured(1).toInt();
        if (n >= 60 && n <= 180) {
            std::optional<int> totalMonths;
            for (std::size_t i = 0; i + 1 < kComitiaAnchors.size(); ++i) {
                const auto& a1 = kComitiaAnchors[i];
                const auto& a2 = kComitiaAnchors[i + 1];
                if (a1.num <= n && n <= a2.num) {
                    const int t1 = a1.year * 12 + (a1.month - 1);
                    const int t2 = a2.year * 12 + (a2.month - 1);
                    const double frac = static_cast<double>(n - a1.num) /
                                        static_cast<double>(std::max(1, a2.num - a1.num));
                    totalMonths = static_cast<int>(std::lround(t1 + frac * (t2 - t1)));
                    break;
                }
            }
            if (!totalMonths.has_value()) {
                const auto& ref = (n < kComitiaAnchors.front().num) ? kComitiaAnchors.front()
                                                                    : kComitiaAnchors.back();
                totalMonths = (ref.year * 12 + (ref.month - 1)) + (n - ref.num) * 3;
            }
            const int year = *totalMonths / 12;
            const int month = (*totalMonths % 12) + 1;
            return {QStringLiteral("%1-%2").arg(year, 4, 10, QLatin1Char('0')).arg(month, 2, 10, QLatin1Char('0')),
                    QStringLiteral("COMITIA%1").arg(n)};
        }
    }

    if (const auto m = comic1Re().match(raw); m.hasMatch()) {
        const int n = m.captured(1).toInt();
        if (n >= 1 && n <= 30) {
            int year = 2006 + n;
            int month = 4;
            if (n > 15) {
                const int offset = n - 15;
                year = 2019 + (offset / 2);
                month = (offset % 2 == 1) ? 10 : 4;
            }
            return {QStringLiteral("%1-%2").arg(year, 4, 10, QLatin1Char('0')).arg(month, 2, 10, QLatin1Char('0')),
                    QStringLiteral("COMIC1\u2606%1").arg(n)};
        }
    }

    if (const auto m = explicitDateRe().match(raw); m.hasMatch()) {
        const int y = m.captured(1).toInt();
        const int mo = m.captured(2).toInt();
        const QString dStr = m.captured(3);
        if (mo >= 1 && mo <= 12) {
            if (!dStr.isEmpty()) {
                const int d = dStr.toInt();
                if (d >= 1 && d <= 31) {
                    const QString full = QStringLiteral("%1-%2-%3")
                                             .arg(y, 4, 10, QLatin1Char('0'))
                                             .arg(mo, 2, 10, QLatin1Char('0'))
                                             .arg(d, 2, 10, QLatin1Char('0'));
                    return {full, full};
                }
            }
            const QString ym = QStringLiteral("%1-%2")
                                   .arg(y, 4, 10, QLatin1Char('0'))
                                   .arg(mo, 2, 10, QLatin1Char('0'));
            return {ym, ym};
        }
    }

    if (const auto m = yearTagRe().match(raw); m.hasMatch()) {
        const QString y = m.captured(1);
        return {y, y};
    }

    return {};
}

QString extractCleanJpTitle(const QString& rawJp) {
    QString s = norm(rawJp).trimmed();
    if (s.isEmpty()) {
        return {};
    }
    static const QRegularExpression leadRe(
        QStringLiteral("^\\s*(?:\\([^)]{1,45}\\)|\\[[^\\]]{1,80}\\]|\\x{3010}[^\\x{3011}]{1,80}\\x{3011}|\\x{ff08}[^\\x{ff09}]{1,45}\\x{ff09})\\s*"));
    static const QRegularExpression trailRe(
        QStringLiteral("\\s*(?:\\[[^\\]]{1,60}\\]|\\{[^}]{1,40}\\}|\\x{3010}[^\\x{3011}]{1,60}\\x{3011}|\\((?:DL\\x{7248}|\\x{4e2d}\\x{56fd}\\x{7ffb}\\x{8a33}|\\x{82f1}\\x{8a33}|\\x{7121}\\x{4fee}\\x{6b63}|\\x{30c7}\\x{30b8}\\x{30bf}\\x{30eb}\\x{7248}|\\x{30c7}\\x{30b8}\\x{30bf}\\x{30eb}\\x{4fee}\\x{6b63}\\x{7248})\\))\\s*$"),
        QRegularExpression::CaseInsensitiveOption);

    for (int guard = 0; guard < 16; ++guard) {
        QString nxt = s;
        nxt.remove(leadRe);
        if (nxt == s) break;
        s = nxt;
    }
    for (int guard = 0; guard < 16; ++guard) {
        QString nxt = s;
        nxt.remove(trailRe);
        if (nxt == s) break;
        s = nxt;
    }
    return s.simplified().left(90);
}

TitleFamilyRank extractTitleFamilyAndRank(const Item& item) {
    const QString rawName = itemStemOrName(item);
    const QString title = !item.title.isEmpty() ? item.title : rawName;
    const bool isComp = compilationRe().match(rawName).hasMatch() || compilationRe().match(title).hasMatch();
    const bool isExtra = extraRe().match(rawName).hasMatch() || extraRe().match(title).hasMatch();

    std::optional<double> rank;
    if (!item.number.isEmpty()) {
        bool ok = false;
        const double num = item.number.toDouble(&ok);
        if (ok) {
            rank = num;
        }
    }
    if (!rank.has_value()) {
        if (zenpenRe().match(title).hasMatch()) {
            rank = 1.0;
        } else if (chuhenRe().match(title).hasMatch()) {
            rank = 2.0;
        } else if (kouhenRe().match(title).hasMatch()) {
            rank = 3.0;
        } else {
            auto it = trailingNumRe().globalMatch(title);
            while (it.hasNext()) {
                const auto m = it.next();
                bool ok = false;
                const double val = m.captured(1).toDouble(&ok);
                if (ok && val >= 1.0 && val <= 40.0) {
                    rank = val;
                    break;
                }
            }
        }
    }

    static const QRegularExpression subtitleSplitRe(
        QStringLiteral("\\s*[~\\x{301c}\\x{ff5e}:\\-\\x{2014}\\x{2013}|]\\s*"));
    static const QRegularExpression amPmRe(
        QStringLiteral("\\b(?:am|pm)\\s*\\d+[_:]\\d+\\b"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression variantSuffixRe(
        QStringLiteral("\\b(?:loveho|date|hen|after|another|final|dx|sp|ex)\\b.*$"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression trailingDigitRe(
        QStringLiteral("\\b\\d+(?:\\.\\d+)?\\b.*$"));

    QString base = title;
    if (const auto sm = subtitleSplitRe.match(title); sm.hasMatch()) {
        base = title.left(sm.capturedStart());
    }
    base.remove(compilationRe());
    base.remove(extraRe());
    base.remove(zenpenRe());
    base.remove(chuhenRe());
    base.remove(kouhenRe());
    base.remove(amPmRe);
    base.remove(variantSuffixRe);
    base.remove(trailingDigitRe);

    const QString canonTitle = canonicalTitle(title);
    const QString fam = !canonicalTitle(base).isEmpty() ? canonicalTitle(base) : canonTitle;

    if (!rank.has_value() && !isComp && !isExtra) {
        if (canonTitle != fam && canonTitle.size() > fam.size() + 2) {
            rank = 1.5;
        } else {
            rank = 1.0;
        }
    }
    if (isComp) {
        rank = 900.0;
    } else if (isExtra && (!rank.has_value() || *rank <= 1.5)) {
        rank = 500.0;
    }

    return {fam, rank, isComp, isExtra};
}

// ============================================================================
// Relevance Guard & Official Series Matching
// ============================================================================

bool isRelevantOrderHit(const Item& item,
                        const OnlineHit& hit,
                        const QString& jpHint,
                        const CandidateVerifier& verifier) {
    if (verifier) {
        const CandidateVerification v = verifier(item, hit);
        if (!v.accepted || v.uncertain) {
            return false;
        }
    } else {
        // F08 pre-ranking filter: verify ID/RJ, title, author (+ JP<->Romaji) & optional cover dHash
        WorkMeta hintMeta;
        hintMeta.titleJp = jpHint;
        CandidateVerifyOptions vOpts;
        if (!jpHint.isEmpty()) {
            vOpts.existingMeta = &hintMeta;
        }
        const CandidateVerification v = verifyOnlineCandidate(item, hit, vOpts);
        if (!v.accepted || v.uncertain) {
            return false;
        }
    }
    return true;
}

std::optional<OnlineHit> pickRelevantOrderHit(const std::vector<OnlineHit>& hits,
                                              const Item& item,
                                              const QString& jpHint,
                                              const CandidateVerifier& verifier) {
    std::vector<const OnlineHit*> valid;
    for (const OnlineHit& h : hits) {
        if (isRelevantOrderHit(item, h, jpHint, verifier)) {
            valid.push_back(&h);
        }
    }
    if (valid.empty()) {
        return std::nullopt;
    }

    const QString itemAuthor = item.author.isEmpty() ? QString() : canonicalAuthorKey(item.author);
    auto score = [&](const OnlineHit* h) -> std::tuple<int, int, int, int, int> {
        const QString ha = h->author.isEmpty() ? QString() : canonicalAuthorKey(h->author);
        const int aMatch = (!itemAuthor.isEmpty() && !ha.isEmpty() &&
                            (ha.contains(itemAuthor) || itemAuthor.contains(ha)))
                               ? 1
                               : 0;
        double bestOv = 0.0;
        if (!h->title.isEmpty()) bestOv = std::max(bestOv, tokenOverlap(item.title, h->title));
        if (!h->titleJp.isEmpty()) bestOv = std::max(bestOv, tokenOverlap(item.title, h->titleJp));
        return {aMatch,
                h->seriesUrl.isEmpty() ? 0 : 1,
                h->date.isEmpty() ? 0 : 1,
                static_cast<int>(std::lround(bestOv * 100.0)),
                h->titleJp.isEmpty() ? 0 : 1};
    };

    const OnlineHit* best = valid.front();
    auto bestScore = score(best);
    for (std::size_t i = 1; i < valid.size(); ++i) {
        const auto sc = score(valid[i]);
        if (sc > bestScore) {
            best = valid[i];
            bestScore = sc;
        }
    }
    return *best;
}

int matchSeriesPosition(const Item& item,
                        const ItemEvidence& ev,
                        const SeriesListResult& seriesRes) {
    QStringList candidates;
    if (!ev.titleJp.isEmpty()) {
        candidates.append(ev.titleJp);
        const QString clean = extractCleanJpTitle(ev.titleJp);
        if (!clean.isEmpty()) candidates.append(clean);
    }
    if (!item.title.isEmpty()) candidates.append(item.title);
    for (const QString& v : item.parsed.variants) {
        if (!v.isEmpty()) candidates.append(v);
    }

    int bestPos = 0;
    double bestScore = 0.0;
    for (int idx = 0; idx < seriesRes.titles.size(); ++idx) {
        const QString& stitle = seriesRes.titles[idx];
        const QString cst = canonicalTitle(stitle);
        if (cst.isEmpty()) continue;
        for (const QString& c : candidates) {
            const QString cc = canonicalTitle(c);
            if (cc.isEmpty()) continue;
            if (cc == cst) {
                return idx + 1;
            }
            double sc = 0.0;
            if (similarTitles(c, stitle)) {
                sc = 0.9;
            } else if (hasJpRe().match(c).hasMatch() && hasJpRe().match(stitle).hasMatch() &&
                       cc.size() >= 4 && (cst.contains(cc) || cc.contains(cst))) {
                sc = 0.8;
            } else {
                sc = tokenOverlap(c, stitle);
            }
            if (sc > bestScore && sc >= 0.60) {
                bestScore = sc;
                bestPos = idx + 1;
            }
        }
    }
    return bestPos;
}

ItemEvidence buildLocalEvidence(const Item& item, const WorkMeta* meta) {
    const QString folderName = winFileName(item.path);
    const auto evPair = extractEventDate(folderName + QLatin1Char(' ') + item.title);
    const TitleFamilyRank tfr = extractTitleFamilyAndRank(item);

    ItemEvidence ev;
    ev.uid = item.uid;
    ev.folderName = folderName;
    ev.title = !item.title.isEmpty() ? item.title : itemStemOrName(item);
    ev.author = item.author;
    ev.lang = item.lang;
    ev.pages = static_cast<int>(item.pages.size());
    if (meta != nullptr) {
        ev.titleJp = meta->titleJp;
        ev.seriesName = meta->series;
        ev.rjCode = meta->rjCode;
    }
    if (ev.rjCode.isEmpty() && !item.parsed.codes.isEmpty()) {
        ev.rjCode = item.parsed.codes.first();
    }
    ev.eventDate = evPair.first;
    ev.eventLabel = evPair.second;
    ev.isCompilation = tfr.isCompilation;
    ev.isExtra = tfr.isExtra;
    ev.familyKey = tfr.familyKey;
    ev.partRank = tfr.partRank;

    if (!ev.eventDate.isEmpty() || ev.partRank.has_value()) {
        QStringList noteBits;
        if (!ev.eventLabel.isEmpty()) noteBits.append(ev.eventLabel);
        if (!item.number.isEmpty()) noteBits.append(QStringLiteral("ч.") + item.number);
        if (ev.isCompilation) noteBits.append(QStringLiteral("сборник"));
        SourceFinding sf;
        sf.sourceId = QStringLiteral("events_titles");
        sf.sourceLabel = sourceMetaForId(sf.sourceId).label;
        sf.date = ev.eventDate;
        sf.title = ev.title;
        sf.note = noteBits.join(QStringLiteral(" · "));
        ev.findings.insert(sf.sourceId, std::move(sf));
    }
    return ev;
}

// ============================================================================
// Pure Analysis & Cross-Source Conflict Engine
// ============================================================================

OrderReport analyzeOrderEvidence(const std::vector<Item>& items,
                                 const QMap<QString, ItemEvidence>& inputEvidence,
                                 const QStringList& fetchedSites) {
    OrderReport rep;
    if (items.empty()) {
        rep.summary = QStringLiteral("В сборке нет глав.");
        return rep;
    }

    QMap<QString, ItemEvidence> evidenceMap = inputEvidence;
    QHash<QString, int> origPos;
    QStringList uids;
    uids.reserve(static_cast<qsizetype>(items.size()));
    for (std::size_t i = 0; i < items.size(); ++i) {
        const Item& it = items[i];
        uids.append(it.uid);
        origPos.insert(it.uid, static_cast<int>(i));
        if (!evidenceMap.contains(it.uid)) {
            evidenceMap.insert(it.uid, buildLocalEvidence(it));
        }
    }

    QSet<QString> allSourceIds;
    QHash<QString, int> familyCounts;
    for (auto it = evidenceMap.constBegin(); it != evidenceMap.constEnd(); ++it) {
        if (!it->familyKey.isEmpty()) {
            familyCounts[it->familyKey] += 1;
        }
        for (auto fIt = it->findings.constBegin(); fIt != it->findings.constEnd(); ++fIt) {
            allSourceIds.insert(fIt.key());
        }
    }

    // 1) Build per-source orderings for every source with sortable info for >= 2 items
    //    Japanese retail stores come strictly first (series order + site appearance date).
    static const QStringList kSourcePriority = {
        QStringLiteral("dlsite_series"),     QStringLiteral("bookwalker_series"),
        QStringLiteral("kobo_series"),       QStringLiteral("dlsite"),
        QStringLiteral("bookwalker"),        QStringLiteral("kobo"),
        QStringLiteral("melonbooks"),        QStringLiteral("doujinlabo"),
        QStringLiteral("events_titles"),     QStringLiteral("anilist"),
        QStringLiteral("mangaupdates"),      QStringLiteral("exhentai"),
        QStringLiteral("ehentai"),           QStringLiteral("chaika"),
    };

    auto sortKeyForSource = [&](const QString& uid, const QString& sid) {
        const ItemEvidence& ev = evidenceMap[uid];
        const SourceFinding& f = ev.findings[sid];
        if (isStoreSeriesSource(sid) && f.position > 0) {
            return std::make_tuple(0, f.series, f.position, 0, 0,
                                   f.date.isEmpty() ? QStringLiteral("9999-99-99") : f.date,
                                   0.0, origPos.value(uid));
        }
        if (const auto dt = parseDateTuple(f.date); dt.has_value()) {
            return std::make_tuple(0, QString(), std::get<0>(*dt), std::get<1>(*dt), std::get<2>(*dt),
                                   QString(), ev.partRank.value_or(50.0), origPos.value(uid));
        }
        if (sid == QLatin1String("events_titles") && ev.partRank.has_value()) {
            return std::make_tuple(1, ev.familyKey, 0, 0, 0, QString(), *ev.partRank, origPos.value(uid));
        }
        return std::make_tuple(2, QString(), 0, 0, 0, QString(), 0.0, origPos.value(uid));
    };

    std::vector<SourceOrder> sourceOrders;
    for (const QString& sid : kSourcePriority) {
        if (!allSourceIds.contains(sid)) continue;
        const SourceMetaInfo sm = sourceMetaForId(sid);
        QStringList covered;
        QMap<QString, QString> notes;
        for (const Item& it : items) {
            const ItemEvidence& ev = evidenceMap[it.uid];
            const auto fIt = ev.findings.constFind(sid);
            if (fIt == ev.findings.constEnd()) continue;
            const SourceFinding& f = fIt.value();
            bool hasSignal = (f.position > 0) || parseDateTuple(f.date).has_value();
            if (sid == QLatin1String("events_titles") && !hasSignal && ev.partRank.has_value()) {
                if (familyCounts.value(ev.familyKey) >= 2) {
                    hasSignal = true;
                }
            }
            if (hasSignal) {
                covered.append(it.uid);
                QStringList bits;
                if (f.position > 0) bits.append(QStringLiteral("№%1 в серии").arg(f.position));
                if (!f.date.isEmpty()) bits.append(f.date);
                if (!f.note.isEmpty() && !bits.contains(f.note)) bits.append(f.note);
                notes.insert(it.uid, bits.join(QStringLiteral(" · ")));
            }
        }
        if (covered.size() >= 2) {
            std::sort(covered.begin(), covered.end(), [&](const QString& a, const QString& b) {
                return sortKeyForSource(a, sid) < sortKeyForSource(b, sid);
            });
            sourceOrders.push_back(SourceOrder{sid, sm.label, sm.weight, sm.official, sm.jpStore, covered, notes});
        }
    }

    // 2) Pairwise weighted votes & cross-source conflicts (with strict Japanese retail store priority)
    auto strictlyBefore = [&](const QString& sid, const QString& u, const QString& v) -> int {
        const ItemEvidence& eu = evidenceMap[u];
        const ItemEvidence& ev = evidenceMap[v];
        const auto fuIt = eu.findings.constFind(sid);
        const auto fvIt = ev.findings.constFind(sid);
        if (fuIt == eu.findings.constEnd() || fvIt == ev.findings.constEnd()) return 0;
        const SourceFinding& fu = fuIt.value();
        const SourceFinding& fv = fvIt.value();

        if (isStoreSeriesSource(sid)) {
            const bool sameSeries = (fu.series == fv.series) || (!fu.url.isEmpty() && fu.url == fv.url);
            if (sameSeries && fu.position > 0 && fv.position > 0) {
                return (fu.position < fv.position) ? -1 : ((fu.position > fv.position) ? 1 : 0);
            }
        }
        if (sid == QLatin1String("events_titles")) {
            if (!eu.familyKey.isEmpty() && eu.familyKey == ev.familyKey) {
                if (eu.isCompilation != ev.isCompilation) {
                    return eu.isCompilation ? 1 : -1;
                }
                if (eu.partRank.has_value() && ev.partRank.has_value() && *eu.partRank != *ev.partRank) {
                    const auto dut = parseDateTuple(fu.date);
                    const auto dvt = parseDateTuple(fv.date);
                    if (!dut.has_value() || !dvt.has_value() || *dut == *dvt) {
                        return (*eu.partRank < *ev.partRank) ? -1 : 1;
                    }
                }
            }
        }
        const auto du = parseDateTuple(fu.date);
        const auto dv = parseDateTuple(fv.date);
        if (du.has_value() && dv.has_value() && *du != *dv) {
            return (*du < *dv) ? -1 : 1;
        }
        return 0;
    };

    struct PairEvidenceEntry {
        QString sid;
        QString label;
        int dir = 0;  ///< -1: u before v, +1: v before u
        QString uNote;
        QString vNote;
    };

    QMap<QPair<QString, QString>, QPair<int, int>> pairVotes;
    QMap<QPair<QString, QString>, QPair<int, int>> jpStorePairVotes;
    QMap<QPair<QString, QString>, std::vector<PairEvidenceEntry>> pairEvidence;

    for (const SourceOrder& so : sourceOrders) {
        for (int i = 0; i < uids.size(); ++i) {
            for (int j = i + 1; j < uids.size(); ++j) {
                const QString& u = uids[i];
                const QString& v = uids[j];
                const int rel = strictlyBefore(so.sourceId, u, v);
                if (rel < 0) {
                    pairVotes[{u, v}].first += so.weight;
                    if (so.jpStore) jpStorePairVotes[{u, v}].first += so.weight;
                    pairEvidence[{u, v}].push_back({so.sourceId, so.label, -1, so.notes.value(u), so.notes.value(v)});
                } else if (rel > 0) {
                    pairVotes[{u, v}].second += so.weight;
                    if (so.jpStore) jpStorePairVotes[{u, v}].second += so.weight;
                    pairEvidence[{u, v}].push_back({so.sourceId, so.label, 1, so.notes.value(u), so.notes.value(v)});
                }
            }
        }
    }

    // Explicit AniList PREQUEL / SEQUEL text links
    for (const QString& u : uids) {
        const auto fIt = evidenceMap[u].findings.constFind(QStringLiteral("anilist"));
        if (fIt == evidenceMap[u].findings.constEnd() || fIt->relations.isEmpty()) continue;
        for (const QString& relTxt : fIt->relations) {
            const qsizetype colon = relTxt.indexOf(QLatin1Char(':'));
            if (colon < 0) continue;
            const QString rtype = relTxt.left(colon).trimmed().toUpper();
            const QString rtitle = relTxt.mid(colon + 1).trimmed();
            for (const QString& v : uids) {
                if (v == u) continue;
                const ItemEvidence& evV = evidenceMap[v];
                const bool match = (!evV.title.isEmpty() && similarTitles(rtitle, evV.title)) ||
                                   (!evV.titleJp.isEmpty() && similarTitles(rtitle, evV.titleJp));
                if (!match) continue;
                const bool uFirst = origPos.value(u) < origPos.value(v);
                const QPair<QString, QString> pairKey = uFirst ? QPair<QString, QString>{u, v}
                                                               : QPair<QString, QString>{v, u};
                if (rtype == QLatin1String("SEQUEL")) {
                    if (uFirst) pairVotes[pairKey].first += 80;
                    else pairVotes[pairKey].second += 80;
                } else if (rtype == QLatin1String("PREQUEL")) {
                    if (uFirst) pairVotes[pairKey].second += 80;
                    else pairVotes[pairKey].first += 80;
                }
            }
        }
    }

    // Decide effective winner for a pair: Japanese retail store evidence strictly overrides non-store votes!
    auto effectivePairVotes = [&](const QString& u, const QString& v) -> QPair<int, int> {
        if (const auto jpIt = jpStorePairVotes.constFind({u, v});
            jpIt != jpStorePairVotes.constEnd() && jpIt->first != jpIt->second) {
            return *jpIt;
        }
        return pairVotes.value({u, v}, {0, 0});
    };

    // Weighted Copeland/Borda win score + deterministic secondary sort + adjacent pairwise swap pass
    QHash<QString, double> winScore;
    for (const QString& u : uids) winScore.insert(u, 0.0);
    for (auto it = pairVotes.constBegin(); it != pairVotes.constEnd(); ++it) {
        const QString& u = it.key().first;
        const QString& v = it.key().second;
        const auto [wuv, wvu] = effectivePairVotes(u, v);
        if (wuv > wvu) {
            winScore[u] -= (wuv - wvu);
            winScore[v] += (wuv - wvu);
        } else if (wvu > wuv) {
            winScore[v] -= (wvu - wuv);
            winScore[u] += (wvu - wuv);
        }
    }

    auto consensusKey = [&](const QString& u) {
        const ItemEvidence& ev = evidenceMap[u];
        const QString jpD = ev.bestJpStoreDate().first;
        const QString offD = ev.bestOfficialDate().first;
        const QString anyD = ev.bestAnyDate().first;
        const auto jpT = parseDateTuple(jpD).value_or(std::make_tuple(9999, 12, 31));
        const auto offT = parseDateTuple(offD).value_or(std::make_tuple(9999, 12, 31));
        const auto anyT = parseDateTuple(anyD).value_or(std::make_tuple(9999, 12, 31));
        const int hasAny = (!anyD.isEmpty() || ev.hasJpStoreEvidence() || ev.partRank.has_value()) ? 0 : 1;
        return std::make_tuple(hasAny, winScore.value(u), jpT, offT, anyT, origPos.value(u));
    };

    QStringList recommended = uids;
    std::sort(recommended.begin(), recommended.end(), [&](const QString& a, const QString& b) {
        return consensusKey(a) < consensusKey(b);
    });

    for (int pass = 0; pass < recommended.size(); ++pass) {
        bool swapped = false;
        for (int k = 0; k + 1 < recommended.size(); ++k) {
            const QString& a = recommended[k];
            const QString& b = recommended[k + 1];
            bool bBeforeA = false;
            if (pairVotes.contains({a, b})) {
                const auto [wab, wba] = effectivePairVotes(a, b);
                bBeforeA = wba > wab;
            } else if (pairVotes.contains({b, a})) {
                const auto [wba, wab] = effectivePairVotes(b, a);
                bBeforeA = wba > wab;
            }
            if (bBeforeA) {
                recommended.swapItemsAt(k, k + 1);
                swapped = true;
            }
        }
        if (!swapped) break;
    }

    // 3) Detect cross-source warnings & discrepancies
    std::vector<OrderWarning> warnings;

    // 3a) Cross-source order conflicts
    int conflictPairsReported = 0;
    for (auto it = pairEvidence.constBegin(); it != pairEvidence.constEnd(); ++it) {
        const QString& u = it.key().first;
        const QString& v = it.key().second;
        const PairEvidenceEntry* bestNeg = nullptr;
        const PairEvidenceEntry* bestPos = nullptr;
        for (const PairEvidenceEntry& e : it.value()) {
            if (e.dir < 0) {
                if (bestNeg == nullptr || sourceMetaForId(e.sid).weight > sourceMetaForId(bestNeg->sid).weight) {
                    bestNeg = &e;
                }
            } else if (e.dir > 0) {
                if (bestPos == nullptr || sourceMetaForId(e.sid).weight > sourceMetaForId(bestPos->sid).weight) {
                    bestPos = &e;
                }
            }
        }
        if (bestNeg != nullptr && bestPos != nullptr) {
            const QString nameU = !evidenceMap[u].title.isEmpty() ? evidenceMap[u].title : evidenceMap[u].folderName;
            const QString nameV = !evidenceMap[v].title.isEmpty() ? evidenceMap[v].title : evidenceMap[v].folderName;
            const SourceMetaInfo negMeta = sourceMetaForId(bestNeg->sid);
            const SourceMetaInfo posMeta = sourceMetaForId(bestPos->sid);
            QString hint;
            if (negMeta.jpStore != posMeta.jpStore) {
                hint = QStringLiteral(
                    " (Приоритет отдан японскому магазину — дате появления и порядку на сайте-продавце; "
                    "на других сайтах дата часто отражает позднюю загрузку перевода.)");
            } else if (negMeta.official != posMeta.official) {
                hint = QStringLiteral(
                    " (На E-Hentai / Chaika даты отражают загрузку перевода, а не официальный выход в Японии — "
                    "проверьте с ИИ или оставьте официальный порядок.)");
            } else {
                hint = QStringLiteral(
                    " (Оба источника авторитетны — рекомендуем сверить порядок на японском сайте-продавце или с ИИ.)");
            }
            OrderWarning w;
            w.severity = QStringLiteral("conflict");
            w.kind = QStringLiteral("source_conflict");
            w.title = QStringLiteral("Разный порядок на сайтах: %1 vs %2").arg(bestNeg->label, bestPos->label);
            w.detail = QStringLiteral("%1 ставит «%2» (%3) перед «%4» (%5), а %6 — наоборот (%7 и %8).%9")
                           .arg(bestNeg->label,
                                nameU,
                                bestNeg->uNote.isEmpty() ? QStringLiteral("раньше") : bestNeg->uNote,
                                nameV,
                                bestNeg->vNote.isEmpty() ? QStringLiteral("позже") : bestNeg->vNote,
                                bestPos->label,
                                bestPos->uNote.isEmpty() ? QStringLiteral("?") : bestPos->uNote,
                                bestPos->vNote.isEmpty() ? QStringLiteral("?") : bestPos->vNote,
                                hint);
            w.uids = {u, v};
            warnings.push_back(std::move(w));
            if (++conflictPairsReported >= 6) break;
        }
    }

    // 3b) Large official date mismatch for the same chapter (>= 180 days)
    for (const QString& u : recommended) {
        const ItemEvidence& ev = evidenceMap[u];
        struct DatedSite {
            QString sid;
            QString label;
            QString date;
        };
        std::vector<DatedSite> offDated;
        for (auto fIt = ev.findings.constBegin(); fIt != ev.findings.constEnd(); ++fIt) {
            if (parseDateTuple(fIt->date).has_value() && sourceMetaForId(fIt.key()).official) {
                offDated.push_back({fIt.key(), fIt->sourceLabel, fIt->date});
            }
        }
        if (offDated.size() >= 2) {
            const auto diff = dateDiffDays(offDated.front().date, offDated.back().date);
            if (diff.has_value() && *diff >= 180) {
                OrderWarning w;
                w.severity = QStringLiteral("warning");
                w.kind = QStringLiteral("date_mismatch");
                w.title = QStringLiteral("Разные даты выхода для «%1»").arg(ev.title.left(40));
                w.detail = QStringLiteral("%1 указывает %2, а %3 — %4. Часто печатный выпуск на Comiket выходит раньше цифровой версии на DLsite.")
                               .arg(offDated.front().label, offDated.front().date,
                                    offDated.back().label, offDated.back().date);
                w.uids = {u};
                warnings.push_back(std::move(w));
            }
        }
    }

    // 3c) Mixed series / unrelated stories inside one queue
    QMap<QString, QStringList> dlSeries;
    QMap<QString, QStringList> families;
    for (const QString& u : recommended) {
        const ItemEvidence& ev = evidenceMap[u];
        if (!ev.seriesName.isEmpty()) dlSeries[ev.seriesName].append(u);
        if (!ev.familyKey.isEmpty()) families[ev.familyKey].append(u);
    }
    if (dlSeries.size() >= 2) {
        QStringList names;
        QStringList allUids;
        int shown = 0;
        for (auto it = dlSeries.constBegin(); it != dlSeries.constEnd(); ++it) {
            if (shown++ < 5) {
                names.append(QStringLiteral("«%1» (%2 гл.)").arg(it.key()).arg(it.value().size()));
            }
            allUids.append(it.value());
        }
        OrderWarning w;
        w.severity = QStringLiteral("warning");
        w.kind = QStringLiteral("mixed_series");
        w.title = QStringLiteral("В очереди смешано несколько разных серий (%1)").arg(dlSeries.size());
        w.detail = QStringLiteral("По каталогам найдены разные серии: %1. Если вы не хотите склеивать всё в один общий сборник автора, нажмите «Помощь ИИ» — он разделит их на отдельные истории.")
                       .arg(names.join(QStringLiteral(", ")));
        w.uids = allUids;
        warnings.push_back(std::move(w));
    } else if (items.size() >= 4 && families.size() >= 3) {
        QStringList sampleFams;
        int shown = 0;
        for (auto it = families.constBegin(); it != families.constEnd() && shown < 4; ++it, ++shown) {
            sampleFams.append(QStringLiteral("«%1»").arg(evidenceMap[it.value().first()].title.left(28)));
        }
        OrderWarning w;
        w.severity = QStringLiteral("warning");
        w.kind = QStringLiteral("mixed_series");
        w.title = QStringLiteral("Похоже, в списке разные истории одного автора (%1 групп)").arg(families.size());
        w.detail = QStringLiteral("Названия сильно отличаются (%1…). Проверьте, точно ли это одна серия, или попросите ИИ разложить их по отдельным историям.")
                       .arg(sampleFams.join(QStringLiteral(", ")));
        w.uids = recommended;
        warnings.push_back(std::move(w));
    }

    // 3d) Compilations (Soushuuhen) and multiple languages
    QStringList compUids;
    QSet<QString> langs;
    for (const QString& u : recommended) {
        const ItemEvidence& ev = evidenceMap[u];
        if (ev.isCompilation) compUids.append(u);
        if (!ev.lang.isEmpty()) langs.insert(ev.lang);
    }
    if (!compUids.isEmpty() && items.size() >= 2) {
        QStringList names;
        for (int i = 0; i < std::min<int>(3, static_cast<int>(compUids.size())); ++i) {
            names.append(QStringLiteral("«%1»").arg(evidenceMap[compUids[i]].title.left(34)));
        }
        OrderWarning w;
        w.severity = QStringLiteral("warning");
        w.kind = QStringLiteral("duplicate_or_alt");
        w.title = QStringLiteral("В списке есть сборник (Soushuuhen / Compilation)");
        w.detail = QStringLiteral("Обнаружен сборник: %1. Он может дублировать отдельные главы из этой же очереди — проверьте перед сборкой, чтобы страницы не повторились.")
                       .arg(names.join(QStringLiteral(", ")));
        w.uids = compUids;
        warnings.push_back(std::move(w));
    }
    if (langs.size() >= 2) {
        QStringList sortedLangs = langs.values();
        sortedLangs.sort();
        OrderWarning w;
        w.severity = QStringLiteral("info");
        w.kind = QStringLiteral("duplicate_or_alt");
        w.title = QStringLiteral("Смешаны разные языки: %1").arg(sortedLangs.join(QStringLiteral(", ")));
        w.detail = QStringLiteral("В очереди есть главы на разных языках. Убедитесь, что среди них нет дублей одной и той же главы.");
        w.uids = recommended;
        warnings.push_back(std::move(w));
    }

    // 3e) Missing online coverage
    QStringList noDateUids;
    for (const QString& u : recommended) {
        if (evidenceMap[u].bestAnyDate().first.isEmpty()) {
            noDateUids.append(u);
        }
    }
    if (!noDateUids.isEmpty()) {
        OrderWarning w;
        w.severity = (static_cast<double>(noDateUids.size()) >= static_cast<double>(items.size()) / 2.0)
                         ? QStringLiteral("warning")
                         : QStringLiteral("info");
        w.kind = QStringLiteral("missing_coverage");
        w.title = QStringLiteral("Для %1 из %2 глав на сайтах не нашлось даты")
                      .arg(noDateUids.size())
                      .arg(items.size());
        w.detail = QStringLiteral("Они поставлены в конец или по подсказкам в названии. Нажмите «Помощь ИИ», чтобы нейросеть или Antigravity/Codex проверили их порядок.");
        w.uids = noDateUids;
        warnings.push_back(std::move(w));
    }

    // Series title, author & Russian summary
    QString seriesTitle;
    QString author;
    for (const QString& u : recommended) {
        if (seriesTitle.isEmpty() && !evidenceMap[u].seriesName.isEmpty()) {
            seriesTitle = evidenceMap[u].seriesName;
        }
        if (author.isEmpty() && !evidenceMap[u].author.isEmpty()) {
            author = evidenceMap[u].author;
        }
    }
    if (seriesTitle.isEmpty()) {
        seriesTitle = !items.front().title.isEmpty() ? items.front().title : itemStemOrName(items.front());
    }

    const int nFound = static_cast<int>(items.size()) - static_cast<int>(noDateUids.size());
    int nConflicts = 0;
    for (const OrderWarning& w : warnings) {
        if (w.severity == QLatin1String("conflict")) ++nConflicts;
    }
    QString summary;
    if (nConflicts > 0) {
        summary = QStringLiteral("Проверено глав: %1 (данные найдены для %2). Найдены расхождения между сайтами (%3) — проверьте предупреждения ниже или подключите ИИ.")
                      .arg(items.size())
                      .arg(nFound)
                      .arg(nConflicts);
    } else if (nFound > 0) {
        summary = QStringLiteral("Проверено глав: %1 (данные найдены для %2 по %3 источникам). Существенных противоречий между сайтами не обнаружено.")
                      .arg(items.size())
                      .arg(nFound)
                      .arg(std::max<std::size_t>(1, sourceOrders.size()));
    } else {
        summary = QStringLiteral("Проверено глав: %1, но на сайтах не удалось найти точных дат. Попробуйте проверить VPN или нажмите «Помощь ИИ».")
                      .arg(items.size());
    }

    rep.items = items;
    rep.evidence = std::move(evidenceMap);
    rep.sourceOrders = std::move(sourceOrders);
    rep.recommendedUids = std::move(recommended);
    rep.warnings = std::move(warnings);
    rep.seriesTitle = seriesTitle;
    rep.author = author;
    rep.summary = summary;
    rep.fetchedSites = fetchedSites;
    return rep;
}

// ============================================================================
// Live Multi-Site Orchestrator
// ============================================================================

OrderReport verifyQueueOrder(const std::vector<Item>& items,
                             Store* store,
                             const OrderVerifyOptions& options) {
    if (items.empty()) {
        return analyzeOrderEvidence({}, {});
    }

    const QMap<QString, WorkMeta> metaMap = (store != nullptr) ? store->allWorkMeta() : QMap<QString, WorkMeta>{};
    QMap<QString, ItemEvidence> evidenceMap;
    QStringList discoveredDlsiteSeriesUrls;
    QStringList discoveredBookWalkerSeriesUrls;
    QStringList discoveredKoboSeriesUrls;
    QStringList sitesTouched;
    const bool useEx = hasExhentaiCookies(options.exhentaiCookies);

    auto markSite = [&](const QString& name) {
        if (!sitesTouched.contains(name)) {
            sitesTouched.append(name);
        }
    };

    const int total = static_cast<int>(items.size());
    bool stoppedEarly = false;

    for (int idx = 0; idx < total; ++idx) {
        const Item& it = items[static_cast<std::size_t>(idx)];
        try {
            if (options.check) options.check();
        } catch (const OnlineError&) {
            stoppedEarly = true;
            break;
        } catch (const diag::CancelledError&) {
            stoppedEarly = true;
            break;
        }

        const auto metaIt = metaMap.constFind(it.uid);
        const WorkMeta* metaPtr = (metaIt != metaMap.constEnd()) ? &metaIt.value() : nullptr;
        ItemEvidence ev = buildLocalEvidence(it, metaPtr);
        if (ev.findings.contains(QStringLiteral("events_titles"))) {
            markSite(QStringLiteral("События и номера"));
        }

        if (options.progress) {
            options.progress(idx, total + 1,
                             QStringLiteral("Проверка сайтов (%1/%2): %3")
                                 .arg(idx + 1)
                                 .arg(total)
                                 .arg(ev.title.left(38)));
        }

        const QString qBase = cleanLookupQuery(it);
        const QString qWithAuthor =
            (!it.author.isEmpty() && qBase.size() < 10 && !hasJpRe().match(qBase).hasMatch())
                ? (it.author + QLatin1Char(' ') + qBase).trimmed()
                : qBase;
        QStringList newTags;
        QString newSourceUrl;

        try {
            // 1) E-Hentai
            if (!qWithAuthor.isEmpty() && !rjFullRe().match(qWithAuthor).hasMatch()) {
                try {
                    const auto ehHits = searchEHentai(qWithAuthor, 4, options.check, options.transport);
                    markSite(QStringLiteral("E-Hentai"));
                    if (const auto bestEh = pickRelevantOrderHit(ehHits, it, ev.titleJp, options.verifier); bestEh.has_value()) {
                        SourceFinding sf;
                        sf.sourceId = QStringLiteral("ehentai");
                        sf.sourceLabel = sourceMetaForId(sf.sourceId).label;
                        sf.date = bestEh->date;
                        sf.title = bestEh->title;
                        sf.titleJp = bestEh->titleJp;
                        sf.author = bestEh->author;
                        sf.url = bestEh->url;
                        ev.findings.insert(sf.sourceId, std::move(sf));
                        if (!bestEh->titleJp.isEmpty() && ev.titleJp.isEmpty()) ev.titleJp = bestEh->titleJp;
                        if (!bestEh->author.isEmpty() && ev.author.isEmpty()) ev.author = bestEh->author;
                        newTags.append(bestEh->tags);
                        if (newSourceUrl.isEmpty()) newSourceUrl = bestEh->url;
                    }
                } catch (const OnlineError& exc) {
                    if (isCancelError(exc)) throw;
                }
            }

            // 2) ExHentai (optional cookies)
            if (useEx && !qWithAuthor.isEmpty() && !rjFullRe().match(qWithAuthor).hasMatch()) {
                try {
                    const auto exHits = searchExHentai(qWithAuthor, options.exhentaiCookies, 4, options.check, options.transport);
                    markSite(QStringLiteral("ExHentai"));
                    if (const auto bestEx = pickRelevantOrderHit(exHits, it, ev.titleJp, options.verifier); bestEx.has_value()) {
                        SourceFinding sf;
                        sf.sourceId = QStringLiteral("exhentai");
                        sf.sourceLabel = sourceMetaForId(sf.sourceId).label;
                        sf.date = bestEx->date;
                        sf.title = bestEx->title;
                        sf.titleJp = bestEx->titleJp;
                        sf.author = bestEx->author;
                        sf.url = bestEx->url;
                        ev.findings.insert(sf.sourceId, std::move(sf));
                        if (!bestEx->titleJp.isEmpty() && ev.titleJp.isEmpty()) ev.titleJp = bestEx->titleJp;
                        if (!bestEx->author.isEmpty() && ev.author.isEmpty()) ev.author = bestEx->author;
                        newTags.append(bestEx->tags);
                        if (newSourceUrl.isEmpty()) newSourceUrl = bestEx->url;
                    }
                } catch (const OnlineError& exc) {
                    if (isCancelError(exc)) throw;
                }
            }

            // 3) Chaika Archive
            if (!qBase.isEmpty() && !rjFullRe().match(qBase).hasMatch()) {
                try {
                    const auto chHits = searchChaika(qBase, 4, options.check, options.transport);
                    markSite(QStringLiteral("Chaika"));
                    if (const auto bestCh = pickRelevantOrderHit(chHits, it, ev.titleJp, options.verifier); bestCh.has_value()) {
                        SourceFinding sf;
                        sf.sourceId = QStringLiteral("chaika");
                        sf.sourceLabel = sourceMetaForId(sf.sourceId).label;
                        sf.date = bestCh->date;
                        sf.title = bestCh->title;
                        sf.titleJp = bestCh->titleJp;
                        sf.author = bestCh->author;
                        sf.url = bestCh->url;
                        ev.findings.insert(sf.sourceId, std::move(sf));
                        if (!bestCh->titleJp.isEmpty() && ev.titleJp.isEmpty()) ev.titleJp = bestCh->titleJp;
                        newTags.append(bestCh->tags);
                        if (newSourceUrl.isEmpty()) newSourceUrl = bestCh->url;
                    }
                } catch (const OnlineError& exc) {
                    if (isCancelError(exc)) throw;
                }
            }

            // 4) PRIMARY AUTHORITY: Japanese retail stores (appearance/release date + official store series order)
            const QString jpQ = extractJpLookupQuery(it, ev, qBase);
            const QString storeQuery = !jpQ.isEmpty() ? jpQ : qBase;
            bool hasJpStoreHit = false;

            // 4a) DLsite (Maniax doujinshi + DLsite Books commercial manga, RJ/BJ code or JP title)
            std::optional<OnlineHit> dlHit;
            if (!ev.rjCode.isEmpty()) {
                try {
                    dlHit = fetchDlsiteWork(ev.rjCode, false, options.check, options.transport);
                    markSite(QStringLiteral("DLsite"));
                } catch (const OnlineError& exc) {
                    if (isCancelError(exc)) throw;
                }
            }
            if (!dlHit.has_value() && jpQ.size() >= 2) {
                try {
                    const auto dlHits = searchDlsite(jpQ, 4, options.check, options.transport);
                    markSite(QStringLiteral("DLsite"));
                    dlHit = pickRelevantOrderHit(dlHits, it, jpQ, options.verifier);
                } catch (const OnlineError& exc) {
                    if (isCancelError(exc)) throw;
                }
            }
            if (!dlHit.has_value() && options.queryJpStores && jpQ.size() >= 2) {
                try {
                    const auto dlBookHits = searchDlsiteBooks(jpQ, 4, options.check, options.transport);
                    markSite(QStringLiteral("DLsite Books"));
                    dlHit = pickRelevantOrderHit(dlBookHits, it, jpQ, options.verifier);
                } catch (const OnlineError& exc) {
                    if (isCancelError(exc)) throw;
                }
            }
            if (dlHit.has_value()) {
                hasJpStoreHit = true;
                SourceFinding sf;
                sf.sourceId = QStringLiteral("dlsite");
                sf.sourceLabel = sourceMetaForId(sf.sourceId).label;
                sf.date = dlHit->date;
                sf.series = dlHit->series;
                sf.title = dlHit->title;
                sf.titleJp = dlHit->titleJp;
                sf.author = dlHit->author;
                sf.rjCode = dlHit->rjCode;
                sf.url = dlHit->url;
                sf.note = dlHit->rjCode;
                ev.findings.insert(sf.sourceId, std::move(sf));
                if (!dlHit->rjCode.isEmpty()) ev.rjCode = dlHit->rjCode;
                if (!dlHit->series.isEmpty()) ev.seriesName = dlHit->series;
                if (!dlHit->titleJp.isEmpty() && ev.titleJp.isEmpty()) ev.titleJp = dlHit->titleJp;
                if (!dlHit->seriesUrl.isEmpty() && !discoveredDlsiteSeriesUrls.contains(dlHit->seriesUrl)) {
                    discoveredDlsiteSeriesUrls.append(dlHit->seriesUrl);
                }
                newTags.append(dlHit->tags);
                if (!dlHit->url.isEmpty()) newSourceUrl = dlHit->url;
            }

            // 4b) BookWalker JP (major Japanese digital manga store — release date + official series page)
            if (!hasJpStoreHit && (options.queryJpStores || options.queryBookWalker) && storeQuery.size() >= 2) {
                try {
                    const auto bwHits = searchBookWalkerJp(storeQuery, 4, options.check, options.transport);
                    markSite(QStringLiteral("BookWalker JP"));
                    if (const auto bestBw = pickRelevantOrderHit(bwHits, it, jpQ, options.verifier); bestBw.has_value()) {
                        hasJpStoreHit = true;
                        SourceFinding sf;
                        sf.sourceId = QStringLiteral("bookwalker");
                        sf.sourceLabel = sourceMetaForId(sf.sourceId).label;
                        sf.date = bestBw->date;
                        sf.series = bestBw->series;
                        sf.title = bestBw->title;
                        sf.titleJp = bestBw->titleJp;
                        sf.author = bestBw->author;
                        sf.url = bestBw->url;
                        ev.findings.insert(sf.sourceId, std::move(sf));
                        if (!bestBw->series.isEmpty() && ev.seriesName.isEmpty()) ev.seriesName = bestBw->series;
                        if (!bestBw->titleJp.isEmpty() && ev.titleJp.isEmpty()) ev.titleJp = bestBw->titleJp;
                        if (!bestBw->seriesUrl.isEmpty() &&
                            !discoveredBookWalkerSeriesUrls.contains(bestBw->seriesUrl)) {
                            discoveredBookWalkerSeriesUrls.append(bestBw->seriesUrl);
                        }
                        if (!bestBw->url.isEmpty()) newSourceUrl = bestBw->url;
                    }
                } catch (const OnlineError& exc) {
                    if (isCancelError(exc)) throw;
                }
            }

            // 4c) Rakuten Kobo JP (numbered JP e-book series + release dates)
            if (!hasJpStoreHit && options.queryJpStores && storeQuery.size() >= 2) {
                try {
                    const auto koboHits = searchKoboJp(storeQuery, 4, options.check, options.transport);
                    markSite(QStringLiteral("Rakuten Kobo JP"));
                    if (const auto bestKobo = pickRelevantOrderHit(koboHits, it, jpQ, options.verifier); bestKobo.has_value()) {
                        hasJpStoreHit = true;
                        SourceFinding sf;
                        sf.sourceId = QStringLiteral("kobo");
                        sf.sourceLabel = sourceMetaForId(sf.sourceId).label;
                        sf.date = bestKobo->date;
                        sf.series = bestKobo->series;
                        sf.title = bestKobo->title;
                        sf.titleJp = bestKobo->titleJp;
                        sf.author = bestKobo->author;
                        sf.url = bestKobo->url;
                        ev.findings.insert(sf.sourceId, std::move(sf));
                        if (!bestKobo->titleJp.isEmpty() && ev.titleJp.isEmpty()) ev.titleJp = bestKobo->titleJp;
                        if (!bestKobo->seriesUrl.isEmpty() &&
                            !discoveredKoboSeriesUrls.contains(bestKobo->seriesUrl)) {
                            discoveredKoboSeriesUrls.append(bestKobo->seriesUrl);
                        }
                        if (!bestKobo->url.isEmpty()) newSourceUrl = bestKobo->url;
                    }
                } catch (const OnlineError& exc) {
                    if (isCancelError(exc)) throw;
                }
            }

            // 4d) DoujinLabo (FANZA catalog mirror accessible without JP VPN)
            if (!hasJpStoreHit && options.queryJpStores && storeQuery.size() >= 2) {
                try {
                    const auto dlLaboHits = searchDoujinLabo(storeQuery, 4, options.check, options.transport);
                    markSite(QStringLiteral("DoujinLabo / FANZA"));
                    if (const auto bestLabo = pickRelevantOrderHit(dlLaboHits, it, jpQ, options.verifier); bestLabo.has_value()) {
                        hasJpStoreHit = true;
                        SourceFinding sf;
                        sf.sourceId = QStringLiteral("doujinlabo");
                        sf.sourceLabel = sourceMetaForId(sf.sourceId).label;
                        sf.date = bestLabo->date;
                        sf.title = bestLabo->title;
                        sf.titleJp = bestLabo->titleJp;
                        sf.author = bestLabo->author;
                        sf.url = bestLabo->url;
                        ev.findings.insert(sf.sourceId, std::move(sf));
                        if (!bestLabo->titleJp.isEmpty() && ev.titleJp.isEmpty()) ev.titleJp = bestLabo->titleJp;
                        if (!bestLabo->url.isEmpty()) newSourceUrl = bestLabo->url;
                    }
                } catch (const OnlineError& exc) {
                    if (isCancelError(exc)) throw;
                }
            }

            // 4e) Melonbooks (major Japanese print/digital doujinshi & manga retailer)
            if (!hasJpStoreHit && options.queryJpStores && storeQuery.size() >= 2) {
                try {
                    const auto melHits = searchMelonbooks(storeQuery, 4, options.check, options.transport);
                    markSite(QStringLiteral("Melonbooks"));
                    if (const auto bestMel = pickRelevantOrderHit(melHits, it, jpQ, options.verifier); bestMel.has_value()) {
                        hasJpStoreHit = true;
                        SourceFinding sf;
                        sf.sourceId = QStringLiteral("melonbooks");
                        sf.sourceLabel = sourceMetaForId(sf.sourceId).label;
                        sf.date = bestMel->date;
                        sf.title = bestMel->title;
                        sf.titleJp = bestMel->titleJp;
                        sf.author = bestMel->author;
                        sf.url = bestMel->url;
                        ev.findings.insert(sf.sourceId, std::move(sf));
                        if (!bestMel->titleJp.isEmpty() && ev.titleJp.isEmpty()) ev.titleJp = bestMel->titleJp;
                        if (!bestMel->url.isEmpty()) newSourceUrl = bestMel->url;
                    }
                } catch (const OnlineError& exc) {
                    if (isCancelError(exc)) throw;
                }
            }

            // 5) AniList fallback (only when no Japanese retail store matched)
            if (!hasJpStoreHit && !qBase.isEmpty() && ev.eventLabel.isEmpty()) {
                try {
                    const auto alHits = searchAniList(qBase, 3, options.check, options.transport);
                    markSite(QStringLiteral("AniList"));
                    if (const auto bestAl = pickRelevantOrderHit(alHits, it, ev.titleJp, options.verifier); bestAl.has_value()) {
                        SourceFinding sf;
                        sf.sourceId = QStringLiteral("anilist");
                        sf.sourceLabel = sourceMetaForId(sf.sourceId).label;
                        sf.date = bestAl->date;
                        sf.title = bestAl->title;
                        sf.titleJp = bestAl->titleJp;
                        sf.author = bestAl->author;
                        sf.url = bestAl->url;
                        sf.relations = bestAl->extra;
                        ev.findings.insert(sf.sourceId, std::move(sf));
                        if (!bestAl->titleJp.isEmpty() && ev.titleJp.isEmpty()) ev.titleJp = bestAl->titleJp;
                        newTags.append(bestAl->tags);
                    }
                } catch (const OnlineError& exc) {
                    if (isCancelError(exc)) throw;
                }
            }

            // 5b) Optional MangaUpdates commercial fallback
            if (!hasJpStoreHit && options.queryMangaUpdates && !qBase.isEmpty()) {
                try {
                    const auto muHits = searchMangaUpdates(qBase, 4, options.check, options.transport);
                    markSite(QStringLiteral("MangaUpdates"));
                    if (const auto bestMu = pickRelevantOrderHit(muHits, it, ev.titleJp, options.verifier); bestMu.has_value()) {
                        SourceFinding sf;
                        sf.sourceId = QStringLiteral("mangaupdates");
                        sf.sourceLabel = sourceMetaForId(sf.sourceId).label;
                        sf.date = bestMu->date;
                        sf.title = bestMu->title;
                        sf.titleJp = bestMu->titleJp;
                        sf.author = bestMu->author;
                        sf.url = bestMu->url;
                        ev.findings.insert(sf.sourceId, std::move(sf));
                        if (!bestMu->titleJp.isEmpty() && ev.titleJp.isEmpty()) ev.titleJp = bestMu->titleJp;
                        newTags.append(bestMu->tags);
                    }
                } catch (const OnlineError& exc) {
                    if (isCancelError(exc)) throw;
                }
            }
        } catch (const OnlineError&) {
            evidenceMap.insert(it.uid, std::move(ev));
            stoppedEarly = true;
            break;
        } catch (const diag::CancelledError&) {
            evidenceMap.insert(it.uid, std::move(ev));
            stoppedEarly = true;
            break;
        }

        // Persist newly discovered metadata immediately
        const QString offDate = ev.bestOfficialDate().first;
        if (store != nullptr &&
            (!ev.titleJp.isEmpty() || !ev.rjCode.isEmpty() || !ev.seriesName.isEmpty() ||
             !newTags.isEmpty() || !offDate.isEmpty())) {
            QStringList rawTags;
            if (metaPtr != nullptr && !metaPtr->tags.isEmpty()) rawTags.append(metaPtr->tags);
            rawTags.append(newTags);
            const QStringList mergedTags = normalizeTags(rawTags);

            WorkMetaPatch patch;
            auto pick = [](const QString& cur, const QString& val) -> std::optional<QString> {
                const QString s = !cur.isEmpty() ? cur : val;
                return !s.isEmpty() ? std::optional<QString>(s) : std::nullopt;
            };
            patch.titleJp = pick(metaPtr ? metaPtr->titleJp : QString(), ev.titleJp);
            patch.series = pick(metaPtr ? metaPtr->series : QString(), ev.seriesName);
            patch.releaseDate = pick(metaPtr ? metaPtr->releaseDate : QString(), offDate);
            patch.rjCode = pick(metaPtr ? metaPtr->rjCode : QString(), ev.rjCode);
            patch.sourceUrl = pick(metaPtr ? metaPtr->sourceUrl : QString(), newSourceUrl);
            if (!mergedTags.isEmpty()) patch.tagsList = mergedTags;
            store->saveWorkMeta(it.uid, patch);
        }

        evidenceMap.insert(it.uid, std::move(ev));

        if (idx + 1 < total && options.delayMs > 0) {
            QElapsedTimer timer;
            timer.start();
            while (timer.elapsed() < options.delayMs) {
                try {
                    if (options.check) options.check();
                } catch (const OnlineError&) {
                    stoppedEarly = true;
                    break;
                } catch (const diag::CancelledError&) {
                    stoppedEarly = true;
                    break;
                }
                QThread::msleep(25);
            }
            if (stoppedEarly) break;
        }
    }

    // Fill local evidence for any unchecked items after early stop
    for (const Item& it : items) {
        if (evidenceMap.contains(it.uid)) continue;
        const auto metaIt = metaMap.constFind(it.uid);
        evidenceMap.insert(it.uid, buildLocalEvidence(it, metaIt != metaMap.constEnd() ? &metaIt.value() : nullptr));
    }

    // 6) Official Japanese Retail Store Series Expansion (DLsite SRI, BookWalker JP, Rakuten Kobo JP)
    auto applyStoreSeries = [&](const QString& sourceId, const SeriesListResult& sRes) {
        const QString fallbackSeries = !sRes.title.isEmpty() ? sRes.title : sRes.url;
        for (const Item& it : items) {
            ItemEvidence& ev = evidenceMap[it.uid];
            const int pos = matchSeriesPosition(it, ev, sRes);
            if (pos > 0) {
                const QString dt = (pos - 1 < sRes.dates.size()) ? sRes.dates[pos - 1] : QString();
                SourceFinding sf;
                sf.sourceId = sourceId;
                sf.sourceLabel = sourceMetaForId(sf.sourceId).label;
                sf.date = dt;
                sf.position = pos;
                sf.series = fallbackSeries;
                sf.title = sRes.titles[pos - 1];
                sf.author = sRes.author;
                sf.url = sRes.url;
                sf.note = QStringLiteral("#%1 из %2 (%3)").arg(pos).arg(sRes.titles.size()).arg(fallbackSeries);
                ev.findings.insert(sf.sourceId, std::move(sf));
                if (!sRes.title.isEmpty() && ev.seriesName.isEmpty()) {
                    ev.seriesName = sRes.title;
                }
            }
        }
    };

    if (!discoveredDlsiteSeriesUrls.isEmpty() && !stoppedEarly) {
        if (options.progress) {
            options.progress(total, total + 1,
                             QStringLiteral("Загрузка официального порядка серий DLsite (%1)…")
                                 .arg(discoveredDlsiteSeriesUrls.size()));
        }
        const int limitUrls = std::min<int>(4, static_cast<int>(discoveredDlsiteSeriesUrls.size()));
        for (int i = 0; i < limitUrls; ++i) {
            try {
                if (options.check) options.check();
                const SeriesListResult sRes =
                    fetchDlsiteSeries(discoveredDlsiteSeriesUrls[i], options.check, options.transport);
                markSite(QStringLiteral("DLsite (серии)"));
                applyStoreSeries(QStringLiteral("dlsite_series"), sRes);
            } catch (const OnlineError& exc) {
                if (isCancelError(exc)) {
                    stoppedEarly = true;
                    break;
                }
                continue;
            } catch (const diag::CancelledError&) {
                stoppedEarly = true;
                break;
            }
        }
    }

    if (!discoveredBookWalkerSeriesUrls.isEmpty() && !stoppedEarly) {
        if (options.progress) {
            options.progress(total, total + 1,
                             QStringLiteral("Загрузка официального порядка серий BookWalker JP (%1)…")
                                 .arg(discoveredBookWalkerSeriesUrls.size()));
        }
        const int limitUrls = std::min<int>(4, static_cast<int>(discoveredBookWalkerSeriesUrls.size()));
        for (int i = 0; i < limitUrls; ++i) {
            try {
                if (options.check) options.check();
                const SeriesListResult sRes =
                    fetchBookWalkerSeries(discoveredBookWalkerSeriesUrls[i], options.check, options.transport);
                markSite(QStringLiteral("BookWalker JP (серии)"));
                applyStoreSeries(QStringLiteral("bookwalker_series"), sRes);
            } catch (const OnlineError& exc) {
                if (isCancelError(exc)) {
                    stoppedEarly = true;
                    break;
                }
                continue;
            } catch (const diag::CancelledError&) {
                stoppedEarly = true;
                break;
            }
        }
    }

    if (!discoveredKoboSeriesUrls.isEmpty() && !stoppedEarly) {
        if (options.progress) {
            options.progress(total, total + 1,
                             QStringLiteral("Загрузка официального порядка серий Rakuten Kobo JP (%1)…")
                                 .arg(discoveredKoboSeriesUrls.size()));
        }
        const int limitUrls = std::min<int>(4, static_cast<int>(discoveredKoboSeriesUrls.size()));
        for (int i = 0; i < limitUrls; ++i) {
            try {
                if (options.check) options.check();
                const SeriesListResult sRes =
                    fetchKoboSeries(discoveredKoboSeriesUrls[i], options.check, options.transport);
                markSite(QStringLiteral("Rakuten Kobo JP (серии)"));
                applyStoreSeries(QStringLiteral("kobo_series"), sRes);
            } catch (const OnlineError& exc) {
                if (isCancelError(exc)) {
                    stoppedEarly = true;
                    break;
                }
                continue;
            } catch (const diag::CancelledError&) {
                stoppedEarly = true;
                break;
            }
        }
    }

    if (options.progress) {
        options.progress(total + 1, total + 1, QStringLiteral("Сверка расхождений между сайтами…"));
    }

    OrderReport report = analyzeOrderEvidence(items, evidenceMap, sitesTouched);
    if (stoppedEarly) {
        report.summary = QStringLiteral("Поиск остановлен вручную — показаны уже собранные данные. ") + report.summary;
    }
    if (store != nullptr) {
        store->set(QStringLiteral("builder_order_audit"), JsonValue(report.toAiPayload()));
    }
    return report;
}

// ============================================================================
// Persistent Chronology State (Ranks, Sources & Checked Dates)
// ============================================================================

JsonObject ChronologyState::toJson() const {
    JsonObject ranksObj;
    for (auto it = ranks.constBegin(); it != ranks.constEnd(); ++it) {
        if (!it.key().isEmpty() && it.value() > 0) {
            ranksObj.insert(it.key(), JsonValue(static_cast<qint64>(it.value())));
        }
    }
    JsonObject sourcesObj;
    for (auto it = sources.constBegin(); it != sources.constEnd(); ++it) {
        if (!it.key().isEmpty() && !it.value().isEmpty()) {
            sourcesObj.insert(it.key(), JsonValue(it.value()));
        }
    }
    JsonObject checkedObj;
    for (auto it = checked.constBegin(); it != checked.constEnd(); ++it) {
        if (!it.key().isEmpty() && !it.value().isEmpty()) {
            checkedObj.insert(it.key(), JsonValue(it.value()));
        }
    }
    JsonObject root;
    root.insert(QStringLiteral("ranks"), JsonValue(std::move(ranksObj)));
    root.insert(QStringLiteral("sources"), JsonValue(std::move(sourcesObj)));
    root.insert(QStringLiteral("checked"), JsonValue(std::move(checkedObj)));
    return root;
}

ChronologyState ChronologyState::fromJson(const JsonValue& v) {
    ChronologyState st;
    if (!v.isObject()) return st;
    const JsonObject& root = v.asObject();
    if (const auto* r = root.find(QStringLiteral("ranks")); r != nullptr && r->isObject()) {
        for (const auto& [k, val] : r->asObject().entries()) {
            const int rk = static_cast<int>(val.toInt64(0));
            if (!k.isEmpty() && rk > 0) st.ranks.insert(k, rk);
        }
    }
    if (const auto* s = root.find(QStringLiteral("sources")); s != nullptr && s->isObject()) {
        for (const auto& [k, val] : s->asObject().entries()) {
            const QString sv = val.toString().trimmed();
            if (!k.isEmpty() && !sv.isEmpty()) st.sources.insert(k, sv);
        }
    }
    if (const auto* c = root.find(QStringLiteral("checked")); c != nullptr && c->isObject()) {
        for (const auto& [k, val] : c->asObject().entries()) {
            const QString cv = val.toString().trimmed();
            if (!k.isEmpty() && !cv.isEmpty()) st.checked.insert(k, cv);
        }
    }
    return st;
}

ChronologyState loadChronologyState(const Store& store) {
    const auto val = store.get(QStringLiteral("chronology_state"));
    return val.has_value() ? ChronologyState::fromJson(*val) : ChronologyState{};
}

void saveChronologyState(Store& store, const ChronologyState& state) {
    store.set(QStringLiteral("chronology_state"), JsonValue(state.toJson()));
}

ChronologyState recordOrderReportChronology(Store& store,
                                            const OrderReport& report,
                                            const QStringList& explicitOrderedUids,
                                            const QString& checkedDateIso) {
    ChronologyState st = loadChronologyState(store);
    const QString today = checkedDateIso.trimmed().isEmpty()
                              ? QDate::currentDate().toString(QStringLiteral("yyyy-MM-dd"))
                              : checkedDateIso.trimmed();
    const QStringList& ordered = explicitOrderedUids.isEmpty() ? report.recommendedUids : explicitOrderedUids;
    int rank = 1;
    for (const QString& uid : ordered) {
        if (uid.isEmpty()) continue;
        st.ranks.insert(uid, rank++);
        st.checked.insert(uid, today);
        if (const auto evIt = report.evidence.constFind(uid); evIt != report.evidence.constEnd()) {
            const auto jp = evIt->bestJpStoreDate();
            if (!jp.second.isEmpty()) {
                st.sources.insert(uid, jp.second);
            } else {
                const auto off = evIt->bestOfficialDate();
                if (!off.second.isEmpty()) {
                    st.sources.insert(uid, off.second);
                } else {
                    const auto any = evIt->bestAnyDate();
                    if (!any.second.isEmpty()) {
                        st.sources.insert(uid, any.second);
                    }
                }
            }
        }
    }
    for (const Item& it : report.items) {
        if (!it.uid.isEmpty() && !st.checked.contains(it.uid)) {
            st.checked.insert(it.uid, today);
        }
    }
    saveChronologyState(store, st);
    return st;
}

}  // namespace mma::core
