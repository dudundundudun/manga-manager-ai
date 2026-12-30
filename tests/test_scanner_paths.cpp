#include "core/diagnostics.hpp"
#include "core/scanner.hpp"
#include "core/win_paths.hpp"

#include <QDir>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

using namespace mma::core;

namespace {

void writeDummyPng(const QString& path, const QByteArray& payload = QByteArrayLiteral("\x89PNG\r\n\x1a\nTEST")) {
    const QString parent = winParentPath(path);
    QDir().mkpath(parent);
    QFile f(path);
    QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Truncate), qPrintable(path));
    f.write(payload);
}

QString addWork(const QString& root, const QString& rel, const QStringList& files = {QStringLiteral("1.png")}) {
    const QString dir = QDir(root).filePath(rel);
    QDir().mkpath(dir);
    for (int i = 0; i < files.size(); ++i) {
        writeDummyPng(QDir(dir).filePath(files[i]),
                      QByteArrayLiteral("\x89PNG\r\n\x1a\n") + rel.toUtf8() + QByteArray::number(i));
    }
    return normalizeWinPath(dir);
}

}  // namespace

class ScannerPathsTest : public QObject {
    Q_OBJECT

private slots:
    void multiple_roots_nested_target_and_validation() {
        // Mirrors test_library.Catalog.test_cache_nested_target_and_offline
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = QDir(tmp.path()).filePath(QStringLiteral("lib"));
        const QString lib2 = QDir(tmp.path()).filePath(QStringLiteral("lib2"));
        const QString appDir = QDir(tmp.path()).filePath(QStringLiteral("profile"));
        QDir().mkpath(appDir);

        addWork(lib, QStringLiteral("Sea/01"));
        addWork(lib, QStringLiteral("Sea/02"));
        const QString target = QDir(lib).filePath(QStringLiteral("Collected"));
        addWork(lib, QStringLiteral("Collected/Book"));
        addWork(lib2, QStringLiteral("[Аки Мори] После дождя Глава 1 [RU]"));

        // Overlapping roots [lib, lib/Sea, lib, lib2] deduplicate cleanly; nested target is skipped!
        const QStringList sources = {lib, QDir(lib).filePath(QStringLiteral("Sea")), lib, lib2};
        ScanOptions opts;
        opts.target = target;
        opts.appDir = appDir;
        const ScanReport report = scanLibrary(sources, opts);
        QVERIFY(report.errors.isEmpty());
        QCOMPARE(report.items.size(), std::size_t{3});  // Sea/01, Sea/02, lib2 work (NOT Collected/Book!)

        // Invalid target/source combinations MUST throw ValueError
        auto expectValueError = [](const std::function<void()>& fn) {
            bool caught = false;
            try {
                fn();
            } catch (const mma::diag::AppError& exc) {
                caught = (exc.typeTag() == "ValueError");
            }
            return caught;
        };

        QVERIFY(expectValueError([&]() { validateDirs({lib}, lib); }));
        QVERIFY(expectValueError([&]() { validateDirs({QDir(lib).filePath(QStringLiteral("Sea"))}, lib); }));
        QVERIFY(expectValueError([&]() { validateDirs({lib}, QDir(lib).filePath(QStringLiteral("Sea/01"))); }));
        QVERIFY(expectValueError([&]() { validateDirs({lib}, appDir, appDir); }));
        QVERIFY(expectValueError([&]() { validateDirs({QStringLiteral("relative/folder")}); }));
    }

    void deep_nesting_without_3_level_limit_and_max_depth_guard() {
        // Mirrors test_stage1.Stage1Core.test_deep_nesting_without_3_level_limit
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = QDir(tmp.path()).filePath(QStringLiteral("lib"));

        addWork(lib, QStringLiteral("18+/Hijiri Tsukasa/My Series/Том 1/Глава 1"));
        addWork(lib, QStringLiteral("18+/Hijiri Tsukasa/My Series/Том 1/Глава 2"));

        const ScanReport report = scanLibrary({lib});
        QVERIFY(report.errors.isEmpty());
        QCOMPARE(report.items.size(), std::size_t{2});
        for (const Item& it : report.items) {
            QCOMPARE(it.title, QStringLiteral("My Series"));
            QCOMPARE(it.author, QStringLiteral("Hijiri Tsukasa"));
            QCOMPARE(it.volume, QStringLiteral("1"));
        }

        // Depth > kMaxScanDepth (16) reports error without crashing or infinite recursion
        QString deepRel = QStringLiteral("d0");
        for (int d = 1; d <= kMaxScanDepth + 2; ++d) {
            deepRel += QStringLiteral("/d%1").arg(d);
        }
        addWork(lib, deepRel);
        const ScanReport deepRep = scanLibrary({lib});
        bool sawDepthWarning = false;
        for (const QString& e : deepRep.errors) {
            if (e.contains(QStringLiteral("Слишком глубокая вложенность"))) {
                sawDepthWarning = true;
            }
        }
        QVERIFY(sawDepthWarning);
    }

