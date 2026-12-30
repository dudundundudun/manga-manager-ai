#include "core/builder.hpp"
#include "core/planner.hpp"
#include "core/reading_state.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"
#include "ui/main_window.hpp"

#include <QApplication>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QPainter>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma;

namespace {

void writeDistinctPng(const QString& path, const QColor& bg, int seed) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QImage img(60, 80, QImage::Format_RGB32);
    img.fill(bg);
    QPainter p(&img);
    p.setBrush(QColor((seed * 61) % 255, (seed * 101) % 255, 190));
    p.drawRect(8 + (seed % 12), 10, 30, 45);
    p.end();
    QVERIFY2(img.save(path, "PNG"), qPrintable(path));
}

}  // namespace

class TestReadyReaderE11 final : public QObject {
    Q_OBJECT

private slots:
    void read_button_and_double_click_open_reader_while_explorer_stays_separate() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        ui::MainWindow w(tmp.path());
        w.show();
        w.switchDemo();
        QVERIFY(w.startScan());
        QVERIFY(w.waitForTasks(15000));

        std::vector<core::Item> rainRu;
        for (const auto& it : w.items()) {
            if (it.title == QStringLiteral("После дождя") && it.lang == QStringLiteral("RU")) {
                rainRu.push_back(it);
            }
        }
        std::sort(rainRu.begin(), rainRu.end(), [](const core::Item& a, const core::Item& b) {
            return a.number < b.number;
        });

        w.setBuildConfirmHook([](const core::JsonObject&, const std::optional<core::JsonObject>&) {
            return true;
        });
        w.sendToBuilder(rainRu);
        w.builderView()->buildButton()->click();
        QVERIFY(w.waitForTasks(15000));
        QCOMPARE(w.activeTab(), 3);
        QCOMPARE(w.readyView()->planCount(), 1);

        // Verify Read button & double-click emit readPlanRequested, while Open button emits openPlanRequested
        QSignalSpy readSpy(w.readyView(), &ui::ReadyView::readPlanRequested);
        QSignalSpy openSpy(w.readyView(), &ui::ReadyView::openPlanRequested);

        // Disconnect MainWindow's modal exec slot during spy click check? Better: test signals directly on ReadyView
        // AND test createReadyPlanViewer directly without blocking exec()!
        QString openedExplorerPath;
        w.setOpenFolderHook([&](const QString& p) {
            openedExplorerPath = p;
            return true;
        });
        w.readyView()->openButton()->click();
        QCOMPARE(openSpy.count(), 1);
        QCOMPARE(readSpy.count(), 0);
        QVERIFY(!openedExplorerPath.isEmpty());

        // Inspect ReadyView double-click behavior on standalone ReadyView instance so exec() doesn't block
        ui::ReadyView standalone;
        const auto plan = w.readyView()->currentPlan();
        QVERIFY(plan.has_value());
        standalone.setPlans({*plan});
        QSignalSpy standaloneReadSpy(&standalone, &ui::ReadyView::readPlanRequested);
        QSignalSpy standaloneOpenSpy(&standalone, &ui::ReadyView::openPlanRequested);

        standalone.readButton()->click();
        QCOMPARE(standaloneReadSpy.count(), 1);
        QCOMPARE(standaloneOpenSpy.count(), 0);

        emit standalone.gridWidget()->itemDoubleClicked(standalone.gridWidget()->item(0));
        QCOMPARE(standaloneReadSpy.count(), 2);
        QCOMPARE(standaloneOpenSpy.count(), 0);

        standalone.openButton()->click();
        QCOMPARE(standaloneOpenSpy.count(), 1);

