#pragma once

#include <QString>
#include <QStringList>

namespace mma::core {

struct DemoConfig {
    QStringList sources;
    QString target;
    QString archive;  ///< ".cbz"
};

/// Generate the isolated synthetic demo library (5 works / 13 chapters with generated PNG pages
/// and ComicInfo.xml, matching Python 1.8.0 demo.py) inside `baseDir`.
/// Safe and idempotent: never touches user collections or real profiles.
DemoConfig createDemoLibrary(const QString& baseDir);

}  // namespace mma::core
