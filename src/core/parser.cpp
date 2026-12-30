#include "core/parser.hpp"

#include <QHash>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <queue>
#include <tuple>
#include <utility>

namespace mma::core {

namespace {

constexpr bool isPySpace(QChar c) noexcept {
    if (c.isSpace()) {
        return true;
    }
    const char16_t u = c.unicode();
    return u >= 0x001C && u <= 0x001F;
}

bool containsChar(QStringView chars, QChar c) noexcept {
    for (QChar ch : chars) {
        if (ch == c) {
            return true;
        }
    }
    return false;
}

char32_t nextCodePoint(QStringView s, qsizetype& idx) noexcept {
    const QChar c = s[idx++];
    if (c.isHighSurrogate() && idx < s.size() && s[idx].isLowSurrogate()) {
        return QChar::surrogateToUcs4(c, s[idx++]);
    }
    return c.unicode();
}

int compareCanonicalDigits(QStringView a, QStringView b) noexcept {
    if (a.size() != b.size()) {
        return a.size() < b.size() ? -1 : 1;
    }
    for (qsizetype i = 0; i < a.size(); ++i) {
        if (a[i] != b[i]) {
            return a[i].unicode() < b[i].unicode() ? -1 : 1;
        }
    }
    return 0;
}

QStringList splitNormalizedPathParts(const QString& rawName) {
    QString slash = rawName;
    slash.replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (slash.isEmpty()) {
        return {};
    }

    QStringList parts;
    if (slash.startsWith(QLatin1Char('/'))) {
        parts.append(QStringLiteral("\\"));
    }
    const QStringList tokens = slash.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (const QString& tok : tokens) {
        if (tok == QLatin1String(".")) {
            continue;
        }
        parts.append(tok);
    }
    return parts;
}

constexpr auto kRxUnicodeCI =
    QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption;

const QRegularExpression& coverFrontRegex() {
    static const QRegularExpression re(
        QStringLiteral(
            R"(\A(?:0+[\s_.-]*)?(?:(?:front[\s_.-]*)?(?:cover|hyoushi|表紙|обложк[аи])(?:[\s_.-]*0*\d{0,2})?|front|fc)\z)"),
        kRxUnicodeCI);
    return re;
}

const QRegularExpression& coverBackRegex() {
    static const QRegularExpression re(
        QStringLiteral(
            R"(\A(?:z+[\s_.-]*|9+[\s_.-]*|0+[\s_.-]*)?(?:back[\s_.-]*cover|back|rear|ura[\s_.-]*hyoushi|裏表紙|)"
            R"(credits?(?:[\s_.-]*page)?|cred|afterword|atogaki|colophon|奥付|あとがき|)"
            R"(recruit(?:ment)?|staff|tl[\s_.-]*note|end(?:ing)?)(?:[\s_.-]*\d{0,2})?\z)"),
        kRxUnicodeCI);
    return re;
}

const QHash<QString, QString>& langMap() {
    static const QHash<QString, QString> map = {
        {QStringLiteral("en"), QStringLiteral("EN")},
        {QStringLiteral("english"), QStringLiteral("EN")},
        {QStringLiteral("eng"), QStringLiteral("EN")},
        {QStringLiteral("英訳"), QStringLiteral("EN")},
        {QStringLiteral("英語"), QStringLiteral("EN")},
        {QStringLiteral("ru"), QStringLiteral("RU")},
        {QStringLiteral("russian"), QStringLiteral("RU")},
        {QStringLiteral("rus"), QStringLiteral("RU")},
        {QStringLiteral("русский"), QStringLiteral("RU")},
        {QStringLiteral("рус"), QStringLiteral("RU")},
        {QStringLiteral("русская"), QStringLiteral("RU")},
        {QStringLiteral("jp"), QStringLiteral("JA")},
        {QStringLiteral("japanese"), QStringLiteral("JA")},
        {QStringLiteral("ja"), QStringLiteral("JA")},
        {QStringLiteral("jpn"), QStringLiteral("JA")},
        {QStringLiteral("日本語"), QStringLiteral("JA")},
        {QStringLiteral("zh"), QStringLiteral("ZH")},
        {QStringLiteral("chinese"), QStringLiteral("ZH")},
        {QStringLiteral("cn"), QStringLiteral("ZH")},
        {QStringLiteral("中国語"), QStringLiteral("ZH")},
        {QStringLiteral("fr"), QStringLiteral("FR")},
        {QStringLiteral("french"), QStringLiteral("FR")},
        {QStringLiteral("es"), QStringLiteral("ES")},
        {QStringLiteral("spanish"), QStringLiteral("ES")},
        {QStringLiteral("ko"), QStringLiteral("KO")},
        {QStringLiteral("korean"), QStringLiteral("KO")},
    };
    return map;
}

const QSet<QString>& techSet() {
    static const QSet<QString> set = {
        QStringLiteral("decensored"),
        QStringLiteral("uncensored"),
        QStringLiteral("censored"),
        QStringLiteral("digital"),
        QStringLiteral("ongoing"),
        QStringLiteral("finished"),
        QStringLiteral("complete"),
        QStringLiteral("dl版"),
        QStringLiteral("無修正"),
        QStringLiteral("修正"),
        QStringLiteral("mtl"),
        QStringLiteral("web"),
        QStringLiteral("hd"),
        QStringLiteral("raw"),
        QStringLiteral("scan"),
        QStringLiteral("scans"),
        QStringLiteral("fullcolor"),
        QStringLiteral("color"),
    };
    return set;
}

struct MarkEntry {
    QString key;
    int order;
    QString label;
};

const std::vector<MarkEntry>& marksList() {
    static const std::vector<MarkEntry> entries = {
        {QStringLiteral("zenpen"), 1, QStringLiteral("Начало")},
        {QStringLiteral("前編"), 1, QStringLiteral("Начало")},
        {QStringLiteral("chuhen"), 2, QStringLiteral("Середина")},
        {QStringLiteral("中編"), 2, QStringLiteral("Середина")},
        {QStringLiteral("kouhen"), 3, QStringLiteral("Конец")},
        {QStringLiteral("後編"), 3, QStringLiteral("Конец")},
        {QStringLiteral("zoku"), 4, QStringLiteral("Продолжение")},
        {QStringLiteral("続"), 4, QStringLiteral("Продолжение")},
        {QStringLiteral("saishu"), 5, QStringLiteral("Финал")},
        {QStringLiteral("saishuuka"), 5, QStringLiteral("Финал")},
        {QStringLiteral("final"), 5, QStringLiteral("Финал")},
        {QStringLiteral("bangai"), 6, QStringLiteral("Бонус")},
        {QStringLiteral("omake"), 7, QStringLiteral("Омакэ")},
        {QStringLiteral("extra"), 8, QStringLiteral("Экстра")},
        {QStringLiteral("epilogue"), 9, QStringLiteral("Эпилог")},
    };
    return entries;
}

const QStringList& romanList() {
    static const QStringList list = {
        QStringLiteral("I"),    QStringLiteral("II"),   QStringLiteral("III"),  QStringLiteral("IV"),
        QStringLiteral("V"),    QStringLiteral("VI"),   QStringLiteral("VII"),  QStringLiteral("VIII"),
        QStringLiteral("IX"),   QStringLiteral("X"),    QStringLiteral("XI"),   QStringLiteral("XII"),
        QStringLiteral("XIII"), QStringLiteral("XIV"),  QStringLiteral("XV"),   QStringLiteral("XVI"),
        QStringLiteral("XVII"), QStringLiteral("XVIII"), QStringLiteral("XIX"), QStringLiteral("XX"),
    };
    return list;
}

QString numPattern() {
    return QStringLiteral(R"(\d{1,7}(?:[.,]\d{1,5})?[a-zа-я]?)");
}

QString rangePattern() {
    const QString n = numPattern();
    return QStringLiteral("(%1)(?:\\s*[-–—~]\\s*(%1))?").arg(n);
}

const QRegularExpression& rangeFullRegex() {
    static const QRegularExpression re(QStringLiteral("\\A") + rangePattern() + QStringLiteral("\\z"), kRxUnicodeCI);
    return re;
}

const QRegularExpression& partRegex() {
    static const QRegularExpression re(
        QStringLiteral(R"((?:^|[\s_.,-])(?:chapters?|chap|ch|глав[аы]?|гл|part|часть|#)\.?[\s_]*)") +
            rangePattern() + QStringLiteral(R"(\s*\z)"),
        kRxUnicodeCI);
    return re;
}

const QRegularExpression& jpRegex() {
    static const QRegularExpression re(
        QStringLiteral(R"(第\s*)") + rangePattern() + QStringLiteral(R"(\s*[話章]\s*\z)"),
        kRxUnicodeCI);
    return re;
}

const QRegularExpression& chapterTagFullRegex() {
    static const QRegularExpression re(
        QStringLiteral(R"(\A(?:(?:chapters?|chap|ch|глав[аы]?|гл|part|часть|#)\.?[\s_]*)") +
            rangePattern() + QStringLiteral(R"(|第\s*)") + rangePattern() +
            QStringLiteral(R"(\s*[話章])\z)"),
        kRxUnicodeCI);
    return re;
}

const QRegularExpression& rjRegex() {
    static const QRegularExpression re(QStringLiteral(R"(RJ\d{6,8}(?!\d))"), kRxUnicodeCI);
    return re;
}

const QRegularExpression& rjFullRegex() {
    static const QRegularExpression re(QStringLiteral(R"(\ARJ\d{6,8}\z)"), kRxUnicodeCI);
    return re;
}

const QRegularExpression& gidFullRegex() {
    // Old Manga Harvester Studio 1.2.0 numeric gallery ID: 5-10 ASCII digits (preserves 3-digit artist names like [774])
    static const QRegularExpression re(QStringLiteral(R"(\A[0-9]{5,10}\z)"));
    return re;
}

const QRegularExpression& teamRegex() {
    static const QRegularExpression re(
        QStringLiteral(R"(\A(?:перевод(?:чик|чики)?|группа перевода|translated by|translation|translator|scanlation)\s*[:=–—-]?\s+(.+)\z)"),
        kRxUnicodeCI);
    return re;
}

QString primaryAlias(const QString& text) {
    const qsizetype pipe = text.indexOf(QLatin1Char('|'));
    if (pipe >= 0) {
        const QString left = text.left(pipe).trimmed();
        if (!left.isEmpty()) {
            return left;
        }
    }
    return text.trimmed();
}

bool isPureAsciiDecimal(QStringView s) noexcept {
    if (s.isEmpty()) {
        return false;
    }
    for (QChar c : s) {
        if (c < QLatin1Char('0') || c > QLatin1Char('9')) {
            return false;
        }
    }
    return true;
}

QString extractChapterFromTag(const QString& tagText) {
    const QString trimmed = norm(tagText);
    const QRegularExpressionMatch m = chapterTagFullRegex().match(trimmed);
    if (!m.hasMatch()) {
        return {};
    }
    QString a = m.captured(1);
    QString b = m.captured(2);
    if (a.isEmpty()) {
        a = m.captured(3);
        b = m.captured(4);
    }
    const QString joined = b.isEmpty() ? a : (a + QLatin1Char('-') + b);
    return cleanNumber(joined);
}

QString extractPartMarkerFromTag(const QString& tagText) {
    const QString k = key(tagText);
    if (k == QLatin1String("zenpen") || k == QLatin1String("chuhen") || k == QLatin1String("kouhen") ||
        k == QStringLiteral("前編") || k == QStringLiteral("中編") || k == QStringLiteral("後編")) {
        return k;
    }
    return {};
}

QString collapseSpaces(const QString& text) {
    static const QRegularExpression reMultiSpace(QStringLiteral(R"(\s{2,})"));
    QString out = text;
    out.replace(reMultiSpace, QStringLiteral(" "));
    return out.trimmed();
}

bool extractMiddlePartMarker(QString& p, QString& markerOut) {
    // 1. Parenthesized part marker anywhere, e.g. "Title (Zenpen) Subtitle" or "Title (前編)"
    static const QRegularExpression reParen(
        QStringLiteral(R"(\s*\((zenpen|chuhen|kouhen|前編|中編|後編)\)\s*)"),
        kRxUnicodeCI);
    const QRegularExpressionMatch mp = reParen.match(p);
    if (mp.hasMatch()) {
        markerOut = key(mp.captured(1));
        QString before = p.left(mp.capturedStart());
        QString after = p.mid(mp.capturedEnd());
        if (!before.isEmpty() && !after.isEmpty()) {
            p = before + QLatin1Char(' ') + after;
        } else {
            p = before + after;
        }
        p = collapseSpaces(p);
        return true;
    }

    // 2. Standalone Latin Zenpen/Chuhen/Kouhen inside title (not inside another alphanumeric word)
    static const QRegularExpression reLatin(
        QStringLiteral(R"((?<![A-Za-z0-9])(zenpen|chuhen|kouhen)(?![A-Za-z0-9]))"),
        kRxUnicodeCI);
    const QRegularExpressionMatch ml = reLatin.match(p);
    if (ml.hasMatch()) {
        markerOut = key(ml.captured(1));
        QString before = p.left(ml.capturedStart());
        QString after = p.mid(ml.capturedEnd());
        // Clean duplicate separator like "Title - Zenpen - Subtitle" -> "Title - Subtitle"
        static const QRegularExpression reTrailSep(QStringLiteral(R"([\s_]+([-–—~/:])[\s_]*\z)"));
        static const QRegularExpression reLeadSep(QStringLiteral(R"(\A[\s_]*([-–—~/:])[\s_]+)"));
        const QRegularExpressionMatch tb = reTrailSep.match(before);
        const QRegularExpressionMatch la = reLeadSep.match(after);
        if (tb.hasMatch() && la.hasMatch()) {
            before = before.left(tb.capturedStart());
            p = before + QLatin1Char(' ') + after.trimmed();
        } else if (before.trimmed().isEmpty()) {
            p = after;
        } else if (after.trimmed().isEmpty()) {
            p = before;
        } else {
            p = before + QLatin1Char(' ') + after;
        }
        p = collapseSpaces(p);
        return true;
    }

    // 3. Japanese 前編 / 中編 / 後編 inside title
    static const QRegularExpression reJpMark(QStringLiteral(R"((前編|中編|後編))"));
    const QRegularExpressionMatch mj = reJpMark.match(p);
    if (mj.hasMatch()) {
        markerOut = mj.captured(1);
        QString before = p.left(mj.capturedStart());
        QString after = p.mid(mj.capturedEnd());
        if (!before.isEmpty() && !after.isEmpty() && !isPySpace(before.back()) && !isPySpace(after.front())) {
            p = before + QLatin1Char(' ') + after;
        } else {
            p = before + after;
        }
        p = collapseSpaces(p);
        return true;
    }

    return false;
}

void splitAuthorCircleArtist(const QString& author, QString& circle, QString& artist) {
    static const QRegularExpression rePair(QStringLiteral(R"(\A(.*?)\s*\((.+)\)\z)"));
    const QRegularExpressionMatch m = rePair.match(author);
    if (m.hasMatch()) {
        circle = m.captured(1).trimmed();
        artist = m.captured(2).trimmed();
    } else {
        circle.clear();
        artist = author;
    }
}

void appendUniqueTranslator(QStringList& translators, const QString& candidate) {
    const QString cleaned = candidate.trimmed();
    if (!cleaned.isEmpty() && !translators.contains(cleaned)) {
        translators.append(cleaned);
    }
}

}  // namespace

int compareCodePoints(QStringView a, QStringView b) noexcept {
    qsizetype ia = 0;
    qsizetype ib = 0;
    const qsizetype na = a.size();
    const qsizetype nb = b.size();
    while (ia < na && ib < nb) {
        const char32_t ca = nextCodePoint(a, ia);
        const char32_t cb = nextCodePoint(b, ib);
        if (ca != cb) {
            return ca < cb ? -1 : 1;
        }
    }
    if (ia == na && ib == nb) {
        return 0;
    }
    return ia == na ? -1 : 1;
}

QString stripChars(QStringView value, QStringView chars) {
    qsizetype start = 0;
    qsizetype end = value.size();
    while (start < end && containsChar(chars, value[start])) {
        ++start;
    }
    while (end > start && containsChar(chars, value[end - 1])) {
        --end;
    }
    return value.sliced(start, end - start).toString();
}

QString lstripChars(QStringView value, QStringView chars) {
    qsizetype start = 0;
    const qsizetype end = value.size();
    while (start < end && containsChar(chars, value[start])) {
        ++start;
    }
    return value.sliced(start, end - start).toString();
}

QString rstripChars(QStringView value, QStringView chars) {
    qsizetype end = value.size();
    while (end > 0 && containsChar(chars, value[end - 1])) {
        --end;
    }
    return value.sliced(0, end).toString();
}

QString norm(const QString& value) {
    const QString nfkc = value.normalized(QString::NormalizationForm_KC);
    qsizetype start = 0;
    qsizetype end = nfkc.size();
    while (start < end && isPySpace(nfkc[start])) {
        ++start;
    }
    while (end > start && isPySpace(nfkc[end - 1])) {
        --end;
    }
    return nfkc.sliced(start, end - start);
}

QString casefold(const QString& value) {
    QString out;
    out.reserve(value.size());
    qsizetype i = 0;
    const qsizetype n = value.size();
    while (i < n) {
        const char32_t cp = nextCodePoint(value, i);
        switch (cp) {
            case 0x00DF:  // ß
            case 0x1E9E:  // ẞ
                out.append(u"ss");
                continue;
            case 0x0130:  // İ
                out.append(u"i\u0307");
                continue;
            case 0x0149:  // ŉ
                out.append(u"\u02BCn");
                continue;
            case 0x01F0:  // ǰ
                out.append(u"j\u030C");
                continue;
            case 0x0390:  // ΐ
                out.append(u"\u03B9\u0308\u0301");
                continue;
            case 0x03B0:  // ΰ
                out.append(u"\u03C5\u0308\u0301");
                continue;
            case 0x1E96:  // ẖ
                out.append(u"h\u0331");
                continue;
            case 0x1E97:  // ẗ
                out.append(u"t\u0308");
                continue;
            case 0x1E98:  // ẘ
                out.append(u"w\u030A");
                continue;
            case 0x1E99:  // ẙ
                out.append(u"y\u030A");
                continue;
            case 0x1E9A:  // ẚ
                out.append(u"a\u02BE");
                continue;
            default:
                break;
        }
        const char32_t folded = QChar::toCaseFolded(cp);
        if (folded <= 0xFFFF) {
            out.append(QChar(static_cast<char16_t>(folded)));
        } else {
            out.append(QChar::highSurrogate(folded));
            out.append(QChar::lowSurrogate(folded));
        }
    }
    return out;
}

QString key(const QString& value) {
    const QString folded = casefold(norm(value));
    QString collapsed;
    collapsed.reserve(folded.size());
    bool inToken = false;
    for (QChar c : folded) {
        if (isPySpace(c)) {
            if (inToken) {
                collapsed.append(QLatin1Char(' '));
                inToken = false;
            }
        } else {
            collapsed.append(c);
            inToken = true;
        }
    }
    return stripChars(collapsed, QStringView(u" ._-"));
}

QString pathStem(QStringView filename) {
    const qsizetype dot = filename.lastIndexOf(QLatin1Char('.'));
    if (dot <= 0 || dot >= filename.size() - 1) {
        return filename.toString();
    }
    bool allDotsBefore = true;
    for (qsizetype i = 0; i < dot; ++i) {
        if (filename[i] != QLatin1Char('.')) {
            allDotsBefore = false;
            break;
        }
    }
    if (allDotsBefore) {
        return filename.toString();
    }
    return filename.sliced(0, dot).toString();
}

bool NaturalKey::operator==(const NaturalKey& other) const noexcept {
    return (*this <=> other) == std::strong_ordering::equal;
}

std::strong_ordering NaturalKey::operator<=>(const NaturalKey& other) const noexcept {
    const std::size_t n = std::min(parts.size(), other.parts.size());
    for (std::size_t i = 0; i < n; ++i) {
        const int cmp = (i % 2 == 0)
                            ? compareCodePoints(parts[i], other.parts[i])
                            : compareCanonicalDigits(parts[i], other.parts[i]);
        if (cmp != 0) {
            return cmp < 0 ? std::strong_ordering::less : std::strong_ordering::greater;
        }
    }
    if (parts.size() != other.parts.size()) {
        return parts.size() < other.parts.size() ? std::strong_ordering::less
                                                 : std::strong_ordering::greater;
    }
    const int rawCmp = compareCodePoints(raw, other.raw);
    if (rawCmp < 0) {
        return std::strong_ordering::less;
    }
    if (rawCmp > 0) {
        return std::strong_ordering::greater;
    }
    return std::strong_ordering::equal;
}

NaturalKey natural(const QString& name) {
    NaturalKey result;
    result.raw = name;

    const QString folded = casefold(norm(name));
    QString textChunk;
    QString digitChunk;
    bool inDigits = false;

    auto flushDigits = [&]() {
        qsizetype nz = 0;
        while (nz + 1 < digitChunk.size() && digitChunk[nz] == QLatin1Char('0')) {
            ++nz;
        }
        result.parts.push_back(digitChunk.sliced(nz));
        digitChunk.clear();
    };

    for (QChar c : folded) {
        const int dv = c.digitValue();
        if (dv >= 0) {
            if (!inDigits) {
                result.parts.push_back(textChunk);
                textChunk.clear();
                inDigits = true;
            }
            digitChunk.append(QChar(static_cast<char16_t>('0' + dv)));
        } else {
            if (inDigits) {
                flushDigits();
                inDigits = false;
            }
            textChunk.append(c);
        }
    }
    if (inDigits) {
        flushDigits();
        result.parts.push_back(QString());
    } else {
        result.parts.push_back(textChunk);
    }
    return result;
}

bool PageSortKey::operator==(const PageSortKey& other) const noexcept {
    return (*this <=> other) == std::strong_ordering::equal;
}

std::strong_ordering PageSortKey::operator<=>(const PageSortKey& other) const noexcept {
    const std::size_t n = std::min(dirs.size(), other.dirs.size());
    for (std::size_t i = 0; i < n; ++i) {
        const auto cmp = dirs[i] <=> other.dirs[i];
        if (cmp != std::strong_ordering::equal) {
            return cmp;
        }
    }
    if (dirs.size() != other.dirs.size()) {
        return dirs.size() < other.dirs.size() ? std::strong_ordering::less
                                               : std::strong_ordering::greater;
    }
    if (bucket != other.bucket) {
        return bucket < other.bucket ? std::strong_ordering::less : std::strong_ordering::greater;
    }
    return fileKey <=> other.fileKey;
}

PageSortKey pageSortKey(const QString& name) {
    PageSortKey result;
    const QStringList parts = splitNormalizedPathParts(name);
    QString filename = name;
    if (!parts.isEmpty()) {
        result.dirs.reserve(static_cast<std::size_t>(parts.size() - 1));
        for (qsizetype i = 0; i < parts.size() - 1; ++i) {
            result.dirs.push_back(natural(parts[i]));
        }
        filename = parts.last();
    }

    const QString stem = stripChars(norm(pathStem(filename)), QStringView(u" _-."));
    if (coverBackRegex().match(stem).hasMatch()) {
        result.bucket = 2;
    } else if (coverFrontRegex().match(stem).hasMatch()) {
        result.bucket = 0;
    } else {
        result.bucket = 1;
    }
    result.fileKey = natural(filename);
    return result;
}

bool pageSortLess(const QString& a, const QString& b) {
    return pageSortKey(a) < pageSortKey(b);
}

QStringList sortPageNames(QStringList names) {
    std::stable_sort(names.begin(), names.end(), pageSortLess);
    return names;
}

QString canonicalTitle(const QString& value) {
    static const QRegularExpression reNonWord(QStringLiteral(R"([\W_]+)"),
                                              QRegularExpression::UseUnicodePropertiesOption);
    QString k = key(value);
    k.replace(QStringLiteral("ū"), QStringLiteral("uu"));
    k.replace(QStringLiteral("ō"), QStringLiteral("ou"));
    k.remove(reNonWord);
    return k;
}

QString cleanAuthorName(const QString& author) {
    const QString text = norm(author);
    if (text.isEmpty()) {
        return {};
    }
    if (!text.contains(QLatin1Char('(')) && text.contains(QLatin1Char(','))) {
        QStringList parts;
        QSet<QString> keys;
        for (const QString& rawPart : text.split(QLatin1Char(','))) {
            const QString trimmed = rawPart.trimmed();
            if (!trimmed.isEmpty()) {
                parts.append(trimmed);
                keys.insert(key(trimmed));
            }
        }
        if (parts.size() >= 2 && keys.size() == 1) {
            return parts.first();
        }
    }
    return text;
}

QString extractArtist(const QString& author) {
    const QString text = cleanAuthorName(author);
    if (text.isEmpty()) {
        return {};
    }
    static const QRegularExpression rePair(QStringLiteral(R"(\A(.+?)\s*\(([^()]+)\)\z)"));
    const QRegularExpressionMatch pair = rePair.match(text);
    if (pair.hasMatch()) {
        return primaryAlias(pair.captured(2).trimmed());
    }
    if (text.contains(QLatin1Char(','))) {
        QStringList parts;
        for (const QString& rawPart : text.split(QLatin1Char(','))) {
            const QString trimmed = rawPart.trimmed();
            if (!trimmed.isEmpty()) {
                parts.append(trimmed);
            }
        }
        if (parts.size() == 2) {
            return primaryAlias(parts.first());
        }
    }
    if (text.contains(QLatin1Char('|'))) {
        return primaryAlias(text);
    }
    return text;
}

QString canonicalAuthorKey(const QString& author) {
    return key(extractArtist(author));
}

double sequenceMatcherRatio(QStringView a, QStringView b) {
    const qsizetype na = a.size();
    const qsizetype nb = b.size();
    if (na == 0 && nb == 0) {
        return 1.0;
    }
    if (na == 0 || nb == 0) {
        return 0.0;
    }

    QHash<char16_t, std::vector<qsizetype>> b2j;
    for (qsizetype j = 0; j < nb; ++j) {
        b2j[b[j].unicode()].push_back(j);
    }

    auto findLongestMatch = [&](qsizetype alo, qsizetype ahi, qsizetype blo, qsizetype bhi) {
        qsizetype besti = alo;
        qsizetype bestj = blo;
        qsizetype bestsize = 0;
        QHash<qsizetype, qsizetype> j2len;
        for (qsizetype i = alo; i < ahi; ++i) {
            QHash<qsizetype, qsizetype> newj2len;
            const auto it = b2j.constFind(a[i].unicode());
            if (it != b2j.constEnd()) {
                for (qsizetype j : it.value()) {
                    if (j < blo) {
                        continue;
                    }
                    if (j >= bhi) {
                        break;
                    }
                    const qsizetype k = j2len.value(j - 1, 0) + 1;
                    newj2len.insert(j, k);
                    if (k > bestsize) {
                        besti = i - k + 1;
                        bestj = j - k + 1;
                        bestsize = k;
                    }
                }
            }
            j2len = std::move(newj2len);
        }
        return std::tuple<qsizetype, qsizetype, qsizetype>{besti, bestj, bestsize};
    };

    std::queue<std::tuple<qsizetype, qsizetype, qsizetype, qsizetype>> queue;
    queue.emplace(0, na, 0, nb);
    qsizetype matches = 0;
    while (!queue.empty()) {
        const auto [alo, ahi, blo, bhi] = queue.front();
        queue.pop();
        const auto [i, j, k] = findLongestMatch(alo, ahi, blo, bhi);
        if (k > 0) {
            matches += k;
            if (alo < i && blo < j) {
                queue.emplace(alo, i, blo, j);
            }
            if (i + k < ahi && j + k < bhi) {
                queue.emplace(i + k, ahi, j + k, bhi);
            }
        }
    }
    return (2.0 * static_cast<double>(matches)) / static_cast<double>(na + nb);
}

bool similarTitles(const QString& a, const QString& b) {
    const QString ca = canonicalTitle(a);
    const QString cb = canonicalTitle(b);
    if (ca.isEmpty() || cb.isEmpty()) {
        return false;
    }
    if (ca == cb) {
        return true;
    }
    static const QRegularExpression reTrailDigits(QStringLiteral(R"(\A(.+?)([0-9]+)?\z)"));
    const QRegularExpressionMatch ma = reTrailDigits.match(ca);
    const QRegularExpressionMatch mb = reTrailDigits.match(cb);
    const QString digA = ma.hasMatch() ? ma.captured(2) : QString();
    const QString digB = mb.hasMatch() ? mb.captured(2) : QString();
    if (digA != digB) {
        return false;
    }
    const QString& shorter = (ca.size() <= cb.size()) ? ca : cb;
    const QString& longer = (ca.size() <= cb.size()) ? cb : ca;
    if (shorter.size() >= 24 && longer.startsWith(shorter)) {
        return true;
    }
    if (shorter.size() >= 12 && sequenceMatcherRatio(ca, cb) >= 0.92) {
        return true;
    }
    return false;
}

bool NumberComponent::operator==(const NumberComponent& other) const noexcept {
    return (*this <=> other) == std::strong_ordering::equal;
}

std::strong_ordering NumberComponent::operator<=>(const NumberComponent& other) const noexcept {
    if (first != other.first) {
        return first < other.first ? std::strong_ordering::less : std::strong_ordering::greater;
    }
    if (dotInt != other.dotInt) {
        return dotInt < other.dotInt ? std::strong_ordering::less : std::strong_ordering::greater;
    }
    const int dc = compareCodePoints(dotRaw, other.dotRaw);
    if (dc != 0) {
        return dc < 0 ? std::strong_ordering::less : std::strong_ordering::greater;
    }
    const int lc = compareCodePoints(letter, other.letter);
    if (lc != 0) {
        return lc < 0 ? std::strong_ordering::less : std::strong_ordering::greater;
    }
    return std::strong_ordering::equal;
}

NumberComponent component(const QString& num) {
    static const QRegularExpression reComp(QStringLiteral(R"(\A(\d+)(?:[.,](\d+))?([a-zа-я]?)\z)"),
                                           kRxUnicodeCI);
    const QRegularExpressionMatch m = reComp.match(casefold(num));
    if (!m.hasMatch()) {
        return {};
    }
    NumberComponent c;
    c.first = m.captured(1).toLongLong();
    c.dotRaw = m.captured(2);
    c.dotInt = c.dotRaw.isEmpty() ? 0 : c.dotRaw.toLongLong();
    c.letter = m.captured(3);
    return c;
}

NumberKey numberKey(const QString& value) {
    if (value.isEmpty()) {
        return {};
    }
    NumberKey out;
    for (const QString& part : value.split(QLatin1Char('-'))) {
        out.push_back(component(part));
    }
    return out;
}

QString cleanNumber(const QString& text) {
    const QRegularExpressionMatch m = rangeFullRegex().match(norm(text));
    if (!m.hasMatch()) {
        return {};
    }
    QString a = m.captured(1);
    QString b = m.captured(2);
    if (!b.isEmpty()) {
        if (!isPureAsciiDecimal(a) || !isPureAsciiDecimal(b)) {
            return {};
        }
        bool okA = false;
        bool okB = false;
        const qint64 ia = a.toLongLong(&okA);
        const qint64 ib = b.toLongLong(&okB);
        if (!okA || !okB || ia >= ib) {
            return {};
        }
    }
    a.replace(QLatin1Char(','), QLatin1Char('.'));
    if (b.isEmpty()) {
        return a;
    }
    b.replace(QLatin1Char(','), QLatin1Char('.'));
    return a + QLatin1Char('-') + b;
}

QString lookupLang(const QString& rawTag) {
    return langMap().value(key(rawTag));
}

bool isTechTag(const QString& rawTag) {
    return techSet().contains(key(rawTag));
}

std::optional<MarkerInfo> lookupMarker(const QString& markerKey) {
    const QString k = key(markerKey);
    for (const auto& entry : marksList()) {
        if (entry.key == k) {
            return MarkerInfo{entry.order, entry.label};
        }
    }
    return std::nullopt;
}

QStringList findRjCodes(const QString& text) {
    QStringList out;
    QRegularExpressionMatchIterator it = rjRegex().globalMatch(text);
    while (it.hasNext()) {
        out.append(it.next().captured(0).toUpper());
    }
    return out;
}

Parsed parse(const QString& raw, bool nested) {
    QString s = norm(raw);
    s.replace(QChar(0x3010), QLatin1Char('['));  // 【
    s.replace(QChar(0x3011), QLatin1Char(']'));  // 】

    Parsed out;
    out.raw = raw;
    out.codes = findRjCodes(s);

    QStringList translators;
    QString bracketNumber;
    QString bracketMarker;

    static const QRegularExpression reEventLead(
        QStringLiteral(R"(\A(\([^()]{1,60}\))[\s_]+(\[(?:[^\[\]]+\]|[^\[\]()]{1,80}\([^()]{1,80}\)[\s_]+\S)))"));
    static const QRegularExpression reFirstBracket(QStringLiteral(R"(\A\[([^\[\]]+)\][\s_]*)"));
    static const QRegularExpression reUnclosedPair(
        QStringLiteral(R"(\A\[([^\[\]()]{1,80}\([^()]{1,80}\))[\s_]+(.+)\z)"));

    // Strip leading event tag, numeric Harvester [gid], or leading [Chapter 10-30] before author extraction
    for (int guard = 0; guard < 4; ++guard) {
        const QRegularExpressionMatch ev = reEventLead.match(s);
        if (ev.hasMatch()) {
            const QString evInner = ev.captured(1);
            out.tags.append(evInner.mid(1, evInner.size() - 2).trimmed());
            s = s.mid(ev.capturedStart(2));
            continue;
        }
        const QRegularExpressionMatch lead = reFirstBracket.match(s);
        if (lead.hasMatch()) {
            const QString inner = lead.captured(1).trimmed();
            if (gidFullRegex().match(inner).hasMatch()) {
                out.tags.append(inner);
                if (out.gid.isEmpty()) {
                    out.gid = inner;
                }
                s = s.mid(lead.capturedEnd());
                continue;
            }
            const QString chNum = extractChapterFromTag(inner);
            if (!chNum.isEmpty()) {
                out.tags.append(inner);
                if (bracketNumber.isEmpty()) {
                    bracketNumber = chNum;
                }
                s = s.mid(lead.capturedEnd());
                continue;
            }
        }
        break;
    }

    const QRegularExpressionMatch first = reFirstBracket.match(s);
    if (first.hasMatch()) {
        const QString firstInner = first.captured(1);
        const QString fk = key(firstInner);
        if (!langMap().contains(fk) && !techSet().contains(fk) &&
            !rjFullRegex().match(firstInner).hasMatch() &&
            !teamRegex().match(firstInner).hasMatch() &&
            !gidFullRegex().match(firstInner.trimmed()).hasMatch() &&
            extractChapterFromTag(firstInner).isEmpty()) {
            QString replaced = firstInner;
            replaced.replace(QLatin1Char('_'), QLatin1Char(' '));
            out.author = cleanAuthorName(replaced.trimmed());
            s = s.mid(first.capturedEnd());
            splitAuthorCircleArtist(out.author, out.circle, out.artist);
        }
    } else if (s.startsWith(QLatin1Char('['))) {
        const QRegularExpressionMatch unclosed = reUnclosedPair.match(s);
        if (unclosed.hasMatch()) {
            QString rawCand = unclosed.captured(1);
            rawCand.replace(QLatin1Char('_'), QLatin1Char(' '));
            const QString cand = cleanAuthorName(rawCand.trimmed());
            const QString ck = key(cand);
            if (!langMap().contains(ck) && !techSet().contains(ck) &&
                !rjFullRegex().match(cand).hasMatch() &&
                !teamRegex().match(cand).hasMatch()) {
                out.author = cand;
                splitAuthorCircleArtist(out.author, out.circle, out.artist);
                s = unclosed.captured(2).trimmed();
            }
        }
        if (out.author.isEmpty()) {
            s = lstripChars(s.mid(1), QStringView(u" _"));
        }
    }

    // Strip any trailing truncated bracket tag left at the end of a long filename
    static const QRegularExpression reTrailingUnclosed(QStringLiteral(R"(\s*\[[^\]]*\z)"));
    s.remove(reTrailingUnclosed);

    // Extract bracketed tags: [...], =...=, {...}, and known (...) tags
    static const QRegularExpression reTag(
        QStringLiteral(R"(\[[^\]]*\]|=[^=]+=|\{[^{}]+\}|\((?:MTL|Digital|English|Russian|RU|EN)\))"),
        kRxUnicodeCI);

    QString stripped;
    stripped.reserve(s.size());
    qsizetype lastPos = 0;
    QRegularExpressionMatchIterator it = reTag.globalMatch(s);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        stripped.append(s.mid(lastPos, m.capturedStart() - lastPos));
        stripped.append(QLatin1Char(' '));
        lastPos = m.capturedEnd();

        const QString whole = m.captured(0);
        const QString inner = whole.mid(1, whole.size() - 2).trimmed();
        out.tags.append(inner);

        if (whole.startsWith(QLatin1Char('='))) {
            appendUniqueTranslator(translators, inner);
        } else if (whole.startsWith(QLatin1Char('{'))) {
            if (!inner.isEmpty()) {
                const QString ik = key(inner);
                const QRegularExpressionMatch tm = teamRegex().match(inner);
                if (tm.hasMatch()) {
                    appendUniqueTranslator(translators, tm.captured(1));
                } else if (!langMap().contains(ik) && !techSet().contains(ik) &&
                           !rjFullRegex().match(inner).hasMatch() &&
                           !gidFullRegex().match(inner).hasMatch() &&
                           extractChapterFromTag(inner).isEmpty()) {
                    appendUniqueTranslator(translators, inner);
                }
            }
        } else if (whole.startsWith(QLatin1Char('['))) {
            const QRegularExpressionMatch tm = teamRegex().match(inner);
            if (tm.hasMatch()) {
                appendUniqueTranslator(translators, tm.captured(1));
            } else {
                const QString chNum = extractChapterFromTag(inner);
                if (!chNum.isEmpty()) {
                    if (bracketNumber.isEmpty()) {
                        bracketNumber = chNum;
                    }
                } else if (gidFullRegex().match(inner).hasMatch()) {
                    if (out.gid.isEmpty()) {
                        out.gid = inner;
                    }
                } else {
                    const QString pm = extractPartMarkerFromTag(inner);
                    if (!pm.isEmpty() && bracketMarker.isEmpty()) {
                        bracketMarker = pm;
                    }
                }
            }
        }
    }
    stripped.append(s.mid(lastPos));
    s = stripped;

