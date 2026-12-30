#include "core/visual_similarity.hpp"

#include "core/parser.hpp"
#include "core/search.hpp"
#include "core/win_paths.hpp"

#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <numeric>
#include <tuple>

namespace mma::core {

namespace {

constexpr auto kRxUnicodeCI =
    QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption;

constexpr int kDctSize = 32;
constexpr int kDctLow = 8;

const std::array<std::array<double, kDctSize>, kDctLow>& dctCosTable() {
    static const auto table = []() {
        std::array<std::array<double, kDctSize>, kDctLow> t{};
        constexpr double kPi = 3.14159265358979323846;
        for (int u = 0; u < kDctLow; ++u) {
            const double alpha = (u == 0) ? std::sqrt(1.0 / kDctSize) : std::sqrt(2.0 / kDctSize);
            for (int x = 0; x < kDctSize; ++x) {
                t[static_cast<std::size_t>(u)][static_cast<std::size_t>(x)] =
                    alpha * std::cos((kPi * (2.0 * x + 1.0) * u) / (2.0 * kDctSize));
            }
        }
        return t;
    }();
    return table;
}

QString collectItemSignalText(const Item& item, const WorkMeta* meta) {
    QStringList parts;
    parts.append(item.path);
    parts.append(winFileName(item.path));
    parts.append(item.title);
    parts.append(item.translator);
    parts.append(item.marker);
    parts.append(item.releaseSource);
    const QStringList tags = itemTags(item, meta);
    if (!tags.isEmpty()) {
        parts.append(tags.join(QLatin1Char(' ')));
    }
    if (meta != nullptr) {
        if (!meta->note.isEmpty()) parts.append(meta->note);
        if (!meta->titleJp.isEmpty()) parts.append(meta->titleJp);
    }
    for (const QString& fld : {QStringLiteral("Notes"), QStringLiteral("ScanInformation"), QStringLiteral("Tags")}) {
        const QString v = item.xml.value(fld).toString();
        if (!v.isEmpty()) parts.append(v);
    }
    return parts.join(QLatin1Char(' '));
}

bool hasDigitalSignal(const QString& text) {
    static const QRegularExpression re(
        QStringLiteral(R"(\b(?:digital|dl[\s_-]?ban|e-?book|web[\s_-]?dl|fakku|irodori|kobo)\b|DL版|デジタル|電子版)"),
        kRxUnicodeCI);
    return re.match(text).hasMatch();
}

bool hasPhysicalScanSignal(const QString& text) {
    static const QRegularExpression re(
        QStringLiteral(R"(\b(?:raw[\s_-]?scan|paper[\s_-]?scan|magazine[\s_-]?scan|scanned|scan)\b|スキャン|雑誌)"),
        kRxUnicodeCI);
    return re.match(text).hasMatch();
}

bool hasDecensoredSignal(const QString& text) {
    static const QRegularExpression re(
        QStringLiteral(R"(\b(?:decensored|uncensored|unmosaic|no[\s_-]?mosaic)\b|無修正)"),
        kRxUnicodeCI);
    return re.match(text).hasMatch();
}

bool hasMtlSignal(const QString& text) {
    static const QRegularExpression re(
        QStringLiteral(
            R"(\b(?:mtl|machine[\s_-]?translat\w*|ai[\s_-]?translat\w*|deepl|google[\s_-]?translate|auto[\s_-]?tl)\b|)"
            R"(машинн\w*\s+перевод|нейроперевод|автоперевод)"),
        kRxUnicodeCI);
    return re.match(text).hasMatch();
}

bool hasOldLocalSignal(const Item& item) {
    static const QRegularExpression re(QStringLiteral(R"(_old_local\b)"), kRxUnicodeCI);
    return re.match(item.path).hasMatch() || re.match(item.title).hasMatch();
}

QString resolveManualChoiceUid(const std::vector<Item>& candidates,
                               const VersionRankingOptions& options) {
    auto containsUid = [&](const QString& uid) -> bool {
        if (uid.isEmpty()) return false;
        return std::any_of(candidates.begin(), candidates.end(),
                           [&](const Item& it) { return it.uid == uid; });
    };

    if (containsUid(options.manualChoiceUid)) {
        return options.manualChoiceUid;
    }

    if (options.decisions != nullptr) {
        if (!options.groupKey.isEmpty()) {
            const auto pinIt = options.decisions->constFind({QStringLiteral("pin_version"), options.groupKey});
            if (pinIt != options.decisions->constEnd() && pinIt->isString()) {
                const QString uid = pinIt->toString();
                if (containsUid(uid)) {
                    return uid;
                }
            }
        }
        if (!options.slotSid.isEmpty()) {
            const auto chIt = options.decisions->constFind({QStringLiteral("choice"), options.slotSid});
            if (chIt != options.decisions->constEnd()) {
                if (chIt->isArray() && !chIt->asArray().empty()) {
                    const QString uid = chIt->asArray()[0].toString();
                    if (containsUid(uid)) {
                        return uid;
                    }
                } else if (chIt->isString()) {
                    const QString uid = chIt->toString();
                    if (containsUid(uid)) {
                        return uid;
                    }
                }
            }
        }
    }

    return {};
}

}  // namespace

std::uint64_t computeDHash64(const QImage& image) {
    if (image.isNull() || image.width() <= 0 || image.height() <= 0) {
        return 0;
    }
    const QImage gray = image.convertToFormat(QImage::Format_Grayscale8)
                            .scaled(9, 8, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    std::uint64_t hash = 0;
    int bit = 0;
    for (int y = 0; y < 8; ++y) {
        const uchar* row = gray.constScanLine(y);
        for (int x = 0; x < 8; ++x) {
            if (row[x] > row[x + 1]) {
                hash |= (std::uint64_t{1} << bit);
            }
            ++bit;
        }
    }
    return hash;
}

std::uint64_t computePHash64(const QImage& image) {
    if (image.isNull() || image.width() <= 0 || image.height() <= 0) {
        return 0;
    }
    const QImage gray = image.convertToFormat(QImage::Format_Grayscale8)
                            .scaled(kDctSize, kDctSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    const auto& cosT = dctCosTable();

    // Separable 2D DCT: first transform each of the 32 rows into 8 low-frequency columns
    std::array<std::array<double, kDctLow>, kDctSize> tmp{};
    for (int y = 0; y < kDctSize; ++y) {
        const uchar* row = gray.constScanLine(y);
        for (int v = 0; v < kDctLow; ++v) {
            double sum = 0.0;
            const auto& cRow = cosT[static_cast<std::size_t>(v)];
            for (int x = 0; x < kDctSize; ++x) {
                sum += static_cast<double>(row[x]) * cRow[static_cast<std::size_t>(x)];
            }
            tmp[static_cast<std::size_t>(y)][static_cast<std::size_t>(v)] = sum;
        }
    }

    // Then transform each of the 8 columns into 8 low-frequency rows -> 8x8 DCT block
    std::array<double, 64> dct{};
    for (int u = 0; u < kDctLow; ++u) {
        const auto& cCol = cosT[static_cast<std::size_t>(u)];
        for (int v = 0; v < kDctLow; ++v) {
            double sum = 0.0;
            for (int y = 0; y < kDctSize; ++y) {
                sum += tmp[static_cast<std::size_t>(y)][static_cast<std::size_t>(v)] *
                       cCol[static_cast<std::size_t>(y)];
            }
            dct[static_cast<std::size_t>(u * kDctLow + v)] = sum;
        }
    }

    // Median of the 63 AC coefficients (skip DC at index 0)
    std::array<double, 63> ac{};
    for (std::size_t i = 1; i < 64; ++i) {
        ac[i - 1] = dct[i];
    }
    std::sort(ac.begin(), ac.end());
    const double median = ac[31];

    std::uint64_t hash = 0;
    for (std::size_t i = 0; i < 64; ++i) {
        if (i == 0) {
            // Keep bit 0 stable (0) so brightness shifts never flip the DC bit
            continue;
        }
        if (dct[i] > median) {
            hash |= (std::uint64_t{1} << i);
        }
    }
    return hash;
}

VisualFingerprint computeImageFingerprint(const QImage& image) {
    VisualFingerprint fp;
    if (image.isNull() || image.width() <= 0 || image.height() <= 0) {
        return fp;
    }
    fp.dhash = computeDHash64(image);
    fp.phash = computePHash64(image);
    fp.valid = true;
    return fp;
}

int hammingDistance64(std::uint64_t a, std::uint64_t b) noexcept {
    return std::popcount(a ^ b);
}

int combinedVisualDistance(const VisualFingerprint& a, const VisualFingerprint& b) noexcept {
    if (!a.valid || !b.valid) {
        return 64;
    }
    const int d = hammingDistance64(a.dhash, b.dhash);
    const int p = hammingDistance64(a.phash, b.phash);
    // Require both spatial gradient (dHash) and DCT frequency structure (pHash) to stay consistent
    // so sparse/flat manga pages with many equal adjacent pixels cannot false-match on dHash alone.
    return (d + p + 1) / 2;
}

ItemVisualSignature computeItemVisualSignature(const Item& item,
                                               int maxInternalSamples,
                                               bool includeQuality,
                                               const std::function<void()>& check) {
    ItemVisualSignature sig;
    sig.uid = item.uid;
    sig.path = item.path;
    if (item.offline || item.pages.empty()) {
        return sig;
    }

    if (check) {
        check();
    }

    // 1. Cover fingerprint (page 0)
    const DecodedPageImage coverDec = decodePageImage(item, 0, 256);
    if (coverDec.ok) {
        sig.cover = computeImageFingerprint(coverDec.image);
    }

    // 2. Internal pages fingerprints
    const std::vector<int> internalIndices =
        selectInternalSampleIndices(static_cast<int>(item.pages.size()), maxInternalSamples);
    sig.internalPages.reserve(internalIndices.size());
    for (int idx : internalIndices) {
        if (check) {
            check();
        }
        PageVisualHash pvh;
        pvh.pageIndex = idx;
        pvh.pageName = item.pages[static_cast<std::size_t>(idx)].name;
        if (idx == 0 && sig.cover.valid) {
            pvh.fp = sig.cover;
        } else {
            const DecodedPageImage dec = decodePageImage(item, idx, 256);
            if (dec.ok) {
                pvh.fp = computeImageFingerprint(dec.image);
            }
        }
        if (pvh.fp.valid) {
            sig.internalPages.push_back(std::move(pvh));
        }
    }

    if (includeQuality) {
        ImageAnalysisOptions qOpts;
        qOpts.maxSamples = maxInternalSamples;
        qOpts.check = check;
        sig.quality = analyzeItemScanQuality(item, qOpts);
    }
    return sig;
}

QString similarMatchLevelLabel(SimilarMatchLevel level) {
    switch (level) {
        case SimilarMatchLevel::StrongEditionMatch:
            return QStringLiteral("Совпадают обложка и внутренние страницы");
        case SimilarMatchLevel::InternalPagesMatch:
            return QStringLiteral("Совпадают внутренние страницы (обложки отличаются)");
        case SimilarMatchLevel::CoverOnlyCandidate:
        default:
            return QStringLiteral("Совпадает только обложка (требует проверки)");
    }
}

std::vector<SimilarEditionCandidate> findSimilarEditionsFromSignatures(
    const std::vector<ItemVisualSignature>& signatures,
    const VisualSimilarityOptions& options) {
    std::vector<SimilarEditionCandidate> out;
    const std::size_t n = signatures.size();
    for (std::size_t i = 0; i < n; ++i) {
        if (options.check) {
            options.check();
        }
        const ItemVisualSignature& a = signatures[i];
        for (std::size_t j = i + 1; j < n; ++j) {
            const ItemVisualSignature& b = signatures[j];
            if (a.uid == b.uid) {
                continue;
            }

            const bool bothCoverValid = a.cover.valid && b.cover.valid;
            const int coverD = bothCoverValid ? hammingDistance64(a.cover.dhash, b.cover.dhash) : 64;
            const int coverP = bothCoverValid ? hammingDistance64(a.cover.phash, b.cover.phash) : 64;
            const int coverBest = bothCoverValid ? combinedVisualDistance(a.cover, b.cover) : 64;
            const bool coverMatched = bothCoverValid && (coverBest <= options.maxCoverDistance);

            // Cross-match internal pages (tolerates page-offset shifts from title/credits inserts)
            // Exclude index 0 from internal corroboration when both items have non-cover internal pages,
            // so a 1-page cover match doesn't falsely double-count as an internal page match.
            std::vector<const PageVisualHash*> intA;
            std::vector<const PageVisualHash*> intB;
            for (const auto& p : a.internalPages) {
                if (p.pageIndex > 0) intA.push_back(&p);
            }
            for (const auto& p : b.internalPages) {
                if (p.pageIndex > 0) intB.push_back(&p);
            }

            int matchedInternal = 0;
            int bestInternal = 64;
            double sumMatchedDist = 0.0;
            const int comparedInternal = static_cast<int>(std::min(intA.size(), intB.size()));

            if (!intA.empty() && !intB.empty()) {
                for (const PageVisualHash* pa : intA) {
                    int bestForPage = 64;
                    for (const PageVisualHash* pb : intB) {
                        const int dist = combinedVisualDistance(pa->fp, pb->fp);
                        if (dist < bestForPage) {
                            bestForPage = dist;
                        }
                    }
                    if (bestForPage < bestInternal) {
                        bestInternal = bestForPage;
                    }
                    if (bestForPage <= options.maxInternalDistance) {
                        ++matchedInternal;
                        sumMatchedDist += static_cast<double>(bestForPage);
                    }
                }
            }

            const double matchRatio =
                (comparedInternal > 0)
                    ? (static_cast<double>(matchedInternal) / static_cast<double>(comparedInternal))
                    : 0.0;
            const double meanDist =
                (matchedInternal > 0) ? (sumMatchedDist / static_cast<double>(matchedInternal)) : 64.0;

            const bool strongInternal =
                (matchedInternal >= 2) || (matchedInternal >= 1 && comparedInternal <= 2 && matchRatio >= 0.5);

            SimilarEditionCandidate cand;
            cand.uidA = a.uid;
            cand.uidB = b.uid;
            cand.pathA = a.path;
            cand.pathB = b.path;
            cand.coverDHashDist = coverD;
            cand.coverPHashDist = coverP;
            cand.coverBestDist = coverBest;
            cand.matchedInternalPages = matchedInternal;
            cand.comparedInternalPages = comparedInternal;
            cand.bestInternalDist = bestInternal;
            cand.meanInternalDist = meanDist;

            if (coverMatched && (strongInternal || (comparedInternal == 0 && coverBest <= 8))) {
                cand.level = SimilarMatchLevel::StrongEditionMatch;
                cand.confidence = (matchedInternal >= 2 || coverBest <= 6) ? QStringLiteral("high")
                                                                           : QStringLiteral("medium");
                cand.coverOnly = false;
                cand.reason = QStringLiteral("Совпали обложка (расстояние %1) и внутренние страницы (%2 из %3)")
                                  .arg(coverBest)
                                  .arg(matchedInternal)
                                  .arg(comparedInternal);
                out.push_back(std::move(cand));
            } else if (!coverMatched && strongInternal && meanDist <= 10.0 && matchRatio >= 0.5) {
                cand.level = SimilarMatchLevel::InternalPagesMatch;
                cand.confidence = (matchedInternal >= 2 && meanDist <= 6.0) ? QStringLiteral("high")
                                                                            : QStringLiteral("medium");
                cand.coverOnly = false;
                cand.reason = QStringLiteral("Совпали внутренние страницы (%1 из %2, ср. расстояние %3), обложки разные")
                                  .arg(matchedInternal)
                                  .arg(comparedInternal)
                                  .arg(QString::number(meanDist, 'f', 1));
                out.push_back(std::move(cand));
            } else if (options.includeCoverOnly && bothCoverValid &&
                       coverBest <= options.maxCoverOnlyDistance) {
                cand.level = SimilarMatchLevel::CoverOnlyCandidate;
                cand.confidence = QStringLiteral("low");
                cand.coverOnly = true;
                cand.reason =
                    QStringLiteral("Совпала только обложка (расстояние %1), внутренние страницы отличаются — нужна проверка")
                        .arg(coverBest);
                out.push_back(std::move(cand));
            }
        }
    }

    std::sort(out.begin(), out.end(), [](const SimilarEditionCandidate& a, const SimilarEditionCandidate& b) {
        return std::tuple{static_cast<int>(a.level), -a.matchedInternalPages, a.coverBestDist, a.uidA, a.uidB} <
               std::tuple{static_cast<int>(b.level), -b.matchedInternalPages, b.coverBestDist, b.uidA, b.uidB};
    });
    return out;
}

std::vector<SimilarEditionCandidate> findSimilarEditionCandidates(
    const std::vector<Item>& items,
    const VisualSimilarityOptions& options) {
    std::vector<ItemVisualSignature> sigs;
    sigs.reserve(items.size());
    for (const Item& it : items) {
        sigs.push_back(computeItemVisualSignature(it, options.maxInternalSamples, false, options.check));
    }
    return findSimilarEditionsFromSignatures(sigs, options);
}

VersionRankingResult rankBestVersion(const std::vector<Item>& candidates,
                                     const VersionRankingOptions& options) {
    VersionRankingResult result;
    if (candidates.empty()) {
        return result;
    }

    int maxPages = 0;
    for (const Item& it : candidates) {
        maxPages = std::max(maxPages, static_cast<int>(it.pages.size()));
    }

    const QString manualUid = resolveManualChoiceUid(candidates, options);
    result.manualOverride = !manualUid.isEmpty();

    result.versions.reserve(candidates.size());
    for (const Item& it : candidates) {
        RankedVersion rv;
        rv.uid = it.uid;
        rv.path = it.path;
        rv.title = it.title;
        rv.lang = it.lang.toUpper();
        rv.pageCount = static_cast<int>(it.pages.size());
        rv.isManualChoice = (!manualUid.isEmpty() && it.uid == manualUid);

        auto addFactor = [&](const QString& code, int delta, const QString& reason) {
            rv.score += delta;
            rv.factors.push_back(ScoreFactor{code, delta, reason});
            const QString sign = (delta > 0) ? QStringLiteral("+%1").arg(delta)
                                             : QString::number(delta);
            rv.reasons.append(QStringLiteral("%1 (%2)").arg(reason, sign));
        };

        const WorkMeta* meta = nullptr;
        if (options.metaMap != nullptr) {
            const auto mIt = options.metaMap->constFind(it.uid);
            if (mIt != options.metaMap->constEnd()) {
                meta = &mIt.value();
            }
        }
        const QString sigText = collectItemSignalText(it, meta);

        // 1. Language preference
        if (!rv.lang.isEmpty()) {
            int prefIdx = -1;
            for (int idx = 0; idx < options.preferredLanguages.size(); ++idx) {
                if (options.preferredLanguages[idx].compare(rv.lang, Qt::CaseInsensitive) == 0) {
                    prefIdx = idx;
                    break;
                }
            }
            if (prefIdx == 0) {
                addFactor(QStringLiteral("lang_primary"), 40,
                          QStringLiteral("Предпочитаемый язык: %1").arg(rv.lang));
            } else if (prefIdx == 1) {
                addFactor(QStringLiteral("lang_secondary"), 24,
                          QStringLiteral("Запасной язык: %1").arg(rv.lang));
            } else if (prefIdx >= 2) {
                addFactor(QStringLiteral("lang_tertiary"), 12,
                          QStringLiteral("Оригинал / дополнительный язык: %1").arg(rv.lang));
            } else {
                addFactor(QStringLiteral("lang_other"), 6,
                          QStringLiteral("Язык издания: %1").arg(rv.lang));
            }
        }

        // 2. Completeness (page count vs max in group + page warnings)
        if (maxPages > 0 && rv.pageCount > 0) {
            const double ratio = static_cast<double>(rv.pageCount) / static_cast<double>(maxPages);
            if (ratio >= 0.95) {
                addFactor(QStringLiteral("complete"), 22,
                          QStringLiteral("Полное издание (%1 стр.)").arg(rv.pageCount));
            } else if (ratio >= 0.80) {
                addFactor(QStringLiteral("near_complete"), 8,
                          QStringLiteral("Почти полное (%1 из %2 стр.)").arg(rv.pageCount).arg(maxPages));
            } else {
                addFactor(QStringLiteral("incomplete"), -25,
                          QStringLiteral("Неполное издание (%1 из %2 стр.)").arg(rv.pageCount).arg(maxPages));
            }
        }
        if (!it.warnings.isEmpty()) {
            addFactor(QStringLiteral("warnings"), -12,
                      QStringLiteral("Есть предупреждения по страницам (%1)").arg(it.warnings.size()));
        }

        // 3. Actual resolution & scan quality (C09)
        const ScanQualityReport* qualPtr = nullptr;
        ScanQualityReport computedQual;
        if (options.qualityMap != nullptr) {
            const auto qIt = options.qualityMap->constFind(it.uid);
            if (qIt != options.qualityMap->constEnd()) {
                qualPtr = &qIt.value();
            }
        }
        if (qualPtr == nullptr && options.computeQualityIfMissing) {
            computedQual = analyzeItemScanQuality(it);
            qualPtr = &computedQual;
        }
        if (qualPtr != nullptr && qualPtr->readableCount > 0) {
            rv.medianShortSide = qualPtr->medianShortSide;
            if (qualPtr->lowQuality || qualPtr->medianShortSide < 750) {
                addFactor(QStringLiteral("low_res"), -18,
                          QStringLiteral("Низкое разрешение / качество (%1×%2)")
                              .arg(qualPtr->medianWidth)
                              .arg(qualPtr->medianHeight));
            } else if (qualPtr->medianShortSide >= 1400) {
                addFactor(QStringLiteral("high_res"), 24,
                          QStringLiteral("Высокое разрешение (%1×%2)")
                              .arg(qualPtr->medianWidth)
                              .arg(qualPtr->medianHeight));
            } else if (qualPtr->medianShortSide >= 1000) {
                addFactor(QStringLiteral("good_res"), 16,
                          QStringLiteral("Хорошее разрешение (%1×%2)")
                              .arg(qualPtr->medianWidth)
                              .arg(qualPtr->medianHeight));
            } else {
                addFactor(QStringLiteral("mid_res"), 8,
                          QStringLiteral("Среднее разрешение (%1×%2)")
                              .arg(qualPtr->medianWidth)
                              .arg(qualPtr->medianHeight));
            }
        }

        // 4. Digital vs physical scan
        rv.isDigital = hasDigitalSignal(sigText);
        rv.isScan = !rv.isDigital && hasPhysicalScanSignal(sigText);
        if (rv.isDigital) {
            addFactor(QStringLiteral("digital"), 12, QStringLiteral("Цифровое издание (Digital / DL)"));
        } else if (rv.isScan) {
            addFactor(QStringLiteral("scan"), -4, QStringLiteral("Скан печатного издания"));
        }

        // 5. Decensored / Uncensored
        rv.isDecensored = hasDecensoredSignal(sigText);
        if (rv.isDecensored) {
            addFactor(QStringLiteral("decensored"), 14, QStringLiteral("Без цензуры (Decensored / Uncensored)"));
        }

        // 6. Manual translation vs MTL
        rv.isMtl = hasMtlSignal(sigText);
        if (rv.isMtl) {
            addFactor(QStringLiteral("mtl"), -20, QStringLiteral("Машинный перевод (MTL)"));
        } else if (!it.translator.isEmpty()) {
            addFactor(QStringLiteral("manual_tl"), 10,
                      QStringLiteral("Ручной перевод (%1)").arg(it.translator));
        } else if (rv.lang == QLatin1String("RU") || rv.lang == QLatin1String("EN")) {
            addFactor(QStringLiteral("manual_tl_inferred"), 6, QStringLiteral("Перевод без метки MTL"));
        }

        // 7. `_old_local` penalty
        rv.isOldLocal = hasOldLocalSignal(it);
        if (rv.isOldLocal) {
            addFactor(QStringLiteral("old_local"), -30,
                      QStringLiteral("Устаревшая локальная копия (_old_local)"));
        }

        result.versions.push_back(std::move(rv));
    }

    // Identify highest automatic score
    auto autoCmp = [](const RankedVersion& a, const RankedVersion& b) {
        return std::tuple{-a.score, -a.pageCount, -a.medianShortSide, natural(a.path)} <
               std::tuple{-b.score, -b.pageCount, -b.medianShortSide, natural(b.path)};
    };
    std::sort(result.versions.begin(), result.versions.end(), autoCmp);
    result.autoRecommendedUid = result.versions.front().uid;
    result.versions.front().isAutoBest = true;

    // Apply manual user choice priority (ALWAYS beats automatic score!)
    if (result.manualOverride) {
        for (RankedVersion& rv : result.versions) {
            if (rv.isManualChoice) {
                rv.isRecommended = true;
                rv.reasons.prepend(
                    QStringLiteral("Выбрано вручную пользователем (приоритет выше авторейтинга)"));
            }
        }
        std::stable_sort(result.versions.begin(), result.versions.end(),
                         [](const RankedVersion& a, const RankedVersion& b) {
                             return a.isManualChoice > b.isManualChoice;
                         });
        result.recommendedUid = manualUid;
        result.summary =
            QStringLiteral("Рекомендована версия по ручному выбору (авторейтинг предлагал %1)")
                .arg(result.autoRecommendedUid);
    } else {
        result.versions.front().isRecommended = true;
        result.recommendedUid = result.autoRecommendedUid;
        result.summary =
            QStringLiteral("Авторекомендация: %1 (оценка %2)")
                .arg(result.versions.front().title)
                .arg(result.versions.front().score);
    }

    return result;
}

}  // namespace mma::core
