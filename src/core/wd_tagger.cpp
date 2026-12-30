#include "core/wd_tagger.hpp"

#include "core/diagnostics.hpp"
#include "core/image_analysis.hpp"
#include "core/win_paths.hpp"

#include <QFile>
#include <QFileInfo>
#include <QPainter>
#include <QTextStream>

#include <algorithm>
#include <cmath>
#include <set>

namespace mma::core {
namespace {

QString wdMetaStoreKey(const QString& uid) {
    return QStringLiteral("wd_tagger.meta.%1").arg(uid);
}

QStringList parseCsvRow(const QString& line) {
    QStringList fields;
    QString cur;
    bool inQuotes = false;
    for (qsizetype i = 0; i < line.size(); ++i) {
        const QChar c = line[i];
        if (inQuotes) {
            if (c == QLatin1Char('"')) {
                if (i + 1 < line.size() && line[i + 1] == QLatin1Char('"')) {
                    cur.append(QLatin1Char('"'));
                    ++i;
                } else {
                    inQuotes = false;
                }
            } else {
                cur.append(c);
            }
        } else {
            if (c == QLatin1Char('"')) {
                inQuotes = true;
            } else if (c == QLatin1Char(',')) {
                fields.append(cur);
                cur.clear();
            } else {
                cur.append(c);
            }
        }
    }
    fields.append(cur);
    return fields;
}

bool containsTagInsensitive(const QStringList& list, const QString& tag) {
    for (const QString& t : list) {
        if (t.compare(tag, Qt::CaseInsensitive) == 0) return true;
    }
    return false;
}

void removeTagInsensitive(QStringList& list, const QString& tag) {
    for (qsizetype i = list.size() - 1; i >= 0; --i) {
        if (list[i].compare(tag, Qt::CaseInsensitive) == 0) {
            list.removeAt(i);
        }
    }
}

QStringList currentWorkTags(Store& store, const QString& uid) {
    const auto meta = store.getWorkMeta(uid);
    if (!meta || meta->tags.trimmed().isEmpty()) return {};
    return normalizeTags(meta->tags);
}

// Reconcile stored governance with live work_meta.tags so any manually added tags
// (via EditItemDialog, ComicInfo, etc.) are always recognized and protected as manual.
WdTagGovernance effectiveGovernance(Store& store, const QString& uid) {
    WdTagGovernance gov = loadWdTagGovernance(store, uid);
    const QStringList liveTags = currentWorkTags(store, uid);

    QStringList acceptedNames;
    for (const auto& rec : gov.acceptedTags) {
        acceptedNames.append(rec.tag);
    }

    // Any live tag not recorded as WD-Tagger accepted is treated as a protected manual tag.
    for (const QString& t : liveTags) {
        if (!containsTagInsensitive(acceptedNames, t) && !containsTagInsensitive(gov.manualTags, t)) {
            gov.manualTags.append(t);
        }
    }
    // Remove manual tags that the user explicitly deleted outside WD-Tagger.
    for (qsizetype i = gov.manualTags.size() - 1; i >= 0; --i) {
        if (!containsTagInsensitive(liveTags, gov.manualTags[i])) {
            gov.manualTags.removeAt(i);
        }
    }
    // Keep only accepted tags still present in liveTags.
    gov.acceptedTags.erase(
        std::remove_if(gov.acceptedTags.begin(), gov.acceptedTags.end(),
                       [&](const WdAcceptedTagRecord& r) { return !containsTagInsensitive(liveTags, r.tag); }),
        gov.acceptedTags.end());

    gov.manualTags = normalizeTags(gov.manualTags);
    gov.bannedTags = normalizeTags(gov.bannedTags);
    return gov;
}

QString formatSampledPagesSource(const QString& modelLabel,
                                 const QList<int>& pages1Based,
                                 const QString& provider) {
    QStringList pageNums;
    for (int p : pages1Based) {
        pageNums.append(QString::number(p));
    }
    const QString pagePart = pageNums.isEmpty()
                                 ? QStringLiteral("локально")
                                 : QStringLiteral("стр. %1").arg(pageNums.join(QStringLiteral(", ")));
    if (provider.isEmpty()) {
        return QStringLiteral("%1 · %2").arg(modelLabel, pagePart);
    }
    return QStringLiteral("%1 · %2 (%3)").arg(modelLabel, pagePart, provider);
}

}  // namespace

JsonObject WdAcceptedTagRecord::toJson() const {
    return JsonObject{
        {QStringLiteral("tag"), tag},
        {QStringLiteral("confidence"), confidence},
        {QStringLiteral("threshold"), threshold},
        {QStringLiteral("source"), source},
    };
}

std::optional<WdAcceptedTagRecord> WdAcceptedTagRecord::fromJson(const JsonValue& val) {
    if (!val.isObject()) return std::nullopt;
    const auto& obj = val.asObject();
    const QString t = normalizeWdTagName(obj.value(u"tag").toString());
    if (t.isEmpty()) return std::nullopt;
    WdAcceptedTagRecord rec;
    rec.tag = t;
    rec.confidence = obj.value(u"confidence").toDouble(0.0);
    rec.threshold = obj.value(u"threshold").toDouble(kWdDefaultGeneralThreshold);
    rec.source = obj.value(u"source").toString().trimmed();
    return rec;
}

JsonObject WdTagGovernance::toJson() const {
    JsonArray acc;
    for (const auto& r : acceptedTags) {
        acc.emplace_back(r.toJson());
    }
    return JsonObject{
        {QStringLiteral("manual_tags"), toJsonArray(normalizeTags(manualTags))},
        {QStringLiteral("accepted_tags"), std::move(acc)},
        {QStringLiteral("banned_tags"), toJsonArray(normalizeTags(bannedTags))},
    };
}

WdTagGovernance WdTagGovernance::fromJson(const JsonValue& val) {
    WdTagGovernance gov;
    if (!val.isObject()) return gov;
    const auto& obj = val.asObject();
    gov.manualTags = normalizeTags(toStringList(obj.value(u"manual_tags")));
    gov.bannedTags = normalizeTags(toStringList(obj.value(u"banned_tags")));
    if (const JsonValue* av = obj.find(u"accepted_tags"); av && av->isArray()) {
        for (const JsonValue& row : av->asArray()) {
            if (auto rec = WdAcceptedTagRecord::fromJson(row); rec.has_value()) {
                gov.acceptedTags.push_back(std::move(*rec));
            }
        }
    }
    return gov;
}

QString wdTaggerModelDir(const QString& moduleDir) {
    return normalizeWinPath(winJoinPath(smartVisionModelsDir(moduleDir), QStringLiteral("wd-tagger-v3")));
}

QString normalizeWdTagName(const QString& rawName) {
    QString s = rawName.trimmed();
    if (s.isEmpty()) return {};
    s.replace(QLatin1Char('_'), QLatin1Char(' '));
    const QStringList normed = normalizeTags(QStringList{s});
    return normed.isEmpty() ? QString() : normed.first();
}

std::vector<WdTagDefinition> parseWdSelectedTagsCsv(const QString& csvPath, QString* errorOut) {
    std::vector<WdTagDefinition> out;
    QFile file(toWinLongPath(normalizeWinPath(csvPath)));
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (errorOut) *errorOut = QStringLiteral("Не удалось открыть selected_tags.csv.");
        return out;
    }

