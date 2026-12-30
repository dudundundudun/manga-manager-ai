#include "core/builder.hpp"
#include "core/diagnostics.hpp"
#include "core/planner.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"
#include "core/zip_reader.hpp"

#include <QBuffer>
#include <QColor>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QImage>
#include <QMap>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma::core;

namespace {

QByteArray makeImageBytes(const QColor& color, const char* fmt = "PNG", int w = 24, int h = 16) {
    QImage img(w, h, QImage::Format_RGB32);
    img.fill(color);
    QByteArray out;
    QBuffer buf(&out);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, fmt);
    return out;
}

void writeFileBytes(const QString& path, const QByteArray& bytes) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Truncate), qPrintable(path));
    QCOMPARE(f.write(bytes), bytes.size());
}

QByteArray readAllBytes(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return {};
    }
    return f.readAll();
}

QMap<QString, QPair<qint64, QString>> snapshotTree(const QString& root) {
    QMap<QString, QPair<qint64, QString>> snap;
    QDirIterator it(root, QDir::AllEntries | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString p = normalizeWinPath(it.next());
        const QString rel = p.mid(normalizeWinPath(root).size() + 1);
        const WinFileStat st = lstatWin(p);
        snap.insert(rel, {st.mtimeNs, st.isRegularFile() ? hashFile(p) : QString()});
    }
    return snap;
}

}  // namespace

class BuilderPublishE04Test : public QObject {
    Q_OBJECT

private slots:
    void build_update_1_3_to_2_to_4_archive_switch_rollback_and_forget() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = winJoinPath(tmp.path(), QStringLiteral("library"));
        const QString out = winJoinPath(tmp.path(), QStringLiteral("output"));
        const QString dbPath = winJoinPath(winJoinPath(tmp.path(), QStringLiteral("data")),
                                           QStringLiteral("test.db"));
        QDir().mkpath(lib);
        QDir().mkpath(out);
        Store store(dbPath);

        const QString ch1 = winJoinPath(winJoinPath(lib, QStringLiteral("Sea")), QStringLiteral("01"));
        const QString ch3 = winJoinPath(winJoinPath(lib, QStringLiteral("Sea")), QStringLiteral("03"));
        writeFileBytes(winJoinPath(ch1, QStringLiteral("10.JPG")), makeImageBytes(Qt::red, "JPG"));
        writeFileBytes(winJoinPath(ch1, QStringLiteral("2.png")), makeImageBytes(Qt::red, "PNG"));
        writeFileBytes(winJoinPath(ch3, QStringLiteral("1.png")), makeImageBytes(Qt::blue, "PNG"));

        auto readSeries = [&]() {
            ScanOptions sopts;
            sopts.target = out;
            sopts.previous = store.items();
            const ScanReport rep = scanLibrary({lib}, sopts);
            store.saveScan(rep);
            const auto active = store.active();
            return groupSeries(rep.items, store.decisions(), &active).at(0);
        };

        const Series initS = readSeries();
        store.decide(QStringLiteral("total"), initS.sid, JsonValue(4));

        const QStringList exts = {QStringLiteral(".cbz"), QStringLiteral(".zip"), QString()};
        JsonObject done;
        Series lastSeries;
        for (int i = 0; i < 3; ++i) {
            const auto before = snapshotTree(lib);
            Series s = readSeries();
            QCOMPARE(s.coverage, QStringLiteral("%1 из 4 вышедших").arg(2 + i));
            QCOMPARE(s.partial, i != 2);

            PlanOptions po;
            po.archive = exts[i];
            const JsonObject plan = makePlan(s, {lib}, out, QStringLiteral("Test"), po);
            done = publish(store, plan);
            checkOutput(done, done.value(QStringLiteral("dest")).toString());

            // Source library completely unchanged
            QCOMPARE(snapshotTree(lib), before);
            QVERIFY(!readSeries().changed());

            QStringList names;
            for (const PlannedPage& pp : pageNames(s)) {
                names.append(pp.outName);
            }
            QCOMPARE(names.mid(0, 2), QStringList({QStringLiteral("0001.png"), QStringLiteral("0002.JPG")}));

            if (!exts[i].isEmpty()) {
                const QString arc = winJoinPath(out, QStringLiteral("Test") + exts[i]);
                QVERIFY(QFile::exists(arc));
                ZipReader zr(arc);
                QCOMPARE(static_cast<int>(zr.entries().size()), names.size());
                for (int k = 0; k < names.size(); ++k) {
                    QCOMPARE(zr.entries()[static_cast<std::size_t>(k)].name, names[k]);
                    QCOMPARE(zr.entries()[static_cast<std::size_t>(k)].method, quint16(0));
                    QVERIFY(!zr.readEntryBytes(names[k]).isEmpty());
                }
            }

            // Output files are independent copies of source files
            QVERIFY(fileId(winJoinPath(ch1, QStringLiteral("2.png"))) !=
                    fileId(winJoinPath(winJoinPath(out, QStringLiteral("Test")), names[0])));

            if (i < 2) {
                const QString nextDir = winJoinPath(winJoinPath(lib, QStringLiteral("Sea")),
                                                    QStringLiteral("0%1").arg(2 + i * 2));
                writeFileBytes(winJoinPath(nextDir, QStringLiteral("1.png")),
                               makeImageBytes(i == 0 ? Qt::green : Qt::white));
                QVERIFY(readSeries().changed());
            }
            lastSeries = s;
        }

