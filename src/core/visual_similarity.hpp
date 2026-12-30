#pragma once

#include "core/authors.hpp"
#include "core/image_analysis.hpp"
#include "core/models.hpp"
#include "core/storage.hpp"

#include <QImage>
#include <QMap>
#include <QString>
#include <QStringList>

#include <cstdint>
#include <functional>
#include <vector>

namespace mma::core {

struct VisualFingerprint {
    std::uint64_t dhash = 0;
    std::uint64_t phash = 0;
    bool valid = false;

    bool operator==(const VisualFingerprint& other) const = default;
};

/// 64-bit difference hash (9x8 grayscale horizontal gradient comparison).
std::uint64_t computeDHash64(const QImage& image);

/// 64-bit DCT perceptual hash (32x32 grayscale -> top-left 8x8 low-frequency DCT vs AC median).
std::uint64_t computePHash64(const QImage& image);

/// Compute both dHash and pHash for a decoded image.
VisualFingerprint computeImageFingerprint(const QImage& image);

/// Hamming distance between two 64-bit hashes (0..64).
int hammingDistance64(std::uint64_t a, std::uint64_t b) noexcept;

/// Combined perceptual distance balancing both dHash and pHash (0..64; 64 if either is invalid).
int combinedVisualDistance(const VisualFingerprint& a, const VisualFingerprint& b) noexcept;

struct PageVisualHash {
    int pageIndex = -1;
    QString pageName;
    VisualFingerprint fp;
};

struct ItemVisualSignature {
    QString uid;
    QString path;
    VisualFingerprint cover;
    std::vector<PageVisualHash> internalPages;
    ScanQualityReport quality;  ///< Optional quality report from the same decode pass
};

/// Compute cover + up to `maxInternalSamples` internal page dHash/pHash fingerprints
/// (folders and ZIP/CBZ archives, zero disk extraction).
ItemVisualSignature computeItemVisualSignature(const Item& item,
                                               int maxInternalSamples = 4,
                                               bool includeQuality = true,
                                               const std::function<void()>& check = {});

enum class SimilarMatchLevel {
    StrongEditionMatch,  ///< Cover AND internal pages match
    InternalPagesMatch,  ///< Internal pages match even if cover differs
    CoverOnlyCandidate,  ///< Only cover matches — needs verification, NOT an identical copy
};

QString similarMatchLevelLabel(SimilarMatchLevel level);

struct SimilarEditionCandidate {
    QString uidA;
    QString uidB;
    QString pathA;
    QString pathB;
    SimilarMatchLevel level = SimilarMatchLevel::CoverOnlyCandidate;
    QString confidence;  ///< "high" | "medium" | "low"
    int coverDHashDist = 64;
    int coverPHashDist = 64;
    int coverBestDist = 64;
    int matchedInternalPages = 0;
    int comparedInternalPages = 0;
    int bestInternalDist = 64;
    double meanInternalDist = 64.0;
    bool coverOnly = false;
    QString reason;
};

struct VisualSimilarityOptions {
    int maxCoverDistance = 14;
    int maxInternalDistance = 12;
    int maxCoverOnlyDistance = 10;
    bool includeCoverOnly = true;
    int maxInternalSamples = 4;
    std::function<void()> check;
};

/// Compare precomputed visual signatures and find visually similar edition candidates.
std::vector<SimilarEditionCandidate> findSimilarEditionsFromSignatures(
    const std::vector<ItemVisualSignature>& signatures,
    const VisualSimilarityOptions& options = {});

/// Compute visual signatures for items and find similar edition candidates across the library.
std::vector<SimilarEditionCandidate> findSimilarEditionCandidates(
    const std::vector<Item>& items,
    const VisualSimilarityOptions& options = {});

struct ScoreFactor {
    QString code;
    int delta = 0;
    QString reason;

    bool operator==(const ScoreFactor& other) const = default;
};

struct RankedVersion {
    QString uid;
    QString path;
    QString title;
    QString lang;
    int pageCount = 0;
    int score = 0;
    bool isRecommended = false;
    bool isAutoBest = false;
    bool isManualChoice = false;
    bool isDigital = false;
    bool isScan = false;
    bool isDecensored = false;
    bool isMtl = false;
    bool isOldLocal = false;
    int medianShortSide = 0;
    std::vector<ScoreFactor> factors;
    QStringList reasons;
};

struct VersionRankingOptions {
    QStringList preferredLanguages = {QStringLiteral("RU"), QStringLiteral("EN"), QStringLiteral("JA")};
    const QMap<QString, WorkMeta>* metaMap = nullptr;
    const QMap<QString, ScanQualityReport>* qualityMap = nullptr;
    const DecisionsMap* decisions = nullptr;
    QString slotSid;          ///< Optional slot SID to inspect `decisions[{"choice", slotSid}]`
    QString groupKey;         ///< Optional group key to inspect `decisions[{"pin_version", groupKey}]`
    QString manualChoiceUid;  ///< Direct manually pinned UID (always overrides auto ranking)
    bool computeQualityIfMissing = false;
};

struct VersionRankingResult {
    QString recommendedUid;
    QString autoRecommendedUid;
    bool manualOverride = false;
    QString summary;
    std::vector<RankedVersion> versions;  ///< Sorted with recommended version first, then descending score
};

/// Score and rank competing versions of the same work with transparent Russian explanations.
/// Considers language, completeness, actual resolution, Digital vs scan, Decensored,
/// manual translation vs MTL, and `_old_local`. Manual user choice ALWAYS overrides auto score.
VersionRankingResult rankBestVersion(const std::vector<Item>& candidates,
                                     const VersionRankingOptions& options = {});

}  // namespace mma::core