    QTextStream stream(&file);
    stream.setEncoding(QStringConverter::Utf8);
    bool firstLine = true;
    while (!stream.atEnd()) {
        const QString line = stream.readLine().trimmed();
        if (line.isEmpty()) continue;
        const QStringList cols = parseCsvRow(line);
        if (firstLine) {
            firstLine = false;
            if (cols.size() >= 3 && cols[0].compare(QStringLiteral("tag_id"), Qt::CaseInsensitive) == 0) {
                continue;
            }
        }
        if (cols.size() < 3) continue;
        bool okId = false, okCat = false;
        const int id = cols[0].trimmed().toInt(&okId);
        const QString rawName = cols[1].trimmed();
        const int cat = cols[2].trimmed().toInt(&okCat);
        const qint64 cnt = (cols.size() >= 4) ? cols[3].trimmed().toLongLong() : 0;
        if (!okId || !okCat || rawName.isEmpty()) continue;

        WdTagDefinition def;
        def.tagId = id;
        def.rawName = rawName;
        def.normalizedName = normalizeWdTagName(rawName);
        def.category = cat;
        def.count = cnt;
        out.push_back(std::move(def));
    }
    if (out.empty() && errorOut) {
        *errorOut = QStringLiteral("Файл selected_tags.csv не содержит корректных тегов.");
    }
    return out;
}

