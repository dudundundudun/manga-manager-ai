#pragma once

#include "core/image_analysis.hpp"
#include "core/models.hpp"
#include "core/zip_reader.hpp"

#include <QImage>
#include <QObject>
#include <QSize>
#include <QString>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <list>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace mma::ui {

struct LoadedPageFrame {
    int pageIndex = -1;
    quint64 generation = 0;
    QImage image;
    QSize originalSize;
    QString format;
    bool ok = false;
    bool fromCache = false;
    QString error;
};

/// Single-session manga reader backend:
/// - Keeps ONE open `core::ArchiveReader` per archive reading session (re-opened ONLY if archive file changed on disk).
/// - Maintains a memory-bounded LRU cache of decoded page `QImage`s.
/// - Runs a dedicated background thread to prefetch neighbor pages safely under memory limits.
/// - Detects on-disk file replacement (mtime/size) and invalidates stale cached frames automatically.
/// - Tags every async decode with a monotonic generation so resize / navigate / close never emits stale frames.
class ReaderSession : public QObject {
    Q_OBJECT

public:
    static constexpr std::size_t kDefaultMaxCacheBytes = 64ULL * 1024 * 1024;  // 64 MiB
    static constexpr int kDefaultMaxCacheEntries = 16;

    explicit ReaderSession(const core::Item& item,
                           std::size_t maxCacheBytes = kDefaultMaxCacheBytes,
                           int maxCacheEntries = kDefaultMaxCacheEntries,
                           QObject* parent = nullptr);
    ~ReaderSession() override;

    ReaderSession(const ReaderSession&) = delete;
    ReaderSession& operator=(const ReaderSession&) = delete;

    const core::Item& item() const noexcept { return item_; }
    int pageCount() const noexcept { return static_cast<int>(item_.pages.size()); }

    /// Synchronously load a page (hits LRU cache unless file changed on disk; reuses single open ArchiveReader).
    LoadedPageFrame loadPageSync(int pageIndex, int maxDecodeSide = 1600, quint64 generation = 0);

    /// Request asynchronous decode on background worker thread; delivers `pageReady(LoadedPageFrame)`
    /// ONLY if `generation` is still >= `minValidGeneration()` and session is not shut down.
    void requestPageAsync(int pageIndex, int maxDecodeSide, quint64 generation);

    /// Schedule background prefetch of nearby pages (`index + 1`, `index + 2`, `index - 1`).
    void prefetchNeighbors(int centerIndex, int maxDecodeSide, quint64 generation, int radius = 2);

    /// Invalidate all pending async jobs older than `newMinGeneration`.
    void advanceMinGeneration(quint64 newMinGeneration);

    /// Stop background worker cleanly and release open archive handle.
    void shutdown();

    /// Wait until background prefetch queue is idle (for deterministic testing).
    bool waitForIdle(int timeoutMs = 5000);

    // --- Diagnostics & test inspection metrics ---
    int archiveOpenCount() const noexcept { return archiveOpenCount_.load(); }
    int cacheHitCount() const noexcept { return cacheHitCount_.load(); }
    int prefetchCompletedCount() const noexcept { return prefetchCompletedCount_.load(); }
    int staleDroppedCount() const noexcept { return staleDroppedCount_.load(); }
    std::size_t cacheBytes() const;
    int cacheEntryCount() const;
    std::size_t maxCacheBytes() const noexcept { return maxCacheBytes_; }
    bool isPageCached(int pageIndex, int maxDecodeSide) const;

signals:
    void pageReady(const mma::ui::LoadedPageFrame& frame);

private:
    struct PageStamp {
        qint64 size = -1;
        qint64 mtime = -1;
        bool valid = false;
        bool operator==(const PageStamp& o) const = default;
    };

    struct CacheKey {
        int pageIndex = -1;
        int maxDecodeSide = 0;
        bool operator==(const CacheKey& o) const = default;
    };

    struct CacheKeyHash {
        std::size_t operator()(const CacheKey& k) const noexcept {
            return (static_cast<std::size_t>(k.pageIndex) << 16) ^ static_cast<std::size_t>(k.maxDecodeSide);
        }
    };

    struct CacheEntry {
        CacheKey key;
        PageStamp stamp;
        QImage image;
        QSize originalSize;
        QString format;
        std::size_t bytes = 0;
    };

    struct WorkJob {
        int pageIndex = -1;
        int maxDecodeSide = 1600;
        quint64 generation = 0;
        bool emitResult = false;
    };

    PageStamp currentSourceStampLocked(int pageIndex) const;
    QByteArray readPageBytesLocked(int pageIndex, PageStamp& outStamp, QString& outError);
    LoadedPageFrame decodeInternal(int pageIndex, int maxDecodeSide, quint64 generation);
    void putCacheLocked(const CacheKey& key,
                        const PageStamp& stamp,
                        const QImage& img,
                        const QSize& origSize,
                        const QString& fmt);
    void workerLoop();

    core::Item item_;
    std::size_t maxCacheBytes_ = kDefaultMaxCacheBytes;
    int maxCacheEntries_ = kDefaultMaxCacheEntries;

    // Single open ArchiveReader guarded by ioMutex_
    mutable std::mutex ioMutex_;
    std::unique_ptr<core::ArchiveReader> archiveReader_;
    PageStamp openArchiveStamp_;

    // Memory-bounded LRU cache guarded by cacheMutex_
    mutable std::mutex cacheMutex_;
    std::list<CacheEntry> lru_;
    std::unordered_map<CacheKey, std::list<CacheEntry>::iterator, CacheKeyHash> cacheMap_;
    std::size_t currentCacheBytes_ = 0;

    // Background worker queue
    mutable std::mutex queueMutex_;
    std::condition_variable queueCv_;
    std::condition_variable idleCv_;
    std::deque<WorkJob> queue_;
    bool activeJob_ = false;
    bool stopping_ = false;
    std::thread worker_;

    std::atomic<quint64> minValidGen_{0};
    std::atomic<int> archiveOpenCount_{0};
    std::atomic<int> cacheHitCount_{0};
    std::atomic<int> prefetchCompletedCount_{0};
    std::atomic<int> staleDroppedCount_{0};
};

}  // namespace mma::ui

Q_DECLARE_METATYPE(mma::ui::LoadedPageFrame)
