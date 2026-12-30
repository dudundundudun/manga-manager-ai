#include "core/builder.hpp"
#include "core/diagnostics.hpp"
#include "core/miko_job.hpp"
#include "core/pdf_export.hpp"
#include "core/reading_state.hpp"
#include "core/scanner.hpp"
#include "core/zip_reader.hpp"
#include "core/zip_writer.hpp"
#include "ui/reader_session.hpp"
#include "rar5_compressed_fixture.hpp"
#include "rar5_fixture.hpp"
#include "seven_fixture.hpp"

#include <QBuffer>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

#include <algorithm>

using namespace mma::core;

namespace {

QByteArray readBytes(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

void writeBytes(const QString& path, const QByteArray& bytes) {
    QVERIFY(!bytes.isEmpty());
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
    QCOMPARE(file.write(bytes), bytes.size());
}

QByteArray picture(const char* format, int seed) {
    QImage image(48, 64, QImage::Format_RGB32);
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
            image.setPixelColor(x, y, QColor(seed, x * 4, y * 3));
    QByteArray data;
    QBuffer stream(&data);
    stream.open(QIODevice::WriteOnly);
    if (!image.save(&stream, format, 100)) return {};
    return data;
}

void createInputs(const QString& root) {
    const auto folder = winJoinPath(root, "01");
    QVERIFY(QDir().mkpath(folder));
    writeBytes(winJoinPath(folder, "10.jpg"), picture("JPEG", 100));
    writeBytes(winJoinPath(folder, "2.jpg"), picture("JPEG", 20));
    StoredZipWriter zip(winJoinPath(root, "02.zip"));
    zip.addBytes("10.webp", picture("WEBP", 150));
    zip.addBytes("2.png", picture("PNG", 50));
    zip.finish();
    StoredZipWriter cbz(winJoinPath(root, "03.cbz"));
    cbz.addBytes("10.jpeg", picture("JPEG", 60));
    cbz.addBytes("2.bmp", picture("BMP", 130));
    cbz.finish();
    writeBytes(winJoinPath(root, "04.rar"),
               k03::rar5({{QStringLiteral("Глава/10.png"), picture("PNG", 180)},
                           {QStringLiteral("Глава/2.png"), picture("PNG", 70)}}));
    writeBytes(winJoinPath(root, "05.cbr"), k03::rar5Compressed);
    writeBytes(winJoinPath(root, "06.7z"), k03::sevenSolid);
    writeBytes(winJoinPath(root, "07.cb7"), k03::sevenCopy);
    writeBytes(winJoinPath(root, "08.rar"), k03::legacyStored);
}

// A local stand-in for Miko acknowledges only the prepared page directory.
// The transport never connects to the workstation's real editor.
void checkHandoff(const MikoCopy& copy) {
    const QString token(32, 'a');
    JsonObject request;
    int posts = 0;
    ScopedLocalHttpTransport transport([&](const LoopbackHttpRequest& req) -> LoopbackHttpResponse {
        JsonObject reply;
        if (req.method == "GET" && req.path == "/health") {
            reply = {{"runtime", "rust"}, {"status", "ready"}, {"version", "8.0.0"},
                     {"engines_ready", false}, {"folder_job", JsonObject{{"status", "idle"}}},
                     {"translation_profile", "test"}, {"open_job_v1", true},
                     {"supported_target_langs", JsonArray{"ru", "en", "romaji"}}, {"ocr_capabilities", JsonObject{}}};
        } else if (req.method == "POST" && req.path == "/open_job") {
            ++posts;
            const auto parsed = parseJson(req.body);
            if (!parsed || !parsed->isObject()) return {400, {}, false, {}};
            request = parsed->asObject();
            reply = {{"status", "created"}, {"request_id", request.value(u"request_id")},
                     {"single_use", true}, {"token", token}};
        } else if (req.method == "GET" && req.path == "/open_job/" + token) {
            reply = {{"status", "opened"}, {"request_id", request.value(u"request_id")},
                     {"source_dir", request.value(u"folder_path")}, {"revision", request.value(u"revision")},
                     {"target_lang", request.value(u"target_lang")}};
        } else {
            return {404, {}, false, {}};
        }
        return {200, dumpJsonUtf8(reply), false, {}};
    });
    const auto server = probeMiko(8000);
    const auto job = requestMikoOpening(server, copy, "ru");
    QCOMPARE(posts, 1);
    QCOMPARE(request.size(), 4U);
    QCOMPARE(request.value(u"request_id").toString(), job.nonce);
    QCOMPARE(request.value(u"target_lang").toString(), "ru");
    QCOMPARE(request.value(u"folder_path").toString(), copy.folder);
    QCOMPARE(request.value(u"revision").toString(), copy.revision);
    QVERIFY(confirmMikoOpening(server, job, copy));
}

QString numbered(qsizetype i, const QString& name) {
    return QString("%1.%2").arg(i + 1, 4, 10, QLatin1Char('0')).arg(QFileInfo(name).suffix());
}

void checkPdf(const QString& path, const QList<QByteArray>& pages) {
    const auto pdf = readBytes(path);
    QVERIFY(pdf.startsWith("%PDF-1.7"));
    QCOMPARE(pdf.count("/Type /Page "), pages.size());
    QVERIFY(pdf.endsWith("%%EOF\n"));
    const auto renderer = qEnvironmentVariable("MMA_K04_PDFTOPPM");
    if (renderer.isEmpty()) return;
    const auto prefix = path + "-render";
    QProcess render;
    render.start(renderer, {"-r", "72", path, prefix});
    QVERIFY(render.waitForFinished(20000));
    QCOMPARE(render.exitCode(), 0);
    const auto errors = render.readAllStandardError();
    QVERIFY2(errors.isEmpty(), errors.constData());
    for (qsizetype i = 0; i < pages.size(); ++i) {
        const QImage original = QImage::fromData(pages[i]);
        const QImage rendered(prefix + QString("-%1.ppm").arg(i + 1, 2, 10, QLatin1Char('0')));
        QVERIFY(!rendered.isNull());
        QCOMPARE(rendered.size(), original.size());
        const auto center = original.rect().center();
        const auto a = original.pixelColor(center);
        const auto b = rendered.pixelColor(center);
        QVERIFY2(qAbs(a.red() - b.red()) + qAbs(a.green() - b.green()) + qAbs(a.blue() - b.blue()) <= 12,
                 qPrintable(QString("PDF page %1: %2 vs %3").arg(i + 1).arg(a.name(), b.name())));
    }
    qInfo("Poppler verified dimensions and order of all 14 pages");
}
}  // namespace

class FormatsK04 : public QObject {
    Q_OBJECT

private slots:
    void pipeline_data() {
        QTest::addColumn<QString>("ext");
        QTest::addColumn<bool>("only");
        QTest::newRow("folder") << QString() << false;
        QTest::newRow("folder and zip") << QString(".zip") << false;
        QTest::newRow("folder and cbz") << QString(".cbz") << false;
        QTest::newRow("cbz only") << QString(".cbz") << true;
    }