        // Switching from .zip to "" removed Test.zip from destination
        QVERIFY(!QFile::exists(winJoinPath(out, QStringLiteral("Test.zip"))));

        // Verify jobs/events/versions/active consistency in SQLite
        {
            QSqlQuery qJobs(store.database());
            QVERIFY(qJobs.exec(QStringLiteral("SELECT COUNT(*) FROM jobs WHERE state='done'")));
            QVERIFY(qJobs.next());
            QCOMPARE(qJobs.value(0).toInt(), 3);

            QSqlQuery qVers(store.database());
            QVERIFY(qVers.exec(QStringLiteral("SELECT COUNT(*) FROM versions")));
            QVERIFY(qVers.next());
            QCOMPARE(qVers.value(0).toInt(), 3);

            QSqlQuery qEv(store.database());
            QVERIFY(qEv.exec(QStringLiteral("SELECT COUNT(*) FROM events WHERE action='commit'")));
            QVERIFY(qEv.next());
            QCOMPARE(qEv.value(0).toInt(), 3);
        }

        // Rollback to previous 3-of-4 version restores Test.zip
        const JsonObject rbPlan = rollbackPlan(store, done);
        const JsonObject restored = publish(store, rbPlan);
        QCOMPARE(restored.value(QStringLiteral("coverage")).toString(), QStringLiteral("3 из 4 вышедших"));
        checkOutput(restored, winJoinPath(out, QStringLiteral("Test")));
        QVERIFY(QFile::exists(winJoinPath(out, QStringLiteral("Test.zip"))));

        // Backups exist and can be listed & cleaned without touching Test or Test.zip
        const auto backupsBefore = listBackups(out, &store);
        QVERIFY(backupsBefore.size() >= 2);
        const BackupCleanupResult cleaned = cleanupBackups(out, &store);
        QCOMPARE(cleaned.removedCount, static_cast<int>(backupsBefore.size()));
        QVERIFY(cleaned.freedBytes > 0);
        QVERIFY(listBackups(out, &store).empty());
        checkOutput(restored, winJoinPath(out, QStringLiteral("Test")));

