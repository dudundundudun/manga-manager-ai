#include "core/models.hpp"
#include "core/scanner.hpp"
#include "ui/viewer.hpp"

#include <QApplication>
#include <QColor>
#include <QDir>
#include <QImage>
#include <QKeyEvent>
#include <QTemporaryDir>
#include <QWheelEvent>
#include <QtTest/QtTest>

using namespace mma;

namespace {

void saveImage(const QString& path, int w, int h, const QColor& color) {
    QImage img(w, h, QImage::Format_RGB32);
    img.fill(color);
    QVERIFY2(img.save(path, "PNG"), qPrintable(path));
}

core::Item scanSingleDir(const QString& dirPath) {
    core::ScanOptions opts;
    opts.fast = true;
    const core::ScanReport rep = core::scanLibrary({dirPath}, opts);
    return rep.items.empty() ? core::Item{} : rep.items.front();
}

}  // namespace

class TestViewerSpreadD09 final : public QObject {
    Q_OBJECT

private slots:
    void ctrl_wheel_zoom_on_single_page_without_turning_page() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dir = QDir(tmp.path()).filePath(QStringLiteral("[Author] Zoom Test Ch. 1"));
        QVERIFY(QDir().mkpath(dir));
        saveImage(QDir(dir).filePath(QStringLiteral("01.png")), 400, 600, QColor(40, 80, 160));
        saveImage(QDir(dir).filePath(QStringLiteral("02.png")), 400, 600, QColor(160, 80, 40));

        const core::Item item = scanSingleDir(dir);
        QCOMPARE(item.pages.size(), std::size_t{2});

        ui::PageViewer pv(item, nullptr, 0);
        pv.show();
        QApplication::processEvents();

        QCOMPARE(pv.readerMode(), ui::ReaderMode::SinglePage);
        QCOMPARE(pv.zoomFactor(), 1.0);
        const int baseWidth = pv.canvasLabel()->pixmap().width();
        QVERIFY(baseWidth > 0);

