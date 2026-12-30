#include "core/jp_authors.hpp"

#include "core/diagnostics.hpp"
#include "core/parser.hpp"

#include <QFile>
#include <QRegularExpression>
#include <QSet>
#include <QTextStream>

#include <algorithm>
#include <tuple>
#include <utility>

namespace mma::core {

namespace {

constexpr auto kRxUnicode = QRegularExpression::UseUnicodePropertiesOption;
constexpr auto kRxUnicodeCI =
    QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption;

bool isHiragana(char16_t u) noexcept {
    return u >= 0x3040 && u <= 0x309F;
}

bool isKatakana(char16_t u) noexcept {
    return (u >= 0x30A0 && u <= 0x30FF) || (u >= 0xFF65 && u <= 0xFF9F);
}

bool isKanji(char16_t u) noexcept {
    return (u >= 0x4E00 && u <= 0x9FFF) || (u >= 0x3400 && u <= 0x4DBF) ||
           (u >= 0xF900 && u <= 0xFAFF) || u == 0x3005;  // 々 iteration mark
}

QString toHiragana(const QString& input) {
    const QString s = norm(input);
    QString out;
    out.reserve(s.size());
    for (QChar c : s) {
        const char16_t u = c.unicode();
        if (u >= 0x30A1 && u <= 0x30F6) {
            out.append(QChar(static_cast<char16_t>(u - 0x0060)));
        } else {
            out.append(c);
        }
    }
    return out;
}

const QHash<QString, QString>& kanaDigraphs() {
    static const QHash<QString, QString> m = {
        {QStringLiteral("きゃ"), QStringLiteral("kya")}, {QStringLiteral("きゅ"), QStringLiteral("kyu")},
        {QStringLiteral("きょ"), QStringLiteral("kyo")}, {QStringLiteral("しゃ"), QStringLiteral("sha")},
        {QStringLiteral("しゅ"), QStringLiteral("shu")}, {QStringLiteral("しょ"), QStringLiteral("sho")},
        {QStringLiteral("ちゃ"), QStringLiteral("cha")}, {QStringLiteral("ちゅ"), QStringLiteral("chu")},
        {QStringLiteral("ちょ"), QStringLiteral("cho")}, {QStringLiteral("にゃ"), QStringLiteral("nya")},
        {QStringLiteral("にゅ"), QStringLiteral("nyu")}, {QStringLiteral("にょ"), QStringLiteral("nyo")},
        {QStringLiteral("ひゃ"), QStringLiteral("hya")}, {QStringLiteral("ひゅ"), QStringLiteral("hyu")},
        {QStringLiteral("ひょ"), QStringLiteral("hyo")}, {QStringLiteral("みゃ"), QStringLiteral("mya")},
        {QStringLiteral("みゅ"), QStringLiteral("myu")}, {QStringLiteral("みょ"), QStringLiteral("myo")},
        {QStringLiteral("りゃ"), QStringLiteral("rya")}, {QStringLiteral("りゅ"), QStringLiteral("ryu")},
        {QStringLiteral("りょ"), QStringLiteral("ryo")}, {QStringLiteral("ぎゃ"), QStringLiteral("gya")},
        {QStringLiteral("ぎゅ"), QStringLiteral("gyu")}, {QStringLiteral("ぎょ"), QStringLiteral("gyo")},
        {QStringLiteral("じゃ"), QStringLiteral("ja")},  {QStringLiteral("じゅ"), QStringLiteral("ju")},
        {QStringLiteral("じょ"), QStringLiteral("jo")},  {QStringLiteral("びゃ"), QStringLiteral("bya")},
        {QStringLiteral("びゅ"), QStringLiteral("byu")}, {QStringLiteral("びょ"), QStringLiteral("byo")},
        {QStringLiteral("ぴゃ"), QStringLiteral("pya")}, {QStringLiteral("ぴゅ"), QStringLiteral("pyu")},
        {QStringLiteral("ぴょ"), QStringLiteral("pyo")},
        // Loanword / Katakana-derived combinations (normalized to hiragana)
        {QStringLiteral("しぇ"), QStringLiteral("she")}, {QStringLiteral("じぇ"), QStringLiteral("je")},
        {QStringLiteral("ちぇ"), QStringLiteral("che")}, {QStringLiteral("てぃ"), QStringLiteral("ti")},
        {QStringLiteral("でぃ"), QStringLiteral("di")},  {QStringLiteral("とぅ"), QStringLiteral("tu")},
        {QStringLiteral("どぅ"), QStringLiteral("du")},  {QStringLiteral("ふぁ"), QStringLiteral("fa")},
        {QStringLiteral("ふぃ"), QStringLiteral("fi")},  {QStringLiteral("ふぇ"), QStringLiteral("fe")},
        {QStringLiteral("ふぉ"), QStringLiteral("fo")},  {QStringLiteral("うぃ"), QStringLiteral("wi")},
        {QStringLiteral("うぇ"), QStringLiteral("we")},  {QStringLiteral("うぉ"), QStringLiteral("wo")},
        {QStringLiteral("ゔぁ"), QStringLiteral("va")},  {QStringLiteral("ゔぃ"), QStringLiteral("vi")},
        {QStringLiteral("ゔぇ"), QStringLiteral("ve")},  {QStringLiteral("ゔぉ"), QStringLiteral("vo")},
        {QStringLiteral("つぁ"), QStringLiteral("tsa")}, {QStringLiteral("つぃ"), QStringLiteral("tsi")},
        {QStringLiteral("つぇ"), QStringLiteral("tse")}, {QStringLiteral("つぉ"), QStringLiteral("tso")},
    };
    return m;
}

const QHash<QChar, QString>& kanaMonographs() {
    static const QHash<QChar, QString> m = {
        {QChar(0x3042), QStringLiteral("a")},   {QChar(0x3044), QStringLiteral("i")},
        {QChar(0x3046), QStringLiteral("u")},   {QChar(0x3048), QStringLiteral("e")},
        {QChar(0x304A), QStringLiteral("o")},   {QChar(0x304B), QStringLiteral("ka")},
        {QChar(0x304D), QStringLiteral("ki")},  {QChar(0x304F), QStringLiteral("ku")},
        {QChar(0x3051), QStringLiteral("ke")},  {QChar(0x3053), QStringLiteral("ko")},
        {QChar(0x3055), QStringLiteral("sa")},  {QChar(0x3057), QStringLiteral("shi")},
        {QChar(0x3059), QStringLiteral("su")},  {QChar(0x305B), QStringLiteral("se")},
        {QChar(0x305D), QStringLiteral("so")},  {QChar(0x305F), QStringLiteral("ta")},
        {QChar(0x3061), QStringLiteral("chi")}, {QChar(0x3064), QStringLiteral("tsu")},
        {QChar(0x3066), QStringLiteral("te")},  {QChar(0x3068), QStringLiteral("to")},
        {QChar(0x306A), QStringLiteral("na")},  {QChar(0x306B), QStringLiteral("ni")},
        {QChar(0x306C), QStringLiteral("nu")},  {QChar(0x306D), QStringLiteral("ne")},
        {QChar(0x306E), QStringLiteral("no")},  {QChar(0x306F), QStringLiteral("ha")},
        {QChar(0x3072), QStringLiteral("hi")},  {QChar(0x3075), QStringLiteral("fu")},
        {QChar(0x3078), QStringLiteral("he")},  {QChar(0x307B), QStringLiteral("ho")},
        {QChar(0x307E), QStringLiteral("ma")},  {QChar(0x307F), QStringLiteral("mi")},
        {QChar(0x3080), QStringLiteral("mu")},  {QChar(0x3081), QStringLiteral("me")},
        {QChar(0x3082), QStringLiteral("mo")},  {QChar(0x3084), QStringLiteral("ya")},
        {QChar(0x3086), QStringLiteral("yu")},  {QChar(0x3088), QStringLiteral("yo")},
        {QChar(0x3089), QStringLiteral("ra")},  {QChar(0x308A), QStringLiteral("ri")},
        {QChar(0x308B), QStringLiteral("ru")},  {QChar(0x308C), QStringLiteral("re")},
        {QChar(0x308D), QStringLiteral("ro")},  {QChar(0x308F), QStringLiteral("wa")},
        {QChar(0x3090), QStringLiteral("wi")},  {QChar(0x3091), QStringLiteral("we")},
        {QChar(0x3092), QStringLiteral("wo")},  {QChar(0x3093), QStringLiteral("n")},
        {QChar(0x304C), QStringLiteral("ga")},  {QChar(0x304E), QStringLiteral("gi")},
        {QChar(0x3050), QStringLiteral("gu")},  {QChar(0x3052), QStringLiteral("ge")},
        {QChar(0x3054), QStringLiteral("go")},  {QChar(0x3056), QStringLiteral("za")},
        {QChar(0x3058), QStringLiteral("ji")},  {QChar(0x305A), QStringLiteral("zu")},
        {QChar(0x305C), QStringLiteral("ze")},  {QChar(0x305E), QStringLiteral("zo")},
        {QChar(0x3060), QStringLiteral("da")},  {QChar(0x3062), QStringLiteral("ji")},
        {QChar(0x3065), QStringLiteral("zu")},  {QChar(0x3067), QStringLiteral("de")},
        {QChar(0x3069), QStringLiteral("do")},  {QChar(0x3070), QStringLiteral("ba")},
        {QChar(0x3073), QStringLiteral("bi")},  {QChar(0x3076), QStringLiteral("bu")},
        {QChar(0x3079), QStringLiteral("be")},  {QChar(0x307C), QStringLiteral("bo")},
        {QChar(0x3071), QStringLiteral("pa")},  {QChar(0x3074), QStringLiteral("pi")},
        {QChar(0x3077), QStringLiteral("pu")},  {QChar(0x307A), QStringLiteral("pe")},
        {QChar(0x307D), QStringLiteral("po")},  {QChar(0x3094), QStringLiteral("vu")},
        // Small vowels alone
        {QChar(0x3041), QStringLiteral("a")},   {QChar(0x3043), QStringLiteral("i")},
        {QChar(0x3045), QStringLiteral("u")},   {QChar(0x3047), QStringLiteral("e")},
        {QChar(0x3049), QStringLiteral("o")},   {QChar(0x3083), QStringLiteral("ya")},
        {QChar(0x3085), QStringLiteral("yu")},  {QChar(0x3087), QStringLiteral("yo")},
    };
    return m;
}

bool isDecorativeCreatorChar(QChar c) noexcept {
    const char16_t u = c.unicode();
    return c.isSpace() || u == 0x2605 || u == 0x2606 || u == 0x30FB || u == 0x00B7 ||  // ★ ☆ ・ ·
           u == 0x266A || u == 0x2661 || u == 0x2665 || u == 0xFF0E || u == '.' ||     // ♪ ♡ ♥ ． .
           u == '-' || u == '_' || u == '~' || u == 0x301C || u == '/';
}

QString stripJpDecorative(const QString& text) {
    const QString s = norm(text);
    QString out;
    out.reserve(s.size());
    for (QChar c : s) {
        if (!isDecorativeCreatorChar(c)) {
            out.append(c);
        }
    }
    return out;
}

bool isNonCreatorTagBracket(const QString& content) {
    const QString k = casefold(norm(content));
    if (k.isEmpty()) {
        return true;
    }
    static const QRegularExpression reNumericGid(QStringLiteral(R"(\A\d{5,9}\z)"));
    if (reNumericGid.match(k).hasMatch()) {
        return true;
    }
    static const QRegularExpression reNoise(
        QStringLiteral(
            R"(\A(?:dl版|デジタル|digital|無修正|decensored|uncensored|中国翻訳|中国語|漢化|英訳|english|russian|)"
            R"(韓国語|korean|フルカラー|full[\s_-]*colou?r|完全版|単行本|tankobon|cg集|cg[\s_-]*set|)"
            R"(ai生成|ai[\s_-]*generated|同人誌|成年コミック|一般コミック|商業誌|雑誌|web再録|電子版|)"
            R"(c\d{2,3}|comitia\d*|サンクリ\d*|例大祭\d*|sc\d{2,4})\z)"),
        kRxUnicodeCI);
    return reNoise.match(k).hasMatch();
}

QString extractCircleOnly(const QString& author) {
    static const QRegularExpression rePair(QStringLiteral(R"(\A(.+?)\s*\(([^()]+)\)\z)"));
    const QRegularExpressionMatch m = rePair.match(norm(author));
    return m.hasMatch() ? cleanAuthorName(m.captured(1)) : QString();
}

QStringList romajiWordOrderVariants(const QString& romaji) {
    QStringList out;
    const QString p = normalizeRomajiPhonetic(romaji);
    if (!p.isEmpty()) {
        out.append(p);
    }
    static const QRegularExpression reSplit(QStringLiteral(R"([\s\-_.,・☆★/]+)"));
    const QStringList parts = norm(romaji).split(reSplit, Qt::SkipEmptyParts);
    if (parts.size() == 2) {
        const QString swapped = normalizeRomajiPhonetic(parts[1] + QLatin1Char(' ') + parts[0]);
        if (!swapped.isEmpty() && !out.contains(swapped)) {
            out.append(swapped);
        }
    }
    return out;
}

bool containsKanjiOnlyOrMixed(const QString& text) {
    for (QChar c : text) {
        if (isKanji(c.unicode())) {
            return true;
        }
    }
    return false;
}

QString formatAuthorDisplay(const QString& circle, const QString& artist) {
    if (!circle.isEmpty() && !artist.isEmpty()) {
        return QStringLiteral("%1 (%2)").arg(circle, artist);
    }
    return !artist.isEmpty() ? artist : circle;
}

}  // namespace

bool containsJapaneseScript(const QString& text) {
    for (QChar c : text) {
        const char16_t u = c.unicode();
        if (isHiragana(u) || isKatakana(u) || isKanji(u)) {
            return true;
        }
    }
    return false;
}

bool containsLatinScript(const QString& text) {
    for (QChar c : text) {
        const char16_t u = c.unicode();
        if ((u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z')) {
            return true;
        }
    }
    return false;
}

QString kanaToRomaji(const QString& text) {
    const QString h = toHiragana(text);
    const auto& di = kanaDigraphs();
    const auto& mono = kanaMonographs();

    QString out;
    out.reserve(h.size() * 2);

    bool geminate = false;
    qsizetype i = 0;
    const qsizetype n = h.size();
    while (i < n) {
        const QChar c = h[i];
        // Sokuon (small tsu)
        if (c == QChar(0x3063)) {
            geminate = true;
            ++i;
            continue;
        }
        // Long vowel mark (ー)
        if (c == QChar(0x30FC)) {
            if (!out.isEmpty()) {
                const QChar last = out.back();
                if (last == 'a' || last == 'i' || last == 'u' || last == 'e' || last == 'o') {
                    out.append(last);
                }
            }
            geminate = false;
            ++i;
            continue;
        }

        QString syl;
        if (i + 1 < n) {
            const QString pair = h.mid(i, 2);
            const auto itDi = di.constFind(pair);
            if (itDi != di.constEnd()) {
                syl = itDi.value();
                i += 2;
            }
        }
        if (syl.isEmpty()) {
            const auto itMono = mono.constFind(c);
            if (itMono != mono.constEnd()) {
                syl = itMono.value();
                ++i;
            } else {
                geminate = false;
                out.append(c);
                ++i;
                continue;
            }
        }

        if (geminate && !syl.isEmpty()) {
            if (syl.startsWith(QLatin1String("ch"))) {
                out.append(QLatin1Char('t'));
            } else if (syl[0].isLetter() && syl[0] != 'a' && syl[0] != 'i' && syl[0] != 'u' &&
                       syl[0] != 'e' && syl[0] != 'o') {
                out.append(syl[0]);
            }
            geminate = false;
        }
        out.append(syl);
    }

    return out;
}

QString normalizeRomajiPhonetic(const QString& romaji) {
    QString s = casefold(norm(romaji));
    QString letters;
    letters.reserve(s.size());
    for (QChar c : s) {
        const char16_t u = c.unicode();
        if ((u >= 'a' && u <= 'z') || (u >= '0' && u <= '9')) {
            letters.append(c);
        }
    }
    if (letters.isEmpty()) {
        return {};
    }

    // Harmonize Hepburn / Kunrei / Nihon-shiki & common Romanization differences
    letters.replace(QStringLiteral("tch"), QStringLiteral("tti"));
    letters.replace(QStringLiteral("shi"), QStringLiteral("si"));
    letters.replace(QStringLiteral("sha"), QStringLiteral("sya"));
    letters.replace(QStringLiteral("shu"), QStringLiteral("syu"));
    letters.replace(QStringLiteral("sho"), QStringLiteral("syo"));
    letters.replace(QStringLiteral("chi"), QStringLiteral("ti"));
    letters.replace(QStringLiteral("cha"), QStringLiteral("tya"));
    letters.replace(QStringLiteral("chu"), QStringLiteral("tyu"));
    letters.replace(QStringLiteral("cho"), QStringLiteral("tyo"));
    letters.replace(QStringLiteral("tsu"), QStringLiteral("tu"));
    letters.replace(QStringLiteral("fu"), QStringLiteral("hu"));
    letters.replace(QStringLiteral("ji"), QStringLiteral("zi"));
    letters.replace(QStringLiteral("ja"), QStringLiteral("zya"));
    letters.replace(QStringLiteral("ju"), QStringLiteral("zyu"));
    letters.replace(QStringLiteral("jo"), QStringLiteral("zyo"));
    letters.replace(QStringLiteral("dzu"), QStringLiteral("zu"));
    letters.replace(QStringLiteral("di"), QStringLiteral("zi"));
    letters.replace(QStringLiteral("du"), QStringLiteral("zu"));
    letters.replace(QStringLiteral("wo"), QStringLiteral("o"));
    letters.replace(QLatin1Char('l'), QLatin1Char('r'));
    letters.replace(QStringLiteral("ou"), QStringLiteral("o"));
    letters.replace(QStringLiteral("oo"), QStringLiteral("o"));
    letters.replace(QStringLiteral("oh"), QStringLiteral("o"));
    letters.replace(QStringLiteral("uu"), QStringLiteral("u"));
    letters.replace(QStringLiteral("ee"), QStringLiteral("e"));
    letters.replace(QStringLiteral("aa"), QStringLiteral("a"));
    letters.replace(QStringLiteral("ii"), QStringLiteral("i"));
    letters.replace(QStringLiteral("mb"), QStringLiteral("nb"));
    letters.replace(QStringLiteral("mp"), QStringLiteral("np"));
    letters.replace(QStringLiteral("mm"), QStringLiteral("nm"));
    return letters;
}

JpTitleCreatorInfo extractJpCreatorFromTitle(const QString& titleJp) {
    JpTitleCreatorInfo info;
    QString s = norm(titleJp);
    if (s.isEmpty()) {
        return info;
    }

    // Normalize fullwidth brackets to ASCII for consistent extraction (NFKC already handles （）［］,
    // while 【】 and 〔〕 remain distinct CJK brackets).
    s.replace(QChar(0x3010), QLatin1Char('['));  // 【
    s.replace(QChar(0x3011), QLatin1Char(']'));  // 】
    s.replace(QChar(0x3014), QLatin1Char('['));  // 〔
    s.replace(QChar(0x3015), QLatin1Char(']'));  // 〕

    static const QRegularExpression reLeadingParen(QStringLiteral(R"(\A\s*\(([^()]{1,40})\)\s*)"));
    static const QRegularExpression reLeadingBracket(QStringLiteral(R"(\A\s*\[([^\[\]]{1,120})\]\s*)"));
    static const QRegularExpression reCircleArtist(QStringLiteral(R"(\A(.+?)\s*\(([^()]+)\)\z)"));
    static const QRegularExpression reArtistSplit(QStringLiteral(R"(\s*[,、/&×✕✖+]\s*)"));

    QString rest = s;
    bool foundCreator = false;
    for (int guard = 0; guard < 6; ++guard) {
        const QRegularExpressionMatch mp = reLeadingParen.match(rest);
        if (mp.hasMatch()) {
            rest = rest.mid(mp.capturedLength()).trimmed();
            continue;
        }
        const QRegularExpressionMatch mb = reLeadingBracket.match(rest);
        if (!mb.hasMatch()) {
            break;
        }
        const QString inside = norm(mb.captured(1));
        rest = rest.mid(mb.capturedLength()).trimmed();
        if (isNonCreatorTagBracket(inside)) {
            continue;
        }

        info.rawCreator = inside;
        const QRegularExpressionMatch mca = reCircleArtist.match(inside);
        if (mca.hasMatch()) {
            info.circle = cleanAuthorName(mca.captured(1));
            const QString artistRaw = norm(mca.captured(2));
            const QStringList parts = artistRaw.split(reArtistSplit, Qt::SkipEmptyParts);
            for (const QString& p : parts) {
                const QString c = cleanAuthorName(p);
                if (!c.isEmpty()) {
                    info.artists.append(c);
                }
            }
            if (info.artists.size() > 1) {
                info.multipleArtists = true;
                info.artist = cleanAuthorName(artistRaw);
            } else if (!info.artists.isEmpty()) {
                info.artist = info.artists.first();
            }
        } else {
            const QStringList parts = inside.split(reArtistSplit, Qt::SkipEmptyParts);
            for (const QString& p : parts) {
                const QString c = cleanAuthorName(p);
                if (!c.isEmpty()) {
                    info.artists.append(c);
                }
            }
            if (info.artists.size() > 1) {
                info.multipleArtists = true;
                info.artist = cleanAuthorName(inside);
            } else if (!info.artists.isEmpty()) {
                info.artist = info.artists.first();
            }
        }
        foundCreator = true;
        break;
    }

    if (foundCreator) {
        info.cleanTitle = rest.trimmed();
    } else {
        info.cleanTitle = s;
    }
    return info;
}

void KanjiReadingDict::addReading(const QString& jp, const QStringList& romajiVariants) {
    const QString k = norm(jp);
    if (k.isEmpty()) {
        return;
    }
    QStringList& slot = entries_[k];
    for (const QString& r : romajiVariants) {
        const QString clean = casefold(norm(r));
        if (!clean.isEmpty() && !slot.contains(clean)) {
            slot.append(clean);
        }
    }
    if (k.size() > maxKeyLen_) {
        maxKeyLen_ = k.size();
    }
}

int KanjiReadingDict::loadFromText(const QString& text) {
    int loaded = 0;
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (QString line : lines) {
        line = line.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) {
            continue;
        }
        const qsizetype sep = line.indexOf(QLatin1Char('\t'));
        const qsizetype eq = (sep < 0) ? line.indexOf(QLatin1Char('=')) : sep;
        if (eq <= 0) {
            continue;
        }
        const QString jp = line.left(eq).trimmed();
        const QString rhs = line.mid(eq + 1).trimmed();
        static const QRegularExpression reSep(QStringLiteral(R"([,;|/]+)"));
        const QStringList vals = rhs.split(reSep, Qt::SkipEmptyParts);
        if (!jp.isEmpty() && !vals.isEmpty()) {
            addReading(jp, vals);
            ++loaded;
        }
    }
    return loaded;
}

int KanjiReadingDict::loadFromFile(const QString& filePath, QString* errorOut) {
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (errorOut != nullptr) {
            *errorOut = f.errorString();
        }
        return -1;
    }
    QTextStream in(&f);
    in.setEncoding(QStringConverter::Utf8);
    return loadFromText(in.readAll());
}

