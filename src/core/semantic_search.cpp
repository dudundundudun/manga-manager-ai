#include "core/semantic_search.hpp"

#include "core/diagnostics.hpp"
#include "core/style_search.hpp"
#include "core/tag_synonyms.hpp"
#include "core/win_paths.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QThread>
#include <QVariant>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>

namespace mma::core {
namespace {

struct ScopedIndexDb {
    QString connName;
    bool open = false;

    explicit ScopedIndexDb(const QString& dbPath, bool createIfMissing)
        : connName(QStringLiteral("mma_sem_%1").arg(diag::newId())) {
        if (!createIfMissing && !QFileInfo::exists(toWinLongPath(dbPath))) {
            return;
        }
        const QString parent = winParentPath(dbPath);
        if (createIfMissing && !parent.isEmpty()) {
            QDir().mkpath(parent);
        }
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connName);
        db.setDatabaseName(dbPath);
        if (db.open()) {
            open = true;
            QSqlQuery q(db);
            q.exec(QStringLiteral("PRAGMA busy_timeout=5000"));
            if (createIfMissing) {
                q.exec(QStringLiteral("PRAGMA journal_mode=WAL"));
            }
        }
    }

    ~ScopedIndexDb() {
        if (QSqlDatabase::contains(connName)) {
            {
                QSqlDatabase db = QSqlDatabase::database(connName, false);
                if (db.isOpen()) db.close();
            }
            QSqlDatabase::removeDatabase(connName);
        }
    }

    QSqlDatabase db() const { return QSqlDatabase::database(connName, false); }
};

std::vector<float> l2NormalizeVec(std::vector<float> v) {
    double sumSq = 0.0;
    for (float x : v) sumSq += static_cast<double>(x) * static_cast<double>(x);
    const double norm = std::sqrt(sumSq);
    if (norm <= 1e-12) return v;
    const float inv = static_cast<float>(1.0 / norm);
    for (float& x : v) x *= inv;
    return v;
}

QByteArray packFloatVector(const std::vector<float>& vec) {
    QByteArray out(static_cast<qsizetype>(vec.size() * sizeof(float)), Qt::Uninitialized);
    if (!vec.empty()) {
        std::memcpy(out.data(), vec.data(), vec.size() * sizeof(float));
    }
    return out;
}

std::vector<float> unpackFloatVector(const QByteArray& blob, int expectedDim) {
    if (expectedDim <= 0) return {};
    const qsizetype expectedBytes = static_cast<qsizetype>(expectedDim) * static_cast<qsizetype>(sizeof(float));
    if (blob.size() != expectedBytes) return {};
    std::vector<float> out(static_cast<std::size_t>(expectedDim));
    std::memcpy(out.data(), blob.constData(), static_cast<std::size_t>(expectedBytes));
    return out;
}

QString quoteIfSpaced(const QString& token) {
    if (token.contains(QLatin1Char(' '))) {
        return QStringLiteral("\"%1\"").arg(token);
    }
    return token;
}

// Build a filter-only SearchFilter preserving EVERY visual and inline constraint
// while stripping free-form natural-language terms for semantic ranking.
SearchFilter buildStructuredOnlyFilter(const SearchFilter& original, const SmartQuery& parsed) {
    SearchFilter sf = original;
    for (const QString& inc : parsed.includeTags) {
        if (!sf.includeTags.contains(inc, Qt::CaseInsensitive)) sf.includeTags.append(inc);
    }
    for (const QString& exc : parsed.excludeTags) {
        if (!sf.excludeTags.contains(exc, Qt::CaseInsensitive)) sf.excludeTags.append(exc);
    }

    QStringList inlineParts;
    for (const QString& ex : parsed.excludeTerms) {
        inlineParts.append(QStringLiteral("-%1").arg(quoteIfSpaced(ex)));
    }
    if (!parsed.author.isEmpty()) {
        inlineParts.append(QStringLiteral("автор:%1").arg(quoteIfSpaced(parsed.author)));
    }
    if (!parsed.lang.isEmpty()) {
        inlineParts.append(QStringLiteral("язык:%1").arg(parsed.lang));
    }
    if (!parsed.fmt.isEmpty()) {
        inlineParts.append(QStringLiteral("формат:%1").arg(parsed.fmt));
    }
    if (parsed.minPages.has_value() && parsed.maxPages.has_value()) {
        inlineParts.append(QStringLiteral("стр:%1-%2").arg(*parsed.minPages).arg(*parsed.maxPages));
    } else if (parsed.minPages.has_value()) {
        inlineParts.append(QStringLiteral("стр>=%1").arg(*parsed.minPages));
    } else if (parsed.maxPages.has_value()) {
        inlineParts.append(QStringLiteral("стр<=%1").arg(*parsed.maxPages));
    }
    if (parsed.minYear.has_value() && parsed.maxYear.has_value()) {
        inlineParts.append(QStringLiteral("год:%1-%2").arg(*parsed.minYear).arg(*parsed.maxYear));
    } else if (parsed.minYear.has_value()) {
        inlineParts.append(QStringLiteral("год>=%1").arg(*parsed.minYear));
    } else if (parsed.maxYear.has_value()) {
        inlineParts.append(QStringLiteral("год<=%1").arg(*parsed.maxYear));
    }
    sf.query = inlineParts.join(QLatin1Char(' '));
    return sf;
}

bool ensureSemanticSchema(QSqlDatabase db) {
    QSqlQuery q(db);
    if (!q.exec(QStringLiteral("CREATE TABLE IF NOT EXISTS meta ("
                               "key TEXT PRIMARY KEY, "
                               "value TEXT NOT NULL)"))) {
        return false;
    }
    if (!q.exec(QStringLiteral("CREATE TABLE IF NOT EXISTS vectors ("
                               "uid TEXT PRIMARY KEY, "
                               "doc_hash TEXT NOT NULL, "
                               "dim INTEGER NOT NULL, "
                               "vector BLOB NOT NULL)"))) {
        return false;
    }
    q.exec(QStringLiteral("PRAGMA user_version=%1").arg(kSemanticIndexFormatVersion));
    return true;
}

void writeMetaKey(QSqlDatabase db, const QString& key, const QString& value) {
    QSqlQuery q(db);
    q.prepare(QStringLiteral("INSERT OR REPLACE INTO meta(key, value) VALUES(?, ?)"));
    q.addBindValue(key);
    q.addBindValue(value);
    q.exec();
}

}  // namespace

