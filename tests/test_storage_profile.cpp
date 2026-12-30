#include "core/diagnostics.hpp"
#include "core/storage.hpp"

#include <QDir>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <atomic>
#include <thread>

using namespace mma::core;

namespace {

Item makeSyntheticItem(const QString& uid, const QString& title, const QString& author, qint64 mtime) {
    Item it;
    it.uid = uid;
    it.root = QStringLiteral("C:/Temp/МАНГА");
    it.path = QStringLiteral("C:/Temp/МАНГА/%1").arg(title);
    it.parsed = parse(QStringLiteral("[%1] %2 [RU]").arg(author, title));
    it.title = title;
    it.author = author;
    it.lang = QStringLiteral("RU");
    Page p;
    p.name = QStringLiteral("01.png");
    p.size = 4096;
    p.mtime = mtime;
    p.dev = 3984588801ULL;
    p.ino = 18014398509481985ULL;
    p.digest = QString(64, QLatin1Char('b'));
    it.pages.push_back(p);
    it.digest = computeItemDigest(it.pages);
    return it;
}

}  // namespace

class StorageProfileTest : public QObject {
    Q_OBJECT

private slots:
    void settings_unknown_keys_roots_items_decisions_meta_survive_restart() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dbPath = QDir(tmp.path()).filePath(QStringLiteral("profile.db"));

        const Item it1 = makeSyntheticItem(QStringLiteral("uid-001"), QStringLiteral("После дождя"),
                                           QStringLiteral("Аки Мори"), 1767000000123456789LL);
        const Item it2 = makeSyntheticItem(QStringLiteral("uid-002"), QStringLiteral("日本語の物語"),
                                           QStringLiteral("聖☆司"), 1767000000987654321LL);

        {
            Store store(dbPath);
            // Config with known + unknown future keys
            JsonObject cfg;
            cfg.insert(QStringLiteral("sources"), toJsonArray({QStringLiteral("C:/Temp/МАНГА")}));
            cfg.insert(QStringLiteral("target"), QStringLiteral("C:/Temp/Готовые"));
            cfg.insert(QStringLiteral("unknown_v9_flag"), true);
            JsonObject unknownNested;
            unknownNested.insert(QStringLiteral("exact_int64"), 1767000000555666777LL);
            unknownNested.insert(QStringLiteral("note"), QStringLiteral("сохранить без потерь"));
            cfg.insert(QStringLiteral("unknown_v9_obj"), std::move(unknownNested));
            store.set(QStringLiteral("config"), JsonValue(std::move(cfg)));

            // Save scan with 2 items + online/offline root status
            ScanReport rep;
            rep.items = {it1, it2};
            rep.status.insert(QStringLiteral("C:/Temp/МАНГА"), true);
            rep.status.insert(QStringLiteral("Z:/OfflineDrive"), false);
            store.saveScan(rep);

            // Decisions: alias, order, hide, split, choice, edit (mirrors test_library.test_manual)
            store.decide(QStringLiteral("alias"), QStringLiteral("xyz"), JsonValue(QStringLiteral("ABC")));
            store.decide(QStringLiteral("order"), QStringLiteral("sid-1"),
                         JsonValue(toJsonArray({QStringLiteral("slot-2"), QStringLiteral("slot-1")})));
            store.decide(QStringLiteral("hide"), QStringLiteral("sid-1"), JsonValue(true));
            store.decide(QStringLiteral("split"), it1.uid, JsonValue(true));
            store.decide(QStringLiteral("choice"), QStringLiteral("slot-1"),
                         JsonValue(toJsonArray({it1.uid, it1.digest})), QStringLiteral("Глава 1"));

            // Work metadata with tag normalization + partial update merge
            WorkMetaPatch p1;
            p1.titleJp = QStringLiteral("雨の後");
            p1.series = QStringLiteral("После дождя");
            p1.releaseDate = QStringLiteral("2025-02-14");
            p1.rjCode = QStringLiteral("RJ01234567");
            p1.sourceUrl = QStringLiteral("https://example.test/work/1");
            p1.note = QStringLiteral("Заметка");
            p1.tags = QStringLiteral("female:elf, full_color; #Romance, ELF");
            store.saveWorkMeta(it1.uid, p1);

            // Second partial patch keeps existing fields while updating note
            WorkMetaPatch p2;
            p2.note = QStringLiteral("Обновлённая заметка");
            store.saveWorkMeta(it1.uid, p2);

            // Graph edges, missing nodes, proposals
            store.saveMissingNode(QStringLiteral("miss-1"), QStringLiteral("Глава 0"), QStringLiteral("Аки Мори"));
            store.saveEdge(QStringLiteral("miss-1"), it1.uid, QStringLiteral("sequel"), QStringLiteral("пролог"));
            JsonObject payload;
            payload.insert(QStringLiteral("edges"), JsonArray{});
            store.saveProposal(QStringLiteral("prop-1"), QStringLiteral("mcp"),
                               QStringLiteral("Предложение"), JsonValue(std::move(payload)));

            // Active version + versions FK check
            JsonObject plan;
            plan.insert(QStringLiteral("id"), QStringLiteral("ver-1"));
            plan.insert(QStringLiteral("series"), QStringLiteral("sid-1"));
            plan.insert(QStringLiteral("title"), QStringLiteral("После дождя"));
            store.inTransaction([&]() {
                QSqlQuery qv(store.database());
                qv.prepare(QStringLiteral("INSERT INTO versions(id, series, plan) VALUES(?, ?, ?)"));
                qv.addBindValue(QStringLiteral("ver-1"));
                qv.addBindValue(QStringLiteral("sid-1"));
                qv.addBindValue(dumpJson(JsonValue(plan)));
                QVERIFY(qv.exec());

                QSqlQuery qa(store.database());
                qa.prepare(QStringLiteral("INSERT INTO active(series, destination, version) VALUES(?, ?, ?)"));
                qa.addBindValue(QStringLiteral("sid-1"));
                qa.addBindValue(QStringLiteral("c:/temp/готовые/после дождя"));
                qa.addBindValue(QStringLiteral("ver-1"));
                QVERIFY(qa.exec());
            });
        }

