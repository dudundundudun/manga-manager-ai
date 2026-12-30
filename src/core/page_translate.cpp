#include "core/page_translate.hpp"

#include "core/ai_models.hpp"
#include "core/diagnostics.hpp"
#include "core/image_analysis.hpp"
#include "core/scanner.hpp"
#include "core/win_paths.hpp"

#include <QBuffer>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QFont>
#include <QFontMetrics>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>

namespace mma::core {
namespace {

QString pageCacheKey(const QString& uid,
                     int pageIndex,
                     const QString& pageSha256,
                     const FullPageTranslateOptions& opts) {
    return QStringLiteral("page_translate.v1.") +
           identifier({uid, pageIndex, pageSha256, opts.sourceLang.toLower(), opts.rightToLeft, opts.modelFingerprint});
}

bool mikoSupportsPageBubbles(const JsonObject& health) {
    if (health.value(u"page_bubbles_v1").toBool(false)) return true;
    if (const JsonValue* ocr = health.find(u"ocr_capabilities"); ocr && ocr->isObject()) {
        if (ocr->asObject().value(u"page_bubbles").toBool(false)) return true;
    }
    return false;
}

QRect clampBubbleBox(const QRect& raw, const QSize& pageSize) {
    const QRect bounds(QPoint(0, 0), pageSize);
    return raw.normalized().intersected(bounds);
}

QByteArray encodePngBytes(const QImage& img) {
    QByteArray out;
    QBuffer buf(&out);
    if (buf.open(QIODevice::WriteOnly)) {
        img.save(&buf, "PNG");
    }
    return out;
}

}  // namespace

JsonObject PageSpeechBubble::toJson() const {
    return JsonObject{
        {QStringLiteral("order"), order},
        {QStringLiteral("x"), box.x()},
        {QStringLiteral("y"), box.y()},
        {QStringLiteral("w"), box.width()},
        {QStringLiteral("h"), box.height()},
        {QStringLiteral("ocr_text"), ocrText},
        {QStringLiteral("translated_text"), translatedText},
        {QStringLiteral("confidence"), confidence},
        {QStringLiteral("source"), source},
        {QStringLiteral("ocr_edited"), ocrEditedByUser},
    };
}

std::optional<PageSpeechBubble> PageSpeechBubble::fromJson(const JsonValue& val) {
    if (!val.isObject()) return std::nullopt;
    const auto& obj = val.asObject();
    PageSpeechBubble b;
    b.order = static_cast<int>(obj.value(u"order").toInt64(0));
    b.box = QRect(static_cast<int>(obj.value(u"x").toInt64(0)),
                  static_cast<int>(obj.value(u"y").toInt64(0)),
                  static_cast<int>(obj.value(u"w").toInt64(0)),
                  static_cast<int>(obj.value(u"h").toInt64(0)));
    if (b.box.width() <= 0 || b.box.height() <= 0) return std::nullopt;
    b.ocrText = obj.value(u"ocr_text").toString();
    b.translatedText = obj.value(u"translated_text").toString();
    b.confidence = obj.value(u"confidence").toDouble(0.0);
    b.source = obj.value(u"source").toString();
    b.ocrEditedByUser = obj.value(u"ocr_edited").toBool(false);
    return b;
}

JsonObject FullPagePipelineAssessment::toJson() const {
    return JsonObject{
        {QStringLiteral("miko_available"), mikoAvailable},
        {QStringLiteral("miko_full_page_bubbles_supported"), mikoFullPageBubblesSupported},
        {QStringLiteral("miko_version"), mikoVersion},
        {QStringLiteral("smart_vision_ready"), smartVisionReady},
        {QStringLiteral("active_provider"), activeProvider},
        {QStringLiteral("comic_text_detector_ready"), comicTextDetectorReady},
        {QStringLiteral("manga_ocr_ready"), mangaOcrReady},
        {QStringLiteral("local_llm_available"), localLlmAvailable},
        {QStringLiteral("local_llm_count"), localLlmCount},
        {QStringLiteral("recommended_backend"), recommendedBackend},
        {QStringLiteral("missing_components"), toJsonArray(missingComponents)},
        {QStringLiteral("summary"), summary},
    };
}

JsonObject FullPageTranslationResult::toJson() const {
    JsonArray arr;
    for (const auto& b : bubbles) arr.emplace_back(b.toJson());
    return JsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("backend_used"), backendUsed},
        {QStringLiteral("page_sha256"), pageSha256},
        {QStringLiteral("width"), pageSize.width()},
        {QStringLiteral("height"), pageSize.height()},
        {QStringLiteral("right_to_left"), rightToLeft},
        {QStringLiteral("source_lang"), sourceLang},
        {QStringLiteral("notes"), toJsonArray(notes)},
        {QStringLiteral("bubbles"), std::move(arr)},
    };
}

