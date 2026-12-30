#include "core/image_analysis.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"

#include <QBuffer>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <zlib.h>

using namespace mma::core;

namespace {

QByteArray makePng(int w, int h, bool color, bool sepia = false) {
    QImage img(w, h, QImage::Format_RGB32);
    for (int y = 0; y < h; ++y) {
        QRgb* line = reinterpret_cast<QRgb*>(img.scanLine(y));
        for (int x = 0; x < w; ++x) {
            if (color) {
                const int r = (x < w / 2) ? 230 : 40;
                const int g = (y < h / 2) ? 60 : 210;
                const int b = ((x + y) % 3 == 0) ? 240 : 45;
                line[x] = qRgb(r, g, b);
            } else if (sepia) {
                // Slightly yellowed aged paper scan (uniform low-saturation warm tint)
                const int v = ((x / 16 + y / 16) % 2 == 0) ? 236 : 42;
                line[x] = qRgb(v, std::max(0, v - 6), std::max(0, v - 14));
            } else {
                const int v = ((x / 16 + y / 16) % 2 == 0) ? 240 : 30;
                line[x] = qRgb(v, v, v);
            }
        }
    }
    QByteArray out;
    QBuffer buf(&out);
    if (!buf.open(QIODevice::WriteOnly)) qFatal("buffer open failed");
    if (!img.save(&buf, "PNG")) qFatal("PNG save failed");
    return out;
}

void writeBytes(const QString& path, const QByteArray& bytes) {
    if (!QDir().mkpath(winParentPath(path))) qFatal("mkpath failed");
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) qFatal("open failed");
    f.write(bytes);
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

class ImageAnalysisTest : public QObject {
    Q_OBJECT

private slots:
    void classifies_bw_color_mixed_and_insufficient_data_with_internal_sampling() {
        // Verify internal index sampling rule (<=4 -> all, >=6 -> 4 interior skipping cover & back)
        QCOMPARE(selectInternalSampleIndices(0), (std::vector<int>{}));
        QCOMPARE(selectInternalSampleIndices(3), (std::vector<int>{0, 1, 2}));
        QCOMPARE(selectInternalSampleIndices(6), (std::vector<int>{1, 2, 3, 4}));
        const auto s10 = selectInternalSampleIndices(10);
        QCOMPARE(s10.size(), std::size_t{4});
        QVERIFY(s10.front() >= 1 && s10.back() <= 8);

        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));

        const QByteArray bwHd = makePng(1200, 1700, false);
        const QByteArray sepiaHd = makePng(1200, 1700, false, true);
        const QByteArray colorHd = makePng(1280, 1800, true);
        const QByteArray colorLow = makePng(420, 600, true);

