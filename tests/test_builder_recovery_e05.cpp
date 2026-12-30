#include "core/builder.hpp"
#include "core/diagnostics.hpp"
#include "core/planner.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"

#include <QBuffer>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma::core;

namespace {

/// Deliberately does NOT inherit from std::exception, mirroring Python's
/// `class Crash(BaseException): pass` so publish()'s catch(std::exception&)
/// does not run revert/cleanup — faithfully simulating a hard process crash.
struct SimulatedCrash {};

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

}  // namespace

class BuilderRecoveryE05Test : public QObject {
    Q_OBJECT

private slots:
    void initial_crash_after_first_move_recovers_cleanly() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = winJoinPath(tmp.path(), QStringLiteral("library"));
        const QString out = winJoinPath(tmp.path(), QStringLiteral("output"));
        const QString dbPath = winJoinPath(winJoinPath(tmp.path(), QStringLiteral("data")),
                                           QStringLiteral("test.db"));
        QDir().mkpath(lib);
        QDir().mkpath(out);

        const QString ch1 = winJoinPath(winJoinPath(lib, QStringLiteral("Sea")), QStringLiteral("01"));
        const QString ch3 = winJoinPath(winJoinPath(lib, QStringLiteral("Sea")), QStringLiteral("03"));
        writeFileBytes(winJoinPath(ch1, QStringLiteral("10.JPG")), makeImageBytes(Qt::red, "JPG"));
        writeFileBytes(winJoinPath(ch1, QStringLiteral("2.png")), makeImageBytes(Qt::red, "PNG"));
        writeFileBytes(winJoinPath(ch3, QStringLiteral("1.png")), makeImageBytes(Qt::blue, "PNG"));

        {
            Store store(dbPath);
            ScanOptions sopts;
            sopts.target = out;
            const ScanReport rep = scanLibrary({lib}, sopts);
            store.saveScan(rep);
            const auto active = store.active();
            Series s = groupSeries(rep.items, store.decisions(), &active).at(0);
            PlanOptions po;
            po.archive = QStringLiteral(".cbz");
            const JsonObject plan = makePlan(s, {lib}, out, QStringLiteral("Test"), po);

            PublishOptions pubOpts;
            pubOpts.hook = [](const QString& point) {
                if (point == QLatin1String("after 0")) {
                    throw SimulatedCrash{};
                }
            };
            bool crashed = false;
            try {
                (void)publish(store, plan, pubOpts);
            } catch (const SimulatedCrash&) {
                crashed = true;
            }
            QVERIFY(crashed);
        }