std::optional<FullPageTranslationResult> FullPageTranslationResult::fromJson(const JsonValue& val) {
    if (!val.isObject()) return std::nullopt;
    const auto& obj = val.asObject();
    if (!obj.value(u"ok").toBool(false)) return std::nullopt;
    FullPageTranslationResult res;
    res.ok = true;
    res.backendUsed = obj.value(u"backend_used").toString();
    res.pageSha256 = obj.value(u"page_sha256").toString();
    res.pageSize = QSize(static_cast<int>(obj.value(u"width").toInt64(0)),
                         static_cast<int>(obj.value(u"height").toInt64(0)));
    res.rightToLeft = obj.value(u"right_to_left").toBool(true);
    res.sourceLang = obj.value(u"source_lang").toString();
    res.notes = toStringList(obj.value(u"notes"));
    if (const JsonValue* bv = obj.find(u"bubbles"); bv && bv->isArray()) {
        for (const JsonValue& row : bv->asArray()) {
            if (auto b = PageSpeechBubble::fromJson(row); b.has_value()) {
                res.bubbles.push_back(std::move(*b));
            }
        }
    }
    return res;
}

QString comicTextDetectorModelDir(const QString& moduleDir) {
    return normalizeWinPath(winJoinPath(smartVisionModelsDir(moduleDir), QStringLiteral("comic-text-detector")));
}

QString mangaOcrModelDir(const QString& moduleDir) {
    return normalizeWinPath(winJoinPath(smartVisionModelsDir(moduleDir), QStringLiteral("manga-ocr")));
}

FullPagePipelineAssessment assessFullPagePipeline(const QString& moduleDir,
                                                  const SmartVisionConfig& svCfg,
                                                  std::optional<quint16> mikoPort,
                                                  const std::function<void()>& check) {
    FullPagePipelineAssessment out;

    // 1. Check Miko capabilities first.
    if (mikoPort.has_value() && *mikoPort > 0) {
        try {
            const MikoServer srv = probeMiko(*mikoPort, check);
            out.mikoAvailable = true;
            out.mikoVersion = srv.health.value(u"version").toString();
            out.mikoFullPageBubblesSupported = mikoSupportsPageBubbles(srv.health);
        } catch (const diag::CancelledError&) {
            throw;
        } catch (const std::exception&) {
            out.mikoAvailable = false;
        }
    }

    // 2. Assess local ONNX / DirectML fallback components (J05 + G01).
    const auto sv = probeSmartVisionCapabilities(moduleDir, svCfg, check);
    out.smartVisionReady = sv.ready;
    out.activeProvider = sv.activeProvider;

    const QString ctdOnnx = winJoinPath(comicTextDetectorModelDir(moduleDir), QStringLiteral("model.onnx"));
    const QFileInfo ctdFi(toWinLongPath(ctdOnnx));
    out.comicTextDetectorReady = sv.ready && ctdFi.exists() && ctdFi.isFile() && ctdFi.size() > 0;

    const QString ocrDir = mangaOcrModelDir(moduleDir);
    const QFileInfo ocrSingle(toWinLongPath(winJoinPath(ocrDir, QStringLiteral("model.onnx"))));
    const QFileInfo ocrEnc(toWinLongPath(winJoinPath(ocrDir, QStringLiteral("encoder.onnx"))));
    const QFileInfo ocrDec(toWinLongPath(winJoinPath(ocrDir, QStringLiteral("decoder.onnx"))));
    const QFileInfo ocrVocab(toWinLongPath(winJoinPath(ocrDir, QStringLiteral("vocab.txt"))));
    const bool hasOcrWeights = (ocrSingle.exists() && ocrSingle.size() > 0) ||
                               (ocrEnc.exists() && ocrEnc.size() > 0 && ocrDec.exists() && ocrDec.size() > 0);
    out.mangaOcrReady = sv.ready && hasOcrWeights && ocrVocab.exists() && ocrVocab.size() > 0;

    const auto ggufs = discoverAllGguf();
    out.localLlmCount = static_cast<int>(ggufs.size());
    out.localLlmAvailable = !ggufs.empty();

    if (out.mikoFullPageBubblesSupported) {
        out.recommendedBackend = QStringLiteral("miko");
        out.summary = QStringLiteral("Используется Miko %1 (интерактивный перевод облачков поддерживается).")
                          .arg(out.mikoVersion);
        return out;
    }

    if (!out.smartVisionReady) out.missingComponents << QStringLiteral("Модуль «Умное зрение» (J05)");
    if (!out.comicTextDetectorReady) out.missingComponents << QStringLiteral("comic-text-detector (model.onnx)");
    if (!out.mangaOcrReady) out.missingComponents << QStringLiteral("manga-ocr (ONNX + vocab.txt)");
    if (!out.localLlmAvailable) out.missingComponents << QStringLiteral("Локальная языковая модель (GGUF)");

    if (out.comicTextDetectorReady && out.mangaOcrReady && out.localLlmAvailable) {
        out.recommendedBackend = QStringLiteral("local_pipeline");
        out.summary =
            QStringLiteral("Локальный конвейер готов (%1): comic-text-detector + manga-ocr + локальная модель.%2")
                .arg(out.activeProvider,
                     out.mikoAvailable
                         ? QStringLiteral(" (Miko %1 не поддерживает JSON-реплики для интерактивной правки.)")
                               .arg(out.mikoVersion)
                         : QString());
    } else {
        out.recommendedBackend = QStringLiteral("unavailable");
        out.summary = QStringLiteral("Не хватает компонентов для перевода страницы: %1.")
                          .arg(out.missingComponents.join(QStringLiteral(", ")));
    }
    return out;
}