const KanjiReadingDict& KanjiReadingDict::builtin() {
    static const KanjiReadingDict dict = []() {
        KanjiReadingDict d;
        // Common doujin/manga surnames, names, compounds, and circle words (pure C++ offline table)
        const std::pair<const char*, const char*> kBuiltin[] = {
            // Multi-kanji compounds & common names
            {"聖堂", "seidou"},     {"本舗", "honpo"},      {"工房", "koubou"},     {"製作所", "seisakusho"},
            {"企画", "kikaku"},     {"商会", "shoukai"},    {"書房", "shobou"},     {"書店", "shoten"},
            {"同盟", "doumei"},     {"学園", "gakuen"},     {"神社", "jinja"},      {"薬局", "yakkyoku"},
            {"春風", "harukaze"},   {"秋風", "akikaze"},    {"夏目", "natsume"},    {"冬木", "fuyuki"},
            {"森秋", "moriaki"},    {"秋森", "akimori"},    {"高橋", "takahashi"},  {"佐藤", "satou"},
            {"鈴木", "suzuki"},     {"田中", "tanaka"},     {"山本", "yamamoto"},   {"中村", "nakamura"},
            {"小林", "kobayashi"},  {"渡辺", "watanabe"},   {"伊藤", "itou"},       {"山田", "yamada"},
            {"井上", "inoue"},      {"木村", "kimura"},     {"清水", "shimizu"},    {"森田", "morita"},
            {"青木", "aoki"},       {"白石", "shiraishi"},  {"黒木", "kuroki"},     {"桜井", "sakurai"},
            {"藤原", "fujiwara"},   {"藤本", "fujimoto"},   {"松田", "matsuda"},    {"松本", "matsumoto"},
            {"竹内", "takeuchi"},   {"水野", "mizuno"},     {"星野", "hoshino"},    {"月島", "tsukishima"},
            {"雪村", "yukimura"},   {"雨宮", "amamiya"},    {"神崎", "kanzaki"},    {"神宮", "jinguu"},
            {"天野", "amano"},      {"花澤", "hanazawa"},   {"小鳥", "kotori"},     {"一葉", "ichiha"},
            {"一早", "ichihaya"},   {"七瀬", "nanase"},     {"五十嵐", "igarashi"}, {"東雲", "shinonome"},
            {"如月", "kisaragi"},   {"弥生", "yayoi"},      {"卯月", "uzuki"},      {"皐月", "satsuki"},
            {"水無月", "minazuki"}, {"文月", "fumizuki"},   {"葉月", "hazuki"},     {"長月", "nagatsuki"},
            {"神無月", "kannazuki"},{"霜月", "shimotsuki"}, {"師走", "shiwasu"},
            // Single kanji readings (top 2 most common name readings)
            {"森", "mori"},         {"秋", "aki"},          {"春", "haru"},         {"夏", "natsu"},
            {"冬", "fuyu"},         {"桜", "sakura"},       {"花", "hana,ka"},      {"月", "tsuki,getsu"},
            {"星", "hoshi,sei"},    {"雪", "yuki"},         {"雨", "ame,u"},        {"風", "kaze,fuu"},
            {"海", "umi,kai"},      {"空", "sora,kuu"},     {"山", "yama"},         {"川", "kawa,gawa"},
            {"田", "ta,da"},        {"中", "naka"},         {"高", "taka"},         {"小", "ko,o"},
            {"大", "oo,dai"},       {"白", "shiro,haku"},   {"黒", "kuro,koku"},    {"赤", "aka,seki"},
            {"青", "ao,sei"},       {"金", "kin,kane"},     {"銀", "gin"},          {"神", "kami,shin"},
            {"聖", "hijiri,sei"},   {"堂", "dou"},          {"司", "tsukasa"},      {"屋", "ya"},
            {"亭", "tei"},          {"舎", "sha"},          {"館", "kan"},          {"猫", "neko"},
            {"犬", "inu"},          {"狐", "kitsune"},      {"兎", "usagi"},        {"狼", "ookami"},
            {"龍", "ryuu"},         {"竜", "ryuu"},         {"鳥", "tori"},         {"木", "ki"},
            {"林", "hayashi"},      {"松", "matsu"},        {"竹", "take"},         {"梅", "ume"},
            {"藤", "fuji"},         {"佐", "sa"},           {"鈴", "suzu"},         {"水", "mizu,sui"},
            {"火", "hi,ka"},        {"光", "hikari,kou"},   {"影", "kage"},         {"夢", "yume"},
            {"恋", "koi,ren"},      {"愛", "ai"},           {"心", "kokoro,shin"},  {"真", "shin,ma"},
            {"新", "shin,ara"},     {"美", "mi,bi"},        {"子", "ko"},           {"太", "ta"},
            {"郎", "rou"},          {"一", "ichi,kazu"},    {"二", "ni"},           {"三", "san,mi"},
            {"四", "shi,yo"},       {"五", "go"},           {"六", "roku"},         {"七", "nana,shichi"},
            {"八", "hachi,ya"},     {"九", "kyuu,ku"},      {"十", "juu"},          {"百", "hyaku,momo"},
            {"千", "sen,chi"},      {"万", "man"},          {"東", "higashi,tou"},  {"西", "nishi,sai"},
            {"南", "minami,nan"},   {"北", "kita,hoku"},    {"上", "ue,kami"},      {"下", "shita,shimo"},
            {"野", "no"},           {"原", "hara"},         {"村", "mura"},         {"町", "machi"},
            {"島", "shima,jima"},   {"橋", "hashi,bashi"},  {"口", "guchi,kuchi"},  {"本", "moto,hon"},
            {"谷", "tani,ya"},      {"岡", "oka"},          {"井", "i"},            {"池", "ike"},
            {"沢", "sawa,zawa"},    {"石", "ishi"},         {"岩", "iwa"},          {"崎", "saki,zaki"},
            {"塚", "tsuka"},        {"宮", "miya"},         {"城", "shiro,jou"},    {"寺", "tera"},
            {"丸", "maru"},         {"助", "suke"},         {"之", "no,yuki"},      {"奈", "na"},
            {"菜", "na"},           {"香", "ka,kaori"},     {"穂", "ho"},           {"希", "ki,nozomi"},
            {"音", "ne,oto"},       {"葉", "ha,yo"},        {"実", "mi"},           {"理", "ri"},
            {"梨", "ri,nashi"},     {"絵", "e"},            {"恵", "e,megumi"},     {"織", "ori"},
            {"乃", "no"},           {"羽", "hane,ha"},      {"翼", "tsubasa"},      {"茜", "akane"},
            {"葵", "aoi"},          {"楓", "kaede"},        {"椿", "tsubaki"},      {"蓮", "ren"},
            {"蘭", "ran"},          {"桃", "momo"},         {"橘", "tachibana"},    {"桐", "kiri"},
            {"柳", "yanagi"},       {"霧", "kiri"},         {"霞", "kasumi"},       {"虹", "niji"},
            {"雷", "rai"},          {"氷", "koori,hyou"},   {"炎", "honoo,en"},     {"鉄", "tetsu"},
            {"鋼", "hagane"},       {"剣", "ken"},          {"刀", "katana"},       {"姫", "hime"},
            {"王", "ou"},           {"魔", "ma"},           {"天", "ten,ama"},      {"地", "chi"},
            {"陽", "you,hi"},       {"夜", "yoru,ya"},      {"朝", "asa"},          {"夕", "yuu"},
            {"時", "toki"},         {"日", "hi,nichi"},     {"年", "toshi"},        {"紫", "murasaki,shi"},
            {"紅", "beni,kurenai"}, {"碧", "aoi,midori"},   {"翠", "midori,sui"},   {"蒼", "ao,sou"},
            {"朱", "aka,shu"},      {"涼", "ryou,suzu"},    {"悠", "yuu"},          {"翔", "shou"},
            {"凛", "rin"},          {"結", "yui"},          {"咲", "saki"},         {"舞", "mai"},
            {"詩", "uta,shi"},      {"歌", "uta"},          {"彩", "aya,sai"},      {"優", "yuu"},
            {"健", "ken"},          {"拓", "taku"},         {"智", "tomo,chi"},     {"明", "aki,mei"},
            {"和", "kazu,wa"},      {"正", "masa,shou"},    {"直", "nao"},          {"幸", "sachi,yuki"},
            {"福", "fuku"},         {"吉", "yoshi,kichi"},  {"安", "yasu"},         {"平", "taira,hei"},
            {"久", "hisa,kyuu"},    {"永", "naga,ei"},      {"遠", "too,en"},       {"近", "chika"},
            {"長", "naga,chou"},    {"広", "hiro"},         {"深", "fuka"},         {"清", "kiyo,sei"},
            {"静", "shizu,sei"},    {"速", "haya"},         {"早", "haya,sa"},      {"若", "waka"},
            {"古", "furu,ko"},      {"今", "ima,kon"},      {"元", "moto,gen"},     {"内", "uchi"},
            {"外", "soto"},         {"前", "mae"},          {"後", "ato,go"},       {"左", "hidari"},
            {"右", "migi"},         {"里", "sato,ri"},      {"郷", "gou,sato"},     {"都", "miyako,to"},
            {"京", "kyou"},         {"江", "e"},            {"河", "kawa"},         {"浜", "hama"},
            {"岸", "kishi"},        {"浦", "ura"},          {"波", "nami"},         {"潮", "shio"},
            {"泉", "izumi"},        {"滝", "taki"},         {"瀬", "se"},           {"沼", "numa"},
            {"湖", "mizuumi,ko"},   {"峠", "touge"},        {"坂", "saka,zaka"},    {"峰", "mine"},
            {"嶺", "mine"},         {"岳", "take,gaku"},    {"杉", "sugi"},         {"柏", "kashiwa"},
            {"桂", "katsura"},      {"桑", "kuwa"},         {"栗", "kuri"},         {"柿", "kaki"},
            {"梨", "nashi,ri"},     {"杏", "anzu"},         {"李", "sumomo,ri"},    {"菊", "kiku"},
            {"萩", "hagi"},         {"藤", "fuji"},         {"草", "kusa"},         {"芝", "shiba"},
            {"菅", "suga"},         {"芦", "ashi"},         {"稲", "ina"},          {"麦", "mugi"},
            {"豆", "mame"},         {"茶", "cha"},          {"酒", "sake"},         {"餅", "mochi"},
            {"飴", "ame"},          {"蜜", "mitsu"},        {"甘", "ama"},          {"辛", "kara"},
            {"塩", "shio"},         {"魚", "sakana,uo"},    {"鶴", "tsuru"},        {"亀", "kame"},
            {"熊", "kuma"},         {"虎", "tora"},         {"鷹", "taka"},         {"鷲", "washi"},
            {"燕", "tsubame"},      {"雀", "suzume"},       {"鳩", "hato"},         {"鴉", "karasu"},
            {"蝶", "chou"},         {"蛍", "hotaru"},       {"蝉", "semi"},         {"蛇", "hebi"},
            {"鹿", "shika"},        {"馬", "uma"},          {"牛", "ushi"},         {"羊", "hitsuji"},
            {"豚", "buta"},         {"鼠", "nezumi"},       {"猿", "saru"},         {"狸", "tanuki"},
        };
        for (const auto& [jp, roms] : kBuiltin) {
            d.addReading(QString::fromUtf8(jp), QString::fromUtf8(roms).split(QLatin1Char(',')));
        }
        return d;
    }();
    return dict;
}

