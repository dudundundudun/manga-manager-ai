#include "core/models.hpp"
#include "core/scanner.hpp"
#include "ui/viewer.hpp"

#include <QApplication>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QKeyEvent>
#include <QPainter>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma;

namespace {

void saveBorderedPng(const QString& path, int w, int h, int margin, const QColor& borderColor, const QColor& artColor) {
    QImage img(w, h, QImage::Format_RGB32);
    img.fill(borderColor);
    QPainter p(&img);
    p.fillRect(margin, margin, w - 2 * margin, h - 2 * margin, artColor);
    p.setPen(QPen(QColor(220, 40, 140), 4));
    p.drawRect(margin + 4, margin + 4, w - 2 * margin - 8, h - 2 * margin - 8);
    p.end();
    QVERIFY2(img.save(path, "PNG"), qPrintable(path));
}

QByteArray readAllBytes(const QString& path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

core::Item scanSingleDir(const QString& dirPath) {
    core::ScanOptions opts;
    opts.fast = true;
    const core::ScanReport rep = core::scanLibrary({dirPath}, opts);
    return rep.items.empty() ? core::Item{} : rep.items.front();
}

}  // namespace

class TestViewerWebtoonD10 final : public QObject {
    Q_OBJECT

private slots:
    void webtoon_lazy_loads_only_visible_and_neighbors_and_anchors_on_width_resize() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dir = QDir(tmp.path()).filePath(QStringLiteral("[Author] Long Webtoon Ch. 1"));
        QVERIFY(QDir().mkpath(dir));

        // Create 20 tall portrait pages (400x800) so only ~1 page fits per viewport
        for (int i = 1; i <= 20; ++i) {
            QImage img(400, 800, QImage::Format_RGB32);
            img.fill(QColor((i * 17) % 240, 80, (255 - i * 11) % 240));
            const QString path = QDir(dir).filePath(QStringLiteral("%1.png").arg(i, 2, 10, QLatin1Char('0')));
            QVERIFY(img.save(path, "PNG"));
        }

        const core::Item item = scanSingleDir(dir);
        QCOMPARE(item.pages.size(), std::size_t{20});

        ui::PageViewer pv(item, nullptr, 0);
        pv.resize(900, 760);
        pv.show();
        QApplication::processEvents();

        // Switch to Webtoon strip at page 0 -> lazily loads ONLY page 0 + nearby visible/neighbors, NOT distant pages!
        pv.setReaderMode(ui::ReaderMode::WebtoonStrip);
        QApplication::processEvents();

        const QSet<int> loadedAtStart = pv.webtoonLoadedPages();
        QVERIFY(loadedAtStart.contains(0));
        QVERIFY(loadedAtStart.contains(1));
        QVERIFY(!loadedAtStart.contains(10));
        QVERIFY(!loadedAtStart.contains(15));
        QVERIFY(!loadedAtStart.contains(19));
        QVERIFY2(loadedAtStart.size() <= 7,
                 qPrintable(QStringLiteral("Expected <=7 lazy loaded pages, got %1").arg(loadedAtStart.size())));
        QVERIFY(pv.webtoonDecodedCount() <= 7);

        // Jump to page 10 -> loads 9, 10, 11 and evicts early pages 0, 1!
        pv.go(10);
        QApplication::processEvents();
        QCOMPARE(pv.currentIndex(), 10);
        const QSet<int> loadedAt10 = pv.webtoonLoadedPages();
        QVERIFY(loadedAt10.contains(9));
        QVERIFY(loadedAt10.contains(10));
        QVERIFY(loadedAt10.contains(11));
        QVERIFY(!loadedAt10.contains(0));
        QVERIFY(!loadedAt10.contains(1));
        QVERIFY(!loadedAt10.contains(19));

        // Resize window width significantly narrower then wider -> reading position MUST NOT jump!
        pv.resize(620, 760);
        QApplication::processEvents();
        QCOMPARE(pv.currentIndex(), 10);

