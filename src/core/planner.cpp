#include "core/planner.hpp"

#include "core/chronology.hpp"
#include "core/parser.hpp"
#include "core/win_paths.hpp"

#include <QHash>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <map>
#include <set>
#include <tuple>

namespace mma::core {

namespace {

ItemSuggester gDefaultChronologySuggester;

QString pageSuffix(const QString& name) {
    const qsizetype slash = std::max(name.lastIndexOf(QLatin1Char('/')), name.lastIndexOf(QLatin1Char('\\')));
    const QString base = slash >= 0 ? name.mid(slash + 1) : name;
    const qsizetype dot = base.lastIndexOf(QLatin1Char('.'));
    if (dot <= 0 || dot >= base.size() - 1) {
        return {};
    }
    return base.mid(dot);
}

JsonArray numberKeyToJson(const NumberKey& nk) {
    JsonArray arr;
    arr.reserve(nk.size());
    for (const NumberComponent& c : nk) {
        JsonArray comp;
        comp.emplace_back(c.first);
        comp.emplace_back(c.dotInt);
        comp.emplace_back(c.dotRaw);
        comp.emplace_back(c.letter);
        arr.emplace_back(std::move(comp));
    }
    return arr;
}

int markerOrder(const QString& marker) {
    if (const auto info = lookupMarker(marker)) {
        return info->order;
    }
    return 0;
}

QString markerLabel(const QString& marker) {
    if (const auto info = lookupMarker(marker)) {
        return info->label;
    }
    return {};
}

auto itemSortKey(const Item& item) {
    return std::tuple{
        natural(item.volume),
        markerOrder(item.marker),
        numberKey(item.number),
        natural(item.path),
    };
}

struct PreparedRecord {
    Item item;
    QString author;
    bool separate = false;
};

QMap<QString, QString> resolveAuthorNames(const std::vector<PreparedRecord>& records) {
    QMap<QString, QStringList> byArtist;
    for (const PreparedRecord& rec : records) {
        if (!rec.separate && !rec.author.isEmpty()) {
            const QString ak = canonicalAuthorKey(rec.author);
            if (!ak.isEmpty()) {
                byArtist[ak].append(rec.author);
            }
        }
    }
    QMap<QString, QString> preferred;
    for (auto it = byArtist.constBegin(); it != byArtist.constEnd(); ++it) {
        preferred.insert(it.key(), preferredAuthorDisplay(it.value()));
    }
    return preferred;
}

QMap<QPair<QString, QString>, QString> resolveTitleClusters(const std::vector<PreparedRecord>& records) {
    QMap<QString, QStringList> byAuthor;
    for (const PreparedRecord& rec : records) {
        if (!rec.separate) {
            byAuthor[key(rec.author)].append(rec.item.title);
        }
    }

    QMap<QPair<QString, QString>, QString> mapping;
    for (auto it = byAuthor.constBegin(); it != byAuthor.constEnd(); ++it) {
        const QString& ak = it.key();
        const QStringList& titles = it.value();

        QStringList unique;
        QHash<QString, int> counts;
        for (const QString& t : titles) {
            if (!counts.contains(t)) {
                unique.append(t);
            }
            counts[t] += 1;
        }

        std::vector<QStringList> clusters;
        for (const QString& title : unique) {
            bool placed = false;
            for (QStringList& cluster : clusters) {
                bool matched = false;
                if (!ak.isEmpty()) {
                    for (const QString& member : cluster) {
                        if (similarTitles(title, member)) {
                            matched = true;
                            break;
                        }
                    }
                } else {
                    const QString ct = canonicalTitle(title);
                    matched = !ct.isEmpty() && ct == canonicalTitle(cluster.first());
                }
                if (matched) {
                    cluster.append(title);
                    placed = true;
                    break;
                }
            }
            if (!placed) {
                clusters.push_back(QStringList{title});
            }
        }

        for (const QStringList& cluster : clusters) {
            auto repRank = [&](const QString& t) {
                const qsizetype lenScore = (t.size() > 120) ? -t.size() : t.size();
                return std::tuple{counts.value(t), lenScore};
            };
            QString rep = cluster.first();
            auto bestRank = repRank(rep);
            for (qsizetype i = 1; i < cluster.size(); ++i) {
                const auto cur = repRank(cluster[i]);
                if (cur > bestRank) {
                    rep = cluster[i];
                    bestRank = cur;
                }
            }
            for (const QString& member : cluster) {
                mapping.insert({ak, member}, rep);
            }
        }
    }
    return mapping;
}

}  // namespace

void setDefaultChronologySuggester(ItemSuggester suggester) {
    gDefaultChronologySuggester = std::move(suggester);
}

QString safeName(const QString& title) {
    static const QRegularExpression reIllegal(QStringLiteral(R"([<>:"/\\|?*\x00-\x1f])"));
    static const QRegularExpression reReserved(
        QStringLiteral(R"(\A(?:con|nul|prn|aux|conin\$|conout\$|(?:com|lpt)[0-9\x{00b9}\x{00b2}\x{00b3}])\s*(?:\.|\z))"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);

    QString name = title;
    name.replace(reIllegal, QStringLiteral("_"));
    name = name.trimmed().left(100);
    name = rstripChars(name, QStringView(u" ."));
    if (name.isEmpty() || reReserved.match(name).hasMatch()) {
        name.prepend(QLatin1Char('_'));
    }
    return name;
}

QPair<QString, QString> catalogDestination(const QString& title,
                                           const QString& author,
                                           const QString& layout) {
    const QString effectiveTitle = title.isEmpty() ? QStringLiteral("Без названия") : title;
    const QString cleanTitle = safeName(effectiveTitle);
    const QString trimmedAuthor = author.trimmed();
    const QString cleanAuthor = trimmedAuthor.isEmpty() ? QString() : safeName(trimmedAuthor);

    if (layout == QLatin1String(kCatalogAuthorFolder)) {
        return {cleanAuthor.isEmpty() ? QStringLiteral("Без автора") : cleanAuthor, cleanTitle};
    }
    if (layout == QLatin1String(kCatalogBracketFlat)) {
        const QString combined =
            trimmedAuthor.isEmpty()
                ? effectiveTitle
                : QStringLiteral("[%1] %2").arg(trimmedAuthor, title);
        return {QString(), safeName(combined)};
    }
    return {QString(), cleanTitle};
}

QString humanSize(qint64 bytes) {
    static const char* kUnits[] = {"Б", "КБ", "МБ", "ГБ", "ТБ"};
    double n = static_cast<double>(bytes);
    for (int i = 0; i < 5; ++i) {
        if (n < 1024.0) {
            if (i == 0) {
                return QStringLiteral("%1 %2").arg(QString::number(n, 'f', 0), QString::fromUtf8(kUnits[i]));
            }
            return QStringLiteral("%1 %2").arg(QString::number(n, 'f', 1), QString::fromUtf8(kUnits[i]));
        }
        n /= 1024.0;
    }
    return QStringLiteral("%1 ПБ").arg(QString::number(n, 'f', 1));
}

QString intervalText(qint64 a, qint64 b) {
    if (a == b) {
        return QString::number(a);
    }
    return QStringLiteral("%1–%2").arg(a).arg(b);
}

QString chapterLabel(const Item& it) {
    if (!it.releaseSource.isEmpty()) {
        return QStringLiteral("Выпуск ") + it.number;
    }
    QString part = markerLabel(it.marker);
    if (!it.number.isEmpty()) {
        const QString prefix =
            !part.isEmpty()
                ? part
                : (it.number.contains(QLatin1Char('-')) ? QStringLiteral("Главы") : QStringLiteral("Глава"));
        part = prefix + QLatin1Char(' ') + it.number;
    }
    const QString volPrefix =
        it.volume.isEmpty() ? QString() : QStringLiteral("Том %1  ·  ").arg(it.volume);
    return volPrefix + (part.isEmpty() ? QStringLiteral("Основная часть") : part);
}

const Item& Slot::sample() const {
    return selected.has_value() ? *selected : options.front();
}

QString Slot::status() const {
    if (excluded) return QStringLiteral("Исключена");
    if (stale) return QStringLiteral("Перепроверить");
    if (sample().offline) return QStringLiteral("Недоступна");
    if (!selected.has_value()) return QStringLiteral("Выбрать версию");
    if (!selected->conflicts.isEmpty()) return QStringLiteral("Уточнить");
    if (options.size() > 1) return QStringLiteral("Выбрано");
    return notes.isEmpty() ? QStringLiteral("В плане") : QStringLiteral("Проверить");
}

std::vector<const Item*> Series::selected() const {
    std::vector<const Item*> out;
    for (const Slot& s : slotList) {
        if (s.selected.has_value() && !s.excluded) {
            out.push_back(&(*s.selected));
        }
    }
    return out;
}

int Series::pageCount() const noexcept {
    int sum = 0;
    for (const Slot& s : slotList) {
        if (s.selected.has_value() && !s.excluded) {
            sum += static_cast<int>(s.selected->pages.size());
        }
    }
    return sum;
}

qint64 Series::totalSize() const noexcept {
    qint64 sum = 0;
    for (const Slot& s : slotList) {
        if (s.selected.has_value() && !s.excluded) {
            sum += s.selected->totalSize();
        }
    }
    return sum;
}

JsonArray Series::signature() const {
    JsonArray sig;
    for (const Item* it : selected()) {
        JsonArray pageList;
        pageList.reserve(it->pages.size());
        for (const Page& p : it->pages) {
            pageList.emplace_back(p.name);
        }
        JsonArray entry;
        entry.emplace_back(it->uid);
        entry.emplace_back(it->digest);
        entry.emplace_back(it->volume);
        entry.emplace_back(it->number);
        entry.emplace_back(it->marker);
        entry.emplace_back(it->lang);
        entry.emplace_back(identifier(JsonArray{JsonValue(std::move(pageList))}));
        sig.emplace_back(std::move(entry));
    }
    return sig;
}

bool Series::changed() const {
    if (!active.has_value()) {
        return false;
    }
    const JsonValue activeSig = active->value(QStringLiteral("signature"));
    const int activeTotal = static_cast<int>(active->value(QStringLiteral("total")).toInt64(0));
    return !(activeSig == JsonValue(signature())) || total != activeTotal;
}

void Series::assess() {
    struct RangeEntry {
        NumberComponent a;
        NumberComponent b;
        QString text;
    };
    QMap<QString, std::vector<RangeEntry>> ranges;

    using PhysicalKey = std::tuple<bool, quint64, quint64, QString>;
    std::set<PhysicalKey> identities;
    QSet<QString> languages;
    bool offline = false;

    for (const Slot& slot : slotList) {
        if (slot.excluded) {
            continue;
        }
        if (!slot.selected.has_value()) {
            const QString issue = slot.stale
                                      ? QStringLiteral("Файлы изменились, повторите выбор")
                                      : QStringLiteral("Выберите издание");
            errors.append(QStringLiteral("%1 • %2").arg(issue, slot.label));
            continue;
        }
        const Item& it = *slot.selected;
        if (it.offline) {
            offline = true;
            errors.append(QStringLiteral("Источник недоступен • %1").arg(slot.label));
        }
        if (!it.conflicts.isEmpty()) {
            errors.append(QStringLiteral("%1 • %2").arg(slot.label, it.conflicts.first()));
        }
        for (const Page& p : it.pages) {
            if (p.size == 0) {
                errors.append(QStringLiteral("Пустой файл • %1").arg(slot.label));
                break;
            }
        }
        if (!it.lang.isEmpty()) {
            languages.insert(it.lang);
        }
        for (const Page& page : it.pages) {
            PhysicalKey phys;
            if (it.isArchive) {
                phys = page.ino != 0
                           ? PhysicalKey{true, page.dev, page.ino, page.name}
                           : PhysicalKey{false, 0, 0, winPathKey(it.path) + QLatin1Char('\0') + page.name};
            } else {
                phys = page.ino != 0
                           ? PhysicalKey{true, page.dev, page.ino, QString()}
                           : PhysicalKey{false, 0, 0, winPathKey(winJoinPath(it.path, page.name))};
            }
            if (!identities.insert(phys).second) {
                errors.append(QStringLiteral("Повторный файл • %1 / %2").arg(slot.label, page.name));
                break;
            }
        }
        if (!it.number.isEmpty() && it.marker.isEmpty()) {
            const NumberKey bounds = numberKey(it.number);
            if (!bounds.empty()) {
                ranges[it.volume].push_back({bounds.front(), bounds.back(), it.number});
            }
        }
        for (const QString& w : slot.notes) {
            notes.append(QStringLiteral("%1 • %2").arg(slot.label, w));
        }
    }

    if (languages.size() > 1) {
        notes.append(QStringLiteral("В плане есть разные языки"));
    }
    const auto sel = selected();
    if (sel.empty()) {
        errors.append(QStringLiteral("Нет выбранных глав"));
    }

    QStringList excludedLabels;
    for (const Slot& s : slotList) {
        if (s.excluded) {
            excludedLabels.append(s.label);
        }
    }
    if (!excludedLabels.isEmpty()) {
        notes.append(QStringLiteral("Есть на диске, исключены из сборника • ") +
                     excludedLabels.join(QStringLiteral(", ")));
        partial = true;
    }

    qint64 covered = 0;
    QStringList missing;
    auto cmpRange = [](const RangeEntry& x, const RangeEntry& y) {
        if (x.a != y.a) return x.a < y.a;
        if (x.b != y.b) return x.b < y.b;
        return compareCodePoints(x.text, y.text) < 0;
    };

    for (auto it = ranges.begin(); it != ranges.end(); ++it) {
        auto& entries = it.value();
        std::sort(entries.begin(), entries.end(), cmpRange);
        std::optional<RangeEntry> previous;
        for (const RangeEntry& cur : entries) {
            if (previous.has_value() && cur.a <= previous->b) {
                errors.append(QStringLiteral("Пересечение %1 и %2 • исключите одну позицию")
                                  .arg(previous->text, cur.text));
            }
            if (previous.has_value() && cur.b <= previous->b) {
                continue;
            }
            previous = cur;
        }
    }

    if (ranges.size() <= 1) {
        qint64 end = 0;
        if (!ranges.isEmpty()) {
            const auto& entries = ranges.begin().value();
            for (const RangeEntry& cur : entries) {
                if (!cur.a.dotRaw.isEmpty() || !cur.a.letter.isEmpty() || cur.a.first < 1) {
                    continue;
                }
                if (end + 1 < cur.a.first && (end > 0 || total > 0)) {
                    missing.append(intervalText(end + 1, cur.a.first - 1));
                }
                covered += std::max<qint64>(0, cur.b.first - std::max<qint64>(end, cur.a.first - 1));
                end = std::max<qint64>(end, cur.b.first);
            }
        }
        if (total > 0 && end < total) {
            missing.append(intervalText(end + 1, total));
        }
        if (total > 0 && (end > total || covered == 0)) {
            errors.append(QStringLiteral("Проверьте указанное число вышедших глав и номера"));
        }
    } else if (total > 0) {
        errors.append(QStringLiteral("Для нескольких томов сбросьте общее число глав"));
    }

    bool unresolved = false;
    for (const Slot& sl : slotList) {
        if (!sl.excluded && !sl.selected.has_value()) {
            unresolved = true;
            break;
        }
    }
    if (!missing.isEmpty() && !unresolved && !offline) {
        partial = true;
        notes.prepend((total > 0 ? QStringLiteral("Нет в плане • ") : QStringLiteral("Возможный пропуск • ")) +
                      missing.join(QStringLiteral(", ")));
    }

    coverage = (total > 0)
                   ? QStringLiteral("%1 из %2 вышедших").arg(covered).arg(total)
                   : QStringLiteral("В плане • %1 поз.   /   Всего неизвестно").arg(sel.size());
    if (unresolved) {
        coverage = QStringLiteral("Нужно выбрать издание");
    }
    if (offline) {
        coverage = QStringLiteral("Источник недоступен");
        QStringList filteredNotes;
        for (const QString& w : notes) {
            if (!w.startsWith(QStringLiteral("Нет в плане")) &&
                !w.startsWith(QStringLiteral("Возможный пропуск"))) {
                filteredNotes.append(w);
            }
        }
        notes = std::move(filteredNotes);
    }

    const bool single = (slotList.size() == 1 && total == 0 && !active.has_value());
    if (single) {
        errors.append(
            QStringLiteral("Одна позиция • подтвердите число вышедших глав или привяжите другую главу"));
    }

    if (hidden) {
        category = QString::fromUtf8(kCategoryHidden);
        errors.append(QStringLiteral("Серия скрыта"));
    } else if (single && slotList[0].options.size() == 1 && slotList[0].sample().conflicts.isEmpty()) {
        category = QString::fromUtf8(kCategorySingle);
    } else if (!errors.isEmpty()) {
        category = QString::fromUtf8(kCategoryCheck);
    } else if (active.has_value()) {
        category = changed() ? QString::fromUtf8(kCategoryUpdate) : QString::fromUtf8(kCategoryReady);
    } else if (duplicate) {
        category = QString::fromUtf8(kCategoryCheck);
    }
}

std::vector<PlannedPage> pageNames(const Series& series, int minDigits) {
    const int totalPages = series.pageCount();
    const int width = std::max(minDigits, static_cast<int>(QString::number(totalPages).size()));
    std::vector<PlannedPage> out;
    out.reserve(static_cast<std::size_t>(totalPages));
    int n = 0;
    for (const Item* it : series.selected()) {
        for (const Page& page : it->pages) {
            ++n;
            const QString numStr = QString::number(n).rightJustified(width, QLatin1Char('0'));
            out.push_back({it, &page, numStr + pageSuffix(page.name)});
        }
    }
    return out;
}

std::vector<Series> groupSeries(const std::vector<Item>& items,
                                const DecisionsMap& decisions,
                                const QMap<QString, JsonObject>* active,
                                const ItemSuggester& customSuggester) {
    const ItemSuggester suggester =
        customSuggester ? customSuggester
                        : (gDefaultChronologySuggester ? gDefaultChronologySuggester
                                                       : ItemSuggester(&suggestChronology));

    QHash<QString, int> copies;
    for (const Item& it : items) {
        if (!it.digest.isEmpty() && !it.digest.startsWith(QStringLiteral("meta:"))) {
            copies[it.digest] += 1;
        }
    }

    struct StoryBinding {
        QString sid;
        const JsonObject* story = nullptr;
        int position = 0;
        QString digest;
    };
    QHash<QString, StoryBinding> storiesByUid;
    for (auto it = decisions.constBegin(); it != decisions.constEnd(); ++it) {
        if (it.key().first != QLatin1String("story") || !it.value().isObject()) {
            continue;
        }
        const QString& sid = it.key().second;
        const JsonObject& story = it.value().asObject();
        const JsonValue* entriesVal = story.find(QStringLiteral("entries"));
        if (entriesVal == nullptr || !entriesVal->isArray()) {
            continue;
        }
        const JsonArray& entries = entriesVal->asArray();
        const JsonValue* positionsVal = story.find(QStringLiteral("positions"));
        const JsonArray* positions = (positionsVal && positionsVal->isArray()) ? &positionsVal->asArray() : nullptr;

        for (std::size_t idx = 0; idx < entries.size(); ++idx) {
            if (!entries[idx].isArray()) continue;
            const JsonArray& pair = entries[idx].asArray();
            if (pair.size() < 2) continue;
            const QString uid = pair[0].toString();
            const QString dig = pair[1].toString();
            const int pos = (positions != nullptr && idx < positions->size())
                                ? static_cast<int>((*positions)[idx].toInt64(static_cast<qint64>(idx + 1)))
                                : static_cast<int>(idx + 1);
            storiesByUid.insert(uid, {sid, &story, pos, dig});
        }
    }

    QMap<QString, std::vector<Item>> groups;
    std::vector<PreparedRecord> prepared;
    prepared.reserve(items.size());

    for (Item it : items) {
        const auto editIt = decisions.constFind({QStringLiteral("edit"), it.uid});
        const bool hasEdit = (editIt != decisions.constEnd() && editIt->isObject());
        if (hasEdit) {
            const JsonObject& editObj = editIt->asObject();
            if (editObj.value(QStringLiteral("digest")).toString() == it.digest) {
                if (const JsonValue* fv = editObj.find(QStringLiteral("fields"));
                    fv != nullptr && fv->isObject()) {
                    applyEditFields(it, fv->asObject());
                    it.conflicts.clear();
                    it.warnings.append(QStringLiteral("Ручная правка"));
                }
            } else {
                it.conflicts.append(QStringLiteral("Файлы изменились после правки"));
            }
        }

        const auto storyIt = storiesByUid.constFind(it.uid);
        if (storyIt != storiesByUid.constEnd()) {
            const StoryBinding& sb = storyIt.value();
            if (it.digest != sb.digest) {
                it.conflicts.append(QStringLiteral("Состав изменился • перепроверьте ручной сборник"));
            }
            it.title = sb.story->value(QStringLiteral("title")).toString();
            it.author = sb.story->value(QStringLiteral("author")).toString();
            it.number = QString::number(sb.position);
            it.marker.clear();
            it.volume.clear();
            groups[sb.sid].push_back(std::move(it));
            continue;
        }

        const bool separate = decisions.value({QStringLiteral("split"), it.uid}).toBool(false);
        if (!hasEdit && !separate && suggester) {
            it = suggester(it);
        }
        const QString author = resolveAuthorAlias(it.author, decisions);
        prepared.push_back({std::move(it), author, separate});
    }

    const auto authorMap = resolveAuthorNames(prepared);
    for (PreparedRecord& rec : prepared) {
        if (!rec.separate && !rec.author.isEmpty()) {
            const QString ak = canonicalAuthorKey(rec.author);
            if (authorMap.contains(ak)) {
                rec.author = authorMap.value(ak);
            }
        }
    }
    const auto titleMap = resolveTitleClusters(prepared);

    for (PreparedRecord& rec : prepared) {
        const QString groupTitle =
            rec.separate ? rec.item.title : titleMap.value({key(rec.author), rec.item.title}, rec.item.title);
        const QString sid = identifier(JsonArray{
            JsonValue(key(groupTitle)),
            JsonValue(key(rec.author)),
            JsonValue(rec.separate ? rec.item.uid : QString()),
        });
        rec.item.author = rec.author;
        rec.item.title = groupTitle;
        groups[sid].push_back(std::move(rec.item));
    }

    std::vector<Series> result;
    result.reserve(static_cast<std::size_t>(groups.size()));

    for (auto gIt = groups.begin(); gIt != groups.end(); ++gIt) {
        const QString& sid = gIt.key();
        std::vector<Item>& members = gIt.value();
        if (members.empty()) {
            continue;
        }

        const auto storyDecIt = decisions.constFind({QStringLiteral("story"), sid});
        const JsonObject* storyObj =
            (storyDecIt != decisions.constEnd() && storyDecIt->isObject()) ? &storyDecIt->asObject() : nullptr;
        const JsonObject* evidenceObj = nullptr;
        if (storyObj != nullptr) {
            if (const JsonValue* ev = storyObj->find(QStringLiteral("evidence"));
                ev != nullptr && ev->isObject()) {
                evidenceObj = &ev->asObject();
            }
        }

        std::sort(members.begin(), members.end(), [](const Item& a, const Item& b) {
            return itemSortKey(a) < itemSortKey(b);
        });

        // Insertion-ordered map of slot_key -> options
        QStringList slotOrder;
        QHash<QString, std::vector<Item>> positions;
        for (const Item& it : members) {
            const QString slotKey = identifier(JsonArray{
                JsonValue(sid),
                JsonValue(key(it.volume)),
                JsonValue(numberKeyToJson(numberKey(it.number))),
                JsonValue(markerOrder(it.marker)),
            });
            if (!positions.contains(slotKey)) {
                slotOrder.append(slotKey);
            }
            positions[slotKey].push_back(it);
        }

        std::vector<Slot> builtSlots;
        builtSlots.reserve(static_cast<std::size_t>(slotOrder.size()));
        bool duplicate = false;

        for (const QString& token : slotOrder) {
            auto& options = positions[token];
            Slot slot;
            slot.sid = token;
            slot.label = chapterLabel(options.front());
            slot.options = std::move(options);

            if (evidenceObj != nullptr && storyObj != nullptr) {
                const QString unit = evidenceObj->value(QStringLiteral("unit")).toString();
                slot.label = QStringLiteral("%1 %2").arg(unit, slot.options.front().number);
                const int numInt = slot.options.front().number.toInt();
                const JsonArray& posArr = storyObj->value(QStringLiteral("positions")).asArray();
                const JsonArray& reasonsArr = evidenceObj->value(QStringLiteral("reasons")).asArray();
                for (std::size_t pIdx = 0; pIdx < posArr.size(); ++pIdx) {
                    if (static_cast<int>(posArr[pIdx].toInt64()) == numInt && pIdx < reasonsArr.size()) {
                        slot.basis = QStringLiteral("Оглавление · ") + reasonsArr[pIdx].toString();
                        break;
                    }
                }
            }

            const auto choiceIt = decisions.constFind({QStringLiteral("choice"), token});
            if (choiceIt != decisions.constEnd() && !choiceIt->isNull()) {
                if (choiceIt->isString() && choiceIt->toString() == QLatin1String("skip")) {
                    slot.excluded = true;
                } else if (choiceIt->isArray() && choiceIt->asArray().size() == 2) {
                    const QString wantUid = choiceIt->asArray()[0].toString();
                    const QString wantDigest = choiceIt->asArray()[1].toString();
                    for (const Item& opt : slot.options) {
                        if (opt.uid == wantUid && opt.digest == wantDigest) {
                            slot.selected = opt;
                            break;
                        }
                    }
                    slot.stale = !slot.selected.has_value();
                }
            } else if (slot.options.size() == 1) {
                slot.selected = slot.options.front();
            }

            for (const Item& opt : slot.options) {
                if (copies.value(opt.digest, 0) > 1) {
                    duplicate = true;
                    slot.notes.append(QStringLiteral("Есть точные копии страниц всей главы"));
                    break;
                }
            }
            if (slot.selected.has_value()) {
                slot.notes.append(slot.selected->warnings);
            }
            builtSlots.push_back(std::move(slot));
        }

        const auto ordIt = decisions.constFind({QStringLiteral("order"), sid});
        if (ordIt != decisions.constEnd() && ordIt->isArray()) {
            const JsonArray& seq = ordIt->asArray();
            if (!seq.empty()) {
                QHash<QString, int> priorities;
                for (std::size_t i = 0; i < seq.size(); ++i) {
                    priorities.insert(seq[i].toString(), static_cast<int>(i));
                }
                const int fallback = static_cast<int>(seq.size());
                std::stable_sort(builtSlots.begin(), builtSlots.end(), [&](const Slot& a, const Slot& b) {
                    return priorities.value(a.sid, fallback) < priorities.value(b.sid, fallback);
                });
            }
        }

        Series s;
        s.sid = sid;
        s.title = members.front().title;
        s.author = members.front().author;
        s.slotList = std::move(builtSlots);
        s.total = static_cast<int>(decisions.value({QStringLiteral("total"), sid}).toInt64(0));
        if (active != nullptr && active->contains(sid)) {
            s.active = active->value(sid);
        }
        s.hidden = decisions.value({QStringLiteral("hide"), sid}).toBool(false);
        s.duplicate = duplicate;
        s.assess();

        if (storyObj != nullptr) {
            if (evidenceObj != nullptr) {
                s.notes.prepend(QStringLiteral("Оглавление от %1  •  %2")
                                    .arg(evidenceObj->value(QStringLiteral("checked")).toString(),
                                         evidenceObj->value(QStringLiteral("source")).toString()));
                const int count = static_cast<int>(evidenceObj->value(QStringLiteral("count")).toInt64(0));
                QSet<int> present;
                for (const Item* selIt : s.selected()) {
                    present.insert(selIt->number.toInt());
                }
                if (s.total == 0 && s.errors.isEmpty()) {
                    s.coverage = QStringLiteral("В плане • %1 из %2 позиций оглавления")
                                     .arg(present.size())
                                     .arg(count);
                }
                QStringList missingPos;
                for (int p = 1; p <= count; ++p) {
                    if (!present.contains(p)) {
                        missingPos.append(QString::number(p));
                    }
                }
                if (!missingPos.isEmpty()) {
                    s.partial = true;
                    s.notes.prepend(QStringLiteral("Вне плана по оглавлению • ") +
                                    missingPos.join(QStringLiteral(", ")));
                }
            } else {
                s.notes.prepend(QStringLiteral("Ручной сборник • порядок задан пользователем"));
            }
            const JsonValue* entVal = storyObj->find(QStringLiteral("entries"));
            const std::size_t expectedLen = (entVal && entVal->isArray()) ? entVal->asArray().size() : 0;
            if (members.size() != expectedLen) {
                s.errors.append(QStringLiteral("Доступны не все папки ручного сборника • проверьте состав"));
            }
        }

        for (const Item& m : members) {
            if (!m.releaseSource.isEmpty()) {
                s.notes.prepend(QStringLiteral("Предложен порядок цифровых выпусков. Номера условные • ") +
                                m.releaseSource);
                break;
            }
        }

        result.push_back(std::move(s));
    }

    std::sort(result.begin(), result.end(), [](const Series& a, const Series& b) {
        return natural(a.title) < natural(b.title);
    });
    return result;
}

Series customSeries(const QString& title,
                    const QString& author,
                    const std::vector<Item>& items,
                    const QString& sidOverride,
                    const std::optional<JsonObject>& active) {
    QString sid = sidOverride;
    if (sid.isEmpty()) {
        JsonArray parts;
        parts.emplace_back(QStringLiteral("custom"));
        parts.emplace_back(key(title));
        parts.emplace_back(key(author));
        for (const Item& it : items) {
            parts.emplace_back(it.uid);
        }
        sid = identifier(parts);
    }

    std::vector<Slot> builtSlots;
    builtSlots.reserve(items.size());
    for (std::size_t idx = 0; idx < items.size(); ++idx) {
        const int num = static_cast<int>(idx + 1);
        Item ordered = items[idx];
        ordered.number = QString::number(num);
        ordered.volume.clear();
        ordered.marker.clear();

        Slot sl;
        sl.sid = identifier(JsonArray{JsonValue(sid), JsonValue(num), JsonValue(ordered.uid)});
        sl.label = QStringLiteral("Часть %1").arg(num);
        sl.options.push_back(ordered);
        sl.selected = std::move(ordered);
        builtSlots.push_back(std::move(sl));
    }

    Series s;
    s.sid = std::move(sid);
    s.title = title.trimmed();
    s.author = author.trimmed();
    s.slotList = std::move(builtSlots);
    s.total = 0;
    s.active = active;
    s.assess();

    QStringList filteredErrs;
    for (const QString& e : s.errors) {
        if (!e.startsWith(QStringLiteral("Одна позиция"))) {
            filteredErrs.append(e);
        }
    }
    s.errors = std::move(filteredErrs);

    if (s.errors.isEmpty()) {
        s.coverage = QStringLiteral("Глав в сборке • %1").arg(items.size());
        if (s.active.has_value()) {
            s.category = s.changed() ? QString::fromUtf8(kCategoryUpdate) : QString::fromUtf8(kCategoryReady);
        } else {
            s.category = QString::fromUtf8(kCategoryNew);
        }
    }
    return s;
}

}  // namespace mma::core
