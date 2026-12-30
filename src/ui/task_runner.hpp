#pragma once

#include "core/storage.hpp"

#include <QElapsedTimer>
#include <QString>
#include <QThread>

#include <any>
#include <functional>

namespace mma::ui {

using ProgressFn = std::function<void(int, int, const QString&)>;
using CheckCancelFn = std::function<void()>;
using TaskWorkFn = std::function<std::any(core::Store& store, const ProgressFn& progress, const CheckCancelFn& check)>;

/// Background worker QThread that opens its own independent SQLite `Store` connection under WAL,
/// runs inside a diagnostics OperationScope, supports cooperative cancellation (`CancelledError`),
/// and tags results with the profile generation so late completions after close/profile-switch are ignored.
class BackgroundTask : public QThread {
    Q_OBJECT

public:
    BackgroundTask(const QString& dbPath,
                   const QString& title,
                   const QString& token,
                   quint64 profileGeneration,
                   TaskWorkFn work,
                   QObject* parent = nullptr);

    quint64 profileGeneration() const noexcept { return profileGen_; }
    QString title() const { return title_; }
    QString token() const { return token_; }
    bool wasCancelled() const noexcept { return cancelled_; }
    bool hasError() const noexcept { return !errorMessage_.isEmpty(); }
    QString errorMessage() const { return errorMessage_; }
    const std::any& result() const noexcept { return result_; }

signals:
    void statusChanged(int current, int total, const QString& message);
    void dataSaved();

protected:
    void run() override;

private:
    QString dbPath_;
    QString title_;
    QString token_;
    quint64 profileGen_ = 0;
    TaskWorkFn work_;
    std::any result_;
    QString errorMessage_;
    bool cancelled_ = false;
};

}  // namespace mma::ui
