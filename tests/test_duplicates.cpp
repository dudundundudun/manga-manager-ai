#include "core/duplicates.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <zlib.h>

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

class DuplicatesTest : public QObject {
    Q_OBJECT

private slots:
    void three_works_same_sizes_separates_pair_and_different_edition_without_mutating_meta() {
        // Direct verification of IMPROVEMENTS.md scenario + C07 requirements:
        // 3 works across 2 roots share identical cover, page count, and page file sizes.
        // Works 1 & 2 are exact copies; Work 3 differs in bytes on page 2 -> DifferentEdition!
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString rootA = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("rootA")));
        const QString rootB = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("rootB")));
        const QString dbPath = QDir(tmp.path()).filePath(QStringLiteral("profile.db"));

        const QByteArray coverBytes(1024, 'C');
        const QByteArray page2BytesA(2048, 'A');
        const QByteArray page2BytesB(2048, 'B');  // EXACT same size (2048 B), different content!
        const QByteArray uniqueBytes(777, 'U');

        // Work 1 (rootA) & Work 2 (rootB): identical pages + identical XML -> FullContentMatch
        const QByteArray sameXml = "<ComicInfo><Writer>Aki</Writer><LanguageISO>RU</LanguageISO></ComicInfo>";
        writeBytes(QDir(rootA).filePath(QStringLiteral("[Aki] Story Copy 1/cover.png")), coverBytes);
        writeBytes(QDir(rootA).filePath(QStringLiteral("[Aki] Story Copy 1/02.png")), page2BytesA);
        writeBytes(QDir(rootA).filePath(QStringLiteral("[Aki] Story Copy 1/ComicInfo.xml")), sameXml);

        writeBytes(QDir(rootB).filePath(QStringLiteral("[Aki] Story Copy 2/cover.png")), coverBytes);
        writeBytes(QDir(rootB).filePath(QStringLiteral("[Aki] Story Copy 2/02.png")), page2BytesA);
        writeBytes(QDir(rootB).filePath(QStringLiteral("[Aki] Story Copy 2/ComicInfo.xml")), sameXml);

        // Work 3 (rootB): same cover + same sizes (1024, 2048), different bytes on page 2 -> DifferentEdition!
        writeBytes(QDir(rootB).filePath(QStringLiteral("[Aki] Story Alt Edition/cover.png")), coverBytes);
        writeBytes(QDir(rootB).filePath(QStringLiteral("[Aki] Story Alt Edition/02.png")), page2BytesB);

        // Work 4 (rootA): unique page size -> NOT hashed at all during prefilter!
        writeBytes(QDir(rootA).filePath(QStringLiteral("[Aki] Unique Work/01.png")), uniqueBytes);

        // Fast scan (`meta:` digests) stored in profile with a `meta:` decision
        Store store(dbPath);
        ScanOptions fastOpts;
        fastOpts.fast = true;
        const ScanReport scanRep = scanLibrary({rootA, rootB}, fastOpts);
        QCOMPARE(scanRep.items.size(), std::size_t{4});
        store.saveScan(scanRep);

        const Item& copy1 = scanRep.items[0];
        QVERIFY(copy1.digest.startsWith(QStringLiteral("meta:")));
        store.decide(QStringLiteral("choice"), QStringLiteral("slot-meta"),
                     JsonValue(toJsonArray({copy1.uid, copy1.digest})));

        // Snapshot before exact-copy scan
        const std::vector<Item> itemsBefore = store.items();
        const auto decisionsBefore = store.decisions();

        ExactCopyHashCache cache;
        ExactCopyOptions dupOpts;
        dupOpts.cache = &cache;
        const ExactCopyReport rep1 = findExactCopies(itemsBefore, dupOpts);

        QVERIFY(rep1.errors.isEmpty());
        QCOMPARE(rep1.candidateItemsChecked, 3);  // Unique Work skipped by size prefilter!
        QCOMPARE(rep1.hashedPages, 6);            // 3 candidates * 2 pages
        QCOMPARE(rep1.cacheHits, 0);

        // Exactly 1 verified copy group (Copy 1 + Copy 2) as FullContentMatch
        QCOMPARE(rep1.groups.size(), std::size_t{1});
        const ExactCopyGroup& g = rep1.groups[0];
        QCOMPARE(g.kind, ExactCopyKind::FullContentMatch);
        QCOMPARE(exactCopyKindLabel(g.kind), QStringLiteral("Полностью совпадает содержимое"));
        QCOMPARE(g.entries.size(), std::size_t{2});
        QVERIFY(!g.xmlDiffers && !g.attachmentsDiffer && !g.formatDiffers);

        // Reclaimable space excludes the kept copy (1024 + 2048 + xml size for ONE copy only!)
        const qint64 oneCopyBytes = coverBytes.size() + page2BytesA.size() + sameXml.size();
        QCOMPARE(g.reclaimableBytes, oneCopyBytes);
        QCOMPARE(rep1.totalReclaimableBytes, oneCopyBytes);

        // Work 3 explicitly classified as DifferentEdition ("Другое издание")
        QCOMPARE(rep1.differentEditions.size(), std::size_t{1});
        QCOMPARE(rep1.differentEditions[0].kind, ExactCopyKind::DifferentEdition);
        QCOMPARE(rep1.differentEditions[0].paths.size(), 1);
        QVERIFY(rep1.differentEditions[0].paths[0].contains(QStringLiteral("Story Alt Edition")));

        // Separate hash cache persists cleanly and gives 100% cache hits on 2nd run,
        // while Item UIDs, `meta:` digests, and `meta:` decisions remain 100% untouched!
        cache.saveToStore(store);
        QCOMPARE(store.items(), itemsBefore);
        QCOMPARE(store.decisions(), decisionsBefore);

        ExactCopyHashCache reloadedCache;
        reloadedCache.loadFromStore(store);
        ExactCopyOptions dupOpts2;
        dupOpts2.cache = &reloadedCache;
        const ExactCopyReport rep2 = findExactCopies(itemsBefore, dupOpts2);
        QCOMPARE(rep2.hashedPages, 0);
        QCOMPARE(rep2.cacheHits, 6);
        QCOMPARE(rep2.groups.size(), std::size_t{1});
    }

    void distinguishes_pages_only_vs_full_content_and_archive_vs_folder() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));

        const QByteArray p1(512, '1');
        const QByteArray p2(768, '2');

        // Pair A: Folder + Folder with identical pages, DIFFERENT ComicInfo.xml & extra attachment
        writeBytes(QDir(lib).filePath(QStringLiteral("PairA_1/01.png")), p1);
        writeBytes(QDir(lib).filePath(QStringLiteral("PairA_1/02.png")), p2);
        writeBytes(QDir(lib).filePath(QStringLiteral("PairA_1/ComicInfo.xml")),
                   "<ComicInfo><Writer>Aki</Writer><Notes>V1</Notes></ComicInfo>");
        writeBytes(QDir(lib).filePath(QStringLiteral("PairA_1/readme.txt")), "bonus note");

        writeBytes(QDir(lib).filePath(QStringLiteral("PairA_2/01.png")), p1);
        writeBytes(QDir(lib).filePath(QStringLiteral("PairA_2/02.png")), p2);
        writeBytes(QDir(lib).filePath(QStringLiteral("PairA_2/ComicInfo.xml")),
                   "<ComicInfo><Writer>Aki</Writer><Notes>V2</Notes></ComicInfo>");

        // Pair B: Folder + CBZ archive with identical pages -> PagesOnlyMatch (format differs!)
        const QByteArray q1(333, 'X');
        writeBytes(QDir(lib).filePath(QStringLiteral("PairB_Folder/01.png")), q1);
        writeStoredZip(QDir(lib).filePath(QStringLiteral("PairB_Arc.cbz")), {{"01.png", q1}});

        ScanOptions fastOpts;
        fastOpts.fast = true;
        const auto items = scanLibrary({lib}, fastOpts).items;
        const ExactCopyReport rep = findExactCopies(items);
        QCOMPARE(rep.groups.size(), std::size_t{2});

        bool sawPairA = false;
        bool sawPairB = false;
        for (const ExactCopyGroup& g : rep.groups) {
            if (g.entries[0].pageCount == 2) {
                sawPairA = true;
                QCOMPARE(g.kind, ExactCopyKind::PagesOnlyMatch);
                QVERIFY(g.xmlDiffers);
                QVERIFY(g.attachmentsDiffer);
                QVERIFY(!g.formatDiffers);
            } else if (g.entries[0].pageCount == 1) {
                sawPairB = true;
                QCOMPARE(g.kind, ExactCopyKind::PagesOnlyMatch);
                QVERIFY(g.formatDiffers);
            }
        }
        QVERIFY(sawPairA && sawPairB);
    }

    void hardlinks_contribute_zero_reclaimable_bytes() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));

        const QString f1 = QDir(lib).filePath(QStringLiteral("WorkA"));
        const QString f2 = QDir(lib).filePath(QStringLiteral("WorkB"));
        QVERIFY(QDir().mkpath(f1));
        QVERIFY(QDir().mkpath(f2));

        const QByteArray img1(4096, 'H');
        const QByteArray img2(8192, 'J');
        const QString a1 = normalizeWinPath(QDir(f1).filePath(QStringLiteral("01.png")));
        const QString a2 = normalizeWinPath(QDir(f1).filePath(QStringLiteral("02.png")));
        const QString b1 = normalizeWinPath(QDir(f2).filePath(QStringLiteral("01.png")));
        const QString b2 = normalizeWinPath(QDir(f2).filePath(QStringLiteral("02.png")));

        writeBytes(a1, img1);
        writeBytes(a2, img2);