QStringList KanjiReadingDict::romajiCandidates(const QString& jpText, int maxCandidates) const {
    const QString cleaned = stripJpDecorative(jpText);
    if (cleaned.isEmpty()) {
        return {};
    }

    // Break into segments: either kana/ascii spans or dictionary kanji lookups
    std::vector<QStringList> segments;
    qsizetype i = 0;
    const qsizetype n = cleaned.size();
    while (i < n) {
        // 1. Try longest kanji dictionary match first
        bool matchedDict = false;
        const qsizetype maxTry = std::min<qsizetype>(maxKeyLen_, n - i);
        for (qsizetype len = maxTry; len >= 1; --len) {
            const QString sub = cleaned.mid(i, len);
            const auto it = entries_.constFind(sub);
            if (it != entries_.constEnd()) {
                segments.push_back(it.value());
                i += len;
                matchedDict = true;
                break;
            }
        }
        if (matchedDict) {
            continue;
        }

        // 2. If kana, consume contiguous kana span and convert via Hepburn
        const char16_t u = cleaned[i].unicode();
        if (isHiragana(u) || isKatakana(u) || u == 0x30FC) {
            qsizetype j = i + 1;
            while (j < n) {
                const char16_t uj = cleaned[j].unicode();
                if (isHiragana(uj) || isKatakana(uj) || uj == 0x30FC) {
                    ++j;
                } else {
                    break;
                }
            }
            const QString rom = kanaToRomaji(cleaned.mid(i, j - i));
            if (!rom.isEmpty()) {
                segments.push_back({rom});
            }
            i = j;
            continue;
        }

        // 3. Unknown kanji -> cannot transliterate reliably
        if (isKanji(u)) {
            return {};
        }

        // 4. ASCII/digit span
        qsizetype j = i + 1;
        while (j < n && cleaned[j].unicode() < 128) {
            ++j;
        }
        segments.push_back({casefold(cleaned.mid(i, j - i))});
        i = j;
    }

    if (segments.empty()) {
        return {};
    }

    QStringList results = {QString()};
    for (const QStringList& opts : segments) {
        QStringList next;
        for (const QString& prefix : results) {
            for (const QString& opt : opts) {
                const QString combined = prefix.isEmpty() ? opt : (prefix + QLatin1Char(' ') + opt);
                if (!next.contains(combined)) {
                    next.append(combined);
                    if (next.size() >= maxCandidates) {
                        break;
                    }
                }
            }
            if (next.size() >= maxCandidates) {
                break;
            }
        }
        results = std::move(next);
    }
    return results;
}

