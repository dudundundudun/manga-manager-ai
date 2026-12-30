#pragma once

#include "core/models.hpp"
#include "core/search.hpp"
#include "core/smart_vision.hpp"
#include "core/storage.hpp"

#include <QMap>
#include <QSet>
#include <QString>
#include <QStringList>

#include <functional>
#include <vector>

namespace mma::core {

inline constexpr int kSemanticIndexFormatVersion = 1;
inline constexpr const char* kSemanticModelId = "Qwen3-Embedding-0.6B";
inline constexpr const char* kSemanticIndexFilename = "semantic_index_qwen3.db";
inline constexpr const char* kSemanticStoreConfigKey = "semantic_search";

struct SemanticSearchConfig {
    bool enabled = false;        ///< Opt-in by user choice (default OFF; regular search stays independent)
    double minSimilarity = 0.20; ///< Cosine similarity cutoff for natural-language phrase hits
    int maxResults = 100;

    JsonObject toJson() const;
    static SemanticSearchConfig fromJson(const JsonValue& val);
    bool operator==(const SemanticSearchConfig& other) const = default;
};

struct SemanticModelAvailability {
    bool ready = false;
    QString modelDir;
    QString modelPath;
    QString tokenizerPath;
    QString modelFingerprint;
    QString activeProvider;  ///< "DirectML" | "CPU" | ""
    QString reason;
};

struct SemanticIndexInfo {
    bool exists = false;
    bool valid = false;
    bool needsRebuild = false;
    int indexVersion = 0;
    QString modelId;
    QString modelFingerprint;
    QString synonymVersion;
    int dimension = 0;
    int indexedCount = 0;
    qint64 fileBytes = 0;
    QString path;
    QString summary;
};

struct SemanticIndexStats {
    bool ok = false;
    bool rebuiltFromScratch = false;
    int totalItems = 0;
    int indexedNew = 0;
    int recomputedStale = 0;
    int reusedCached = 0;
    int prunedRemoved = 0;
    QString activeProvider;
    QString error;
};

struct SemanticSearchHit {
    Item item;
    double similarity = 0.0;
};

struct SemanticSearchResult {
    bool ok = false;
    bool usedSemantic = false;  ///< False if query had only structured filters (no natural phrase)
    QString naturalPhrase;
    QString activeProvider;
    QString error;
    std::vector<SemanticSearchHit> hits;

    std::vector<Item> items() const;
};

/// Local offline text embedding callback for Qwen3-Embedding-0.6B.
/// Returns a dense float vector for either a document (`isQuery=false`) or an instructed Russian query (`isQuery=true`).
using TextEmbedFn =
    std::function<std::vector<float>(const QString& inputText, bool isQuery, const std::function<void()>& check)>;

/// Directory holding offline Qwen3-Embedding-0.6B assets (`<moduleDir>/models/qwen3-embedding-0.6b`).
QString qwen3EmbeddingModelDir(const QString& moduleDir);

/// Separate versioned semantic index path inside the user profile (`<profileDir>/semantic_index_qwen3.db`).
QString semanticIndexPathForProfile(const QString& profileDir);

/// Load / save opt-in semantic search preference in the main profile SQLite store.
SemanticSearchConfig loadSemanticSearchConfig(Store& store);
void saveSemanticSearchConfig(Store& store, const SemanticSearchConfig& cfg);

/// Verify J05 Smart Vision readiness and local offline Qwen3-Embedding-0.6B model + tokenizer files.
SemanticModelAvailability checkQwen3EmbeddingAvailability(
    const QString& moduleDir,
    const SmartVisionConfig& svCfg = SmartVisionConfig{true, QStringLiteral("auto")},
    const std::function<void()>& check = {});

/// Format a natural-language Russian query with the Qwen3-Embedding retrieval instruction prefix.
QString formatQwen3QueryInput(const QString& russianPhrase);

/// Build the semantic indexing text for a work from its title, title_jp, author (+ JP/Latin aliases),
/// series, description/note, and tags expanded with C11 Russian synonyms.
QString buildSemanticDocumentText(const Item& item,
                                  const WorkMeta* meta = nullptr,
                                  const QStringList& authorAltNames = {});

/// Inspect the standalone versioned semantic index file without modifying it.
SemanticIndexInfo inspectSemanticIndex(const QString& indexPath,
                                       const QString& expectedModelFingerprint = {});

/// Delete ONLY the standalone semantic index file (and its WAL/SHM sidecars), leaving the main
/// profile DB, FTS5 index, decisions, work_meta, and Smart Vision module completely untouched.
bool deleteSemanticIndex(const QString& indexPath, QString* errorOut = nullptr);

/// Incrementally build or update the versioned semantic index from descriptions, tags, and C11 synonyms.
/// Automatically rebuilds from scratch on index version, model fingerprint, or synonym dictionary version change.
SemanticIndexStats buildOrUpdateSemanticIndex(
    Store& store,
    const QString& moduleDir,
    const QString& indexPath,
    const std::vector<Item>& items,
    const QMap<QString, WorkMeta>& metaMap,
    const QMap<QString, QStringList>* authorAltNamesMap = nullptr,
    bool forceRebuild = false,
    const std::function<void()>& check = {},
    const TextEmbedFn& embedFn = {});

/// Execute a filter-aware Russian natural-language semantic search using the standalone Qwen3-Embedding index.
/// Strictly applies all visual & inline SearchFilter constraints first; does not affect regular `filterAndSort`.
SemanticSearchResult semanticSearchWorks(
    Store& store,
    const QString& moduleDir,
    const QString& indexPath,
    const std::vector<Item>& items,
    const SearchFilter& filter,
    const QMap<QString, WorkMeta>* metaMap = nullptr,
    const QSet<QString>* readyUids = nullptr,
    const QMap<QString, QString>* authorDisplayMap = nullptr,
    const QMap<QString, QStringList>* authorAltNamesMap = nullptr,
    const std::function<void()>& check = {},
    const TextEmbedFn& embedFn = {});

}  // namespace mma::core
