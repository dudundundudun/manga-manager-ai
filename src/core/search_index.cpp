#include "core/search_index.hpp"

#include "core/jp_authors.hpp"
#include "core/parser.hpp"
#include "core/tag_synonyms.hpp"
#include "core/win_paths.hpp"

#include <QElapsedTimer>
#include <QHash>
#include <QSqlError>
#include <QSqlQuery>
#include <QVariant>

#include <algorithm>

namespace mma::core {

namespace {

int unicodeCodePointCount(const QString& s) noexcept {
    int count = 0;
    for (qsizetype i = 0; i < s.size(); ++i) {
        if (s[i].isHighSurrogate() && i + 1 < s.size() && s[i + 1].isLowSurrogate()) {
            ++i;
        }
        ++count;
    }
    return count;
}

QString quoteFts5Literal(const QString& raw) {
    QString escaped = raw;
    escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

/// Remove redundant superstrings from an OR candidate list (e.g. if "color" is present,
/// "full color" and "colorized" are strictly narrower and unnecessary in trigram OR).
QStringList minimizeOrTerms(const QStringList& terms) {
    QStringList unique;
    for (const QString& t : terms) {
        if (!t.isEmpty() && !unique.contains(t)) {
            unique.append(t);
        }
    }
    QStringList minimal;
    for (const QString& t : unique) {
        bool coveredByShorter = false;
        for (const QString& other : unique) {
            if (other.size() < t.size() && t.contains(other)) {
                coveredByShorter = true;
                break;
            }
        }
        if (!coveredByShorter) {
            minimal.append(t);
        }
    }
    return minimal;
}

/// Build an FTS5 trigram MATCH expression that is guaranteed to be a superset (100% recall!)
/// of all items matching `filter`. Returns empty string if no safe FTS5 pre-filter clause applies.
QString buildFts5MatchQuery(const SearchFilter& flt, const SmartQuery& sq) {
    QStringList andClauses;

    // 1. Required tags (visual includeTags + inline #tag / тег:)
    QStringList combinedInc = flt.includeTags;
    combinedInc.append(sq.includeTags);
    const QStringList reqTags = normalizeTags(combinedInc);
    for (const QString& rawTag : reqTags) {
        QStringList alts;
        const QString lit = key(rawTag);
        if (!lit.isEmpty()) alts.append(lit);
        for (const QString& syn : expandRussianTagSynonyms(rawTag)) {
            const QString ks = key(syn);
            if (!ks.isEmpty()) alts.append(ks);
        }
        alts = minimizeOrTerms(alts);

        bool allLongEnough = !alts.isEmpty();
        for (const QString& a : alts) {
            if (unicodeCodePointCount(a) < 3) {
                allLongEnough = false;
                break;
            }
        }
        if (allLongEnough) {
            QStringList orParts;
            for (const QString& a : alts) {
                orParts.append(QStringLiteral("tags_text : %1").arg(quoteFts5Literal(a)));
            }
            andClauses.append(QLatin1Char('(') + orParts.join(QStringLiteral(" OR ")) + QLatin1Char(')'));
        }
    }

    // 2. Author substring (`автор:...`)
    if (!sq.author.isEmpty()) {
        const QString authK = key(sq.author);
        if (unicodeCodePointCount(authK) >= 3) {
            andClauses.append(QStringLiteral("(author_text : %1)").arg(quoteFts5Literal(authK)));
        }
    }

    // 3. Free-text required terms (and their Russian -> English tag synonyms!)
    for (const QString& rawTerm : sq.terms) {
        const QString lit = key(rawTerm);
        if (lit.isEmpty()) {
            continue;
        }
        QStringList synKeys;
        for (const QString& syn : expandRussianTagSynonyms(rawTerm)) {
            const QString ks = key(syn);
            if (!ks.isEmpty()) synKeys.append(ks);
        }
        synKeys = minimizeOrTerms(synKeys);

        // Must have >= 3 code points for EVERY alternative in the OR disjunction to preserve 100% recall
        bool allLongEnough = (unicodeCodePointCount(lit) >= 3);
        if (allLongEnough) {
            for (const QString& s : synKeys) {
                if (unicodeCodePointCount(s) < 3) {
                    allLongEnough = false;
                    break;
                }
            }
        }
        if (allLongEnough) {
            QStringList orParts;
            orParts.append(QStringLiteral("search_text : %1").arg(quoteFts5Literal(lit)));
            for (const QString& s : synKeys) {
                orParts.append(QStringLiteral("tags_text : %1").arg(quoteFts5Literal(s)));
            }
            andClauses.append(QLatin1Char('(') + orParts.join(QStringLiteral(" OR ")) + QLatin1Char(')'));
        }
    }

    if (andClauses.isEmpty()) {
        return {};
    }
    return andClauses.join(QStringLiteral(" AND "));
}

}  // namespace

SearchIndex::SearchIndex(Store& store, bool forceFallback)
    : store_(store), forceFallback_(forceFallback) {
    fts5Available_ = probeFts5Support(store_);
    stats_.fts5Available = fts5Available_;
    stats_.synonymDictVersion = QString::fromUtf8(kTagSynonymsVersion);

    if (fts5Available_ && !forceFallback_) {
        QSqlDatabase db = store_.database();
        QSqlQuery q(db);
        if (q.exec(QStringLiteral("SELECT count(*) FROM sqlite_master WHERE type='table' AND name='work_search_fts'")) &&
            q.next() && q.value(0).toInt() > 0) {
            QSqlQuery qc(db);
            if (qc.exec(QStringLiteral("SELECT count(*) FROM work_search_fts")) && qc.next()) {
                stats_.built = true;
                stats_.indexedCount = qc.value(0).toInt();
            }
        }
    }
}

bool SearchIndex::probeFts5Support(Store& store) {
    try {
        QSqlDatabase db = store.database();
        // 1. Check compile options for ENABLE_FTS5
        bool hasOption = false;
        {
            QSqlQuery q(db);
            if (q.exec(QStringLiteral("PRAGMA compile_options"))) {
                while (q.next()) {
                    if (q.value(0).toString().compare(QStringLiteral("ENABLE_FTS5"), Qt::CaseInsensitive) == 0) {
                        hasOption = true;
                        break;
                    }
                }
            }
        }
        if (!hasOption) {
            return false;
        }

        // 2. Verify trigram tokenizer works using a TEMP virtual table (leaves main DB untouched)
        QSqlQuery probe(db);
        if (!probe.exec(QStringLiteral(
                "CREATE VIRTUAL TABLE IF NOT EXISTS temp._mma_fts5_probe USING fts5(x, tokenize='trigram')"))) {
            return false;
        }
        probe.exec(QStringLiteral("DROP TABLE IF EXISTS temp._mma_fts5_probe"));
        return true;
    } catch (...) {
        return false;
    }
}

bool SearchIndex::ensureFtsTable() {
    if (!isFts5Available()) {
        return false;
    }
    QSqlDatabase db = store_.database();
    QSqlQuery q(db);
    return q.exec(QStringLiteral(
        "CREATE VIRTUAL TABLE IF NOT EXISTS work_search_fts USING fts5("
        "uid UNINDEXED, search_text, tags_text, author_text, tokenize='trigram')"));
}

void SearchIndex::clear() {
    stats_.built = false;
    stats_.indexedCount = 0;
    if (!fts5Available_) {
        return;
    }
    QSqlDatabase db = store_.database();
    QSqlQuery q(db);
    q.exec(QStringLiteral("DROP TABLE IF EXISTS work_search_fts"));
}

SearchIndexStats SearchIndex::rebuild(const std::vector<Item>& items,
                                      const QMap<QString, WorkMeta>* metaMap,
                                      const QMap<QString, QString>* authorDisplayMap,
                                      const QMap<QString, QStringList>* authorAltNamesMap) {
    QElapsedTimer timer;
    timer.start();

    stats_.fts5Available = fts5Available_;
    stats_.synonymDictVersion = QString::fromUtf8(kTagSynonymsVersion);

    if (!isFts5Available()) {
        stats_.built = false;
        stats_.indexedCount = 0;
        stats_.rebuildMs = static_cast<double>(timer.nsecsElapsed()) / 1'000'000.0;
        return stats_;
    }

    QSqlDatabase db = store_.database();
    QSqlQuery tx(db);
    if (!tx.exec(QStringLiteral("BEGIN IMMEDIATE"))) {
        stats_.built = false;
        return stats_;
    }

    bool ok = true;
    {
        QSqlQuery drop(db);
        ok = drop.exec(QStringLiteral("DROP TABLE IF EXISTS work_search_fts"));
    }
    if (ok) {
        ok = ensureFtsTable();
    }

    if (ok) {
        QSqlQuery ins(db);
        ok = ins.prepare(QStringLiteral(
            "INSERT INTO work_search_fts (uid, search_text, tags_text, author_text) VALUES (?, ?, ?, ?)"));

        auto findMeta = [&](const QString& uid) -> const WorkMeta* {
            if (metaMap == nullptr) return nullptr;
            const auto it = metaMap->constFind(uid);
            return (it != metaMap->constEnd()) ? &it.value() : nullptr;
        };

        for (const Item& it : items) {
            if (!ok) break;

            const WorkMeta* meta = findMeta(it.uid);
            const QStringList tags = itemTags(it, meta);

            QString dispAuth = it.author;
            QStringList altAuthorNames;
            if (!it.author.isEmpty()) {
                const QString ak = canonicalAuthorKey(it.author);
                if (authorDisplayMap != nullptr && authorDisplayMap->contains(ak)) {
                    dispAuth = authorDisplayMap->value(ak);
                }
                if (authorAltNamesMap != nullptr && authorAltNamesMap->contains(ak)) {
                    altAuthorNames = authorAltNamesMap->value(ak);
                }
            }

            // Build `author_text` matching filterAndSort step 7 verbatim
            QStringList authParts;
            if (!it.author.isEmpty()) authParts.append(it.author);
            if (!dispAuth.isEmpty() && dispAuth != it.author) authParts.append(dispAuth);
            authParts.append(altAuthorNames);
            if (meta != nullptr && !meta->titleJp.isEmpty()) {
                const JpTitleCreatorInfo jc = extractJpCreatorFromTitle(meta->titleJp);
                if (jc.hasCreator() && !jc.multipleArtists) {
                    if (!jc.rawCreator.isEmpty()) authParts.append(jc.rawCreator);
                    if (!jc.artist.isEmpty()) authParts.append(jc.artist);
                    if (!jc.circle.isEmpty()) authParts.append(jc.circle);
                }
            }
            const QString authorText = key(authParts.join(QLatin1Char(' ')));

            // Build `tags_text` matching filterAndSort step 8 verbatim
            // (delimited with ` | ` so substring matching inside each tag works cleanly without accidental cross-tag joins)
            QStringList tagNormParts;
            tagNormParts.reserve(tags.size());
            for (const QString& t : tags) {
                const QString kt = key(t);
                if (!kt.isEmpty()) tagNormParts.append(kt);
            }
            const QString tagsText = tagNormParts.join(QStringLiteral(" | "));

            // Build `search_text` matching filterAndSort step 9 verbatim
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
            const QString searchText = key(hayParts.join(QLatin1Char(' ')));

            ins.bindValue(0, it.uid);
            ins.bindValue(1, searchText);
            ins.bindValue(2, tagsText);
            ins.bindValue(3, authorText);
            ok = ins.exec();
        }
    }

    if (ok) {
        QSqlQuery commitQ(db);
        ok = commitQ.exec(QStringLiteral("COMMIT"));
    } else {
        QSqlQuery rollbackQ(db);
        rollbackQ.exec(QStringLiteral("ROLLBACK"));
    }

    stats_.built = ok;
    stats_.indexedCount = ok ? static_cast<int>(items.size()) : 0;
    stats_.rebuildMs = static_cast<double>(timer.nsecsElapsed()) / 1'000'000.0;

    if (ok) {
        JsonObject metaObj;
        metaObj.insert(QStringLiteral("version"), JsonValue(QString::fromUtf8(kTagSynonymsVersion)));
        metaObj.insert(QStringLiteral("count"), JsonValue(static_cast<qint64>(items.size())));
        store_.set(QStringLiteral("search_fts5_meta_v1"), JsonValue(std::move(metaObj)));
    }
    return stats_;
}

SearchQueryResult SearchIndex::search(const std::vector<Item>& items,
                                      const SearchFilter& filter,
                                      const QMap<QString, WorkMeta>* metaMap,
                                      const QSet<QString>* readyUids,
                                      const QMap<QString, QString>* authorDisplayMap,
                                      const QMap<QString, QStringList>* authorAltNamesMap) const {
    QElapsedTimer timer;
    timer.start();

    SearchQueryResult res;
    if (!isFts5Available() || !stats_.built) {
        res.usedFts5 = false;
        res.usedFallback = true;
        res.items = filterAndSort(items, filter, metaMap, readyUids, authorDisplayMap, authorAltNamesMap);
        res.elapsedMs = static_cast<double>(timer.nsecsElapsed()) / 1'000'000.0;
        return res;
    }

    const SmartQuery sq = parseSmartQuery(filter.query);
    const QString matchExpr = buildFts5MatchQuery(filter, sq);
    if (matchExpr.isEmpty()) {
        // Pure structural filter (e.g. only `стр>20` or `язык:ru` or short <3-char tag) -> exact linear pass
        res.usedFts5 = false;
        res.usedFallback = false;
        res.items = filterAndSort(items, filter, metaMap, readyUids, authorDisplayMap, authorAltNamesMap);
        res.elapsedMs = static_cast<double>(timer.nsecsElapsed()) / 1'000'000.0;
        return res;
    }

    // Query SQLite FTS5 for matching UIDs
    QSet<QString> candidateUids;
    bool queryOk = false;
    try {
        QSqlDatabase db = store_.database();
        QSqlQuery q(db);
        q.setForwardOnly(true);
        if (q.prepare(QStringLiteral("SELECT uid FROM work_search_fts WHERE work_search_fts MATCH ?"))) {
            q.bindValue(0, matchExpr);
            if (q.exec()) {
                queryOk = true;
                while (q.next()) {
                    candidateUids.insert(q.value(0).toString());
                }
            }
        }
    } catch (...) {
        queryOk = false;
    }

    if (!queryOk) {
        res.usedFts5 = false;
        res.usedFallback = true;
        res.items = filterAndSort(items, filter, metaMap, readyUids, authorDisplayMap, authorAltNamesMap);
        res.elapsedMs = static_cast<double>(timer.nsecsElapsed()) / 1'000'000.0;
        return res;
    }

    res.usedFts5 = true;
    res.usedFallback = false;
    res.ftsCandidateCount = static_cast<int>(candidateUids.size());

    if (candidateUids.isEmpty()) {
        res.elapsedMs = static_cast<double>(timer.nsecsElapsed()) / 1'000'000.0;
        return res;
    }

    std::vector<Item> narrowed;
    narrowed.reserve(static_cast<std::size_t>(candidateUids.size()));
    for (const Item& it : items) {
        if (candidateUids.contains(it.uid)) {
            narrowed.push_back(it);
        }
    }

    res.items = filterAndSort(narrowed, filter, metaMap, readyUids, authorDisplayMap, authorAltNamesMap);
    res.elapsedMs = static_cast<double>(timer.nsecsElapsed()) / 1'000'000.0;
    return res;
}

}  // namespace mma::core
