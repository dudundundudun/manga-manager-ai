#include "core/search.hpp"

#include "core/jp_authors.hpp"
#include "core/parser.hpp"
#include "core/tag_synonyms.hpp"
#include "core/win_paths.hpp"

#include <QHash>
#include <QRegularExpression>

#include <algorithm>
#include <limits>
#include <tuple>
#include <utility>

namespace mma::core {

namespace {

constexpr auto kRxUnicodeCI =
    QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption;

struct AutoTagRule {
    QString tagName;
    QRegularExpression pattern;
};

const std::vector<AutoTagRule>& autoTagRules() {
    static const std::vector<AutoTagRule> rules = {
        {QStringLiteral("full color"),
         QRegularExpression(QStringLiteral(R"(\b(?:full[\s_-]?colou?r|colou?rized)\b|フルカラー|全彩)"), kRxUnicodeCI)},
        {QStringLiteral("uncensored"),
         QRegularExpression(QStringLiteral(R"(\b(?:uncensored|decensored|unmosaic)\b|無修正)"), kRxUnicodeCI)},
        {QStringLiteral("digital"),
         QRegularExpression(QStringLiteral(R"(\b(?:digital|dl[\s_-]?ban)\b|DL版|デジタル)"), kRxUnicodeCI)},
        {QStringLiteral("cg"),
         QRegularExpression(QStringLiteral(R"(\bcg[\s_-]?(?:set|pack|collection)\b|CG集)"), kRxUnicodeCI)},
        {QStringLiteral("3d"),
         QRegularExpression(QStringLiteral(R"((?:\[|\()3d(?:\]|\))|\b3dcg\b)"), kRxUnicodeCI)},
        {QStringLiteral("complete"),
         QRegularExpression(QStringLiteral(R"(\b(?:complete|completed|finished)\b|完結)"), kRxUnicodeCI)},
        {QStringLiteral("ongoing"),
         QRegularExpression(QStringLiteral(R"(\b(?:ongoing|wip)\b|連載中)"), kRxUnicodeCI)},
        {QStringLiteral("anthology"),
         QRegularExpression(QStringLiteral(R"(\banthology\b|アンソロジー)"), kRxUnicodeCI)},
        {QStringLiteral("tankobon"),
         QRegularExpression(QStringLiteral(R"(\btankobon\b|単行本)"), kRxUnicodeCI)},
        {QStringLiteral("ai"),
         QRegularExpression(QStringLiteral(R"((?:\[|\()ai(?:\s+generated)?(?:\]|\)))"), kRxUnicodeCI)},
    };
    return rules;
}

QString stripQuotes(const QString& val) {
    if (val.size() >= 2 && val.front() == val.back() &&
        (val.front() == QLatin1Char('"') || val.front() == QLatin1Char('\''))) {
        return val.mid(1, val.size() - 2);
    }
    return val;
}

void applyMin(std::optional<int>& cur, int val) {
    cur = cur.has_value() ? std::max(*cur, val) : val;
}

void applyMax(std::optional<int>& cur, int val) {
    cur = cur.has_value() ? std::min(*cur, val) : val;
}

std::optional<int> extractYear(const WorkMeta* meta) {
    if (meta == nullptr || meta->releaseDate.isEmpty()) {
        return std::nullopt;
    }
    static const QRegularExpression reYear(QStringLiteral(R"(\b(19\d{2}|20\d{2})\b)"));
    const QRegularExpressionMatch m = reYear.match(meta->releaseDate);
    if (!m.hasMatch()) {
        return std::nullopt;
    }
    return m.captured(1).toInt();
}

qint64 dateSortValue(const WorkMeta* meta) {
    if (meta == nullptr || meta->releaseDate.isEmpty()) {
        return 0;
    }
    static const QRegularExpression reHasYear(QStringLiteral(R"(\d{4})"));
    if (!reHasYear.match(meta->releaseDate).hasMatch()) {
        return 0;
    }
    static const QRegularExpression reNonDigit(QStringLiteral(R"(\D)"));
    QString digits = meta->releaseDate.left(10);
    digits.remove(reNonDigit);
    while (digits.size() < 8) {
        digits.append(QLatin1Char('0'));
    }
    return digits.toLongLong();
}

}  // namespace

QStringList itemTags(const Item& item, const WorkMeta* meta) {
    QStringList collected;
    if (meta != nullptr && !meta->tags.isEmpty()) {
        collected.append(normalizeTags(meta->tags));
    }
    for (const QString& fieldName : {QStringLiteral("Tags"), QStringLiteral("Genre"), QStringLiteral("Characters")}) {
        const QString val = item.xml.value(fieldName).toString();
        if (!val.isEmpty()) {
            collected.append(normalizeTags(val));
        }
    }

    const QString leafName = winFileName(item.path);
    const QString rawName = leafName + QLatin1Char(' ') + item.title;
    for (const AutoTagRule& rule : autoTagRules()) {
        if (rule.pattern.match(rawName).hasMatch()) {
            collected.append(rule.tagName);
        }
    }

    static const QRegularExpression reEvent(
        QStringLiteral(R"(\(\s*(C\d{2,3}|COMITIA\d+|SC\d+|Reitaisai\d*|Comic1☆?\d*)\s*\))"),
        kRxUnicodeCI);
    const QRegularExpressionMatch mEv = reEvent.match(leafName);
    if (mEv.hasMatch()) {
        collected.append(mEv.captured(1).toUpper());
    }

    return normalizeTags(collected);
}

SmartQuery parseSmartQuery(const QString& text) {
    SmartQuery sq;
    QString raw = norm(text).trimmed();
    if (raw.isEmpty()) {
        return sq;
    }

    // Pre-parse natural Russian/English multi-word page phrases: "от 50 стр", "до 30 стр", "20-80 стр", "50+ стр"
    auto replaceAllWith = [](QString& target, const QRegularExpression& rx,
                             const std::function<void(const QRegularExpressionMatch&)>& cb) {
        QString out;
        qsizetype last = 0;
        auto it = rx.globalMatch(target);
        while (it.hasNext()) {
            const QRegularExpressionMatch m = it.next();
            out.append(target.mid(last, m.capturedStart() - last));
            cb(m);
            out.append(QLatin1Char(' '));
            last = m.capturedEnd();
        }
        out.append(target.mid(last));
        target = std::move(out);
    };

    static const QRegularExpression reOt(
        QStringLiteral(R"(\bот\s+(\d{1,5})\s*(?:стр\.?|страниц[аы]?|pages?|p)\b)"), kRxUnicodeCI);
    static const QRegularExpression reDo(
        QStringLiteral(R"(\bдо\s+(\d{1,5})\s*(?:стр\.?|страниц[аы]?|pages?|p)\b)"), kRxUnicodeCI);
    static const QRegularExpression reRangeWord(
        QStringLiteral(R"(\b(\d{1,5})\s*[-–—]\s*(\d{1,5})\s*(?:стр\.?|страниц[аы]?|pages?|p)\b)"), kRxUnicodeCI);
    static const QRegularExpression rePlusWord(
        QStringLiteral(R"(\b(\d{1,5})\+\s*(?:стр\.?|страниц[аы]?|pages?|p)?\b)"), kRxUnicodeCI);

    replaceAllWith(raw, reOt, [&](const QRegularExpressionMatch& m) {
        applyMin(sq.minPages, m.captured(1).toInt());
    });
    replaceAllWith(raw, reDo, [&](const QRegularExpressionMatch& m) {
        applyMax(sq.maxPages, m.captured(1).toInt());
    });
    replaceAllWith(raw, reRangeWord, [&](const QRegularExpressionMatch& m) {
        int lo = m.captured(1).toInt();
        int hi = m.captured(2).toInt();
        if (lo > hi) std::swap(lo, hi);
        applyMin(sq.minPages, lo);
        applyMax(sq.maxPages, hi);
    });
    replaceAllWith(raw, rePlusWord, [&](const QRegularExpressionMatch& m) {
        applyMin(sq.minPages, m.captured(1).toInt());
    });

    static const QRegularExpression reToken(
        QStringLiteral(R"([^\s"']*"[^"]*"|[^\s"']*'[^']*'|\S+)"));
    static const QRegularExpression reYearExpr(
        QStringLiteral(R"(\A(?:год|year|y)\s*(>=|<=|>|<|:|=)\s*(\d{4})(?:[-–—](\d{4}))?\z)"), kRxUnicodeCI);
    static const QRegularExpression rePageExpr(
        QStringLiteral(
            R"(\A(?:(?:стр|страниц[аы]?|pages?|pg|p)\s*[:=]?\s*)?)"
            R"((?:(>=|<=|>|<|=)\s*(\d{1,5})|(\d{1,5})\s*[-–—..]+\s*(\d{1,5})|(\d{1,5})\+)\z)"),
        kRxUnicodeCI);
    static const QRegularExpression reHasPagePrefix(
        QStringLiteral(R"(\A(?:стр|страниц|page|pg|p))"), kRxUnicodeCI);
    static const QRegularExpression rePrefix(
        QStringLiteral(R"(\A(-?)(тег|теги|tag|tags|автор|author|язык|lang|формат|format|серия|series)\s*:\s*(.+)\z)"),
        kRxUnicodeCI);

    auto tokIt = reToken.globalMatch(raw);
    while (tokIt.hasNext()) {
        const QString tok = tokIt.next().captured(0);
        if (tok.startsWith(QLatin1Char('"')) || tok.startsWith(QLatin1Char('\''))) {
            const QString phrase = stripQuotes(tok).trimmed();
            if (!phrase.isEmpty()) {
                sq.terms.append(phrase);
            }
            continue;
        }

        // 1. Hashtag tags
        if (tok.startsWith(QStringLiteral("-#")) && tok.size() > 2) {
            sq.excludeTags.append(normalizeTags(stripQuotes(tok.mid(2))));
            continue;
        }
        if (tok.startsWith(QLatin1Char('#')) && tok.size() > 1) {
            sq.includeTags.append(normalizeTags(stripQuotes(tok.mid(1))));
            continue;
        }

        // 2. Year expression
        const QRegularExpressionMatch mYr = reYearExpr.match(tok);
        if (mYr.hasMatch()) {
            const QString op = mYr.captured(1);
            const int y1 = mYr.captured(2).toInt();
            const QString y2Str = mYr.captured(3);
            if (!y2Str.isEmpty()) {
                int lo = y1;
                int hi = y2Str.toInt();
                if (lo > hi) std::swap(lo, hi);
                applyMin(sq.minYear, lo);
                applyMax(sq.maxYear, hi);
            } else if (op == QLatin1String(":") || op == QLatin1String("=")) {
                applyMin(sq.minYear, y1);
                applyMax(sq.maxYear, y1);
            } else if (op == QLatin1String(">=")) {
                applyMin(sq.minYear, y1);
            } else if (op == QLatin1String(">")) {
                applyMin(sq.minYear, y1 + 1);
            } else if (op == QLatin1String("<=")) {
                applyMax(sq.maxYear, y1);
            } else if (op == QLatin1String("<")) {
                applyMax(sq.maxYear, y1 - 1);
            }
            continue;
        }

        // 3. Page expression
        const QRegularExpressionMatch mPg = rePageExpr.match(tok);
        if (mPg.hasMatch()) {
            const QString op = mPg.captured(1);
            const QString val = mPg.captured(2);
            const QString r1 = mPg.captured(3);
            const QString r2 = mPg.captured(4);
            const QString plusVal = mPg.captured(5);
            const bool hasPrefix = reHasPagePrefix.match(tok).hasMatch();

            if (!op.isEmpty()) {
                const int n = val.toInt();
                if (op == QLatin1String(">")) {
                    applyMin(sq.minPages, n + 1);
                } else if (op == QLatin1String(">=")) {
                    applyMin(sq.minPages, n);
                } else if (op == QLatin1String("<")) {
                    applyMax(sq.maxPages, std::max(0, n - 1));
                } else if (op == QLatin1String("<=")) {
                    applyMax(sq.maxPages, n);
                } else if (op == QLatin1String("=") && hasPrefix) {
                    applyMin(sq.minPages, n);
                    applyMax(sq.maxPages, n);
                } else {
                    sq.terms.append(tok);
                }
                continue;
            }
            if (!r1.isEmpty() && !r2.isEmpty()) {
                int lo = r1.toInt();
                int hi = r2.toInt();
                if (!hasPrefix && lo >= 1980 && lo <= 2035 && hi >= 1980 && hi <= 2035) {
                    sq.terms.append(tok);
                } else {
                    if (lo > hi) std::swap(lo, hi);
                    applyMin(sq.minPages, lo);
                    applyMax(sq.maxPages, hi);
                }
                continue;
            }
            if (!plusVal.isEmpty()) {
                applyMin(sq.minPages, plusVal.toInt());
                continue;
            }
        }

        // 4. Key:value prefixes
        const QRegularExpressionMatch mPref = rePrefix.match(tok);
        if (mPref.hasMatch()) {
            const bool neg = !mPref.captured(1).isEmpty();
            const QString fieldRaw = casefold(mPref.captured(2));
            const QString val = stripQuotes(mPref.captured(3)).trimmed();
            if (fieldRaw == QStringLiteral("тег") || fieldRaw == QStringLiteral("теги") ||
                fieldRaw == QStringLiteral("tag") || fieldRaw == QStringLiteral("tags")) {
                if (neg) {
                    sq.excludeTags.append(normalizeTags(val));
                } else {
                    sq.includeTags.append(normalizeTags(val));
                }
                continue;
            }
            if (fieldRaw == QStringLiteral("автор") || fieldRaw == QStringLiteral("author")) {
                sq.author = val;
                continue;
            }
            if (fieldRaw == QStringLiteral("язык") || fieldRaw == QStringLiteral("lang")) {
                const QString v = casefold(val);
                if (v == QStringLiteral("нет") || v == QStringLiteral("none") ||
                    v == QStringLiteral("без") || v == QStringLiteral("-")) {
                    sq.lang = QStringLiteral("__none__");
                } else {
                    sq.lang = val.toUpper();
                }
                continue;
            }
            if (fieldRaw == QStringLiteral("формат") || fieldRaw == QStringLiteral("format")) {
                const QString v = casefold(val);
                if (v == QStringLiteral("архив") || v == QStringLiteral("archive") ||
                    v == QStringLiteral("zip") || v == QStringLiteral("cbz")) {
                    sq.fmt = QStringLiteral("archive");
                } else if (v == QStringLiteral("папка") || v == QStringLiteral("folder") ||
                           v == QStringLiteral("dir")) {
                    sq.fmt = QStringLiteral("folder");
                }
                continue;
            }
            if (fieldRaw == QStringLiteral("серия") || fieldRaw == QStringLiteral("series")) {
                sq.terms.append(val);
                continue;
            }
        }

        // 5. General exclusion: -word
        if (tok.startsWith(QLatin1Char('-')) && tok.size() > 1) {
            const QString ex = stripQuotes(tok.mid(1)).trimmed();
            if (!ex.isEmpty()) {
                sq.excludeTerms.append(ex);
            }
            continue;
        }

        sq.terms.append(tok);
    }

    return sq;
}

std::vector<Item> filterAndSort(const std::vector<Item>& items,
                                const SearchFilter& flt,
                                const QMap<QString, WorkMeta>* metaMap,
                                const QSet<QString>* readyUids,
                                const QMap<QString, QString>* authorDisplayMap,
                                const QMap<QString, QStringList>* authorAltNamesMap,
                                const QMap<QString, int>* chronologyRanks) {
    const SmartQuery sq = parseSmartQuery(flt.query);

    std::optional<int> minPages = flt.minPages;
    if (sq.minPages.has_value()) applyMin(minPages, *sq.minPages);
    std::optional<int> maxPages = flt.maxPages;
    if (sq.maxPages.has_value()) applyMax(maxPages, *sq.maxPages);

    QStringList combinedInc = flt.includeTags;
    combinedInc.append(sq.includeTags);
    QStringList combinedExc = flt.excludeTags;
    combinedExc.append(sq.excludeTags);

    const QStringList reqTags = normalizeTags(combinedInc);
    const QStringList banTags = normalizeTags(combinedExc);

    struct ExpandedTagQuery {
        QString literalCf;
        QStringList englishSynonyms;
    };
    auto makeExpandedTag = [](const QString& rawTag) {
        ExpandedTagQuery etq;
        etq.literalCf = casefold(rawTag);
        etq.englishSynonyms = expandRussianTagSynonyms(rawTag);
        return etq;
    };
    std::vector<ExpandedTagQuery> reqTagQueries;
    reqTagQueries.reserve(static_cast<std::size_t>(reqTags.size()));
    for (const QString& t : reqTags) reqTagQueries.push_back(makeExpandedTag(t));
    std::vector<ExpandedTagQuery> banTagQueries;
    banTagQueries.reserve(static_cast<std::size_t>(banTags.size()));
    for (const QString& t : banTags) banTagQueries.push_back(makeExpandedTag(t));

    const QString effLang = (!flt.lang.isEmpty() && flt.lang != QLatin1String("all"))
                                ? flt.lang
                                : (!sq.lang.isEmpty() ? sq.lang : QStringLiteral("all"));
    const QString effFmt = (!flt.fmt.isEmpty() && flt.fmt != QLatin1String("all"))
                               ? flt.fmt
                               : (!sq.fmt.isEmpty() ? sq.fmt : QStringLiteral("all"));
    const QString authorSub = sq.author.isEmpty() ? QString() : key(sq.author);

    struct ExpandedTermQuery {
        QString literalKey;
        QStringList englishSynonyms;
    };
    std::vector<ExpandedTermQuery> reqTermQueries;
    for (const QString& t : sq.terms) {
        const QString kt = key(t);
        if (!kt.isEmpty()) {
            reqTermQueries.push_back(ExpandedTermQuery{kt, expandRussianTagSynonyms(t)});
        }
    }
    std::vector<ExpandedTermQuery> banTermQueries;
    for (const QString& t : sq.excludeTerms) {
        const QString kt = key(t);
        if (!kt.isEmpty()) {
            banTermQueries.push_back(ExpandedTermQuery{kt, expandRussianTagSynonyms(t)});
        }
    }

    QSet<QString> allowedAuthorKeys;
    for (const QString& ak : flt.authorKeys) {
        allowedAuthorKeys.insert(ak);
    }

    auto findMeta = [&](const QString& uid) -> const WorkMeta* {
        if (metaMap == nullptr) return nullptr;
        const auto it = metaMap->constFind(uid);
        return (it != metaMap->constEnd()) ? &it.value() : nullptr;
    };

    auto displayAuthor = [&](const Item& it) -> QString {
        if (it.author.isEmpty()) return {};
        if (authorDisplayMap != nullptr) {
            const QString ak = canonicalAuthorKey(it.author);
            if (authorDisplayMap->contains(ak)) {
                return authorDisplayMap->value(ak);
            }
        }
        return it.author;
    };

    std::vector<Item> out;
    out.reserve(items.size());

    for (const Item& it : items) {
        // 1. Author sidebar filter
        if (!allowedAuthorKeys.isEmpty()) {
            if (it.author.isEmpty() || !allowedAuthorKeys.contains(canonicalAuthorKey(it.author))) {
                continue;
            }
        } else if (flt.authorKey == QLatin1String("__none__")) {
            if (!it.author.isEmpty()) continue;
        } else if (!flt.authorKey.isEmpty() && flt.authorKey != QLatin1String("__all__")) {
            if (it.author.isEmpty() || canonicalAuthorKey(it.author) != flt.authorKey) continue;
        }

        // 2. Format filter
        if (effFmt == QLatin1String("archive") && !it.isArchive) continue;
        if (effFmt == QLatin1String("folder") && it.isArchive) continue;

        // 3. Language filter
        if (effLang == QLatin1String("__none__")) {
            if (!it.lang.isEmpty()) continue;
        } else if (effLang != QLatin1String("all")) {
            if (it.lang.toUpper() != effLang.toUpper()) continue;
        }

        // 4. Page count filter
        const int pages = static_cast<int>(it.pages.size());
        if (minPages.has_value() && pages < *minPages) continue;
        if (maxPages.has_value() && pages > *maxPages) continue;

        const WorkMeta* meta = findMeta(it.uid);
        const QStringList tags = itemTags(it, meta);
        QStringList tagsCf;
        tagsCf.reserve(tags.size());
        for (const QString& t : tags) tagsCf.append(casefold(t));

        // 5. Status filter
        const bool isReady = (readyUids != nullptr && readyUids->contains(it.uid));
        if (flt.status == QLatin1String("unsorted") && isReady) continue;
        if (flt.status == QLatin1String("ready") && !isReady) continue;
        if (flt.status == QLatin1String("tagged") && tags.isEmpty()) continue;
        if (flt.status == QLatin1String("untagged") && !tags.isEmpty()) continue;

        // 6. Year filter
        if (sq.minYear.has_value() || sq.maxYear.has_value()) {
            const auto yr = extractYear(meta);
            if (!yr.has_value()) continue;
            if (sq.minYear.has_value() && *yr < *sq.minYear) continue;
            if (sq.maxYear.has_value() && *yr > *sq.maxYear) continue;
        }

        // 7. Author substring filter (includes linked JP/Latin alternate spellings & extracted title_jp creator)
        const QString dispAuth = displayAuthor(it);
        QStringList altAuthorNames;
        if (authorAltNamesMap != nullptr && !it.author.isEmpty()) {
            const QString ak = canonicalAuthorKey(it.author);
            if (authorAltNamesMap->contains(ak)) {
                altAuthorNames = authorAltNamesMap->value(ak);
            }
        }
        if (!authorSub.isEmpty()) {
            QStringList authHay = {it.author, dispAuth};
            authHay.append(altAuthorNames);
            if (meta != nullptr && !meta->titleJp.isEmpty()) {
                const JpTitleCreatorInfo jc = extractJpCreatorFromTitle(meta->titleJp);
                if (jc.hasCreator() && !jc.multipleArtists) {
                    if (!jc.rawCreator.isEmpty()) authHay.append(jc.rawCreator);
                    if (!jc.artist.isEmpty()) authHay.append(jc.artist);
                    if (!jc.circle.isEmpty()) authHay.append(jc.circle);
                }
            }
            if (!key(authHay.join(QLatin1Char(' '))).contains(authorSub)) {
                continue;
            }
        }

        // 8. Tag filters (substring match within normalized tags + Russian->English tag synonyms)
        auto tagListMatches = [&](const ExpandedTagQuery& etq) -> bool {
            for (const QString& t : tagsCf) {
                if (t.contains(etq.literalCf)) {
                    return true;
                }
                for (const QString& enSyn : etq.englishSynonyms) {
                    if (t == enSyn || t.contains(enSyn)) {
                        return true;
                    }
                }
            }
            return false;
        };
        if (!reqTagQueries.empty()) {
            bool allMatch = true;
            for (const ExpandedTagQuery& rt : reqTagQueries) {
                if (!tagListMatches(rt)) {
                    allMatch = false;
                    break;
                }
            }
            if (!allMatch) continue;
        }
        if (!banTagQueries.empty()) {
            bool anyBanned = false;
            for (const ExpandedTagQuery& bt : banTagQueries) {
                if (tagListMatches(bt)) {
                    anyBanned = true;
                    break;
                }
            }
            if (anyBanned) continue;
        }

        // 9. Multi-word full-text search across all metadata fields (+ Russian tag synonym expansion)
        if (!reqTermQueries.empty() || !banTermQueries.empty()) {
            QStringList hayParts;
            auto pushNonEmpty = [&](const QString& s) {
                if (!s.isEmpty()) hayParts.append(s);
            };
            pushNonEmpty(it.title);
            pushNonEmpty(it.author);
            pushNonEmpty(dispAuth);
            if (!altAuthorNames.isEmpty()) {
                pushNonEmpty(altAuthorNames.join(QLatin1Char(' ')));
            }
            pushNonEmpty(winFileName(it.path));
            pushNonEmpty(it.translator);
            pushNonEmpty(it.lang);
            pushNonEmpty(it.parsed.codes.join(QLatin1Char(' ')));
            if (meta != nullptr) {
                pushNonEmpty(meta->titleJp);
                pushNonEmpty(meta->series);
                pushNonEmpty(meta->rjCode);
                pushNonEmpty(meta->releaseDate);
                pushNonEmpty(meta->note);
            }
            pushNonEmpty(tags.join(QLatin1Char(' ')));
            pushNonEmpty(it.xml.value(QStringLiteral("Summary")).toString());

            const QString hay = key(hayParts.join(QLatin1Char(' ')));
            auto termMatches = [&](const ExpandedTermQuery& etq) -> bool {
                if (hay.contains(etq.literalKey)) {
                    return true;
                }
                for (const QString& enSyn : etq.englishSynonyms) {
                    for (const QString& t : tagsCf) {
                        if (t == enSyn || t.contains(enSyn)) {
                            return true;
                        }
                    }
                }
                return false;
            };
            bool ok = true;
            for (const ExpandedTermQuery& term : reqTermQueries) {
                if (!termMatches(term)) {
                    ok = false;
                    break;
                }
            }
            if (!ok) continue;
            for (const ExpandedTermQuery& term : banTermQueries) {
                if (termMatches(term)) {
                    ok = false;
                    break;
                }
            }
            if (!ok) continue;
        }

        out.push_back(it);
    }

    // Sort using precomputed keys (Schwartzian transform: O(N) calls to natural() instead of O(N log N))
    const std::size_t n = out.size();
    if (n <= 1) {
        return out;
    }

    std::vector<std::size_t> order(n);
    for (std::size_t i = 0; i < n; ++i) order[i] = i;

    if (flt.sortBy == QLatin1String("pages_desc")) {
        struct Key {
            qsizetype negPages;
            NaturalKey title;
            NaturalKey path;
            bool operator<(const Key& o) const {
                return std::tie(negPages, title, path) < std::tie(o.negPages, o.title, o.path);
            }
        };
        std::vector<Key> keys;
        keys.reserve(n);
        for (const Item& it : out) {
            keys.push_back(Key{-static_cast<qsizetype>(it.pages.size()), natural(it.title), natural(it.path)});
        }
        std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return keys[a] < keys[b]; });
    } else if (flt.sortBy == QLatin1String("pages_asc")) {
        struct Key {
            qsizetype pages;
            NaturalKey title;
            NaturalKey path;
            bool operator<(const Key& o) const {
                return std::tie(pages, title, path) < std::tie(o.pages, o.title, o.path);
            }
        };
        std::vector<Key> keys;
        keys.reserve(n);
        for (const Item& it : out) {
            keys.push_back(Key{static_cast<qsizetype>(it.pages.size()), natural(it.title), natural(it.path)});
        }
        std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return keys[a] < keys[b]; });
    } else if (flt.sortBy == QLatin1String("size_desc")) {
        struct Key {
            qint64 negSize;
            NaturalKey title;
            NaturalKey path;
            bool operator<(const Key& o) const {
                return std::tie(negSize, title, path) < std::tie(o.negSize, o.title, o.path);
            }
        };
        std::vector<Key> keys;
        keys.reserve(n);
        for (const Item& it : out) {
            keys.push_back(Key{-it.totalSize(), natural(it.title), natural(it.path)});
        }
        std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return keys[a] < keys[b]; });
    } else if (flt.sortBy == QLatin1String("chronology") || flt.sortBy == QLatin1String("date_asc")) {
        const bool singleAuthor =
            (!flt.authorKey.isEmpty() && flt.authorKey != QLatin1String("__all__") &&
             flt.authorKey != QLatin1String("__none__")) ||
            (flt.authorKeys.size() == 1);
        constexpr int kNoRank = std::numeric_limits<int>::max();
        constexpr qint64 kNoDate = std::numeric_limits<qint64>::max();

        if (singleAuthor) {
            struct Key {
                int bucket;  // 0: verified rank, 1: dated only, 2: undated/unchecked
                int rank;
                qint64 dateAsc;
                NaturalKey title;
                NaturalKey path;
                bool operator<(const Key& o) const {
                    return std::tie(bucket, rank, dateAsc, title, path) <
                           std::tie(o.bucket, o.rank, o.dateAsc, o.title, o.path);
                }
            };
            std::vector<Key> keys;
            keys.reserve(n);
            for (const Item& it : out) {
                const int rk = (chronologyRanks != nullptr) ? chronologyRanks->value(it.uid, 0) : 0;
                const qint64 dt = dateSortValue(findMeta(it.uid));
                const int bucket = (rk > 0) ? 0 : ((dt > 0) ? 1 : 2);
                keys.push_back(Key{bucket, rk > 0 ? rk : kNoRank, dt > 0 ? dt : kNoDate,
                                   natural(it.title), natural(it.path)});
            }
            std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return keys[a] < keys[b]; });
        } else {
            const QString emptySentinel(1, QChar(0xFFFF));
            struct Key {
                int bucket;  // 0: dated, 1: ranked without date, 2: undated/unchecked
                qint64 dateAsc;
                NaturalKey author;
                int rank;
                NaturalKey title;
                NaturalKey path;
                bool operator<(const Key& o) const {
                    return std::tie(bucket, dateAsc, author, rank, title, path) <
                           std::tie(o.bucket, o.dateAsc, o.author, o.rank, o.title, o.path);
                }
            };
            std::vector<Key> keys;
            keys.reserve(n);
            for (const Item& it : out) {
                const int rk = (chronologyRanks != nullptr) ? chronologyRanks->value(it.uid, 0) : 0;
                const qint64 dt = dateSortValue(findMeta(it.uid));
                const int bucket = (dt > 0) ? 0 : ((rk > 0) ? 1 : 2);
                const QString da = displayAuthor(it);
                keys.push_back(Key{bucket, dt > 0 ? dt : kNoDate,
                                   natural(da.isEmpty() ? emptySentinel : da),
                                   rk > 0 ? rk : kNoRank, natural(it.title), natural(it.path)});
            }
            std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return keys[a] < keys[b]; });
        }
    } else if (flt.sortBy == QLatin1String("date_desc")) {
        struct Key {
            qint64 negDate;
            NaturalKey title;
            bool operator<(const Key& o) const {
                return std::tie(negDate, title) < std::tie(o.negDate, o.title);
            }
        };
        std::vector<Key> keys;
        keys.reserve(n);
        for (const Item& it : out) {
            keys.push_back(Key{-dateSortValue(findMeta(it.uid)), natural(it.title)});
        }
        std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return keys[a] < keys[b]; });
    } else if (flt.sortBy == QLatin1String("title")) {
        struct Key {
            NaturalKey title;
            NaturalKey path;
            bool operator<(const Key& o) const {
                return std::tie(title, path) < std::tie(o.title, o.path);
            }
        };
        std::vector<Key> keys;
        keys.reserve(n);
        for (const Item& it : out) {
            const QString t = !it.title.isEmpty() ? it.title : winFileName(it.path);
            keys.push_back(Key{natural(t), natural(it.path)});
        }
        std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return keys[a] < keys[b]; });
    } else {
        const QString emptySentinel(1, QChar(0xFFFF));
        struct Key {
            NaturalKey author;
            NaturalKey title;
            NaturalKey path;
            bool operator<(const Key& o) const {
                return std::tie(author, title, path) < std::tie(o.author, o.title, o.path);
            }
        };
        std::vector<Key> keys;
        keys.reserve(n);
        for (const Item& it : out) {
            const QString da = displayAuthor(it);
            keys.push_back(Key{natural(da.isEmpty() ? emptySentinel : da), natural(it.title), natural(it.path)});
        }
        std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return keys[a] < keys[b]; });
    }

    std::vector<Item> sorted;
    sorted.reserve(n);
    for (std::size_t idx : order) {
        sorted.push_back(std::move(out[idx]));
    }
    return sorted;
}

