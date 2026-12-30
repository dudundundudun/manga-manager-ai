#include "core/style_search.hpp"

#include "core/diagnostics.hpp"
#include "core/image_analysis.hpp"
#include "core/visual_similarity.hpp"
#include "core/win_paths.hpp"

#include <QFileInfo>

#include <algorithm>
#include <cmath>
#include <map>

namespace mma::core {
namespace {

QString styleFeatureKey(const QString& uid) {
    return QStringLiteral("siglip2.feat.%1").arg(uid);
}

QList<int> expectedInternalPages(const Item& item, int maxSamplePages) {
    const auto vec = selectInternalSampleIndices(static_cast<int>(item.pages.size()), std::max(1, maxSamplePages));
    QList<int> out;
    out.reserve(static_cast<qsizetype>(vec.size()));
    for (int idx : vec) out.append(idx);
    return out;
}

std::vector<float> l2Normalize(std::vector<float> v) {
    double sumSq = 0.0;
    for (float x : v) sumSq += static_cast<double>(x) * static_cast<double>(x);
    const double norm = std::sqrt(sumSq);
    if (norm <= 1e-12) return v;
    const float inv = static_cast<float>(1.0 / norm);
    for (float& x : v) x *= inv;
    return v;
}

bool hasExactPageContentMatch(const Item& a, const Item& b) {
    if (a.uid == b.uid) return true;
    if (!a.digest.isEmpty() && !b.digest.isEmpty() && !a.digest.startsWith(QLatin1String("meta:")) &&
        !b.digest.startsWith(QLatin1String("meta:")) && a.digest == b.digest) {
        return true;
    }
    if (a.pages.empty() || a.pages.size() != b.pages.size()) return false;
    bool allHashed = true;
    bool allSameHash = true;
    for (std::size_t i = 0; i < a.pages.size(); ++i) {
        if (a.pages[i].size != b.pages[i].size) return false;
        if (a.pages[i].digest.isEmpty() || b.pages[i].digest.isEmpty()) {
            allHashed = false;
        } else if (a.pages[i].digest != b.pages[i].digest) {
            allSameHash = false;
        }
    }
    if (allHashed) return allSameHash;
    return false;
}

bool isVisualCopyOfQuery(const ItemVisualSignature& querySig,
                         const Item& cand,
                         int maxInternalSamples,
                         const std::function<void()>& check) {
    if (cand.offline || cand.pages.empty()) return false;
    const ItemVisualSignature candSig =
        computeItemVisualSignature(cand, std::max(2, maxInternalSamples), /*includeQuality=*/false, check);
    VisualSimilarityOptions vOpts;
    vOpts.includeCoverOnly = false;  // Cover-only match is NOT a copy of the work!
    vOpts.maxInternalSamples = std::max(2, maxInternalSamples);
    vOpts.check = check;
    const auto matches = findSimilarEditionsFromSignatures({querySig, candSig}, vOpts);
    for (const auto& m : matches) {
        if (m.level == SimilarMatchLevel::StrongEditionMatch ||
            m.level == SimilarMatchLevel::InternalPagesMatch) {
            return true;
        }
    }
    return false;
}

std::optional<StyleFeatureRecord> computeWorkStyleFeature(const Item& item,
                                                          const QString& modelFingerprint,
                                                          int maxSamplePages,
                                                          const SiglipEmbedPageFn& embedFn,
                                                          const std::function<void()>& check) {
    if (item.offline || item.pages.empty() || !embedFn) return std::nullopt;
    const QList<int> pageIndices = expectedInternalPages(item, maxSamplePages);
    if (pageIndices.empty()) return std::nullopt;

    std::vector<double> accum;
    int validPages = 0;
    for (int pageIdx : pageIndices) {
        if (check) check();
        const DecodedPageImage decoded = decodePageImage(item, pageIdx, kSiglip2InputSize * 2);
        if (!decoded.ok || decoded.image.isNull()) continue;
        const std::vector<float> tensor = preprocessSiglip2Image(decoded.image, kSiglip2InputSize);
        if (tensor.empty()) continue;

        std::vector<float> emb = embedFn(tensor, kSiglip2InputSize, check);
        if (emb.empty()) continue;
        emb = l2Normalize(std::move(emb));

        if (accum.empty()) {
            accum.assign(emb.size(), 0.0);
        } else if (accum.size() != emb.size()) {
            throw diag::AppError("Размерность векторов SigLIP 2 не совпадает между страницами.");
        }
        for (std::size_t i = 0; i < emb.size(); ++i) {
            accum[i] += static_cast<double>(emb[i]);
        }
        ++validPages;
    }

    if (validPages == 0 || accum.empty()) return std::nullopt;

    std::vector<float> meanVec(accum.size());
    const double inv = 1.0 / static_cast<double>(validPages);
    for (std::size_t i = 0; i < accum.size(); ++i) {
        meanVec[i] = static_cast<float>(accum[i] * inv);
    }

    StyleFeatureRecord rec;
    rec.schema = kSiglipFeatureSchemaVersion;
    rec.uid = item.uid;
    rec.modelFingerprint = modelFingerprint;
    rec.itemDigest = item.digest;
    rec.pageCount = static_cast<int>(item.pages.size());
    rec.sampledPages = pageIndices;
    rec.embedding = l2Normalize(std::move(meanVec));
    return rec;
}

}  // namespace

JsonObject StyleFeatureRecord::toJson() const {
    JsonArray pagesArr;
    for (int p : sampledPages) pagesArr.emplace_back(p);
    JsonArray vecArr;
    vecArr.reserve(embedding.size());
    for (float x : embedding) vecArr.emplace_back(static_cast<double>(x));
    return JsonObject{
        {QStringLiteral("schema"), schema},
        {QStringLiteral("uid"), uid},
        {QStringLiteral("model_fp"), modelFingerprint},
        {QStringLiteral("item_digest"), itemDigest},
        {QStringLiteral("page_count"), pageCount},
        {QStringLiteral("sampled_pages"), std::move(pagesArr)},
        {QStringLiteral("dim"), static_cast<int>(embedding.size())},
        {QStringLiteral("vector"), std::move(vecArr)},
    };
}

std::optional<StyleFeatureRecord> StyleFeatureRecord::fromJson(const JsonValue& val) {
    if (!val.isObject()) return std::nullopt;
    const auto& obj = val.asObject();
    StyleFeatureRecord rec;
    rec.schema = static_cast<int>(obj.value(u"schema").toInt64(0));
    rec.uid = obj.value(u"uid").toString();
    rec.modelFingerprint = obj.value(u"model_fp").toString();
    rec.itemDigest = obj.value(u"item_digest").toString();
    rec.pageCount = static_cast<int>(obj.value(u"page_count").toInt64(0));
    if (rec.schema != kSiglipFeatureSchemaVersion || rec.uid.isEmpty()) return std::nullopt;

    if (const JsonValue* pv = obj.find(u"sampled_pages"); pv && pv->isArray()) {
        for (const JsonValue& x : pv->asArray()) {
            rec.sampledPages.append(static_cast<int>(x.toInt64(-1)));
        }
    }
    const int dim = static_cast<int>(obj.value(u"dim").toInt64(0));
    if (const JsonValue* vv = obj.find(u"vector"); vv && vv->isArray()) {
        rec.embedding.reserve(vv->asArray().size());
        for (const JsonValue& x : vv->asArray()) {
            rec.embedding.push_back(static_cast<float>(x.toDouble(0.0)));
        }
    }
    if (dim <= 0 || static_cast<int>(rec.embedding.size()) != dim) return std::nullopt;
    return rec;
}

QString siglip2ModelDir(const QString& moduleDir) {
    return normalizeWinPath(winJoinPath(smartVisionModelsDir(moduleDir), QStringLiteral("siglip2")));
}

std::vector<float> preprocessSiglip2Image(const QImage& image, int targetSize) {
    if (image.isNull() || targetSize <= 0) return {};
    const QImage rgb = image.convertToFormat(QImage::Format_RGB32);
    const QImage scaled =
        (rgb.width() == targetSize && rgb.height() == targetSize)
            ? rgb
            : rgb.scaled(targetSize, targetSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);

    const std::size_t plane = static_cast<std::size_t>(targetSize) * static_cast<std::size_t>(targetSize);
    std::vector<float> tensor(3U * plane);
    constexpr float kInvHalf = 1.0f / 127.5f;
    for (int y = 0; y < targetSize; ++y) {
        const auto* row = reinterpret_cast<const QRgb*>(scaled.constScanLine(y));
        const std::size_t rowOff = static_cast<std::size_t>(y) * static_cast<std::size_t>(targetSize);
        for (int x = 0; x < targetSize; ++x) {
            const QRgb px = row[x];
            const std::size_t idx = rowOff + static_cast<std::size_t>(x);
            // SigLIP 2 standard normalization: (pixel / 255 - 0.5) / 0.5 in RGB CHW order.
            tensor[0U * plane + idx] = static_cast<float>(qRed(px)) * kInvHalf - 1.0f;
            tensor[1U * plane + idx] = static_cast<float>(qGreen(px)) * kInvHalf - 1.0f;
            tensor[2U * plane + idx] = static_cast<float>(qBlue(px)) * kInvHalf - 1.0f;
        }
    }
    return tensor;
}

double cosineSimilarity(const std::vector<float>& a, const std::vector<float>& b) noexcept {
    if (a.empty() || a.size() != b.size()) return 0.0;
    double dot = 0.0, na = 0.0, nb = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const double va = static_cast<double>(a[i]);
        const double vb = static_cast<double>(b[i]);
        dot += va * vb;
        na += va * va;
        nb += vb * vb;
    }
    const double denom = std::sqrt(na) * std::sqrt(nb);
    if (denom <= 1e-12) return 0.0;
    return std::clamp(dot / denom, -1.0, 1.0);
}

