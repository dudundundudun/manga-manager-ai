#pragma once
#include "core/miko_client.hpp"
#include "core/miko_copy.hpp"
#include "core/storage.hpp"

namespace mma::core {
struct MikoReturn {
    int ready = 0, total = 0;
    std::optional<Item> edition;
};

MikoReturn inspectMiko(Store& store, const Item& original, const MikoCopy& copy, const MikoServer& server,
                       const QString& lang, const std::function<void()>& check = {});
}  // namespace mma::core
