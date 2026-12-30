#include "core/region.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/vision.hpp"
#include "ui/viewer.hpp"

#include <QDir>
#include <QTemporaryDir>
#include <QtTest>

using namespace mma::core;

class RegionJ03 : public QObject {
    Q_OBJECT
private slots:
    void mapThroughScaleMarginCropAndScroll() {
        const QRect page(40, 50, 100, 200);
        const QRect crop(10, 20, 50, 100);
        const QSize decoded(100, 160), original(400, 640);
        const QRect selection(60, 90, 20, 60);
        QCOMPARE(mapRegion(selection, page, crop, decoded, original), QRect(80, 160, 40, 120));
        QCOMPARE(mapRegion(page, page, crop, decoded, original), QRect(40, 80, 200, 400));
        QCOMPARE(mapRegion(selection.translated(-20, -100), page.translated(-20, -100), crop, decoded, original),
                 QRect(80, 160, 40, 120));
        QVERIFY(mapRegion(QRect(39, 80, 20, 40), page, crop, decoded, original).isEmpty());
        QVERIFY(mapRegion(QRect(100, 240, 20, 40), page, crop, decoded, original).isEmpty());
        QVERIFY(mapRegion(selection, {}, crop, decoded, original).isEmpty());
        QVERIFY(mapRegion({}, page, crop, decoded, original).isEmpty());
    }

    void sendOnlySelectedPixelsAndInvalidateEachCacheAxis() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = normalizeWinPath(temp.filePath("Библиотека"));
        QVERIFY(QDir().mkpath(root));
        const auto path = winJoinPath(root, "1.png");
        const auto db = temp.filePath("profile/index.db");
        const QRect region(10, 20, 64, 48);
        QImage input(128, 192, QImage::Format_RGB32);
        input.fill(Qt::red);
        for (int y = region.top(); y <= region.bottom(); ++y)
            for (int x = region.left(); x <= region.right(); ++x)
                input.setPixelColor(x, y, Qt::blue);
        QVERIFY(input.save(path));
        input.fill(Qt::green);
        QVERIFY(input.save(winJoinPath(root, "2.png")));
        const auto scan = scanLibrary({root});
        QCOMPARE(scan.items.size(), std::size_t{1});
        auto book = scan.items.front();
        {
            Store profile(db);
            mma::ui::PageViewer viewer(book, &profile, 0);
            viewer.show();
            QTest::keyClick(&viewer, Qt::Key_T);
            QCOMPARE(viewer.canvasLabel()->cursor().shape(), Qt::CrossCursor);
            QTest::keyClick(&viewer, Qt::Key_Escape);
            QVERIFY(viewer.isVisible());
            QVERIFY(viewer.canvasLabel()->cursor().shape() != Qt::CrossCursor);
        }
        QImage received;
        int calls = 0;
        const VisionAsk ask = [&](const QImage& part, const QString&, const VisionCheck&) {
            ++calls;
            received = part;
            return QStringLiteral("{\"original\":\"雨\",\"russian\":\"Дождь\"}");
        };
        {
            Store store(db);
            store.saveScan(scan);
            const auto first = translateRegion(store, book, 0, region, "ja", "m1", ask);
            QVERIFY(!first.cached);
            QCOMPARE(first.original, QStringLiteral("雨"));
            QCOMPARE(first.russian, QStringLiteral("Дождь"));
            QCOMPARE(calls, 1);
            QCOMPARE(received.size(), region.size());
            QCOMPARE(received.pixelColor(0, 0), QColor(Qt::blue));
            QCOMPARE(received.pixelColor(63, 47), QColor(Qt::blue));
            QCOMPARE(hashFile(path), book.pages.front().digest);
        }
        Store store(db);
        const auto repeat = translateRegion(store, book, 0, region, "ja", "m1", ask);
        QVERIFY(repeat.cached);
        QCOMPARE(repeat.russian, QStringLiteral("Дождь"));
        QCOMPARE(calls, 1);
        QVERIFY(!translateRegion(store, book, 0, region, "en", "m1", ask).cached);
        QVERIFY(!translateRegion(store, book, 0, region, "ja", "m2", ask).cached);
        QVERIFY(!translateRegion(store, book, 0, region.translated(1, 0), "ja", "m1", ask).cached);
        QVERIFY(!translateRegion(store, book, 1, region, "ja", "m1", ask).cached);
        QCOMPARE(calls, 5);
        QCOMPARE(received.pixelColor(0, 0), QColor(Qt::green));
        input.fill(Qt::yellow);
        QVERIFY(input.save(path));
        // Keep the stale scanner snapshot; live bytes must still invalidate the entry.
        const auto newHash = hashFile(path);
        QVERIFY(newHash != book.pages.front().digest);
        QVERIFY(!translateRegion(store, book, 0, region, "ja", "m1", ask).cached);
        QCOMPARE(calls, 6);
        QCOMPARE(received.pixelColor(0, 0), QColor(Qt::yellow));
        QVERIFY_THROWS_EXCEPTION(mma::diag::CancelledError,
            translateRegion(store, book, 0, region, "ja", "cancel", ask, [] { throw mma::diag::CancelledError(); }));
        QCOMPARE(calls, 6);
        QVERIFY(!translateRegion(store, book, 0, region, "ja", "cancel", ask).cached);
        QCOMPARE(calls, 7);
        QCOMPARE(hashFile(path), newHash);
    }
};

QTEST_MAIN(RegionJ03)
#include "test_region_j03.moc"