SiglipModelAvailability checkSiglip2Availability(const QString& moduleDir,
                                                 const SmartVisionConfig& svCfg,
                                                 const std::function<void()>& check) {
    SiglipModelAvailability avail;
    avail.modelDir = siglip2ModelDir(moduleDir);

    const auto svStatus = probeSmartVisionCapabilities(moduleDir, svCfg, check);
    if (!svStatus.ready) {
        avail.reason = !svStatus.error.isEmpty() ? svStatus.error : svStatus.summary;
        return avail;
    }
    avail.activeProvider = svStatus.activeProvider;

    const QString visionPath = winJoinPath(avail.modelDir, QStringLiteral("vision_model.onnx"));
    const QString fallbackPath = winJoinPath(avail.modelDir, QStringLiteral("model.onnx"));
    if (QFileInfo::exists(toWinLongPath(visionPath))) {
        avail.modelPath = visionPath;
    } else if (QFileInfo::exists(toWinLongPath(fallbackPath))) {
        avail.modelPath = fallbackPath;
    } else {
        avail.reason = QStringLiteral("Локальная модель SigLIP 2 (vision_model.onnx) не установлена.");
        return avail;
    }

    const QFileInfo fi(toWinLongPath(avail.modelPath));
    if (!fi.isFile() || fi.size() <= 0) {
        avail.reason = QStringLiteral("Файл модели SigLIP 2 пуст или повреждён.");
        return avail;
    }

    qint64 modelSize = 0;
    const QString sha = sha256FileHex(avail.modelPath, &modelSize, check);
    avail.modelFingerprint = QStringLiteral("siglip2:%1:%2").arg(sha.left(16)).arg(modelSize);
    avail.ready = true;
    avail.reason = QStringLiteral("SigLIP 2 готов офлайн (%1)").arg(avail.activeProvider);
    return avail;
}

