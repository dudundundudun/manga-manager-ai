#include "core/diagnostics.hpp"
#include "core/pdf_export.hpp"
#include "core/scanner.hpp"
#include "ui/main_window.hpp"
#include "ui/ready_view.hpp"

#include <QBuffer>
#include <QImageReader>
#include <QProcess>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>

using namespace mma::core;

namespace {

QByteArray readFile(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

void writeFile(const QString& path, const QByteArray& data) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
    QCOMPARE(file.write(data), data.size());
}

struct Book {
    QTemporaryDir temp;
    const QString src = normalizeWinPath(temp.filePath("src"));
    const QString chapter = winJoinPath(src, "Ch 1");
    const QString target = normalizeWinPath(temp.filePath("out"));
    const QString dest = winJoinPath(target, QStringLiteral("Лист"));
    const QString pdf = dest + ".pdf";

    Book() {
        if (!temp.isValid() || !QDir().mkpath(chapter) || !QDir().mkpath(target))
            throw std::runtime_error("Cannot create temporary book");
    }

    JsonObject publishBook(Store& store, bool cbz = false) const {
        const auto scan = scanLibrary({src});
        store.saveScan(scan);
        Series series = customSeries(QStringLiteral("Лист"), "Aki", scan.items, "pdf-k02");
        PlanOptions options;
        options.exportComicInfo = true;
        if (cbz) {
            options.archive = ".cbz";
            options.archiveOnly = true;
        }
        return publish(store, makePlan(series, {src}, target, winFileName(dest), options));
    }

    bool hasTemp() const {
        return !QDir(target).entryList({"*.tmp"}, QDir::Files | QDir::Hidden).isEmpty();
    }
};

QByteArray jpegWithOrientation(int orientation) {
    QImage image(64, 48, QImage::Format_RGB32);
    const QColor colors[] = {Qt::red, Qt::green, Qt::blue, Qt::yellow};
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
            image.setPixelColor(x, y, colors[(y >= 24 ? 2 : 0) + (x >= 32 ? 1 : 0)]);
    QByteArray jpeg;
    QBuffer out(&jpeg);
    out.open(QIODevice::WriteOnly);
    if (!image.save(&out, "JPEG", 98)) return {};
    // APP1 with one little-endian TIFF Orientation tag.
    QByteArray exif = QByteArray::fromHex("ffe1002245786966000049492a000800000001001201030001000000");
    exif.append(static_cast<char>(orientation)).append(7, '\0');
    return jpeg.insert(2, exif);
}

QByteArray inflateStream(const QByteArray& pdf, const QByteArray& marker, int expectedSize) {
    const auto at = pdf.indexOf(marker);
    if (at < 0) return {};
    const auto start = pdf.indexOf("\nstream\n", at) + 8;
    const auto end = pdf.indexOf("\nendstream", start);
    if (start < 8 || end <= start) return {};
    QByteArray size(4, '\0');
    qToBigEndian<quint32>(static_cast<quint32>(expectedSize), size.data());
    return qUncompress(size + pdf.mid(start, end - start));
}

// Optional independent renderer. Normal CTest needs no external PDF software.
void renderPages(const Book& book) {
    QProcess render;
    render.start(qEnvironmentVariable("MMA_K02_PDFTOPPM"), {"-r", "72", book.pdf, book.temp.filePath("page")});
    QVERIFY(render.waitForFinished(20000));
    QCOMPARE(render.exitCode(), 0);
    const auto errors = render.readAllStandardError();
    QVERIFY2(errors.isEmpty(), errors.constData());
}

void checkXref(const QByteArray& pdf) {
    QVERIFY(pdf.startsWith("%PDF-1.7"));
    QVERIFY(pdf.endsWith("%%EOF\n"));
    const auto xref = pdf.mid(pdf.lastIndexOf("startxref\n") + 10).split('\n').first().toLongLong();
    const auto lines = pdf.mid(xref).split('\n');
    QCOMPARE(lines.first(), "xref");
    const int count = lines.at(1).split(' ').last().toInt();
    QVERIFY(count > 4 && lines.size() > count + 2);
    for (int i = 1; i < count; ++i) {
        const auto offset = lines.at(i + 2).left(10).toLongLong();
        QVERIFY(QByteArrayView(pdf).sliced(offset).startsWith(QByteArray::number(i) + " 0 obj\n"));
    }
}

}  // namespace