JsonObject SemanticSearchConfig::toJson() const {
    return JsonObject{
        {QStringLiteral("enabled"), enabled},
        {QStringLiteral("min_similarity"), minSimilarity},
        {QStringLiteral("max_results"), maxResults},
    };
}

SemanticSearchConfig SemanticSearchConfig::fromJson(const JsonValue& val) {
    SemanticSearchConfig cfg;
    if (!val.isObject()) return cfg;
    const auto& obj = val.asObject();
    cfg.enabled = obj.value(u"enabled").toBool(false);
    cfg.minSimilarity = std::clamp(obj.value(u"min_similarity").toDouble(0.20), -1.0, 1.0);
    cfg.maxResults = std::clamp(static_cast<int>(obj.value(u"max_results").toInt64(100)), 1, 1000);
    return cfg;
}

std::vector<Item> SemanticSearchResult::items() const {
    std::vector<Item> out;
    out.reserve(hits.size());
    for (const auto& h : hits) out.push_back(h.item);
    return out;
}

QString qwen3EmbeddingModelDir(const QString& moduleDir) {
    return normalizeWinPath(
        winJoinPath(smartVisionModelsDir(moduleDir), QStringLiteral("qwen3-embedding-0.6b")));
}

QString semanticIndexPathForProfile(const QString& profileDir) {
    if (profileDir.trimmed().isEmpty()) return {};
    return normalizeWinPath(winJoinPath(profileDir, QString::fromLatin1(kSemanticIndexFilename)));
}

