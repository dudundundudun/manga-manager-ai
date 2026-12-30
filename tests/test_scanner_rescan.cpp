#include "core/json_codec.hpp"
#include "core/models.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <zlib.h>

#include <algorithm>
#include <vector>

using namespace mma::core;

namespace {

void writeBytes(const QString& path, const QByteArray& bytes) {
    QDir().mkpath(winParentPath(path));
    QFile f(path);
    QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Truncate), qPrintable(path));
    QCOMPARE(f.write(bytes), bytes.size());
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
    QDir().mkpath(winParentPath(zipPath));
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

const Item* findByTitle(const std::vector<Item>& items, const QString& title) {
    for (const Item& it : items) {
        if (it.title == title) {
            return &it;
        }
    }
    return nullptr;
}

}  // namespace

class ScannerRescanTest : public QObject {
    Q_OBJECT

private slots:
    void cache_hits_across_sqlite_restart_and_file_replacement() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));
        const QString dbPath = QDir(tmp.path()).filePath(QStringLiteral("profile.db"));

        const QString ch1 = QDir(lib).filePath(QStringLiteral("[Aki] Rain Ch. 1"));
        writeBytes(QDir(ch1).filePath(QStringLiteral("01.png")), QByteArrayLiteral("PAGE_1_V1"));
        writeBytes(QDir(ch1).filePath(QStringLiteral("02.png")), QByteArrayLiteral("PAGE_2_V1"));
        const QString cbz = QDir(lib).filePath(QStringLiteral("[Aki] Rain Ch. 2.cbz"));
        writeStoredZip(cbz, {{"01.png", QByteArrayLiteral("CBZ_1")}, {"02.png", QByteArrayLiteral("CBZ_2")}});

        QString uidCh1;
        QString uidCh2;
        QString digestCh1Before;
        {
            Store store(dbPath);
            const ScanReport r1 = scanLibrary({lib});
            QVERIFY(r1.errors.isEmpty());
            QCOMPARE(r1.items.size(), std::size_t{2});
            QCOMPARE(r1.cached, 0);
            store.saveScan(r1);
            for (const Item& it : r1.items) {
                if (!it.isArchive) {
                    uidCh1 = it.uid;
                    digestCh1Before = it.digest;
                } else {
                    uidCh2 = it.uid;
                }
            }
        }

        // Reopen SQLite and rescan unchanged library -> 100% cache hit (all 4 pages)
        {
            Store store(dbPath);
            ScanOptions opts;
            opts.previous = store.items();
            const ScanReport r2 = scanLibrary({lib}, opts);
            QCOMPARE(r2.cached, 4);
            QCOMPARE(r2.items.size(), std::size_t{2});
            for (const Item& it : r2.items) {
                QCOMPARE(it.uid, it.isArchive ? uidCh2 : uidCh1);
            }
        }

        // Replace 1 page file in Ch. 1 -> unchanged pages hit cache (3), modified page re-hashed, UID preserved, digest changes
        writeBytes(QDir(ch1).filePath(QStringLiteral("02.png")), QByteArrayLiteral("PAGE_2_REPLACED_LONGER_CONTENT"));
        {
            Store store(dbPath);
            ScanOptions opts;
            opts.previous = store.items();
            const ScanReport r3 = scanLibrary({lib}, opts);
            QCOMPARE(r3.cached, 3);  // ch1/01.png + cbz/01.png + cbz/02.png
            const Item* updatedCh1 = nullptr;
            for (const Item& it : r3.items) {
                if (!it.isArchive) updatedCh1 = &it;
            }
            QVERIFY(updatedCh1 != nullptr);
            QCOMPARE(updatedCh1->uid, uidCh1);
            QVERIFY(updatedCh1->digest != digestCh1Before);
            QVERIFY(updatedCh1->hashed());
        }
    }

    void fast_meta_scan_lazy_sha256_and_decision_upgrade() {
        // Mirrors test_stage1.Stage1Core.test_fast_scan_and_lazy_hash_on_build + meta: -> SHA-256 decision continuity
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));
        const QString dbPath = QDir(tmp.path()).filePath(QStringLiteral("profile.db"));

        writeBytes(QDir(lib).filePath(QStringLiteral("[Artist] Story Ch. 1/1.png")), QByteArrayLiteral("SAME"));
        writeBytes(QDir(lib).filePath(QStringLiteral("[Artist] Story Ch. 1/2.png")), QByteArrayLiteral("SAME"));
        writeStoredZip(QDir(lib).filePath(QStringLiteral("[Artist] Story Ch. 2.cbz")),
                       {{"1.png", QByteArrayLiteral("ARC_1")}});

        Store store(dbPath);
        ScanOptions fastOpts;
        fastOpts.fast = true;
        ScanReport fastRep = scanLibrary({lib}, fastOpts);
        QCOMPARE(fastRep.items.size(), std::size_t{2});
        for (const Item& it : fastRep.items) {
            QVERIFY(!it.hashed());
            QVERIFY(it.digest.startsWith(QStringLiteral("meta:")));
            QVERIFY(it.warnings.isEmpty());
        }
        store.saveScan(fastRep);

        // Attach manual edit decision, choice decision, work_meta, and edge while item still has meta: digest
        Item ch1 = fastRep.items[0].isArchive ? fastRep.items[1] : fastRep.items[0];
        Item ch2 = fastRep.items[0].isArchive ? fastRep.items[0] : fastRep.items[1];
        const QString oldMetaDigest = ch1.digest;

        JsonObject editDec;
        editDec.insert(QStringLiteral("digest"), oldMetaDigest);
        JsonObject fields;
        fields.insert(QStringLiteral("title"), QStringLiteral("Ручное название"));
        editDec.insert(QStringLiteral("fields"), std::move(fields));
        store.decide(QStringLiteral("edit"), ch1.uid, JsonValue(std::move(editDec)));
        store.decide(QStringLiteral("choice"), QStringLiteral("slot-1"),
                     JsonValue(toJsonArray({ch1.uid, oldMetaDigest})));
        WorkMetaPatch wm;
        wm.tags = QStringLiteral("романтика, фаворит");
        wm.titleJp = QStringLiteral("物語");
        store.saveWorkMeta(ch1.uid, wm);
        store.saveEdge(ch1.uid, ch2.uid, QStringLiteral("sequel"));

        // Lazy SHA-256 hashing on both folder and archive items
        ensureItemHashes(ch1);
        ensureItemHashes(ch2);
        QVERIFY(ch1.hashed());
        QVERIFY(ch2.hashed());
        QVERIFY(!ch1.digest.startsWith(QStringLiteral("meta:")));
        QCOMPARE(ch1.digest.size(), 64);

        // Persist lazy upgrade -> decisions updated cleanly from meta: to real SHA-256!
        store.persistLazyHashUpgrade(ch1, oldMetaDigest);
        const auto decs = store.decisions();
        QCOMPARE(decs.value({QStringLiteral("edit"), ch1.uid}).asObject().value(QStringLiteral("digest")).toString(),
                 ch1.digest);
        QCOMPARE(decs.value({QStringLiteral("choice"), QStringLiteral("slot-1")}).asArray().at(1).toString(),
                 ch1.digest);

        // Verify lazy SHA-256 matches full scan SHA-256 identically
        const ScanReport fullRep = scanLibrary({lib});
        for (const Item& it : fullRep.items) {
            if (!it.isArchive) {
                QCOMPARE(it.digest, ch1.digest);
            } else {
                QCOMPARE(it.digest, ch2.digest);
            }
        }
    }

    void unambiguous_move_preserves_uid_tags_titles_edges_including_meta_to_sha256() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));
        const QString dbPath = QDir(tmp.path()).filePath(QStringLiteral("profile.db"));

        // Folder A: scanned in fast (meta:) mode, moved, then rescanned in full SHA-256 mode!
        const QString oldFolderA = QDir(lib).filePath(QStringLiteral("Unsorted/[Aki] Moon Ch. 1"));
        writeBytes(QDir(oldFolderA).filePath(QStringLiteral("01.png")), QByteArrayLiteral("UNIQUE_A_1"));
        writeBytes(QDir(oldFolderA).filePath(QStringLiteral("02.png")), QByteArrayLiteral("UNIQUE_A_2"));

        // Archive B: moved across subdirectories
        const QString oldArcB = QDir(lib).filePath(QStringLiteral("Unsorted/[Aki] Moon Ch. 2.cbz"));
        writeStoredZip(oldArcB, {{"01.png", QByteArrayLiteral("UNIQUE_B_1")}});

        // Ambiguous duplicate pair C1 & C2 (identical content) -> moving one must NOT steal the other's UID!
        writeBytes(QDir(lib).filePath(QStringLiteral("Dup/Copy1/01.png")), QByteArrayLiteral("IDENTICAL_DUP"));
        writeBytes(QDir(lib).filePath(QStringLiteral("Dup/Copy2/01.png")), QByteArrayLiteral("IDENTICAL_DUP"));

        Store store(dbPath);
        ScanOptions fastOpts;
        fastOpts.fast = true;
        const ScanReport r1 = scanLibrary({lib}, fastOpts);
        QCOMPARE(r1.items.size(), std::size_t{4});
        store.saveScan(r1);

        const Item* origA = nullptr;
        const Item* origB = nullptr;
        for (const Item& it : r1.items) {
            if (it.number == QStringLiteral("1")) origA = &it;
            if (it.isArchive) origB = &it;
        }
        QVERIFY(origA != nullptr && origB != nullptr);
        const QString uidA = origA->uid;
        const QString uidB = origB->uid;
        const QString oldMetaA = origA->digest;

        // Attach work_meta, manual edit decision, and relation_edge to moved works
        WorkMetaPatch patchA;
        patchA.titleJp = QStringLiteral("月の物語");
        patchA.tags = QStringLiteral("фэнтези, ночь");
        store.saveWorkMeta(uidA, patchA);
        JsonObject editA;
        editA.insert(QStringLiteral("digest"), oldMetaA);
        JsonObject fieldsA;
        fieldsA.insert(QStringLiteral("title"), QStringLiteral("Лунная история"));
        editA.insert(QStringLiteral("fields"), std::move(fieldsA));
        store.decide(QStringLiteral("edit"), uidA, JsonValue(std::move(editA)));
        store.saveEdge(uidA, uidB, QStringLiteral("sequel"), QStringLiteral("глава 2"));

        // Move Folder A and Archive B to new subfolders inside lib
        const QString newFolderA = QDir(lib).filePath(QStringLiteral("Sorted/Aki/[Aki] Moon Ch. 1"));
        const QString newArcB = QDir(lib).filePath(QStringLiteral("Sorted/Aki/[Aki] Moon Ch. 2.cbz"));
        QDir().mkpath(winParentPath(newFolderA));
        QVERIFY(QDir().rename(oldFolderA, newFolderA));
        QVERIFY(QFile::rename(oldArcB, newArcB));

        // Rescan in FULL SHA-256 mode (transitioning meta: -> SHA-256 across the move!)
        ScanOptions fullOpts;
        fullOpts.fast = false;
        fullOpts.previous = store.items();
        const ScanReport r2 = scanLibrary({lib}, fullOpts);
        QVERIFY(r2.errors.isEmpty());
        QCOMPARE(r2.items.size(), std::size_t{4});
        store.saveScan(r2);

        const Item* movedA = nullptr;
        const Item* movedB = nullptr;
        for (const Item& it : r2.items) {
            if (winPathsEqual(it.path, newFolderA)) movedA = &it;
            if (winPathsEqual(it.path, newArcB)) movedB = &it;
        }
        QVERIFY(movedA != nullptr && movedB != nullptr);
        // Exact UIDs preserved!
        QCOMPARE(movedA->uid, uidA);
        QCOMPARE(movedB->uid, uidB);
        QVERIFY(movedA->hashed());
        QVERIFY(!movedA->digest.startsWith(QStringLiteral("meta:")));

        // Zero orphaned work_meta, decisions, or relation_edges!
        QSet<QString> liveUids;
        for (const Item& it : store.items()) liveUids.insert(it.uid);

        const auto allMeta = store.allWorkMeta();
        QVERIFY(allMeta.contains(uidA));
        QCOMPARE(allMeta.value(uidA).titleJp, QStringLiteral("月の物語"));
        QCOMPARE(allMeta.value(uidA).tags, QStringLiteral("фэнтези, ночь"));
        for (auto it = allMeta.constBegin(); it != allMeta.constEnd(); ++it) {
            QVERIFY2(liveUids.contains(it.key()), "Orphaned work_meta detected");
        }

        const auto decs = store.decisions();
        QVERIFY(decs.contains({QStringLiteral("edit"), uidA}));
        QCOMPARE(decs.value({QStringLiteral("edit"), uidA}).asObject().value(QStringLiteral("digest")).toString(),
                 movedA->digest);

        const auto edges = store.listEdges();
        QCOMPARE(edges.size(), std::size_t{1});
        QCOMPARE(edges[0].src, uidA);
        QCOMPARE(edges[0].dst, uidB);
        QVERIFY(liveUids.contains(edges[0].src) && liveUids.contains(edges[0].dst));

        // Now move BOTH identical duplicates out/around and verify ambiguous move does NOT steal UID
        QString dupUid1;
        QString dupUid2;
        for (const Item& it : r2.items) {
            if (it.title == QStringLiteral("Copy1")) dupUid1 = it.uid;
            if (it.title == QStringLiteral("Copy2")) dupUid2 = it.uid;
        }
        QVERIFY(!dupUid1.isEmpty() && !dupUid2.isEmpty() && dupUid1 != dupUid2);
        QVERIFY(QDir().rename(QDir(lib).filePath(QStringLiteral("Dup/Copy1")),
                              QDir(lib).filePath(QStringLiteral("Dup/Copy1Moved"))));
        QVERIFY(QDir().rename(QDir(lib).filePath(QStringLiteral("Dup/Copy2")),
                              QDir(lib).filePath(QStringLiteral("Dup/Copy2Moved"))));
        ScanOptions ambOpts;
        ambOpts.previous = store.items();
        const ScanReport r3 = scanLibrary({lib}, ambOpts);
        const Item* cm1 = findByTitle(r3.items, QStringLiteral("Copy1Moved"));
        const Item* cm2 = findByTitle(r3.items, QStringLiteral("Copy2Moved"));
        QVERIFY(cm1 != nullptr && cm2 != nullptr);
        // Because both priors had identical digest, neither may blindly steal an ambiguous UID
        QVERIFY(cm1->uid != dupUid1 && cm1->uid != dupUid2);
        QVERIFY(cm2->uid != dupUid1 && cm2->uid != dupUid2);
        QVERIFY(cm1->uid != cm2->uid);
    }

    void offline_drive_and_return_preserves_uids_cache_and_metadata() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("drive_x")));
        const QString disabled = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("drive_x_unplugged")));
        const QString dbPath = QDir(tmp.path()).filePath(QStringLiteral("profile.db"));

        writeBytes(QDir(lib).filePath(QStringLiteral("Sea/01/1.png")), QByteArrayLiteral("S1"));
        writeBytes(QDir(lib).filePath(QStringLiteral("Sea/02/1.png")), QByteArrayLiteral("S2"));

        Store store(dbPath);
        const ScanReport r1 = scanLibrary({lib});
        QCOMPARE(r1.items.size(), std::size_t{2});
        QCOMPARE(r1.status.value(lib), true);
        store.saveScan(r1);
        const QString uid1 = r1.items[0].uid;
        const QString uid2 = r1.items[1].uid;
        WorkMetaPatch wm;
        wm.tags = QStringLiteral("море");
        store.saveWorkMeta(uid1, wm);
        store.saveEdge(uid1, uid2, QStringLiteral("sequel"));

        // Drive unplugged (offline)
        QVERIFY(QDir().rename(lib, disabled));
        ScanOptions offOpts;
        offOpts.previous = store.items();
        const ScanReport rOff = scanLibrary({lib}, offOpts);
        QCOMPARE(rOff.items.size(), std::size_t{2});
        QCOMPARE(rOff.status.value(lib), false);
        for (const Item& it : rOff.items) {
            QVERIFY(it.offline);
        }
        store.saveScan(rOff);
        QVERIFY(!store.roots()[0].online);
        QVERIFY(!store.roots()[0].lastSuccess.isEmpty());

        // Drive returns online
        QVERIFY(QDir().rename(disabled, lib));
        ScanOptions backOpts;
        backOpts.previous = store.items();
        const ScanReport rBack = scanLibrary({lib}, backOpts);
        QVERIFY(rBack.errors.isEmpty());
        QCOMPARE(rBack.items.size(), std::size_t{2});
        QCOMPARE(rBack.status.value(lib), true);
        QCOMPARE(rBack.cached, 2);
        QSet<QString> returnedUids;
        for (const Item& it : rBack.items) {
            QVERIFY(!it.offline);
            returnedUids.insert(it.uid);
        }
        QCOMPARE(returnedUids, (QSet<QString>{uid1, uid2}));
        store.saveScan(rBack);
        QVERIFY(store.roots()[0].online);
        QCOMPARE(store.getWorkMeta(uid1)->tags, QStringLiteral("море"));
        QCOMPARE(store.listEdges().size(), std::size_t{1});
    }

    void external_two_run_python_comparison_hook() {
        // Optional hook for live B09 two-run comparison between Python 1.8.0 and C++
        const QString workLib = qEnvironmentVariable("MMA_B09_COMPARE_LIB");
        const QString outDb = qEnvironmentVariable("MMA_B09_COMPARE_DB");
        const QString mode = qEnvironmentVariable("MMA_B09_COMPARE_PHASE");
        if (workLib.isEmpty() || outDb.isEmpty() || mode.isEmpty()) {
            return;
        }
        Store store(outDb);
        ScanOptions opts;
        if (mode == QLatin1String("run2")) {
            opts.previous = store.items();
        }
        const ScanReport rep = scanLibrary({workLib}, opts);
        QVERIFY2(rep.errors.isEmpty(), qPrintable(rep.errors.join(QStringLiteral("; "))));
        store.saveScan(rep);
        JsonObject stats;
        stats.insert(QStringLiteral("cached"), rep.cached);
        stats.insert(QStringLiteral("visited"), rep.visited);
        stats.insert(QStringLiteral("skipped"), rep.skipped);
        store.set(QStringLiteral("b09_") + mode, JsonValue(std::move(stats)));
    }
};

QTEST_MAIN(ScannerRescanTest)
#include "test_scanner_rescan.moc"