std::vector<PageSpeechBubble> sortBubblesInReadingOrder(std::vector<PageSpeechBubble> bubbles, bool rightToLeft) {
    if (bubbles.empty()) return bubbles;

    // Sort initially top-to-bottom, then group vertically overlapping bubbles into horizontal visual bands.
    std::sort(bubbles.begin(), bubbles.end(), [](const PageSpeechBubble& a, const PageSpeechBubble& b) {
        if (a.box.top() != b.box.top()) return a.box.top() < b.box.top();
        return a.box.left() < b.box.left();
    });

    struct Band {
        int top = 0;
        int bottom = 0;
        std::vector<PageSpeechBubble> items;
    };
    std::vector<Band> bands;

    for (auto& b : bubbles) {
        if (bands.empty()) {
            bands.push_back(Band{b.box.top(), b.box.bottom(), {std::move(b)}});
            continue;
        }
        Band& cur = bands.back();
        const int curH = std::max(1, cur.bottom - cur.top + 1);
        const int minH = std::min(curH, std::max(1, b.box.height()));
        const int overlap = cur.bottom - b.box.top() + 1;
        if (overlap >= static_cast<int>(std::round(minH * 0.25))) {
            cur.bottom = std::max(cur.bottom, b.box.bottom());
            cur.items.push_back(std::move(b));
        } else {
            bands.push_back(Band{b.box.top(), b.box.bottom(), {std::move(b)}});
        }
    }

    std::vector<PageSpeechBubble> ordered;
    ordered.reserve(bubbles.size());
    int nextOrder = 1;
    for (auto& band : bands) {
        std::sort(band.items.begin(), band.items.end(), [rightToLeft](const PageSpeechBubble& a,
                                                                      const PageSpeechBubble& b) {
            if (rightToLeft) {
                if (a.box.right() != b.box.right()) return a.box.right() > b.box.right();
            } else {
                if (a.box.left() != b.box.left()) return a.box.left() < b.box.left();
            }
            return a.box.top() < b.box.top();
        });
        for (auto& item : band.items) {
            item.order = nextOrder++;
            ordered.push_back(std::move(item));
        }
    }
    return ordered;
}