std::vector<JpLatinAuthorPair> suggestJpLatinAuthorPairs(
    const std::vector<Item>& effectiveItems,
    const QMap<QString, WorkMeta>& metaMap,
    const QMap<QString, QString>* displayMap,
    const JpAuthorPairOptions& options) {
    QMap<QString, QString> ownDisp;
    if (displayMap == nullptr) {
        ownDisp = buildAuthorDisplayMap(effectiveItems);
        displayMap = &ownDisp;
    }

    struct GroupInfo {
        QString key;
        QString displayName;
        QString circle;
        QString artist;
        int count = 0;
        bool isJp = false;
        bool isLatin = false;
        std::vector<const Item*> items;
    };

    QMap<QString, GroupInfo> groups;
    for (const Item& it : effectiveItems) {
        if (it.author.isEmpty()) {
            continue;
        }
        const QString ak = canonicalAuthorKey(it.author);
        if (ak.isEmpty()) {
            continue;
        }
        GroupInfo& g = groups[ak];
        if (g.key.isEmpty()) {
            g.key = ak;
            g.displayName = displayMap->value(ak, it.author);
            g.circle = extractCircleOnly(g.displayName);
            g.artist = extractArtist(g.displayName);
            g.isJp = containsJapaneseScript(g.displayName);
            g.isLatin = containsLatinScript(g.displayName);
        }
        g.count += 1;
        g.items.push_back(&it);
    }

    // Track how many distinct artists share a given circle key on each script side
    // so we NEVER merge a circle-only entry into an ambiguous multi-artist circle,
    // and NEVER merge two distinct artists of the same circle!
    QHash<QString, QSet<QString>> latinCircleArtists;
    QHash<QString, QSet<QString>> jpCircleArtists;
    for (auto it = groups.constBegin(); it != groups.constEnd(); ++it) {
        const GroupInfo& g = it.value();
        if (!g.circle.isEmpty()) {
            const QString ck = key(g.circle);
            const QString artK = canonicalAuthorKey(g.artist);
            if (g.isLatin && !g.isJp) {
                latinCircleArtists[ck].insert(artK);
            } else if (g.isJp && !g.isLatin) {
                jpCircleArtists[ck].insert(artK);
            }
        }
    }

    // Index JP groups by extracted JP artist canonical key (with decorative symbols stripped too)
    QHash<QString, QStringList> jpGroupsByArtistKey;
    for (auto it = groups.constBegin(); it != groups.constEnd(); ++it) {
        const GroupInfo& g = it.value();
        if (g.isJp && !g.isLatin) {
            const QString ak1 = canonicalAuthorKey(g.artist);
            if (!ak1.isEmpty()) {
                jpGroupsByArtistKey[ak1].append(g.key);
            }
            const QString ak2 = casefold(stripJpDecorative(g.artist));
            if (!ak2.isEmpty() && ak2 != ak1) {
                jpGroupsByArtistKey[ak2].append(g.key);
            }
        }
    }

    // Map (jpKey, latinKey) -> pair so we deduplicate and accumulate evidence
    QMap<QPair<QString, QString>, JpLatinAuthorPair> pairMap;

    // -------------------------------------------------------------------------
    // Mechanism A: Direct `title_jp` bridge evidence
    // -------------------------------------------------------------------------
    // 1. Collect JP artist -> Latin author bridges from works whose item.author is Latin
    //    and whose WorkMeta.titleJp has a single-artist JP `[Circle (Artist)]` or `[Artist]` prefix.
    struct BridgeRecord {
        QString latinKey;
        QString jpCircle;
        QString jpArtist;
        QString jpRawDisplay;
        JpAuthorEvidence ev;
    };
    QHash<QString, std::vector<BridgeRecord>> jpArtistToLatinBridges;

    for (const Item& it : effectiveItems) {
        if (it.author.isEmpty()) {
            continue;
        }
        const auto mIt = metaMap.constFind(it.uid);
        if (mIt == metaMap.constEnd() || mIt->titleJp.isEmpty()) {
            continue;
        }
        const JpTitleCreatorInfo jc = extractJpCreatorFromTitle(mIt->titleJp);
        if (!jc.hasCreator() || jc.multipleArtists || jc.artist.isEmpty()) {
            continue;
        }
        if (!containsJapaneseScript(jc.artist) && !containsJapaneseScript(jc.circle)) {
            continue;
        }

        const QString itemAk = canonicalAuthorKey(it.author);
        const auto gIt = groups.constFind(itemAk);
        if (gIt == groups.constEnd()) {
            continue;
        }
        const GroupInfo& g = gIt.value();
        if (!g.isLatin || g.isJp) {
            continue;
        }

        const QString jpArtKey = canonicalAuthorKey(jc.artist);
        if (jpArtKey.isEmpty()) {
            continue;
        }

        BridgeRecord br;
        br.latinKey = g.key;
        br.jpCircle = jc.circle;
        br.jpArtist = jc.artist;
        br.jpRawDisplay = formatAuthorDisplay(jc.circle, jc.artist);
        br.ev.uid = it.uid;
        br.ev.path = it.path;
        br.ev.title = it.title;
        br.ev.titleJp = mIt->titleJp;
        br.ev.extractedCircle = jc.circle;
        br.ev.extractedArtist = jc.artist;
        br.ev.reason = QStringLiteral("Общая работа «%1»: title_jp указывает [%2] для автора «%3»")
                           .arg(it.title, br.jpRawDisplay, g.displayName);

        jpArtistToLatinBridges[jpArtKey].push_back(std::move(br));
    }

    // Emit shared-work pairs (strictly matching by extracted JP ARTIST, never by circle alone!)
    for (auto bIt = jpArtistToLatinBridges.constBegin(); bIt != jpArtistToLatinBridges.constEnd(); ++bIt) {
        const QString& jpArtKey = bIt.key();
        const auto& records = bIt.value();

        // Check if this exact JP artist was bridged to conflicting Latin artists
        QSet<QString> distinctLatinTargets;
        for (const BridgeRecord& br : records) {
            distinctLatinTargets.insert(br.latinKey);
        }
        if (distinctLatinTargets.size() > 1) {
            // Ambiguous: the exact same JP artist appears under multiple distinct Latin authors;
            // skip auto-pairing to avoid merging two different authors.
            continue;
        }

        const QString latinKey = *distinctLatinTargets.constBegin();
        const GroupInfo& latinGroup = groups.value(latinKey);

        // See if there is a separate JP author group in the library for this JP artist
        QStringList matchedJpGroupKeys = jpGroupsByArtistKey.value(jpArtKey);
        if (matchedJpGroupKeys.isEmpty()) {
            const QString stripped = casefold(stripJpDecorative(records.front().jpArtist));
            matchedJpGroupKeys = jpGroupsByArtistKey.value(stripped);
        }
        matchedJpGroupKeys.removeDuplicates();

        if (!matchedJpGroupKeys.isEmpty()) {
            for (const QString& jpGroupKey : matchedJpGroupKeys) {
                const GroupInfo& jpGroup = groups.value(jpGroupKey);
                // Guardrail: if both have explicit artists on the SAME JP circle, ensure they are the same artist
                if (!jpGroup.artist.isEmpty() && !records.front().jpArtist.isEmpty() &&
                    casefold(stripJpDecorative(jpGroup.artist)) !=
                        casefold(stripJpDecorative(records.front().jpArtist))) {
                    continue;
                }

                const QPair<QString, QString> pk{jpGroup.key, latinGroup.key};
                JpLatinAuthorPair& pair = pairMap[pk];
                pair.jpKey = jpGroup.key;
                pair.jpName = jpGroup.displayName;
                pair.jpCircle = !jpGroup.circle.isEmpty() ? jpGroup.circle : records.front().jpCircle;
                pair.jpArtist = !jpGroup.artist.isEmpty() ? jpGroup.artist : records.front().jpArtist;
                pair.latinKey = latinGroup.key;
                pair.latinName = latinGroup.displayName;
                pair.latinCircle = latinGroup.circle;
                pair.latinArtist = latinGroup.artist;
                pair.suggestedTarget = latinGroup.displayName;
                pair.matchKind = QStringLiteral("shared_work");
                pair.confidence = QStringLiteral("high");
                pair.jpItemCount = jpGroup.count;
                pair.latinItemCount = latinGroup.count;
                pair.reason = QStringLiteral("Художник «%1» из title_jp совпадает с японской группой «%2»")
                                  .arg(records.front().jpArtist, jpGroup.displayName);
                for (const BridgeRecord& br : records) {
                    if (std::find(pair.evidence.begin(), pair.evidence.end(), br.ev) == pair.evidence.end()) {
                        pair.evidence.push_back(br.ev);
                    }
                }
            }
        } else if (options.includeTitleJpOnlyPairs) {
            // No standalone JP-author work yet, but title_jp provides a verified JP alias for this Latin author
            const BridgeRecord& first = records.front();
            const QPair<QString, QString> pk{jpArtKey, latinGroup.key};
            JpLatinAuthorPair& pair = pairMap[pk];
            pair.jpKey = jpArtKey;
            pair.jpName = first.jpRawDisplay;
            pair.jpCircle = first.jpCircle;
            pair.jpArtist = first.jpArtist;
            pair.latinKey = latinGroup.key;
            pair.latinName = latinGroup.displayName;
            pair.latinCircle = latinGroup.circle;
            pair.latinArtist = latinGroup.artist;
            pair.suggestedTarget = latinGroup.displayName;
            pair.matchKind = QStringLiteral("shared_work");
            pair.confidence = QStringLiteral("high");
            pair.jpItemCount = 0;
            pair.latinItemCount = latinGroup.count;
            pair.reason = QStringLiteral("Японское написание «%1» извлечено из title_jp работ автора «%2»")
                              .arg(first.jpRawDisplay, latinGroup.displayName);
            for (const BridgeRecord& br : records) {
                if (std::find(pair.evidence.begin(), pair.evidence.end(), br.ev) == pair.evidence.end()) {
                    pair.evidence.push_back(br.ev);
                }
            }
        }
    }

    // -------------------------------------------------------------------------
    // Mechanism B: Optional local offline kana/kanji -> Romaji reading matching
    // -------------------------------------------------------------------------
    if (options.allowReadingDict) {
        const KanjiReadingDict& dict =
            (options.readingDict != nullptr) ? *options.readingDict : KanjiReadingDict::builtin();

        std::vector<const GroupInfo*> jpGroups;
        std::vector<const GroupInfo*> latinGroups;
        for (auto it = groups.constBegin(); it != groups.constEnd(); ++it) {
            const GroupInfo& g = it.value();
            if (g.isJp && !g.isLatin) {
                jpGroups.push_back(&g);
            } else if (g.isLatin && !g.isJp) {
                latinGroups.push_back(&g);
            }
        }

        for (const GroupInfo* jg : jpGroups) {
            // If JP group has a circle, check whether this is a circle-only entry (no artist inside parens)
            const bool jpHasExplicitParens =
                jg->displayName.contains(QLatin1Char('(')) && jg->displayName.contains(QLatin1Char(')'));
            const QString jpArtistName = jg->artist;
            if (jpArtistName.isEmpty()) {
                continue;
            }

            const QStringList jpArtistRoms = dict.romajiCandidates(jpArtistName);
            if (jpArtistRoms.isEmpty()) {
                continue;
            }
            QSet<QString> jpArtistPhonetics;
            for (const QString& r : jpArtistRoms) {
                for (const QString& v : romajiWordOrderVariants(r)) {
                    if (v.size() >= 3) {
                        jpArtistPhonetics.insert(v);
                    }
                }
            }
            if (jpArtistPhonetics.isEmpty()) {
                continue;
            }

            QSet<QString> jpCirclePhonetics;
            if (!jg->circle.isEmpty()) {
                for (const QString& r : dict.romajiCandidates(jg->circle)) {
                    for (const QString& v : romajiWordOrderVariants(r)) {
                        if (v.size() >= 3) {
                            jpCirclePhonetics.insert(v);
                        }
                    }
                }
            }

            // Collect candidate Latin matches for this JP artist
            std::vector<std::pair<const GroupInfo*, bool>> matches;  // (latinGroup, circleAlsoMatched)
            for (const GroupInfo* lg : latinGroups) {
                if (pairMap.contains({jg->key, lg->key})) {
                    continue;
                }
                const QString latArtistName = lg->artist;
                if (latArtistName.isEmpty()) {
                    continue;
                }

                // Check circle match status (for confidence boost and ambiguity guardrails)
                bool circleMatches = false;
                if (!lg->circle.isEmpty() && !jpCirclePhonetics.isEmpty()) {
                    for (const QString& v : romajiWordOrderVariants(lg->circle)) {
                        if (jpCirclePhonetics.contains(v)) {
                            circleMatches = true;
                            break;
                        }
                    }
                }

                // Guardrail: if JP entry has NO explicit artist parens, check it doesn't collide
                // with a multi-artist Latin circle name alone!
                if (!jpHasExplicitParens && !lg->circle.isEmpty()) {
                    const QString latCircleKey = key(lg->circle);
                    if (latinCircleArtists.value(latCircleKey).size() > 1) {
                        bool matchesCircleName = false;
                        for (const QString& v : romajiWordOrderVariants(lg->circle)) {
                            if (jpArtistPhonetics.contains(v)) {
                                matchesCircleName = true;
                                break;
                            }
                        }
                        if (matchesCircleName) {
                            continue;  // Circle-only name must NOT collapse into one of several artists!
                        }
                    }
                }

                // Artist phonetic match (NEVER circle-only!)
                bool artistMatches = false;
                qsizetype matchedLen = 0;
                for (const QString& v : romajiWordOrderVariants(latArtistName)) {
                    if (jpArtistPhonetics.contains(v)) {
                        artistMatches = true;
                        matchedLen = std::max(matchedLen, v.size());
                    }
                }
                if (!artistMatches) {
                    continue;
                }
                // Short 3-char artist names (e.g. "aki") require circle corroboration to avoid false positives
                if (matchedLen < 4 && !circleMatches) {
                    continue;
                }

                matches.emplace_back(lg, circleMatches);
            }

            // Only emit unambiguous reading match (if multiple Latin artists matched, require unique circle match)
            const GroupInfo* winner = nullptr;
            bool winnerCircleMatch = false;
            if (matches.size() == 1) {
                winner = matches[0].first;
                winnerCircleMatch = matches[0].second;
            } else if (matches.size() > 1) {
                int circleMatchedCount = 0;
                for (const auto& [lg, cm] : matches) {
                    if (cm) {
                        winner = lg;
                        winnerCircleMatch = true;
                        ++circleMatchedCount;
                    }
                }
                if (circleMatchedCount != 1) {
                    winner = nullptr;
                }
            }

            if (winner == nullptr) {
                continue;
            }

            const bool usesKanji = containsKanjiOnlyOrMixed(jpArtistName);
            const QPair<QString, QString> pk{jg->key, winner->key};
            JpLatinAuthorPair& pair = pairMap[pk];
            pair.jpKey = jg->key;
            pair.jpName = jg->displayName;
            pair.jpCircle = jg->circle;
            pair.jpArtist = jg->artist;
            pair.latinKey = winner->key;
            pair.latinName = winner->displayName;
            pair.latinCircle = winner->circle;
            pair.latinArtist = winner->artist;
            pair.suggestedTarget = winner->displayName;
            pair.matchKind = usesKanji ? QStringLiteral("kanji_reading") : QStringLiteral("kana_romaji");
            pair.confidence =
                (!usesKanji || winnerCircleMatch) ? QStringLiteral("high") : QStringLiteral("medium");
            pair.jpItemCount = jg->count;
            pair.latinItemCount = winner->count;
            pair.reason =
                usesKanji
                    ? (winnerCircleMatch
                           ? QStringLiteral("Чтение кандзи художника и кружка «%1» совпадает с «%2»")
                                 .arg(jg->displayName, winner->displayName)
                           : QStringLiteral("Чтение кандзи художника «%1» совпадает с «%2»")
                                 .arg(jg->artist, winner->artist))
                    : QStringLiteral("Транслитерация каны «%1» совпадает с «%2»")
                          .arg(jg->artist, winner->artist);

            // Attach representative works from both groups as concrete evidence
            if (!jg->items.empty()) {
                const Item* sampleJp = jg->items.front();
                JpAuthorEvidence ev;
                ev.uid = sampleJp->uid;
                ev.path = sampleJp->path;
                ev.title = sampleJp->title;
                ev.titleJp = metaMap.value(sampleJp->uid).titleJp;
                ev.extractedCircle = jg->circle;
                ev.extractedArtist = jg->artist;
                ev.reason = QStringLiteral("Пример работы под японским именем «%1»").arg(jg->displayName);
                pair.evidence.push_back(std::move(ev));
            }
            if (!winner->items.empty()) {
                const Item* sampleLat = winner->items.front();
                JpAuthorEvidence ev;
                ev.uid = sampleLat->uid;
                ev.path = sampleLat->path;
                ev.title = sampleLat->title;
                ev.titleJp = metaMap.value(sampleLat->uid).titleJp;
                ev.extractedCircle = winner->circle;
                ev.extractedArtist = winner->artist;
                ev.reason = QStringLiteral("Пример работы под латинским именем «%1»").arg(winner->displayName);
                pair.evidence.push_back(std::move(ev));
            }
        }
    }

    std::vector<JpLatinAuthorPair> out;
    out.reserve(static_cast<std::size_t>(pairMap.size()));
    for (auto it = pairMap.begin(); it != pairMap.end(); ++it) {
        out.push_back(std::move(it.value()));
    }

    std::sort(out.begin(), out.end(), [](const JpLatinAuthorPair& a, const JpLatinAuthorPair& b) {
        const int rankA = (a.confidence == QLatin1String("high")) ? 0 : 1;
        const int rankB = (b.confidence == QLatin1String("high")) ? 0 : 1;
        const int kindA = (a.matchKind == QLatin1String("shared_work")) ? 0 : 1;
        const int kindB = (b.matchKind == QLatin1String("shared_work")) ? 0 : 1;
        return std::tuple{rankA, kindA, -(a.jpItemCount + a.latinItemCount), a.latinName, a.jpName} <
               std::tuple{rankB, kindB, -(b.jpItemCount + b.latinItemCount), b.latinName, b.jpName};
    });
    return out;
}

