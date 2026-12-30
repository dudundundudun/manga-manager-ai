#pragma once

#include "core/local_ai.hpp"

namespace mma::core {

struct MikoServer {
    quint16 port = 8000;
    JsonObject health;
};

using MikoLaunch = std::function<bool(const ProcessLaunchSpec&)>;

MikoServer probeMiko(quint16 port, const std::function<void()>& check = {});
MikoServer connectMiko(quint16 port, const QString& studioDir,
                       const std::function<void()>& check = {},
                       const MikoLaunch& launch = {},
                       const std::function<quint16()>& freePort = {});
QString mikoUiUrl(const MikoServer& server);

/// Recheck the studio before sending a request. No payload means GET.
JsonValue mikoRequest(const MikoServer& server, const QString& endpoint,
                      const std::optional<JsonObject>& payload = std::nullopt,
                      const std::function<void()>& check = {});

}  // namespace mma::core
