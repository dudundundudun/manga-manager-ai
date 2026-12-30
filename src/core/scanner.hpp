#pragma once

#include "core/models.hpp"
#include "core/win_paths.hpp"

#include <QString>
#include <QStringList>

#include <functional>
#include <optional>
#include <vector>

namespace mma::core {

inline constexpr int kMaxScanDepth = 16;

/// Supported image, archive, and video file predicates.
bool isPageFile(const QString& name);
bool isArchiveFile(const QString& name);
bool isVideoFile(const QString& name);

/// Guard against Zip Slip, Windows backslashes, absolute paths, hidden dotfiles, and __MACOSX.
bool safeZipMember(const QString& name);

/// Compute SHA-256 hex digest of a file on disk, invoking `check()` per 1 MiB chunk.
QString hashFile(const QString& filePath, const std::function<void()>& check = {});

/// Read raw bytes of a page from a folder or supported archive without disk extraction.
QByteArray readPageBytes(const QString& itemPath, const QString& pageName, bool isArchive = false);

/// Compute real SHA-256 hashes for any pages scanned in fast (`meta:`) mode.
Item& ensureItemHashes(Item& item, const std::function<void()>& check = {});

/// Compute page-level warnings (duplicate numbers, gaps, duplicate hashes, zero-byte files).
QStringList pageWarnings(const std::vector<Page>& pages);

struct ValidatedDirs {
    QStringList roots;
    QString output;  ///< Empty if target was empty
};

/// Validate source roots, optional target output folder, and optional app data folder.
/// Mirrors Python scanner.validate_dirs (raises ValueError on invalid overlap/link/target-with-pages;
/// offline missing roots stay in roots without masking live children).
ValidatedDirs validateDirs(const QStringList& sources,
                           const QString& target = {},
                           const QString& appDir = {});

struct DuplicatePhysicalPage {
    QString firstItemPath;
    QString firstPageName;
    QString secondItemPath;
    QString secondPageName;
    quint64 dev = 0;
    quint64 ino = 0;
};

/// Detect hard-linked or duplicated physical pages across scanned items via (dev, ino).
std::vector<DuplicatePhysicalPage> findDuplicatePhysicalPages(const std::vector<Item>& items);

struct ScanOptions {
    QString target;
    QString appDir;
    std::vector<Item> previous;
    bool fast = false;
    std::function<void(int, int, const QString&)> progress;
    std::function<void()> check;
    /// Optional test seam for simulating OS directory read errors without mutating NTFS ACLs.
    std::function<std::vector<WinDirEntry>(const QString&)> dirEnumerator;
};

/// Describe a scanned folder or archive into an Item (using B02 parser + B03 metadata separation).
Item describeItem(const QString& root,
                  const QString& itemPath,
                  std::vector<Page> pages,
                  const XmlReadResult& xmlResult,
                  bool nested,
                  bool mixed,
                  bool isArchive = false);

/// Infer unclosed-leading-bracket authors from known library authors (matches scanner.infer_unclosed_authors).
void inferUnclosedAuthors(std::vector<Item>& items);

/// Infer flat numeric chapter suffixes when sibling folders corroborate the sequence (matches scanner.infer_flat_numbers).
void inferFlatNumbers(std::vector<Item>& items);

/// Walk configured source roots and build a ScanReport.
ScanReport scanLibrary(const QStringList& sources, const ScanOptions& options = {});

}  // namespace mma::core