    s.remove(rjRegex());
    s = stripChars(s, QStringView(u" _"));

    for (const QString& t : out.tags) {
        const QString foundLang = langMap().value(key(t));
        if (!foundLang.isEmpty()) {
            out.lang = foundLang;
        }
    }

    static const QRegularExpression reTailLang(
        QStringLiteral(R"([\s_](ru|en|jp|rus|eng|english|russian)\z)"),
        kRxUnicodeCI);
    const QRegularExpressionMatch tail = reTailLang.match(s);
    if (tail.hasMatch()) {
        out.lang = langMap().value(key(tail.captured(1)));
        s = s.left(tail.capturedStart()).trimmed();
    }

    static const QRegularExpression reVol(
        QStringLiteral(R"((?:^|[\s_])(?:vol(?:ume)?|том)\.?\s*(\d{1,5})\b)"),
        kRxUnicodeCI);
    const QRegularExpressionMatch vol = reVol.match(s);
    if (vol.hasMatch()) {
        out.volume = vol.captured(1);
        s = (s.left(vol.capturedStart()) + QLatin1Char(' ') + s.mid(vol.capturedEnd())).trimmed();
    }

    static const QRegularExpression reYear(QStringLiteral(R"(\A(?:19|20)\d{2}\z)"));
    static const QRegularExpression reRoman(QStringLiteral(R"((?:^|[\s_])([IVX]+)\z)"));
    static const QRegularExpression reNestedNum(QStringLiteral(R"(\A(\d{1,3})[ ._-]+.+\z)"));
    static const QRegularExpression reZokuLead(QStringLiteral(R"(\A(Zoku\s+|続)(.+)\z)"), kRxUnicodeCI);