FullPageTranslationResult translatePageFull(Store& store,
                                            const QString& moduleDir,
                                            const Item& item,
                                            int pageIndex,
                                            const FullPageTranslateOptions& options,
                                            const LocalPagePipelineFns& localFns,
                                            const std::function<void()>& check) {
    QElapsedTimer totalClock;
    totalClock.start();
    FullPageTranslationResult result;
    result.rightToLeft = options.rightToLeft;
    result.sourceLang = options.sourceLang;

    if (item.offline || item.pages.empty() || pageIndex < 0 ||
        static_cast<std::size_t>(pageIndex) >= item.pages.size()) {
        result.error = QStringLiteral("Страница недоступна для перевода.");
        return result;
    }

    if (check) check();
    QElapsedTimer stageClock;
    stageClock.start();
    const QByteArray rawBytes =
        readPageBytes(item.path, item.pages[static_cast<std::size_t>(pageIndex)].name, item.isArchive);
    if (rawBytes.isEmpty()) {
        result.error = QStringLiteral("Не удалось прочитать байты страницы.");
        return result;
    }
    const QString pageSha = sha256BytesHex(rawBytes);
    result.pageSha256 = pageSha;

    const QString cacheKey = pageCacheKey(item.uid, pageIndex, pageSha, options);
    if (!options.forceRefresh) {
        if (const auto cachedVal = store.get(cacheKey); cachedVal.has_value()) {
            if (auto cachedRes = FullPageTranslationResult::fromJson(*cachedVal);
                cachedRes.has_value() && cachedRes->pageSha256 == pageSha) {
                cachedRes->cached = true;
                cachedRes->timings.totalMs = static_cast<double>(totalClock.nsecsElapsed()) / 1e6;
                return *cachedRes;
            }
        }
    }

    const DecodedPageImage decoded = decodeImageBytes(rawBytes, 4096);
    result.timings.decodeMs = static_cast<double>(stageClock.nsecsElapsed()) / 1e6;
    if (!decoded.ok || decoded.image.isNull()) {
        result.error = QStringLiteral("Не удалось декодировать изображение страницы.");
        return result;
    }
    const QImage& pageImg = decoded.image;
    result.pageSize = pageImg.size();

    // --- Step 1: Try Miko capabilities FIRST ---
    if (options.mikoPort.has_value() && *options.mikoPort > 0) {
        try {
            if (check) check();
            const MikoServer srv = probeMiko(*options.mikoPort, check);
            if (mikoSupportsPageBubbles(srv.health)) {
                stageClock.restart();
                const JsonObject payload{
                    {QStringLiteral("image_png_b64"), QString::fromLatin1(encodePngBytes(pageImg).toBase64())},
                    {QStringLiteral("source_lang"), options.sourceLang},
                    {QStringLiteral("target_lang"), QStringLiteral("ru")},
                    {QStringLiteral("reading_order"),
                     options.rightToLeft ? QStringLiteral("rtl") : QStringLiteral("ltr")},
                };
                const JsonValue reply = mikoRequest(srv, QStringLiteral("/translate_page_bubbles"), payload, check);
                result.timings.translateMs = static_cast<double>(stageClock.nsecsElapsed()) / 1e6;
                if (reply.isObject()) {
                    const auto& obj = reply.asObject();
                    if (const JsonValue* bv = obj.find(u"bubbles"); bv && bv->isArray()) {
                        std::vector<PageSpeechBubble> found;
                        for (const JsonValue& row : bv->asArray()) {
                            if (!row.isObject()) continue;
                            const auto& ro = row.asObject();
                            const QRect clamped = clampBubbleBox(
                                QRect(static_cast<int>(ro.value(u"x").toInt64(0)),
                                      static_cast<int>(ro.value(u"y").toInt64(0)),
                                      static_cast<int>(ro.value(u"w").toInt64(0)),
                                      static_cast<int>(ro.value(u"h").toInt64(0))),
                                pageImg.size());
                            if (clamped.width() < 12 || clamped.height() < 12) continue;
                            PageSpeechBubble b;
                            b.box = clamped;
                            b.ocrText = ro.value(u"ocr_text").toString().trimmed();
                            b.translatedText = ro.value(u"translated_text").toString().trimmed();
                            b.confidence = ro.value(u"confidence").toDouble(1.0);
                            b.source = QStringLiteral("Miko %1").arg(srv.health.value(u"version").toString());
                            found.push_back(std::move(b));
                        }
                        result.bubbles = sortBubblesInReadingOrder(std::move(found), options.rightToLeft);
                        result.backendUsed = QStringLiteral("Miko");
                        result.ok = true;
                        result.notes << QStringLiteral("Использован локальный сервер Miko.");
                        result.timings.totalMs = static_cast<double>(totalClock.nsecsElapsed()) / 1e6;
                        store.set(cacheKey, result.toJson());
                        return result;
                    }
                }
            } else {
                result.notes << QStringLiteral(
                    "Miko %1 доступна, но не поддерживает выдачу координат облачков (/translate_page_bubbles) — "
                    "переход на локальный конвейер.")
                                    .arg(srv.health.value(u"version").toString());
            }
        } catch (const diag::CancelledError&) {
            throw;
        } catch (const std::exception&) {
            result.notes << QStringLiteral("Сервер Miko недоступен — переход на локальный конвейер.");
        }
    }

    // --- Step 2: Local fallback pipeline (comic-text-detector -> manga-ocr -> local LLM) ---
    const auto assess = assessFullPagePipeline(moduleDir, loadSmartVisionConfig(store), std::nullopt, check);
    if (!assess.smartVisionReady || !assess.comicTextDetectorReady || !assess.mangaOcrReady) {
        result.error = assess.summary;
        return result;
    }
    if (!localFns.detectBubbles || !localFns.ocrBubble || !localFns.translateText) {
        result.error = QStringLiteral(
            "Исполнители локального конвейера (comic-text-detector / manga-ocr / переводчик) не подключены.");
        return result;
    }

    // Stage 2a: Detect speech bubbles (comic-text-detector)
    if (check) check();
    stageClock.restart();
    const std::vector<QRect> rawBoxes = localFns.detectBubbles(pageImg, check);
    result.timings.detectMs = static_cast<double>(stageClock.nsecsElapsed()) / 1e6;

    std::vector<PageSpeechBubble> bubbles;
    bubbles.reserve(rawBoxes.size());
    const QString sourceLabel =
        QStringLiteral("comic-text-detector + manga-ocr + локальная модель (%1)")
            .arg(assess.activeProvider.isEmpty() ? QStringLiteral("CPU") : assess.activeProvider);

    for (const QRect& r : rawBoxes) {
        const QRect clamped = clampBubbleBox(r, pageImg.size());
        if (clamped.width() < 12 || clamped.height() < 12) continue;
        PageSpeechBubble b;
        b.box = clamped;
        b.confidence = 0.95;
        b.source = sourceLabel;
        bubbles.push_back(std::move(b));
    }
    bubbles = sortBubblesInReadingOrder(std::move(bubbles), options.rightToLeft);

    // Stage 2b: OCR each bubble in reading order (manga-ocr)
    stageClock.restart();
    for (auto& b : bubbles) {
        if (check) check();
        const QImage crop = pageImg.copy(b.box);
        b.ocrText = localFns.ocrBubble(crop, options.sourceLang, check).trimmed();
    }
    result.timings.ocrMs = static_cast<double>(stageClock.nsecsElapsed()) / 1e6;

    // Stage 2c: Translate each recognized bubble in reading order (local LLM)
    stageClock.restart();
    const int totalBubbles = static_cast<int>(bubbles.size());
    for (auto& b : bubbles) {
        if (check) check();
        if (b.ocrText.isEmpty()) continue;
        b.translatedText =
            localFns.translateText(b.ocrText, options.sourceLang, b.order, totalBubbles, check).trimmed();
    }
    result.timings.translateMs = static_cast<double>(stageClock.nsecsElapsed()) / 1e6;

    result.bubbles = std::move(bubbles);
    result.backendUsed = QStringLiteral("local_pipeline");
    result.ok = true;
    result.timings.totalMs = static_cast<double>(totalClock.nsecsElapsed()) / 1e6;
    store.set(cacheKey, result.toJson());
    return result;
}

