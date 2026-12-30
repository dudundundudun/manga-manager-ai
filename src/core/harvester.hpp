#pragma once

#include "core/storage.hpp"

namespace mma::core {

struct DownloadMonitor {
    struct Snapshot {
        QString signature;
        bool verified = false;
    };
    QMap<QString, Snapshot> snapshots;
};

struct DownloadReport {
    QStringList ready;
    QStringList review;
    bool pending = false;
    bool changed = false;
};

// Called after debounce, on the confirmation timer, and periodically for lost events.
// A new profile starts with an empty monitor and reconciles the entire selection.
DownloadReport pollDownloads(DownloadMonitor& state, Store& store, const QStringList& roots,
                             const std::function<void()>& check = {});

}  // namespace mma::core
