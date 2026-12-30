#pragma once
#include "core/miko_client.hpp"
#include "core/miko_copy.hpp"

namespace mma::core {
struct MikoJob {
    QString url, token, nonce, lang;
};

MikoJob requestMikoOpening(const MikoServer& server, const MikoCopy& copy, const QString& lang,
                           const std::function<void()>& check = {});
bool confirmMikoOpening(const MikoServer& server, const MikoJob& job, const MikoCopy& copy,
                        const std::function<void()>& check = {});
}  // namespace mma::core
