#include "core/demo.hpp"
#include "core/profile_lock.hpp"
#include "core/scanner.hpp"
#include "ui/main_window.hpp"
#include "ui/style.hpp"

#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma::core;
using namespace mma::ui;

class ShellD01Test : public QObject {
    Q_OBJECT

private slots:
    void tabs_settings_svg_and_stylesheet_work() {
        QApplication* app = qobject_cast<QApplication*>(QCoreApplication::instance());
        QVERIFY(app != nullptr);
        applyAppTheme(*app);
        QVERIFY(app->styleSheet().contains(QStringLiteral("#9f85ff")));

        // Verify full SVG icon set renders cleanly
        const QStringList icons = availableIconNames();
        QVERIFY(icons.size() >= 30);
        for (const QString& name : icons) {
            const QIcon ic = svgIcon(name);
            QVERIFY2(!ic.isNull(), qPrintable(QStringLiteral("Null SVG icon: ") + name));
            QVERIFY2(!ic.pixmap(24, 24).isNull(), qPrintable(QStringLiteral("Empty pixmap for: ") + name));
        }

        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        MainWindow win(tmp.path(), /*preview=*/false);
        win.show();
        QVERIFY(QTest::qWaitForWindowExposed(&win));

        // Initially welcome page (no sources yet)
        QCOMPARE(win.currentStackIndex(), 0);
        QVERIFY(!win.isDemo());

        // Enter demo profile -> all 4 tabs switch cleanly (stack indices 1..4)
        win.openProfile(true);
        QVERIFY(win.isDemo());
        QVERIFY(win.demoBadge()->isVisible());

        for (int tab = 0; tab < 4; ++tab) {
            win.switchTab(tab);
            QCOMPARE(win.activeTab(), tab);
            QCOMPARE(win.currentStackIndex(), tab + 1);
            for (int j = 0; j < 4; ++j) {
                QCOMPARE(win.navButton(j)->property("active").toBool(), j == tab);
            }
        }

        // Open and close Settings dialog cleanly offscreen
        auto dlg = win.createSettingsDialog(&win);
        QVERIFY(dlg != nullptr);
        dlg->show();
        QVERIFY(QTest::qWaitForWindowExposed(dlg.get()));
        QVERIFY(dlg->isVisible());
        dlg->close();
        QCoreApplication::processEvents();
        QVERIFY(!dlg->isVisible());

        win.close();
    }

    void normal_and_demo_profiles_are_isolated() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        MainWindow win(tmp.path(), /*preview=*/false);
        const QString normalDb = win.activeDbPath();
        QVERIFY(!normalDb.isEmpty());
        QVERIFY(!normalDb.contains(QStringLiteral("demo")));

        // Store a marker setting in the normal profile
        win.store()->set(QStringLiteral("profile_marker"), JsonValue(QStringLiteral("normal_only")));
        QCOMPARE(win.store()->get(QStringLiteral("profile_marker"))->toString(), QStringLiteral("normal_only"));

        // Switch to demo profile -> completely separate DB + generated demo library (>= 10 chapters)
        win.openProfile(true);
        const QString demoDb = win.activeDbPath();
        QVERIFY(demoDb != normalDb);
        QVERIFY(demoDb.contains(QStringLiteral("demo")));
        QVERIFY(!win.store()->get(QStringLiteral("profile_marker")).has_value());

        win.store()->set(QStringLiteral("profile_marker"), JsonValue(QStringLiteral("demo_only")));
        QCOMPARE(win.config().sources.size(), 1);
        const ScanReport demoScan = scanLibrary(win.config().sources);
        QVERIFY2(demoScan.items.size() >= 10,
                 qPrintable(QStringLiteral("Expected >= 10 demo items, got %1").arg(demoScan.items.size())));

        // Switch back to normal profile -> normal marker intact, demo marker absent!
        win.openProfile(false);
        QCOMPARE(win.activeDbPath(), normalDb);
        QCOMPARE(win.store()->get(QStringLiteral("profile_marker"))->toString(), QStringLiteral("normal_only"));
        QVERIFY(win.config().sources.isEmpty());
    }

    void second_instance_lock_blocks_and_releases_cleanly() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        ProfileLock first(tmp.path());
        QVERIFY(first.tryAcquire());
        QVERIFY(first.isLocked());

        ProfileLock second(tmp.path());
        QVERIFY(!second.tryAcquire());  // Blocked while first holds the lock!
        QVERIFY(!second.isLocked());

        first.release();
        QVERIFY(!first.isLocked());

        // Now second instance succeeds cleanly
        QVERIFY(second.tryAcquire());
        QVERIFY(second.isLocked());
        second.release();
    }

    void preview_mode_blocks_publication() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        MainWindow win(tmp.path(), /*preview=*/true);
        QVERIFY(win.isPreview());
        QVERIFY(!win.canPublish());
        win.openProfile(true);
        const QString targetDir = win.config().target;
        QVERIFY(QDir(targetDir).exists());

        QString reason;
        const bool allowed = win.requestPublish(QStringLiteral("После дождя"), &reason);
        QVERIFY(!allowed);
        QVERIFY(reason.contains(QStringLiteral("--preview")));

        // Target directory must remain completely empty!
        QVERIFY(QDir(targetDir).entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty());
    }
};

QTEST_MAIN(ShellD01Test)
#include "test_shell_d01.moc"
