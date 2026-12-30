#include "core/image_analysis.hpp"
#include "core/scanner.hpp"
#include "core/win_paths.hpp"
#include "ui/reader_session.hpp"
#include "ui/style.hpp"
#include "ui/viewer.hpp"

#include <QApplication>
#include <QBuffer>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QImageReader>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest/QtTest>

#include <zlib.h>

using namespace mma::core;
using namespace mma::ui;

namespace {

QByteArray encodeImage(const QColor& color, int w, int h, const char* fmt) {
    QImage img(w, h, QImage::Format_RGB32);
    img.fill(color);
    QByteArray out;
    QBuffer buf(&out);
    if (!buf.open(QIODevice::WriteOnly) || !img.save(&buf, fmt)) {
        qFatal("Failed to encode test image");
    }
    return out;
}

// Minimal valid 2x2 GIF89a image (Qt ships GIF reader, not GIF writer!)
QByteArray makeMinimalGif() {
    static const unsigned char kGif[] = {
        0x47, 0x49, 0x46, 0x38, 0x39, 0x61,  // GIF89a
        0x02, 0x00, 0x02, 0x00,              // 2x2
        0x80, 0x00, 0x00,                    // GCT 2 colors
        0xE0, 0x20, 0x40,                    // color 0
        0x20, 0x80, 0xE0,                    // color 1
        0x2C, 0x00, 0x00, 0x00, 0x00,        // image descriptor
        0x02, 0x00, 0x02, 0x00, 0x00,        // 2x2
        0x02,                                // LZW min code size
        0x02, 0x4C, 0x01, 0x00,              // compressed data + terminator
        0x3B                                 // trailer
    };
    return QByteArray(reinterpret_cast<const char*>(kGif), sizeof(kGif));
}

// Insert an EXIF APP1 segment with Orientation = 6 (90 deg CW) into a baseline JPEG!
QByteArray injectExifOrientation6(const QByteArray& jpeg) {
    if (jpeg.size() < 2 || static_cast<unsigned char>(jpeg[0]) != 0xFF ||
        static_cast<unsigned char>(jpeg[1]) != 0xD8) {
        qFatal("Not a JPEG");
    }
    // Little-endian TIFF header + 1 IFD0 entry: tag 0x0112 (Orientation), type SHORT(3), count 1, value 6
    static const unsigned char kExifPayload[] = {
        'E', 'x', 'i', 'f', 0x00, 0x00,
        'I', 'I', 0x2A, 0x00, 0x08, 0x00, 0x00, 0x00,  // TIFF LE header, IFD0 at offset 8
        0x01, 0x00,                                     // 1 entry
        0x12, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00,  // Orientation = 6
        0x00, 0x00, 0x00, 0x00                          // next IFD = 0
    };
    const quint16 segLen = static_cast<quint16>(sizeof(kExifPayload) + 2);
    QByteArray out;
    out.append(jpeg.left(2));
    out.append(static_cast<char>(0xFF));
    out.append(static_cast<char>(0xE1));
    out.append(static_cast<char>((segLen >> 8) & 0xFF));
    out.append(static_cast<char>(segLen & 0xFF));
    out.append(reinterpret_cast<const char*>(kExifPayload), sizeof(kExifPayload));
    out.append(jpeg.mid(2));
    return out;
}

// Tiny valid PNG header claiming 20,000 x 20,000 pixels (400 MP > 90 MP decompression-bomb limit!)
QByteArray makeOversizedPngHeader(quint32 w, quint32 h) {
    QByteArray out;
    static const unsigned char kSig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    out.append(reinterpret_cast<const char*>(kSig), 8);

    auto appendBe32 = [&](QByteArray& dst, quint32 v) {
        dst.append(static_cast<char>((v >> 24) & 0xFF));
        dst.append(static_cast<char>((v >> 16) & 0xFF));
        dst.append(static_cast<char>((v >> 8) & 0xFF));
        dst.append(static_cast<char>(v & 0xFF));
    };

    QByteArray ihdr("IHDR", 4);
    appendBe32(ihdr, w);
    appendBe32(ihdr, h);
    ihdr.append(static_cast<char>(8));  // bit depth
    ihdr.append(static_cast<char>(2));  // truecolor RGB
    ihdr.append(static_cast<char>(0));  // deflate
    ihdr.append(static_cast<char>(0));  // filter
    ihdr.append(static_cast<char>(0));  // non-interlaced
    const quint32 ihdrCrc = static_cast<quint32>(
        crc32(0L, reinterpret_cast<const Bytef*>(ihdr.constData()), static_cast<uInt>(ihdr.size())));
    appendBe32(out, 13);
    out.append(ihdr);
    appendBe32(out, ihdrCrc);

    // Empty IDAT chunk before IEND so libpng reads IHDR cleanly and reports QSize(w, h)
    const QByteArray idat("IDAT\x78\x9c\x03\x00\x00\x00\x00\x01", 12);
    const quint32 idatCrc = static_cast<quint32>(
        crc32(0L, reinterpret_cast<const Bytef*>(idat.constData()), static_cast<uInt>(idat.size())));
    appendBe32(out, 8);
    out.append(idat);
    appendBe32(out, idatCrc);

    const QByteArray iend("IEND", 4);
    const quint32 iendCrc = static_cast<quint32>(
        crc32(0L, reinterpret_cast<const Bytef*>(iend.constData()), 4));
    appendBe32(out, 0);
    out.append(iend);
    appendBe32(out, iendCrc);
    return out;
}

void writeBytes(const QString& path, const QByteArray& data) {
    QDir().mkpath(winParentPath(path));
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) qFatal("write failed");
    f.write(data);
}