    void pipeline() {
        QFETCH(QString, ext);
        QFETCH(bool, only);
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = normalizeWinPath(temp.filePath("source"));
        const auto workspace = normalizeWinPath(temp.filePath("Miko"));
        const auto target = normalizeWinPath(temp.filePath("output"));
        QVERIFY(QDir().mkpath(workspace));
        QVERIFY(QDir().mkpath(target));
        createInputs(root);
        ScanOptions scanOptions;
        scanOptions.fast = only;
        auto scan = scanLibrary({root}, scanOptions);
        QVERIFY2(scan.errors.isEmpty(), qPrintable(scan.errors.join('\n')));
        QCOMPARE(scan.items.size(), 8U);
        std::sort(scan.items.begin(), scan.items.end(), [](const Item& a, const Item& b) { return a.path < b.path; });
        QStringList names;
        QList<QByteArray> pages;
        QSet<QString> folders;
        for (auto& item : scan.items) {
            const auto copy = prepareMikoCopy(item, workspace, {root, target});
            QVERIFY(isRelativeTo(copy.folder, workspace));
            QVERIFY(!folders.contains(copy.folder));
            folders.insert(copy.folder);
            verifyMikoCopy(item, copy);
            const auto again = prepareMikoCopy(item, workspace, {root, target});
            QCOMPARE(again.revision, copy.revision);
            const auto manifest = parseJson(readBytes(winJoinPath(winParentPath(copy.folder), "map.json")));
            QVERIFY(manifest && manifest->isObject());
            const auto& map = manifest->asObject();
            QCOMPARE(map.value(u"uid").toString(), item.uid);
            QCOMPARE(map.value(u"revision").toString(), copy.revision);
            const auto records = map.value(u"pages").asArray();
            QCOMPARE(records.size(), item.pages.size());
            QCOMPARE(copy.filenames.size(), qsizetype(item.pages.size()));
            if (item.pages.size() == 2) {
                QCOMPARE(QFileInfo(item.pages[0].name).baseName(), "2");
                QCOMPARE(QFileInfo(item.pages[1].name).baseName(), "10");
            }
            mma::ui::ReaderSession source(item);
            for (std::size_t i = 0; i < item.pages.size(); ++i) {
                const auto& page = item.pages[i];
                const auto bytes = readPageBytes(item.path, page.name, item.isArchive);
                const auto frame = source.loadPageSync(static_cast<int>(i));
                QVERIFY2(frame.ok, qPrintable(frame.error));
                QCOMPARE(frame.image.size(), QImage::fromData(bytes).size());
                const auto flat = numbered(static_cast<qsizetype>(i), page.name);
                QCOMPARE(copy.filenames.at(static_cast<qsizetype>(i)), flat);
                const auto path = winJoinPath(copy.folder, flat);
                QCOMPARE(readBytes(path), bytes);
                const auto& record = records[i].asObject();
                QCOMPARE(record.value(u"original").toString(), page.name);
                QCOMPARE(record.value(u"name").toString(), flat);
                QCOMPARE(record.value(u"sha256").toString(), hashFile(path));
                names.append(numbered(pages.size(), page.name));
                pages.append(bytes);
            }
            source.shutdown();
            checkHandoff(copy);
        }
        QCOMPARE(pages.size(), 14);
        // Reference order from Python 1.8.0 page_sort_key, page_names and builder.pages.
        QCOMPARE(names, QStringLiteral("0001.jpg 0002.jpg 0003.png 0004.webp 0005.bmp 0006.jpeg 0007.png "
                                       "0008.png 0009.bmp 0010.png 0011.png 0012.png 0013.png 0014.bmp").split(' '));
        Store store(temp.filePath("profile/index.db"));
        store.saveScan(scan);
        auto series = customSeries("Leaves", "Aki", scan.items);
        QVERIFY2(series.errors.isEmpty(), qPrintable(series.errors.join('\n')));
        PlanOptions options;
        options.archive = ext;
        options.archiveOnly = only;
        options.exportComicInfo = true;
        const auto plan = makePlan(series, {root}, target, "Leaves", options);
        const auto result = publish(store, plan);
        const auto dest = winJoinPath(target, "Leaves");
        checkOutput(result, dest);
        QCOMPARE(QDir(dest).exists(), !only);
        QCOMPARE(QFile::exists(dest + ".zip"), ext == ".zip");
        QCOMPARE(QFile::exists(dest + ".cbz"), ext == ".cbz");
        if (!only) {
            for (qsizetype i = 0; i < pages.size(); ++i) QCOMPARE(readBytes(winJoinPath(dest, names[i])), pages[i]);
        }
        if (!ext.isEmpty()) {
            ArchiveReader archive(dest + ext);
            QCOMPARE(archive.entries().size(), std::size_t{15});
            for (qsizetype i = 0; i < pages.size(); ++i) {
                QCOMPARE(archive.entries()[std::size_t(i)].name, names[i]);
                QCOMPARE(archive.readEntryBytes(names[i]), pages[i]);
            }
            QCOMPARE(readXmlBytes(archive.readEntryBytes("ComicInfo.xml")).info.pageCount, "14");
        }
        // Both the reader and the PDF exporter must use the published map.
        QVERIFY(QDir().rename(root, root + "-offline"));
        const auto active = store.active().value(series.sid);
        const auto ready = buildPublishedReadableItem(active, !ext.isEmpty());
        QVERIFY(ready.has_value());
        QCOMPARE(ready->chapters.size(), 8U);
        QCOMPARE(ready->readingFromArchive, !ext.isEmpty());
        QCOMPARE(ready->item.pages.size(), std::size_t{14});
        mma::ui::ReaderSession reader(ready->item);
        for (qsizetype i = 0; i < pages.size(); ++i) {
            QCOMPARE(ready->item.pages[std::size_t(i)].name, names[i]);
            const auto frame = reader.loadPageSync(static_cast<int>(i));
            QVERIFY2(frame.ok, qPrintable(frame.error));
            QCOMPARE(frame.image.size(), QImage::fromData(pages[i]).size());
        }
        reader.shutdown();
        exportPublishedPdf(active, dest + ".pdf");
        checkPdf(dest + ".pdf", pages);
        checkOutput(active, dest);
    }