        // Reopen DB after crash and recover
        Store reopened(dbPath);
        const QStringList msgs = recoverJobs(reopened);
        QCOMPARE(msgs.size(), 1);
        QVERIFY(msgs[0].contains(QStringLiteral("Незавершённая публикация отменена")));
        QVERIFY(recoverJobs(reopened).isEmpty());
        QVERIFY(!QDir(winJoinPath(out, QStringLiteral("Test"))).exists());
        QVERIFY(reopened.active().isEmpty());
    }

    void crash_recovery_all_10_phases_before_and_after_4_moves_and_commit() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = winJoinPath(tmp.path(), QStringLiteral("library"));
        const QString out = winJoinPath(tmp.path(), QStringLiteral("output"));
        const QString dbPath = winJoinPath(winJoinPath(tmp.path(), QStringLiteral("data")),
                                           QStringLiteral("test.db"));
        QDir().mkpath(lib);
        QDir().mkpath(out);

        const QString ch1 = winJoinPath(winJoinPath(lib, QStringLiteral("Sea")), QStringLiteral("01"));
        const QString ch3 = winJoinPath(winJoinPath(lib, QStringLiteral("Sea")), QStringLiteral("03"));
        writeFileBytes(winJoinPath(ch1, QStringLiteral("10.JPG")), makeImageBytes(Qt::red, "JPG"));
        writeFileBytes(winJoinPath(ch1, QStringLiteral("2.png")), makeImageBytes(Qt::red, "PNG"));
        writeFileBytes(winJoinPath(ch3, QStringLiteral("1.png")), makeImageBytes(Qt::blue, "PNG"));

        JsonObject oldPublished;
        {
            Store store(dbPath);
            ScanOptions sopts;
            sopts.target = out;
            const ScanReport rep = scanLibrary({lib}, sopts);
            store.saveScan(rep);
            const auto active = store.active();
            Series s = groupSeries(rep.items, store.decisions(), &active).at(0);
            PlanOptions po;
            po.archive = QStringLiteral(".cbz");
            oldPublished = publish(store, makePlan(s, {lib}, out, QStringLiteral("Test"), po));
        }

        // Add chapter 02 so update requires all 4 moves:
        // 0: dest -> backup
        // 1: dest.cbz -> backup.cbz
        // 2: new -> dest
        // 3: new.zip -> dest.zip
        const QString ch2 = winJoinPath(winJoinPath(lib, QStringLiteral("Sea")), QStringLiteral("02"));
        writeFileBytes(winJoinPath(ch2, QStringLiteral("1.png")), makeImageBytes(Qt::green, "PNG"));

        const QStringList phases = {
            QStringLiteral("before 0"), QStringLiteral("after 0"),
            QStringLiteral("before 1"), QStringLiteral("after 1"),
            QStringLiteral("before 2"), QStringLiteral("after 2"),
            QStringLiteral("before 3"), QStringLiteral("after 3"),
            QStringLiteral("before commit"), QStringLiteral("after commit"),
        };

        for (const QString& phase : phases) {
            JsonObject plan;
            {
                Store store(dbPath);
                ScanOptions sopts;
                sopts.target = out;
                sopts.previous = store.items();
                const ScanReport rep = scanLibrary({lib}, sopts);
                store.saveScan(rep);
                const auto active = store.active();
                Series s = groupSeries(rep.items, store.decisions(), &active).at(0);
                PlanOptions po;
                po.archive = QStringLiteral(".zip");
                plan = makePlan(s, {lib}, out, QStringLiteral("Test"), po);

                PublishOptions pubOpts;
                pubOpts.hook = [&](const QString& point) {
                    if (point == phase) {
                        throw SimulatedCrash{};
                    }
                };
                bool crashed = false;
                try {
                    (void)publish(store, plan, pubOpts);
                } catch (const SimulatedCrash&) {
                    crashed = true;
                }
                QVERIFY2(crashed, qPrintable(phase));
            }

            // Reopen Store simulating fresh startup
            Store reopened(dbPath);
            const QStringList firstRecover = recoverJobs(reopened);
            if (phase == QLatin1String("after commit")) {
                QVERIFY2(firstRecover.isEmpty(), qPrintable(phase));
            } else {
                QCOMPARE(firstRecover.size(), 1);
                QVERIFY2(firstRecover[0].contains(QStringLiteral("Незавершённая публикация отменена")),
                         qPrintable(phase));
            }
            // Second recover is ALWAYS empty
            QVERIFY2(recoverJobs(reopened).isEmpty(), qPrintable(phase));

            const QString sid = plan.value(QStringLiteral("series")).toString();
            const auto activeAfter = reopened.active();
            QVERIFY2(activeAfter.contains(sid), qPrintable(phase));
            const JsonObject current = activeAfter.value(sid);

            const QString expectedId = (phase == QLatin1String("after commit"))
                                           ? plan.value(QStringLiteral("id")).toString()
                                           : oldPublished.value(QStringLiteral("id")).toString();
            QCOMPARE(current.value(QStringLiteral("id")).toString(), expectedId);
            checkOutput(current, winJoinPath(out, QStringLiteral("Test")));
        }
    }

    void blocked_recovery_reports_manual_check_without_destroying_foreign_object() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = winJoinPath(tmp.path(), QStringLiteral("library"));
        const QString out = winJoinPath(tmp.path(), QStringLiteral("output"));
        const QString dbPath = winJoinPath(winJoinPath(tmp.path(), QStringLiteral("data")),
                                           QStringLiteral("test.db"));
        QDir().mkpath(lib);
        QDir().mkpath(out);

        const QString ch1 = winJoinPath(winJoinPath(lib, QStringLiteral("Sea")), QStringLiteral("01"));
        const QString ch2 = winJoinPath(winJoinPath(lib, QStringLiteral("Sea")), QStringLiteral("02"));
        writeFileBytes(winJoinPath(ch1, QStringLiteral("1.png")), makeImageBytes(Qt::red));
        writeFileBytes(winJoinPath(ch2, QStringLiteral("1.png")), makeImageBytes(Qt::blue));

        {
            Store store(dbPath);
            ScanOptions sopts;
            sopts.target = out;
            const ScanReport rep = scanLibrary({lib}, sopts);
            store.saveScan(rep);
            const auto active = store.active();
            Series s = groupSeries(rep.items, store.decisions(), &active).at(0);
            PlanOptions po;
            po.archive = QStringLiteral(".cbz");
            const JsonObject plan = makePlan(s, {lib}, out, QStringLiteral("Test"), po);

            PublishOptions pubOpts;
            pubOpts.hook = [](const QString& point) {
                if (point == QLatin1String("after 0")) {
                    throw SimulatedCrash{};
                }
            };
            bool crashed = false;
            try {
                (void)publish(store, plan, pubOpts);
            } catch (const SimulatedCrash&) {
                crashed = true;
            }
            QVERIFY(crashed);
        }

        // Externally replace the moved target directory at `out/Test` with a foreign file/dir
        const QString destDir = winJoinPath(out, QStringLiteral("Test"));
        QVERIFY(QDir(destDir).removeRecursively());
        QDir().mkpath(destDir);
        const QString foreignMarker = winJoinPath(destDir, QStringLiteral("foreign.txt"));
        writeFileBytes(foreignMarker, QByteArray("do-not-delete"));

        Store reopened(dbPath);
        const QStringList msgs = recoverJobs(reopened);
        QCOMPARE(msgs.size(), 1);
        QVERIFY(msgs[0].contains(QStringLiteral("Нужна ручная проверка")));
        QVERIFY(QFile::exists(foreignMarker));
    }

    void external_python_job_recovery_hook_if_requested() {
        const QString pyDb = qEnvironmentVariable("MMA_E05_PYTHON_DB");
        const QString pyDest = qEnvironmentVariable("MMA_E05_PYTHON_DEST");
        if (pyDb.isEmpty() || pyDest.isEmpty()) {
            return;
        }
        Store store(pyDb);
        const QStringList first = recoverJobs(store);
        QCOMPARE(first.size(), 1);
        QVERIFY2(first[0].contains(QStringLiteral("Незавершённая публикация отменена")),
                 qPrintable(first[0]));
        QVERIFY(recoverJobs(store).isEmpty());
        const auto active = store.active();
        QCOMPARE(active.size(), 1);
        const JsonObject restored = active.constBegin().value();
        checkOutput(restored, pyDest);
    }
};

QTEST_MAIN(BuilderRecoveryE05Test)
#include "test_builder_recovery_e05.moc"
