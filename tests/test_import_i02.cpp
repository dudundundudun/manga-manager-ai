#include "core/authors.hpp"
#include "core/builder.hpp"
#include "core/harvester.hpp"
#include "core/scanner.hpp"
#include "core/zip_writer.hpp"

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma::core;

namespace {

const QString chapterId = QStringLiteral("11111111-2222-4333-8444-555555555555");
const QString chapterUrl = QStringLiteral("https://mangadex.org/chapter/") + chapterId;
const QString galleryUrl = QStringLiteral("https://e-hentai.org/g/123456/abcdef0123/");
const QString groups = QStringLiteral("Группа1, Группа2");

QByteArray imageBytes(int width) {
    QImage image(width, 32, QImage::Format_RGB32);
    image.fill(Qt::darkBlue);
    QByteArray bytes;
    QBuffer buffer(&bytes);
    if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG")) qFatal("PNG encode failed");
    return bytes;
}

void putFile(const QString& path, const QByteArray& bytes) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
    QCOMPARE(file.write(bytes), bytes.size());
}

void writeArchive(const QString& path, int width, const QByteArray& xml = {}) {
    StoredZipWriter writer(path);
    writer.addBytes(QStringLiteral("001.png"), imageBytes(width));
    if (!xml.isEmpty()) writer.addBytes(QStringLiteral("ComicInfo.xml"), xml);
    writer.finish();
}

QString publication(const Item& item) {
    return item.xml.value(QStringLiteral("harvester_id")).toString();
}

QMap<QString, Item> byPublication(const std::vector<Item>& items) {
    QMap<QString, Item> result;
    for (const auto& item : items) result.insert(publication(item), item);
    return result;
}

}  // namespace

