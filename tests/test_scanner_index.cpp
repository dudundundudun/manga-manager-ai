#include "core/diagnostics.hpp"
#include "core/metadata.hpp"
#include "core/parser.hpp"
#include "core/scanner.hpp"
#include "core/zip_reader.hpp"
#include "reference_harness.hpp"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <zlib.h>

#include <algorithm>
#include <vector>

using namespace mma::core;

namespace {

struct TestZipSpec {
    QByteArray rawNameUtf8;
    QByteArray data;
    bool deflate = false;
    bool corruptCrc = false;
};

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

QByteArray rawDeflate(const QByteArray& src) {
    z_stream zs{};
    const int initRet = deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
    if (initRet != Z_OK) {
        qFatal("deflateInit2 failed");
    }
    zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(src.data()));
    zs.avail_in = static_cast<uInt>(src.size());
    QByteArray out(static_cast<qsizetype>(deflateBound(&zs, static_cast<uLong>(src.size())) + 64), Qt::Uninitialized);
    zs.next_out = reinterpret_cast<Bytef*>(out.data());
    zs.avail_out = static_cast<uInt>(out.size());
    const int ret = deflate(&zs, Z_FINISH);
    if (ret != Z_STREAM_END) {
        deflateEnd(&zs);
        qFatal("deflate Z_FINISH failed");
    }
    out.resize(static_cast<qsizetype>(zs.total_out));
    deflateEnd(&zs);
    return out;
}

void writeTestZip(const QString& zipPath, const std::vector<TestZipSpec>& specs) {
    QDir().mkpath(winParentPath(zipPath));
    QByteArray archive;
    QByteArray central;

    for (const TestZipSpec& spec : specs) {
        const quint32 localOff = static_cast<quint32>(archive.size());
        quint32 entryCrc = static_cast<quint32>(crc32(
            0L, reinterpret_cast<const Bytef*>(spec.data.constData()), static_cast<uInt>(spec.data.size())));
        if (spec.corruptCrc) {
            entryCrc ^= 0xDEADBEEFU;
        }
        const QByteArray payload = spec.deflate ? rawDeflate(spec.data) : spec.data;
        const quint16 method = spec.deflate ? 8U : 0U;
        const quint16 flags = 0x0800U;  // UTF-8 filename flag
        const quint16 nameLen = static_cast<quint16>(spec.rawNameUtf8.size());
        const quint32 compSz = static_cast<quint32>(payload.size());
        const quint32 uncompSz = static_cast<quint32>(spec.data.size());

        // Local file header
        appendU32(archive, 0x04034B50U);
        appendU16(archive, 20);
        appendU16(archive, flags);
        appendU16(archive, method);
        appendU16(archive, 0);
        appendU16(archive, 0);
        appendU32(archive, entryCrc);
        appendU32(archive, compSz);
        appendU32(archive, uncompSz);
        appendU16(archive, nameLen);
        appendU16(archive, 0);
        archive.append(spec.rawNameUtf8);
        archive.append(payload);

        // Central directory entry
        appendU32(central, 0x02014B50U);
        appendU16(central, 20);
        appendU16(central, 20);
        appendU16(central, flags);
        appendU16(central, method);
        appendU16(central, 0);
        appendU16(central, 0);
        appendU32(central, entryCrc);
        appendU32(central, compSz);
        appendU32(central, uncompSz);
        appendU16(central, nameLen);
        appendU16(central, 0);
        appendU16(central, 0);
        appendU16(central, 0);
        appendU16(central, 0);
        appendU32(central, 0);
        appendU32(central, localOff);
        central.append(spec.rawNameUtf8);
    }

    const quint32 cdOff = static_cast<quint32>(archive.size());
    const quint32 cdSz = static_cast<quint32>(central.size());
    archive.append(central);

    // EOCD
    appendU32(archive, 0x06054B50U);
    appendU16(archive, 0);
    appendU16(archive, 0);
    appendU16(archive, static_cast<quint16>(specs.size()));
    appendU16(archive, static_cast<quint16>(specs.size()));
    appendU32(archive, cdSz);
    appendU32(archive, cdOff);
    appendU16(archive, 0);

    QFile f(zipPath);
    QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Truncate), qPrintable(zipPath));
    QCOMPARE(f.write(archive), archive.size());
}