std::optional<StyleFeatureRecord> loadStyleFeature(Store& store, const QString& uid) {
    if (uid.isEmpty()) return std::nullopt;
    return StyleFeatureRecord::fromJson(store.getOr(styleFeatureKey(uid), {}));
}

bool isStyleFeatureStale(const std::optional<StyleFeatureRecord>& cached,
                         const Item& item,
                         const QString& modelFingerprint,
                         int maxSamplePages) {
    if (!cached.has_value()) return true;
    if (cached->schema != kSiglipFeatureSchemaVersion) return true;
    if (cached->uid != item.uid) return true;
    if (cached->modelFingerprint != modelFingerprint) return true;
    if (cached->itemDigest != item.digest) return true;
    if (cached->pageCount != static_cast<int>(item.pages.size())) return true;
    if (cached->sampledPages != expectedInternalPages(item, maxSamplePages)) return true;
    if (cached->embedding.empty()) return true;
    return false;
}

StyleIndexStats indexSiglip2Features(Store& store,
                                     const QString& moduleDir,
                                     const std::vector<Item>& items,
                                     const StyleSearchOptions& options,
                                     const std::function<void()>& check,
                                     const SiglipEmbedPageFn& embedFn,
                                     QString* errorOut,
                                     QString* providerOut) {
    StyleIndexStats stats;
    stats.totalItems = static_cast<int>(items.size());

    const auto avail = checkSiglip2Availability(moduleDir, loadSmartVisionConfig(store), check);
    if (!avail.ready) {
        if (errorOut) *errorOut = avail.reason;
        return stats;
    }
    if (providerOut) *providerOut = avail.activeProvider;

    for (const Item& item : items) {
        if (check) check();
        if (item.uid.isEmpty() || item.offline || item.pages.empty()) {
            ++stats.skippedUnavailable;
            continue;
        }
        const auto cached = loadStyleFeature(store, item.uid);
        const bool stale = options.forceRecompute ||
                           isStyleFeatureStale(cached, item, avail.modelFingerprint, options.maxSamplePages);
        if (!stale) {
            ++stats.reusedCached;
            continue;
        }
        if (!embedFn) {
            if (errorOut) {
                *errorOut = QStringLiteral(
                    "Исполнитель инференса SigLIP 2 не подключён в текущем пакете ONNX Runtime.");
            }
            return stats;
        }
        const auto computed =
            computeWorkStyleFeature(item, avail.modelFingerprint, options.maxSamplePages, embedFn, check);
        if (!computed.has_value()) {
            ++stats.skippedUnavailable;
            continue;
        }
        store.set(styleFeatureKey(item.uid), computed->toJson());
        if (cached.has_value()) {
            ++stats.recomputedStale;
        } else {
            ++stats.indexedNew;
        }
    }
    return stats;
}

