#pragma once

#include "core/json_codec.hpp"
#include "core/models.hpp"
#include "core/planner.hpp"
#include "core/storage.hpp"

#include <QMap>
#include <QString>

#include <optional>
#include <vector>

namespace mma::core {

inline constexpr const char* kReadingStateSettingKey = "reading_state_v1";

struct BookmarkEntry {
    QString pageName;
    QString pageDigest;
    int pageIndex = 0;
    QString label;
    qint64 createdTs = 0;

    JsonObject toJson() const;
    static BookmarkEntry fromJson(const JsonValue& v);
    bool operator==(const BookmarkEntry& other) const = default;
};

struct ReadingProgress {
    QString uid;
    int pageIndex = 0;
    QString pageName;
    QString pageDigest;
    int totalPages = 0;
    qint64 lastReadTs = 0;
    qint64 syncRev = 0;
    bool favorite = false;
    std::vector<BookmarkEntry> bookmarks;

    bool isStarted() const noexcept { return lastReadTs > 0 && totalPages > 0; }
    bool isInProgress() const noexcept { return isStarted() && pageIndex >= 0 && (pageIndex + 1) < totalPages; }
    bool isFinished() const noexcept { return isStarted() && (pageIndex + 1) >= totalPages; }
    double progressFraction() const noexcept;

    JsonObject toJson() const;
    static ReadingProgress fromJson(const QString& uid, const JsonValue& v);
    bool operator==(const ReadingProgress& other) const = default;
};

/// Resolve a saved page reference back into `item.pages` by content digest first (when real hash),
/// then by page filename (case-insensitive), and finally by clamped numeric index.
int resolvePageIndex(const Item& item,
                     const QString& pageName,
                     const QString& pageDigest,
                     int fallbackIndex) noexcept;

/// Load / save per-edition reading progress, bookmarks, and favorites in SQLite `settings`
/// under `reading_state_v1` (preserving Python 1.8.0 schema `user_version=1`).
QMap<QString, ReadingProgress> loadAllReadingStates(Store& store);
ReadingProgress loadReadingState(Store& store, const QString& uid);
void saveReadingState(Store& store, const ReadingProgress& state);

/// Update reading position (index + pageName + pageDigest + totalPages + timestamp) in Store.
ReadingProgress updateReadingPosition(Store& store, const Item& item, int pageIndex);

/// Result of optimistic two-device reading position sync (L03).
struct ReadingSyncResult {
    bool ok = false;
    bool conflict = false;
    int serverPage = 0;       ///< 1-based current page stored on PC (0 if unread)
    int clientPage = 0;       ///< 1-based page proposed by remote device
    int recommendedPage = 0;  ///< 1-based suggested resolution page
    qint64 updatedTs = 0;
    qint64 syncRev = 0;
    ReadingProgress state;
};

/// Synchronize reading position from a phone/tablet/client into Store using optimistic concurrency
/// (`baseSyncRev`). Preserves bookmarks & favorite. Returns `conflict = true` without overwriting
/// when PC moved to a different page since `baseSyncRev` (or when `force` carries an outdated rev).
ReadingSyncResult syncReadingPosition(Store& store,
                                      const Item& item,
                                      int pageIndex,
                                      qint64 baseSyncRev,
                                      bool force = false,
                                      qint64 nowSec = 0);

/// Toggle favorite flag for `uid` and persist; returns the new favorite value.
bool toggleFavorite(Store& store, const QString& uid);

/// Toggle bookmark for `(item, pageIndex)` and persist; returns true if added, false if removed.
bool toggleBookmark(Store& store, const Item& item, int pageIndex, const QString& label = {});

/// Resolve the index of an existing bookmark matching `pageIndex` (by digest/name/index), or -1.
int findBookmarkIndex(const ReadingProgress& state, const Item& item, int pageIndex) noexcept;

/// Determine the next chapter to read after `current`, respecting manual story order (`story` decisions)
/// and skipped/excluded slots (`skip` decisions) in `seriesList` (or grouped on-the-fly if empty).
std::optional<Item> findNextChapter(const Item& current,
                                    const std::vector<Item>& allItems,
                                    const DecisionsMap& decisions,
                                    const std::vector<Series>& seriesList = {});

/// Chapter span inside a published ready collection mapped strictly to output page indices (E11).
struct PublishedChapterSpan {
    int chapterIndex = 0;
    QString label;
    QString sourcePath;
    int startPageIndex = 0;
    int pageCount = 0;

    bool containsPage(int pageIndex) const noexcept {
        return pageIndex >= startPageIndex && pageIndex < (startPageIndex + pageCount);
    }
    bool operator==(const PublishedChapterSpan& other) const = default;
};

struct PublishedCollectionReaderData {
    Item item;
    std::vector<PublishedChapterSpan> chapters;
    bool readingFromArchive = false;
};

/// Stable reading-state UID for a published series (survives rebuilds & rollbacks across versions).
QString readyCollectionReadingUid(const QString& seriesSid);

/// Build a readable Item and chapter map strictly from a published plan's output folder or archive
/// (`dest` or `archivePath(dest, ext)`), without accessing the original source library.
std::optional<PublishedCollectionReaderData> buildPublishedReadableItem(
    const JsonObject& plan,
    bool preferArchive = false,
    QString* errorOut = nullptr);

/// Return the chapter index containing `pageIndex` (or -1 if none).
int findPublishedChapterForPage(const std::vector<PublishedChapterSpan>& chapters,
                                int pageIndex) noexcept;

}  // namespace mma::core