void writeBytes(const QString& path, const QByteArray& bytes) {
    QDir().mkpath(winParentPath(path));
    QFile f(path);
    QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Truncate), qPrintable(path));
    QCOMPARE(f.write(bytes), bytes.size());
}

}  // namespace

class ScannerIndexTest : public QObject {
    Q_OBJECT

private slots:
    void matches_python_reference_snapshot_scan_items() {
        // Recreate exact synthetic RU + JP + CBZ fixture tree from export_python_reference.py
        QString err;
        const QString snapPath = QDir(QString::fromUtf8(MMA_FIXTURES_DIR))
                                     .filePath(QStringLiteral("reference_snapshot.json"));
        const QJsonObject ref = mma::test::loadReferenceSnapshot(snapPath, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));

        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString root = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("library")));
        QDir().mkpath(root);

        struct FolderFixture {
            QString rel;
            QByteArray imgBytes;
            QStringList pages;
            QByteArray xml;
        };
        const std::vector<FolderFixture> folders = {
            {QStringLiteral("После дождя/Глава 1 [RU]"), QByteArrayLiteral("PNG_1"),
             {QStringLiteral("cover.png"), QStringLiteral("10.png"), QStringLiteral("2.png"), QStringLiteral("credits.png")},
             QByteArrayLiteral("<ComicInfo><Writer>Аки Мори</Writer><Translator>Команда Сова</Translator></ComicInfo>")},
            {QStringLiteral("После дождя/Глава 2 [RU]"), QByteArrayLiteral("PNG_2"),
             {QStringLiteral("01.png"), QStringLiteral("02.png")},
             QByteArrayLiteral("<ComicInfo><Writer>Аки Мори</Writer><Translator>Команда Сова</Translator></ComicInfo>")},
            {QStringLiteral("После дождя/Глава 2 [EN]"), QByteArrayLiteral("PNG_3"),
             {QStringLiteral("01.png"), QStringLiteral("02.png")},
             QByteArrayLiteral("<ComicInfo><Writer>Аки Мори</Writer><Translator>Moon Press</Translator></ComicInfo>")},
            {QStringLiteral("[真・聖堂☆本舗 (聖☆司)] 日本語の物語 前編 [JP]"), QByteArrayLiteral("PNG_4"),
             {QStringLiteral("表紙.png"), QStringLiteral("01.png"), QStringLiteral("あとがき.png")}, {}},
            {QStringLiteral("[真・聖堂☆本舗 (聖☆司)] 日本語の物語 後編 [JP]"), QByteArrayLiteral("PNG_5"),
             {QStringLiteral("01.png"), QStringLiteral("02.png")}, {}},
            {QStringLiteral("[TWILIGHT DUSK (Aya) Kakeochi Shoujo Netorare ~Soushuu Kanketsuhen~"), QByteArrayLiteral("PNG_6"),
             {QStringLiteral("01.png")}, {}},
        };
        for (const auto& f : folders) {
            const QString dir = QDir(root).filePath(f.rel);
            for (const QString& p : f.pages) {
                writeBytes(QDir(dir).filePath(p), f.imgBytes);
            }
            if (!f.xml.isEmpty()) {
                writeBytes(QDir(dir).filePath(QStringLiteral("ComicInfo.xml")), f.xml);
            }
        }

        // CBZ archive with identical image bytes (triggers "Внутри главы есть одинаковые страницы") + ComicInfo.xml
        const QString cbzPath = QDir(root).filePath(QStringLiteral("[Аки Мори] После дождя Глава 3 [RU].cbz"));
        writeTestZip(cbzPath, {
            {"cover.png", QByteArrayLiteral("PNG_CBZ"), false, false},
            {"01.png", QByteArrayLiteral("PNG_CBZ"), true, false},  // also test DEFLATE!
            {"ComicInfo.xml", QByteArrayLiteral("<ComicInfo><LanguageISO>RU</LanguageISO></ComicInfo>"), true, false},
        });

        ScanOptions opts;
        opts.fast = false;
        const ScanReport report = scanLibrary({root}, opts);
        QVERIFY2(report.errors.isEmpty(), qPrintable(report.errors.join(QStringLiteral("; "))));

        // Build actual JSON array matching reference_snapshot.json scan_items schema
        std::vector<Item> sortedItems = report.items;
        std::sort(sortedItems.begin(), sortedItems.end(), [&](const Item& a, const Item& b) {
            const QString ra = relativePathParts(a.path, root).join(QLatin1Char('/'));
            const QString rb = relativePathParts(b.path, root).join(QLatin1Char('/'));
            return compareCodePoints(ra, rb) < 0;
        });

        QJsonArray actualArr;
        for (const Item& it : sortedItems) {
            QJsonObject o;
            o.insert(QStringLiteral("rel_path"), relativePathParts(it.path, root).join(QLatin1Char('/')));
            o.insert(QStringLiteral("title"), it.title);
            o.insert(QStringLiteral("author"), it.author);
            o.insert(QStringLiteral("canonical_author_key"), canonicalAuthorKey(it.author));
            o.insert(QStringLiteral("number"), it.number);
            o.insert(QStringLiteral("volume"), it.volume);
            o.insert(QStringLiteral("lang"), it.lang);
            o.insert(QStringLiteral("marker"), it.marker);
            o.insert(QStringLiteral("translator"), it.translator);
            o.insert(QStringLiteral("is_archive"), it.isArchive);
            QJsonArray pagesArr;
            for (const Page& p : it.pages) {
                pagesArr.append(p.name);
            }
            o.insert(QStringLiteral("pages"), pagesArr);
            QJsonArray warnArr;
            for (const QString& w : it.warnings) warnArr.append(w);
            o.insert(QStringLiteral("warnings"), warnArr);
            QJsonArray confArr;
            for (const QString& c : it.conflicts) confArr.append(c);
            o.insert(QStringLiteral("conflicts"), confArr);
            actualArr.append(o);
        }

        const QJsonArray expectedArr = ref.value(QStringLiteral("scan_items")).toArray();
        QStringList diffs;
        mma::test::compareJsonValues(expectedArr, actualArr, QStringLiteral("scan_items"), diffs);
        QVERIFY2(diffs.isEmpty(), qPrintable(diffs.join(QStringLiteral("\n"))));
    }

    void zip_and_cbz_in_memory_without_disk_extraction_and_page_count_mismatch() {
        // Mirrors test_stage1.test_input_archives_and_mixed_build (scan + readPageBytes) + PageCount warning
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));
        QDir().mkpath(lib);

        // Folder chapter
        writeBytes(QDir(lib).filePath(QStringLiteral("[Mika] Ocean Ch. 1/cover.png")), QByteArrayLiteral("F_COVER"));
        writeBytes(QDir(lib).filePath(QStringLiteral("[Mika] Ocean Ch. 1/01.png")), QByteArrayLiteral("F_P1"));

        // CBZ with STORED + DEFLATED pages + ComicInfo.xml with PageCount mismatch (5 vs 3 actual)
        const QString cbz = QDir(lib).filePath(QStringLiteral("[Mika] Ocean Ch. 2.cbz"));
        writeTestZip(cbz, {
            {"02.png", QByteArrayLiteral("ZIP_P2_DEFLATED_CONTENT_000000"), true, false},
            {"cover.png", QByteArrayLiteral("ZIP_COVER_STORED"), false, false},
            {"credits.png", QByteArrayLiteral("ZIP_CREDITS"), true, false},
            {"ComicInfo.xml",
             QByteArrayLiteral("<ComicInfo><LanguageISO>RU</LanguageISO><PageCount>5</PageCount></ComicInfo>"),
             true, false},
        });

        // ZIP (not just .cbz) with UTF-8 Cyrillic/Japanese nested member names
        const QString zip = QDir(lib).filePath(QStringLiteral("[Mika] Ocean Ch. 3.zip"));
        writeTestZip(zip, {
            {"sub/10.jpg", QByteArrayLiteral("Z3_P10"), true, false},
            {"sub/2.jpg", QByteArrayLiteral("Z3_P2"), false, false},
            {"sub/обложка.png", QByteArrayLiteral("Z3_COVER"), true, false},
        });

        const QStringList beforeEntries = QDir(lib).entryList(QDir::AllEntries | QDir::NoDotAndDotDot);
        const ScanReport rep = scanLibrary({lib});
        const QStringList afterEntries = QDir(lib).entryList(QDir::AllEntries | QDir::NoDotAndDotDot);
        // Zero extraction / temporary files left in library folder!
        QCOMPARE(afterEntries, beforeEntries);
        QVERIFY(rep.errors.isEmpty());
        QCOMPARE(rep.items.size(), std::size_t{3});

        const Item* cbzItem = nullptr;
        const Item* zipItem = nullptr;
        for (const Item& it : rep.items) {
            if (it.path.endsWith(QStringLiteral(".cbz"))) cbzItem = &it;
            if (it.path.endsWith(QStringLiteral(".zip"))) zipItem = &it;
        }
        QVERIFY(cbzItem != nullptr && zipItem != nullptr);
        QVERIFY(cbzItem->isArchive);
        QCOMPARE(cbzItem->lang, QStringLiteral("RU"));
        QCOMPARE(cbzItem->pages.size(), std::size_t{3});
        QCOMPARE(cbzItem->pages[0].name, QStringLiteral("cover.png"));
        QCOMPARE(cbzItem->pages[1].name, QStringLiteral("02.png"));
        QCOMPARE(cbzItem->pages[2].name, QStringLiteral("credits.png"));
        QCOMPARE(cbzItem->pages[0].size, qint64{16});
        QCOMPARE(cbzItem->pages[1].size, qint64{30});
        // PageCount mismatch visible immediately after scan (before any build!)
        QVERIFY(cbzItem->warnings.contains(QStringLiteral("XML • 5 стр., на диске • 3")));

        // readPageBytes reads straight from archive without extracting
        QCOMPARE(readPageBytes(cbzItem->path, QStringLiteral("cover.png"), true),
                 QByteArrayLiteral("ZIP_COVER_STORED"));
        QCOMPARE(readPageBytes(cbzItem->path, QStringLiteral("02.png"), true),
                 QByteArrayLiteral("ZIP_P2_DEFLATED_CONTENT_000000"));

        // .zip nested ordering
        QCOMPARE(zipItem->pages.size(), std::size_t{3});
        QCOMPARE(zipItem->pages[0].name, QStringLiteral("sub/обложка.png"));
        QCOMPARE(zipItem->pages[1].name, QStringLiteral("sub/2.jpg"));
        QCOMPARE(zipItem->pages[2].name, QStringLiteral("sub/10.jpg"));
    }

    void dangerous_zip_names_and_corrupted_archives() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));
        QDir().mkpath(lib);

        // 1. Archive mixing dangerous Zip-Slip / hidden / __MACOSX / backslash names with 1 safe page
        const QString tricky = QDir(lib).filePath(QStringLiteral("Tricky.cbz"));
        writeTestZip(tricky, {
            {"../evil.png", QByteArrayLiteral("EVIL1"), false, false},
            {"/abs/evil.png", QByteArrayLiteral("EVIL2"), false, false},
            {"C:/drive/evil.png", QByteArrayLiteral("EVIL3"), false, false},
            {"win\\slash.png", QByteArrayLiteral("EVIL4"), false, false},
            {"__MACOSX/._01.png", QByteArrayLiteral("EVIL5"), false, false},
            {".hidden.png", QByteArrayLiteral("EVIL6"), false, false},
            {"sub/.dot/01.png", QByteArrayLiteral("EVIL7"), false, false},
            {"01.png", QByteArrayLiteral("SAFE_PAGE_BYTES"), true, false},
        });

        // 2. Archive containing ONLY dangerous names -> skipped cleanly
        const QString allBadNames = QDir(lib).filePath(QStringLiteral("OnlyUnsafe.cbz"));
        writeTestZip(allBadNames, {
            {"../escape.png", QByteArrayLiteral("NO"), false, false},
            {"__MACOSX/01.png", QByteArrayLiteral("NO"), false, false},
        });

        // 3. Corrupted non-ZIP garbage file with .cbz extension -> error reported, scan continues!
        writeBytes(QDir(lib).filePath(QStringLiteral("BrokenHeader.cbz")),
                   QByteArrayLiteral("NOT A ZIP ARCHIVE AT ALL"));

        // 4. Valid ZIP structure with corrupted CRC-32 -> caught during full scan!
        const QString badCrc = QDir(lib).filePath(QStringLiteral("BadCrc.cbz"));
        writeTestZip(badCrc, {
            {"01.png", QByteArrayLiteral("DATA_WITH_WRONG_CRC"), true, /*corruptCrc=*/true},
        });

        // 5. ZIP with >1 MiB ComicInfo.xml -> warning reported without crashing or OOM!
        QByteArray hugeXml("<ComicInfo><Summary>");
        hugeXml.append(QByteArray(kXmlLimitBytes + 128, 'X'));
        hugeXml.append("</Summary></ComicInfo>");
        const QString bigXmlCbz = QDir(lib).filePath(QStringLiteral("HugeXml.cbz"));
        writeTestZip(bigXmlCbz, {
            {"01.png", QByteArrayLiteral("PAGE_OK"), false, false},
            {"ComicInfo.xml", hugeXml, true, false},
        });

        const ScanReport rep = scanLibrary({lib});
        // BrokenHeader.cbz and BadCrc.cbz produce 2 archive errors
        QCOMPARE(rep.errors.size(), 2);
        // OnlyUnsafe.cbz skipped (no safe pages)
        QVERIFY(rep.skipped >= 1);
        // Tricky.cbz and HugeXml.cbz both succeeded cleanly!
        QCOMPARE(rep.items.size(), std::size_t{2});

        const Item* trickyItem = nullptr;
        const Item* hugeXmlItem = nullptr;
        for (const Item& it : rep.items) {
            if (it.title == QStringLiteral("Tricky")) trickyItem = &it;
            if (it.title == QStringLiteral("HugeXml")) hugeXmlItem = &it;
        }
        QVERIFY(trickyItem != nullptr && hugeXmlItem != nullptr);
        QCOMPARE(trickyItem->pages.size(), std::size_t{1});
        QCOMPARE(trickyItem->pages[0].name, QStringLiteral("01.png"));
        QVERIFY(hugeXmlItem->warnings.contains(QStringLiteral("ComicInfo.xml больше 1 МБ")));

        // Verify readPageBytes also refuses unsafe member names
        bool rejectedUnsafe = false;
        try {
            (void)readPageBytes(tricky, QStringLiteral("../evil.png"), true);
        } catch (const mma::diag::AppError&) {
            rejectedUnsafe = true;
        }
        QVERIFY(rejectedUnsafe);
    }

    void video_only_skipped_mixed_media_and_mixed_folders() {
        // B08: Video-only folders skipped; mixed video+images keep image pages; mixed folders flagged (test_mixed)
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));

        // 1. Video-only folder (even with ComicInfo.xml and readme) -> skipped!
        writeBytes(QDir(lib).filePath(QStringLiteral("OnlyVideos/episode1.mp4")), QByteArrayLiteral("MP4"));
        writeBytes(QDir(lib).filePath(QStringLiteral("OnlyVideos/bonus.mkv")), QByteArrayLiteral("MKV"));
        writeBytes(QDir(lib).filePath(QStringLiteral("OnlyVideos/clip.webm")), QByteArrayLiteral("WEBM"));
        writeBytes(QDir(lib).filePath(QStringLiteral("OnlyVideos/ComicInfo.xml")),
                   QByteArrayLiteral("<ComicInfo><Title>Video</Title></ComicInfo>"));

        // 2. Mixed folder with images + video -> keeps ONLY the image pages in proper order!
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] Mixed Media/cover.png")), QByteArrayLiteral("C"));
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] Mixed Media/01.png")), QByteArrayLiteral("P1"));
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] Mixed Media/trailer.mp4")), QByteArrayLiteral("V"));

        // 3. Mirrors test_library.Catalog.test_mixed: Sea, Sea/Covers, Sea/01 -> all 3 flagged with conflicts
        writeBytes(QDir(lib).filePath(QStringLiteral("Sea/1.png")), QByteArrayLiteral("S0"));
        writeBytes(QDir(lib).filePath(QStringLiteral("Sea/Covers/1.png")), QByteArrayLiteral("S1"));
        writeBytes(QDir(lib).filePath(QStringLiteral("Sea/01/1.png")), QByteArrayLiteral("S2"));

        const ScanReport rep = scanLibrary({lib});
        QVERIFY(rep.errors.isEmpty());
        QCOMPARE(rep.skipped, 1);  // OnlyVideos skipped!
        QCOMPARE(rep.items.size(), std::size_t{4});  // Mixed Media + Sea + Sea/Covers + Sea/01

        const Item* mixedMedia = nullptr;
        int seaConflicts = 0;
        for (const Item& it : rep.items) {
            QVERIFY(it.title != QStringLiteral("OnlyVideos"));
            if (it.title == QStringLiteral("Mixed Media")) {
                mixedMedia = &it;
            } else {
                QVERIFY(!it.conflicts.isEmpty());
                ++seaConflicts;
            }
        }
        QVERIFY(mixedMedia != nullptr);
        QCOMPARE(mixedMedia->pages.size(), std::size_t{2});
        QCOMPARE(mixedMedia->pages[0].name, QStringLiteral("cover.png"));
        QCOMPARE(mixedMedia->pages[1].name, QStringLiteral("01.png"));
        QVERIFY(mixedMedia->conflicts.isEmpty());
        QCOMPARE(seaConflicts, 3);
    }

    void generic_root_guard_and_unclosed_bracket_inference() {
        // Mirrors scan part of test_author_merge_and_identify.test_unclosed_leading_bracket_parsing_and_generic_root_guard
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString mangaRoot = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("МАНГА")));

        const QString f1 = QStringLiteral("[TWILIGHT DUSK (Aya) Kakeochi Shoujo Netorare ~Soushuu Kanketsuhen~");
        const QString f2 = QStringLiteral("[KnownSingle] First Work");
        const QString f3 = QStringLiteral("[KnownSingle Second Work");
        const QString f4 = QStringLiteral("[TotallyUnknownName Broken Title");
        for (const QString& name : {f1, f2, f3, f4}) {
            writeBytes(QDir(mangaRoot).filePath(name + QStringLiteral("/01.png")), QByteArrayLiteral("IMG"));
        }

        const ScanReport rep = scanLibrary({mangaRoot});
        QHash<QString, Item> byName;
        for (const Item& it : rep.items) {
            byName.insert(winFileName(it.path), it);
        }
        QCOMPARE(byName.value(f1).author, QStringLiteral("TWILIGHT DUSK (Aya)"));
        QCOMPARE(byName.value(f1).title, QStringLiteral("Kakeochi Shoujo Netorare ~Soushuu Kanketsuhen~"));
        QCOMPARE(byName.value(f3).author, QStringLiteral("KnownSingle"));
        QCOMPARE(byName.value(f3).title, QStringLiteral("Second Work"));
        QVERIFY(byName.value(f4).title != QStringLiteral("МАНГА"));
        QVERIFY(byName.value(f4).title.contains(QStringLiteral("Broken Title")));
    }
};

QTEST_MAIN(ScannerIndexTest)
#include "test_scanner_index.moc"
