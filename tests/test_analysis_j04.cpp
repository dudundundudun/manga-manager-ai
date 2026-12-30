#include "core/analysis_queue.hpp"
#include "core/online.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/vision.hpp"
#include "ui/analysis_queue.hpp"
#include "ui/main_window.hpp"

#include <QApplication>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <QtTest>

using namespace mma::core;

class AnalysisJ04 : public QObject {
    Q_OBJECT
    QTemporaryDir temp_;
    ScanReport scan_;

private slots:
    void initTestCase() {
        QVERIFY(temp_.isValid());
        const auto root = normalizeWinPath(temp_.filePath("Library"));
        for (const auto& title : QStringList{"Morning Rain", "Winter Sea"}) {
            const auto folder = winJoinPath(root, title);
            QVERIFY(QDir().mkpath(folder));
            QImage image(120, 180, QImage::Format_RGB32);
            image.fill(title == "Morning Rain" ? Qt::blue : Qt::gray);
            QVERIFY(image.save(winJoinPath(folder, "1.png")));
        }
        scan_ = scanLibrary({root});
        QCOMPARE(scan_.items.size(), std::size_t{2});
        for (const auto& item : scan_.items) QVERIFY(item.author.isEmpty());
    }

    void persistThenRunCatalogBeforeVisionWithThrottling() {
        const auto db = temp_.filePath("profile/queue.db");
        QElapsedTimer clock;
        clock.start();
        QList<qint64> times;
        QStringList events;
        ScopedHttpTransport http([&](const HttpRequest& request, const OnlineCancelCheck&) {
            times.append(clock.nsecsElapsed());
            events.append(QUrl(request.url).host());
            if (request.url.contains("Morning")) {
                return HttpResponse{200, "<div id=\"search_result_list\">RJ990001</div>", {}, false, false};
            }
            if (request.url.contains("RJ990001")) {
                return HttpResponse{
                    200,
                    R"([{"work_type":"MNG","work_name":"Morning Rain","maker_name":"Rain Circle","creaters":{"author":[{"name":"Sora"}]}}])",
                    {}, false, false};
            }
            return HttpResponse{200, "<div class=\"search_result_nothing\"></div>", {}, false, false};
        });
        const VisionAsk ask = [&](const QImage&, const QString&, const VisionCheck&) {
            events.append("vision");
            return QStringLiteral("{\"title_jp\":\"空\",\"circle\":\"海\",\"author\":\"山田\"}");
        };
        AnalysisOptions options;
        options.dlsite = true;
        options.profile = "qwen35";
        {
            Store store(db);
            store.saveScan(scan_);
            bool pause = false;
            const auto report = runAnalysis(store, scan_.items, options, false, [&] { return pause; }, {},
                [&](int done, int, const QString&) { if (done >= 1) pause = true; }, ask);
            QCOMPARE(report.state, QStringLiteral("paused"));
            QCOMPARE(report.total, 6);
            QCOMPARE(report.done, 1);
            QVERIFY(events.isEmpty());
        }
        Store reopened(db);
        const auto saved = analysisStatus(reopened);
        QCOMPARE(saved.state, QStringLiteral("paused"));
        QCOMPARE(saved.done, 1);
        const auto report = runAnalysis(reopened, {}, options, true, {}, {}, {}, ask);
        QCOMPARE(report.state, QStringLiteral("done"));
        QCOMPARE(report.total, 6);
        QCOMPARE(report.done, 6);
        // 3 HTTP requests: Morning Rain search, RJ990001 detail, Winter Sea search — all throttled <= 1 req/s.
        QCOMPARE(times.size(), 3);
        QVERIFY(times.at(1) - times.at(0) >= 1000000000LL);
        QVERIFY(times.at(2) - times.at(1) >= 1000000000LL);
        // Morning Rain resolved by DLsite skips local vision; only unresolved Winter Sea invokes vision.
        QCOMPARE(events.size(), 4);
        QVERIFY(events.at(0).endsWith("dlsite.com"));
        QVERIFY(events.at(1).endsWith("dlsite.com"));
        QVERIFY(events.at(2).endsWith("dlsite.com"));
        QCOMPARE(events.at(3), QStringLiteral("vision"));
        const auto joined = report.lines.join('\n');
        QVERIFY(joined.contains("DLsite"));
        QVERIFY(joined.contains("Sora"));
        QVERIFY(joined.contains("空 · 海 · 山田"));
        QCOMPARE(analysisStatus(reopened).done, 6);
        QVERIFY(reopened.decisions().empty());
    }

