#include "core/diagnostics.hpp"
#include "core/organize.hpp"
#include "core/planner.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"
#include "ui/main_window.hpp"
#include "ui/organize_dialog.hpp"

#include <QColor>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QImage>
#include <QMap>
#include <QSet>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma;

namespace {

void writeSolidPng(const QString& path, const QColor& color) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QImage img(24, 16, QImage::Format_RGB32);
    img.fill(color);
    QVERIFY2(img.save(path, "PNG"), qPrintable(path));
}

void writeTextFile(const QString& path, const QByteArray& bytes) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Truncate), qPrintable(path));
    QCOMPARE(f.write(bytes), bytes.size());
}

QMap<QString, QPair<qint64, QString>> snapshotTree(const QString& root) {
    QMap<QString, QPair<qint64, QString>> snap;
    QDirIterator it(root, QDir::AllEntries | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString p = core::normalizeWinPath(it.next());
        const QString rel = p.mid(core::normalizeWinPath(root).size() + 1);
        const core::WinFileStat st = core::lstatWin(p);
        snap.insert(rel, {st.mtimeNs, st.isRegularFile() ? core::hashFile(p) : QString()});
    }
    return snap;
}

}  // namespace

class TestOrganizeE07 final : public QObject {
    Q_OBJECT

private slots:
    void multiple_works_structure_skip_existing_and_sources_unchanged() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = core::winJoinPath(tmp.path(), QStringLiteral("library"));
        const QString out = core::winJoinPath(tmp.path(), QStringLiteral("output"));
        const QString appDir = core::winJoinPath(tmp.path(), QStringLiteral("data"));
        QDir().mkpath(lib);
        QDir().mkpath(out);
        QDir().mkpath(appDir);

        for (const QString& rel : {QStringLiteral("Иван/Лес Ch. 1/1.png"),
                                   QStringLiteral("Иван/Лес Ch. 2/1.png"),
                                   QStringLiteral("Иван/Река Ch. 1/1.png"),
                                   QStringLiteral("Иван/Луна/01/1.png")}) {
            writeSolidPng(core::winJoinPath(lib, rel), Qt::red);
        }

        const auto before = snapshotTree(lib);
        const core::ScanReport rep = core::scanLibrary({lib});
        const auto series = core::groupSeries(rep.items, {});
        QCOMPARE(static_cast<int>(series.size()), 3);
        for (const auto& s : series) {
            QCOMPARE(s.author, QStringLiteral("Иван"));
        }

        std::vector<core::OrganizeEntry> entries;
        for (const auto& it : rep.items) {
            entries.push_back(core::OrganizeEntry{it, it.author});
        }

        const core::OrganizeResult res1 = core::organizeEditions(entries, {lib}, out, appDir);
        QCOMPARE(res1.copied.size(), 4);
        QCOMPARE(res1.skipped.size(), 0);
        for (const auto& it : rep.items) {
            QVERIFY(QDir(core::winJoinPath(core::winJoinPath(out, QStringLiteral("Иван")), it.title)).exists());
        }
        QCOMPARE(snapshotTree(lib), before);

