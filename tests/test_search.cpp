#include "core/scanner.hpp"
#include "core/search.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <zlib.h>

using namespace mma::core;

namespace {

void writeBytes(const QString& path, const QByteArray& bytes) {
    if (!QDir().mkpath(winParentPath(path))) qFatal("mkpath failed");
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) qFatal("open failed");
    f.write(bytes);
}

QString addPages(const QString& root, const QString& rel, const QByteArray& tag, int count) {
    const QString dir = QDir(root).filePath(rel);
    for (int i = 1; i <= count; ++i) {
        const QString fn = QStringLiteral("%1.png").arg(i, 3, 10, QLatin1Char('0'));
        writeBytes(QDir(dir).filePath(fn), QByteArrayLiteral("PNG_") + tag + QByteArray::number(i));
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

void writeCbzPages(const QString& zipPath, int count) {
    QByteArray archive;
    QByteArray central;
    for (int i = 1; i <= count; ++i) {
        const QByteArray name = QStringLiteral("%1.png").arg(i, 3, 10, QLatin1Char('0')).toUtf8();
        const QByteArray data = QByteArrayLiteral("CBZ_IMG_") + QByteArray::number(i);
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
    appendU16(archive, static_cast<quint16>(count));
    appendU16(archive, static_cast<quint16>(count));
    appendU32(archive, cdSz);
    appendU32(archive, cdOff);
    appendU16(archive, 0);
    writeBytes(zipPath, archive);
}

QStringList titlesOf(const std::vector<Item>& items) {
    QStringList out;
    for (const Item& it : items) out.append(it.title);
    return out;
}

}  // namespace

class SearchTest : public QObject {
    Q_OBJECT

private slots:
    void query_parser_russian_and_english_tokens() {
        // Mirrors test_search.SmartSearchCoreTest.test_query_parser_russian_and_english_tokens
        const SmartQuery sq = parseSmartQuery(
            QStringLiteral(R"(фрирен #full_color -#черновик стр:20-80 язык:ru год>=2024 -спойлер "soft rain")"));
        QCOMPARE(sq.terms, (QStringList{QStringLiteral("фрирен"), QStringLiteral("soft rain")}));
        QCOMPARE(sq.excludeTerms, (QStringList{QStringLiteral("спойлер")}));
        QCOMPARE(sq.includeTags, (QStringList{QStringLiteral("full color")}));
        QCOMPARE(sq.excludeTags, (QStringList{QStringLiteral("черновик")}));
        QCOMPARE(sq.minPages, std::optional<int>(20));
        QCOMPARE(sq.maxPages, std::optional<int>(80));
        QCOMPARE(sq.lang, QStringLiteral("RU"));
        QCOMPARE(sq.minYear, std::optional<int>(2024));
        QVERIFY(!sq.maxYear.has_value());

        const SmartQuery sq2 = parseSmartQuery(
            QStringLiteral("от 50 стр до 120 стр автор:Mika формат:архив"));
        QCOMPARE(sq2.minPages, std::optional<int>(50));
        QCOMPARE(sq2.maxPages, std::optional<int>(120));
        QCOMPARE(sq2.author, QStringLiteral("Mika"));
        QCOMPARE(sq2.fmt, QStringLiteral("archive"));

        const SmartQuery sq3 = parseSmartQuery(
            QStringLiteral(">100 тег:фэнтези,романтика -тег:ужасы"));
        QCOMPARE(sq3.minPages, std::optional<int>(101));
        QCOMPARE(sq3.includeTags, (QStringList{QStringLiteral("фэнтези"), QStringLiteral("романтика")}));
        QCOMPARE(sq3.excludeTags, (QStringList{QStringLiteral("ужасы")}));

        // Year range + quoted multi-word tag exclusion + bare year range preserved as term
        const SmartQuery sq4 = parseSmartQuery(
            QStringLiteral(R"(2023-2024 year:2022-2025 -#"full color" pages=24)"));
        QCOMPARE(sq4.terms, (QStringList{QStringLiteral("2023-2024")}));
        QCOMPARE(sq4.minYear, std::optional<int>(2022));
        QCOMPARE(sq4.maxYear, std::optional<int>(2025));
        QCOMPARE(sq4.excludeTags, (QStringList{QStringLiteral("full color")}));
        QCOMPARE(sq4.minPages, std::optional<int>(24));
        QCOMPARE(sq4.maxPages, std::optional<int>(24));
    }

    void tag_normalization_and_auto_detection() {
        // Mirrors test_search.SmartSearchCoreTest.test_tag_normalization_and_auto_detection
        QCOMPARE(normalizeTags(QStringLiteral("female:elf, full_color; #Romance, ELF")),
                 (QStringList{QStringLiteral("elf"), QStringLiteral("full color"), QStringLiteral("Romance")}));

        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));
        const QString folder = addPages(
            lib, QStringLiteral("(C104) [Aki Mori] Summer Tale [Full Color] [Digital]"), "r", 4);
        writeBytes(QDir(folder).filePath(QStringLiteral("ComicInfo.xml")),
                   "<ComicInfo><Tags>slice of life, summer</Tags><Genre>Romance</Genre></ComicInfo>");

        const auto items = scanLibrary({lib}).items;
        QCOMPARE(items.size(), std::size_t{1});

        WorkMeta wm;
        wm.uid = items[0].uid;
        wm.tags = QStringLiteral("favorite, summer");
        const QStringList tags = itemTags(items[0], &wm);

        for (const QString& expected : {
                 QStringLiteral("favorite"),
                 QStringLiteral("summer"),
                 QStringLiteral("slice of life"),
                 QStringLiteral("Romance"),
                 QStringLiteral("full color"),
                 QStringLiteral("digital"),
                 QStringLiteral("C104"),
             }) {
            QVERIFY2(tags.contains(expected), qPrintable(QStringLiteral("Missing tag: ") + expected));
        }
    }

    void multi_criteria_filtering_and_sorting() {
        // Mirrors test_search.SmartSearchCoreTest.test_multi_criteria_filtering_and_sorting
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));

        addPages(lib, QStringLiteral("[Mika] Short Story [RU]"), "red", 10);
        addPages(lib, QStringLiteral("[Mika] Long Epic [Full Color] [EN]"), "blue", 45);
        writeCbzPages(QDir(lib).filePath(QStringLiteral("[Hana] Archive Bonus [JP].cbz")), 25);

        const auto items = scanLibrary({lib}).items;
        QCOMPARE(items.size(), std::size_t{3});

        QHash<QString, QString> uidByTitle;
        for (const Item& it : items) uidByTitle.insert(it.title, it.uid);

        QMap<QString, WorkMeta> metaMap;
        {
            WorkMeta m;
            m.uid = uidByTitle.value(QStringLiteral("Short Story"));
            m.tags = QStringLiteral("romance, school");
            m.releaseDate = QStringLiteral("2023-05-01");
            m.titleJp = QStringLiteral("短い物語");
            metaMap.insert(m.uid, m);
        }
        {
            WorkMeta m;
            m.uid = uidByTitle.value(QStringLiteral("Long Epic"));
            m.tags = QStringLiteral("fantasy, elf");
            m.releaseDate = QStringLiteral("2025-02-14");
            m.note = QStringLiteral("любимая");
            metaMap.insert(m.uid, m);
        }
        {
            WorkMeta m;
            m.uid = uidByTitle.value(QStringLiteral("Archive Bonus"));
            m.tags = QStringLiteral("bonus");
            m.releaseDate = QStringLiteral("2024-08-10");
            metaMap.insert(m.uid, m);
        }

        // 1. Pages > 20 and pages_desc sort
        {
            SearchFilter f;
            f.query = QStringLiteral("стр>20");
            f.sortBy = QStringLiteral("pages_desc");
            QCOMPARE(titlesOf(filterAndSort(items, f, &metaMap)),
                     (QStringList{QStringLiteral("Long Epic"), QStringLiteral("Archive Bonus")}));
        }

        // 2. Japanese title + tag + page count
        {
            SearchFilter f;
            f.query = QStringLiteral("短い物語 #school стр<=15");
            QCOMPARE(titlesOf(filterAndSort(items, f, &metaMap)),
                     (QStringList{QStringLiteral("Short Story")}));
        }

        // 3. Format = archive
        {
            SearchFilter f;
            f.fmt = QStringLiteral("archive");
            QCOMPARE(titlesOf(filterAndSort(items, f, &metaMap)),
                     (QStringList{QStringLiteral("Archive Bonus")}));
        }

        // 4. Exclusions: quoted multi-word tag + plain excluded word
        {
            SearchFilter f1;
            f1.query = QStringLiteral(R"(-#"full color" -bonus)");
            QCOMPARE(titlesOf(filterAndSort(items, f1, &metaMap)),
                     (QStringList{QStringLiteral("Short Story")}));

            SearchFilter f2;
            f2.query = QStringLiteral("-#full_color -bonus");
            QCOMPARE(titlesOf(filterAndSort(items, f2, &metaMap)),
                     (QStringList{QStringLiteral("Short Story")}));
        }

        // 5. Year filter
        {
            SearchFilter f;
            f.query = QStringLiteral("год>=2024");
            f.sortBy = QStringLiteral("date_desc");
            QCOMPARE(titlesOf(filterAndSort(items, f, &metaMap)),
                     (QStringList{QStringLiteral("Long Epic"), QStringLiteral("Archive Bonus")}));
        }

        // 6. Release date newest first
        {
            SearchFilter f;
            f.sortBy = QStringLiteral("date_desc");
            QCOMPARE(titlesOf(filterAndSort(items, f, &metaMap)),
                     (QStringList{QStringLiteral("Long Epic"), QStringLiteral("Archive Bonus"),
                                  QStringLiteral("Short Story")}));
        }

        // 7. Author default sort (Hana before Mika) + pages_asc + title + status=ready/unsorted
        {
            SearchFilter fAuth;
            fAuth.sortBy = QStringLiteral("author");
            QCOMPARE(titlesOf(filterAndSort(items, fAuth, &metaMap)),
                     (QStringList{QStringLiteral("Archive Bonus"), QStringLiteral("Long Epic"),
                                  QStringLiteral("Short Story")}));

            SearchFilter fAsc;
            fAsc.sortBy = QStringLiteral("pages_asc");
            QCOMPARE(titlesOf(filterAndSort(items, fAsc, &metaMap)),
                     (QStringList{QStringLiteral("Short Story"), QStringLiteral("Archive Bonus"),
                                  QStringLiteral("Long Epic")}));

            QSet<QString> readySet{uidByTitle.value(QStringLiteral("Long Epic"))};
            SearchFilter fReady;
            fReady.status = QStringLiteral("ready");
            QCOMPARE(titlesOf(filterAndSort(items, fReady, &metaMap, &readySet)),
                     (QStringList{QStringLiteral("Long Epic")}));
        }

        // 8. Facets check
        const SearchFacets facets = collectFacets(items, &metaMap);
        QVERIFY(facets.languages.contains(QStringLiteral("RU")));
        QVERIFY(facets.languages.contains(QStringLiteral("EN")));
        QCOMPARE(facets.maxPages, 45);
        QVERIFY(!facets.tags.empty());
    }
};

QTEST_MAIN(SearchTest)
#include "test_search.moc"
