#include "core/builder.hpp"
#include "core/metadata.hpp"
#include "core/planner.hpp"
#include "core/reading_state.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"
#include "core/zip_reader.hpp"
#include "ui/builder_view.hpp"
#include "ui/main_window.hpp"
#include "ui/ready_view.hpp"
#include "ui/settings_dialog.hpp"
#include "ui/viewer.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QTemporaryDir>
#include <QtTest>

using namespace mma::core;

namespace {

void writeChapter(const QString& dirPath, const QList<QColor>& pageColors) {
    QVERIFY(QDir().mkpath(dirPath));
    for (int i = 0; i < pageColors.size(); ++i) {
        QImage img(64, 96, QImage::Format_RGB32);
        img.fill(pageColors[i]);
        QVERIFY(img.save(winJoinPath(dirPath, QStringLiteral("%1.png").arg(i + 1, 2, 10, QLatin1Char('0')))));
    }
}

struct SimulatedCrash : std::runtime_error {
    SimulatedCrash() : std::runtime_error("Simulated crash") {}
};

Series buildCustomSeriesFor(const std::vector<Item>& items,
                            const QString& title,
                            const QString& author,
                            const QString& sid,
                            const std::optional<JsonObject>& active = std::nullopt) {
    std::vector<Item> ordered = items;
    QStringList uids;
    for (const auto& it : ordered) uids.append(it.uid);
    Series s = customSeries(title, author, ordered, sid, active);
    return s;
}

}  // namespace

class CbzOnlyK01Test : public QObject {
    Q_OBJECT
    QTemporaryDir temp_;

private slots:
    void initTestCase() {
        QVERIFY(temp_.isValid());
    }

    void publishOnlyCbzWithComicInfoNoDuplicateFolderAndReadFromReady() {
        const QString srcRoot = normalizeWinPath(temp_.filePath(QStringLiteral("src_pub")));
        const QString targetRoot = normalizeWinPath(temp_.filePath(QStringLiteral("out_pub")));
        const QString dbPath = temp_.filePath(QStringLiteral("prof_pub/index.db"));
        QVERIFY(QDir().mkpath(targetRoot));

        writeChapter(winJoinPath(srcRoot, QStringLiteral("[Aki] Rain Story 01 [RU]")), {Qt::red, Qt::blue});
        writeChapter(winJoinPath(srcRoot, QStringLiteral("[Aki] Rain Story 02 [RU]")), {Qt::green, Qt::yellow});

        const auto scan = scanLibrary({srcRoot});
        QCOMPARE(scan.items.size(), std::size_t{2});
        Store store(dbPath);
        store.saveScan(scan);

        const auto activeMap = store.active();
        auto groups = groupSeries(scan.items, store.decisions(), &activeMap);
        QCOMPARE(groups.size(), std::size_t{1});

        PlanOptions opts;
        opts.archive = QStringLiteral(".cbz");
        opts.archiveOnly = true;
        opts.authorFolder = QStringLiteral("Aki");
        opts.minDigits = 4;
        opts.exportComicInfo = true;
        opts.appDir = winParentPath(dbPath);

        const JsonObject plan = makePlan(groups[0], {srcRoot}, targetRoot, QStringLiteral("Rain Story"), opts);
        QVERIFY(isPlanArchiveOnly(plan));

        const JsonObject published = publish(store, plan);
        QVERIFY(isPlanArchiveOnly(published));

        const QString dest = normalizeWinPath(published.value(QStringLiteral("dest")).toString());
        const QString cbz = archivePath(dest, QStringLiteral(".cbz"));

        // 1. ONLY the CBZ archive exists on disk — zero permanent duplicate folder and zero .mma-* leftovers!
        QVERIFY(QFileInfo::exists(cbz));
        QVERIFY(!QDir(dest).exists());
        QVERIFY(listBackups(targetRoot, &store).empty());
        checkOutput(published, dest);

        // 2. Verify exact page order + ComicInfo.xml inside CBZ.
        {
            ZipReader zf(cbz);
            QCOMPARE(zf.entries().size(), std::size_t{5});
            QCOMPARE(zf.entries()[0].name, QStringLiteral("0001.png"));
            QCOMPARE(zf.entries()[3].name, QStringLiteral("0004.png"));
            QCOMPARE(zf.entries()[4].name, QStringLiteral("ComicInfo.xml"));
            const auto xml = readXmlBytes(zf.readEntryBytes(QStringLiteral("ComicInfo.xml")));
            QVERIFY(xml.info.valid);
            QCOMPARE(xml.info.pageCount, QStringLiteral("4"));
            QCOMPARE(xml.info.series, QStringLiteral("Rain Story"));
        }

        // 3. Remove source chapters (simulate offline/moved sources) and read straight from «Готовые» CBZ with page map!
        QVERIFY(QDir(srcRoot).removeRecursively());
        QString readErr;
        const auto readable = buildPublishedReadableItem(published, /*preferArchive=*/false, &readErr);
        QVERIFY2(readable.has_value(), qPrintable(readErr));
        QVERIFY(readable->readingFromArchive);
        QCOMPARE(readable->item.pages.size(), std::size_t{4});
        QCOMPARE(readable->chapters.size(), std::size_t{2});

        mma::ui::PageViewer viewer(readable->item, &store, 0);
        viewer.setChapterMap(readable->chapters);
        viewer.show();
        QTRY_VERIFY_WITH_TIMEOUT(viewer.lastPageLoadedOk(), 5000);
        QCOMPARE(viewer.displayedImage().pixelColor(10, 10), QColor(Qt::red));
        viewer.go(3);
        QTRY_VERIFY_WITH_TIMEOUT(!viewer.displayedImage().isNull() &&
                                 viewer.displayedImage().pixelColor(10, 10) == QColor(Qt::yellow),
                                 5000);
        viewer.close();

        // 4. Tampering with the CBZ is caught by checkOutput.
        {
            QFile tamper(cbz);
            QVERIFY(tamper.open(QIODevice::Append));
            tamper.write("CORRUPT");
            tamper.close();
            bool failed = false;
            try {
                checkOutput(published, dest);
            } catch (const mma::diag::AppError&) {
                failed = true;
            }
            QVERIFY(failed);
        }
    }