        // Second run skips all 4 existing folders without altering output
        const auto outSnap = snapshotTree(out);
        const core::OrganizeResult res2 = core::organizeEditions(entries, {lib}, out, appDir);
        QCOMPARE(res2.copied.size(), 0);
        QCOMPARE(res2.skipped.size(), 4);
        QCOMPARE(snapshotTree(out), outSnap);
    }

    void translators_layout_matches_python_reference() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = core::winJoinPath(tmp.path(), QStringLiteral("library"));
        const QString out = core::winJoinPath(tmp.path(), QStringLiteral("output"));
        const QString appDir = core::winJoinPath(tmp.path(), QStringLiteral("data"));
        QDir().mkpath(lib);
        QDir().mkpath(out);
        QDir().mkpath(appDir);

        writeSolidPng(core::winJoinPath(lib, QStringLiteral("[ABC] Sun Ch. 1 =Moon Team=/1.png")), Qt::red);
        writeSolidPng(core::winJoinPath(lib, QStringLiteral("[ABC] Sun Ch. 2 [Перевод - Роса]/1.png")), Qt::blue);
        const QString rainDir = core::winJoinPath(lib, QStringLiteral("[DEF] Rain Ch. 1"));
        writeSolidPng(core::winJoinPath(rainDir, QStringLiteral("1.png")), Qt::green);
        writeTextFile(core::winJoinPath(rainDir, QStringLiteral("ComicInfo.xml")),
                      QByteArray("<ComicInfo><Translator>Moon Team</Translator></ComicInfo>"));

        const core::ScanReport rep = core::scanLibrary({lib});
        QSet<QString> translators;
        std::vector<core::OrganizeEntry> entries;
        for (const auto& it : rep.items) {
            translators.insert(it.translator);
            entries.push_back(core::OrganizeEntry{it, it.translator});
        }
        QCOMPARE(translators, QSet<QString>({QStringLiteral("Moon Team"), QStringLiteral("Роса")}));

        const core::OrganizeResult res = core::organizeEditions(entries, {lib}, out, appDir);
        QCOMPARE(res.copied.size(), 3);
        QVERIFY(QDir(core::winJoinPath(out, QStringLiteral("Роса\\Sun"))).exists());
        QVERIFY(QDir(core::winJoinPath(out, QStringLiteral("Moon Team\\Rain"))).exists());
        QVERIFY(QDir(core::winJoinPath(out, QStringLiteral("Moon Team\\Sun"))).exists());
    }

    void collision_overlap_traversal_and_cancel_leave_sources_and_target_clean() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = core::winJoinPath(tmp.path(), QStringLiteral("library"));
        const QString out = core::winJoinPath(tmp.path(), QStringLiteral("output"));
        const QString appDir = core::winJoinPath(tmp.path(), QStringLiteral("data"));
        QDir().mkpath(lib);
        QDir().mkpath(out);
        QDir().mkpath(appDir);

        writeSolidPng(core::winJoinPath(lib, QStringLiteral("Sea/01/1.png")), Qt::red);
        writeSolidPng(core::winJoinPath(lib, QStringLiteral("Sea/02/1.png")), Qt::blue);

        const auto before = snapshotTree(lib);
        const core::ScanReport rep = core::scanLibrary({lib});
        QCOMPARE(static_cast<int>(rep.items.size()), 2);
        const core::Item& a = rep.items[0];
        const core::Item& b = rep.items[1];

        // Reject "..", empty owner, overlapping target inside source, and duplicate target paths
        auto expectsValueError = [](auto&& fn) {
            try {
                fn();
                return false;
            } catch (const mma::diag::AppError& err) {
                return err.typeTag() == "ValueError";
            }
        };

        QVERIFY(expectsValueError([&] {
            (void)core::organizeEditions({{a, QStringLiteral("..")}}, {lib}, out, appDir);
        }));
        QVERIFY(expectsValueError([&] {
            (void)core::organizeEditions({{a, QString()}}, {lib}, out, appDir);
        }));
        const QString nestedTarget = core::winJoinPath(lib, QStringLiteral("nested_out"));
        QDir().mkpath(nestedTarget);
        QVERIFY(expectsValueError([&] {
            (void)core::organizeEditions({{a, QStringLiteral("Team")}}, {lib}, nestedTarget, appDir);
        }));
        QVERIFY(QDir().rmdir(nestedTarget));
        QVERIFY(expectsValueError([&] {
            (void)core::organizeEditions({{a, QStringLiteral("Team")}, {a, QStringLiteral("Team")}},
                                         {lib}, out, appDir);
        }));
        Q_UNUSED(b);

        // Cancel when .mma-* stage appears cleans up completely and leaves target empty
        core::OrganizeOptions cancelOpts;
        cancelOpts.check = [&]() {
            for (const auto& e : core::enumerateDirectory(out)) {
                if (e.name.startsWith(QStringLiteral(".mma-"))) {
                    throw mma::diag::CancelledError();
                }
            }
        };
        bool cancelled = false;
        try {
            (void)core::organizeEditions({{a, QStringLiteral("Team")}}, {lib}, out, appDir, cancelOpts);
        } catch (const mma::diag::CancelledError&) {
            cancelled = true;
        }
        QVERIFY(cancelled);
        QVERIFY(core::enumerateDirectory(out).empty());

        // Traversal attempt "../Team" is sanitized inside `out` and NEVER escapes to `tmp/Team`
        const core::OrganizeResult safeRes =
            core::organizeEditions({{a, QStringLiteral("../Team")}}, {lib}, out, appDir);
        QCOMPARE(safeRes.copied.size(), 1);
        QVERIFY(!QDir(core::winJoinPath(tmp.path(), QStringLiteral("Team"))).exists());
        QCOMPARE(snapshotTree(lib), before);
    }

    void organize_dialog_switches_modes_detects_collisions_and_runs_in_window() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = core::winJoinPath(tmp.path(), QStringLiteral("library"));
        const QString out = core::winJoinPath(tmp.path(), QStringLiteral("organized_out"));
        QDir().mkpath(lib);
        QDir().mkpath(out);

        writeSolidPng(core::winJoinPath(lib, QStringLiteral("[Aki] Rain Ch. 1 =Rosa=/1.png")), Qt::red);
        writeSolidPng(core::winJoinPath(lib, QStringLiteral("[Aki] Rain Ch. 2 =Rosa=/1.png")), Qt::blue);

        ui::MainWindow w(core::winJoinPath(tmp.path(), QStringLiteral("profile")));
        w.show();
        ui::AppConfig cfg = w.config();
        cfg.sources = {lib};
        w.applyConfig(cfg, true);
        QVERIFY(w.waitForTasks(15000));

        auto dlg = w.createOrganizeDialog();
        QVERIFY(dlg != nullptr);
        QCOMPARE(dlg->tableWidget()->rowCount(), 2);
        QVERIFY(!dlg->applyButton()->isEnabled());  // target empty initially

        // Mode 0 = author ("Aki"), Mode 1 = translator ("Rosa")
        QCOMPARE(dlg->tableWidget()->item(0, 2)->text(), QStringLiteral("Aki"));
        dlg->setModeIndex(1);
        QCOMPARE(dlg->tableWidget()->item(0, 2)->text(), QStringLiteral("Rosa"));

        // Target inside source is rejected cleanly
        const QString insideSrc = core::winJoinPath(lib, QStringLiteral("bad_target"));
        QDir().mkpath(insideSrc);
        dlg->setTargetDir(insideSrc);
        QVERIFY(!dlg->validateAndAccept());
        QVERIFY(dlg->validationError().contains(QStringLiteral("вне библиотеки")));

        // Valid external target succeeds and copies via MainWindow::runOrganize
        dlg->setTargetDir(out);
        QVERIFY(dlg->validateAndAccept());
        QVERIFY(dlg->outcome().accepted);
        QCOMPARE(static_cast<int>(dlg->outcome().entries.size()), 2);

        QVERIFY(w.runOrganize(dlg->outcome().entries, dlg->outcome().targetDir));
        QVERIFY(w.waitForTasks(15000));
        QVERIFY(QDir(core::winJoinPath(out, QStringLiteral("Rosa\\Rain"))).exists());
        w.close();
    }
};

QTEST_MAIN(TestOrganizeE07)
#include "test_organize_e07.moc"
