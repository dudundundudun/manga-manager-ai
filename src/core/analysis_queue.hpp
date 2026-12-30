#pragma once
#include "core/vision_identity.hpp"

namespace mma::core {
struct AnalysisOptions { bool dlsite = false, ehentai = false; QString profile; };
struct AnalysisReport {
    QString state;
    int done = 0, total = 0;
    QStringList lines;
};
AnalysisReport analysisStatus(Store& store);
AnalysisReport runAnalysis(Store& store, const std::vector<Item>& selected, const AnalysisOptions& options,
                           bool resume, const std::function<bool()>& paused = {}, const VisionCheck& check = {},
                           const std::function<void(int,int,const QString&)>& progress = {}, const VisionAsk& mock = {});
}  // namespace mma::core
