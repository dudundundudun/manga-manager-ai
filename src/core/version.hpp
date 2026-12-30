#pragma once

#include <QString>

namespace mma {

inline constexpr const char* kAppName = "Manga Manager AI";
inline constexpr const char* kAppVersion = "1.8.0";
inline constexpr const char* kPreviewVersion = "1.8.0";

QString appDisplayVersion(bool preview = false);

}  // namespace mma
