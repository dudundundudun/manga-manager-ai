#include "core/diagnostics.hpp"
#include "ui/main_window.hpp"
#include "ui/style.hpp"

#include <QApplication>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

using namespace mma::core;
using namespace mma::ui;

class TasksD02Test : public QObject {
    Q_OBJECT

private slots:
    void non_blocking_rescan_keeps_previous_index_and_cancels_cleanly() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        MainWindow win(tmp.path());
        win.show();
        QVERIFY(QTest::qWaitForWindowExposed(&win));

        // 1. Initial demo scan succeeds and populates >= 10 items
        win.openProfile(true);
        QVERIFY(win.startScan());
        QVERIFY(win.waitForTasks(15000));
        const std::size_t initialCount = win.items().size();
        QVERIFY(initialCount >= 10);

        // 2. Start a gated second rescan -> UI stays enabled, previous index stays available,
        //    ONLY conflicting commands (scanButton / canPublish) are blocked!
        std::atomic<bool> hookEntered{false};
        auto hook = [&hookEntered](const CheckCancelFn& check) {
            hookEntered.store(true);
            for (int i = 0; i < 200; ++i) {
                check();
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        };

        QVERIFY(win.startScan(hook));
        QTRY_VERIFY_WITH_TIMEOUT(hookEntered.load(), 3000);
        QCoreApplication::processEvents();

        // Previous index is STILL available while rescan runs!
        QCOMPARE(win.items().size(), initialCount);
        QVERIFY(win.topBar()->isEnabled());
        QVERIFY(win.contentStack()->isEnabled());
        QVERIFY(win.scanBar()->isVisible());

        // Only conflicting commands are disabled while scanning
        QVERIFY(!win.scanButton()->isEnabled());
        QVERIFY(!win.canPublish());

        // User can freely switch tabs during scan
        win.switchTab(1);
        QCOMPARE(win.activeTab(), 1);
        win.switchTab(0);
        QCOMPARE(win.activeTab(), 0);

        // 3. Cancel scan -> exits cleanly without error and preserves previous index!
        win.cancelScan();
        QVERIFY(win.waitForTasks(5000));
        QVERIFY(!win.isScanRunning());
        QVERIFY(win.lastWorkerError().isEmpty());
        QCOMPARE(win.items().size(), initialCount);
        QVERIFY(win.scanButton()->isEnabled());
        QVERIFY(win.canPublish());
        QVERIFY(!win.scanBar()->isVisible());

        win.close();
    }

    void non_blocking_background_task_wal_write_and_ui_interactive() {
        // Mirrors test_fileops_bg::test_window_non_blocking_background_task_and_delete (D02 part)
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        MainWindow win(tmp.path());
        win.show();
        win.openProfile(true);
        QVERIFY(win.startScan());
        QVERIFY(win.waitForTasks(15000));
        QVERIFY(win.items().size() >= 10);

        const QString targetUid = win.items()[0].uid;

        std::mutex mu;
        std::condition_variable cv;
        bool started = false;
        bool allowFinish = false;

        const bool launched = win.runBackgroundTask(
            QStringLiteral("Загрузка тегов…"),
            [&](Store& bgStore, const ProgressFn& progress, const CheckCancelFn& check) -> std::any {
                progress(1, 5, QStringLiteral("Загрузка тегов (1/5): После дождя"));
                WorkMetaPatch patch;
                patch.tags = QStringLiteral("романтика, фон");
                bgStore.saveWorkMeta(targetUid, patch);
                {
                    std::lock_guard<std::mutex> lk(mu);
                    started = true;
                }
                cv.notify_all();

                std::unique_lock<std::mutex> lk(mu);
                cv.wait_for(lk, std::chrono::seconds(5), [&]() { return allowFinish; });
                check();
                return 1;
            },
            {},
            QStringLiteral("Загрузка тегов завершена"));
        QVERIFY(launched);

        {
            std::unique_lock<std::mutex> lk(mu);
            QVERIFY(cv.wait_for(lk, std::chrono::seconds(5), [&]() { return started; }));
        }
        QCoreApplication::processEvents();

        // UI stays 100% enabled and interactive while background task runs!
        QVERIFY(win.topBar()->isEnabled());
        QVERIFY(win.contentStack()->isEnabled());
        QVERIFY(win.backgroundBar()->isVisible());
        win.switchTab(2);
        QCOMPARE(win.activeTab(), 2);
        win.switchTab(0);
        QCOMPARE(win.activeTab(), 0);

        {
            std::lock_guard<std::mutex> lk(mu);
            allowFinish = true;
        }
        cv.notify_all();

        QVERIFY(win.waitForTasks(10000));
        QVERIFY(win.lastWorkerError().isEmpty());
        const auto savedMeta = win.store()->getWorkMeta(targetUid);
        QVERIFY(savedMeta.has_value());
        QCOMPARE(savedMeta->tags, QStringLiteral("романтика, фон"));
        QCOMPARE(win.backgroundStatusLabel()->text(), QStringLiteral("Загрузка тегов завершена"));

        win.close();
    }

