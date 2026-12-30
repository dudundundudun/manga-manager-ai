#pragma once

#include "core/models.hpp"
#include <functional>

namespace mma::core {

struct MikoCopy {
    QString uid, source, folder, revision;
    QStringList filenames;
};

MikoCopy prepareMikoCopy(const Item& item, const QString& workspace, const QStringList& libraryRoots,
                         const std::function<void()>& check = {});
void verifyMikoCopy(const Item& item, const MikoCopy& copy, const std::function<void()>& check = {});

}  // namespace mma::core