    for (const QString& part : s.split(QLatin1Char('|'))) {
        QString p = stripChars(part, QStringView(u" _"));
        QString n;

        QRegularExpressionMatch match = partRegex().match(p);
        if (!match.hasMatch()) {
            match = jpRegex().match(p);
        }
        if (!match.hasMatch() && (nested || !reYear.match(p).hasMatch())) {
            match = rangeFullRegex().match(p);
        }
        const QRegularExpressionMatch roman = reRoman.match(p);
        const qsizetype romanIdx = roman.hasMatch() ? romanList().indexOf(roman.captured(1)) : -1;

        if (match.hasMatch()) {
            const QString g1 = match.captured(1);
            const QString g2 = match.captured(2);
            const QString joined = g2.isEmpty() ? g1 : (g1 + QLatin1Char('-') + g2);
            n = cleanNumber(joined);
            if (!n.isEmpty()) {
                p = p.left(match.capturedStart());
            }
        } else if (romanIdx >= 0) {
            n = QString::number(1 + romanIdx);
            p = p.left(roman.capturedStart());
        } else if (nested) {
            const QRegularExpressionMatch nm = reNestedNum.match(p);
            if (nm.hasMatch()) {
                n = nm.captured(1);
                p.clear();
            }
        }

        if (!match.hasMatch() && romanIdx < 0 && !(nested && !n.isEmpty())) {
            const QRegularExpressionMatch zm = reZokuLead.match(p);
            if (zm.hasMatch()) {
                out.marker = key(zm.captured(1));
                p = zm.captured(2);
            } else {
                bool foundMark = false;
                for (const auto& entry : marksList()) {
                    const QString& mark = entry.key;
                    bool endMatch = (key(p) == mark);
                    if (!endMatch) {
                        const QRegularExpression reEnd(
                            QStringLiteral(R"([\s_])") + QRegularExpression::escape(mark) + QStringLiteral(R"(\z)"),
                            kRxUnicodeCI);
                        endMatch = reEnd.match(p).hasMatch();
                    }
                    if (!endMatch && (mark == QStringLiteral("前編") || mark == QStringLiteral("中編") ||
                                      mark == QStringLiteral("後編"))) {
                        endMatch = p.endsWith(mark);
                    }
                    if (endMatch) {
                        out.marker = mark;
                        p.chop(mark.size());
                        foundMark = true;
                        break;
                    }
                }
                if (!foundMark) {
                    QString midMarker;
                    if (extractMiddlePartMarker(p, midMarker)) {
                        out.marker = midMarker;
                    }
                }
            }
        }

        if (!n.isEmpty() && out.number.isEmpty()) {
            out.number = n;
        }
        const QString cleanedVariant = stripChars(p, QStringView(u" ._-"));
        if (!cleanedVariant.isEmpty()) {
            out.variants.append(cleanedVariant);
        }
    }

    if (out.number.isEmpty() && !bracketNumber.isEmpty()) {
        out.number = bracketNumber;
    }
    if (out.marker.isEmpty() && !bracketMarker.isEmpty()) {
        out.marker = bracketMarker;
    }
    out.title = out.variants.isEmpty() ? QString() : out.variants.first();
    out.translator = translators.join(QStringLiteral(" + "));
    return out;
}

}  // namespace mma::core