    void updateRollbackAndModeTransitionsBetweenCbzOnlyAndFolder() {
        const QString srcRoot = normalizeWinPath(temp_.filePath(QStringLiteral("src_upd")));
        const QString targetRoot = normalizeWinPath(temp_.filePath(QStringLiteral("out_upd")));
        const QString dbPath = temp_.filePath(QStringLiteral("prof_upd/index.db"));
        QVERIFY(QDir().mkpath(targetRoot));

        writeChapter(winJoinPath(srcRoot, QStringLiteral("[Sora] Wind 01 [RU]")), {Qt::red, Qt::blue});
        writeChapter(winJoinPath(srcRoot, QStringLiteral("[Sora] Wind 02 [RU]")), {Qt::green, Qt::yellow});
        writeChapter(winJoinPath(srcRoot, QStringLiteral("[Sora] Wind 03 [RU]")), {Qt::cyan, Qt::magenta});

        const auto scan = scanLibrary({srcRoot});
        QCOMPARE(scan.items.size(), std::size_t{3});
        Store store(dbPath);
        store.saveScan(scan);

        std::vector<Item> ch12{scan.items[0], scan.items[1]};
        std::vector<Item> ch123{scan.items[0], scan.items[1], scan.items[2]};
        const QString sid = QStringLiteral("sid-wind-k01");

        PlanOptions cbzOpts;
        cbzOpts.archive = QStringLiteral(".cbz");
        cbzOpts.archiveOnly = true;
        cbzOpts.minDigits = 4;
        cbzOpts.exportComicInfo = true;
        cbzOpts.appDir = winParentPath(dbPath);

        // 1. v1: Only CBZ (2 chapters, 4 pages)
        Series s1 = buildCustomSeriesFor(ch12, QStringLiteral("Wind"), QStringLiteral("Sora"), sid);
        const JsonObject v1 = publish(store, makePlan(s1, {srcRoot}, targetRoot, QStringLiteral("Wind"), cbzOpts));
        const QString dest = normalizeWinPath(v1.value(QStringLiteral("dest")).toString());
        const QString cbz = archivePath(dest, QStringLiteral(".cbz"));
        QVERIFY(QFileInfo::exists(cbz) && !QDir(dest).exists());

        // 2. v2: Update Only CBZ -> Only CBZ (3 chapters, 6 pages)
        Series s2 = buildCustomSeriesFor(ch123, QStringLiteral("Wind"), QStringLiteral("Sora"), sid, v1);
        const JsonObject v2 = publish(store, makePlan(s2, {srcRoot}, targetRoot, QStringLiteral("Wind"), cbzOpts));
        QVERIFY(QFileInfo::exists(cbz) && !QDir(dest).exists());
        QVERIFY(planBackupExists(v2));
        checkOutput(v2, dest);
        {
            ZipReader zf(cbz);
            QCOMPARE(zf.entries().size(), std::size_t{7});  // 6 pages + ComicInfo.xml
        }

        // 3. Rollback v2 -> v1 (restores from backed-up previous.cbz; still zero folder!)
        const JsonObject rb1 = publish(store, rollbackPlan(store, v2));
        QVERIFY(isPlanArchiveOnly(rb1));
        QVERIFY(QFileInfo::exists(cbz) && !QDir(dest).exists());
        checkOutput(rb1, dest);
        {
            ZipReader zf(cbz);
            QCOMPARE(zf.entries().size(), std::size_t{5});  // Back to 4 pages + v1 ComicInfo.xml
        }

        // 4. Transition Only CBZ -> Folder-only, then rollback Folder-only -> Only CBZ!
        PlanOptions folderOpts = cbzOpts;
        folderOpts.archive.clear();
        folderOpts.archiveOnly = false;
        Series s3 = buildCustomSeriesFor(ch123, QStringLiteral("Wind"), QStringLiteral("Sora"), sid, rb1);
        const JsonObject vFolder =
            publish(store, makePlan(s3, {srcRoot}, targetRoot, QStringLiteral("Wind"), folderOpts));
        QVERIFY(!isPlanArchiveOnly(vFolder));
        QVERIFY(QDir(dest).exists());
        QVERIFY(!QFileInfo::exists(cbz));  // Old CBZ moved to backup!
        checkOutput(vFolder, dest);

        const JsonObject rbToCbz = publish(store, rollbackPlan(store, vFolder));
        QVERIFY(isPlanArchiveOnly(rbToCbz));
        QVERIFY(QFileInfo::exists(cbz));
        QVERIFY(!QDir(dest).exists());  // Folder moved to backup!
        checkOutput(rbToCbz, dest);

        // 5. Transition Folder -> Only CBZ -> Rollback to Folder!
        Series s4 = buildCustomSeriesFor(ch12, QStringLiteral("Wind"), QStringLiteral("Sora"), sid, rbToCbz);
        const JsonObject vFolder2 =
            publish(store, makePlan(s4, {srcRoot}, targetRoot, QStringLiteral("Wind"), folderOpts));
        QVERIFY(QDir(dest).exists() && !QFileInfo::exists(cbz));
        Series s5 = buildCustomSeriesFor(ch123, QStringLiteral("Wind"), QStringLiteral("Sora"), sid, vFolder2);
        const JsonObject vCbzAgain =
            publish(store, makePlan(s5, {srcRoot}, targetRoot, QStringLiteral("Wind"), cbzOpts));
        QVERIFY(QFileInfo::exists(cbz) && !QDir(dest).exists());
        const JsonObject rbToFolder = publish(store, rollbackPlan(store, vCbzAgain));
        QVERIFY(!isPlanArchiveOnly(rbToFolder));
        QVERIFY(QDir(dest).exists() && !QFileInfo::exists(cbz));
        checkOutput(rbToFolder, dest);
    }

