#pragma once
#include "core/miko_client.hpp"

namespace mma::core {

struct MikoLock {
    QString id, model, profile;
    bool operator==(const MikoLock&) const = default;
};

MikoLock requireMikoLock(const MikoServer& server, const QString& model = {});
JsonValue privateMikoRequest(const MikoServer& server, const MikoLock& lock, const QString& endpoint,
                             const std::optional<JsonObject>& payload = std::nullopt,
                             const std::function<void()>& check = {});

}  // namespace mma::core