std::vector<float> preprocessWdTaggerImage(const QImage& image, int targetSize) {
    if (image.isNull() || targetSize <= 0) return {};
    const QImage rgb = image.convertToFormat(QImage::Format_RGB32);
    const int side = std::max(rgb.width(), rgb.height());
    QImage square(side, side, QImage::Format_RGB32);
    square.fill(Qt::white);
    {
        QPainter painter(&square);
        const int x = (side - rgb.width()) / 2;
        const int y = (side - rgb.height()) / 2;
        painter.drawImage(x, y, rgb);
    }
    const QImage scaled =
        (side == targetSize)
            ? square
            : square.scaled(targetSize, targetSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);

    std::vector<float> tensor(static_cast<std::size_t>(targetSize) * static_cast<std::size_t>(targetSize) * 3U);
    std::size_t dst = 0;
    for (int y = 0; y < targetSize; ++y) {
        const auto* row = reinterpret_cast<const QRgb*>(scaled.constScanLine(y));
        for (int x = 0; x < targetSize; ++x) {
            const QRgb px = row[x];
            // Official SmilingWolf WD-Tagger v3 expects BGR float32 in [0..255].
            tensor[dst++] = static_cast<float>(qBlue(px));
            tensor[dst++] = static_cast<float>(qGreen(px));
            tensor[dst++] = static_cast<float>(qRed(px));
        }
    }
    return tensor;
}

WdModelAvailability checkWdTaggerAvailability(const QString& moduleDir,
                                              const SmartVisionConfig& svCfg,
                                              const std::function<void()>& check) {
    WdModelAvailability avail;
    avail.modelDir = wdTaggerModelDir(moduleDir);
    avail.modelPath = winJoinPath(avail.modelDir, QStringLiteral("model.onnx"));
    avail.tagsCsvPath = winJoinPath(avail.modelDir, QStringLiteral("selected_tags.csv"));

    const auto svStatus = probeSmartVisionCapabilities(moduleDir, svCfg, check);
    if (!svStatus.ready) {
        avail.reason = !svStatus.error.isEmpty() ? svStatus.error : svStatus.summary;
        return avail;
    }
    avail.activeProvider = svStatus.activeProvider;

    const QFileInfo modelInfo(toWinLongPath(avail.modelPath));
    if (!modelInfo.exists() || !modelInfo.isFile() || modelInfo.size() <= 0) {
        avail.reason = QStringLiteral("Локальный файл модели WD-Tagger v3 (model.onnx) не установлен.");
        return avail;
    }

    QString csvErr;
    const auto tags = parseWdSelectedTagsCsv(avail.tagsCsvPath, &csvErr);
    if (tags.empty()) {
        avail.reason = csvErr.isEmpty()
                           ? QStringLiteral("Отсутствует или пуст список тегов selected_tags.csv.")
                           : csvErr;
        return avail;
    }

    avail.ready = true;
    avail.tagCount = static_cast<int>(tags.size());
    avail.reason = QStringLiteral("WD-Tagger v3 готов офлайн (%1 тегов · %2)")
                       .arg(avail.tagCount)
                       .arg(avail.activeProvider);
    return avail;
}