    void crashRecoveryAndForeignFileProtection() {
        const QString srcRoot = normalizeWinPath(temp_.filePath(QStringLiteral("src_crash")));
        const QString targetRoot = normalizeWinPath(temp_.filePath(QStringLiteral("out_crash")));
        const QString dbPath = temp_.filePath(QStringLiteral("prof_crash/index.db"));
        QVERIFY(QDir().mkpath(targetRoot));

        writeChapter(winJoinPath(srcRoot, QStringLiteral("[Hana] Sky 01 [RU]")), {Qt::red, Qt::blue});
        writeChapter(winJoinPath(srcRoot, QStringLiteral("[Hana] Sky 02 [RU]")), {Qt::green, Qt::yellow});
        const auto scan = scanLibrary({srcRoot});
        Store store(dbPath);
        store.saveScan(scan);

        PlanOptions cbzOpts;
        cbzOpts.archive = QStringLiteral(".cbz");
        cbzOpts.archiveOnly = true;
        cbzOpts.minDigits = 4;
        cbzOpts.exportComicInfo = true;
        cbzOpts.appDir = winParentPath(dbPath);

        // 1. Foreign existing .cbz is strictly protected and never overwritten!
        const QString foreignCbz = winJoinPath(targetRoot, QStringLiteral("Protected.cbz"));
        {
            QFile f(foreignCbz);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("FOREIGN_USER_ARCHIVE_DO_NOT_TOUCH");
        }
        const QString foreignCbzSha = hashFile(foreignCbz);
        Series sForeign = buildCustomSeriesFor({scan.items[0]}, QStringLiteral("Protected"),
                                               QStringLiteral("Hana"), QStringLiteral("sid-foreign-cbz"));
        bool rejectedForeignCbz = false;
        try {
            (void)makePlan(sForeign, {srcRoot}, targetRoot, QStringLiteral("Protected"), cbzOpts);
        } catch (const mma::diag::AppError&) {
            rejectedForeignCbz = true;
        }
        QVERIFY(rejectedForeignCbz);
        QCOMPARE(hashFile(foreignCbz), foreignCbzSha);

        // 2. Foreign folder with same stem is untouched during Only CBZ publish, and blocks switching to folder mode!
        const QString foreignDir = winJoinPath(targetRoot, QStringLiteral("Sky"));
        const QString foreignNote = winJoinPath(foreignDir, QStringLiteral("notes.txt"));
        QVERIFY(QDir().mkpath(foreignDir));
        {
            QFile f(foreignNote);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("UNMANAGED_USER_FOLDER");
        }
        const QString foreignNoteSha = hashFile(foreignNote);

        const QString sid = QStringLiteral("sid-sky-crash");
        Series s1 = buildCustomSeriesFor({scan.items[0]}, QStringLiteral("Sky"), QStringLiteral("Hana"), sid);
        const JsonObject v1 = publish(store, makePlan(s1, {srcRoot}, targetRoot, QStringLiteral("Sky"), cbzOpts));
        const QString dest = normalizeWinPath(v1.value(QStringLiteral("dest")).toString());
        const QString cbz = archivePath(dest, QStringLiteral(".cbz"));
        QVERIFY(QFileInfo::exists(cbz));
        QCOMPARE(hashFile(foreignNote), foreignNoteSha);

        // Switching Only CBZ -> Folder must REFUSE to overwrite the foreign folder!
        PlanOptions folderOpts = cbzOpts;
        folderOpts.archive.clear();
        folderOpts.archiveOnly = false;
        Series sSwitch = buildCustomSeriesFor(scan.items, QStringLiteral("Sky"), QStringLiteral("Hana"), sid, v1);
        bool blockedSwitch = false;
        try {
            (void)makePlan(sSwitch, {srcRoot}, targetRoot, QStringLiteral("Sky"), folderOpts);
        } catch (const mma::diag::AppError&) {
            blockedSwitch = true;
        }
        QVERIFY(blockedSwitch);
        QCOMPARE(hashFile(foreignNote), foreignNoteSha);

        // 3. Simulated crashes at ALL 5 move/commit points during Only CBZ update (v1 -> v2) recover cleanly!
        const QStringList crashPoints = {
            QStringLiteral("before 0"),
            QStringLiteral("after 0"),
            QStringLiteral("before 1"),
            QStringLiteral("after 1"),
            QStringLiteral("before commit"),
        };
        for (const QString& point : crashPoints) {
            Series sUpd = buildCustomSeriesFor(scan.items, QStringLiteral("Sky"), QStringLiteral("Hana"), sid, v1);
            const JsonObject updPlan = makePlan(sUpd, {srcRoot}, targetRoot, QStringLiteral("Sky"), cbzOpts);

            PublishOptions pOpts;
            pOpts.hook = [point](const QString& hit) {
                if (hit == point) throw SimulatedCrash();
            };

            bool crashed = false;
            try {
                (void)publish(store, updPlan, pOpts);
            } catch (const SimulatedCrash&) {
                crashed = true;
            }
            QVERIFY2(crashed, qPrintable(point));

            // v1 CBZ must be intact, active version still v1, and recoverJobs finds nothing dangling!
            checkOutput(v1, dest);
            QCOMPARE(store.active().value(sid).value(QStringLiteral("id")).toString(),
                     v1.value(QStringLiteral("id")).toString());
            QVERIFY(recoverJobs(store).isEmpty());
            QCOMPARE(hashFile(foreignNote), foreignNoteSha);
        }

        // 4. Hard crash simulation (job left in 'moving' state in SQLite without in-process catch) -> recoverJobs restores v1!
        {
            const QString hardJobId = QStringLiteral("hardcrashk010001");
            const QString stage = winJoinPath(targetRoot, QStringLiteral(".mma-") + hardJobId);
            const QString backupCbz = archivePath(winJoinPath(stage, QStringLiteral("previous")), QStringLiteral(".cbz"));
            QVERIFY(QDir().mkpath(stage));
            const FileIdentity v1ArcId = fileId(cbz);
            moveObject(cbz, backupCbz, v1ArcId);
            QVERIFY(!QFileInfo::exists(cbz));

            JsonObject job;
            job.insert(QStringLiteral("id"), hardJobId);
            job.insert(QStringLiteral("stage"), stage);
            job.insert(QStringLiteral("old"), JsonValue(v1));
            job.insert(QStringLiteral("plan"), JsonValue(v1));
            JsonArray movesArr;
            movesArr.emplace_back(JsonValue(JsonArray{
                JsonValue(cbz),
                JsonValue(backupCbz),
                v1ArcId.toJson(),
            }));
            job.insert(QStringLiteral("moves"), JsonValue(std::move(movesArr)));
            store.inTransaction([&]() {
                QSqlQuery q(store.database());
                q.prepare(QStringLiteral("INSERT INTO jobs(id,destination,details,state) VALUES(?,?,?,'moving')"));
                q.addBindValue(hardJobId);
                q.addBindValue(winPathKey(dest));
                q.addBindValue(dumpJson(JsonValue(job)));
                QVERIFY(q.exec());
            });

            const QStringList msgs = recoverJobs(store);
            QCOMPARE(msgs.size(), 1);
            QVERIFY2(msgs[0].contains(QStringLiteral("Незавершённая публикация отменена")),
                     qPrintable(msgs[0]));
            QVERIFY(QFileInfo::exists(cbz));
            checkOutput(v1, dest);
            // Second recoverJobs is strictly empty!
            QVERIFY(recoverJobs(store).isEmpty());
        }
    }