        pv.resize(1160, 760);
        QApplication::processEvents();
        QCOMPARE(pv.currentIndex(), 10);

        // Switch back to SinglePage -> stays at page 10
        pv.setReaderMode(ui::ReaderMode::SinglePage);
        QCOMPARE(pv.currentIndex(), 10);
        pv.close();
    }

    void reversible_auto_crop_white_and_black_margins_without_disk_changes_or_key_t() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dir = QDir(tmp.path()).filePath(QStringLiteral("[Author] Borders Ch. 1"));
        QVERIFY(QDir().mkpath(dir));

        const QString whitePath = QDir(dir).filePath(QStringLiteral("01.png"));
        const QString blackPath = QDir(dir).filePath(QStringLiteral("02.png"));
        saveBorderedPng(whitePath, 400, 500, 60, QColor(255, 255, 255), QColor(50, 120, 200));
        saveBorderedPng(blackPath, 400, 500, 60, QColor(0, 0, 0), QColor(180, 140, 50));

        const QByteArray whiteBytesBefore = readAllBytes(whitePath);
        const QByteArray blackBytesBefore = readAllBytes(blackPath);
        QVERIFY(!whiteBytesBefore.isEmpty());
        QVERIFY(!blackBytesBefore.isEmpty());

        // Unit verification of computeBorderCropRect on both white and black margins
        const QImage wImg(whitePath);
        const QImage bImg(blackPath);
        const QRect wRect = ui::computeBorderCropRect(wImg);
        const QRect bRect = ui::computeBorderCropRect(bImg);
        QVERIFY(wRect.width() >= 278 && wRect.width() <= 292);
        QVERIFY(wRect.height() >= 378 && wRect.height() <= 392);
        QVERIFY(bRect.width() >= 278 && bRect.width() <= 292);
        QVERIFY(bRect.height() >= 378 && bRect.height() <= 392);

        const core::Item item = scanSingleDir(dir);
        QCOMPARE(item.pages.size(), std::size_t{2});

        ui::PageViewer pv(item, nullptr, 0);
        pv.show();

        // Auto-crop is OFF by default; full 400x500 displayed
        QVERIFY(!pv.isAutoCropEnabled());
        QCOMPARE(pv.displayedImage().size(), QSize(400, 500));

        // Key T MUST NOT toggle auto-crop (reserved strictly for J03 translation!)
        QKeyEvent keyT(QEvent::KeyPress, Qt::Key_T, Qt::NoModifier, QStringLiteral("t"));
        QApplication::sendEvent(&pv, &keyT);
        QVERIFY(!pv.isAutoCropEnabled());
        QCOMPARE(pv.displayedImage().size(), QSize(400, 500));

        // Enable auto-crop via View menu action -> trims white borders on page 0
        QVERIFY(pv.autoCropAction() != nullptr);
        pv.autoCropAction()->trigger();
        QVERIFY(pv.isAutoCropEnabled());
        QVERIFY(pv.displayedImage().width() < 310);
        QVERIFY(pv.displayedImage().height() < 410);

        // Step to page 1 (black borders) -> trims black borders too
        pv.go(1);
        QVERIFY(pv.displayedImage().width() < 310);
        QVERIFY(pv.displayedImage().height() < 410);

        // Disable auto-crop via View menu action -> completely reversible, restores full 400x500!
        pv.autoCropAction()->trigger();
        QVERIFY(!pv.isAutoCropEnabled());
        QCOMPARE(pv.displayedImage().size(), QSize(400, 500));
        pv.go(0);
        QCOMPARE(pv.displayedImage().size(), QSize(400, 500));

        pv.close();

        // Original files on disk remain 100% untouched byte-for-byte!
        QCOMPARE(readAllBytes(whitePath), whiteBytesBefore);
        QCOMPARE(readAllBytes(blackPath), blackBytesBefore);
    }
};

QTEST_MAIN(TestViewerWebtoonD10)
#include "test_viewer_webtoon_d10.moc"
