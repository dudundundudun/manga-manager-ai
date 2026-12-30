#include "core/metadata.hpp"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma::core;

class MetadataTest : public QObject {
    Q_OBJECT

private slots:
    void xml_errors_dtd_and_size_limit() {
        // 1. Empty XML
        {
            const XmlReadResult r = readXmlBytes({});
            QVERIFY(!r.info.valid);
            QCOMPARE(r.warnings.size(), 1);
            QVERIFY(r.warnings.first().contains(QStringLiteral("Не удалось прочитать ComicInfo.xml")));
        }

        // 2. Broken XML
        {
            const XmlReadResult r = readXmlBytes(QByteArrayLiteral("<broken"));
            QVERIFY(!r.info.valid);
            QCOMPARE(r.warnings.size(), 1);
            QVERIFY(r.warnings.first().contains(QStringLiteral("Не удалось прочитать ComicInfo.xml")));
        }

        // 3. DTD forbidden
        {
            const XmlReadResult r = readXmlBytes(QByteArrayLiteral("<!DOCTYPE a><ComicInfo/>"));
            QVERIFY(!r.info.valid);
            QCOMPARE(r.warnings.size(), 1);
            QVERIFY(r.warnings.first().contains(QStringLiteral("Не удалось прочитать ComicInfo.xml")));
        }

        // 4. Billion laughs / entity expansion forbidden
        {
            const QByteArray xxe =
                "<!DOCTYPE lolz [<!ENTITY lol \"lol\">]><ComicInfo><Title>&lol;</Title></ComicInfo>";
            const XmlReadResult r = readXmlBytes(xxe);
            QVERIFY(!r.info.valid);
            QCOMPARE(r.warnings.size(), 1);
        }

        // 5. Wrong root tag
        {
            const XmlReadResult r = readXmlBytes(QByteArrayLiteral("<OtherRoot><Title>X</Title></OtherRoot>"));
            QVERIFY(!r.info.valid);
            QCOMPARE(r.warnings.size(), 1);
        }

        // 6. Exceeds 1 MiB limit (both bytes and file)
        {
            QByteArray huge("<ComicInfo><Summary>");
            huge.append(QByteArray(kXmlLimitBytes + 64, 'A'));
            huge.append("</Summary></ComicInfo>");
            const XmlReadResult r = readXmlBytes(huge);
            QVERIFY(!r.info.valid);
            QCOMPARE(r.warnings, (QStringList{QStringLiteral("ComicInfo.xml больше 1 МБ")}));

            QTemporaryDir tmp;
            QVERIFY(tmp.isValid());
            const QString path = QDir(tmp.path()).filePath(QStringLiteral("ComicInfo.xml"));
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(huge);
            f.close();
            const XmlReadResult rf = readXmlFile(path);
            QVERIFY(!rf.info.valid);
            QCOMPARE(rf.warnings, (QStringList{QStringLiteral("ComicInfo.xml больше 1 МБ")}));
        }

        // 7. Nested unrelated elements like <Pages><Page .../></Pages> do not break parsing
        {
            const QByteArray withPages =
                "<ComicInfo xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\">"
                "<Title>Clean Work</Title>"
                "<Pages><Page Image=\"0\" Type=\"FrontCover\"/></Pages>"
                "<PageCount>12</PageCount>"
                "</ComicInfo>";
            const XmlReadResult r = readXmlBytes(withPages);
            QVERIFY(r.info.valid);
            QVERIFY(r.warnings.isEmpty());
            QCOMPARE(r.info.title, QStringLiteral("Clean Work"));
            QCOMPARE(r.info.pageCount, QStringLiteral("12"));
        }
    }