class PdfExportK02 : public QObject {
    Q_OBJECT

private slots:
    void jpegExifAllEightAndPageMap() {
        Book book;
        Store store(book.temp.filePath("profile/index.db"));
        QList<QByteArray> originals;
        QList<QImage> expected;
        for (int n = 1; n <= 8; ++n) {
            // Natural order crosses the 9 -> 10 boundary.
            const auto file = winJoinPath(book.chapter, QString::number(n + 2) + ".jpg");
            originals << jpegWithOrientation(n);
            QVERIFY(!originals.last().isEmpty());
            writeFile(file, originals.last());
            QImageReader reader(file);
            reader.setAutoTransform(true);
            expected << reader.read();
            QCOMPARE(expected.last().size(), n <= 4 ? QSize(64, 48) : QSize(48, 64));
        }
        const JsonObject plan = book.publishBook(store);
        int steps = 0;
        exportPublishedPdf(plan, book.pdf, [&](int i, int total, const QString&) {
            QCOMPARE(i, ++steps);
            QCOMPARE(total, 8);
        });
        QCOMPARE(steps, 8);
        const auto pdf = readFile(book.pdf);
        checkXref(pdf);
        QCOMPARE(pdf.count("/Filter /DCTDecode"), 8);
        QCOMPARE(pdf.count("/MediaBox [0 0 64 48]"), 4);
        QCOMPARE(pdf.count("/MediaBox [0 0 48 64]"), 4);
        qsizetype index = 0;
        for (const auto& jpeg : originals) {
            index = pdf.indexOf(jpeg, index);
            QVERIFY(index >= 0);
            index += jpeg.size();
        }
        checkOutput(plan, book.dest);
        QVERIFY(!book.hasTemp());

        if (qEnvironmentVariableIsEmpty("MMA_K02_PDFTOPPM")) return;
        renderPages(book);
        for (int i = 0; i < expected.size(); ++i) {
            const QImage actual(book.temp.filePath(QString("page-%1.ppm").arg(i + 1)));
            QCOMPARE(actual.size(), expected.at(i).size());
            for (int y : {10, actual.height() - 10}) {
                for (int x : {10, actual.width() - 10}) {
                    const auto a = actual.pixelColor(x, y);
                    const auto b = expected.at(i).pixelColor(x, y);
                    QVERIFY2(qAbs(a.red() - b.red()) + qAbs(a.green() - b.green()) + qAbs(a.blue() - b.blue()) < 10,
                             qPrintable(QString("EXIF %1, %2,%3: %4 vs %5").arg(i + 1).arg(x).arg(y).arg(a.name(), b.name())));
                }
            }
        }
        qInfo("Poppler verified 8 orientations and 32 corners");
    }

