#pragma once

#include "core/models.hpp"
#include "core/storage.hpp"

#include <QHash>
#include <QString>
#include <QStringList>

#include <functional>
#include <vector>

namespace mma::core {

enum class ExactCopyKind {
    PagesOnlyMatch,    ///< «Совпадают страницы» (identical page bytes, differs in XML/attachments/container)
    FullContentMatch,  ///< «Полностью совпадает содержимое» (pages + ComicInfo.xml + attachments match)
    DifferentEdition,  ///< «Другое издание» (matched page count+sizes prefilter, but page SHA-256 differs)
};

QString exactCopyKindLabel(ExactCopyKind kind);

/// Separate SHA-256 page hash cache used by exact-copy scanning so Item.uid, Item.digest,
/// and `meta:` decisions in the main index are NEVER mutated.
class ExactCopyHashCache {
public:
    QString lookup(const QString& itemPath, const Page& page) const;
    void store(const QString& itemPath, const Page& page, const QString& sha256);

    qsizetype size() const noexcept { return cache_.size(); }
    void clear() noexcept { cache_.clear(); }

    /// Optional persistence inside Store settings under a dedicated non-breaking key.
    void loadFromStore(const Store& store);
    void saveToStore(Store& store) const;

private:
    static QString makeKey(const QString& itemPath, const Page& page);
    QHash<QString, QString> cache_;
};

struct ExactCopyEntry {
    QString uid;
    QString root;
    QString path;
    QString title;
    QString author;
    QString lang;
    bool isArchive = false;
    int pageCount = 0;
    qint64 totalBytes = 0;       ///< Disk bytes of this copy (pages + xml + attachments, or archive file size)
    qint64 reclaimableBytes = 0; ///< Honest bytes freed if THIS copy is deleted (0 for keeper or hardlinked bytes)
    bool isKeeper = false;
    bool sharesHardlink = false;
    bool hasXml = false;
    QString xmlSha256;
    QStringList attachmentNames;
    QStringList warnings;
    QStringList differencesFromKeeper;
};

struct ExactCopyGroup {
    QString pagesDigest;
    ExactCopyKind kind = ExactCopyKind::PagesOnlyMatch;
    int keeperIndex = 0;
    bool xmlDiffers = false;
    bool attachmentsDiffer = false;
    bool formatDiffers = false;
    qint64 reclaimableBytes = 0;
    std::vector<ExactCopyEntry> entries;
};

struct DifferentEditionNote {
    QStringList paths;
    int pageCount = 0;
    ExactCopyKind kind = ExactCopyKind::DifferentEdition;
    QString reason;
};

struct ExactCopyReport {
    std::vector<ExactCopyGroup> groups;
    std::vector<DifferentEditionNote> differentEditions;
    qint64 totalReclaimableBytes = 0;
    int candidateItemsChecked = 0;
    int hashedPages = 0;
    int cacheHits = 0;
    QStringList errors;
};

struct ExactCopyOptions {
    ExactCopyHashCache* cache = nullptr;
    std::function<void(int, int, const QString&)> progress;
    std::function<void()> check;
};

/// Scan all items across all roots for verified exact copies without mutating items, UIDs, or `meta:` decisions.
/// Stage 1: prefilter by (page count, exact sequence of page sizes).
/// Stage 2: verify SHA-256 of every page for candidates using the separate hash cache.
/// Stage 3: compare ComicInfo.xml and extra attachments, and calculate honest reclaimable bytes
///          excluding the kept copy and shared NTFS hard links.
ExactCopyReport findExactCopies(const std::vector<Item>& items, const ExactCopyOptions& options = {});

}  // namespace mma::core