    void library_xml_and_conflict() {
        // Mirrors test_library.Catalog.test_xml_and_conflict
        const QByteArray xmlBytes =
            "<ComicInfo><Number>2</Number><PageCount>4</PageCount>"
            "<Web>https://one.test/a https://two.test/RJ00123456</Web></ComicInfo>";
        const XmlReadResult r = readXmlBytes(xmlBytes);
        QVERIFY(r.info.valid);
        QVERIFY(r.warnings.isEmpty());
        QCOMPARE(r.info.urls.size(), 2);
        QCOMPARE(r.info.urls.at(0), QStringLiteral("https://one.test/a"));
        QCOMPARE(r.info.urls.at(1), QStringLiteral("https://two.test/RJ00123456"));

        const Parsed parsed = parse(QStringLiteral("Sea Ch. 3"));
        const ResolvedMetadata res =
            resolveMetadata(parsed, r.info, 2, parsed.title, parsed.author, parsed.volume,
                            parsed.translator, QStringLiteral("Sea Ch. 3"));
        QCOMPARE(res.title, QStringLiteral("Sea"));
        QCOMPARE(res.number, QStringLiteral("3"));
        QCOMPARE(res.codes, (QStringList{QStringLiteral("RJ00123456")}));
        QCOMPARE(res.conflicts.size(), 1);
        QVERIFY(res.conflicts.first().contains(QStringLiteral("XML • 2")));
        QCOMPARE(res.warnings, (QStringList{QStringLiteral("XML • 4 стр., на диске • 2")}));
    }

    void gallery_fandom_does_not_overwrite_work_title() {
        // Case A: ExManga Harvester gallery Moon Garden.cbz with Series=Summer Festival (fandom)
        const QByteArray galleryXml =
            "<ComicInfo>"
            "<Series>Summer Festival</Series>"
            "<Title>Moon Garden</Title>"
            "<Writer>Aki Mori</Writer>"
            "<Web>https://exhentai.org/g/123456/abcdef0123/ https://e-hentai.org/g/123456/abcdef0123/</Web>"
            "<ScanInformation>ExManga Harvester Studio 2.3.0</ScanInformation>"
            "<AlternateSeries>Natsu Matsuri</AlternateSeries>"
            "<Notes>Downloaded by ExManga Harvester</Notes>"
            "<PageCount>24</PageCount>"
            "</ComicInfo>";
        const XmlReadResult r = readXmlBytes(galleryXml);
        QVERIFY(r.info.valid);
        QCOMPARE(r.info.urls.size(), 2);
        QCOMPARE(r.info.scanInformation, QStringLiteral("ExManga Harvester Studio 2.3.0"));
        QCOMPARE(r.info.alternateSeries, QStringLiteral("Natsu Matsuri"));
        QCOMPARE(r.info.notes, QStringLiteral("Downloaded by ExManga Harvester"));
        QCOMPARE(r.info.pageCount, QStringLiteral("24"));
        QCOMPARE(classifyXmlMetadata(r.info), XmlMetadataKind::Gallery);

        const Parsed parsed = parse(QStringLiteral("Moon Garden"));
        const ResolvedMetadata res =
            resolveMetadata(parsed, r.info, 24, parsed.title, parsed.author, parsed.volume,
                            parsed.translator, QStringLiteral("Moon Garden"));
        QCOMPARE(res.xmlKind, XmlMetadataKind::Gallery);
        QCOMPARE(res.title, QStringLiteral("Moon Garden"));
        QCOMPARE(res.fandom, QStringLiteral("Summer Festival"));
        QCOMPARE(res.alternateSeries, QStringLiteral("Natsu Matsuri"));
        QCOMPARE(res.scanInformation, QStringLiteral("ExManga Harvester Studio 2.3.0"));
        QCOMPARE(res.notes, QStringLiteral("Downloaded by ExManga Harvester"));
        // Harvester banner must NOT be misidentified as a translator group
        QVERIFY(res.translator.isEmpty());
        QVERIFY(res.warnings.isEmpty());

        // Case B: Gallery with numeric folder [123456] (empty parsed.title) falls back to <Title>, NOT <Series>
        const Parsed gidParsed = parse(QStringLiteral("[123456]"));
        QVERIFY(gidParsed.title.isEmpty());
        const ResolvedMetadata resGid =
            resolveMetadata(gidParsed, r.info, 24, gidParsed.title, gidParsed.author,
                            gidParsed.volume, gidParsed.translator, QStringLiteral("[123456]"));
        QCOMPARE(resGid.title, QStringLiteral("Moon Garden"));
        QCOMPARE(resGid.fandom, QStringLiteral("Summer Festival"));

        // Case C: IMPROVEMENTS.md case — folder [Aki] Red Leaves 01 + <Series>Summer Festival</Series> (no Web)
        const XmlReadResult rNoWeb = readXmlBytes(
            QByteArrayLiteral("<ComicInfo><Series>Summer Festival</Series></ComicInfo>"));
        QVERIFY(rNoWeb.info.valid);
        const Parsed redParsed = parse(QStringLiteral("[Aki] Red Leaves 01"));
        const ResolvedMetadata resRed =
            resolveMetadata(redParsed, rNoWeb.info, 10, redParsed.title, redParsed.author,
                            redParsed.volume, redParsed.translator, QStringLiteral("[Aki] Red Leaves 01"));
        QCOMPARE(resRed.title, QStringLiteral("Red Leaves 01"));
        QCOMPARE(resRed.fandom, QStringLiteral("Summer Festival"));

        // Case D: Unnamed chapter uses <Series> as hint
        const Parsed unnamed = parse(QStringLiteral("Глава 1"));
        QVERIFY(unnamed.title.isEmpty());
        const ResolvedMetadata resUnnamed =
            resolveMetadata(unnamed, rNoWeb.info, 10, unnamed.title, unnamed.author,
                            unnamed.volume, unnamed.translator, QStringLiteral("Глава 1"));
        QCOMPARE(resUnnamed.title, QStringLiteral("Summer Festival"));
        QCOMPARE(resUnnamed.number, QStringLiteral("1"));
    }