std::vector<WdTagSuggestion> filterWdTagSuggestions(const std::vector<WdTagSuggestion>& scored,
                                                    const WdTaggerOptions& options) {
    const double genTh = std::clamp(options.generalThreshold, 0.05, 0.99);
    const double charTh = std::clamp(options.characterThreshold, 0.05, 0.99);

    QMap<QString, int> perItemCount;
    std::vector<WdTagSuggestion> out;
    for (const WdTagSuggestion& cand : scored) {
        if (cand.category == 4 && !options.includeCharacters) continue;
        if (cand.category != 0 && cand.category != 4) continue;
        const double th = (cand.category == 4) ? charTh : genTh;
        if (cand.confidence < th) continue;
        if (options.maxTagsPerItem > 0 && perItemCount.value(cand.uid, 0) >= options.maxTagsPerItem) {
            continue;
        }
        WdTagSuggestion copy = cand;
        copy.thresholdUsed = th;
        out.push_back(std::move(copy));
        perItemCount[cand.uid] = perItemCount.value(cand.uid, 0) + 1;
    }
    return out;
}

WdTaggerRunResult suggestWdTagsForItems(Store& store,
                                        const QString& moduleDir,
                                        const std::vector<Item>& items,
                                        const WdTaggerOptions& options,
                                        const std::function<void()>& check,
                                        const WdInferPageFn& inferFn) {
    WdTaggerRunResult result;
    const SmartVisionConfig svCfg = loadSmartVisionConfig(store);
    const WdModelAvailability avail = checkWdTaggerAvailability(moduleDir, svCfg, check);
    if (!avail.ready) {
        result.error = avail.reason;
        return result;
    }
    result.activeProvider = avail.activeProvider;

    if (!inferFn) {
        result.error = QStringLiteral(
            "Исполнитель инференса WD-Tagger v3 не подключён в текущем пакете ONNX Runtime.");
        return result;
    }

    QString csvErr;
    const auto tagDefs = parseWdSelectedTagsCsv(avail.tagsCsvPath, &csvErr);
    if (tagDefs.empty()) {
        result.error = csvErr;
        return result;
    }

    for (const Item& item : items) {
        if (check) check();
        if (item.offline || item.pages.empty()) continue;

        const WdTagGovernance gov = effectiveGovernance(store, item.uid);
        const int pageCount = static_cast<int>(item.pages.size());

        // Sample cover (page 0) + internal pages without duplicating indices.
        std::vector<int> indices;
        indices.push_back(0);
        const int internalBudget = std::max(1, options.maxSamplePages - 1);
        for (int idx : selectInternalSampleIndices(pageCount, internalBudget)) {
            if (std::find(indices.begin(), indices.end(), idx) == indices.end()) {
                indices.push_back(idx);
            }
        }
        if (static_cast<int>(indices.size()) > std::max(1, options.maxSamplePages)) {
            indices.resize(static_cast<std::size_t>(std::max(1, options.maxSamplePages)));
        }

        std::vector<double> maxProb(tagDefs.size(), 0.0);
        std::vector<QList<int>> contributingPages(tagDefs.size());
        int decodedCount = 0;

        for (int pageIdx : indices) {
            if (check) check();
            const DecodedPageImage decoded = decodePageImage(item, pageIdx, kWdTaggerInputSize * 2);
            if (!decoded.ok || decoded.image.isNull()) continue;

            const std::vector<float> tensor = preprocessWdTaggerImage(decoded.image, kWdTaggerInputSize);
            if (tensor.empty()) continue;

            const std::vector<float> probs = inferFn(tensor, kWdTaggerInputSize, check);
            if (probs.size() < tagDefs.size()) {
                result.error = QStringLiteral("Число выходов модели WD-Tagger v3 не совпадает со списком тегов.");
                return result;
            }
            ++decodedCount;
            for (std::size_t t = 0; t < tagDefs.size(); ++t) {
                const double p = std::clamp(static_cast<double>(probs[t]), 0.0, 1.0);
                if (p >= kWdMinRetainedConfidence) {
                    contributingPages[t].append(pageIdx + 1);
                }
                if (p > maxProb[t]) {
                    maxProb[t] = p;
                }
            }
        }

        if (decodedCount == 0) continue;

        std::vector<WdTagSuggestion> itemScored;
        for (std::size_t t = 0; t < tagDefs.size(); ++t) {
            const auto& def = tagDefs[t];
            if (def.category != 0 && def.category != 4) continue;
            if (def.normalizedName.isEmpty()) continue;
            if (maxProb[t] < kWdMinRetainedConfidence) continue;
            // Respect saved bans and do not re-suggest already-present manual tags.
            if (containsTagInsensitive(gov.bannedTags, def.normalizedName)) continue;
            if (containsTagInsensitive(gov.manualTags, def.normalizedName)) continue;

            WdTagSuggestion s;
            s.uid = item.uid;
            s.itemTitle = item.title.isEmpty() ? winFileName(item.path) : item.title;
            s.tag = def.normalizedName;
            s.rawTag = def.rawName;
            s.category = def.category;
            s.confidence = maxProb[t];
            s.thresholdUsed = (def.category == 4) ? options.characterThreshold : options.generalThreshold;
            s.sampledPages = contributingPages[t];
            s.source = formatSampledPagesSource(options.modelLabel, s.sampledPages, avail.activeProvider);
            itemScored.push_back(std::move(s));
        }

        std::sort(itemScored.begin(), itemScored.end(), [](const WdTagSuggestion& a, const WdTagSuggestion& b) {
            if (std::abs(a.confidence - b.confidence) > 1e-9) return a.confidence > b.confidence;
            return a.tag < b.tag;
        });

        for (auto& s : itemScored) {
            result.allScored.push_back(std::move(s));
        }
    }

    result.suggestions = filterWdTagSuggestions(result.allScored, options);
    result.ok = true;
    return result;
}