SemanticSearchConfig loadSemanticSearchConfig(Store& store) {
    return SemanticSearchConfig::fromJson(store.getOr(QString::fromLatin1(kSemanticStoreConfigKey), {}));
}

void saveSemanticSearchConfig(Store& store, const SemanticSearchConfig& cfg) {
    store.set(QString::fromLatin1(kSemanticStoreConfigKey), cfg.toJson());
}

SemanticModelAvailability checkQwen3EmbeddingAvailability(const QString& moduleDir,
                                                          const SmartVisionConfig& svCfg,
                                                          const std::function<void()>& check) {
    SemanticModelAvailability avail;
    avail.modelDir = qwen3EmbeddingModelDir(moduleDir);
    avail.modelPath = winJoinPath(avail.modelDir, QStringLiteral("model.onnx"));
    avail.tokenizerPath = winJoinPath(avail.modelDir, QStringLiteral("tokenizer.json"));

    const auto svStatus = probeSmartVisionCapabilities(moduleDir, svCfg, check);
    if (!svStatus.ready) {
        avail.reason = !svStatus.error.isEmpty() ? svStatus.error : svStatus.summary;
        return avail;
    }
    avail.activeProvider = svStatus.activeProvider;

    const QFileInfo modelFi(toWinLongPath(avail.modelPath));
    if (!modelFi.exists() || !modelFi.isFile() || modelFi.size() <= 0) {
        avail.reason = QStringLiteral("Локальная модель Qwen3-Embedding-0.6B (model.onnx) не установлена.");
        return avail;
    }
    const QFileInfo tokFi(toWinLongPath(avail.tokenizerPath));
    if (!tokFi.exists() || !tokFi.isFile() || tokFi.size() <= 0) {
        avail.reason = QStringLiteral("Отсутствует файл токенизатора tokenizer.json для Qwen3-Embedding-0.6B.");
        return avail;
    }

    qint64 modelSize = 0;
    const QString sha = sha256FileHex(avail.modelPath, &modelSize, check);
    avail.modelFingerprint = QStringLiteral("qwen3-emb-0.6b:%1:%2").arg(sha.left(16)).arg(modelSize);
    avail.ready = true;
    avail.reason = QStringLiteral("Qwen3-Embedding-0.6B готова офлайн (%1)").arg(avail.activeProvider);
    return avail;
}

QString formatQwen3QueryInput(const QString& russianPhrase) {
    return QStringLiteral(
               "Instruct: Given a Russian search query about manga themes, tags, or descriptions, "
               "retrieve relevant manga works\nQuery: %1")
        .arg(russianPhrase.trimmed());
}

QString buildSemanticDocumentText(const Item& item,
                                  const WorkMeta* meta,
                                  const QStringList& authorAltNames) {
    QStringList sections;
    if (!item.title.trimmed().isEmpty()) {
        sections.append(QStringLiteral("Название: %1").arg(item.title.trimmed()));
    }
    if (meta && !meta->titleJp.trimmed().isEmpty()) {
        sections.append(QStringLiteral("Оригинал: %1").arg(meta->titleJp.trimmed()));
    }
    if (meta && !meta->series.trimmed().isEmpty()) {
        sections.append(QStringLiteral("Серия: %1").arg(meta->series.trimmed()));
    }
    if (!item.author.trimmed().isEmpty()) {
        QString authorLine = item.author.trimmed();
        if (!authorAltNames.isEmpty()) {
            authorLine.append(QStringLiteral(" (%1)").arg(authorAltNames.join(QStringLiteral(", "))));
        }
        sections.append(QStringLiteral("Автор: %1").arg(authorLine));
    }
    if (meta && !meta->note.trimmed().isEmpty()) {
        sections.append(QStringLiteral("Описание: %1").arg(meta->note.trimmed()));
    }

    const QStringList tags = itemTags(item, meta);
    if (!tags.isEmpty()) {
        sections.append(QStringLiteral("Теги: %1").arg(tags.join(QStringLiteral(", "))));
        // Expand with C11 Russian tag synonyms so natural Russian phrases match English Danbooru tags too.
        QStringList ruHints;
        const auto& dict = TagSynonymDictionary::builtin();
        for (const QString& tag : tags) {
            for (const QString& ru : dict.russianSynonymsForEnglish(tag)) {
                if (!ruHints.contains(ru, Qt::CaseInsensitive)) {
                    ruHints.append(ru);
                }
            }
        }
        if (!ruHints.isEmpty()) {
            sections.append(QStringLiteral("Темы по-русски: %1").arg(ruHints.join(QStringLiteral(", "))));
        }
    }
    if (!item.lang.trimmed().isEmpty()) {
        sections.append(QStringLiteral("Язык: %1").arg(item.lang.trimmed()));
    }
    return sections.join(QLatin1Char('\n'));
}