        // Ctrl+Wheel up -> zoom in, stays on page 0
        QWheelEvent zoomIn(QPointF(50, 50), QPointF(50, 50), QPoint(), QPoint(0, 120),
                           Qt::NoButton, Qt::ControlModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(pv.canvasLabel(), &zoomIn);
        QVERIFY(pv.zoomFactor() > 1.2);
        QCOMPARE(pv.currentIndex(), 0);
        QVERIFY(pv.canvasLabel()->pixmap().width() > baseWidth);

        // Another Ctrl+Wheel up -> 1.5x
        QWheelEvent zoomIn2(QPointF(50, 50), QPointF(50, 50), QPoint(), QPoint(0, 120),
                            Qt::NoButton, Qt::ControlModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(pv.canvasLabel(), &zoomIn2);
        QVERIFY(pv.zoomFactor() >= 1.49);

        // Ctrl+Wheel down -> zooms out back toward 1.25
        QWheelEvent zoomOut(QPointF(50, 50), QPointF(50, 50), QPoint(), QPoint(0, -120),
                            Qt::NoButton, Qt::ControlModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(pv.canvasLabel(), &zoomOut);
        QVERIFY(pv.zoomFactor() < 1.3);
        QCOMPARE(pv.currentIndex(), 0);

        // Ctrl+0 resets zoom to 1.0 (100%)
        QKeyEvent resetKey(QEvent::KeyPress, Qt::Key_0, Qt::ControlModifier);
        QApplication::sendEvent(&pv, &resetKey);
        QCOMPARE(pv.zoomFactor(), 1.0);
        QCOMPARE(pv.zoomResetButton()->text(), QStringLiteral("100%"));

        pv.close();
    }

    void rtl_spread_cover_wide_scans_odd_count_and_mode_switch_preserves_position() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        // 6-page item with distinct solid colors and a wide landscape double-spread at index 3
        const QString dir6 = QDir(tmp.path()).filePath(QStringLiteral("[Author] Spread Test Ch. 1"));
        QVERIFY(QDir().mkpath(dir6));
        saveImage(QDir(dir6).filePath(QStringLiteral("01.png")), 400, 600, QColor(200, 30, 30));   // 0: cover (red)
        saveImage(QDir(dir6).filePath(QStringLiteral("02.png")), 400, 600, QColor(30, 200, 30));   // 1: portrait (green)
        saveImage(QDir(dir6).filePath(QStringLiteral("03.png")), 400, 600, QColor(30, 30, 200));   // 2: portrait (blue)
        saveImage(QDir(dir6).filePath(QStringLiteral("04.png")), 960, 600, QColor(220, 200, 20));  // 3: WIDE spread (yellow)
        saveImage(QDir(dir6).filePath(QStringLiteral("05.png")), 400, 600, QColor(200, 30, 200));  // 4: portrait (magenta)
        saveImage(QDir(dir6).filePath(QStringLiteral("06.png")), 400, 600, QColor(30, 200, 200));  // 5: portrait (cyan)

        const core::Item item6 = scanSingleDir(dir6);
        QCOMPARE(item6.pages.size(), std::size_t{6});

        ui::PageViewer pv(item6, nullptr, 0);
        pv.show();

        // Check wide detection
        QVERIFY(!pv.isPageWide(0));
        QVERIFY(!pv.isPageWide(1));
        QVERIFY(pv.isPageWide(3));

        // 1. Switch to TwoPageRtl with coverSolo=true -> [0], [1,2], [3], [4,5]
        pv.setCoverSolo(true);
        pv.setReaderMode(ui::ReaderMode::TwoPageRtl);
        const auto spSolo = pv.computeSpreads();
        QCOMPARE(spSolo.size(), std::size_t{4});
        QCOMPARE(spSolo[0], (ui::SpreadPair{0, -1}));
        QCOMPARE(spSolo[1], (ui::SpreadPair{1, 2}));
        QCOMPARE(spSolo[2], (ui::SpreadPair{3, -1}));
        QCOMPARE(spSolo[3], (ui::SpreadPair{4, 5}));

        // Start on cover (0), step forward to spread [1, 2]
        QCOMPARE(pv.currentSpread(), (ui::SpreadPair{0, -1}));
        pv.step(1);
        QCOMPARE(pv.currentSpread(), (ui::SpreadPair{1, 2}));

        // Verify authentic RTL placement: page 2 (BLUE) on LEFT half, page 1 (GREEN) on RIGHT half!
        const QImage& spreadImg = pv.displayedImage();
        QVERIFY(!spreadImg.isNull());
        const QColor leftPixel = spreadImg.pixelColor(spreadImg.width() / 4, spreadImg.height() / 2);
        const QColor rightPixel = spreadImg.pixelColor((spreadImg.width() * 3) / 4, spreadImg.height() / 2);
        QVERIFY2(leftPixel.blue() > 180 && leftPixel.green() < 60, "Left half of RTL spread must be later page (blue)");
        QVERIFY2(rightPixel.green() > 180 && rightPixel.blue() < 60, "Right half of RTL spread must be earlier page (green)");

        // Step forward to wide scan (index 3) -> rendered SOLO
        pv.step(1);
        QCOMPARE(pv.currentSpread(), (ui::SpreadPair{3, -1}));
        QCOMPARE(pv.currentIndex(), 3);

        // Step forward to final spread [4, 5]
        pv.step(1);
        QCOMPARE(pv.currentSpread(), (ui::SpreadPair{4, 5}));

        // 2. CoverSolo=false -> [0,1], [2] (solo because 3 is wide!), [3] (wide), [4,5]
        pv.setCoverSolo(false);
        const auto spNoCover = pv.computeSpreads();
        QCOMPARE(spNoCover.size(), std::size_t{4});
        QCOMPARE(spNoCover[0], (ui::SpreadPair{0, 1}));
        QCOMPARE(spNoCover[1], (ui::SpreadPair{2, -1}));
        QCOMPARE(spNoCover[2], (ui::SpreadPair{3, -1}));
        QCOMPARE(spNoCover[3], (ui::SpreadPair{4, 5}));

        // 3. Switching modes preserves exact page position!
        pv.setCoverSolo(true);
        pv.setReaderMode(ui::ReaderMode::SinglePage);
        pv.go(2);
        QCOMPARE(pv.currentIndex(), 2);

        pv.setReaderMode(ui::ReaderMode::TwoPageRtl);
        QCOMPARE(pv.currentIndex(), 2);
        QCOMPARE(pv.currentSpread(), (ui::SpreadPair{1, 2}));

        pv.setReaderMode(ui::ReaderMode::SinglePage);
        QCOMPARE(pv.currentIndex(), 2);

        pv.close();

        // 4. Odd page count (5 portrait pages): coverSolo=false -> [0,1], [2,3], [4] (odd last page solo)
        const auto oddSpreads = ui::buildRtlSpreads(5, /*coverSolo=*/false, [](int) { return false; });
        QCOMPARE(oddSpreads.size(), std::size_t{3});
        QCOMPARE(oddSpreads[0], (ui::SpreadPair{0, 1}));
        QCOMPARE(oddSpreads[1], (ui::SpreadPair{2, 3}));
        QCOMPARE(oddSpreads[2], (ui::SpreadPair{4, -1}));

        const auto oddWithCover = ui::buildRtlSpreads(5, /*coverSolo=*/true, [](int) { return false; });
        QCOMPARE(oddWithCover.size(), std::size_t{3});
        QCOMPARE(oddWithCover[0], (ui::SpreadPair{0, -1}));
        QCOMPARE(oddWithCover[1], (ui::SpreadPair{1, 2}));
        QCOMPARE(oddWithCover[2], (ui::SpreadPair{3, 4}));
    }
};

QTEST_MAIN(TestViewerSpreadD09)
#include "test_viewer_spread_d09.moc"