        // 1. B&W manga with FULL COLOR front cover and back cover (6 pages -> skips covers!)
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] BW Manga/cover.png")), colorHd);
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] BW Manga/01.png")), bwHd);
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] BW Manga/02.png")), sepiaHd);
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] BW Manga/03.png")), bwHd);
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] BW Manga/04.png")), bwHd);
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] BW Manga/back_cover.png")), colorHd);

        // 2. Full Color CBZ archive (low resolution -> flags low quality + accurate pixel dimensions!)
        writeStoredZip(QDir(lib).filePath(QStringLiteral("[Aki] Color LowRes.cbz")),
                       {{"01.png", colorLow}, {"02.png", colorLow}, {"03.png", colorLow}});

        // 3. Mixed manga (color insert + B&W interior pages)
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] Mixed Manga/01.png")), colorHd);
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] Mixed Manga/02.png")), bwHd);
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] Mixed Manga/03.png")), bwHd);

        // 4. Corrupted images -> InsufficientData ("Недостаточно данных")
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] Broken Scan/01.png")), QByteArray("not a png at all"));
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] Broken Scan/02.png")), QByteArray("still broken"));

        const auto items = scanLibrary({lib}).items;
        QCOMPARE(items.size(), std::size_t{4});

        QMap<QString, ScanQualityReport> byTitle;
        for (const Item& it : items) {
            byTitle.insert(it.title, analyzeItemScanQuality(it));
        }

        // Verify B&W (color covers ignored!)
        const ScanQualityReport bwRep = byTitle.value(QStringLiteral("BW Manga"));
        QCOMPARE(bwRep.colorMode, ColorMode::Monochrome);
        QCOMPARE(bwRep.colorLabel(), QStringLiteral("Ч/б"));
        QCOMPARE(bwRep.sampledCount, 4);
        QCOMPARE(bwRep.readableCount, 4);
        QCOMPARE(bwRep.medianWidth, 1200);
        QCOMPARE(bwRep.medianHeight, 1700);
        QVERIFY(!bwRep.lowQuality);
        QVERIFY(bwRep.qualityScore >= 80);

        // Verify Full Color CBZ + low-resolution detection
        const ScanQualityReport colorRep = byTitle.value(QStringLiteral("Color LowRes"));
        QCOMPARE(colorRep.colorMode, ColorMode::Color);
        QCOMPARE(colorRep.colorLabel(), QStringLiteral("Цветная"));
        QCOMPARE(colorRep.sampledCount, 3);
        QCOMPARE(colorRep.medianWidth, 420);
        QCOMPARE(colorRep.medianHeight, 600);
        QVERIFY(colorRep.lowQuality);
        QVERIFY(!colorRep.lowQualityReasons.isEmpty());
        QVERIFY(colorRep.qualityScore < 40);

        // Verify Mixed ("Смешанная")
        const ScanQualityReport mixRep = byTitle.value(QStringLiteral("Mixed Manga"));
        QCOMPARE(mixRep.colorMode, ColorMode::Mixed);
        QCOMPARE(mixRep.colorLabel(), QStringLiteral("Смешанная"));
        QCOMPARE(mixRep.colorPageCount, 1);
        QCOMPARE(mixRep.bwPageCount, 2);

        // Verify Insufficient Data ("Недостаточно данных")
        const ScanQualityReport brokenRep = byTitle.value(QStringLiteral("Broken Scan"));
        QCOMPARE(brokenRep.colorMode, ColorMode::InsufficientData);
        QCOMPARE(brokenRep.colorLabel(), QStringLiteral("Недостаточно данных"));
        QCOMPARE(brokenRep.readableCount, 0);
        QCOMPARE(brokenRep.failedCount, 2);
        QCOMPARE(brokenRep.qualityScore, 0);
    }

    void protects_manual_tags_and_other_work_meta_fields() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dbPath = QDir(tmp.path()).filePath(QStringLiteral("profile.db"));

        ScanQualityReport colorLow;
        colorLow.colorMode = ColorMode::Color;
        colorLow.lowQuality = true;

        // Case 1: User manually tagged work as "ч/б, favorite, high quality"
        // Auto-detected "full color" & "low quality" MUST NOT overwrite or conflict with manual tags!
        const QStringList protected1 =
            mergeScanTagsPreservingManual(QStringLiteral("ч/б, favorite, high quality"), colorLow);
        QVERIFY(protected1.contains(QStringLiteral("ч/б")));
        QVERIFY(protected1.contains(QStringLiteral("favorite")));
        QVERIFY(protected1.contains(QStringLiteral("high quality")));
        QVERIFY(!protected1.contains(QStringLiteral("full color")));
        QVERIFY(!protected1.contains(QStringLiteral("low quality")));

        // Case 2: User only has non-color manual tags ("romance, slice of life") ->
        // manual tags stay intact AND non-conflicting detected tags are appended safely.
        Store store(dbPath);
        WorkMetaPatch initial;
        initial.titleJp = QStringLiteral("テスト作品");
        initial.note = QStringLiteral("Личная заметка");
        initial.tags = QStringLiteral("romance, slice of life");
        store.saveWorkMeta(QStringLiteral("uid-1"), initial);

        const QStringList merged = applyScanAnalysisTagsToStore(store, QStringLiteral("uid-1"), colorLow);
        QVERIFY(merged.contains(QStringLiteral("romance")));
        QVERIFY(merged.contains(QStringLiteral("slice of life")));
        QVERIFY(merged.contains(QStringLiteral("full color")));
        QVERIFY(merged.contains(QStringLiteral("low quality")));

        // Verify titleJp and note were NOT touched in SQLite
        const auto saved = store.getWorkMeta(QStringLiteral("uid-1"));
        QVERIFY(saved.has_value());
        QCOMPARE(saved->titleJp, QStringLiteral("テスト作品"));
        QCOMPARE(saved->note, QStringLiteral("Личная заметка"));
    }
};

QTEST_MAIN(ImageAnalysisTest)
#include "test_image_analysis.moc"
