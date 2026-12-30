#pragma once

#include "core/duplicates.hpp"
#include "core/fileops.hpp"
#include "core/storage.hpp"

#include <QString>
#include <QStringList>

#include <optional>
#include <vector>

namespace mma::core {

/// Request to move selected confirmed duplicate copies of one keeper to Windows Recycle Bin (E10).
struct DuplicateCleanupRequest {
    QString keeperUid;
    QString keeperPath;
    QStringList targetUids;
    QStringList targetPaths;
};

/// Result of immediate pre-action live byte-by-byte verification against the keeper on disk.
struct DuplicateCleanupVerification {
    bool ok = false;
    QString keeperPath;
    QStringList verifiedTargetPaths;
    QStringList verifiedTargetUids;
    qint64 verifiedReclaimableBytes = 0;
    QStringList blockedReasons;
};

struct DuplicateCleanupOutcome {
    bool executed = false;
    QString keeperPath;
    QStringList trashedPaths;
    QStringList trashedUids;
    qint64 freedBytes = 0;
    QStringList blockedReasons;
};

/// Build a cleanup request from a C07 ExactCopyGroup (keeper = grp.entries[grp.keeperIndex],
/// targets = all other entries).
std::optional<DuplicateCleanupRequest> buildCleanupRequestFromGroup(const ExactCopyGroup& group);

/// Perform strict, live, uncached verification directly from disk immediately before moving to Recycle Bin:
/// 1. Validates keeper and every target via `validateManagedPath` (no roots, no escapes, no symlinks/junctions).
/// 2. Guarantees the last copy (keeper) is NEVER included in targets and exists intact on disk.
/// 3. Rejects NTFS hard links sharing physical (dev, ino) with any file in the keeper.
/// 4. Compares exact page composition, page counts, sizes, AND every single byte of every page.
/// 5. Protects differing `ComicInfo.xml`, extra attachments, and nested subdirectories.
DuplicateCleanupVerification verifyDuplicateCleanupBeforeTrash(
    const DuplicateCleanupRequest& request,
    const QStringList& allowedRoots,
    const std::function<void()>& check = {});

/// Verify live byte-by-byte immediately before moving verified duplicates strictly to the Windows Recycle Bin
/// (`moveToTrash` — permanent deletion is strictly forbidden), then remove trashed UIDs from `store`.
/// Throws mma::diag::AppError on total rejection or Recycle Bin failure without deleting anything permanently.
DuplicateCleanupOutcome executeDuplicateCleanupToTrash(
    Store& store,
    const DuplicateCleanupRequest& request,
    const QStringList& allowedRoots,
    const RecycleBackend& recycleBackend = {},
    const std::function<void()>& check = {});

}  // namespace mma::core