StyleSearchResult findSimilarStyleWorks(Store& store,
                                        const QString& moduleDir,
                                        const Item& queryItem,
                                        const std::vector<Item>& libraryItems,
                                        const StyleSearchOptions& options,
                                        const std::function<void()>& check,
                                        const SiglipEmbedPageFn& embedFn) {
    StyleSearchResult result;
    if (queryItem.uid.isEmpty() || queryItem.offline || queryItem.pages.empty()) {
        result.error = QStringLiteral("Выбранная работа недоступна или не содержит страниц.");
        return result;
    }

    // Ensure queryItem is included in indexing alongside libraryItems.
    std::vector<Item> allToIndex;
    allToIndex.reserve(libraryItems.size() + 1);
    bool queryInList = false;
    for (const Item& it : libraryItems) {
        if (it.uid == queryItem.uid) queryInList = true;
        allToIndex.push_back(it);
    }
    if (!queryInList) {
        allToIndex.push_back(queryItem);
    }

    QString indexErr;
    QString provider;
    result.stats = indexSiglip2Features(store, moduleDir, allToIndex, options, check, embedFn, &indexErr, &provider);
    result.activeProvider = provider;
    if (!indexErr.isEmpty()) {
        result.error = indexErr;
        return result;
    }

    const auto queryFeat = loadStyleFeature(store, queryItem.uid);
    if (!queryFeat.has_value()) {
        result.error = QStringLiteral("Не удалось вычислить признаки рисовки для выбранной работы.");
        return result;
    }

    // Precompute query visual signature once for C10 duplicate-edition filtering.
    std::optional<ItemVisualSignature> queryVisualSig;
    if (options.excludeVisualCopies) {
        queryVisualSig = computeItemVisualSignature(
            queryItem, std::max(2, options.maxSamplePages), /*includeQuality=*/false, check);
    }

    for (const Item& cand : libraryItems) {
        if (check) check();
        if (cand.uid.isEmpty() || cand.offline || cand.pages.empty()) continue;

        // 1. Exclude current work itself and exact byte/digest copies (C07).
        if (cand.uid == queryItem.uid) continue;
        if (hasExactPageContentMatch(queryItem, cand)) {
            ++result.excludedCopiesCount;
            continue;
        }

        // 2. Exclude visual copies / alternate translations / recompressed editions of the same work (C10).
        if (queryVisualSig.has_value() &&
            isVisualCopyOfQuery(*queryVisualSig, cand, options.maxSamplePages, check)) {
            ++result.excludedCopiesCount;
            continue;
        }

        const auto candFeat = loadStyleFeature(store, cand.uid);
        if (!candFeat.has_value()) continue;

        const double sim = cosineSimilarity(queryFeat->embedding, candFeat->embedding);
        if (sim < options.minSimilarity) continue;

        SimilarStyleHit hit;
        hit.item = cand;
        hit.similarity = sim;
        QStringList pageNums;
        for (int p : candFeat->sampledPages) {
            hit.sampledPages1Based.append(p + 1);
            pageNums.append(QString::number(p + 1));
        }
        hit.previewPageIndex = !candFeat->sampledPages.isEmpty() ? candFeat->sampledPages.first() : 0;
        const int pct = static_cast<int>(std::round(std::clamp(sim, 0.0, 1.0) * 100.0));
        hit.reason = QStringLiteral("Сходство рисовки: %1% · внутр. стр. %2%3")
                         .arg(pct)
                         .arg(pageNums.join(QStringLiteral(", ")),
                              provider.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(provider));
        result.hits.push_back(std::move(hit));
    }

    std::sort(result.hits.begin(), result.hits.end(), [](const SimilarStyleHit& a, const SimilarStyleHit& b) {
        if (std::abs(a.similarity - b.similarity) > 1e-9) return a.similarity > b.similarity;
        if (a.item.title != b.item.title) return a.item.title < b.item.title;
        return a.item.uid < b.item.uid;
    });

    if (options.maxResults > 0 && static_cast<int>(result.hits.size()) > options.maxResults) {
        result.hits.resize(static_cast<std::size_t>(options.maxResults));
    }

    result.ok = true;
    return result;
}

}  // namespace mma::core
