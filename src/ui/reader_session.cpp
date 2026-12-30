#include "ui/reader_session.hpp"

#include "core/win_paths.hpp"

#include <QDir>
#include <QFile>
#include <QMetaObject>

#include <algorithm>
#include <chrono>

namespace mma::ui {

namespace {

int registerMetaTypeOnce() {
    static const int id = qRegisterMetaType<LoadedPageFrame>("mma::ui::LoadedPageFrame");
    return id;
}

}  // namespace

ReaderSession::ReaderSession(const core::Item& item,
                             std::size_t maxCacheBytes,
                             int maxCacheEntries,
                             QObject* parent)
    : QObject(parent),
      item_(item),
      maxCacheBytes_(std::max<std::size_t>(64 * 1024, maxCacheBytes)),
      maxCacheEntries_(std::max(1, maxCacheEntries)) {
    (void)registerMetaTypeOnce();
    worker_ = std::thread([this]() { workerLoop(); });
}

ReaderSession::~ReaderSession() {
    shutdown();
}

void ReaderSession::shutdown() {
    {
        std::lock_guard<std::mutex> lk(queueMutex_);
        if (stopping_) {
            return;
        }
        stopping_ = true;
        queue_.clear();
    }
    minValidGen_.store(UINT64_MAX, std::memory_order_release);
    queueCv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
    {
        std::lock_guard<std::mutex> lk(ioMutex_);
        archiveReader_.reset();
    }
    {
        std::lock_guard<std::mutex> lk(cacheMutex_);
        cacheMap_.clear();
        lru_.clear();
        currentCacheBytes_ = 0;
    }
}

void ReaderSession::advanceMinGeneration(quint64 newMinGeneration) {
    quint64 cur = minValidGen_.load(std::memory_order_acquire);
    while (newMinGeneration > cur && !minValidGen_.compare_exchange_weak(cur, newMinGeneration)) {
    }
    std::lock_guard<std::mutex> lk(queueMutex_);
    auto it = queue_.begin();
    while (it != queue_.end()) {
        if (it->emitResult && it->generation < newMinGeneration) {
            staleDroppedCount_.fetch_add(1, std::memory_order_relaxed);
            it = queue_.erase(it);
        } else {
            ++it;
        }
    }
}

ReaderSession::PageStamp ReaderSession::currentSourceStampLocked(int pageIndex) const {
    PageStamp st;
    if (item_.offline || pageIndex < 0 || static_cast<std::size_t>(pageIndex) >= item_.pages.size()) {
        return st;
    }
    const QString targetPath = item_.isArchive
                                   ? item_.path
                                   : core::normalizeWinPath(QDir(item_.path).filePath(
                                         item_.pages[static_cast<std::size_t>(pageIndex)].name));
    const auto statOpt = core::tryLstatWin(targetPath);
    if (statOpt.has_value()) {
        st.size = statOpt->size;
        st.mtime = statOpt->mtimeNs;
        st.valid = true;
    }
    return st;
}

QByteArray ReaderSession::readPageBytesLocked(int pageIndex, PageStamp& outStamp, QString& outError) {
    outStamp = currentSourceStampLocked(pageIndex);
    if (!outStamp.valid) {
        outError = QStringLiteral("Файл страницы недоступен");
        return {};
    }

    const core::Page& pg = item_.pages[static_cast<std::size_t>(pageIndex)];
    if (item_.isArchive) {
        try {
            // Re-open archive ONLY on first read or if the archive file changed on disk!
            if (!archiveReader_ || !(openArchiveStamp_ == outStamp)) {
                archiveReader_.reset();
                archiveReader_ = std::make_unique<core::ArchiveReader>(item_.path);
                openArchiveStamp_ = outStamp;
                archiveOpenCount_.fetch_add(1, std::memory_order_relaxed);
                // Archive changed -> invalidate all cached entries
                std::lock_guard<std::mutex> clk(cacheMutex_);
                cacheMap_.clear();
                lru_.clear();
                currentCacheBytes_ = 0;
            }
            return archiveReader_->readEntryBytes(pg.name);
        } catch (const std::exception& ex) {
            outError = QString::fromUtf8(ex.what());
            return {};
        }
    }

    const QString fullPath = core::normalizeWinPath(QDir(item_.path).filePath(pg.name));
    QFile f(core::toWinLongPath(fullPath));
    if (!f.open(QIODevice::ReadOnly)) {
        outError = QStringLiteral("Не удалось открыть файл: %1").arg(f.errorString());
        return {};
    }
    return f.readAll();
}

void ReaderSession::putCacheLocked(const CacheKey& key,
                                   const PageStamp& stamp,
                                   const QImage& img,
                                   const QSize& origSize,
                                   const QString& fmt) {
    const std::size_t imgBytes = static_cast<std::size_t>(std::max<qsizetype>(1, img.sizeInBytes()));

    // Remove existing entry for same key if present
    if (const auto existing = cacheMap_.find(key); existing != cacheMap_.end()) {
        currentCacheBytes_ -= existing->second->bytes;
        lru_.erase(existing->second);
        cacheMap_.erase(existing);
    }

    // If a single image is larger than the entire cache budget, still evict others
    // and only cache it if it fits within budget (keeps strict memory cap!).
    if (imgBytes > maxCacheBytes_) {
        return;
    }

    while (!lru_.empty() &&
           (currentCacheBytes_ + imgBytes > maxCacheBytes_ ||
            static_cast<int>(lru_.size()) >= maxCacheEntries_)) {
        const auto victim = std::prev(lru_.end());
        currentCacheBytes_ -= victim->bytes;
        cacheMap_.erase(victim->key);
        lru_.erase(victim);
    }

    CacheEntry entry;
    entry.key = key;
    entry.stamp = stamp;
    entry.image = img;
    entry.originalSize = origSize;
    entry.format = fmt;
    entry.bytes = imgBytes;
    lru_.push_front(std::move(entry));
    cacheMap_[key] = lru_.begin();
    currentCacheBytes_ += imgBytes;
}

LoadedPageFrame ReaderSession::decodeInternal(int pageIndex, int maxDecodeSide, quint64 generation) {
    LoadedPageFrame frame;
    frame.pageIndex = pageIndex;
    frame.generation = generation;

    if (item_.offline || pageIndex < 0 || static_cast<std::size_t>(pageIndex) >= item_.pages.size()) {
        frame.error = QStringLiteral("Страница недоступна");
        return frame;
    }

    const CacheKey ck{pageIndex, maxDecodeSide};
    PageStamp liveStamp;
    {
        std::lock_guard<std::mutex> iolk(ioMutex_);
        liveStamp = currentSourceStampLocked(pageIndex);
    }

    // 1. Check LRU cache (only hit if on-disk file stamp STILL matches!)
    if (liveStamp.valid) {
        std::lock_guard<std::mutex> clk(cacheMutex_);
        const auto it = cacheMap_.find(ck);
        if (it != cacheMap_.end()) {
            if (it->second->stamp == liveStamp) {
                lru_.splice(lru_.begin(), lru_, it->second);
                frame.image = it->second->image;
                frame.originalSize = it->second->originalSize;
                frame.format = it->second->format;
                frame.ok = true;
                frame.fromCache = true;
                cacheHitCount_.fetch_add(1, std::memory_order_relaxed);
                return frame;
            }
            // File was replaced on disk -> evict stale cached entry!
            currentCacheBytes_ -= it->second->bytes;
            lru_.erase(it->second);
            cacheMap_.erase(it);
        }
    }

    // 2. Read raw bytes from single open ArchiveReader or folder
    QByteArray raw;
    PageStamp readStamp;
    QString readErr;
    {
        std::lock_guard<std::mutex> iolk(ioMutex_);
        raw = readPageBytesLocked(pageIndex, readStamp, readErr);
    }
    if (!readErr.isEmpty() || raw.isEmpty()) {
        frame.error = readErr.isEmpty() ? QStringLiteral("Пустой файл страницы") : readErr;
        return frame;
    }

    // 3. Decode with EXIF auto-transform and 90 MP decompression-bomb guard
    const core::DecodedPageImage dec = core::decodeImageBytes(raw, maxDecodeSide);
    if (!dec.ok) {
        frame.error = dec.error;
        return frame;
    }

    frame.image = dec.image;
    frame.originalSize = dec.originalSize;
    frame.format = dec.format;
    frame.ok = true;
    frame.fromCache = false;

    {
        std::lock_guard<std::mutex> clk(cacheMutex_);
        putCacheLocked(ck, readStamp, dec.image, dec.originalSize, dec.format);
    }
    return frame;
}

LoadedPageFrame ReaderSession::loadPageSync(int pageIndex, int maxDecodeSide, quint64 generation) {
    return decodeInternal(pageIndex, maxDecodeSide, generation);
}

void ReaderSession::requestPageAsync(int pageIndex, int maxDecodeSide, quint64 generation) {
    if (pageIndex < 0 || pageIndex >= pageCount()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lk(queueMutex_);
        if (stopping_) return;
        // Prioritize foreground page requests at the front of the queue
        queue_.push_front(WorkJob{pageIndex, maxDecodeSide, generation, true});
    }
    queueCv_.notify_one();
}

void ReaderSession::prefetchNeighbors(int centerIndex, int maxDecodeSide, quint64 generation, int radius) {
    if (pageCount() <= 1 || radius <= 0) {
        return;
    }
    std::vector<int> targets;
    for (int d = 1; d <= radius; ++d) {
        if (centerIndex + d < pageCount()) targets.push_back(centerIndex + d);
        if (centerIndex - d >= 0) targets.push_back(centerIndex - d);
    }
    if (targets.empty()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lk(queueMutex_);
        if (stopping_) return;
        for (int idx : targets) {
            if (isPageCached(idx, maxDecodeSide)) continue;
            bool alreadyQueued = false;
            for (const WorkJob& j : queue_) {
                if (j.pageIndex == idx && j.maxDecodeSide == maxDecodeSide) {
                    alreadyQueued = true;
                    break;
                }
            }
            if (!alreadyQueued) {
                queue_.push_back(WorkJob{idx, maxDecodeSide, generation, false});
            }
        }
    }
    queueCv_.notify_one();
}

void ReaderSession::workerLoop() {
    while (true) {
        WorkJob job;
        {
            std::unique_lock<std::mutex> lk(queueMutex_);
            queueCv_.wait(lk, [this]() { return stopping_ || !queue_.empty(); });
            if (stopping_) {
                break;
            }
            job = queue_.front();
            queue_.pop_front();
            activeJob_ = true;
        }

        const quint64 minGen = minValidGen_.load(std::memory_order_acquire);
        if (job.emitResult && job.generation < minGen) {
            staleDroppedCount_.fetch_add(1, std::memory_order_relaxed);
        } else {
            LoadedPageFrame frame = decodeInternal(job.pageIndex, job.maxDecodeSide, job.generation);
            if (job.emitResult) {
                if (job.generation < minValidGen_.load(std::memory_order_acquire)) {
                    staleDroppedCount_.fetch_add(1, std::memory_order_relaxed);
                } else {
                    QMetaObject::invokeMethod(
                        this,
                        [this, frame = std::move(frame)]() {
                            if (frame.generation < minValidGen_.load(std::memory_order_acquire)) {
                                staleDroppedCount_.fetch_add(1, std::memory_order_relaxed);
                                return;
                            }
                            emit pageReady(frame);
                        },
                        Qt::QueuedConnection);
                }
            } else if (frame.ok) {
                prefetchCompletedCount_.fetch_add(1, std::memory_order_relaxed);
            }
        }

        {
            std::lock_guard<std::mutex> lk(queueMutex_);
            activeJob_ = false;
            if (queue_.empty()) {
                idleCv_.notify_all();
            }
        }
    }
}

bool ReaderSession::waitForIdle(int timeoutMs) {
    std::unique_lock<std::mutex> lk(queueMutex_);
    return idleCv_.wait_for(lk, std::chrono::milliseconds(timeoutMs),
                            [this]() { return stopping_ || (queue_.empty() && !activeJob_); });
}

std::size_t ReaderSession::cacheBytes() const {
    std::lock_guard<std::mutex> lk(cacheMutex_);
    return currentCacheBytes_;
}

int ReaderSession::cacheEntryCount() const {
    std::lock_guard<std::mutex> lk(cacheMutex_);
    return static_cast<int>(lru_.size());
}

bool ReaderSession::isPageCached(int pageIndex, int maxDecodeSide) const {
    std::lock_guard<std::mutex> lk(cacheMutex_);
    return cacheMap_.find(CacheKey{pageIndex, maxDecodeSide}) != cacheMap_.end();
}

}  // namespace mma::ui