JpAuthorPairConfirmation confirmJpLatinAuthorPair(Store& store,
                                                  const std::vector<Item>& rawItems,
                                                  const DecisionsMap& decisions,
                                                  const JpLatinAuthorPair& pair,
                                                  const QString& preferredTarget) {
    const QString target =
        cleanAuthorName(preferredTarget.isEmpty() ? pair.suggestedTarget : preferredTarget);
    if (target.isEmpty()) {
        throw mma::diag::AppError("Целевое имя автора не может быть пустым.", "ValueError");
    }

    const DecisionsMap before = store.decisions();
    QStringList sourceKeys;
    if (!pair.jpKey.isEmpty()) {
        sourceKeys.append(pair.jpKey);
    }
    if (!pair.latinKey.isEmpty()) {
        sourceKeys.append(pair.latinKey);
    }

    const MergeAuthorsResult mergeRes =
        mergeAuthorsInStore(store, rawItems, decisions, sourceKeys, target);

    // Ensure the JP display name and (when distinct and safe) JP artist key are persisted as aliases
    // even when `jpItemCount == 0` (title_jp-only discovery), so both scripts always link cleanly!
    QStringList extraSubjects;
    auto pushSubject = [&](const QString& raw) {
        const QString k = key(raw);
        if (!k.isEmpty() && k != key(target) && !extraSubjects.contains(k)) {
            extraSubjects.append(k);
        }
    };
    pushSubject(pair.jpName);
    if (!pair.jpArtist.isEmpty()) {
        pushSubject(pair.jpArtist);
    }
    for (const QString& subj : extraSubjects) {
        store.decide(QStringLiteral("alias"), subj, JsonValue(target));
    }

    const DecisionsMap after = store.decisions();
    JpAuthorPairConfirmation conf;
    conf.targetName = target;
    conf.affectedItems = mergeRes.affectedItems;
    for (auto it = after.constBegin(); it != after.constEnd(); ++it) {
        if (it.key().first != QLatin1String("alias")) {
            continue;
        }
        const auto prevIt = before.constFind(it.key());
        if (prevIt == before.constEnd()) {
            conf.writtenAliasSubjects.append(it.key().second);
        } else if (!(prevIt.value() == it.value())) {
            conf.writtenAliasSubjects.append(it.key().second);
            conf.previousAliasValues.insert(it.key().second, prevIt.value());
        }
    }
    return conf;
}