bool editBubbleOcrAndRetranslate(Store& store,
                                 const Item& item,
                                 int pageIndex,
                                 const FullPageTranslateOptions& options,
                                 FullPageTranslationResult& state,
                                 int bubbleIndex,
                                 const QString& correctedOcrText,
                                 const LocalPagePipelineFns& localFns,
                                 const std::function<void()>& check,
                                 QString* errorOut) {
    if (!state.ok || bubbleIndex < 0 || static_cast<std::size_t>(bubbleIndex) >= state.bubbles.size()) {
        if (errorOut) *errorOut = QStringLiteral("Некорректный индекс реплики для исправления.");
        return false;
    }
    if (check) check();

    PageSpeechBubble& target = state.bubbles[static_cast<std::size_t>(bubbleIndex)];
    const QString cleaned = correctedOcrText.trimmed();
    target.ocrText = cleaned;
    target.ocrEditedByUser = true;

    if (cleaned.isEmpty()) {
        target.translatedText.clear();
    } else if (localFns.translateText) {
        target.translatedText = localFns
                                    .translateText(cleaned, options.sourceLang, target.order,
                                                   static_cast<int>(state.bubbles.size()), check)
                                    .trimmed();
    } else if (options.mikoPort.has_value() && *options.mikoPort > 0) {
        try {
            const MikoServer srv = probeMiko(*options.mikoPort, check);
            const JsonObject payload{
                {QStringLiteral("text"), cleaned},
                {QStringLiteral("source_lang"), options.sourceLang},
                {QStringLiteral("target_lang"), QStringLiteral("ru")},
            };
            const JsonValue reply = mikoRequest(srv, QStringLiteral("/translate_text"), payload, check);
            if (!reply.isObject() || reply.asObject().value(u"translated_text").toString().trimmed().isEmpty()) {
                if (errorOut) *errorOut = QStringLiteral("Miko не вернула перевод исправленной реплики.");
                return false;
            }
            target.translatedText = reply.asObject().value(u"translated_text").toString().trimmed();
        } catch (const diag::CancelledError&) {
            throw;
        } catch (const std::exception& e) {
            if (errorOut) *errorOut = QString::fromUtf8(e.what());
            return false;
        }
    } else {
        if (errorOut) *errorOut = QStringLiteral("Не задан локальный переводчик для переперевода реплики.");
        return false;
    }

    if (!state.pageSha256.isEmpty()) {
        store.set(pageCacheKey(item.uid, pageIndex, state.pageSha256, options), state.toJson());
    }
    return true;
}

