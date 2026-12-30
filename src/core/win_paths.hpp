#pragma once

#include <QString>
#include <QStringList>

#include <optional>
#include <vector>

namespace mma::core {

struct WinFileStat {
    quint64 dev = 0;
    quint64 ino = 0;
    qint64 size = 0;
    qint64 mtimeNs = 0;
    quint32 attributes = 0;
    quint32 linkCount = 0;

    bool isDir() const noexcept;
    bool isRegularFile() const noexcept;
    bool isLink() const noexcept;
};

struct WinDirEntry {
    QString name;
    QString fullPath;
    quint32 attributes = 0;
    qint64 size = 0;
    qint64 mtimeNs = 0;

    bool isDir() const noexcept;
    bool isRegularFile() const noexcept;
    bool isLink() const noexcept;
};

/// Check if a path is an absolute Windows path (drive-letter or UNC).
bool isAbsoluteWinPath(const QString& path);

/// Normalize separators to native '\', collapse '.'/'..', drop trailing '\' except drive root.
QString normalizeWinPath(const QString& path);

/// Canonical case-insensitive comparison key for Windows paths.
QString winPathKey(const QString& path);

/// True if two paths refer to the same Windows path (case-insensitive, separator-normalized).
bool winPathsEqual(const QString& a, const QString& b);

/// True if `child` equals `parent` or is strictly inside `parent` (component-boundary aware).
bool isRelativeTo(const QString& child, const QString& parent);

/// Path component list (drive root + segments) for sorting by depth and relative path computation.
QStringList winPathParts(const QString& path);

/// Relative path components from `root` to `path` (empty if equal or unrelated).
QStringList relativePathParts(const QString& path, const QString& root);

/// Parent directory path (empty if already at filesystem root).
QString winParentPath(const QString& path);

/// Final path component (directory or filename).
QString winFileName(const QString& path);

/// Join parent directory and single child name using native separator.
QString winJoinPath(const QString& dir, const QString& child);

/// Convert to extended-length Windows path (`\\?\...`) when needed for long paths (>240 chars).
QString toWinLongPath(const QString& nativePath);

/// Strip `\\?\` or `\\?\UNC\` prefix returned by Win32 APIs.
QString stripWinExtendedPrefix(const QString& path);

/// Low-level Win32 lstat (does NOT follow symlinks/junctions). Returns std::nullopt on OS error.
std::optional<WinFileStat> tryLstatWin(const QString& path, QString* errorOut = nullptr);

/// Low-level Win32 lstat; throws mma::diag::AppError(..., "OSError") on failure.
WinFileStat lstatWin(const QString& path);

/// Verify `path` is an existing absolute real directory with no symlinks/junctions in any ancestor,
/// and return its canonical case-exact path.
/// Throws AppError(..., "ValueError") on relative path or link/non-dir; AppError(..., "OSError") if missing/inaccessible.
QString realDir(const QString& path);

/// Enumerate direct entries of `dirPath` without following symlinks/junctions.
/// Throws AppError(..., "OSError") if directory cannot be opened/read.
std::vector<WinDirEntry> enumerateDirectory(const QString& dirPath);

}  // namespace mma::core