WdTagGovernance loadWdTagGovernance(Store& store, const QString& uid) {
    return WdTagGovernance::fromJson(store.getOr(wdMetaStoreKey(uid), {}));
}

std::vector<ItemTagProvenance> itemTagProvenance(Store& store, const QString& uid) {
    const WdTagGovernance gov = effectiveGovernance(store, uid);
    const QStringList liveTags = currentWorkTags(store, uid);

    std::vector<ItemTagProvenance> out;
    for (const QString& tag : liveTags) {
        ItemTagProvenance p;
        p.tag = tag;
        bool foundAccepted = false;
        if (!containsTagInsensitive(gov.manualTags, tag)) {
            for (const auto& rec : gov.acceptedTags) {
                if (rec.tag.compare(tag, Qt::CaseInsensitive) == 0) {
                    p.isManual = false;
                    p.confidence = rec.confidence;
                    p.threshold = rec.threshold;
                    p.source = rec.source.isEmpty() ? QStringLiteral("WD-Tagger v3") : rec.source;
                    foundAccepted = true;
                    break;
                }
            }
        }
        if (!foundAccepted) {
            p.isManual = true;
            p.confidence = 1.0;
            p.threshold = 0.0;
            p.source = QStringLiteral("Ручной тег");
        }
        out.push_back(std::move(p));
    }
    return out;
}

