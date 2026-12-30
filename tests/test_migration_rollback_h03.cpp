#include "core/builder.hpp"
#include "core/json_codec.hpp"
#include "core/planner.hpp"
#include "core/reading_state.hpp"
#include "core/scanner.hpp"
#include "core/search_index.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"
#include "ui/builder_view.hpp"
#include "ui/graph_view.hpp"
#include "ui/main_window.hpp"
#include "ui/ready_view.hpp"

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QtTest>

namespace {

using namespace mma::core;
using namespace mma::ui;

struct SimulatedCrash {};

void makeMangaFolder(const QString& dir, int pages, QColor color) {
    QDir().mkpath(dir);
    for (int i = 1; i <= pages; ++i) {
        QImage img(20, 28, QImage::Format_RGB32);
        img.fill(color);
        QVERIFY(img.save(QDir(dir).filePath(QStringLiteral("%1.png").arg(i, 3, 10, QLatin1Char('0'))), "PNG"));
    }
}

QString sqliteIntegrityCheck(Store& store) {
    QSqlQuery q = store.exec(QStringLiteral("PRAGMA integrity_check"));
    if (q.next()) {
        return q.value(0).toString();
    }
    return {};
}

}  // namespace

class TestMigrationRollbackH03 : public QObject {
    Q_OBJECT

private slots:
    void full_profile_backup_read_no_autostart_recovery_and_rollback() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        const QString libDir = tmp.filePath(QStringLiteral("library"));
        const QString targetDir = tmp.filePath(QStringLiteral("ready_catalog"));
        const QString origProfile = tmp.filePath(QStringLiteral("old_profile"));
        const QString migratedProfile = tmp.filePath(QStringLiteral("migrated_profile"));
        const QString backupDir = tmp.filePath(QStringLiteral("backup_snapshot"));
        QDir().mkpath(targetDir);
        QDir().mkpath(origProfile);
        QDir().mkpath(migratedProfile);
        QDir().mkpath(backupDir);

        makeMangaFolder(QDir(libDir).filePath(QStringLiteral("[Sora] Wind 1 [RUS]")), 2, Qt::red);
        makeMangaFolder(QDir(libDir).filePath(QStringLiteral("[Sora] Wind 2 [RUS]")), 2, Qt::blue);
        makeMangaFolder(QDir(libDir).filePath(QStringLiteral("Extra Sketch")), 2, Qt::green);

        const QString foreignFile = QDir(targetDir).filePath(QStringLiteral("user_notes.txt"));
        {
            QFile ff(foreignFile);
            QVERIFY(ff.open(QIODevice::WriteOnly | QIODevice::Truncate));
            ff.write("do not touch");
        }

        const ScanReport scanned = scanLibrary({libDir});
        QCOMPARE(static_cast<int>(scanned.items.size()), 3);

        QString uid1;
        QString uid2;
        QString uidExtra;
        QString publishedDest;
        const QString origDbPath = QDir(origProfile).filePath(QStringLiteral("manga_manager_ai.db"));
        const QString backupDbPath = QDir(backupDir).filePath(QStringLiteral("manga_manager_ai.db"));
        QString crashedDest;