    void networkFailurePausesWithoutVisionAndCancellationPersists() {
        Store store(temp_.filePath("profile/offline.db"));
        store.saveScan(scan_);
        int calls = 0, vision = 0;
        ScopedHttpTransport http([&](const HttpRequest&, const OnlineCancelCheck&) {
            ++calls;
            return HttpResponse{0, {}, "Network unreachable", false, false};
        });
        const VisionAsk ask = [&](const QImage&, const QString&, const VisionCheck&) {
            ++vision;
            return QStringLiteral("{}");
        };
        AnalysisOptions options;
        options.dlsite = true;
        options.profile = "gemma26";
        const auto failed = runAnalysis(store, scan_.items, options, false, {}, {}, {}, ask);
        QCOMPARE(failed.state, QStringLiteral("vpn"));
        QVERIFY(calls > 0);
        QCOMPARE(vision, 0);
        QCOMPARE(analysisStatus(store).state, QStringLiteral("vpn"));
        const int before = calls;
        const auto cancelled = runAnalysis(store, {}, options, true, {},
            [] { throw mma::diag::CancelledError(); }, {}, ask);
        QCOMPARE(cancelled.state, QStringLiteral("cancelled"));
        QCOMPARE(analysisStatus(store).state, QStringLiteral("cancelled"));
        QCOMPARE(vision, 0);
        QCOMPARE(calls, before);
    }

    void offlineModeSkipsCatalogsWithoutNetworkCalls() {
        Store store(temp_.filePath("profile/offline_only.db"));
        store.saveScan(scan_);
        store.set("config", JsonObject{{"offline_only", true}});
        int calls = 0, vision = 0;
        ScopedHttpTransport http([&](const HttpRequest&, const OnlineCancelCheck&) {
            ++calls;
            return HttpResponse{200, "<html></html>", {}, false, false};
        });
        const VisionAsk ask = [&](const QImage&, const QString&, const VisionCheck&) {
            ++vision;
            return QStringLiteral("{\"author\":\"佐藤\"}");
        };
        AnalysisOptions options;
        options.dlsite = true;
        options.ehentai = true;
        options.profile = "qwen35";
        const auto report = runAnalysis(store, scan_.items, options, false, {}, {}, {}, ask);
        QCOMPARE(report.state, QStringLiteral("done"));
        QCOMPARE(report.done, 6);
        QCOMPARE(calls, 0);
        QCOMPARE(vision, 2);
        QVERIFY(report.lines.join('\n').contains("佐藤"));
        QVERIFY(!report.lines.join('\n').contains(" ·  · "));
    }

    void uiDialogShowsProgressPauseCancelAndCompletesOffline() {
        mma::ui::MainWindow window(temp_.filePath("ui_home"), false);
        QVERIFY(window.hasOpenProfile());
        window.store()->saveScan(scan_);
        bool sawControls = false;
        bool sawDone = false;
        QString dialogResults;
        int progressMax = 0, progressVal = 0;

        QTimer::singleShot(0, &window, [&] {
            QDialog* dlg = nullptr;
            for (QWidget* w : QApplication::topLevelWidgets()) {
                if (auto* d = qobject_cast<QDialog*>(w); d && d->windowTitle() == "Очередь анализа") {
                    dlg = d;
                    break;
                }
            }
            if (!dlg) return;
            QPushButton* startBtn = nullptr;
            QPushButton* resumeBtn = nullptr;
            QPushButton* pauseBtn = nullptr;
            QPushButton* cancelBtn = nullptr;
            for (auto* btn : dlg->findChildren<QPushButton*>()) {
                if (btn->text() == "Начать с выбранных работ") startBtn = btn;
                else if (btn->text() == "Продолжить очередь") resumeBtn = btn;
                else if (btn->text() == "Пауза") pauseBtn = btn;
                else if (btn->text() == "Прервать") cancelBtn = btn;
            }
            auto* bar = dlg->findChild<QProgressBar*>();
            auto* text = dlg->findChild<QPlainTextEdit*>();
            sawControls = startBtn && resumeBtn && pauseBtn && cancelBtn && bar && text;
            if (!sawControls) {
                dlg->reject();
                return;
            }
            QVERIFY(startBtn->isEnabled());
            QVERIFY(!pauseBtn->isEnabled());
            QVERIFY(!resumeBtn->isEnabled());
            startBtn->click();
            QTRY_VERIFY_WITH_TIMEOUT(analysisStatus(*window.store()).state == "done", 10000);
            QTRY_VERIFY_WITH_TIMEOUT(bar->value() == 6 && !pauseBtn->isEnabled(), 5000);
            sawDone = true;
            progressMax = bar->maximum();
            progressVal = bar->value();
            dialogResults = text->toPlainText();
            dlg->reject();
        });

        mma::ui::showAnalysisQueue(window, scan_.items);
        QVERIFY(sawControls);
        QVERIFY(sawDone);
        QCOMPARE(progressMax, 6);
        QCOMPARE(progressVal, 6);
        QVERIFY(dialogResults.contains("Morning Rain"));
        QVERIFY(dialogResults.contains("Winter Sea"));
    }
};

QTEST_MAIN(AnalysisJ04)
#include "test_analysis_j04.moc"