int undoJpLatinAuthorPair(Store& store, const JpAuthorPairConfirmation& confirmation) {
    int reverted = 0;
    QStringList toRemove;
    for (const QString& subj : confirmation.writtenAliasSubjects) {
        if (confirmation.previousAliasValues.contains(subj)) {
            store.decide(QStringLiteral("alias"), subj, confirmation.previousAliasValues.value(subj));
            ++reverted;
        } else {
            toRemove.append(subj);
        }
    }
    if (!toRemove.isEmpty()) {
        reverted += unmergeAuthorAliases(store, toRemove);
    }
    return reverted;
}

QMap<QString, QStringList> buildAuthorAlternateNamesMap(const DecisionsMap& decisions,
                                                        const std::vector<Item>* effectiveItems,
                                                        const QMap<QString, WorkMeta>* metaMap) {
    QMap<QString, QStringList> out;
    auto addAlt = [&](const QString& authorKey, const QString& alt) {
        if (authorKey.isEmpty() || alt.isEmpty()) {
            return;
        }
        QStringList& list = out[authorKey];
        if (!list.contains(alt)) {
            list.append(alt);
        }
    };

    // 1. All saved alias decisions pointing (directly or via chain) to a canonical author key
    for (auto it = decisions.constBegin(); it != decisions.constEnd(); ++it) {
        if (it.key().first != QLatin1String("alias") || !it.value().isString()) {
            continue;
        }
        const QString subject = it.key().second;
        const QString rawTarget = it.value().toString();
        const QString resolved = resolveAuthorAlias(rawTarget, decisions);
        const QString targetKey = canonicalAuthorKey(resolved);
        if (targetKey.isEmpty()) {
            continue;
        }
        addAlt(targetKey, subject);
        addAlt(targetKey, rawTarget);
        const QString subjArtist = extractArtist(subject);
        if (!subjArtist.isEmpty() && subjArtist != subject) {
            addAlt(targetKey, subjArtist);
        }
        const QString subjCircle = extractCircleOnly(subject);
        if (!subjCircle.isEmpty()) {
            addAlt(targetKey, subjCircle);
        }
    }

    // 2. Single-artist JP creator extracted from `title_jp` of works belonging to each author
    if (effectiveItems != nullptr && metaMap != nullptr) {
        for (const Item& it : *effectiveItems) {
            if (it.author.isEmpty()) {
                continue;
            }
            const auto mIt = metaMap->constFind(it.uid);
            if (mIt == metaMap->constEnd() || mIt->titleJp.isEmpty()) {
                continue;
            }
            const JpTitleCreatorInfo jc = extractJpCreatorFromTitle(mIt->titleJp);
            if (!jc.hasCreator() || jc.multipleArtists) {
                continue;
            }
            const QString ak = canonicalAuthorKey(it.author);
            if (!jc.artist.isEmpty()) {
                addAlt(ak, jc.artist);
            }
            if (!jc.circle.isEmpty()) {
                addAlt(ak, jc.circle);
            }
            if (!jc.rawCreator.isEmpty()) {
                addAlt(ak, jc.rawCreator);
            }
        }
    }

    return out;
}

}  // namespace mma::core
