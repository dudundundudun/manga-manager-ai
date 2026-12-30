#include "core/diagnostics.hpp"
#include "core/json_codec.hpp"
#include "core/models.hpp"
#include "core/storage.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QSqlError>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma::core;

namespace {

QByteArray fileSha256(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return {};
    }
    return QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256).toHex();
}

}  // namespace

class StorageSchemaTest : public QObject {
    Q_OBJECT

private slots:
    void creates_12_tables_running_index_and_pragmas() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dbPath = QDir(tmp.path()).filePath(QStringLiteral("sub/profile.db"));

        Store store(dbPath);
        QCOMPARE(store.schemaVersion(), 1);
        QCOMPARE(store.journalMode(), QStringLiteral("wal"));
        QVERIFY(store.foreignKeysEnabled());
        QCOMPARE(store.busyTimeoutMs(), kDefaultBusyTimeoutMs);

        const QStringList expectedTables = {
            QStringLiteral("active"),
            QStringLiteral("ai_proposals"),
            QStringLiteral("copies"),
            QStringLiteral("decisions"),
            QStringLiteral("events"),
            QStringLiteral("jobs"),
            QStringLiteral("missing_nodes"),
            QStringLiteral("relation_edges"),
            QStringLiteral("roots"),
            QStringLiteral("settings"),
            QStringLiteral("versions"),
            QStringLiteral("work_meta"),
        };
        QCOMPARE(store.tableNames().size(), 12);
        QCOMPARE(store.tableNames(), expectedTables);
        QVERIFY(store.indexNames().contains(QStringLiteral("running")));

        // Verify partial unique index `running` on jobs(destination) WHERE state NOT IN ('done','reverted')
        store.inTransaction([&]() {
            store.exec(QStringLiteral("INSERT INTO jobs(id,destination,details,state) VALUES('j1','d:/out/book','{}','done')"));
            store.exec(QStringLiteral("INSERT INTO jobs(id,destination,details,state) VALUES('j2','d:/out/book','{}','reverted')"));
            store.exec(QStringLiteral("INSERT INTO jobs(id,destination,details,state) VALUES('j3','d:/out/book','{}','pending')"));
        });

        bool conflictCaught = false;
        try {
            store.exec(QStringLiteral("INSERT INTO jobs(id,destination,details,state) VALUES('j4','d:/out/book','{}','moving')"));
        } catch (const mma::diag::AppError&) {
            conflictCaught = true;
        }
        QVERIFY2(conflictCaught, "Partial unique index 'running' must reject second active job on same destination");

