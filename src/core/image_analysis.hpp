#pragma once

#include "core/models.hpp"
#include "core/storage.hpp"

#include <QImage>
#include <QSize>
#include <QString>
#include <QStringList>

#include <functional>
#include <vector>

namespace mma::core {

enum class ColorMode {
    InsufficientData,  ///< «Недостаточно данных»
    Monochrome,        ///< «Ч/б»
    Color,             ///< «Цветная»
    Mixed,             ///< «Смешанная»
};

QString colorModeLabel(ColorMode mode);

struct DecodedPageImage {
    QImage image;         ///< Decoded (possibly scaled-down) image in Format_RGB32
    QSize originalSize;   ///< True EXIF-oriented pixel size before downscaling
    QString format;       ///< Image format name (e.g. "png", "jpeg", "webp")
    qint64 fileBytes = 0; ///< Raw byte length
    bool ok = false;
    QString error;
};

/// Decode a single page image from a folder or ZIP/CBZ archive using QImageReader
/// (headless Qt6::Gui, zero disk extraction, EXIF auto-transform, decompression-bomb guard).
DecodedPageImage decodePageImage(const Item& item, int pageIndex, int maxDecodeSide = 512);

/// Decode raw image bytes directly (EXIF auto-transform + decompression-bomb guard).
DecodedPageImage decodeImageBytes(const QByteArray& rawBytes, int maxDecodeSide = 512);

/// Choose up to `maxSamples` (default 4) internal page indices, skipping front/back covers
/// when enough pages exist, or returning all available page indices when `pageCount <= maxSamples`.
std::vector<int> selectInternalSampleIndices(int pageCount, int maxSamples = 4);

struct PageColorAnalysis {
    int pageIndex = -1;
    QString pageName;
    int width = 0;
    int height = 0;
    qint64 fileBytes = 0;
    QString format;
    double colorPixelRatio = 0.0;
    double meanChroma = 0.0;
    bool isColor = false;
    bool readable = false;
    QString error;
};

struct ScanQualityReport {
    ColorMode colorMode = ColorMode::InsufficientData;
    int sampledCount = 0;
    int readableCount = 0;
    int colorPageCount = 0;
    int bwPageCount = 0;
    int failedCount = 0;

    int medianWidth = 0;
    int medianHeight = 0;
    int minShortSide = 0;
    int medianShortSide = 0;
    int medianLongSide = 0;
    double medianMegapixels = 0.0;

    bool lowQuality = false;
    int qualityScore = 0;  ///< 0..100 heuristic quality summary (0 when InsufficientData)
    QStringList lowQualityReasons;
    std::vector<PageColorAnalysis> pages;

    QString colorLabel() const { return colorModeLabel(colorMode); }
};

struct ImageAnalysisOptions {
    int maxSamples = 4;
    int maxDecodeSide = 384;
    std::function<void()> check;
};

/// Analyze color mode ("Ч/б" / "Цветная" / "Смешанная" / "Недостаточно данных"),
/// actual pixel resolution, and low-quality indicators on up to 4 internal pages
/// (or all available pages) from a folder or ZIP/CBZ archive.
ScanQualityReport analyzeItemScanQuality(const Item& item,
                                         const ImageAnalysisOptions& options = {});

/// Convert detected color/quality findings into suggested canonical tags.
QStringList detectedScanTags(const ScanQualityReport& report, bool includeLowQualityTag = true);

/// Merge detected scan tags into existing manual tags WITHOUT overwriting or erasing
/// any manual user tags (manual color or quality tags always take priority).
QStringList mergeScanTagsPreservingManual(const QString& existingManualTags,
                                          const ScanQualityReport& report,
                                          bool includeLowQualityTag = true);

/// Save merged tags to Store::work_meta while strictly preserving all other fields and manual tags.
QStringList applyScanAnalysisTagsToStore(Store& store,
                                         const QString& uid,
                                         const ScanQualityReport& report,
                                         bool includeLowQualityTag = true);

}  // namespace mma::core