    void uiSettingsBuilderConfirmReadyViewAndRollback() {
        const QString srcRoot = normalizeWinPath(temp_.filePath(QStringLiteral("src_ui")));
        const QString targetRoot = normalizeWinPath(temp_.filePath(QStringLiteral("out_ui")));
        const QString home = temp_.filePath(QStringLiteral("ui_k01_home"));
        QVERIFY(QDir().mkpath(targetRoot));

        writeChapter(winJoinPath(srcRoot, QStringLiteral("[Mori] Leaf 01 [RU]")), {Qt::red, Qt::blue});
        writeChapter(winJoinPath(srcRoot, QStringLiteral("[Mori] Leaf 02 [RU]")), {Qt::green, Qt::yellow});

        mma::ui::MainWindow window(home, false);
        QVERIFY(window.hasOpenProfile());

        // 1. SettingsDialog exposes and saves «Только CBZ».
        {
            auto dlg = window.createSettingsDialog();
            dlg->setSources({srcRoot});
            dlg->setTargetPath(targetRoot);
            dlg->setArchiveFormat(QString::fromLatin1(kArchiveModeCbzOnly));
            dlg->setExportComicInfo(true);
            QVERIFY2(dlg->applyAndAccept(), qPrintable(dlg->validationError()));
            QCOMPARE(dlg->outcome().config.archive, QString::fromLatin1(kArchiveModeCbzOnly));
            window.applyConfig(dlg->outcome().config, false);
        }

        const auto scan = scanLibrary({srcRoot});
        window.store()->saveScan(scan);
        window.refreshFromStore();

        // 2. BuilderView builds dry-run plan with archive_only=true and BuildConfirmDialog displays the mode clearly.
        auto* bv = window.builderView();
        QVERIFY(bv != nullptr);
        bv->loadItems({scan.items[0]}, QStringLiteral("Leaf"), QStringLiteral("Mori"), true);
        const int cbzOnlyIdx = bv->archiveCombo()->findData(QString::fromLatin1(kArchiveModeCbzOnly));
        QVERIFY(cbzOnlyIdx >= 0);
        bv->archiveCombo()->setCurrentIndex(cbzOnlyIdx);

        QString planErr;
        const auto plan1Opt = bv->buildDryRunPlan(home, &planErr);
        QVERIFY2(plan1Opt.has_value(), qPrintable(planErr));
        QVERIFY(isPlanArchiveOnly(*plan1Opt));

        mma::ui::BuildConfirmDialog confirmDlg(*plan1Opt, std::nullopt, true, &window);
        QString allText;
        for (const auto* lbl : confirmDlg.findChildren<QLabel*>()) {
            allText += lbl->text() + QLatin1Char('\n');
        }
        QVERIFY(allText.contains(QStringLiteral("Только CBZ")));

        // 3. Publish v1 then update to v2; verify ReadyView shows .cbz, opens parent folder, enables rollback, and rolls back!
        const JsonObject v1 = publish(*window.store(), *plan1Opt);
        window.refreshFromStore();
        QVERIFY(window.editReadyPlan(v1));
        QCOMPARE(bv->archiveCombo()->currentData().toString(), QString::fromLatin1(kArchiveModeCbzOnly));

        bv->loadItems(scan.items, QStringLiteral("Leaf"), QStringLiteral("Mori"), true,
                      v1.value(QStringLiteral("series")).toString(), v1);
        const auto plan2Opt = bv->buildDryRunPlan(home, &planErr);
        QVERIFY2(plan2Opt.has_value(), qPrintable(planErr));
        const JsonObject v2 = publish(*window.store(), *plan2Opt);
        window.refreshFromStore();

        auto* rv = window.readyView();
        QVERIFY(rv != nullptr);
        QVERIFY(rv->rollbackButton()->isEnabled());
        QVERIFY(rv->infoLabel()->text().contains(QStringLiteral(".cbz")));

        QString openedDir;
        window.setOpenFolderHook([&](const QString& dir) {
            openedDir = dir;
            return true;
        });
        QVERIFY(window.openReadyPlanFolder(v2));
        QCOMPARE(normalizeWinPath(openedDir), winParentPath(planPublishedPath(v2)));

        // Read published CBZ directly via MainWindow::createReadyPlanViewer (E11)
        auto pv = window.createReadyPlanViewer(v2, 0, false);
        QVERIFY(pv != nullptr);
        QCOMPARE(pv->pageCount(), 4);

        // Rollback v2 -> v1 via MainWindow
        QString rbErr;
        window.setBuildConfirmHook([](const JsonObject&, const std::optional<JsonObject>&) { return true; });
        QVERIFY2(window.rollbackReadyPlan(v2, &rbErr), qPrintable(rbErr));
        QTRY_VERIFY_WITH_TIMEOUT(!window.isBackgroundTaskRunning(), 10000);
        const JsonObject afterRb = window.store()->active().value(v1.value(QStringLiteral("series")).toString());
        QVERIFY(isPlanArchiveOnly(afterRb));
        QVERIFY(QFileInfo::exists(planPublishedPath(afterRb)));
        QVERIFY(!QDir(afterRb.value(QStringLiteral("dest")).toString()).exists());
    }
};

QTEST_MAIN(CbzOnlyK01Test)
#include "test_cbz_only_k01.moc"
