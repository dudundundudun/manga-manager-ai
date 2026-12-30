#include "core/version.hpp"
#include "ui/main_window.hpp"
#include "ui/style.hpp"

#include <QApplication>
#include <QDir>
#include <QStandardPaths>
#include <QtTest/QtTest>

class WindowSmokeTest : public QObject {
    Q_OBJECT

private slots:
    void opens_and_closes_offscreen_without_touching_profile() {
        QApplication* app = qobject_cast<QApplication*>(QCoreApplication::instance());
        QVERIFY(app != nullptr);
        mma::ui::applyAppTheme(*app);

        // Verify test passes an empty homeDir and never touches any profile directory.
        mma::ui::MainWindow window;
        QVERIFY(window.homeDir().isEmpty());
        QCOMPARE(window.windowTitle(), QString::fromUtf8(mma::kAppName));
        QVERIFY(!window.windowIcon().pixmap(32, 32).isNull());
        QVERIFY(!mma::ui::svgIcon(QStringLiteral("folder")).pixmap(24, 24).isNull());

        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QVERIFY(window.isVisible());

        window.close();
        QCoreApplication::processEvents();
        QVERIFY(!window.isVisible());
    }
};

QTEST_MAIN(WindowSmokeTest)
#include "test_window_smoke.moc"