SemanticIndexInfo inspectSemanticIndex(const QString& indexPath,
                                       const QString& expectedModelFingerprint) {
    SemanticIndexInfo info;
    info.path = normalizeWinPath(indexPath);
    if (info.path.isEmpty() || !QFileInfo::exists(toWinLongPath(info.path))) {
        info.summary = QStringLiteral("Смысловой индекс ещё не создан.");
        return info;
    }

    info.exists = true;
    info.fileBytes = QFileInfo(toWinLongPath(info.path)).size();

    ScopedIndexDb scoped(info.path, /*createIfMissing=*/false);
    if (!scoped.open) {
        info.needsRebuild = true;
        info.summary = QStringLiteral("Смысловой индекс повреждён и требует перестройки.");
        return info;
    }

    QMap<QString, QString> meta;
    {
        QSqlQuery q(scoped.db());
        if (!q.exec(QStringLiteral("SELECT key, value FROM meta"))) {
            info.needsRebuild = true;
            info.summary = QStringLiteral("Смысловой индекс устарел или повреждён.");
            return info;
        }
        while (q.next()) {
            meta.insert(q.value(0).toString(), q.value(1).toString());
        }
    }

    info.indexVersion = meta.value(QStringLiteral("index_version")).toInt();
    info.modelId = meta.value(QStringLiteral("model_id"));
    info.modelFingerprint = meta.value(QStringLiteral("model_fp"));
    info.synonymVersion = meta.value(QStringLiteral("synonym_version"));
    info.dimension = meta.value(QStringLiteral("dim")).toInt();

    {
        QSqlQuery q(scoped.db());
        if (q.exec(QStringLiteral("SELECT COUNT(*) FROM vectors")) && q.next()) {
            info.indexedCount = q.value(0).toInt();
        }
    }

    const bool versionOk = (info.indexVersion == kSemanticIndexFormatVersion) &&
                           (info.modelId == QLatin1String(kSemanticModelId)) &&
                           (info.synonymVersion == QString::fromUtf8(kTagSynonymsVersion)) &&
                           (info.dimension > 0);
    const bool modelMatches =
        expectedModelFingerprint.isEmpty() || (info.modelFingerprint == expectedModelFingerprint);

    info.valid = versionOk;
    info.needsRebuild = !versionOk || !modelMatches;

    if (info.needsRebuild) {
        info.summary = QStringLiteral("Смысловой индекс v%1 (%2 работ) устарел — нужна перестройка.")
                           .arg(info.indexVersion)
                           .arg(info.indexedCount);
    } else {
        info.summary = QStringLiteral("Смысловой индекс v%1 · %2 · работ: %3 (%4 КБ)")
                           .arg(info.indexVersion)
                           .arg(info.modelId)
                           .arg(info.indexedCount)
                           .arg(std::max<qint64>(1, (info.fileBytes + 1023) / 1024));
    }
    return info;
}

