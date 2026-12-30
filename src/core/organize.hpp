#pragma once

#include "core/builder.hpp"
#include "core/models.hpp"

#include <QString>
#include <QStringList>

#include <vector>

namespace mma::core {

struct OrganizeEntry {
    Item item;
    QString owner;

    /// Compute relative 3-level destination path `owner\title\edition` (sanitized via safeName).
    /// Throws mma::diag::AppError(..., "ValueError") on empty owner or forbidden `.` / `..` / `.mma-*` segments.
    QString relativePath() const;

    /// Build a single-input plan fragment for checkSources().
    JsonObject sourcePlan() const;
};

/// Return non-empty Russian reason if `item` cannot be organized (offline, conflicts, no/empty pages).
QString organizeBlockedReason(const Item& item);

/// Verify `parent` is a real directory (not a symlink/junction) containing no image pages.
void validateOrganizeParent(const QString& parent);

struct OrganizeOptions {
    ProgressCallback progress;
    CancelCheck check;
    FreeSpaceProvider freeSpace;
};

struct OrganizeResult {
    QStringList copied;
    QStringList skipped;
};

/// Copy each selected edition independently into `<target>\<owner>\<title>\<edition>`,
/// preserving original page names and boundaries, skipping existing folders, rejecting
/// overlapping roots/targets and collisions, and cleaning up temporary stages on cancel/error.
OrganizeResult organizeEditions(const std::vector<OrganizeEntry>& entries,
                                const QStringList& sources,
                                const QString& target,
                                const QString& appDir,
                                const OrganizeOptions& options = {});

}  // namespace mma::core