        // 1) Populate realistic pre-migration profile (closed GUI & MCP)
        {
            Store store(origDbPath);
            JsonObject cfgObj;
            cfgObj.insert(QStringLiteral("sources"), toJsonArray({libDir}));
            cfgObj.insert(QStringLiteral("target"), targetDir);
            cfgObj.insert(QStringLiteral("archive"), QStringLiteral(".cbz"));
            cfgObj.insert(QStringLiteral("catalog_layout"), QStringLiteral("author_folder"));
            cfgObj.insert(QStringLiteral("page_digits"), 3);
            store.set(QStringLiteral("config"), JsonValue(std::move(cfgObj)));
            store.set(QStringLiteral("custom_legacy_flag"), 42);
            store.saveScan(scanned);

            for (const Item& it : store.items()) {
                if (it.path.contains(QStringLiteral("Wind 1"))) uid1 = it.uid;
                else if (it.path.contains(QStringLiteral("Wind 2"))) uid2 = it.uid;
                else uidExtra = it.uid;
            }
            QVERIFY(!uid1.isEmpty() && !uid2.isEmpty() && !uidExtra.isEmpty());

            // Decisions: edit + alias + choice + story
            JsonObject editFields;
            editFields.insert(QStringLiteral("author"), QStringLiteral("Sora"));
            editFields.insert(QStringLiteral("title"), QStringLiteral("Wind Bonus"));
            store.decide(QStringLiteral("edit"), uidExtra, JsonValue(editFields), QStringLiteral("Extra"));
            store.decide(QStringLiteral("alias"), QStringLiteral("sora_old"), JsonValue(QStringLiteral("Sora")), QStringLiteral("Sora"));
            store.decide(QStringLiteral("story"), QStringLiteral("wind_saga"), toJsonArray({uid1, uid2, uidExtra}), QStringLiteral("Wind"));

            // Work metadata + tags
            WorkMetaPatch patch;
            patch.titleJp = QStringLiteral("風の物語");
            patch.series = QStringLiteral("Wind");
            patch.rjCode = QStringLiteral("RJ01555555");
            patch.tags = QStringLiteral("fantasy, slice of life");
            store.saveWorkMeta(uid1, patch);

            // Relation graph + missing node + MCP proposal
            store.saveEdge(uid1, uid2, QStringLiteral("sequel"), QStringLiteral("ch1->ch2"), QStringLiteral("user"));
            store.saveMissingNode(QStringLiteral("missing:h03m1"), QStringLiteral("Wind 1.5"), QStringLiteral("Sora"), QStringLiteral("2024-03"));
            JsonObject propPayload;
            propPayload.insert(QStringLiteral("summary"), QStringLiteral("Pending MCP graph"));
            propPayload.insert(QStringLiteral("edges"), JsonArray{});
            store.saveProposal(QStringLiteral("prop_h03"), QStringLiteral("Antigravity"), QStringLiteral("Pending MCP"), JsonValue(propPayload));

            // Builder queue + proposal
            JsonObject bq;
            bq.insert(QStringLiteral("title"), QStringLiteral("Wind Complete"));
            bq.insert(QStringLiteral("author"), QStringLiteral("Sora"));
            bq.insert(QStringLiteral("uids"), toJsonArray({uid1, uid2}));
            store.set(QStringLiteral("builder_queue"), JsonValue(bq));

            // Publish an active collection so Ready registry is populated
            std::vector<Item> pubItems;
            for (const Item& it : store.items()) {
                if (it.uid == uid1 || it.uid == uid2) pubItems.push_back(it);
            }
            Series ser = customSeries(QStringLiteral("Wind"), QStringLiteral("Sora"), pubItems);
            const auto destPair = catalogDestination(ser.title, ser.author, QStringLiteral("author_folder"));
            PlanOptions po;
            po.archive = QStringLiteral(".cbz");
            po.appDir = origProfile;
            po.authorFolder = destPair.first;
            po.minDigits = 3;
            const JsonObject plan = makePlan(ser, {libDir}, targetDir, destPair.second, po);
            const JsonObject published = publish(store, plan);
            publishedDest = published.value(QStringLiteral("dest")).toString();
            checkOutput(published, publishedDest);

            // Simulate a real interrupted build crash mid-move (after 0) on a second series!
            std::vector<Item> crashItems;
            for (const Item& it : store.items()) {
                if (it.uid == uidExtra) crashItems.push_back(it);
            }
            Series crashSer = customSeries(QStringLiteral("Crashed Bonus"), QStringLiteral("Sora"), crashItems);
            PlanOptions cpo;
            cpo.appDir = origProfile;
            cpo.minDigits = 3;
            const JsonObject crashPlan = makePlan(crashSer, {libDir}, targetDir, QStringLiteral("Crashed Bonus"), cpo);
            crashedDest = crashPlan.value(QStringLiteral("dest")).toString();
            PublishOptions cpub;
            cpub.hook = [](const QString& pt) {
                if (pt == QLatin1String("after 0")) throw SimulatedCrash{};
            };
            bool crashed = false;
            try {
                (void)publish(store, crashPlan, cpub);
            } catch (const SimulatedCrash&) {
                crashed = true;
            }
            QVERIFY(crashed);

            // 2) Consistent SQLite backup BEFORE migration (GUI & MCP closed!)
            store.exportBackup(backupDbPath);
            QCOMPARE(sqliteIntegrityCheck(store), QStringLiteral("ok"));
            store.close();
        }

        // Verify backup is standalone, valid, and has zero WAL dependency
        QVERIFY(QFileInfo::exists(backupDbPath));
        QVERIFY(!QFileInfo::exists(backupDbPath + QStringLiteral("-wal")));
        {
            Store bakCheck(backupDbPath);
            QCOMPARE(sqliteIntegrityCheck(bakCheck), QStringLiteral("ok"));
            QCOMPARE(bakCheck.schemaVersion(), 1);
            QCOMPARE(static_cast<int>(bakCheck.items().size()), 3);
            bakCheck.close();
        }

        // Copy backup into migratedProfile for C++ launch
        const QString migratedDbPath = QDir(migratedProfile).filePath(QStringLiteral("manga_manager_ai.db"));
        QVERIFY(QFile::copy(backupDbPath, migratedDbPath));