    void mangadex_series_and_chapter_preserved() {
        const QByteArray mdXml =
            "<ComicInfo>"
            "<Series>After Rain</Series>"
            "<Title>The Quiet Bus Stop</Title>"
            "<Number>7</Number>"
            "<Volume>2</Volume>"
            "<Writer>Aki Mori</Writer>"
            "<LanguageISO>en</LanguageISO>"
            "<Web>https://mangadex.org/chapter/11111111-2222-3333-4444-555555555555</Web>"
            "<ScanInformation>Owl Scans</ScanInformation>"
            "<AlternateSeries>Ame no Ato</AlternateSeries>"
            "<Notes>MangaDex md:11111111-2222-3333-4444-555555555555</Notes>"
            "<PageCount>18</PageCount>"
            "</ComicInfo>";
        const XmlReadResult r = readXmlBytes(mdXml);
        QVERIFY(r.info.valid);
        QCOMPARE(classifyXmlMetadata(r.info), XmlMetadataKind::SeriesChapter);

        const Parsed parsed = parse(QStringLiteral("Ch. 7 - The Quiet Bus Stop"));
        const ResolvedMetadata res =
            resolveMetadata(parsed, r.info, 18, parsed.title, parsed.author, parsed.volume,
                            parsed.translator, QStringLiteral("Ch. 7 - The Quiet Bus Stop"));
        QCOMPARE(res.xmlKind, XmlMetadataKind::SeriesChapter);
        QCOMPARE(res.title, QStringLiteral("After Rain"));
        QCOMPARE(res.seriesName, QStringLiteral("After Rain"));
        QCOMPARE(res.chapterTitle, QStringLiteral("The Quiet Bus Stop"));
        QCOMPARE(res.number, QStringLiteral("7"));
        QCOMPARE(res.volume, QStringLiteral("2"));
        QCOMPARE(res.lang, QStringLiteral("EN"));
        QCOMPARE(res.translator, QStringLiteral("Owl Scans"));
        QCOMPARE(res.alternateSeries, QStringLiteral("Ame no Ato"));
        QCOMPARE(res.notes, QStringLiteral("MangaDex md:11111111-2222-3333-4444-555555555555"));
        QVERIFY(res.warnings.isEmpty());
        QVERIFY(res.conflicts.isEmpty());

        // Labeled ScanInformation also works even alongside a downloader banner
        const QByteArray mdLabeled =
            "<ComicInfo><Series>After Rain</Series><Number>8</Number>"
            "<Web>https://mangadex.org/chapter/22222222</Web>"
            "<ScanInformation>ExManga Harvester | Group: Sunrise Scans</ScanInformation></ComicInfo>";
        const XmlReadResult rl = readXmlBytes(mdLabeled);
        const ResolvedMetadata resL =
            resolveMetadata(parse(QStringLiteral("Ch. 8")), rl.info, 12, QString(), QString(),
                            QString(), QString(), QStringLiteral("Ch. 8"));
        QCOMPARE(resL.title, QStringLiteral("After Rain"));
        QCOMPARE(resL.number, QStringLiteral("8"));
        QCOMPARE(resL.translator, QStringLiteral("Sunrise Scans"));
    }