    void worker_error_is_logged_cleanly_without_crashing() {
        // Mirrors test_window::test_worker_error_logged_cleanly
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        QString logPath;
        {
            mma::diag::Session sess(tmp.path(), QStringLiteral("test"), QStringLiteral("test"));
            logPath = sess.logPath();

            MainWindow win(tmp.path());
            win.show();
            win.openProfile(true);

            QString emittedErr;
            connect(&win, &MainWindow::workerErrorOccurred, &win,
                    [&](const QString& msg) { emittedErr = msg; });

            QVERIFY(win.runBackgroundTask(
                QStringLiteral("Проверка ошибки"),
                [](Store&, const ProgressFn&, const CheckCancelFn&) -> std::any {
                    throw mma::diag::AppError("Страница изменилась перед публикацией", "ValueError");
                }));
            QVERIFY(win.waitForTasks(5000));
            QVERIFY(emittedErr.contains(QStringLiteral("Страница изменилась")));
            QVERIFY(win.lastWorkerError().contains(QStringLiteral("Страница изменилась")));
            win.close();
        }

        QFile logFile(logPath);
        QVERIFY(logFile.open(QIODevice::ReadOnly | QIODevice::Text));
        const QString text = QString::fromUtf8(logFile.readAll());
        QVERIFY(text.contains(QStringLiteral("Страница изменилась")));
    }

    void close_and_profile_switch_prevent_closed_db_access_and_late_writes() {
        // Mirrors test_window::test_change_event_after_close_does_not_touch_closed_db
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        MainWindow win(tmp.path());
        win.show();
        win.openProfile(true);
        QVERIFY(win.hasOpenProfile());

        // Start a slow background task in demo profile, then IMMEDIATELY switch to normal profile!
        std::atomic<bool> taskStarted{false};
        QVERIFY(win.runBackgroundTask(
            QStringLiteral("Долгая задача в демо"),
            [&taskStarted](Store& s, const ProgressFn&, const CheckCancelFn& check) -> std::any {
                taskStarted.store(true);
                for (int i = 0; i < 100; ++i) {
                    check();
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                s.set(QStringLiteral("stale_write"), JsonValue(QStringLiteral("bad")));
                return 0;
            }));
        QTRY_VERIFY_WITH_TIMEOUT(taskStarted.load(), 3000);

        // Switch back to normal profile -> detaches & cancels demo task, normal DB gets ZERO stale writes!
        win.openProfile(false);
        QVERIFY(!win.isDemo());
        QVERIFY(!win.store()->get(QStringLiteral("stale_write")).has_value());
        QVERIFY(win.items().empty());

        // Close window -> Store closed and reset; late ActivationChange & refresh MUST NOT touch closed DB!
        win.close();
        QVERIFY(win.isClosing());
        QVERIFY(!win.hasOpenProfile());
        QCOMPARE(win.store(), nullptr);

        QEvent actEv(QEvent::ActivationChange);
        QCoreApplication::sendEvent(&win, &actEv);
        win.refreshFromStore();
        QVERIFY(!win.hasOpenProfile());
    }

    void quiet_undo_toast_reverts_reversible_action_without_blocking_ui() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        MainWindow win(tmp.path());
        win.show();
        win.openProfile(true);

        // Reversible setting change
        win.store()->set(QStringLiteral("demo_flag"), JsonValue(QStringLiteral("new_val")));
        QCOMPARE(win.store()->get(QStringLiteral("demo_flag"))->toString(), QStringLiteral("new_val"));

        win.showUndoToast(
            QStringLiteral("Изменение сохранено"),
            [&]() {
                if (win.hasOpenProfile()) {
                    win.store()->set(QStringLiteral("demo_flag"), JsonValue(QStringLiteral("old_val")));
                }
            },
            0);

        QVERIFY(win.toastBar()->isVisible());
        QVERIFY(win.toastBar()->hasUndo());
        QVERIFY(win.topBar()->isEnabled());
        QVERIFY(win.contentStack()->isEnabled());

        // Click «Отменить» -> restores previous value and dismisses toast
        win.toastBar()->undoButton()->click();
        QCoreApplication::processEvents();
        QVERIFY(!win.toastBar()->isVisible());
        QCOMPARE(win.store()->get(QStringLiteral("demo_flag"))->toString(), QStringLiteral("old_val"));

        win.close();
    }
};

QTEST_MAIN(TasksD02Test)
#include "test_tasks_d02.moc"