bool deleteSemanticIndex(const QString& indexPath, QString* errorOut) {
    const QString norm = normalizeWinPath(indexPath);
    if (norm.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Не указан путь смыслового индекса.");
        return false;
    }
    if (winFileName(norm).compare(QString::fromLatin1(kSemanticIndexFilename), Qt::CaseInsensitive) != 0) {
        if (errorOut) *errorOut = QStringLiteral("Отказ удаления: путь не указывает на semantic_index_qwen3.db.");
        return false;
    }

    bool ok = true;
    for (const QString& suffix : {QString(), QStringLiteral("-wal"), QStringLiteral("-shm")}) {
        const QString target = norm + suffix;
        const QString winPath = toWinLongPath(target);
        if (!QFileInfo::exists(winPath)) continue;
        bool removed = false;
        for (int attempt = 0; attempt < 10; ++attempt) {
            if (QFile::remove(winPath) || !QFileInfo::exists(winPath)) {
                removed = true;
                break;
            }
            QThread::msleep(20);
        }
        if (!removed) ok = false;
    }
    if (!ok && errorOut) {
        *errorOut = QStringLiteral("Не удалось удалить файл смыслового индекса (возможно, он занят).");
    }
    return ok;
}

SemanticIndexStats buildOrUpdateSemanticIndex(Store& store,
                                              const QString& moduleDir,
                                              const QString& indexPath,
                                              const std::vector<Item>& items,
                                              const QMap<QString, WorkMeta>& metaMap,
                                              const QMap<QString, QStringList>* authorAltNamesMap,
                                              bool forceRebuild,
                                              const std::function<void()>& check,
                                              const TextEmbedFn& embedFn) {
    SemanticIndexStats stats;
    stats.totalItems = static_cast<int>(items.size());

    const auto avail = checkQwen3EmbeddingAvailability(moduleDir, loadSmartVisionConfig(store), check);
    if (!avail.ready) {
        stats.error = avail.reason;
        return stats;
    }
    stats.activeProvider = avail.activeProvider;

    const SemanticIndexInfo prevInfo = inspectSemanticIndex(indexPath, avail.modelFingerprint);
    const bool mustRebuild = forceRebuild || !prevInfo.exists || prevInfo.needsRebuild;
    if (mustRebuild && prevInfo.exists) {
        QString delErr;
        if (!deleteSemanticIndex(indexPath, &delErr)) {
            stats.error = delErr;
            return stats;
        }
        stats.rebuiltFromScratch = true;
    } else if (!prevInfo.exists) {
        stats.rebuiltFromScratch = true;
    }

    ScopedIndexDb scoped(normalizeWinPath(indexPath), /*createIfMissing=*/true);
    if (!scoped.open || !ensureSemanticSchema(scoped.db())) {
        stats.error = QStringLiteral("Не удалось открыть или создать файл смыслового индекса.");
        return stats;
    }

    // Read existing doc hashes for incremental updates.
    QMap<QString, QString> existingHashes;
    int knownDim = mustRebuild ? 0 : prevInfo.dimension;
    if (!mustRebuild) {
        QSqlQuery q(scoped.db());
        if (q.exec(QStringLiteral("SELECT uid, doc_hash FROM vectors"))) {
            while (q.next()) {
                existingHashes.insert(q.value(0).toString(), q.value(1).toString());
            }
        }
    }

    std::set<QString> liveUids;
    std::vector<std::tuple<QString, QString, std::vector<float>>> toUpsert;

    for (const Item& item : items) {
        if (check) check();
        if (item.uid.isEmpty()) continue;
        liveUids.insert(item.uid);

        const auto metaIt = metaMap.constFind(item.uid);
        const WorkMeta* metaPtr = (metaIt != metaMap.constEnd()) ? &metaIt.value() : nullptr;
        QStringList altNames;
        if (authorAltNamesMap && !item.author.isEmpty()) {
            altNames = authorAltNamesMap->value(canonicalAuthorKey(item.author));
        }

        const QString docText = buildSemanticDocumentText(item, metaPtr, altNames);
        const QString docHash = sha256BytesHex(docText.toUtf8());

        if (!mustRebuild && existingHashes.value(item.uid) == docHash) {
            ++stats.reusedCached;
            continue;
        }

        if (!embedFn) {
            stats.error = QStringLiteral(
                "Исполнитель инференса Qwen3-Embedding-0.6B не подключён в текущем пакете ONNX Runtime.");
            return stats;
        }

        std::vector<float> vec = embedFn(docText, /*isQuery=*/false, check);
        if (vec.empty()) {
            stats.error = QStringLiteral("Модель Qwen3-Embedding-0.6B вернула пустой вектор.");
            return stats;
        }
        vec = l2NormalizeVec(std::move(vec));
        if (knownDim == 0) {
            knownDim = static_cast<int>(vec.size());
        } else if (static_cast<int>(vec.size()) != knownDim) {
            stats.error = QStringLiteral("Размерность векторов Qwen3-Embedding-0.6B не совпадает.");
            return stats;
        }

        if (existingHashes.contains(item.uid)) {
            ++stats.recomputedStale;
        } else {
            ++stats.indexedNew;
        }
        toUpsert.emplace_back(item.uid, docHash, std::move(vec));
    }

    QSqlDatabase db = scoped.db();
    if (!db.transaction()) {
        stats.error = QStringLiteral("Не удалось начать транзакцию смыслового индекса.");
        return stats;
    }

    // Prune vectors belonging to works no longer present in the library.
    for (auto it = existingHashes.constBegin(); it != existingHashes.constEnd(); ++it) {
        if (liveUids.find(it.key()) == liveUids.end()) {
            QSqlQuery del(db);
            del.prepare(QStringLiteral("DELETE FROM vectors WHERE uid = ?"));
            del.addBindValue(it.key());
            del.exec();
            ++stats.prunedRemoved;
        }
    }

    for (const auto& [uid, docHash, vec] : toUpsert) {
        QSqlQuery ins(db);
        ins.prepare(QStringLiteral("INSERT OR REPLACE INTO vectors(uid, doc_hash, dim, vector) VALUES(?, ?, ?, ?)"));
        ins.addBindValue(uid);
        ins.addBindValue(docHash);
        ins.addBindValue(static_cast<int>(vec.size()));
        ins.addBindValue(packFloatVector(vec));
        if (!ins.exec()) {
            db.rollback();
            stats.error = QStringLiteral("Ошибка записи вектора в смысловой индекс.");
            return stats;
        }
    }

    writeMetaKey(db, QStringLiteral("index_version"), QString::number(kSemanticIndexFormatVersion));
    writeMetaKey(db, QStringLiteral("model_id"), QString::fromLatin1(kSemanticModelId));
    writeMetaKey(db, QStringLiteral("model_fp"), avail.modelFingerprint);
    writeMetaKey(db, QStringLiteral("synonym_version"), QString::fromUtf8(kTagSynonymsVersion));
    writeMetaKey(db, QStringLiteral("dim"), QString::number(knownDim));
    writeMetaKey(db, QStringLiteral("updated_at"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate));

    if (!db.commit()) {
        db.rollback();
        stats.error = QStringLiteral("Не удалось зафиксировать транзакцию смыслового индекса.");
        return stats;
    }

    stats.ok = true;
    return stats;
}