        w.close();
    }

    void reads_folder_and_archive_with_offline_sources_and_progress_bookmarks_survive_rebuild_and_rollback() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = core::winJoinPath(tmp.path(), QStringLiteral("library"));
        const QString out = core::winJoinPath(tmp.path(), QStringLiteral("output"));
        const QString profile = core::winJoinPath(tmp.path(), QStringLiteral("profile"));
        QDir().mkpath(lib);
        QDir().mkpath(out);

        // Chapter 1 (2 pages) + Chapter 3 (2 pages)
        const QString ch1 = core::winJoinPath(lib, QStringLiteral("Sea\\01"));
        const QString ch3 = core::winJoinPath(lib, QStringLiteral("Sea\\03"));
        writeDistinctPng(core::winJoinPath(ch1, QStringLiteral("1.png")), Qt::red, 1);
        writeDistinctPng(core::winJoinPath(ch1, QStringLiteral("2.png")), Qt::darkRed, 2);
        writeDistinctPng(core::winJoinPath(ch3, QStringLiteral("1.png")), Qt::blue, 3);
        writeDistinctPng(core::winJoinPath(ch3, QStringLiteral("2.png")), Qt::darkBlue, 4);

        ui::MainWindow w(profile);
        w.show();
        ui::AppConfig cfg = w.config();
        cfg.sources = {lib};
        cfg.target = out;
        cfg.archive = QStringLiteral(".cbz");
        w.applyConfig(cfg, true);
        QVERIFY(w.waitForTasks(15000));

        // Publish initial 1+3 collection with .cbz archive (4 pages total: ch1=[0..1], ch3=[2..3])
        auto publishSeries = [&](const QString& ext) -> core::JsonObject {
            const auto active = w.store()->active();
            core::Series s = core::groupSeries(w.store()->items(), w.store()->decisions(), &active).at(0);
            core::PlanOptions po;
            po.archive = ext;
            po.appDir = core::winParentPath(w.store()->path());
            const core::JsonObject plan = core::makePlan(s, {lib}, out, QStringLiteral("Sea"), po);
            const core::JsonObject done = core::publish(*w.store(), plan);
            w.refreshFromStore();
            return done;
        };

        const core::JsonObject v1 = publishSeries(QStringLiteral(".cbz"));
        QCOMPARE(w.readyView()->planCount(), 1);

        // Open reader on v1 -> jump to Chapter 3, page 2 (index 3, "0004.png"), set bookmark!
        QString ch3Page2Digest;
        {
            auto pv = w.createReadyPlanViewer(v1, /*startIndex=*/-1, /*preferArchive=*/false);
            QVERIFY(pv != nullptr);
            pv->show();
            QApplication::processEvents();
            QCOMPARE(pv->pageCount(), 4);
            QCOMPARE(static_cast<int>(pv->chapterMap().size()), 2);
            QVERIFY(pv->chapterComboBox()->isVisible());

            // Jump to Chapter 3 via chapter selector -> lands on index 2, then step to index 3
            pv->chapterComboBox()->setCurrentIndex(1);
            QCOMPARE(pv->currentIndex(), 2);
            QCOMPARE(pv->currentChapterIndex(), 1);
            pv->step(1);
            QCOMPARE(pv->currentIndex(), 3);
            QVERIFY(pv->lastPageLoadedOk());
            QVERIFY(pv->toggleBookmarkOnCurrentPage(QStringLiteral("Ключевая сцена гл.3")));
            QVERIFY(pv->isCurrentPageBookmarked());
            ch3Page2Digest = core::loadReadingState(*w.store(),
                                                    core::readyCollectionReadingUid(
                                                        v1.value(QStringLiteral("series")).toString()))
                                 .pageDigest;
            QVERIFY(!ch3Page2Digest.isEmpty());
            pv->close();
        }

        // Now add Chapter 2 (3 pages!) and REBUILD (1+2+3 -> 7 pages: ch1=[0..1], ch2=[2..4], ch3=[5..6])!
        const QString ch2 = core::winJoinPath(lib, QStringLiteral("Sea\\02"));
        writeDistinctPng(core::winJoinPath(ch2, QStringLiteral("1.png")), Qt::green, 5);
        writeDistinctPng(core::winJoinPath(ch2, QStringLiteral("2.png")), Qt::darkGreen, 6);
        writeDistinctPng(core::winJoinPath(ch2, QStringLiteral("3.png")), Qt::cyan, 7);

        QVERIFY(w.startScan());
        QVERIFY(w.waitForTasks(15000));
        const core::JsonObject v2 = publishSeries(QStringLiteral(".cbz"));

        // Re-open reader on rebuilt v2 -> BOTH position AND bookmark automatically follow Chapter 3 page 2
        // to its NEW index 6 ("0007.png") and NEW chapter index 2!
        {
            auto pvRebuilt = w.createReadyPlanViewer(v2, /*startIndex=*/-1, /*preferArchive=*/false);
            QVERIFY(pvRebuilt != nullptr);
            QCOMPARE(pvRebuilt->pageCount(), 7);
            QCOMPARE(static_cast<int>(pvRebuilt->chapterMap().size()), 3);
            QCOMPARE(pvRebuilt->currentIndex(), 6);
            QCOMPARE(pvRebuilt->currentChapterIndex(), 2);
            QVERIFY(pvRebuilt->lastPageLoadedOk());
            QCOMPARE(pvRebuilt->resolvedBookmarkPageIndices(), std::vector<int>({6}));
            QVERIFY(pvRebuilt->isCurrentPageBookmarked());
            pvRebuilt->close();
        }

        // Verify archive-only reading ALSO works cleanly with the SAME content-bound progress!
        {
            auto pvArchive = w.createReadyPlanViewer(v2, /*startIndex=*/-1, /*preferArchive=*/true);
            QVERIFY(pvArchive != nullptr);
            QCOMPARE(pvArchive->currentIndex(), 6);
            QVERIFY(pvArchive->lastPageLoadedOk());
            QCOMPARE(pvArchive->resolvedBookmarkPageIndices(), std::vector<int>({6}));
            pvArchive->close();
        }

        // Rollback v2 -> back to v1 (4 pages): position AND bookmark shift back to index 3 ("0004.png")!
        const core::JsonObject rbPlan = core::rollbackPlan(*w.store(), v2);
        const core::JsonObject vRestored = core::publish(*w.store(), rbPlan);
        w.refreshFromStore();

        // Completely remove the original source library folder to prove offline-source independence!
        QVERIFY(QDir(lib).removeRecursively());
        QVERIFY(!QDir(lib).exists());

        {
            auto pvOffline = w.createReadyPlanViewer(vRestored, /*startIndex=*/-1, /*preferArchive=*/false);
            QVERIFY(pvOffline != nullptr);
            QCOMPARE(pvOffline->pageCount(), 4);
            QCOMPARE(pvOffline->currentIndex(), 3);
            QCOMPARE(pvOffline->currentChapterIndex(), 1);
            QVERIFY(pvOffline->lastPageLoadedOk());
            QCOMPARE(pvOffline->resolvedBookmarkPageIndices(), std::vector<int>({3}));
            pvOffline->close();
        }

        // Even if published folder is deleted and ONLY the .cbz archive remains (plus offline sources!),
        // buildPublishedReadableItem falls back seamlessly to the .cbz archive!
        const QString destDir = vRestored.value(QStringLiteral("dest")).toString();
        QVERIFY(QDir(destDir).removeRecursively());
        QVERIFY(!QDir(destDir).exists());
        {
            auto pvArcFallback = w.createReadyPlanViewer(vRestored, /*startIndex=*/-1, /*preferArchive=*/false);
            QVERIFY(pvArcFallback != nullptr);
            QCOMPARE(pvArcFallback->currentIndex(), 3);
            QVERIFY(pvArcFallback->lastPageLoadedOk());
            QCOMPARE(pvArcFallback->resolvedBookmarkPageIndices(), std::vector<int>({3}));
            pvArcFallback->close();
        }

        w.close();
    }
};

QTEST_MAIN(TestReadyReaderE11)
#include "test_ready_reader_e11.moc"
