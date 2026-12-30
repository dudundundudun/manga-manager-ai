#include "core/image_analysis.hpp"

#include "core/parser.hpp"
#include "core/scanner.hpp"

#include <QBuffer>
#include <QImageReader>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <numeric>

namespace mma::core {

namespace {

constexpr qint64 kMaxPixelArea = 90'000'000;

int medianInt(std::vector<int> values) {
    if (values.empty()) {
        return 0;
    }
    std::sort(values.begin(), values.end());
    const std::size_t mid = values.size() / 2;
    if (values.size() % 2 == 1) {
        return values[mid];
    }
    return (values[mid - 1] + values[mid]) / 2;
}

double medianDouble(std::vector<double> values) {
    if (values.empty()) {
        return 0.0;
    }
    std::sort(values.begin(), values.end());
    const std::size_t mid = values.size() / 2;
    if (values.size() % 2 == 1) {
        return values[mid];
    }
    return 0.5 * (values[mid - 1] + values[mid]);
}

bool isManualColorTag(const QString& tagCf) {
    static const QSet<QString> kColorTags = {
        QStringLiteral("full color"),
        QStringLiteral("full colour"),
        QStringLiteral("color"),
        QStringLiteral("colour"),
        QStringLiteral("colored"),
        QStringLiteral("colorized"),
        QStringLiteral("partial color"),
        QStringLiteral("mixed color"),
        QStringLiteral("monochrome"),
        QStringLiteral("black and white"),
        QStringLiteral("b&w"),
        QStringLiteral("bw"),
        QStringLiteral("grayscale"),
        QStringLiteral("greyscale"),
        QStringLiteral("ч/б"),
        QStringLiteral("чб"),
        QStringLiteral("чёрно-белая"),
        QStringLiteral("черно-белая"),
        QStringLiteral("цветная"),
        QStringLiteral("полноцветная"),
        QStringLiteral("смешанная"),
    };
    return kColorTags.contains(tagCf);
}

bool isManualQualityTag(const QString& tagCf) {
    static const QSet<QString> kQualityTags = {
        QStringLiteral("low quality"),
        QStringLiteral("lq"),
        QStringLiteral("high quality"),
        QStringLiteral("hq"),
        QStringLiteral("hd"),
        QStringLiteral("raw scan"),
        QStringLiteral("низкое качество"),
        QStringLiteral("высокое качество"),
    };
    return kQualityTags.contains(tagCf);
}

struct ChromaStats {
    double strongColorRatio = 0.0;
    double meanChroma = 0.0;
    double chromaSpread = 0.0;
    bool isColor = false;
};

ChromaStats measureImageChroma(const QImage& img) {
    ChromaStats st;
    if (img.isNull() || img.width() <= 0 || img.height() <= 0) {
        return st;
    }

    const QImage rgb = (img.format() == QImage::Format_RGB32) ? img : img.convertToFormat(QImage::Format_RGB32);
    const int w = rgb.width();
    const int h = rgb.height();

    // Trim narrow 4% outer margin when large enough so scanner border artifacts don't trigger false color
    const int mx = (w >= 40) ? (w / 25) : 0;
    const int my = (h >= 40) ? (h / 25) : 0;
    const int x0 = mx;
    const int x1 = std::max(x0 + 1, w - mx);
    const int y0 = my;
    const int y1 = std::max(y0 + 1, h - my);

    // Sample stride keeps runtime sub-millisecond per page
    const int stepX = std::max(1, (x1 - x0) / 160);
    const int stepY = std::max(1, (y1 - y0) / 160);

    qint64 total = 0;
    qint64 strongColor = 0;
    qint64 vividColor = 0;
    double sumDelta = 0.0;
    double sumRg = 0.0;
    double sumGb = 0.0;
    double sumRg2 = 0.0;
    double sumGb2 = 0.0;

    for (int y = y0; y < y1; y += stepY) {
        const QRgb* line = reinterpret_cast<const QRgb*>(rgb.constScanLine(y));
        for (int x = x0; x < x1; x += stepX) {
            const QRgb px = line[x];
            const int r = qRed(px);
            const int g = qGreen(px);
            const int b = qBlue(px);
            const int cmax = std::max({r, g, b});
            const int cmin = std::min({r, g, b});
            const int delta = cmax - cmin;
            const double sat = (cmax > 0) ? (static_cast<double>(delta) / static_cast<double>(cmax)) : 0.0;

            ++total;
            sumDelta += static_cast<double>(delta);
            const double rg = static_cast<double>(r - g);
            const double gb = static_cast<double>(g - b);
            sumRg += rg;
            sumGb += gb;
            sumRg2 += rg * rg;
            sumGb2 += gb * gb;

            if (delta >= 28 && sat >= 0.18 && cmax >= 28) {
                ++strongColor;
            }
            if (delta >= 48 && sat >= 0.30 && cmax >= 40) {
                ++vividColor;
            }
        }
    }

    if (total == 0) {
        return st;
    }

    const double invN = 1.0 / static_cast<double>(total);
    st.strongColorRatio = static_cast<double>(strongColor) * invN;
    st.meanChroma = sumDelta * invN;

    const double meanRg = sumRg * invN;
    const double meanGb = sumGb * invN;
    const double varRg = std::max(0.0, sumRg2 * invN - meanRg * meanRg);
    const double varGb = std::max(0.0, sumGb2 * invN - meanGb * meanGb);
    st.chromaSpread = std::sqrt(varRg + varGb);

    const double vividRatio = static_cast<double>(vividColor) * invN;

    // Real color page: either vivid saturated regions exist (>= 2.5%),
    // OR >= 4% strong chromatic pixels with non-uniform chroma (rejects uniform mild sepia tint!)
    // OR uniform vivid solid-color page (e.g. vivid >= 15%).
    if (vividRatio >= 0.15) {
        st.isColor = true;
    } else if (vividRatio >= 0.025 && st.chromaSpread >= 8.0) {
        st.isColor = true;
    } else if (st.strongColorRatio >= 0.045 && st.chromaSpread >= 10.0) {
        st.isColor = true;
    } else {
        st.isColor = false;
    }
    return st;
}

}  // namespace

QString colorModeLabel(ColorMode mode) {
    switch (mode) {
        case ColorMode::Monochrome:
            return QStringLiteral("Ч/б");
        case ColorMode::Color:
            return QStringLiteral("Цветная");
        case ColorMode::Mixed:
            return QStringLiteral("Смешанная");
        case ColorMode::InsufficientData:
        default:
            return QStringLiteral("Недостаточно данных");
    }
}

DecodedPageImage decodeImageBytes(const QByteArray& rawBytes, int maxDecodeSide) {
    DecodedPageImage out;
    out.fileBytes = rawBytes.size();
    if (rawBytes.isEmpty()) {
        out.error = QStringLiteral("Пустой файл изображения");
        return out;
    }

    QBuffer buf;
    buf.setData(rawBytes);
    if (!buf.open(QIODevice::ReadOnly)) {
        out.error = QStringLiteral("Не удалось открыть буфер изображения");
        return out;
    }

    QImageReader reader(&buf);
    reader.setAutoTransform(true);
    out.format = QString::fromLatin1(reader.format()).toLower();

    QSize rawSize = reader.size();
    if (rawSize.isValid()) {
        const auto xform = reader.transformation();
        if (xform == QImageIOHandler::TransformationRotate90 ||
            xform == QImageIOHandler::TransformationRotate270 ||
            xform == QImageIOHandler::TransformationMirrorAndRotate90 ||
            xform == QImageIOHandler::TransformationFlipAndRotate90) {
            rawSize.transpose();
        }
        if (rawSize.width() <= 0 || rawSize.height() <= 0 ||
            static_cast<qint64>(rawSize.width()) * static_cast<qint64>(rawSize.height()) > kMaxPixelArea) {
            out.error = QStringLiteral("Размер изображения превышает допустимый предел");
            return out;
        }
        out.originalSize = rawSize;

        if (maxDecodeSide > 0 &&
            (rawSize.width() > maxDecodeSide || rawSize.height() > maxDecodeSide)) {
            QSize target = rawSize;
            target.scale(maxDecodeSide, maxDecodeSide, Qt::KeepAspectRatio);
            // QImageReader::setScaledSize expects pre-transform dimensions when rotated
            if (xform == QImageIOHandler::TransformationRotate90 ||
                xform == QImageIOHandler::TransformationRotate270 ||
                xform == QImageIOHandler::TransformationMirrorAndRotate90 ||
                xform == QImageIOHandler::TransformationFlipAndRotate90) {
                target.transpose();
            }
            if (target.width() > 0 && target.height() > 0) {
                reader.setScaledSize(target);
            }
        }
    }

    QImage img = reader.read();
    if (img.isNull()) {
        out.error = reader.errorString().isEmpty()
                        ? QStringLiteral("Не удалось декодировать изображение")
                        : reader.errorString();
        return out;
    }

    if (!out.originalSize.isValid()) {
        if (static_cast<qint64>(img.width()) * static_cast<qint64>(img.height()) > kMaxPixelArea) {
            out.error = QStringLiteral("Размер изображения превышает допустимый предел");
            return out;
        }
        out.originalSize = img.size();
    }

    if (maxDecodeSide > 0 && (img.width() > maxDecodeSide || img.height() > maxDecodeSide)) {
        img = img.scaled(maxDecodeSide, maxDecodeSide, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }

    out.image = img.convertToFormat(QImage::Format_RGB32);
    out.ok = !out.image.isNull();
    if (!out.ok) {
        out.error = QStringLiteral("Не удалось преобразовать изображение в RGB32");
    }
    return out;
}

DecodedPageImage decodePageImage(const Item& item, int pageIndex, int maxDecodeSide) {
    DecodedPageImage out;
    if (item.offline || pageIndex < 0 || static_cast<std::size_t>(pageIndex) >= item.pages.size()) {
        out.error = QStringLiteral("Страница недоступна");
        return out;
    }
    try {
        const Page& page = item.pages[static_cast<std::size_t>(pageIndex)];
        const QByteArray raw = readPageBytes(item.path, page.name, item.isArchive);
        return decodeImageBytes(raw, maxDecodeSide);
    } catch (const std::exception& ex) {
        out.error = QString::fromUtf8(ex.what());
        return out;
    }
}

std::vector<int> selectInternalSampleIndices(int pageCount, int maxSamples) {
    std::vector<int> out;
    if (pageCount <= 0 || maxSamples <= 0) {
        return out;
    }
    if (pageCount <= maxSamples) {
        out.reserve(static_cast<std::size_t>(pageCount));
        for (int i = 0; i < pageCount; ++i) {
            out.push_back(i);
        }
        return out;
    }

    // Skip front cover (index 0) and, when at least `maxSamples` interior pages remain,
    // also skip back cover / credits (index pageCount - 1).
    const int first = 1;
    const int last = (pageCount >= maxSamples + 2) ? (pageCount - 2) : (pageCount - 1);
    const int span = last - first + 1;
    if (span <= maxSamples) {
        for (int i = first; i <= last; ++i) {
            out.push_back(i);
        }
        return out;
    }

    // Pick `maxSamples` evenly spaced indices across [first, last]
    out.reserve(static_cast<std::size_t>(maxSamples));
    for (int k = 0; k < maxSamples; ++k) {
        const int idx =
            (maxSamples == 1)
                ? (first + (last - first) / 2)
                : (first + static_cast<int>(std::llround(
                               static_cast<double>(k) * static_cast<double>(last - first) /
                               static_cast<double>(maxSamples - 1))));
        if (out.empty() || out.back() != idx) {
            out.push_back(idx);
        }
    }
    return out;
}

ScanQualityReport analyzeItemScanQuality(const Item& item, const ImageAnalysisOptions& options) {
    ScanQualityReport rep;
    if (item.offline || item.pages.empty()) {
        rep.colorMode = ColorMode::InsufficientData;
        return rep;
    }

    const std::vector<int> indices =
        selectInternalSampleIndices(static_cast<int>(item.pages.size()), options.maxSamples);
    rep.sampledCount = static_cast<int>(indices.size());

    std::vector<int> widths;
    std::vector<int> heights;
    std::vector<int> shortSides;
    std::vector<int> longSides;
    std::vector<double> megapixels;
    int heavyLossyCount = 0;

    for (int idx : indices) {
        if (options.check) {
            options.check();
        }
        const Page& p = item.pages[static_cast<std::size_t>(idx)];
        PageColorAnalysis pa;
        pa.pageIndex = idx;
        pa.pageName = p.name;

        const DecodedPageImage dec = decodePageImage(item, idx, options.maxDecodeSide);
        if (!dec.ok) {
            pa.readable = false;
            pa.error = dec.error;
            rep.failedCount += 1;
            rep.pages.push_back(std::move(pa));
            continue;
        }

        pa.readable = true;
        pa.width = dec.originalSize.width();
        pa.height = dec.originalSize.height();
        pa.fileBytes = dec.fileBytes;
        pa.format = dec.format;

        const ChromaStats cs = measureImageChroma(dec.image);
        pa.colorPixelRatio = cs.strongColorRatio;
        pa.meanChroma = cs.meanChroma;
        pa.isColor = cs.isColor;

        rep.readableCount += 1;
        if (pa.isColor) {
            rep.colorPageCount += 1;
        } else {
            rep.bwPageCount += 1;
        }

        const int ss = std::min(pa.width, pa.height);
        const int ls = std::max(pa.width, pa.height);
        const double mp = (static_cast<double>(pa.width) * static_cast<double>(pa.height)) / 1'000'000.0;
        widths.push_back(pa.width);
        heights.push_back(pa.height);
        shortSides.push_back(ss);
        longSides.push_back(ls);
        megapixels.push_back(mp);

        if ((pa.format == QLatin1String("jpeg") || pa.format == QLatin1String("jpg") ||
             pa.format == QLatin1String("webp")) &&
            mp >= 0.4 && pa.fileBytes > 0) {
            const double bytesPerMp = static_cast<double>(pa.fileBytes) / mp;
            if (bytesPerMp < 45'000.0) {
                ++heavyLossyCount;
            }
        }

        rep.pages.push_back(std::move(pa));
    }

    if (rep.readableCount == 0) {
        rep.colorMode = ColorMode::InsufficientData;
        rep.qualityScore = 0;
        if (rep.failedCount > 0) {
            rep.lowQuality = true;
            rep.lowQualityReasons.append(QStringLiteral("Не удалось прочитать внутренние страницы"));
        }
        return rep;
    }

    // Color mode classification
    if (rep.colorPageCount == 0) {
        rep.colorMode = ColorMode::Monochrome;
    } else if (rep.bwPageCount == 0) {
        rep.colorMode = ColorMode::Color;
    } else {
        rep.colorMode = ColorMode::Mixed;
    }

    rep.medianWidth = medianInt(widths);
    rep.medianHeight = medianInt(heights);
    rep.medianShortSide = medianInt(shortSides);
    rep.medianLongSide = medianInt(longSides);
    rep.minShortSide = *std::min_element(shortSides.begin(), shortSides.end());
    rep.medianMegapixels = medianDouble(megapixels);

    // Quality evaluation & human-readable low-quality reasons
    int score = 0;
    if (rep.medianShortSide >= 1600) {
        score = 95;
    } else if (rep.medianShortSide >= 1200) {
        score = 85;
    } else if (rep.medianShortSide >= 900) {
        score = 72;
    } else if (rep.medianShortSide >= 750) {
        score = 58;
    } else if (rep.medianShortSide >= 500) {
        score = 38;
    } else {
        score = 18;
    }

    if (rep.medianShortSide < 500) {
        rep.lowQuality = true;
        rep.lowQualityReasons.append(
            QStringLiteral("Очень низкое разрешение (%1×%2)").arg(rep.medianWidth).arg(rep.medianHeight));
    } else if (rep.medianShortSide < 750 || rep.medianLongSide < 1000) {
        rep.lowQuality = true;
        rep.lowQualityReasons.append(
            QStringLiteral("Низкое разрешение (%1×%2)").arg(rep.medianWidth).arg(rep.medianHeight));
    }

    if (heavyLossyCount * 2 >= rep.readableCount && heavyLossyCount > 0) {
        rep.lowQuality = true;
        score = std::max(5, score - 20);
        rep.lowQualityReasons.append(QStringLiteral("Сильное сжатие с потерями"));
    }

    if (rep.failedCount > 0) {
        rep.lowQuality = true;
        score = std::max(5, score - 15 * rep.failedCount);
        rep.lowQualityReasons.append(
            QStringLiteral("Повреждённые страницы (%1 из %2)").arg(rep.failedCount).arg(rep.sampledCount));
    }

    if (shortSides.size() >= 2) {
        const int maxSs = *std::max_element(shortSides.begin(), shortSides.end());
        if (rep.minShortSide > 0 && static_cast<double>(maxSs) / static_cast<double>(rep.minShortSide) > 2.2) {
            score = std::max(5, score - 8);
            rep.lowQualityReasons.append(QStringLiteral("Нестабильное разрешение страниц"));
        }
    }

    rep.qualityScore = std::clamp(score, 1, 100);
    return rep;
}

QStringList detectedScanTags(const ScanQualityReport& report, bool includeLowQualityTag) {
    QStringList out;
    switch (report.colorMode) {
        case ColorMode::Color:
            out.append(QStringLiteral("full color"));
            break;
        case ColorMode::Monochrome:
            out.append(QStringLiteral("monochrome"));
            break;
        case ColorMode::Mixed:
            out.append(QStringLiteral("partial color"));
            break;
        case ColorMode::InsufficientData:
        default:
            break;
    }
    if (includeLowQualityTag && report.lowQuality && report.colorMode != ColorMode::InsufficientData) {
        out.append(QStringLiteral("low quality"));
    }
    return normalizeTags(out);
}

QStringList mergeScanTagsPreservingManual(const QString& existingManualTags,
                                          const ScanQualityReport& report,
                                          bool includeLowQualityTag) {
    const QStringList manual = normalizeTags(existingManualTags);
    bool hasManualColor = false;
    bool hasManualQuality = false;
    for (const QString& t : manual) {
        const QString cf = casefold(t);
        if (isManualColorTag(cf)) {
            hasManualColor = true;
        }
        if (isManualQualityTag(cf)) {
            hasManualQuality = true;
        }
    }

    QStringList merged = manual;
    const QStringList detected = detectedScanTags(report, includeLowQualityTag);
    for (const QString& dt : detected) {
        const QString cf = casefold(dt);
        if (isManualColorTag(cf) && hasManualColor) {
            continue;
        }
        if (isManualQualityTag(cf) && hasManualQuality) {
            continue;
        }
        merged.append(dt);
    }
    return normalizeTags(merged);
}

QStringList applyScanAnalysisTagsToStore(Store& store,
                                         const QString& uid,
                                         const ScanQualityReport& report,
                                         bool includeLowQualityTag) {
    const std::optional<WorkMeta> existing = store.getWorkMeta(uid);
    const QString currentTags = existing.has_value() ? existing->tags : QString();
    const QStringList merged = mergeScanTagsPreservingManual(currentTags, report, includeLowQualityTag);

    WorkMetaPatch patch;
    patch.tagsList = merged;
    store.saveWorkMeta(uid, patch);
    return merged;
}

}  // namespace mma::core
