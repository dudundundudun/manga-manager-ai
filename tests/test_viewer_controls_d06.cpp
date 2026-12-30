#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"
#include "ui/viewer.hpp"

#include <QApplication>
#include <QBuffer>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QTemporaryDir>
#include <QWheelEvent>
#include <QtTest/QtTest>

using namespace mma::core;
using namespace mma::ui;

namespace {

void writeColorPng(const QString& path, const QColor& color) {
    QDir().mkpath(winParentPath(path));
    QImage img(120, 160, QImage::Format_RGB32);
    img.fill(color);
    QByteArray out;
    QBuffer buf(&out);
    if (!buf.open(QIODevice::WriteOnly) || !img.save(&buf, "PNG")) qFatal("png failed");
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) qFatal("write failed");
    f.write(out);
}

}  // namespace

class ViewerControlsD06Test : public QObject {
    Q_OBJECT

private slots:
    void shortcuts_wheel_fullscreen_chrome_esc_slideshow_and_persistence() {
        // Mirrors test_window.Interface.test_viewer_and_seam_viewer completely!
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));
        const QString dbPath = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("profile.db")));

        writeColorPng(QDir(lib).filePath(QStringLiteral("[Aki] Ch1/01.png")), QColor("#cc3333"));
        writeColorPng(QDir(lib).filePath(QStringLiteral("[Aki] Ch1/02.png")), QColor("#33cc33"));
        writeColorPng(QDir(lib).filePath(QStringLiteral("[Aki] Ch1/03.png")), QColor("#3333cc"));

        const auto items = scanLibrary({lib}).items;
        QCOMPARE(items.size(), std::size_t{1});
        Store store(dbPath);

        {
            PageViewer pv(items[0], &store, 0);
            pv.show();
            QVERIFY(QTest::qWaitForWindowExposed(&pv));
            QCOMPARE(pv.currentIndex(), 0);

            // 1. PageDown / PageUp / Arrows / Space / Home / End
            QKeyEvent pgDown(QEvent::KeyPress, Qt::Key_PageDown, Qt::NoModifier);
            QCoreApplication::sendEvent(&pv, &pgDown);
            QCOMPARE(pv.currentIndex(), 1);

            QKeyEvent rightKey(QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier);
            QCoreApplication::sendEvent(&pv, &rightKey);
            QCOMPARE(pv.currentIndex(), 2);

            QKeyEvent pgUp(QEvent::KeyPress, Qt::Key_PageUp, Qt::NoModifier);
            QCoreApplication::sendEvent(&pv, &pgUp);
            QCOMPARE(pv.currentIndex(), 1);

            QKeyEvent leftKey(QEvent::KeyPress, Qt::Key_Left, Qt::NoModifier);
            QCoreApplication::sendEvent(&pv, &leftKey);
            QCOMPARE(pv.currentIndex(), 0);

            QKeyEvent spaceKey(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier);
            QCoreApplication::sendEvent(&pv, &spaceKey);
            QCOMPARE(pv.currentIndex(), 1);

            QKeyEvent endKey(QEvent::KeyPress, Qt::Key_End, Qt::NoModifier);
            QCoreApplication::sendEvent(&pv, &endKey);
            QCOMPARE(pv.currentIndex(), 2);

            QKeyEvent homeKey(QEvent::KeyPress, Qt::Key_Home, Qt::NoModifier);
            QCoreApplication::sendEvent(&pv, &homeKey);
            QCOMPARE(pv.currentIndex(), 0);

            // 2. Mouse wheel down -> next, wheel up -> prev
            QWheelEvent wheelDown(QPointF(50, 50), QPointF(50, 50), QPoint(0, 0), QPoint(0, -120),
                                  Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
            QCoreApplication::sendEvent(pv.canvasLabel(), &wheelDown);
            QCOMPARE(pv.currentIndex(), 1);

            QWheelEvent wheelUp(QPointF(50, 50), QPointF(50, 50), QPoint(0, 0), QPoint(0, 120),
                                Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
            QCoreApplication::sendEvent(pv.canvasLabel(), &wheelUp);
            QCOMPARE(pv.currentIndex(), 0);

            // 3. Double-click on canvas, F11, F toggle fullscreen; Esc exits fullscreen without closing!
            QMouseEvent dblClick(QEvent::MouseButtonDblClick, QPointF(50, 50), QPointF(50, 50),
                                 Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(pv.canvasLabel(), &dblClick);
            QCoreApplication::processEvents();
            QVERIFY(pv.isFullScreen());

            QKeyEvent esc1(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
            QCoreApplication::sendEvent(&pv, &esc1);
            QCoreApplication::processEvents();
            QVERIFY(!pv.isFullScreen());
            QVERIFY(pv.isVisible());

            QKeyEvent keyF11(QEvent::KeyPress, Qt::Key_F11, Qt::NoModifier);
            QCoreApplication::sendEvent(&pv, &keyF11);
            QCoreApplication::processEvents();
            QVERIFY(pv.isFullScreen());

            QKeyEvent keyF(QEvent::KeyPress, Qt::Key_F, Qt::NoModifier);
            QCoreApplication::sendEvent(&pv, &keyF);
            QCoreApplication::processEvents();
            QVERIFY(!pv.isFullScreen());

            // 4. H hides top & bottom bars; Esc restores bars without closing!
            QKeyEvent keyH(QEvent::KeyPress, Qt::Key_H, Qt::NoModifier);
            QCoreApplication::sendEvent(&pv, &keyH);
            QVERIFY(pv.isChromeHidden());
            QVERIFY(!pv.topBar()->isVisible());
            QVERIFY(!pv.bottomBar()->isVisible());

            QKeyEvent esc2(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
            QCoreApplication::sendEvent(&pv, &esc2);
            QVERIFY(!pv.isChromeHidden());
            QVERIFY(pv.topBar()->isVisible());
            QVERIFY(pv.bottomBar()->isVisible());
            QVERIFY(pv.isVisible());

            // 5. Slideshow presets (1..60s), custom interval up to 600s, loop stop & wrap
            pv.setSlideshowDelaySeconds(1);
            QCOMPARE(pv.slideshowDelaySeconds(), 1);
            QVERIFY(!pv.delaySpinBox()->isVisible());

            pv.setSlideshowDelaySeconds(15);
            QCOMPARE(pv.slideshowDelaySeconds(), 15);

            pv.setSlideshowDelaySeconds(600);
            QCOMPARE(pv.slideshowDelaySeconds(), 600);
            QVERIFY(pv.delaySpinBox()->isVisible());

            pv.setSlideshowDelaySeconds(25);
            QCOMPARE(pv.slideshowDelaySeconds(), 25);
            QVERIFY(pv.delaySpinBox()->isVisible());

            pv.go(0);
            pv.loopCheckBox()->setChecked(false);
            pv.startSlideshow();
            QVERIFY(pv.isSlideshowActive());
            QCOMPARE(pv.slideshowTimerIntervalMs(), 25000);
            pv.onSlideshowTick();
            QCOMPARE(pv.currentIndex(), 1);
            pv.onSlideshowTick();
            QCOMPARE(pv.currentIndex(), 2);
            pv.onSlideshowTick();  // last page with loop=false stops cleanly
            QVERIFY(!pv.isSlideshowActive());

            pv.loopCheckBox()->setChecked(true);
            pv.startSlideshow();
            pv.onSlideshowTick();  // wraps to page 0 when loop=true
            QCOMPARE(pv.currentIndex(), 0);
            QVERIFY(pv.isSlideshowActive());
            pv.stopSlideshow();
            pv.close();
        }

        // 6. Reopen PageViewer on same Store -> saved slideshow delay (25s) and loop (true) restored!
        PageViewer pv2(items[0], &store, 0);
        QCOMPARE(pv2.slideshowDelaySeconds(), 25);
        QVERIFY(pv2.loopCheckBox()->isChecked());
        pv2.close();
    }
};

QTEST_MAIN(ViewerControlsD06Test)
#include "test_viewer_controls_d06.moc"