    void generic_series_guard_and_author_dedup() {
        // Mirrors test_author_merge_and_identify.test_comicinfo_author_deduplication_and_generic_series_guard
        const XmlReadResult r1 = readXmlBytes(
            QByteArrayLiteral("<ComicInfo><Series>original</Series><Writer>lithium, lithium no kojin circle</Writer></ComicInfo>"));
        const Parsed p1 = parse(QStringLiteral("[Lithium no Kojin Circle (Lithium)] Boku no Kanojo"));
        const ResolvedMetadata m1 =
            resolveMetadata(p1, r1.info, 5, p1.title, p1.author, p1.volume, p1.translator, p1.raw);
        QCOMPARE(m1.title, QStringLiteral("Boku no Kanojo"));
        QVERIFY(m1.fandom.isEmpty());
        QCOMPARE(canonicalAuthorKey(m1.author), QStringLiteral("lithium"));

        const XmlReadResult r2 = readXmlBytes(
            QByteArrayLiteral("<ComicInfo><Writer>armjaw, armjaw</Writer></ComicInfo>"));
        const Parsed p2 = parse(QStringLiteral("Story C"));
        const ResolvedMetadata m2 =
            resolveMetadata(p2, r2.info, 5, p2.title, p2.author, p2.volume, p2.translator, p2.raw);
        QCOMPARE(m2.author, QStringLiteral("armjaw"));
    }

    void manual_edit_priority_and_json_roundtrip() {
        const XmlReadResult r = readXmlBytes(QByteArrayLiteral(
            "<ComicInfo><Series>After Rain</Series><Title>Old Title</Title>"
            "<Writer>XML Author</Writer><Number>3</Number><LanguageISO>en</LanguageISO>"
            "<Web>https://mangadex.org/chapter/xyz</Web>"
            "<ScanInformation>Group: ScanA</ScanInformation>"
            "<AlternateSeries>Alt Rain</AlternateSeries>"
            "<Notes>Note 1</Notes></ComicInfo>"));
        QVERIFY(r.info.valid);

        // JSON roundtrip preserves every B03 field cleanly
        const QJsonObject js = r.info.toJson();
        const ComicInfo restored = ComicInfo::fromJson(js);
        QCOMPARE(restored, r.info);

        // Manual edit overrides XML AND renamed folder name
        ManualMetadataOverride manual;
        manual.title = QStringLiteral("После дождя (Ручное имя)");
        manual.author = QStringLiteral("Аки Мори");
        manual.number = QStringLiteral("4");
        manual.lang = QStringLiteral("ru");
        manual.translator = QStringLiteral("Команда Сова");

        const Parsed renamedFolder = parse(QStringLiteral("[Другой] Переименованная папка Ch. 9 [JP]"));
        const ResolvedMetadata res =
            resolveMetadata(renamedFolder, r.info, 10, renamedFolder.title, renamedFolder.author,
                            renamedFolder.volume, renamedFolder.translator, renamedFolder.raw, &manual);
        QCOMPARE(res.title, QStringLiteral("После дождя (Ручное имя)"));
        QCOMPARE(res.author, QStringLiteral("Аки Мори"));
        QCOMPARE(res.number, QStringLiteral("4"));
        QCOMPARE(res.lang, QStringLiteral("RU"));
        QCOMPARE(res.translator, QStringLiteral("Команда Сова"));
    }
};

QTEST_MAIN(MetadataTest)
#include "test_metadata.moc"