void appendU16(QByteArray& out, quint16 v) {
    out.append(static_cast<char>(v & 0xFF));
    out.append(static_cast<char>((v >> 8) & 0xFF));
}

void appendU32(QByteArray& out, quint32 v) {
    out.append(static_cast<char>(v & 0xFF));
    out.append(static_cast<char>((v >> 8) & 0xFF));
    out.append(static_cast<char>((v >> 16) & 0xFF));
    out.append(static_cast<char>((v >> 24) & 0xFF));
}

void writeStoredZip(const QString& zipPath, const std::vector<QPair<QByteArray, QByteArray>>& entries) {
    QByteArray archive;
    QByteArray central;
    for (const auto& [name, data] : entries) {
        const quint32 localOff = static_cast<quint32>(archive.size());
        const quint32 entryCrc = static_cast<quint32>(
            crc32(0L, reinterpret_cast<const Bytef*>(data.constData()), static_cast<uInt>(data.size())));
        const quint16 nameLen = static_cast<quint16>(name.size());
        const quint32 sz = static_cast<quint32>(data.size());

        appendU32(archive, 0x04034B50U);
        appendU16(archive, 20);
        appendU16(archive, 0x0800U);
        appendU16(archive, 0);
        appendU16(archive, 0);
        appendU16(archive, 0);
        appendU32(archive, entryCrc);
        appendU32(archive, sz);
        appendU32(archive, sz);
        appendU16(archive, nameLen);
        appendU16(archive, 0);
        archive.append(name);
        archive.append(data);

        appendU32(central, 0x02014B50U);
        appendU16(central, 20);
        appendU16(central, 20);
        appendU16(central, 0x0800U);
        appendU16(central, 0);
        appendU16(central, 0);
        appendU16(central, 0);
        appendU32(central, entryCrc);
        appendU32(central, sz);
        appendU32(central, sz);
        appendU16(central, nameLen);
        appendU16(central, 0);
        appendU16(central, 0);
        appendU16(central, 0);
        appendU16(central, 0);
        appendU32(central, 0);
        appendU32(central, localOff);
        central.append(name);
    }
    const quint32 cdOff = static_cast<quint32>(archive.size());
    const quint32 cdSz = static_cast<quint32>(central.size());
    archive.append(central);

    appendU32(archive, 0x06054B50U);
    appendU16(archive, 0);
    appendU16(archive, 0);
    appendU16(archive, static_cast<quint16>(entries.size()));
    appendU16(archive, static_cast<quint16>(entries.size()));
    appendU32(archive, cdSz);
    appendU32(archive, cdOff);
    appendU16(archive, 0);
    writeBytes(zipPath, archive);
}

}  // namespace