    void windows_junction_loop_skipped_and_rejected_as_root() {
        // Mirrors test_library.Catalog.test_junction_loop
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));
        addWork(lib, QStringLiteral("Sea/01"));
        const QString link = normalizeWinPath(QDir(lib).filePath(QStringLiteral("Sea/Loop")));

        QProcess mklink;
        mklink.start(QStringLiteral("cmd.exe"),
                     {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"), link, lib});
        QVERIFY(mklink.waitForFinished(5000));
        if (mklink.exitCode() != 0) {
            QSKIP("NTFS junction creation not permitted in this environment");
        }

        // Verify lstat detects the junction as a reparse point link
        const WinFileStat linkStat = lstatWin(link);
        QVERIFY(linkStat.isLink());

        // Scan skips the junction without looping
        const ScanReport report = scanLibrary({lib});
        QCOMPARE(report.items.size(), std::size_t{1});
        QCOMPARE(report.skipped, 1);
        QVERIFY(report.errors.isEmpty());

        // validateDirs rejects a junction as a root
        bool rejected = false;
        try {
            validateDirs({link});
        } catch (const mma::diag::AppError& exc) {
            rejected = (exc.typeTag() == "ValueError");
        }
        QVERIFY(rejected);

        // Clean up junction cleanly before QTemporaryDir removal (rmdir removes junction, not target)
        QProcess::execute(QStringLiteral("cmd.exe"), {QStringLiteral("/c"), QStringLiteral("rmdir"), link});
    }

    void windows_hardlinks_share_dev_ino_and_are_detected() {
        // Mirrors test_library.Catalog.test_hardlink
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = QDir(tmp.path()).filePath(QStringLiteral("lib"));
        const QString a = addWork(lib, QStringLiteral("Sea/01"));
        const QString b = addWork(lib, QStringLiteral("Sea/02"));

#ifdef Q_OS_WIN
        const QString srcFile = winJoinPath(a, QStringLiteral("1.png"));
        const QString dstFile = winJoinPath(b, QStringLiteral("2.png"));
        const BOOL ok = CreateHardLinkW(dstFile.toStdWString().c_str(),
                                        srcFile.toStdWString().c_str(), nullptr);
        if (!ok) {
            QSKIP("Hard links not permitted in this environment");
        }
#endif
        const ScanReport report = scanLibrary({lib});
        QCOMPARE(report.items.size(), std::size_t{2});
        const auto dupes = findDuplicatePhysicalPages(report.items);
        QCOMPARE(dupes.size(), std::size_t{1});
        QVERIFY(dupes[0].ino != 0);
        QCOMPARE(dupes[0].firstPageName, QStringLiteral("1.png"));
        QCOMPARE(dupes[0].secondPageName, QStringLiteral("2.png"));
    }

    void inaccessible_branch_and_offline_root_prevent_false_deletions() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));
        const QString branchA = addWork(lib, QStringLiteral("AuthorA/Work1"));
        const QString branchB = addWork(lib, QStringLiteral("AuthorB/Work2"));
        QVERIFY(!branchA.isEmpty() && !branchB.isEmpty());

        const ScanReport first = scanLibrary({lib});
        QCOMPARE(first.items.size(), std::size_t{2});
        QVERIFY(first.errors.isEmpty());

        // Case 1: Inaccessible child branch (AuthorB) fails to read -> AuthorB/Work2 kept offline, AuthorA stays live
        const QString lockedParent = normalizeWinPath(QDir(lib).filePath(QStringLiteral("AuthorB")));
        ScanOptions lockedOpts;
        lockedOpts.previous = first.items;
        lockedOpts.dirEnumerator = [&](const QString& dir) -> std::vector<WinDirEntry> {
            if (winPathsEqual(dir, lockedParent)) {
                throw mma::diag::AppError("Access is denied", "OSError");
            }
            return enumerateDirectory(dir);
        };
        const ScanReport partial = scanLibrary({lib}, lockedOpts);
        QCOMPARE(partial.errors.size(), 1);
        QCOMPARE(partial.items.size(), std::size_t{2});
        int onlineCount = 0;
        int offlineCount = 0;
        for (const Item& it : partial.items) {
            if (it.offline) {
                ++offlineCount;
                QCOMPARE(it.title, QStringLiteral("Work2"));
            } else {
                ++onlineCount;
                QCOMPARE(it.title, QStringLiteral("Work1"));
            }
        }
        QCOMPARE(onlineCount, 1);
        QCOMPARE(offlineCount, 1);

        // Case 2: Whole root renamed/disconnected -> all previous items preserved as offline
        const QString renamedLib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("disabled")));
        QVERIFY(QDir().rename(lib, renamedLib));
        ScanOptions offlineOpts;
        offlineOpts.previous = first.items;
        const ScanReport offlineRep = scanLibrary({lib}, offlineOpts);
        QCOMPARE(offlineRep.items.size(), std::size_t{2});
        QCOMPARE(offlineRep.status.value(lib), false);
        for (const Item& it : offlineRep.items) {
            QVERIFY(it.offline);
        }
    }

    void cancellation_stops_traversal_cleanly() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = QDir(tmp.path()).filePath(QStringLiteral("lib"));
        for (int i = 0; i < 6; ++i) {
            addWork(lib, QStringLiteral("Work_%1").arg(i));
        }

        int checks = 0;
        ScanOptions opts;
        opts.check = [&]() {
            if (++checks >= 4) {
                throw mma::diag::CancelledError();
            }
        };

        bool cancelled = false;
        try {
            (void)scanLibrary({lib}, opts);
        } catch (const mma::diag::CancelledError&) {
            cancelled = true;
        }
        QVERIFY(cancelled);
    }
};

QTEST_MAIN(ScannerPathsTest)
#include "test_scanner_paths.moc"
