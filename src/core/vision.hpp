#pragma once
#include "core/local_ai.hpp"
#include <QImage>

namespace mma::core {
using VisionCheck = std::function<void()>;
using VisionAsk = std::function<QString(const QImage&, const QString&, const VisionCheck&)>;
struct VisionPair {
    LocalModel model;
    QString projector, fingerprint;
};
VisionPair visionPair(const LocalModel& model);
class VisionSession {
public:
    explicit VisionSession(const VisionPair& pair, const VisionCheck& check = {});
    QString ask(const QImage& image, const QString& prompt, const VisionCheck& check = {}) const;
private:
    LocalAiSession session_;
    QString secret_;
};
}  // namespace mma::core