SearchFacets collectFacets(const std::vector<Item>& items,
                           const QMap<QString, WorkMeta>* metaMap,
                           int maxTags) {
    SearchFacets facets;
    QHash<QString, int> tagCounts;
    QHash<QString, QString> tagDisplay;
    QStringList tagOrder;
    QHash<QString, int> langCounts;
    QStringList langOrder;

    for (const Item& it : items) {
        const int pages = static_cast<int>(it.pages.size());
        if (pages > facets.maxPages) {
            facets.maxPages = pages;
        }
        if (!it.lang.isEmpty()) {
            const QString ul = it.lang.toUpper();
            if (!langCounts.contains(ul)) langOrder.append(ul);
            langCounts[ul] += 1;
        }
        const WorkMeta* meta = nullptr;
        if (metaMap != nullptr) {
            const auto found = metaMap->constFind(it.uid);
            if (found != metaMap->constEnd()) meta = &found.value();
        }
        for (const QString& t : itemTags(it, meta)) {
            const QString k = casefold(t);
            if (!tagCounts.contains(k)) {
                tagOrder.append(k);
                tagDisplay.insert(k, t);
            }
            tagCounts[k] += 1;
        }
    }

    std::stable_sort(tagOrder.begin(), tagOrder.end(), [&](const QString& a, const QString& b) {
        return tagCounts.value(a) > tagCounts.value(b);
    });
    const qsizetype limit = std::min<qsizetype>(tagOrder.size(), std::max(0, maxTags));
    facets.tags.reserve(static_cast<std::size_t>(limit));
    for (qsizetype i = 0; i < limit; ++i) {
        const QString& k = tagOrder[i];
        facets.tags.emplace_back(tagDisplay.value(k), tagCounts.value(k));
    }

    std::stable_sort(langOrder.begin(), langOrder.end(), [&](const QString& a, const QString& b) {
        return langCounts.value(a) > langCounts.value(b);
    });
    facets.languages = std::move(langOrder);
    return facets;
}

}  // namespace mma::core
