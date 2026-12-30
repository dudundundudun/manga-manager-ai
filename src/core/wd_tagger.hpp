#pragma once

#include "core/models.hpp"
#include "core/smart_vision.hpp"
#include "core/storage.hpp"

#include <QImage>
#include <QMap>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>
#include <vector>

namespace mma::core {

inline constexpr int kWdTaggerInputSize = 448;
inline constexpr double kWdDefaultGeneralThreshold = 0.35;
inline constexpr double kWdDefaultCharacterThreshold = 0.85;
inline constexpr double kWdMinRetainedConfidence = 0.05;

struct WdTagDefinition {
    int tagId = 0;
    QString rawName;
    QString normalizedName;
    int category = 0;  ///< 0 = general, 4 = character, 9 = rating
    qint64 count = 0;

    bool operator==(const WdTagDefinition& other) const = default;
};

struct WdModelAvailability {
    bool ready = false;
    QString modelDir;
    QString modelPath;
    QString tagsCsvPath;
    QString activeProvider;  ///< "DirectML" | "CPU" | ""
    int tagCount = 0;
    QString reason;
};

struct WdTaggerOptions {
    double generalThreshold = kWdDefaultGeneralThreshold;
    double characterThreshold = kWdDefaultCharacterThreshold;
    bool includeCharacters = false;
    int maxSamplePages = 4;
    int maxTagsPerItem = 24;
    QString modelLabel = QStringLiteral("WD-Tagger v3");
};

struct WdTagSuggestion {
    QString uid;
    QString itemTitle;
    QString tag;            ///< Canonical normalized tag (compatible with search / C11 synonyms)
    QString rawTag;         ///< Original CSV tag name
    int category = 0;       ///< 0 = general, 4 = character
    double confidence = 0.0;
    double thresholdUsed = kWdDefaultGeneralThreshold;
    QString source;         ///< Visible provenance, e.g. "WD-Tagger v3 · стр. 1, 2 (DirectML)"
    QList<int> sampledPages;

    bool operator==(const WdTagSuggestion& other) const = default;
};

struct WdAcceptedTagRecord {
    QString tag;
    double confidence = 0.0;
    double threshold = kWdDefaultGeneralThreshold;
    QString source;

    JsonObject toJson() const;
    static std::optional<WdAcceptedTagRecord> fromJson(const JsonValue& val);
    bool operator==(const WdAcceptedTagRecord& other) const = default;
};

struct WdTagGovernance {
    QStringList manualTags;
    std::vector<WdAcceptedTagRecord> acceptedTags;
    QStringList bannedTags;

    JsonObject toJson() const;
    static WdTagGovernance fromJson(const JsonValue& val);
};

struct ItemTagProvenance {
    QString tag;
    QString source;         ///< "Ручной тег" or "WD-Tagger v3 · ..."
    bool isManual = true;
    double confidence = 1.0;
    double threshold = 0.0;

    bool operator==(const ItemTagProvenance& other) const = default;
};

struct WdTagBatchDecision {
    QString uid;
    QString tag;
    double confidence = 0.0;
    double thresholdUsed = kWdDefaultGeneralThreshold;
    QString source;
};

struct WdTagUndoEntry {
    QString uid;
    bool hadWorkMeta = false;
    QString previousTags;
    std::optional<JsonValue> previousGovernance;
};

struct WdTagUndoSnapshot {
    std::vector<WdTagUndoEntry> entries;
    bool empty() const noexcept { return entries.empty(); }
};

struct WdTagBatchResult {
    int acceptedCount = 0;
    int rejectedCount = 0;
    int skippedManualCount = 0;
    WdTagUndoSnapshot undo;
};

struct WdTaggerRunResult {
    bool ok = false;
    QString activeProvider;
    QString error;
    std::vector<WdTagSuggestion> allScored;    ///< Scored candidates >= kWdMinRetainedConfidence (unbanned, non-manual)
    std::vector<WdTagSuggestion> suggestions;  ///< Active suggestions passing current thresholds
};

/// Inference callback taking a preprocessed 448x448x3 BGR float32 tensor and returning
/// one probability per row in `selected_tags.csv` (0.0..1.0). Purely local; never uses network.
using WdInferPageFn =
    std::function<std::vector<float>(const std::vector<float>& bgrTensor, int side, const std::function<void()>& check)>;

/// Directory holding offline WD-Tagger v3 assets (`<moduleDir>/models/wd-tagger-v3`).
QString wdTaggerModelDir(const QString& moduleDir);

/// Normalize a raw WD-Tagger CSV tag name to canonical library tag form.
QString normalizeWdTagName(const QString& rawName);

/// Parse an official WD-Tagger v3 `selected_tags.csv` file (`tag_id,name,category,count`).
std::vector<WdTagDefinition> parseWdSelectedTagsCsv(const QString& csvPath, QString* errorOut = nullptr);

/// Preprocess a manga page for WD-Tagger v3: white square pad, smooth resize to 448x448,
/// BGR float32 NHWC in `[0.0, 255.0]`.
std::vector<float> preprocessWdTaggerImage(const QImage& image, int targetSize = kWdTaggerInputSize);

/// Verify that the J05 Smart Vision module is ready and offline WD-Tagger v3 files exist locally.
/// Never performs network I/O and never requires Python.
WdModelAvailability checkWdTaggerAvailability(const QString& moduleDir,
                                              const SmartVisionConfig& svCfg = SmartVisionConfig{true, QStringLiteral("auto")},
                                              const std::function<void()>& check = {});

/// Filter scored WD-Tagger candidates against thresholds (updates `thresholdUsed` on each result).
std::vector<WdTagSuggestion> filterWdTagSuggestions(const std::vector<WdTagSuggestion>& scored,
                                                    const WdTaggerOptions& options);

/// Run local offline WD-Tagger v3 tag suggestion over `items`.
/// Automatically suppresses existing manual tags and persisted `bannedTags`.
/// Never uses network; fails cleanly if Smart Vision module or local model files are missing/disabled.
WdTaggerRunResult suggestWdTagsForItems(Store& store,
                                        const QString& moduleDir,
                                        const std::vector<Item>& items,
                                        const WdTaggerOptions& options = {},
                                        const std::function<void()>& check = {},
                                        const WdInferPageFn& inferFn = {});

/// Read persisted WD-Tagger governance (manual tags, accepted tags with provenance, banned tags) for `uid`.
WdTagGovernance loadWdTagGovernance(Store& store, const QString& uid);

/// Return every effective tag on `uid` with its visible source ("Ручной тег" vs "WD-Tagger v3 · ...")
/// and confidence/threshold metadata.
std::vector<ItemTagProvenance> itemTagProvenance(Store& store, const QString& uid);

/// Atomically apply batch confirm and/or batch reject (ban) decisions across one or more works.
/// Preserves all manual tags and all non-tag WorkMeta fields. Returns an exact undo snapshot.
WdTagBatchResult applyWdTagBatch(Store& store,
                                 const std::vector<WdTagBatchDecision>& acceptList,
                                 const std::vector<WdTagBatchDecision>& rejectList);

/// Atomically restore `work_meta.tags` and WD-Tagger provenance/bans from a prior batch snapshot.
void undoWdTagBatch(Store& store, const WdTagUndoSnapshot& snapshot);

/// Remove a tag from a work's ban list (e.g. if the user later decides to allow it again).
bool unbanWdTag(Store& store, const QString& uid, const QString& tag);

}  // namespace mma::core