QImage renderTranslatedPageOverlay(const QImage& originalPage,
                                   const std::vector<PageSpeechBubble>& bubbles,
                                   bool drawOrderBadges) {
    if (originalPage.isNull()) return {};
    QImage canvas = originalPage.convertToFormat(QImage::Format_RGB32);
    QPainter painter(&canvas);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::TextAntialiasing, true);

    const QRect pageBounds(QPoint(0, 0), canvas.size());
    for (const PageSpeechBubble& b : bubbles) {
        if (b.translatedText.trimmed().isEmpty()) continue;
        const QRect box = b.box.normalized().intersected(pageBounds);
        if (box.width() < 8 || box.height() < 8) continue;

        painter.save();
        // Hard clip strictly guarantees ZERO pixels outside the bubble bounds can ever be painted!
        painter.setClipRect(box);

        const qreal radius = std::min<qreal>(12.0, std::min(box.width(), box.height()) * 0.25);
        QPainterPath bubblePath;
        bubblePath.addRoundedRect(QRectF(box).adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
        painter.fillPath(bubblePath, QColor(255, 255, 255));
        painter.setPen(QPen(QColor(185, 190, 200), 1.0));
        painter.drawPath(bubblePath);

        const int padX = std::max(3, std::min(8, box.width() / 12));
        const int padY = std::max(3, std::min(8, box.height() / 12));
        const QRect inner = box.adjusted(padX, padY, -padX, -padY);

        if (inner.width() >= 4 && inner.height() >= 4) {
            const int maxPt = std::clamp(std::min(box.width(), box.height()) / 5, 7, 22);
            QFont font(QStringLiteral("Segoe UI"));
            font.setBold(false);
            int chosenPt = 7;
            for (int pt = maxPt; pt >= 7; --pt) {
                font.setPointSize(pt);
                const QFontMetrics fm(font);
                const QRect needed = fm.boundingRect(
                    QRect(0, 0, inner.width(), 10000), Qt::AlignCenter | Qt::TextWordWrap, b.translatedText);
                if (needed.width() <= inner.width() && needed.height() <= inner.height()) {
                    chosenPt = pt;
                    break;
                }
            }
            font.setPointSize(chosenPt);
            painter.setFont(font);
            painter.setPen(QColor(22, 24, 30));
            painter.drawText(inner, Qt::AlignCenter | Qt::TextWordWrap, b.translatedText);
        }

        if (drawOrderBadges && b.order > 0 && box.width() >= 24 && box.height() >= 24) {
            const QRect badge(box.left() + 2, box.top() + 2, 18, 16);
            painter.fillRect(badge, QColor(45, 95, 210));
            QFont bf(QStringLiteral("Segoe UI"), 8, QFont::Bold);
            painter.setFont(bf);
            painter.setPen(Qt::white);
            painter.drawText(badge, Qt::AlignCenter, QString::number(b.order));
        }

        painter.restore();
    }

    painter.end();
    return canvas;
}

}  // namespace mma::core
