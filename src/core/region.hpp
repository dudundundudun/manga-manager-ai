#pragma once
#include "core/vision.hpp"
#include "core/storage.hpp"

namespace mma::core {
QRect mapRegion(const QRect& selection, const QRect& displayedPage, const QRect& crop,
                const QSize& decoded, const QSize& original);
struct RegionTranslation {
    QString original, russian;
    bool cached = false;
};
RegionTranslation translateRegion(Store& store, const Item& item, int page, const QRect& originalRegion,
                                  const QString& sourceLang, const QString& fingerprint,
                                  const VisionAsk& ask, const VisionCheck& check = {});
}  // namespace mma::core
