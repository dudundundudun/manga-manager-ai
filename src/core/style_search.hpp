#pragma once

#include "core/models.hpp"
#include "core/smart_vision.hpp"
#include "core/storage.hpp"

#include <QImage>
#include <QList>
#include <QString>

#include <functional>
#include <optional>
#include <vector>

namespace mma::core {

inline constexpr int kSiglip2InputSize = 384;
inline constexpr int kSiglipFeatureSchemaVersion = 1;

struct SiglipModelAvailability {
    bool ready = false;
    QString modelDir;
    QString modelPath;
    QString modelFingerprint;  ///< Changes whenever local ONNX model bytes/version change
    QString activeProvider;    ///< "DirectML" | "CPU" | ""
    QString reason;
};

struct StyleFeatureRecord {
    int schema = kSiglipFeatureSchemaVersion;
    QString uid;
    QString modelFingerprint;
    QString itemDigest;
    int pageCount = 0;
    QList<int> sampledPages;  ///< 0-based internal page indices used to build the embedding
    std::vector<float> embedding;  ///< L2-normalized mean internal-page embedding

    JsonObject toJson() const;
    static std::optional<StyleFeatureRecord> fromJson(const JsonValue& val);
};

struct StyleSearchOptions {
    int maxSamplePages = 4;       ///< Number of internal pages sampled per work
    int maxResults = 24;
    double minSimilarity = -1.0;  ///< Cosine similarity threshold [-1..1]
    bool excludeVisualCopies = true;
    bool forceRecompute = false;
};

struct StyleIndexStats {
    int totalItems = 0;
    int indexedNew = 0;
    int recomputedStale = 0;
    int reusedCached = 0;
    int skippedUnavailable = 0;
};

struct SimilarStyleHit {
    Item item;
    double similarity = 0.0;  ///< Cosine similarity in [-1.0, 1.0]
    QList<int> sampledPages1Based;
    int previewPageIndex = 0;
    QString reason;
};

struct StyleSearchResult {
    bool ok = false;
    QString activeProvider;
    QString error;
    StyleIndexStats stats;
    int excludedCopiesCount = 0;
    std::vector<SimilarStyleHit> hits;
};

/// Local inference callback converting a 3x384x384 RGB CHW float32 tensor in [-1, 1]
/// into a dense style embedding vector. Purely local; never uses network.
using SiglipEmbedPageFn =
    std::function<std::vector<float>(const std::vector<float>& rgbChw, int side, const std::function<void()>& check)>;

/// Directory holding offline SigLIP 2 assets (`<moduleDir>/models/siglip2`).
QString siglip2ModelDir(const QString& moduleDir);

/// Preprocess an internal manga page for SigLIP 2 Vision (`3 x 384 x 384` RGB CHW float32 in `[-1.0, 1.0]`).
std::vector<float> preprocessSiglip2Image(const QImage& image, int targetSize = kSiglip2InputSize);

/// Cosine similarity between two equal-length vectors (`0.0` if invalid or mismatched).
double cosineSimilarity(const std::vector<float>& a, const std::vector<float>& b) noexcept;

/// Verify that J05 Smart Vision is ready and local SigLIP 2 ONNX model exists offline.
SiglipModelAvailability checkSiglip2Availability(
    const QString& moduleDir,
    const SmartVisionConfig& svCfg = SmartVisionConfig{true, QStringLiteral("auto")},
    const std::function<void()>& check = {});

/// Load a persisted SigLIP 2 feature record for `uid`, if present and well-formed.
std::optional<StyleFeatureRecord> loadStyleFeature(Store& store, const QString& uid);

/// Return true if a cached feature is missing or stale (changed digest, page count, sampled pages, or model).
bool isStyleFeatureStale(const std::optional<StyleFeatureRecord>& cached,
                         const Item& item,
                         const QString& modelFingerprint,
                         int maxSamplePages = 4);

/// Index internal pages of `items` with SigLIP 2, reusing fresh cached embeddings and automatically
/// recomputing any stale entries. Purely offline.
StyleIndexStats indexSiglip2Features(Store& store,
                                     const QString& moduleDir,
                                     const std::vector<Item>& items,
                                     const StyleSearchOptions& options = {},
                                     const std::function<void()>& check = {},
                                     const SiglipEmbedPageFn& embedFn = {},
                                     QString* errorOut = nullptr,
                                     QString* providerOut = nullptr);

/// Find works in `libraryItems` with the most similar interior art style to `queryItem`,
/// automatically indexing/recomputing stale SigLIP 2 internal-page features and excluding
/// exact & C10 visual copies of `queryItem`.
StyleSearchResult findSimilarStyleWorks(Store& store,
                                        const QString& moduleDir,
                                        const Item& queryItem,
                                        const std::vector<Item>& libraryItems,
                                        const StyleSearchOptions& options = {},
                                        const std::function<void()>& check = {},
                                        const SiglipEmbedPageFn& embedFn = {});

}  // namespace mma::core
