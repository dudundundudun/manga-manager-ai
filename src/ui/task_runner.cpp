#include "ui/task_runner.hpp"

#include "core/diagnostics.hpp"

#include <QElapsedTimer>

namespace mma::ui {

BackgroundTask::BackgroundTask(const QString& dbPath,
                               const QString& title,
                               const QString& token,
                               quint64 profileGeneration,
                               TaskWorkFn work,
                               QObject* parent)
    : QThread(parent),
      dbPath_(dbPath),
      title_(title),
      token_(token.isEmpty() ? mma::diag::newId() : token),
      profileGen_(profileGeneration),
      work_(std::move(work)) {}

void BackgroundTask::run() {
    mma::diag::OperationScope op(token_);
    QElapsedTimer timer;
    timer.start();
    mma::diag::info(QStringLiteral("Начало задачи | %1").arg(title_));

    QElapsedTimer lastProgress;
    lastProgress.start();
    bool sentAnyProgress = false;

    const ProgressFn progress = [this, &lastProgress, &sentAnyProgress](int cur, int total, const QString& msg) {
        if (!sentAnyProgress || lastProgress.elapsed() >= 60 || (total > 0 && cur >= total)) {
            sentAnyProgress = true;
            lastProgress.restart();
            emit statusChanged(cur, total, msg);
        }
    };

    const CheckCancelFn check = [this]() {
        if (isInterruptionRequested()) {
            throw mma::diag::CancelledError("Операция отменена");
        }
    };

    try {
        check();
        core::Store workerStore(dbPath_);
        try {
            result_ = work_(workerStore, progress, check);
        } catch (...) {
            workerStore.close();
            throw;
        }
        workerStore.close();
    } catch (const mma::diag::CancelledError&) {
        cancelled_ = true;
        mma::diag::info(QStringLiteral("Задача отменена | %1").arg(title_));
    } catch (const std::exception& exc) {
        mma::diag::fault(QStringLiteral("Ошибка фоновой задачи"), exc);
        errorMessage_ = QString::fromUtf8(exc.what());
    } catch (...) {
        mma::diag::error(QStringLiteral("Ошибка фоновой задачи | Неизвестное исключение"));
        errorMessage_ = QStringLiteral("Неизвестная ошибка фоновой задачи");
    }

    mma::diag::info(QStringLiteral("Конец задачи | ok=%1 cancelled=%2 duration_ms=%3")
                        .arg(!hasError() && !cancelled_ ? QStringLiteral("true") : QStringLiteral("false"),
                             cancelled_ ? QStringLiteral("true") : QStringLiteral("false"))
                        .arg(timer.elapsed()));
}

}  // namespace mma::ui