WdTagBatchResult applyWdTagBatch(Store& store,
                                 const std::vector<WdTagBatchDecision>& acceptList,
                                 const std::vector<WdTagBatchDecision>& rejectList) {
    WdTagBatchResult res;
    if (acceptList.empty() && rejectList.empty()) return res;

    // Collect distinct affected UIDs in deterministic order.
    QStringList uids;
    auto addUid = [&](const QString& uid) {
        if (!uid.isEmpty() && !uids.contains(uid)) uids.append(uid);
    };
    for (const auto& d : acceptList) addUid(d.uid);
    for (const auto& d : rejectList) addUid(d.uid);

    for (const QString& uid : uids) {
        const auto existingMeta = store.getWorkMeta(uid);
        const QString storeKey = wdMetaStoreKey(uid);
        const auto prevGovVal = store.get(storeKey);

        WdTagUndoEntry undoEntry;
        undoEntry.uid = uid;
        undoEntry.hadWorkMeta = existingMeta.has_value();
        undoEntry.previousTags = existingMeta ? existingMeta->tags : QString();
        undoEntry.previousGovernance = prevGovVal;
        res.undo.entries.push_back(std::move(undoEntry));

        WdTagGovernance gov = effectiveGovernance(store, uid);
        QStringList liveTags = currentWorkTags(store, uid);

        // Apply batch accepts for this work.
        for (const auto& d : acceptList) {
            if (d.uid != uid) continue;
            const QString normTag = normalizeWdTagName(d.tag);
            if (normTag.isEmpty()) continue;

            // Unban if the user explicitly confirms this tag.
            removeTagInsensitive(gov.bannedTags, normTag);

            if (containsTagInsensitive(gov.manualTags, normTag)) {
                // Already a manual tag: preserve its manual provenance!
                ++res.skippedManualCount;
                continue;
            }

            if (!containsTagInsensitive(liveTags, normTag)) {
                liveTags.append(normTag);
            }

            // Upsert accepted tag provenance.
            bool updated = false;
            for (auto& rec : gov.acceptedTags) {
                if (rec.tag.compare(normTag, Qt::CaseInsensitive) == 0) {
                    rec.confidence = d.confidence;
                    rec.threshold = d.thresholdUsed;
                    rec.source = d.source.isEmpty() ? QStringLiteral("WD-Tagger v3") : d.source;
                    updated = true;
                    break;
                }
            }
            if (!updated) {
                gov.acceptedTags.push_back(WdAcceptedTagRecord{
                    normTag,
                    d.confidence,
                    d.thresholdUsed,
                    d.source.isEmpty() ? QStringLiteral("WD-Tagger v3") : d.source,
                });
            }
            ++res.acceptedCount;
        }

        // Apply batch rejects (bans) for this work.
        for (const auto& d : rejectList) {
            if (d.uid != uid) continue;
            const QString normTag = normalizeWdTagName(d.tag);
            if (normTag.isEmpty()) continue;

            if (containsTagInsensitive(gov.manualTags, normTag)) {
                // Never delete a manual tag!
                ++res.skippedManualCount;
                continue;
            }

            if (!containsTagInsensitive(gov.bannedTags, normTag)) {
                gov.bannedTags.append(normTag);
            }
            removeTagInsensitive(liveTags, normTag);
            gov.acceptedTags.erase(
                std::remove_if(gov.acceptedTags.begin(), gov.acceptedTags.end(),
                               [&](const WdAcceptedTagRecord& r) {
                                   return r.tag.compare(normTag, Qt::CaseInsensitive) == 0;
                               }),
                gov.acceptedTags.end());
            ++res.rejectedCount;
        }

        WorkMetaPatch patch;
        patch.tagsList = normalizeTags(liveTags);
        store.saveWorkMeta(uid, patch);
        store.set(storeKey, gov.toJson());
    }

    return res;
}

void undoWdTagBatch(Store& store, const WdTagUndoSnapshot& snapshot) {
    if (snapshot.empty()) return;
    for (const auto& entry : snapshot.entries) {
        WorkMetaPatch patch;
        patch.tags = entry.previousTags;
        store.saveWorkMeta(entry.uid, patch);
        const QString key = wdMetaStoreKey(entry.uid);
        if (entry.previousGovernance.has_value()) {
            store.set(key, *entry.previousGovernance);
        } else {
            store.set(key, JsonValue{});
        }
    }
}

bool unbanWdTag(Store& store, const QString& uid, const QString& tag) {
    const QString normTag = normalizeWdTagName(tag);
    if (uid.isEmpty() || normTag.isEmpty()) return false;
    WdTagGovernance gov = effectiveGovernance(store, uid);
    if (!containsTagInsensitive(gov.bannedTags, normTag)) return false;
    removeTagInsensitive(gov.bannedTags, normTag);
    store.set(wdMetaStoreKey(uid), gov.toJson());
    return true;
}

}  // namespace mma::core