#ifdef Q_OS_WIN
        // Hardlink page 1 (shares physical storage -> 0 reclaimable!), copy page 2 (real separate copy -> 8192 reclaimable!)
        if (!CreateHardLinkW(b1.toStdWString().c_str(), a1.toStdWString().c_str(), nullptr)) {
            QSKIP("Hard links not permitted in this environment");
        }
#endif
        writeBytes(b2, img2);

        const auto items = scanLibrary({lib}).items;
        const ExactCopyReport rep = findExactCopies(items);
        QCOMPARE(rep.groups.size(), std::size_t{1});
        const ExactCopyGroup& g = rep.groups[0];
        QCOMPARE(g.kind, ExactCopyKind::FullContentMatch);
        // Only the non-hardlinked page (8192 B) is reclaimable; hardlinked page (4096 B) is excluded!
        QCOMPARE(g.reclaimableBytes, qint64{8192});
        QCOMPARE(rep.totalReclaimableBytes, qint64{8192});

        bool sawHardlinkFlag = false;
        for (const ExactCopyEntry& e : g.entries) {
            if (!e.isKeeper) {
                QVERIFY(e.sharesHardlink);
                QCOMPARE(e.reclaimableBytes, qint64{8192});
                sawHardlinkFlag = true;
            } else {
                QCOMPARE(e.reclaimableBytes, qint64{0});
            }
        }
        QVERIFY(sawHardlinkFlag);
    }
};

QTEST_MAIN(DuplicatesTest)
#include "test_duplicates.moc"
