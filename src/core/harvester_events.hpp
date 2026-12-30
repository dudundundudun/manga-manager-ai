#pragma once

#include "core/harvester.hpp"

namespace mma::core {
struct DownloadEvent {
    QString id;
    QString publication;
    QString pathKey;
    int pages = 0;
    QString fingerprint;
};
struct DownloadInbox {
    QString folder;
    QMap<QString, DownloadEvent> completed;
    QList<DownloadEvent> queries;

    static DownloadInbox read(Store& store, const QStringList& roots, DownloadReport& report,
                              const std::function<void()>& check);
    void reply(Store& store, const DownloadEvent& event, bool downloaded, const QString& signature = {}) const;
};
}  // namespace mma::core