    void pngDirectAlphaAndBmpFromOfflineCbz() {
        Book book;
        mma::ui::MainWindow window(book.temp.filePath("profile"), false);
        QVERIFY(window.hasOpenProfile());
        auto* ready = window.readyView();
        QVERIFY(!ready->pdfButton()->isEnabled());
        QImage gray(11, 17, QImage::Format_Grayscale16);
        gray.fill(QColor::fromRgba64(30001, 30001, 30001, 65535));
        const auto pngPath = winJoinPath(book.chapter, "2.png");
        QVERIFY(gray.save(pngPath));
        const auto png = readFile(pngPath);
        QImage rgba(3, 2, QImage::Format_RGBA8888);
        rgba.fill(QColor(31, 128, 227, 90));
        QVERIFY(rgba.save(winJoinPath(book.chapter, "10.png")));
        const QString second = winJoinPath(book.src, "Ch 2");
        QVERIFY(QDir().mkpath(second));
        QImage bmp(5, 4, QImage::Format_RGB32);
        bmp.fill(QColor(2, 95, 126));
        QVERIFY(bmp.save(winJoinPath(second, "1.bmp")));

        const auto plan = book.publishBook(*window.store(), true);
        QVERIFY(!QDir(book.dest).exists());
        QVERIFY(QDir(book.src).rename(book.src, book.src + "-offline"));
        window.refreshFromStore();
        QVERIFY(ready->pdfButton()->isEnabled());
        QVERIFY(window.exportReadyPdf(*ready->currentPlan(), book.pdf));
        QVERIFY(window.waitForTasks(10000));
        QVERIFY2(window.lastWorkerError().isEmpty(), qPrintable(window.lastWorkerError()));
        const auto pdf = readFile(book.pdf);
        checkXref(pdf);
        QVERIFY(pdf.contains("/Count 3 "));
        QVERIFY(pdf.contains("/Predictor 15 /Colors 1 /BitsPerComponent 16 /Columns 11"));
        const auto offset = png.indexOf("IDAT");
        QVERIFY(offset > 4);
        const auto len = qFromBigEndian<quint32>(png.constData() + offset - 4);
        QVERIFY(pdf.contains(png.mid(offset + 4, len)));
        QCOMPARE(inflateStream(pdf, "/Width 3 /Height 2 /BitsPerComponent 8 /ColorSpace /DeviceGray", 6),
                 QByteArray(6, char(90)));
        QCOMPARE(inflateStream(pdf, "/SMask ", 18), QByteArray::fromHex("1f80e3").repeated(6));
        QCOMPARE(inflateStream(pdf, "/Width 5 /Height 4", 60), QByteArray::fromHex("025f7e").repeated(20));
        QVERIFY(pdf.indexOf("/Width 11 ") < pdf.indexOf("/Width 3 "));
        QVERIFY(pdf.indexOf("/Width 3 ") < pdf.indexOf("/Width 5 "));
        checkOutput(plan, book.dest);
        QVERIFY(!book.hasTemp());
        if (qEnvironmentVariableIsEmpty("MMA_K02_PDFTOPPM")) return;
        renderPages(book);
        const QImage grayPage(book.temp.filePath("page-1.ppm"));
        const QImage alphaPage(book.temp.filePath("page-2.ppm"));
        const QImage bmpPage(book.temp.filePath("page-3.ppm"));
        QCOMPARE(grayPage.size(), gray.size());
        QCOMPARE(alphaPage.size(), rgba.size());
        QCOMPARE(bmpPage.size(), bmp.size());
        QVERIFY(qAbs(grayPage.pixelColor(5, 5).red() - 117) <= 1);
        const auto composited = alphaPage.pixelColor(1, 1);
        QVERIFY(qAbs(composited.red() - 176) <= 1);
        QVERIFY(qAbs(composited.green() - 210) <= 1);
        QVERIFY(qAbs(composited.blue() - 245) <= 1);
        QCOMPARE(bmpPage.pixelColor(2, 2), QColor(2, 95, 126));
        qInfo("Poppler verified 16-bit PNG, alpha mask and BMP in chapter order");
    }

