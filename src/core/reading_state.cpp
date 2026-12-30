#include "core/reading_state.hpp"

#include "core/builder.hpp"
#include "core/win_paths.hpp"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>

#include <algorithm>

namespace mma::core {

namespace {

bool isRealContentDigest(const QString& digest) {
    return !digest.isEmpty() && !digest.startsWith(QLatin1String("meta:"));
}

bool bookmarkMatchesPage(const BookmarkEntry& bm, const Page& pg, int pageIndex) {
    if (isRealContentDigest(bm.pageDigest) && isRealContentDigest(pg.digest) &&
        bm.pageDigest == pg.digest) {
        return true;
    }
    if (!bm.pageName.isEmpty() && bm.pageName.compare(pg.name, Qt::CaseInsensitive) == 0) {
        return true;
    }
    return bm.pageName.isEmpty() && bm.pageDigest.isEmpty() && bm.pageIndex == pageIndex;
}

}  // namespace

JsonObject BookmarkEntry::toJson() const {
    JsonObject obj;
    obj.insert(QStringLiteral("page_name"), JsonValue(pageName));
    obj.insert(QStringLiteral("page_digest"), JsonValue(pageDigest));
    obj.insert(QStringLiteral("page_index"), JsonValue(static_cast<qint64>(pageIndex)));
    obj.insert(QStringLiteral("label"), JsonValue(label));
    obj.insert(QStringLiteral("created_ts"), JsonValue(createdTs));
    return obj;
}

BookmarkEntry BookmarkEntry::fromJson(const JsonValue& v) {
    BookmarkEntry b;
    if (!v.isObject()) return b;
    const auto& obj = v.asObject();
    b.pageName = obj.value(QStringLiteral("page_name")).toString();
    b.pageDigest = obj.value(QStringLiteral("page_digest")).toString();
    b.pageIndex = static_cast<int>(obj.value(QStringLiteral("page_index")).toInt64(0));
    b.label = obj.value(QStringLiteral("label")).toString();
    b.createdTs = obj.value(QStringLiteral("created_ts")).toInt64(0);
    return b;
}

double ReadingProgress::progressFraction() const noexcept {
    if (!isStarted() || totalPages <= 0) {
        return 0.0;
    }
    const double frac = static_cast<double>(pageIndex + 1) / static_cast<double>(totalPages);
    return std::clamp(frac, 0.0, 1.0);
}

JsonObject ReadingProgress::toJson() const {
    JsonObject obj;
    obj.insert(QStringLiteral("page_index"), JsonValue(static_cast<qint64>(pageIndex)));
    obj.insert(QStringLiteral("page_name"), JsonValue(pageName));
    obj.insert(QStringLiteral("page_digest"), JsonValue(pageDigest));
    obj.insert(QStringLiteral("total_pages"), JsonValue(static_cast<qint64>(totalPages)));
    obj.insert(QStringLiteral("last_read_ts"), JsonValue(lastReadTs));
    if (syncRev > 0) {
        obj.insert(QStringLiteral("sync_rev"), JsonValue(syncRev));
    }
    obj.insert(QStringLiteral("favorite"), JsonValue(favorite));
    JsonArray bms;
    for (const BookmarkEntry& b : bookmarks) {
        bms.push_back(JsonValue(b.toJson()));
    }
    obj.insert(QStringLiteral("bookmarks"), JsonValue(std::move(bms)));
    return obj;
}

ReadingProgress ReadingProgress::fromJson(const QString& uid, const JsonValue& v) {
    ReadingProgress rp;
    rp.uid = uid;
    if (!v.isObject()) return rp;
    const auto& obj = v.asObject();
    rp.pageIndex = static_cast<int>(obj.value(QStringLiteral("page_index")).toInt64(0));
    rp.pageName = obj.value(QStringLiteral("page_name")).toString();
    rp.pageDigest = obj.value(QStringLiteral("page_digest")).toString();
    rp.totalPages = static_cast<int>(obj.value(QStringLiteral("total_pages")).toInt64(0));
    rp.lastReadTs = obj.value(QStringLiteral("last_read_ts")).toInt64(0);
    rp.syncRev = obj.value(QStringLiteral("sync_rev")).toInt64(0);
    rp.favorite = obj.value(QStringLiteral("favorite")).toBool(false);
    if (const auto* arr = obj.find(QStringLiteral("bookmarks")); arr && arr->isArray()) {
        for (const auto& el : arr->asArray()) {
            rp.bookmarks.push_back(BookmarkEntry::fromJson(el));
        }
    }
    return rp;
}

int resolvePageIndex(const Item& item,
                     const QString& pageName,
                     const QString& pageDigest,
                     int fallbackIndex) noexcept {
    if (item.pages.empty()) {
        return 0;
    }
    const int n = static_cast<int>(item.pages.size());

    // 1. Exact real content digest match (survives renaming & renumbering!)
    if (isRealContentDigest(pageDigest)) {
        for (int i = 0; i < n; ++i) {
            if (item.pages[static_cast<std::size_t>(i)].digest == pageDigest) {
                return i;
            }
        }
    }

    // 2. Exact page filename match (survives inserted/removed neighbor pages!)
    if (!pageName.isEmpty()) {
        for (int i = 0; i < n; ++i) {
            if (item.pages[static_cast<std::size_t>(i)].name.compare(pageName, Qt::CaseInsensitive) == 0) {
                return i;
            }
        }
    }

    // 3. Clamped fallback index
    return std::clamp(fallbackIndex, 0, n - 1);
}

QMap<QString, ReadingProgress> loadAllReadingStates(Store& store) {
    QMap<QString, ReadingProgress> out;
    if (store.isClosed()) {
        return out;
    }
    const auto raw = store.get(QString::fromUtf8(kReadingStateSettingKey));
    if (!raw.has_value() || !raw->isObject()) {
        return out;
    }
    const auto& obj = raw->asObject();
    for (const auto& [uid, val] : obj.entries()) {
        out.insert(uid, ReadingProgress::fromJson(uid, val));
    }
    return out;
}

ReadingProgress loadReadingState(Store& store, const QString& uid) {
    if (uid.isEmpty() || store.isClosed()) {
        ReadingProgress empty;
        empty.uid = uid;
        return empty;
    }
    const auto all = loadAllReadingStates(store);
    const auto it = all.constFind(uid);
    if (it != all.constEnd()) {
        return it.value();
    }
    ReadingProgress empty;
    empty.uid = uid;
    return empty;
}

void saveReadingState(Store& store, const ReadingProgress& state) {
    if (state.uid.isEmpty() || store.isClosed()) {
        return;
    }
    JsonObject root;
    if (const auto raw = store.get(QString::fromUtf8(kReadingStateSettingKey));
        raw.has_value() && raw->isObject()) {
        root = raw->asObject();
    }
    root.insert(state.uid, JsonValue(state.toJson()));
    store.set(QString::fromUtf8(kReadingStateSettingKey), JsonValue(std::move(root)));
}

ReadingProgress updateReadingPosition(Store& store, const Item& item, int pageIndex) {
    ReadingProgress st = loadReadingState(store, item.uid);
    if (item.pages.empty()) {
        return st;
    }
    const int clamped = std::clamp(pageIndex, 0, static_cast<int>(item.pages.size()) - 1);
    const Page& pg = item.pages[static_cast<std::size_t>(clamped)];
    const bool positionChanged = !st.isStarted() || st.pageIndex != clamped || st.pageDigest != pg.digest;
    st.uid = item.uid;
    st.pageIndex = clamped;
    st.pageName = pg.name;
    st.pageDigest = pg.digest;
    st.totalPages = static_cast<int>(item.pages.size());
    st.lastReadTs = QDateTime::currentSecsSinceEpoch();
    if (positionChanged) {
        st.syncRev += 1;
    }
    saveReadingState(store, st);
    return st;
}

ReadingSyncResult syncReadingPosition(Store& store,
                                      const Item& item,
                                      int pageIndex,
                                      qint64 baseSyncRev,
                                      bool force,
                                      qint64 nowSec) {
    ReadingSyncResult res;
    if (item.pages.empty() || item.uid.isEmpty() || store.isClosed()) {
        return res;
    }
    ReadingProgress st = loadReadingState(store, item.uid);
    const int n = static_cast<int>(item.pages.size());
    const int clamped = std::clamp(pageIndex, 0, n - 1);
    const int serverIdx = st.isStarted()
                              ? resolvePageIndex(item, st.pageName, st.pageDigest, st.pageIndex)
                              : -1;
    res.clientPage = clamped + 1;
    res.serverPage = serverIdx >= 0 ? (serverIdx + 1) : 0;
    res.updatedTs = st.lastReadTs;
    res.syncRev = st.syncRev;
    res.state = st;

    // Two-device conflict detection:
    // - Without force: if PC advanced/changed since baseSyncRev to a different page, report conflict.
    // - With force: caller must echo the latest server syncRev (proving it saw PC's current page).
    if (st.syncRev != baseSyncRev) {
        if (!force && serverIdx >= 0 && serverIdx == clamped) {
            // Both devices converged to the exact same page -> no conflict.
            res.ok = true;
            res.recommendedPage = clamped + 1;
            return res;
        }
        if (force || (serverIdx >= 0 && serverIdx != clamped)) {
            res.conflict = true;
            res.recommendedPage = std::max(res.serverPage, res.clientPage);
            return res;
        }
    }

    const Page& pg = item.pages[static_cast<std::size_t>(clamped)];
    st.uid = item.uid;
    st.pageIndex = clamped;
    st.pageName = pg.name;
    st.pageDigest = pg.digest;
    st.totalPages = n;
    st.lastReadTs = nowSec > 0 ? nowSec : QDateTime::currentSecsSinceEpoch();
    st.syncRev += 1;
    saveReadingState(store, st);

    res.ok = true;
    res.conflict = false;
    res.serverPage = clamped + 1;
    res.recommendedPage = clamped + 1;
    res.updatedTs = st.lastReadTs;
    res.syncRev = st.syncRev;
    res.state = st;
    return res;
}

bool toggleFavorite(Store& store, const QString& uid) {
    ReadingProgress st = loadReadingState(store, uid);
    st.uid = uid;
    st.favorite = !st.favorite;
    saveReadingState(store, st);
    return st.favorite;
}

int findBookmarkIndex(const ReadingProgress& state, const Item& item, int pageIndex) noexcept {
    if (item.pages.empty() || pageIndex < 0 || pageIndex >= static_cast<int>(item.pages.size())) {
        return -1;
    }
    const Page& pg = item.pages[static_cast<std::size_t>(pageIndex)];
    for (int i = 0; i < static_cast<int>(state.bookmarks.size()); ++i) {
        if (bookmarkMatchesPage(state.bookmarks[static_cast<std::size_t>(i)], pg, pageIndex)) {
            return i;
        }
    }
    return -1;
}

bool toggleBookmark(Store& store, const Item& item, int pageIndex, const QString& label) {
    if (item.uid.isEmpty() || item.pages.empty()) {
        return false;
    }
    const int clamped = std::clamp(pageIndex, 0, static_cast<int>(item.pages.size()) - 1);
    ReadingProgress st = loadReadingState(store, item.uid);
    st.uid = item.uid;

    const int existingIdx = findBookmarkIndex(st, item, clamped);
    if (existingIdx >= 0) {
        st.bookmarks.erase(st.bookmarks.begin() + existingIdx);
        saveReadingState(store, st);
        return false;
    }

    const Page& pg = item.pages[static_cast<std::size_t>(clamped)];
    BookmarkEntry entry;
    entry.pageName = pg.name;
    entry.pageDigest = pg.digest;
    entry.pageIndex = clamped;
    entry.label = label.trimmed().isEmpty()
                      ? QStringLiteral("Стр. %1 (%2)").arg(clamped + 1).arg(pg.name)
                      : label.trimmed();
    entry.createdTs = QDateTime::currentSecsSinceEpoch();
    st.bookmarks.push_back(std::move(entry));
    saveReadingState(store, st);
    return true;
}

std::optional<Item> findNextChapter(const Item& current,
                                    const std::vector<Item>& allItems,
                                    const DecisionsMap& decisions,
                                    const std::vector<Series>& seriesList) {
    std::vector<Series> localSeries;
    const std::vector<Series>& series = seriesList.empty()
                                            ? (localSeries = groupSeries(allItems, decisions))
                                            : seriesList;

    for (const Series& s : series) {
        if (s.hidden) continue;
        int foundSlot = -1;
        for (int si = 0; si < static_cast<int>(s.slotList.size()); ++si) {
            const Slot& sl = s.slotList[static_cast<std::size_t>(si)];
            if (sl.selected.has_value() && sl.selected->uid == current.uid) {
                foundSlot = si;
                break;
            }
            for (const Item& opt : sl.options) {
                if (opt.uid == current.uid) {
                    foundSlot = si;
                    break;
                }
            }
            if (foundSlot >= 0) break;
        }
        if (foundSlot < 0) continue;

        for (int nextIdx = foundSlot + 1; nextIdx < static_cast<int>(s.slotList.size()); ++nextIdx) {
            const Slot& nextSlot = s.slotList[static_cast<std::size_t>(nextIdx)];
            if (nextSlot.excluded) {
                continue;
            }
            // Prefer the slot's explicitly selected edition if online
            if (nextSlot.selected.has_value() && !nextSlot.selected->offline) {
                return *nextSlot.selected;
            }
            // Otherwise prefer matching language if available
            if (!current.lang.isEmpty()) {
                for (const Item& opt : nextSlot.options) {
                    if (!opt.offline && opt.lang.compare(current.lang, Qt::CaseInsensitive) == 0) {
                        return opt;
                    }
                }
            }
            for (const Item& opt : nextSlot.options) {
                if (!opt.offline) {
                    return opt;
                }
            }
        }
        return std::nullopt;
    }

    return std::nullopt;
}

QString readyCollectionReadingUid(const QString& seriesSid) {
    return seriesSid.isEmpty() ? QString() : (QStringLiteral("ready:") + seriesSid);
}

std::optional<PublishedCollectionReaderData> buildPublishedReadableItem(
    const JsonObject& plan,
    bool preferArchive,
    QString* errorOut) {
    const QString dest = normalizeWinPath(plan.value(QStringLiteral("dest")).toString());
    const QString ext = plan.value(QStringLiteral("archive")).toString();
    const QString arcPath = (!dest.isEmpty() && !ext.isEmpty()) ? archivePath(dest, ext) : QString();
    const QString sid = plan.value(QStringLiteral("series")).toString();

    const bool destExists = !dest.isEmpty() && QDir(dest).exists();
    const bool arcExists = !arcPath.isEmpty() && QFileInfo::exists(arcPath) && QFileInfo(arcPath).isFile();

    std::vector<Page> pages;
    std::vector<PublishedChapterSpan> chapters;
    QString firstOutName;

    if (const JsonValue* inputsVal = plan.find(QStringLiteral("inputs"));
        inputsVal != nullptr && inputsVal->isArray()) {
        int chapterIdx = 0;
        for (const JsonValue& srcVal : inputsVal->asArray()) {
            if (!srcVal.isObject()) {
                continue;
            }
            const JsonObject& src = srcVal.asObject();
            const QString srcPath = src.value(QStringLiteral("path")).toString();
            const JsonValue* pagesVal = src.find(QStringLiteral("pages"));
            if (pagesVal == nullptr || !pagesVal->isArray() || pagesVal->asArray().empty()) {
                continue;
            }
            PublishedChapterSpan span;
            span.chapterIndex = chapterIdx++;
            span.sourcePath = srcPath;
            span.label = winFileName(srcPath);
            if (span.label.isEmpty()) {
                span.label = QStringLiteral("Глава %1").arg(span.chapterIndex + 1);
            }
            span.startPageIndex = static_cast<int>(pages.size());

            for (const JsonValue& pgVal : pagesVal->asArray()) {
                if (!pgVal.isArray() || pgVal.asArray().size() < 4) {
                    continue;
                }
                const JsonArray& tup = pgVal.asArray();
                Page pg;
                pg.name = tup[3].toString();
                pg.size = tup[1].toInt64(0);
                pg.digest = tup[2].toString();
                if (firstOutName.isEmpty()) {
                    firstOutName = pg.name;
                }
                pages.push_back(std::move(pg));
                span.pageCount += 1;
            }
            if (span.pageCount > 0) {
                chapters.push_back(std::move(span));
            }
        }
    }

    if (pages.empty()) {
        if (errorOut) *errorOut = QStringLiteral("В карте страниц сборника нет страниц.");
        return std::nullopt;
    }

    const bool archiveOnly = plan.value(QStringLiteral("archive_only")).toBool(false);
    const bool destHasFirstPage = destExists && !firstOutName.isEmpty() &&
                                  QFileInfo::exists(winJoinPath(dest, firstOutName));

    bool useArchive = false;
    if (archiveOnly) {
        if (!arcExists) {
            if (errorOut) {
                *errorOut = QStringLiteral("Архив CBZ не найден на диске:\n%1").arg(arcPath);
            }
            return std::nullopt;
        }
        useArchive = true;
    } else if (preferArchive && arcExists) {
        useArchive = true;
    } else if (destHasFirstPage) {
        useArchive = false;
    } else if (arcExists) {
        useArchive = true;
    } else if (destExists) {
        useArchive = false;
    } else {
        if (errorOut) {
            *errorOut = QStringLiteral("Опубликованная папка и архив не найдены на диске:\n%1").arg(dest);
        }
        return std::nullopt;
    }

    PublishedCollectionReaderData data;
    data.readingFromArchive = useArchive;
    data.item.uid = !sid.isEmpty() ? readyCollectionReadingUid(sid)
                                   : (QStringLiteral("ready:") + plan.value(QStringLiteral("id")).toString());
    data.item.path = useArchive ? arcPath : dest;
    data.item.isArchive = useArchive;
    data.item.title = plan.value(QStringLiteral("title")).toString();
    data.item.author = plan.value(QStringLiteral("author")).toString();
    data.item.offline = false;
    data.item.pages = std::move(pages);
    data.item.digest = computeItemDigest(data.item.pages);
    data.chapters = std::move(chapters);
    return data;
}

int findPublishedChapterForPage(const std::vector<PublishedChapterSpan>& chapters,
                                int pageIndex) noexcept {
    for (int i = 0; i < static_cast<int>(chapters.size()); ++i) {
        if (chapters[static_cast<std::size_t>(i)].containsPage(pageIndex)) {
            return i;
        }
    }
    return -1;
}

}  // namespace mma::core