        // Verify foreign key enforcement (events.job -> jobs.id)
        bool fkCaught = false;
        try {
            store.exec(QStringLiteral("INSERT INTO events(job,action) VALUES('nonexistent','start')"));
        } catch (const mma::diag::AppError&) {
            fkCaught = true;
        }
        QVERIFY2(fkCaught, "PRAGMA foreign_keys=ON must reject orphan event");
    }

    void migrates_legacy_work_meta_without_tags_column() {
        // Mirrors test_search.SmartSearchCoreTest.test_work_meta_tags_migration_and_mcp_filter
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dbPath = QDir(tmp.path()).filePath(QStringLiteral("legacy.db"));

        {
            Store s(dbPath);
            s.inTransaction([&]() {
                s.exec(QStringLiteral("DROP TABLE work_meta"));
                s.exec(QStringLiteral(
                    "CREATE TABLE work_meta("
                    "uid TEXT PRIMARY KEY, title_jp TEXT DEFAULT '', series TEXT DEFAULT '', "
                    "release_date TEXT DEFAULT '', rj_code TEXT DEFAULT '', "
                    "source_url TEXT DEFAULT '', note TEXT DEFAULT '', "
                    "updated TEXT DEFAULT CURRENT_TIMESTAMP)"));
                s.exec(QStringLiteral(
                    "INSERT INTO work_meta(uid, title_jp, rj_code) VALUES('u1', '雨の後', 'RJ01234567')"));
            });
            QVERIFY(!s.columnNames(QStringLiteral("work_meta")).contains(QStringLiteral("tags")));
        }

        // Reopen: auto-adds `tags` column and preserves existing row
        {
            Store s2(dbPath);
            QVERIFY(s2.columnNames(QStringLiteral("work_meta")).contains(QStringLiteral("tags")));
            QSqlQuery q = s2.exec(QStringLiteral("SELECT title_jp, rj_code, tags FROM work_meta WHERE uid='u1'"));
            QVERIFY(q.next());
            QCOMPARE(q.value(0).toString(), QStringLiteral("雨の後"));
            QCOMPARE(q.value(1).toString(), QStringLiteral("RJ01234567"));
            QCOMPARE(q.value(2).toString(), QString());
        }
    }

    void transactions_rollback_cleanly_on_error() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dbPath = QDir(tmp.path()).filePath(QStringLiteral("tx.db"));

        Store s(dbPath);
        s.inTransaction([&]() {
            s.exec(QStringLiteral("INSERT INTO settings(name,value) VALUES('k1','\"v1\"')"));
        });

        bool threw = false;
        try {
            s.inTransaction([&]() {
                s.exec(QStringLiteral("INSERT INTO settings(name,value) VALUES('k2','\"v2\"')"));
                throw mma::diag::CancelledError();
            });
        } catch (const mma::diag::CancelledError&) {
            threw = true;
        }
        QVERIFY(threw);

        QSqlQuery q = s.exec(QStringLiteral("SELECT name FROM settings ORDER BY name"));
        QStringList names;
        while (q.next()) {
            names.append(q.value(0).toString());
        }
        QCOMPARE(names, (QStringList{QStringLiteral("k1")}));
    }

    void rejects_newer_schema_without_modifying_file() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dbPath = QDir(tmp.path()).filePath(QStringLiteral("future.db"));

        // Create a schema-v2 DB in rollback journal mode (delete) and close cleanly
        {
            const QString conn = QStringLiteral("mma_future_setup");
            {
                QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
                db.setDatabaseName(dbPath);
                QVERIFY(db.open());
                QSqlQuery q(db);
                QVERIFY(q.exec(QStringLiteral("CREATE TABLE settings(name TEXT PRIMARY KEY, value TEXT NOT NULL)")));
                QVERIFY(q.exec(QStringLiteral("PRAGMA user_version=2")));
                db.close();
            }
            QSqlDatabase::removeDatabase(conn);
        }

        const QByteArray hashBefore = fileSha256(dbPath);
        QVERIFY(!hashBefore.isEmpty());
        QVERIFY(!QFile::exists(dbPath + QStringLiteral("-wal")));

        bool rejected = false;
        QString errMsg;
        try {
            Store s(dbPath);
        } catch (const mma::diag::AppError& exc) {
            rejected = true;
            errMsg = QString::fromUtf8(exc.what());
        }
        QVERIFY(rejected);
        QVERIFY(errMsg.contains(QStringLiteral("более новой версией")));

        // File must be byte-for-byte identical, with no WAL sidecar created
        QCOMPARE(fileSha256(dbPath), hashBefore);
        QVERIFY(!QFile::exists(dbPath + QStringLiteral("-wal")));
        QVERIFY(!QFile::exists(dbPath + QStringLiteral("-shm")));
    }

    void external_python_roundtrip_hook_if_requested() {
        // Optional hook used by B05 verification to test live Python 1.8.0 -> C++ -> Python 1.8.0
        const QString extDb = qEnvironmentVariable("MMA_TEST_PYTHON_V1_DB");
        if (extDb.isEmpty()) {
            return;
        }
        Store s(extDb);
        QCOMPARE(s.schemaVersion(), 1);
        QCOMPARE(s.tableNames().size(), 12);
        QVERIFY(s.columnNames(QStringLiteral("work_meta")).contains(QStringLiteral("tags")));
        QVERIFY(s.indexNames().contains(QStringLiteral("running")));

        // Verify item written by Python 1.8.0 loads identically in C++
        QSqlQuery q = s.exec(QStringLiteral("SELECT snapshot FROM copies WHERE uid='py-item-001'"));
        QVERIFY(q.next());
        const auto item = itemFromJsonBytes(q.value(0).toString().toUtf8());
        QVERIFY(item.has_value());
        QCOMPARE(item->title, QStringLiteral("После дождя"));
        QCOMPARE(item->pages.size(), std::size_t{1});
        QCOMPARE(item->pages[0].mtime, 1767000000123456789LL);
        QCOMPARE(item->pages[0].ino, 18014398509481985ULL);

        // Write a second item and setting from C++ for Python 1.8.0 to read back!
        Item cppItem = *item;
        cppItem.uid = QStringLiteral("cpp-item-002");
        cppItem.title = QStringLiteral("日本語の物語");
        cppItem.path = QStringLiteral("C:/Lib/МАНГА/日本語の物語");
        cppItem.pages[0].mtime = 1767000000999888777LL;
        cppItem.pages[0].ino = 18014398509481999ULL;

        s.inTransaction([&]() {
            QSqlQuery ins(s.database());
            ins.prepare(QStringLiteral("INSERT INTO copies(uid, snapshot) VALUES(?, ?)"));
            ins.addBindValue(cppItem.uid);
            ins.addBindValue(dumpJson(JsonValue(itemToJson(cppItem))));
            QVERIFY2(ins.exec(), qPrintable(ins.lastError().text()));

            QSqlQuery insSet(s.database());
            insSet.prepare(QStringLiteral("INSERT OR REPLACE INTO settings(name, value) VALUES(?, ?)"));
            insSet.addBindValue(QStringLiteral("cpp_marker"));
            insSet.addBindValue(dumpJson(JsonValue(QStringLiteral("пройдено"))));
            QVERIFY2(insSet.exec(), qPrintable(insSet.lastError().text()));
        });
    }
};

QTEST_MAIN(StorageSchemaTest)
#include "test_storage_schema.moc"