    void cancelledChangedAndConflictingTargets() {
        Book book;
        Store store(book.temp.filePath("profile/index.db"));
        for (int n = 1; n <= 2; ++n) {
            writeFile(winJoinPath(book.chapter, QString::number(n) + ".jpg"), jpegWithOrientation(n));
        }
        const auto plan = book.publishBook(store);
        using mma::diag::AppError;
        using mma::diag::CancelledError;
        QVERIFY_THROWS_EXCEPTION(AppError, exportPublishedPdf(plan, winJoinPath(book.dest, "extra.pdf")));
        QVERIFY_THROWS_EXCEPTION(AppError, exportPublishedPdf(plan, winJoinPath(book.src, "extra.pdf")));
        QVERIFY_THROWS_EXCEPTION(AppError, exportPublishedPdf(plan, book.dest + ".zip"));
        auto invalid = plan;
        invalid.insert("title", JsonValue(QStringLiteral("Changed")));
        QVERIFY_THROWS_EXCEPTION(AppError, exportPublishedPdf(invalid, book.pdf));

        int completed = 0;
        QVERIFY_THROWS_EXCEPTION(CancelledError,
            exportPublishedPdf(plan, book.pdf, [&](int i, int, const QString&) { completed = i; },
                               [&]() { if (completed) throw CancelledError(); }));
        QCOMPARE(completed, 1);
        QVERIFY(!QFile::exists(book.pdf));
        QVERIFY(!book.hasTemp());

        // A foreign file appears after preflight but just before commit.
        QVERIFY_THROWS_EXCEPTION(AppError, exportPublishedPdf(plan, book.pdf,
            [&](int i, int total, const QString&) { if (i == total) writeFile(book.pdf, "foreign"); }));
        QCOMPARE(readFile(book.pdf), "foreign");
        QVERIFY_THROWS_EXCEPTION(AppError, exportPublishedPdf(plan, book.pdf));
        QCOMPARE(readFile(book.pdf), "foreign");
        QVERIFY(!book.hasTemp());
        checkOutput(plan, book.dest);

        const QString another = winJoinPath(book.target, "another.pdf");
        QFile page(winJoinPath(book.dest, "0002.jpg"));
        QVERIFY(page.open(QIODevice::Append));
        QCOMPARE(page.write("!"), 1);
        page.close();
        QVERIFY_THROWS_EXCEPTION(AppError, exportPublishedPdf(plan, another));
        QVERIFY(!QFile::exists(another));
        QVERIFY(!book.hasTemp());
    }

    void staticWebpAndGifOrExplicitAnimationError() {
        // Two 1x1 GIFs with a two-color palette, the second has two frames.
        const auto header = QByteArray::fromHex("47494638396101000100800000000000ffffff");
        const auto frame = QByteArray::fromHex("21f904000a0000002c0000000001000100000202440100");
        for (bool animated : {false, true}) {
            Book book;
            Store store(book.temp.filePath("profile/index.db"));
            QImage image(64, 48, QImage::Format_RGB888);
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x)
                    image.setPixelColor(x, y, QColor(x * 3, y * 5, (x * y) % 255));
            const auto webp = winJoinPath(book.chapter, "1.webp");
            QVERIFY(image.save(webp, "WEBP", 100));
            writeFile(winJoinPath(book.chapter, "2.gif"), header + frame.repeated(animated ? 2 : 1) + ';');
            const auto plan = book.publishBook(store);
            if (animated) {
                try {
                    exportPublishedPdf(plan, book.pdf);
                    QFAIL("Animated page silently reduced to one frame");
                } catch (const mma::diag::AppError& e) {
                    QVERIFY2(QString::fromUtf8(e.what()).contains(QStringLiteral("анимац")), e.what());
                }
                QVERIFY(!QFile::exists(book.pdf));
            } else {
                exportPublishedPdf(plan, book.pdf);
                const auto pdf = readFile(book.pdf);
                QVERIFY(pdf.contains("/Count 2 "));
                QCOMPARE(inflateStream(pdf, "/Width 64 /Height 48", 64 * 48 * 3),
                         QByteArray::fromRawData(reinterpret_cast<const char*>(image.constBits()), image.sizeInBytes()));
                QVERIFY(pdf.contains("/Width 1 /Height 1 "));
            }
            QVERIFY(!book.hasTemp());
        }
    }
};

QTEST_MAIN(PdfExportK02)
#include "test_pdf_export_k02.moc"