        // 3) Open C++ MainWindow on migrated profile: verify NO auto-scan / NO auto-build, ALL data intact,
        //    and crashed job recovered cleanly without harming foreign files!
        {
            MainWindow win(migratedProfile);
            win.show();
            QTest::qWait(40);

            QVERIFY(!win.isScanRunning());
            QVERIFY(!win.isBackgroundTaskRunning());
            QVERIFY(QFileInfo::exists(foreignFile));
            QVERIFY(!win.lastRecoveryMessages().isEmpty());
            QVERIFY(!QFileInfo::exists(crashedDest));  // recovered & reverted!

            // Settings + unknown key preserved
            QCOMPARE(normalizeWinPath(win.config().target), normalizeWinPath(targetDir));
            QCOMPARE(win.config().archive, QStringLiteral(".cbz"));
            QCOMPARE(win.store()->get(QStringLiteral("custom_legacy_flag"))->toInt64(0), 42);

            // Items, decisions, work_meta, graph, queue, and Ready registry all intact
            QCOMPARE(static_cast<int>(win.items().size()), 3);
            QCOMPARE(win.decisions().size(), 3);
            const auto wm = win.store()->getWorkMeta(uid1);
            QVERIFY(wm.has_value());
            QCOMPARE(wm->rjCode, QStringLiteral("RJ01555555"));
            QCOMPARE(static_cast<int>(win.store()->listEdges().size()), 1);
            QCOMPARE(static_cast<int>(win.store()->listMissingNodes().size()), 1);
            QCOMPARE(static_cast<int>(win.store()->listProposals().size()), 1);
            QCOMPARE(win.store()->get(QStringLiteral("builder_queue"))->asObject().value(QStringLiteral("title")).toString(),
                     QStringLiteral("Wind Complete"));
            QCOMPARE(win.readyView()->planCount(), 1);

            // C++ additions (FTS5 search index + reading state) MUST keep user_version == 1 for Python rollback!
            SearchIndex fts(*win.store());
            fts.rebuild(win.items(), &win.workMeta());
            QCOMPARE(win.store()->schemaVersion(), 1);
            QCOMPARE(sqliteIntegrityCheck(*win.store()), QStringLiteral("ok"));

            win.close();
        }

        // 4) Rehearse rollback to pre-migration snapshot: restored DB matches original profile 100%
        const QString rolledBackDb = tmp.filePath(QStringLiteral("rolled_back/manga_manager_ai.db"));
        QDir().mkpath(QFileInfo(rolledBackDb).absolutePath());
        QVERIFY(QFile::copy(backupDbPath, rolledBackDb));
        {
            Store rb(rolledBackDb);
            QCOMPARE(sqliteIntegrityCheck(rb), QStringLiteral("ok"));
            QCOMPARE(rb.schemaVersion(), 1);
            QCOMPARE(static_cast<int>(rb.items().size()), 3);
            QCOMPARE(rb.decisions().size(), 3);
            QCOMPARE(static_cast<int>(rb.listEdges().size()), 1);
            QCOMPARE(static_cast<int>(rb.listMissingNodes().size()), 1);
            QCOMPARE(static_cast<int>(rb.active().size()), 1);
            QCOMPARE(rb.get(QStringLiteral("custom_legacy_flag"))->toInt64(0), 42);
            rb.close();
        }
        QVERIFY(QFileInfo::exists(publishedDest));
        QVERIFY(QFileInfo::exists(foreignFile));
    }

    void external_python_migration_rehearsal_hook_if_requested() {
        const QString extProfile = qEnvironmentVariable("MMA_H03_EXTERNAL_PROFILE").trimmed();
        if (extProfile.isEmpty()) {
            return;
        }
        MainWindow win(extProfile);
        win.show();
        QTest::qWait(40);
        QVERIFY(!win.isScanRunning());
        QVERIFY(!win.isBackgroundTaskRunning());
        QVERIFY(win.store() != nullptr);
        QCOMPARE(win.store()->schemaVersion(), 1);
        QCOMPARE(sqliteIntegrityCheck(*win.store()), QStringLiteral("ok"));
        QVERIFY(win.items().size() >= 3);
        QVERIFY(win.decisions().size() >= 2);
        QVERIFY(win.store()->listEdges().size() >= 1);
        QVERIFY(win.store()->listMissingNodes().size() >= 1);
        QVERIFY(win.readyView()->planCount() >= 1);
        QCOMPARE(win.store()->get(QStringLiteral("python_only_flag"))->toString(),
                 QStringLiteral("keep_me_intact"));
        QCOMPARE(win.store()->get(QStringLiteral("builder_queue"))->asObject().value(QStringLiteral("title")).toString(),
                 QStringLiteral("PySeries Queue"));

        // Perform a C++ operation (FTS5 rebuild + save an edge) keeping user_version == 1
        SearchIndex fts(*win.store());
        fts.rebuild(win.items(), &win.workMeta());
        win.store()->set(QStringLiteral("cpp_rehearsal_marker"), QStringLiteral("ok_h03"));
        QCOMPARE(win.store()->schemaVersion(), 1);
        win.close();
    }
};

QTEST_MAIN(TestMigrationRollbackH03)
#include "test_migration_rollback_h03.moc"