        // Reopen cleanly after restart
        {
            Store store(dbPath);
            const auto cfgVal = store.get(QStringLiteral("config"));
            QVERIFY(cfgVal.has_value());
            const JsonObject& cfg = cfgVal->asObject();
            QCOMPARE(cfg.value(QStringLiteral("target")).toString(), QStringLiteral("C:/Temp/Готовые"));
            QCOMPARE(cfg.value(QStringLiteral("unknown_v9_flag")).toBool(), true);
            const JsonValue nestedVal = cfg.value(QStringLiteral("unknown_v9_obj"));
            QCOMPARE(nestedVal.asObject().value(QStringLiteral("exact_int64")).toInt64(),
                     1767000000555666777LL);
            QCOMPARE(nestedVal.asObject().value(QStringLiteral("note")).toString(),
                     QStringLiteral("сохранить без потерь"));

            // Roots: online root has last_success timestamp, offline root does not
            const auto roots = store.roots();
            QCOMPARE(roots.size(), std::size_t{2});
            QCOMPARE(roots[0].path, QStringLiteral("C:/Temp/МАНГА"));
            QVERIFY(roots[0].online);
            QVERIFY(!roots[0].lastSuccess.isEmpty());
            QCOMPARE(roots[1].path, QStringLiteral("Z:/OfflineDrive"));
            QVERIFY(!roots[1].online);
            QVERIFY(roots[1].lastSuccess.isEmpty());

            // Subsequent scan with previously-online root now offline preserves its last_success!
            ScanReport offlineRep;
            offlineRep.items = {it1, it2};
            offlineRep.status.insert(QStringLiteral("C:/Temp/МАНГА"), false);
            store.saveScan(offlineRep);
            const auto rootsAfter = store.roots();
            QCOMPARE(rootsAfter[0].path, QStringLiteral("C:/Temp/МАНГА"));
            QVERIFY(!rootsAfter[0].online);
            QVERIFY(!rootsAfter[0].lastSuccess.isEmpty());

            // Items & exact 64-bit timestamps
            const auto loadedItems = store.items();
            QCOMPARE(loadedItems.size(), std::size_t{2});
            QCOMPARE(loadedItems[0], it1);
            QCOMPARE(loadedItems[1], it2);

            // Decisions + deletion
            const auto decs = store.decisions();
            QCOMPARE(decs.value({QStringLiteral("alias"), QStringLiteral("xyz")}).toString(),
                     QStringLiteral("ABC"));
            QCOMPARE(decs.value({QStringLiteral("hide"), QStringLiteral("sid-1")}).toBool(), true);
            store.decide(QStringLiteral("split"), it1.uid, std::nullopt);
            QVERIFY(!store.decisions().contains({QStringLiteral("split"), it1.uid}));

            // Work metadata
            const auto wm = store.getWorkMeta(it1.uid);
            QVERIFY(wm.has_value());
            QCOMPARE(wm->titleJp, QStringLiteral("雨の後"));
            QCOMPARE(wm->rjCode, QStringLiteral("RJ01234567"));
            QCOMPARE(wm->note, QStringLiteral("Обновлённая заметка"));
            QCOMPARE(wm->tags, QStringLiteral("elf, full color, Romance"));
            QCOMPARE(store.allWorkMeta().size(), 1);

            // Active + forget
            const auto act = store.active();
            QCOMPARE(act.size(), 1);
            QCOMPARE(act.value(QStringLiteral("sid-1")).value(QStringLiteral("id")).toString(),
                     QStringLiteral("ver-1"));
            store.forget(QStringLiteral("sid-1"));
            QVERIFY(store.active().isEmpty());

            // Graph, missing nodes, proposals, removeItems cascades edges
            QCOMPARE(store.listMissingNodes().size(), std::size_t{1});
            QCOMPARE(store.listEdges().size(), std::size_t{1});
            QCOMPARE(store.listProposals().size(), std::size_t{1});
            store.removeItems({it1.uid});
            QCOMPARE(store.items().size(), std::size_t{1});
            QCOMPARE(store.listEdges().size(), std::size_t{0});

            // Online backup via VACUUM INTO
            const QString backupPath = QDir(tmp.path()).filePath(QStringLiteral("backup/copy.db"));
            store.exportBackup(backupPath);
            Store backupStore(backupPath);
            QCOMPARE(backupStore.items().size(), std::size_t{1});
            QCOMPARE(backupStore.getWorkMeta(it1.uid)->titleJp, QStringLiteral("雨の後"));
        }
    }

    void cancel_during_save_scan_preserves_previous_index() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dbPath = QDir(tmp.path()).filePath(QStringLiteral("cancel.db"));

        Store store(dbPath);
        const Item old1 = makeSyntheticItem(QStringLiteral("old-1"), QStringLiteral("Старая 1"),
                                            QStringLiteral("Автор"), 1001);
        const Item old2 = makeSyntheticItem(QStringLiteral("old-2"), QStringLiteral("Старая 2"),
                                            QStringLiteral("Автор"), 1002);
        ScanReport initial;
        initial.items = {old1, old2};
        initial.status.insert(QStringLiteral("C:/Temp/Lib"), true);
        store.saveScan(initial);

        // Attempt overwriting with 4 new items, cancelling on item #3
        ScanReport replacement;
        for (int i = 0; i < 4; ++i) {
            replacement.items.push_back(makeSyntheticItem(
                QStringLiteral("new-%1").arg(i), QStringLiteral("Новая %1").arg(i),
                QStringLiteral("Другой"), 2000 + i));
        }
        replacement.status.insert(QStringLiteral("C:/Temp/Lib"), false);

        int calls = 0;
        bool cancelled = false;
        try {
            store.saveScan(replacement, [&]() {
                if (++calls == 3) {
                    throw mma::diag::CancelledError();
                }
            });
        } catch (const mma::diag::CancelledError&) {
            cancelled = true;
        }
        QVERIFY(cancelled);

        // Previous index and root status MUST remain completely intact!
        const auto after = store.items();
        QCOMPARE(after.size(), std::size_t{2});
        QCOMPARE(after[0], old1);
        QCOMPARE(after[1], old2);
        const auto r = store.roots();
        QCOMPARE(r.size(), std::size_t{1});
        QVERIFY(r[0].online);
    }

    void concurrent_worker_threads_with_separate_connections_wal() {
        // Mirrors test_fileops_bg concurrent WAL writes while main store is open
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dbPath = QDir(tmp.path()).filePath(QStringLiteral("wal_threads.db"));

        Store mainStore(dbPath);
        QCOMPARE(mainStore.journalMode(), QStringLiteral("wal"));
        QCOMPARE(mainStore.busyTimeoutMs(), kDefaultBusyTimeoutMs);
        QVERIFY(mainStore.foreignKeysEnabled());

        ScanReport rep;
        for (int i = 0; i < 10; ++i) {
            rep.items.push_back(makeSyntheticItem(
                QStringLiteral("w-%1").arg(i), QStringLiteral("Work %1").arg(i),
                QStringLiteral("Aki"), 3000 + i));
        }
        mainStore.saveScan(rep);

        std::atomic<bool> workerFailed{false};
        QString workerError;

        auto workerFn = [&](int start, int end, const QString& tagPrefix) {
            try {
                Store workerStore(dbPath);
                for (int i = start; i < end; ++i) {
                    WorkMetaPatch patch;
                    patch.tags = QStringLiteral("%1_%2, романтика").arg(tagPrefix).arg(i);
                    workerStore.saveWorkMeta(QStringLiteral("w-%1").arg(i), patch);
                    workerStore.decide(QStringLiteral("hide"), QStringLiteral("s-%1").arg(i),
                                       JsonValue(false));
                }
            } catch (const std::exception& exc) {
                workerFailed.store(true);
                workerError = QString::fromUtf8(exc.what());
            }
        };

        std::thread t1(workerFn, 0, 5, QStringLiteral("t1"));
        std::thread t2(workerFn, 5, 10, QStringLiteral("t2"));

        // Concurrent reads on the main thread while both worker threads write under WAL
        for (int r = 0; r < 20; ++r) {
            QCOMPARE(mainStore.items().size(), std::size_t{10});
            (void)mainStore.allWorkMeta();
        }

        t1.join();
        t2.join();

        QVERIFY2(!workerFailed.load(), qPrintable(workerError));
        const auto allMeta = mainStore.allWorkMeta();
        QCOMPARE(allMeta.size(), 10);
        QCOMPARE(allMeta.value(QStringLiteral("w-0")).tags, QStringLiteral("t1 0, романтика"));
        QCOMPARE(allMeta.value(QStringLiteral("w-9")).tags, QStringLiteral("t2 9, романтика"));
        QCOMPARE(mainStore.decisions().size(), 10);
    }
};

QTEST_MAIN(StorageProfileTest)
#include "test_storage_profile.moc"
