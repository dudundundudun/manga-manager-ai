#include "core/version.hpp"

namespace mma {

QString appDisplayVersion(bool preview) {
    return QString::fromUtf8(preview ? kPreviewVersion : kAppVersion);
}

}  // namespace mma
