#pragma once

#include "core/miko_client.hpp"
#include "core/models.hpp"
#include "core/smart_vision.hpp"
#include "core/storage.hpp"

#include <QImage>
#include <QRect>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>
#include <vector>

namespace mma::core {

struct PageSpeechBubble {
    int order = 0;  ///< 1-based reading order (RTL manga or LTR)
    QRect box;      ///< Clamped pixel bounds in original page coordinates
    QString ocrText;
    QString translatedText;
    double confidence = 0.0;
    QString source;  ///< "Miko" or "comic-text-detector + manga-ocr + локальная модель"
    bool ocrEditedByUser = false;

    JsonObject toJson() const;
    static std::optional<PageSpeechBubble> fromJson(const JsonValue& val);
    bool operator==(const PageSpeechBubble& other) const = default;
};

struct FullPagePipelineAssessment {
    bool mikoAvailable = false;
    bool mikoFullPageBubblesSupported = false;
    QString mikoVersion;

    bool smartVisionReady = false;
    QString activeProvider;  ///< "DirectML" | "CPU" | ""
    bool comicTextDetectorReady = false;
    bool mangaOcrReady = false;
    bool localLlmAvailable = false;
    int localLlmCount = 0;

    QString recommendedBackend;  ///< "miko" | "local_pipeline" | "unavailable"
    QStringList missingComponents;
    QString summary;

    JsonObject toJson() const;
};

struct FullPageTimingsMs {
    double decodeMs = 0.0;
    double detectMs = 0.0;
    double ocrMs = 0.0;
    double translateMs = 0.0;
    double renderMs = 0.0;
    double totalMs = 0.0;
};

struct FullPageTranslateOptions {
    QString sourceLang = QStringLiteral("ja");  ///< "ja" | "en"
    bool rightToLeft = true;                    ///< Standard Japanese manga reading order (RTL top-to-bottom)
    std::optional<quint16> mikoPort;            ///< Try Miko loopback first when set
    bool forceRefresh = false;
    QString modelFingerprint = QStringLiteral("local-default");
};

/// Local modular pipeline callbacks (used after Miko check / fallback when Miko lacks bubble API).
struct LocalPagePipelineFns {
    /// comic-text-detector: detect speech-bubble bounding rects on original page image.
    std::function<std::vector<QRect>(const QImage& page, const std::function<void()>& check)> detectBubbles;
    /// manga-ocr: recognize Japanese/English text inside a cropped speech-bubble image.
    std::function<QString(const QImage& bubbleCrop, const QString& sourceLang, const std::function<void()>& check)>
        ocrBubble;
    /// Local LLM translator: translate one recognized bubble line into Russian (with bubble index/total context).
    std::function<QString(const QString& ocrText,
                          const QString& sourceLang,
                          int order,
                          int total,
                          const std::function<void()>& check)>
        translateText;
};

struct FullPageTranslationResult {
    bool ok = false;
    bool cached = false;
    QString backendUsed;  ///< "Miko" | "local_pipeline"
    QString pageSha256;
    QSize pageSize;
    bool rightToLeft = true;
    QString sourceLang;
    QString error;
    QStringList notes;
    std::vector<PageSpeechBubble> bubbles;
    FullPageTimingsMs timings;

    JsonObject toJson() const;
    static std::optional<FullPageTranslationResult> fromJson(const JsonValue& val);
};

/// Directories for local ONNX fallback models under the J05 Smart Vision module.
QString comicTextDetectorModelDir(const QString& moduleDir);
QString mangaOcrModelDir(const QString& moduleDir);

/// Assess Miko capabilities first, then local comic-text-detector, manga-ocr, and local LLM readiness.
FullPagePipelineAssessment assessFullPagePipeline(
    const QString& moduleDir,
    const SmartVisionConfig& svCfg = SmartVisionConfig{true, QStringLiteral("auto")},
    std::optional<quint16> mikoPort = std::nullopt,
    const std::function<void()>& check = {});

/// Sort detected speech bubbles into visual panel-band reading order (RTL top-to-bottom for manga,
/// or LTR top-to-bottom for western comics) and assign 1-based `order` indices.
std::vector<PageSpeechBubble> sortBubblesInReadingOrder(std::vector<PageSpeechBubble> bubbles,
                                                        bool rightToLeft = true);

/// Translate a full manga page: tries Miko first if configured and supported, then falls back
/// to the local modular pipeline (comic-text-detector -> manga-ocr -> local LLM).
/// Caches results by page content SHA-256 and never modifies the original file on disk.
FullPageTranslationResult translatePageFull(Store& store,
                                            const QString& moduleDir,
                                            const Item& item,
                                            int pageIndex,
                                            const FullPageTranslateOptions& options = {},
                                            const LocalPagePipelineFns& localFns = {},
                                            const std::function<void()>& check = {});

/// Update a single bubble's recognized OCR text, re-translate only that bubble (preserving boxes
/// and reading order), and persist the updated result in SQLite cache.
bool editBubbleOcrAndRetranslate(Store& store,
                                 const Item& item,
                                 int pageIndex,
                                 const FullPageTranslateOptions& options,
                                 FullPageTranslationResult& state,
                                 int bubbleIndex,
                                 const QString& correctedOcrText,
                                 const LocalPagePipelineFns& localFns = {},
                                 const std::function<void()>& check = {},
                                 QString* errorOut = nullptr);

/// Render Russian translations strictly inside each speech bubble's clamped pixel bounds on a copy
/// of `originalPage`. Zero pixels outside bubble rects are modified; original image is untouched.
QImage renderTranslatedPageOverlay(const QImage& originalPage,
                                   const std::vector<PageSpeechBubble>& bubbles,
                                   bool drawOrderBadges = false);

}  // namespace mma::core
