#pragma once

#include "core/models.hpp"
#include "core/storage.hpp"

#include <QString>
#include <QStringList>

#include <functional>

namespace mma::core {

/// Testable backend hooks for Windows Recycle Bin and Explorer (never touch real OS Trash in unit tests).
using RecycleBackend = std::function<void(const QStringList& validatedPaths)>;
using ExplorerBackend = std::function<bool(const QString& resolvedPath)>;

/// Validate that `path` exists, is not a symlink/junction, is not a drive root,
/// is not one of `allowedRoots` themselves, and resides strictly inside one of `allowedRoots`.
/// Throws mma::diag::AppError(..., "FileOpError") on any violation.
QString validateManagedPath(const QString& path, const QStringList& allowedRoots);

/// Validate a single Windows filename/folder name (rejects empty, `.`, `..`, invalid chars,
/// trailing dot/space, and reserved Windows device names CON/PRN/AUX/NUL/COM1..9/LPT1..9).
QString validateNewFilename(const QString& newName);

/// Safely move one or more paths strictly inside `allowedRoots` to the Windows Recycle Bin
/// (`SHFileOperationW` with `FOF_ALLOWUNDO`). Never falls back to permanent deletion on failure.
QStringList moveToTrash(const QStringList& paths,
                        const QStringList& allowedRoots,
                        const RecycleBackend& backend = {});

/// Safely rename a folder or archive on disk inside `allowedRoots`.
/// Preserves file extension when `keepExt == true` on regular files.
/// Blocks genuine collisions while allowing case-only renames on NTFS.
QString renamePathOnDisk(const QString& path,
                         const QString& newName,
                         const QStringList& allowedRoots,
                         bool keepExt = false);

/// Rename a library Item on disk and update its SQLite snapshot while preserving UID, tags (`work_meta`),
/// graph `relation_edges`, `decisions`, and B03 metadata separation + manual title override priority.
Item renameItemInStore(Store& store,
                       const Item& item,
                       const QString& newName,
                       const QStringList& allowedRoots);

/// Highlight a folder or archive file in Windows Explorer (`/select,`).
bool revealInExplorer(const QString& path, const ExplorerBackend& backend = {});

}  // namespace mma::core
