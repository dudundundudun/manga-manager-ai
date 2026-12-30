#pragma once
#include "core/vision.hpp"
#include "core/online.hpp"
#include "core/storage.hpp"

namespace mma::core {
struct CoverHint {
    QString titleJp, circle, author;
    QStringList evidence;
};
CoverHint readCover(const Item& item, const VisionAsk& ask, bool dlsite, bool ehentai,
                    const VisionCheck& check = {}, const HttpTransport& transport = {});
void applyCoverHint(Store& store, const Item& item, const CoverHint& hint, bool replace = false);
}  // namespace mma::core