    void unsupportedMikoPageAndCancellationLeaveNoPartialCopy() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = normalizeWinPath(temp.filePath("input"));
        const auto workspace = normalizeWinPath(temp.filePath("Miko"));
        QVERIFY(QDir().mkpath(root));
        QVERIFY(QDir().mkpath(workspace));
        const auto gif = QByteArray::fromHex("47494638396101000100800000000000ffffff"
                                            "21f904000a0000002c00000000010001000002024401003b");
        const auto path = winJoinPath(root, "chapter.cbr");
        writeBytes(path, k03::rar5({{"1.png", picture("PNG", 72)}, {"2.gif", gif}}));
        const auto originalHash = hashFile(path);
        const auto scan = scanLibrary({root});
        QCOMPARE(scan.items.size(), 1U);
        const auto& item = scan.items.front();
        QCOMPARE(item.pages.size(), 2U);
        mma::ui::ReaderSession reader(item);
        QVERIFY(reader.loadPageSync(1).ok);
        reader.shutdown();
        const auto entries = [&] {
            return QDir(workspace).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot);
        };
        QVERIFY_THROWS_EXCEPTION(mma::diag::CancelledError, prepareMikoCopy(item, workspace, {root}, [] {
            throw mma::diag::CancelledError();
        }));
        QVERIFY(entries().isEmpty());
        try {
            prepareMikoCopy(item, workspace, {root});
            QFAIL("Miko silently accepted a GIF");
        } catch (const mma::diag::AppError& e) {
            QVERIFY2(QString::fromUtf8(e.what()).contains("2.gif"), e.what());
        }
        QVERIFY(entries().isEmpty());
        QCOMPARE(hashFile(path), originalHash);
    }
};

QTEST_MAIN(FormatsK04)
#include "test_formats_k04.moc"
