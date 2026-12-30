#include "core/planner.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"
#include "reference_harness.hpp"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <zlib.h>

using namespace mma::core;

namespace {

void writeBytes(const QString& path, const QByteArray& bytes) {
    if (!QDir().mkpath(winParentPath(path))) {
        qFatal("mkpath failed");
    }
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        qFatal("open failed");
    }
    f.write(bytes);
}

QString addWork(const QString& root, const QString& rel, const QByteArray& tag,
                const QStringList& files = {QStringLiteral("1.png")}, const QByteArray& xml = {}) {
    const QString dir = QDir(root).filePath(rel);
    for (const QString& fn : files) {
        writeBytes(QDir(dir).filePath(fn), QByteArrayLiteral("PNG_") + tag);
    }
    if (!xml.isEmpty()) {
        writeBytes(QDir(dir).filePath(QStringLiteral("ComicInfo.xml")), xml);
    }
    return normalizeWinPath(dir);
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

class PlannerTest : public QObject {
    Q_OBJECT

private slots:
    void matches_python_reference_snapshot_series() {
        QString err;
        const QString snapPath = QDir(QString::fromUtf8(MMA_FIXTURES_DIR))
                                     .filePath(QStringLiteral("reference_snapshot.json"));
        const QJsonObject ref = mma::test::loadReferenceSnapshot(snapPath, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));

        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString root = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("library")));

        addWork(root, QStringLiteral("После дождя/Глава 1 [RU]"), "1",
                {QStringLiteral("cover.png"), QStringLiteral("10.png"), QStringLiteral("2.png"), QStringLiteral("credits.png")},
                "<ComicInfo><Writer>Аки Мори</Writer><Translator>Команда Сова</Translator></ComicInfo>");
        addWork(root, QStringLiteral("После дождя/Глава 2 [RU]"), "2",
                {QStringLiteral("01.png"), QStringLiteral("02.png")},
                "<ComicInfo><Writer>Аки Мори</Writer><Translator>Команда Сова</Translator></ComicInfo>");
        addWork(root, QStringLiteral("После дождя/Глава 2 [EN]"), "3",
                {QStringLiteral("01.png"), QStringLiteral("02.png")},
                "<ComicInfo><Writer>Аки Мори</Writer><Translator>Moon Press</Translator></ComicInfo>");
        addWork(root, QStringLiteral("[真・聖堂☆本舗 (聖☆司)] 日本語の物語 前編 [JP]"), "4",
                {QStringLiteral("表紙.png"), QStringLiteral("01.png"), QStringLiteral("あとがき.png")});
        addWork(root, QStringLiteral("[真・聖堂☆本舗 (聖☆司)] 日本語の物語 後編 [JP]"), "5",
                {QStringLiteral("01.png"), QStringLiteral("02.png")});
        addWork(root, QStringLiteral("[TWILIGHT DUSK (Aya) Kakeochi Shoujo Netorare ~Soushuu Kanketsuhen~"), "6",
                {QStringLiteral("01.png")});
        writeStoredZip(QDir(root).filePath(QStringLiteral("[Аки Мори] После дождя Глава 3 [RU].cbz")), {
            {"cover.png", QByteArrayLiteral("CBZ_SAME")},
            {"01.png", QByteArrayLiteral("CBZ_SAME")},
            {"ComicInfo.xml", QByteArrayLiteral("<ComicInfo><LanguageISO>RU</LanguageISO></ComicInfo>")},
        });

        const ScanReport rep = scanLibrary({root});
        QVERIFY(rep.errors.isEmpty());
        const auto seriesList = groupSeries(rep.items, {});

        QJsonArray actualArr;
        for (const Series& s : seriesList) {
            QJsonObject o;
            o.insert(QStringLiteral("title"), s.title);
            o.insert(QStringLiteral("author"), s.author);
            o.insert(QStringLiteral("category"), s.category);
            o.insert(QStringLiteral("slot_count"), static_cast<int>(s.slotList.size()));
            QJsonArray labels;
            for (const Slot& sl : s.slotList) labels.append(sl.label);
            o.insert(QStringLiteral("slot_labels"), labels);
            o.insert(QStringLiteral("page_count"), s.pageCount());

            QJsonObject dests;
            for (const char* layout : {kCatalogAuthorFolder, kCatalogBracketFlat, kCatalogTitleFlat}) {
                const auto d = catalogDestination(s.title, s.author, QString::fromUtf8(layout));
                dests.insert(QString::fromUtf8(layout), QJsonArray{d.first, d.second});
            }
            o.insert(QStringLiteral("destinations"), dests);
            actualArr.append(o);
        }

        const QJsonArray expectedArr = ref.value(QStringLiteral("series")).toArray();
        QStringList diffs;
        mma::test::compareJsonValues(expectedArr, actualArr, QStringLiteral("series"), diffs);
        QVERIFY2(diffs.isEmpty(), qPrintable(diffs.join(QStringLiteral("\n"))));
    }

    void order_and_versions_1_2ru_2en_3_and_stale_choice() {
        // Mirrors test_library.Catalog.test_order_and_versions
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));
        const QString dbPath = QDir(tmp.path()).filePath(QStringLiteral("profile.db"));

        addWork(lib, QStringLiteral("Sea/1"), "red");
        addWork(lib, QStringLiteral("Sea/2 EN"), "pink");
        const QString chosen = addWork(lib, QStringLiteral("Sea/2 RU"), "green");
        addWork(lib, QStringLiteral("Sea/3"), "blue");

        Store store(dbPath);
        auto readSeries = [&]() -> Series {
            ScanOptions opts;
            opts.previous = store.items();
            const ScanReport r = scanLibrary({lib}, opts);
            store.saveScan(r);
            const auto groups = groupSeries(store.items(), store.decisions());
            if (groups.size() != 1) {
                qFatal("Expected 1 series");
            }
            return groups[0];
        };

        Series s = readSeries();
        QCOMPARE(s.slotList.size(), std::size_t{3});
        QVERIFY(!s.slotList[1].selected.has_value());
        QVERIFY(!s.errors.isEmpty());
        QVERIFY(!s.partial);
        QCOMPARE(s.category, QString::fromUtf8(kCategoryCheck));

        // Exact SID match with Python 1.8.0 identifier("sea", "", "")
        QCOMPARE(s.sid, identifier({QStringLiteral("sea"), QString(), QString()}));

        const Slot& slot1 = s.slotList[1];
        QCOMPARE(slot1.options.size(), std::size_t{2});
        const Item& ru = (slot1.options[0].lang == QStringLiteral("RU")) ? slot1.options[0] : slot1.options[1];
        store.decide(QStringLiteral("choice"), slot1.sid,
                     JsonValue(toJsonArray({ru.uid, ru.digest})));

        // Reopen DB & verify resolved cleanly
        store.close();
        Store store2(dbPath);
        const auto g2 = groupSeries(store2.items(), store2.decisions());
        QCOMPARE(g2.size(), std::size_t{1});
        QVERIFY(g2[0].errors.isEmpty());
        QCOMPARE(g2[0].category, QString::fromUtf8(kCategoryNew));

        // Rename chosen folder -> UID preserved -> choice remains valid!
        const QString renamed = normalizeWinPath(QDir(lib).filePath(QStringLiteral("Sea/02 [RU]")));
        QVERIFY(QDir().rename(chosen, renamed));
        {
            ScanOptions opts;
            opts.previous = store2.items();
            const ScanReport r = scanLibrary({lib}, opts);
            store2.saveScan(r);
            const auto g3 = groupSeries(store2.items(), store2.decisions());
            QCOMPARE(g3[0].selected()[1]->lang, QStringLiteral("RU"));
            QVERIFY(g3[0].errors.isEmpty());
        }

        // Modify file in renamed folder -> digest changes -> slot becomes stale!
        writeBytes(QDir(renamed).filePath(QStringLiteral("1.png")), QByteArrayLiteral("PNG_BLACK_MODIFIED"));
        {
            ScanOptions opts;
            opts.previous = store2.items();
            const ScanReport r = scanLibrary({lib}, opts);
            store2.saveScan(r);
            const auto g4 = groupSeries(store2.items(), store2.decisions());
            QVERIFY(g4[0].slotList[1].stale);
            QVERIFY(!g4[0].slotList[1].selected.has_value());
        }

        // Clear choice -> no longer stale, back to unselected
        store2.decide(QStringLiteral("choice"), slot1.sid, std::nullopt);
        const auto g5 = groupSeries(store2.items(), store2.decisions());
        QVERIFY(!g5[0].slotList[1].stale);
        QVERIFY(!g5[0].slotList[1].selected.has_value());
    }

    void exact_duplicates_pack_overlap_flat_mixed_and_hidden() {
        // 1. Mirrors test_library.Catalog.test_duplicate
        {
            QTemporaryDir tmp;
            QVERIFY(tmp.isValid());
            const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));

            addWork(lib, QStringLiteral("Sea/01"), "red", {QStringLiteral("1.png"), QStringLiteral("2.png")});
            addWork(lib, QStringLiteral("Sea/02"), "red", {QStringLiteral("3.png")});
            writeBytes(QDir(lib).filePath(QStringLiteral("Sea/02/4.png")), QByteArrayLiteral("PNG_green"));
            const auto g1 = groupSeries(scanLibrary({lib}).items, {});
            QCOMPARE(g1.size(), std::size_t{1});
            QVERIFY(!g1[0].duplicate);

            // Exact same 2-page content as Sea/01 -> duplicate flag set & category becomes CHECK!
            addWork(lib, QStringLiteral("Sea/03"), "red", {QStringLiteral("10.png"), QStringLiteral("11.png")});
            const auto g2 = groupSeries(scanLibrary({lib}).items, {});
            QCOMPARE(g2.size(), std::size_t{1});
            QVERIFY(g2[0].duplicate);
            QCOMPARE(g2[0].category, QString::fromUtf8(kCategoryCheck));
        }

        // 2. Mirrors test_library.Catalog.test_pack
        {
            QTemporaryDir tmp;
            QVERIFY(tmp.isValid());
            const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));
            const QString dbPath = QDir(tmp.path()).filePath(QStringLiteral("profile.db"));
            Store store(dbPath);

            addWork(lib, QStringLiteral("Sea Ch. 1-63"), "red");
            auto readOne = [&]() {
                const auto g = groupSeries(scanLibrary({lib}).items, store.decisions());
                if (g.size() != 1) {
                    qFatal("Expected 1 series");
                }
                return g[0];
            };
            QCOMPARE(readOne().category, QString::fromUtf8(kCategorySingle));

            addWork(lib, QStringLiteral("Sea Ch. 64"), "green");
            QVERIFY(readOne().errors.isEmpty());

            addWork(lib, QStringLiteral("Sea Ch. 12"), "yellow");
            Series s = readOne();
            QVERIFY(!s.errors.isEmpty());
            QVERIFY(s.errors[0].contains(QStringLiteral("Пересечение")));

            store.decide(QStringLiteral("choice"), s.slotList[1].sid, JsonValue(QStringLiteral("skip")));
            Series skipped = readOne();
            QCOMPARE(skipped.pageCount(), 2);
            QVERIFY(skipped.errors.isEmpty());

            addWork(lib, QStringLiteral("Sea Ch. 63-65"), "blue");
            Series overlap2 = readOne();
            QVERIFY(!overlap2.errors.isEmpty());
            QVERIFY(overlap2.errors[0].contains(QStringLiteral("Пересечение")));
        }

        // 3. Mirrors test_library.Catalog.test_flat & test_mixed & hidden series
        {
            QTemporaryDir tmp;
            QVERIFY(tmp.isValid());
            const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));
            addWork(lib, QStringLiteral("Sea 01"), "0");
            addWork(lib, QStringLiteral("Sea 2 RU"), "1");
            addWork(lib, QStringLiteral("Sea 2 EN"), "2");
            addWork(lib, QStringLiteral("Sea 03"), "3");

            const auto items = scanLibrary({lib}).items;
            const auto g = groupSeries(items, {});
            QCOMPARE(g.size(), std::size_t{1});
            QCOMPARE(g[0].slotList.size(), std::size_t{3});
            QCOMPARE(g[0].slotList[1].options.size(), std::size_t{2});

            // Hidden decision moves series into HIDDEN category with error "Серия скрыта"
            DecisionsMap decs;
            decs.insert({QStringLiteral("hide"), g[0].sid}, JsonValue(true));
            const auto gh = groupSeries(items, decs);
            QVERIFY(gh[0].hidden);
            QCOMPARE(gh[0].category, QString::fromUtf8(kCategoryHidden));
            QVERIFY(gh[0].errors.contains(QStringLiteral("Серия скрыта")));
        }

        // 4. Mirrors test_library.Catalog.test_mixed in group() -> CHECK with conflict errors
        {
            QTemporaryDir tmp;
            QVERIFY(tmp.isValid());
            const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));
            addWork(lib, QStringLiteral("Sea"), "0");
            addWork(lib, QStringLiteral("Sea/Covers"), "1");
            addWork(lib, QStringLiteral("Sea/01"), "2");
            const auto g = groupSeries(scanLibrary({lib}).items, {});
            QVERIFY(!g.empty());
            for (const Series& s : g) {
                QCOMPARE(s.category, QString::fromUtf8(kCategoryCheck));
                QVERIFY(!s.errors.isEmpty());
            }
        }
    }

    void author_unification_and_fuzzy_title_clustering() {
        // Mirrors test_stage1.Stage1Core.test_author_unification_and_fuzzy_titles
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));
        addWork(lib, QStringLiteral("[Circle A (Mika)] Summer Night! Ch. 1"), "red");
        addWork(lib, QStringLiteral("[Mika] Summer Night Ch. 2"), "blue");

        const auto items = scanLibrary({lib}).items;
        const auto series = groupSeries(items, {});
        QCOMPARE(series.size(), std::size_t{1});
        QCOMPARE(series[0].author, QStringLiteral("Circle A (Mika)"));
        QCOMPARE(series[0].slotList.size(), std::size_t{2});
    }
};

QTEST_MAIN(PlannerTest)
#include "test_planner.moc"