class ImportI02Test : public QObject {
    Q_OBJECT

private slots:
    void exMangaGalleryAndMangaDexRemainSeparateAcrossRestartAndNormalScan() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString db = temp.filePath(QStringLiteral("profile/index.db"));
        const QString root = normalizeWinPath(temp.filePath(QStringLiteral("Downloads")));
        const QString ordinary = normalizeWinPath(temp.filePath(QStringLiteral("Library")));
        const QString output = normalizeWinPath(temp.filePath(QStringLiteral("Output")));
        QVERIFY(QDir().mkpath(root));
        QVERIFY(QDir().mkpath(ordinary));
        QVERIFY(QDir().mkpath(output));
        putFile(winJoinPath(ordinary, QStringLiteral("001.png")), imageBytes(5));
        const auto galleryXml = QStringLiteral(
            "<ComicInfo><Title>Moon Garden</Title><Series>Summer Festival</Series>"
            "<Writer>Aki Mori</Writer><PageCount>1</PageCount><Web>%1</Web>"
            "<Notes>Downloaded with ExManga Harvester Studio v2.3.0 (GID: 123456)</Notes>"
            "</ComicInfo>").arg(galleryUrl).toUtf8();
        const auto chapterXml = QStringLiteral(
            "<ComicInfo><Title>Bus Stop</Title><Series>After Rain</Series><Number>7</Number>"
            "<Web>%1</Web><PageCount>1</PageCount><ScanInformation>%2</ScanInformation>"
            "<AlternateSeries>雨のあと</AlternateSeries>"
            "<Notes>Downloaded with ExManga Harvester Studio v2.3.0 (MangaDex: %3)</Notes>"
            "</ComicInfo>").arg(chapterUrl, groups, chapterId).toUtf8();
        writeArchive(winJoinPath(root, QStringLiteral("Moon Garden.cbz")), 12, galleryXml);
        writeArchive(winJoinPath(root, QStringLiteral("Ch. 7.zip")), 13, chapterXml);
        const QString md = QStringLiteral("md:") + chapterId;
        QString savedUid;
        {
            Store store(db);
            DownloadMonitor state;
            QVERIFY(pollDownloads(state, store, {root}).pending);
            QVERIFY(store.items().empty());
            const auto report = pollDownloads(state, store, {root});
            QVERIFY2(report.review.isEmpty(), qPrintable(report.review.join('\n')));
            QCOMPARE(report.ready.size(), 2);
            const auto items = byPublication(store.items());
            QCOMPARE(items.size(), 2);
            const auto gallery = items.value(QStringLiteral("gid:123456"));
            QCOMPARE(gallery.title, QStringLiteral("Moon Garden"));
            QCOMPARE(gallery.comicInfo().series, QStringLiteral("Summer Festival"));
            QCOMPARE(classifyXmlMetadata(gallery.comicInfo()), XmlMetadataKind::Gallery);
            QCOMPARE(gallery.comicInfo().urls, QStringList{galleryUrl});
            const auto chapter = items.value(md);
            QCOMPARE(chapter.title, QStringLiteral("After Rain"));
            QCOMPARE(chapter.number, QStringLiteral("7"));
            QCOMPARE(chapter.translator, groups);
            QCOMPARE(chapter.comicInfo().title, QStringLiteral("Bus Stop"));
            QCOMPARE(chapter.comicInfo().alternateSeries, QStringLiteral("雨のあと"));
            QCOMPARE(chapter.comicInfo().urls, QStringList{chapterUrl});
            QVERIFY(chapter.comicInfo().notes.contains(chapterId));
            savedUid = chapter.uid;
            QVERIFY(!savedUid.isEmpty());
            const JsonObject fields{{QStringLiteral("title"), QStringLiteral("После дождя")},
                                    {QStringLiteral("translator"), QStringLiteral("Моя правка")}};
            store.decide(QStringLiteral("edit"), savedUid,
                         JsonValue(JsonObject{{QStringLiteral("digest"), chapter.digest},
                                              {QStringLiteral("fields"), fields}}));

            // Manager's own publication ID is absent from the original ComicInfo.xml.
            auto series = customSeries(QStringLiteral("Books"), QStringLiteral("Aki"), {gallery, chapter});
            checkSources(makePlan(series, {root}, output, QStringLiteral("Books")), {}, {}, true);
        }
        Store reopened(db);
        ScanOptions options;
        options.previous = reopened.items();
        reopened.saveScan(scanLibrary({ordinary}, options));
        QCOMPARE(reopened.items().size(), std::size_t{3});
        DownloadMonitor restarted;
        pollDownloads(restarted, reopened, {root});
        pollDownloads(restarted, reopened, {root});
        QCOMPARE(reopened.items().size(), std::size_t{3});
        const auto visible = byPublication(applyEffectiveItems(reopened.items(), reopened.decisions()));
        QCOMPARE(visible.value(md).uid, savedUid);
        QCOMPARE(visible.value(md).title, QStringLiteral("После дождя"));
        QCOMPARE(visible.value(md).translator, QStringLiteral("Моя правка"));
        QCOMPARE(visible.value(md).comicInfo().scanInformation, groups);
        QCOMPARE(visible.value(QStringLiteral("gid:123456")).comicInfo().urls, QStringList{galleryUrl});
    }

    void legacyHarvesterGalleryNumbersAreNotAuthors() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        Store store(temp.filePath(QStringLiteral("profile/index.db")));
        const QString root = normalizeWinPath(temp.filePath(QStringLiteral("Downloads")));
        const QString folder = winJoinPath(root, QStringLiteral("654321_Garden"));
        QVERIFY(QDir().mkpath(folder));
        putFile(winJoinPath(folder, QStringLiteral("001.png")), imageBytes(16));
        putFile(winJoinPath(folder, QStringLiteral(".complete")), "1");
        writeArchive(winJoinPath(root, QStringLiteral("[123456] Night.cbz")), 18);
        DownloadMonitor state;
        pollDownloads(state, store, {root});
        pollDownloads(state, store, {root});
        const auto items = byPublication(store.items());
        QCOMPARE(items.size(), 2);
        const auto book = items.value(QStringLiteral("gid:123456"));
        QVERIFY(book.isArchive);
        QCOMPARE(book.title, QStringLiteral("Night"));
        QVERIFY(book.author.isEmpty());
        const auto loose = items.value(QStringLiteral("gid:654321"));
        QVERIFY(!loose.isArchive);
        QCOMPARE(loose.title, QStringLiteral("Garden"));
        QVERIFY(loose.author.isEmpty());
    }

    void contradictoryIdsAndDifferentKindsOfPartialDownloadsStaySeparate() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        Store store(temp.filePath(QStringLiteral("profile/index.db")));
        const QString root = normalizeWinPath(temp.filePath(QStringLiteral("Downloads")));
        QVERIFY(QDir().mkpath(root));
        const QByteArray xml = "<ComicInfo><PageCount>1</PageCount>"
                               "<Notes>Downloaded with ExManga Harvester Studio v2.3.0 (GID: 654321)</Notes>"
                               "</ComicInfo>";
        writeArchive(winJoinPath(root, QStringLiteral("[123456] Conflict.cbz")), 21, xml);
        writeArchive(winJoinPath(root, QStringLiteral("Night_part1.cbz")), 22, xml);
        writeArchive(winJoinPath(root, QStringLiteral("Night_p1-2.cbz")), 23, xml);
        DownloadMonitor monitor;
        pollDownloads(monitor, store, {root});
        const auto report = pollDownloads(monitor, store, {root});
        QCOMPARE(report.review.size(), 3);
        QVERIFY(!report.review.filter(QStringLiteral("Conflict")).isEmpty());
        QVERIFY(!report.review.filter(QStringLiteral("часть"), Qt::CaseInsensitive).isEmpty());
        QVERIFY(!report.review.filter(QStringLiteral("диапазон"), Qt::CaseInsensitive).isEmpty());
        QVERIFY(store.items().empty());
    }
};

QTEST_GUILESS_MAIN(ImportI02Test)
#include "test_import_i02.moc"