class ViewerD05Test : public QObject {
    Q_OBJECT

private slots:
    void loads_all_five_formats_exif_orientation_size_limit_and_corrupt_safely() {
        // Verify Qt 6.8.3 + qtimageformats supports JPEG, PNG, GIF, WebP, BMP
        const auto fmts = QImageReader::supportedImageFormats();
        for (const char* req : {"jpeg", "png", "gif", "webp", "bmp"}) {
            QVERIFY2(fmts.contains(QByteArray(req)), req);
        }

        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));

        const QByteArray jpgBytes = encodeImage(QColor("#cc3333"), 120, 180, "JPEG");
        const QByteArray pngBytes = encodeImage(QColor("#33cc33"), 120, 180, "PNG");
        const QByteArray gifBytes = makeMinimalGif();
        const QByteArray webpBytes = encodeImage(QColor("#3366cc"), 120, 180, "WEBP");
        const QByteArray bmpBytes = encodeImage(QColor("#cc9933"), 120, 180, "BMP");
        // EXIF Orientation=6 JPEG: stored 160x100 -> auto-transformed to 100x160!
        const QByteArray exifRotatedJpg = injectExifOrientation6(encodeImage(QColor("#9933cc"), 160, 100, "JPEG"));
        const QByteArray bombPng = makeOversizedPngHeader(20000, 20000);
        const QByteArray corruptPng("NOT_A_VALID_PNG_STREAM");

        // Folder with all 5 formats + EXIF + bomb + corrupt
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] Formats Folder/01.jpg")), jpgBytes);
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] Formats Folder/02.png")), pngBytes);
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] Formats Folder/03.gif")), gifBytes);
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] Formats Folder/04.webp")), webpBytes);
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] Formats Folder/05.bmp")), bmpBytes);
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] Formats Folder/06_exif.jpg")), exifRotatedJpg);
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] Formats Folder/07_bomb.png")), bombPng);
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] Formats Folder/08_corrupt.png")), corruptPng);

        // CBZ archive with all 5 formats
        writeStoredZip(QDir(lib).filePath(QStringLiteral("[Aki] Formats Archive.cbz")),
                       {{"01.jpg", jpgBytes},
                        {"02.png", pngBytes},
                        {"03.gif", gifBytes},
                        {"04.webp", webpBytes},
                        {"05.bmp", bmpBytes}});

        const auto items = scanLibrary({lib}).items;
        QCOMPARE(items.size(), std::size_t{2});

        const Item* folderItem = nullptr;
        const Item* archiveItem = nullptr;
        for (const Item& it : items) {
            if (it.isArchive) archiveItem = &it;
            else folderItem = &it;
        }
        QVERIFY(folderItem != nullptr && archiveItem != nullptr);

        // Test folder decoding through PageViewer
        PageViewer pv(*folderItem);
        pv.show();
        QVERIFY(QTest::qWaitForWindowExposed(&pv));

        for (int i = 0; i < 5; ++i) {
            pv.go(i);
            QVERIFY2(pv.lastPageLoadedOk(), qPrintable(QStringLiteral("Format %1 failed: %2").arg(i).arg(pv.lastErrorText())));
            QVERIFY(!pv.displayedImage().isNull());
        }

        // Page 5 (06_exif.jpg): EXIF Orientation=6 rotates 160x100 -> 100x160!
        pv.go(5);
        QVERIFY(pv.lastPageLoadedOk());
        QCOMPARE(pv.displayedOriginalSize(), QSize(100, 160));
        QCOMPARE(pv.displayedImage().size(), QSize(100, 160));

        // Page 6 (07_bomb.bmp): rejected cleanly by 90 MP decompression-bomb guard
        pv.go(6);
        QVERIFY(!pv.lastPageLoadedOk());
        QVERIFY(pv.lastErrorText().contains(QStringLiteral("предел")));

        // Page 7 (08_corrupt.png): clean error without crashing
        pv.go(7);
        QVERIFY(!pv.lastPageLoadedOk());
        QVERIFY(!pv.lastErrorText().isEmpty());
        pv.close();

        // Test all 5 formats inside CBZ archive too
        PageViewer pvArc(*archiveItem);
        for (int i = 0; i < 5; ++i) {
            pvArc.go(i);
            QVERIFY2(pvArc.lastPageLoadedOk(), qPrintable(pvArc.lastErrorText()));
        }
        pvArc.close();
    }

    void single_zip_open_bounded_cache_prefetch_file_replace_and_stale_frame_guard() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));

        const QByteArray p1 = encodeImage(QColor("#ee2222"), 300, 400, "PNG");
        const QByteArray p2 = encodeImage(QColor("#22ee22"), 300, 400, "PNG");
        const QByteArray p3 = encodeImage(QColor("#2222ee"), 300, 400, "PNG");
        const QByteArray p4 = encodeImage(QColor("#eeee22"), 300, 400, "PNG");

        writeStoredZip(QDir(lib).filePath(QStringLiteral("[Aki] MultiPage.cbz")),
                       {{"01.png", p1}, {"02.png", p2}, {"03.png", p3}, {"04.png", p4}});

        const QString folderPath = QDir(lib).filePath(QStringLiteral("[Aki] Mutable Folder"));
        const QString f01 = normalizeWinPath(QDir(folderPath).filePath(QStringLiteral("01.png")));
        writeBytes(f01, encodeImage(QColor("#ff0000"), 120, 120, "PNG"));
        writeBytes(QDir(folderPath).filePath(QStringLiteral("02.png")), encodeImage(QColor("#00ff00"), 120, 120, "PNG"));

        const auto items = scanLibrary({lib}).items;
        QCOMPARE(items.size(), std::size_t{2});
        const Item* arcItem = items[0].isArchive ? &items[0] : &items[1];
        const Item* dirItem = items[0].isArchive ? &items[1] : &items[0];

        // 1. Single open ZipReader across 0 -> 1 -> 2 -> 1 -> 0 navigation + background neighbor prefetch!
        {
            PageViewer pv(*arcItem);
            pv.show();
            QVERIFY(QTest::qWaitForWindowExposed(&pv));
            QVERIFY(pv.session()->waitForIdle(5000));

            // Prefetch loaded neighbors 1 & 2 in the background!
            QVERIFY(pv.session()->prefetchCompletedCount() >= 2);

            pv.go(1);
            pv.go(2);
            pv.go(1);
            pv.go(0);
            QVERIFY(pv.session()->waitForIdle(5000));

            // CRITICAL D05 GUARANTEE: Archive opened EXACTLY ONCE during the entire reading session!
            QCOMPARE(pv.session()->archiveOpenCount(), 1);
            QVERIFY(pv.session()->cacheHitCount() >= 4);

            // Stale frame guard: delivering an outdated generation frame after resize/navigation is IGNORED!
            const quint64 oldGen = pv.renderGeneration() - 1;
            LoadedPageFrame stale;
            stale.pageIndex = 0;
            stale.generation = oldGen;
            stale.ok = true;
            stale.image = QImage(32, 32, QImage::Format_RGB32);
            stale.image.fill(Qt::black);
            QVERIFY(!pv.deliverFrame(stale));
            QVERIFY(pv.staleFramesIgnored() >= 1);
            QCOMPARE(pv.displayedImage().size(), QSize(300, 400));  // Old frame was NOT painted!

            // Resize bumps generation so stale pre-resize frame is rejected too
            const quint64 genBeforeResize = pv.renderGeneration();
            pv.resize(1100, 900);
            QCoreApplication::processEvents();
            QVERIFY(pv.renderGeneration() > genBeforeResize);
            stale.generation = genBeforeResize;
            QVERIFY(!pv.deliverFrame(stale));

            // Close rejects any subsequent frame delivery
            const quint64 genBeforeClose = pv.renderGeneration();
            pv.close();
            stale.generation = genBeforeClose;
            QVERIFY(!pv.deliverFrame(stale));
        }

        // 2. Bounded memory LRU cache strictly respects maxCacheBytes!
        {
            // Each 300x400 RGB32 image is ~480 KB; cap cache at 600 KB -> at most 1 image fits!
            ReaderSession bounded(*arcItem, /*maxCacheBytes=*/600 * 1024, /*maxEntries=*/16);
            QVERIFY(bounded.loadPageSync(0, 1200, 1).ok);
            QVERIFY(bounded.loadPageSync(1, 1200, 2).ok);
            QVERIFY(bounded.loadPageSync(2, 1200, 3).ok);
            QVERIFY(bounded.cacheBytes() <= bounded.maxCacheBytes());
            QCOMPARE(bounded.cacheEntryCount(), 1);
            QCOMPARE(bounded.archiveOpenCount(), 1);
            bounded.shutdown();
        }

        // 3. Replacing a file on disk invalidates cache and renders NEW pixels (not stale cached red!)
        {
            PageViewer pv(*dirItem);
            QVERIFY(pv.lastPageLoadedOk());
            QCOMPARE(QColor(pv.displayedImage().pixel(10, 10)), QColor("#ff0000"));

            // Replace 01.png on disk with a blue 128x128 image (different size & mtime)
            QThread::msleep(30);
            writeBytes(f01, encodeImage(QColor("#0000ff"), 128, 128, "PNG"));
            pv.reloadCurrentPage();
            QVERIFY(pv.lastPageLoadedOk());
            QCOMPARE(pv.displayedOriginalSize(), QSize(128, 128));
            QCOMPARE(QColor(pv.displayedImage().pixel(10, 10)), QColor("#0000ff"));
            pv.close();
        }

        // 4. SeamViewer renders last page of chapter 1 alongside first page of chapter 2
        {
            SeamViewer sv(*arcItem, *dirItem);
            sv.show();
            QVERIFY(QTest::qWaitForWindowExposed(&sv));
            QVERIFY(sv.leftImageLoaded());
            QVERIFY(sv.rightImageLoaded());
            QVERIFY(!sv.leftCanvas()->pixmap().isNull());
            QVERIFY(!sv.rightCanvas()->pixmap().isNull());
            sv.close();
        }
    }
};

QTEST_MAIN(ViewerD05Test)
#include "test_viewer_d05.moc"
