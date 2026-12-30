#pragma once
#include "core/miko_return.hpp"

namespace mma::core {
enum class QueueAction { Start, Refresh, Stop, Recover };

struct QueueRun {
    QString id, status, model;
    int done = 0, total = 0;
    bool local = false;
    std::optional<MikoReturn> result;
};

std::optional<QueueRun> savedMikoRun(Store& store, const QString& uid, const QString& lang);
QueueRun mikoQueue(Store& store, const Item& original, const MikoCopy& copy, const MikoServer& server,
                   const QString& lang, QueueAction action, const QString& model, bool local,
                   const std::function<void()>& check = {});
}  // namespace mma::core