SemanticSearchResult semanticSearchWorks(Store& store,
                                         const QString& moduleDir,
                                         const QString& indexPath,
                                         const std::vector<Item>& items,
                                         const SearchFilter& filter,
                                         const QMap<QString, WorkMeta>* metaMap,
                                         const QSet<QString>* readyUids,
                                         const QMap<QString, QString>* authorDisplayMap,
                                         const QMap<QString, QStringList>* authorAltNamesMap,
                                         const std::function<void()>& check,
                                         const TextEmbedFn& embedFn) {
    SemanticSearchResult result;
    const SemanticSearchConfig cfg = loadSemanticSearchConfig(store);
    if (!cfg.enabled) {
        result.error = QStringLiteral("Смысловой поиск отключён в настройках.");
        return result;
    }

    const SmartQuery parsed = parseSmartQuery(filter.query);
    const QString naturalPhrase = parsed.terms.join(QLatin1Char(' ')).trimmed();
    result.naturalPhrase = naturalPhrase;

    // 1. Apply ALL visual and inline structured filters first (author, language, format, pages, year, tags, exclusions).
    const SearchFilter structuredFilter = buildStructuredOnlyFilter(filter, parsed);
    const std::vector<Item> filtered = filterAndSort(
        items, structuredFilter, metaMap, readyUids, authorDisplayMap, authorAltNamesMap);

    if (naturalPhrase.isEmpty()) {
        for (const Item& it : filtered) {
            result.hits.push_back(SemanticSearchHit{it, 1.0});
        }
        result.ok = true;
        result.usedSemantic = false;
        return result;
    }

    // 2. Verify model + standalone versioned index availability.
    const auto avail = checkQwen3EmbeddingAvailability(moduleDir, loadSmartVisionConfig(store), check);
    if (!avail.ready) {
        result.error = avail.reason;
        return result;
    }
    result.activeProvider = avail.activeProvider;

    const SemanticIndexInfo idxInfo = inspectSemanticIndex(indexPath, avail.modelFingerprint);
    if (!idxInfo.exists) {
        result.error = QStringLiteral("Смысловой индекс не создан или был удалён.");
        return result;
    }
    if (idxInfo.needsRebuild) {
        result.error = QStringLiteral("Смысловой индекс устарел и требует перестройки.");
        return result;
    }
    if (!embedFn) {
        result.error = QStringLiteral(
            "Исполнитель инференса Qwen3-Embedding-0.6B не подключён в текущем пакете ONNX Runtime.");
        return result;
    }

    // 3. Embed instructed natural-language Russian query.
    if (check) check();
    std::vector<float> queryVec = embedFn(formatQwen3QueryInput(naturalPhrase), /*isQuery=*/true, check);
    if (queryVec.empty() || static_cast<int>(queryVec.size()) != idxInfo.dimension) {
        result.error = QStringLiteral("Размерность вектора запроса не совпадает со смысловым индексом.");
        return result;
    }
    queryVec = l2NormalizeVec(std::move(queryVec));

    // 4. Score only items that passed ALL structured filters!
    ScopedIndexDb scoped(normalizeWinPath(indexPath), /*createIfMissing=*/false);
    if (!scoped.open) {
        result.error = QStringLiteral("Не удалось открыть смысловой индекс.");
        return result;
    }

    QMap<QString, std::vector<float>> vectorsByUid;
    {
        QSqlQuery q(scoped.db());
        if (q.exec(QStringLiteral("SELECT uid, dim, vector FROM vectors"))) {
            while (q.next()) {
                const QString uid = q.value(0).toString();
                const int dim = q.value(1).toInt();
                auto vec = unpackFloatVector(q.value(2).toByteArray(), dim);
                if (static_cast<int>(vec.size()) == idxInfo.dimension) {
                    vectorsByUid.insert(uid, std::move(vec));
                }
            }
        }
    }

    for (const Item& cand : filtered) {
        if (check) check();
        const auto vecIt = vectorsByUid.constFind(cand.uid);
        if (vecIt == vectorsByUid.constEnd()) continue;
        const double sim = cosineSimilarity(queryVec, vecIt.value());
        if (sim < cfg.minSimilarity) continue;
        result.hits.push_back(SemanticSearchHit{cand, sim});
    }

    std::sort(result.hits.begin(), result.hits.end(), [](const SemanticSearchHit& a, const SemanticSearchHit& b) {
        if (std::abs(a.similarity - b.similarity) > 1e-9) return a.similarity > b.similarity;
        if (a.item.title != b.item.title) return a.item.title < b.item.title;
        return a.item.uid < b.item.uid;
    });

    if (cfg.maxResults > 0 && static_cast<int>(result.hits.size()) > cfg.maxResults) {
        result.hits.resize(static_cast<std::size_t>(cfg.maxResults));
    }

    result.ok = true;
    result.usedSemantic = true;
    return result;
}

}  // namespace mma::core