        // Forget removes registry link without deleting files on disk
        store.forget(lastSeries.sid);
        QVERIFY(store.active().isEmpty());
        QVERIFY(QFile::exists(winJoinPath(out, QStringLiteral("Test.zip"))));
    }

    void cancel_locked_stale_foreign_conflict_and_fast_lazy_hash_publish() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = winJoinPath(tmp.path(), QStringLiteral("library"));
        const QString out = winJoinPath(tmp.path(), QStringLiteral("output"));
        const QString dbPath = winJoinPath(winJoinPath(tmp.path(), QStringLiteral("data")),
                                           QStringLiteral("test.db"));
        QDir().mkpath(lib);
        QDir().mkpath(out);
        Store store(dbPath);

        const QString ch1 = winJoinPath(winJoinPath(lib, QStringLiteral("Sea")), QStringLiteral("01"));
        const QString ch3 = winJoinPath(winJoinPath(lib, QStringLiteral("Sea")), QStringLiteral("03"));
        writeFileBytes(winJoinPath(ch1, QStringLiteral("10.JPG")), makeImageBytes(Qt::red, "JPG"));
        writeFileBytes(winJoinPath(ch1, QStringLiteral("2.png")), makeImageBytes(Qt::red, "PNG"));
        writeFileBytes(winJoinPath(ch3, QStringLiteral("1.png")), makeImageBytes(Qt::blue, "PNG"));

        // 1. Fast scan (meta:) -> lazy SHA-256 on makePlan -> publish
        ScanOptions fastOpts;
        fastOpts.target = out;
        fastOpts.fast = true;
        const ScanReport fastRep = scanLibrary({lib}, fastOpts);
        QVERIFY(!fastRep.items.empty());
        QVERIFY(fastRep.items[0].digest.startsWith(QStringLiteral("meta:")));
        store.saveScan(fastRep);

        auto loadSeries = [&]() {
            const auto active = store.active();
            return groupSeries(store.items(), store.decisions(), &active).at(0);
        };

        // 2. Concurrent second plan to same destination blocked by SQLite running unique index,
        // and stale plan rejected after first commits (test_locked_and_stale_plan)
        Series s1 = loadSeries();
        Series s2 = loadSeries();
        PlanOptions po;
        po.archive = QStringLiteral(".cbz");
        const JsonObject pending = makePlan(s1, {lib}, out, QStringLiteral("Test"), po);
        const JsonObject other = makePlan(s2, {lib}, out, QStringLiteral("Test"), po);

        bool blockedInner = false;
        PublishOptions lockOpts;
        lockOpts.hook = [&](const QString& point) {
            if (point == QLatin1String("before 0")) {
                try {
                    (void)publish(store, other);
                } catch (const mma::diag::AppError& err) {
                    blockedInner = (err.typeTag() == "IntegrityError");
                }
            }
        };
        const JsonObject current = publish(store, pending, lockOpts);
        QVERIFY(blockedInner);
        checkOutput(current, winJoinPath(out, QStringLiteral("Test")));

        // Second plan is now stale
        bool rejectedStale = false;
        try {
            (void)publish(store, other);
        } catch (const mma::diag::AppError& err) {
            rejectedStale = (err.typeTag() == "ValueError");
        }
        QVERIFY(rejectedStale);

        // 3. Cancel during update leaves existing output intact with 0 stray staging folders (test_cancel)
        Series sUpdate = loadSeries();
        const JsonObject updatePlan = makePlan(sUpdate, {lib}, out, QStringLiteral("Test"), po);
        PublishOptions cancelOpts;
        cancelOpts.progress = [](int, int, const QString& msg) {
            if (msg == QStringLiteral("Копирование")) {
                throw mma::diag::CancelledError();
            }
        };
        bool cancelled = false;
        try {
            (void)publish(store, updatePlan, cancelOpts);
        } catch (const mma::diag::CancelledError&) {
            cancelled = true;
        }
        QVERIFY(cancelled);
        checkOutput(current, winJoinPath(out, QStringLiteral("Test")));
        QCOMPARE(enumerateDirectory(out).size(), std::size_t(2));  // Test dir + Test.cbz only

        // 4. Foreign archive appearing right before move 1 reverts move 0 and keeps foreign archive untouched
        const QString out2 = winJoinPath(tmp.path(), QStringLiteral("output2"));
        QDir().mkpath(out2);
        const QString db2Path = winJoinPath(winJoinPath(tmp.path(), QStringLiteral("data")),
                                            QStringLiteral("test2.db"));
        Store store2(db2Path);
        ScanOptions opts2;
        opts2.target = out2;
        const ScanReport rep2 = scanLibrary({lib}, opts2);
        store2.saveScan(rep2);
        const auto active2 = store2.active();
        Series sConflict = groupSeries(rep2.items, store2.decisions(), &active2).at(0);
        const JsonObject conflictPlan = makePlan(sConflict, {lib}, out2, QStringLiteral("Test"), po);

        PublishOptions occupyOpts;
        occupyOpts.hook = [&](const QString& point) {
            if (point == QLatin1String("before 1")) {
                writeFileBytes(winJoinPath(out2, QStringLiteral("Test.cbz")), QByteArray("foreign"));
            }
        };
        bool conflictCaught = false;
        try {
            (void)publish(store2, conflictPlan, occupyOpts);
        } catch (const mma::diag::AppError& err) {
            conflictCaught = (err.typeTag() == "ValueError");
        }
        QVERIFY(conflictCaught);
        QCOMPARE(readAllBytes(winJoinPath(out2, QStringLiteral("Test.cbz"))), QByteArray("foreign"));
        QVERIFY(!QDir(winJoinPath(out2, QStringLiteral("Test"))).exists());
        QVERIFY(store2.active().isEmpty());
    }
};

QTEST_MAIN(BuilderPublishE04Test)
#include "test_builder_publish_e04.moc"
