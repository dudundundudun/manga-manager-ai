#include "core/diagnostics.hpp"
#include "core/scanner.hpp"
#include "core/zip_reader.hpp"
#include "ui/reader_session.hpp"
#include "rar5_fixture.hpp"
#include "rar5_compressed_fixture.hpp"
#include "seven_fixture.hpp"

#include <QBuffer>
#include <QCryptographicHash>
#include <QTemporaryDir>
#include <QtTest>

using namespace mma::core;

namespace {
const QString second = QStringLiteral("Глава/2.png");
const QString tenth = QStringLiteral("Глава/10.png");

QByteArray png(Qt::GlobalColor color) {
    QImage img(24, 32, QImage::Format_RGB32);
    img.fill(color);
    QByteArray bytes;
    QBuffer buf(&bytes);
    buf.open(QIODevice::WriteOnly);
    if (!img.save(&buf, "PNG")) return {};
    return bytes;
}

QByteArray storedRar() {
    return k03::rar5({{tenth, png(Qt::blue)}, {second, png(Qt::red)},
                       {"ComicInfo.xml", "<ComicInfo><PageCount>2</PageCount><LanguageISO>RU</LanguageISO></ComicInfo>"}});
}

void writeArchiveFile(const QString& path, const QByteArray& bytes) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
    QCOMPARE(file.write(bytes), bytes.size());
}
}  // namespace

class ArchivesK03 : public QObject {
    Q_OBJECT

private slots:
    void scanReadAndReverse_data() {
        QTest::addColumn<QString>("ext");
        QTest::addColumn<QByteArray>("data");
        QTest::newRow("RAR5 Store") << QString(".rar") << storedRar();
        QTest::newRow("CBR RAR5") << QString(".CBR") << storedRar();
        QTest::newRow("7z solid LZMA2") << QString(".7z") << k03::sevenSolid;
        QTest::newRow("CB7 Copy") << QString(".Cb7") << k03::sevenCopy;
    }

    void scanReadAndReverse() {
        QFETCH(QString, ext);
        QFETCH(QByteArray, data);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto root = normalizeWinPath(dir.path());
        const auto path = winJoinPath(root, QStringLiteral("[Aki] Лист 01") + ext);
        writeArchiveFile(path, data);
        const auto report = scanLibrary({root});
        QVERIFY2(report.errors.isEmpty(), qPrintable(report.errors.join('\n')));
        QCOMPARE(report.items.size(), 1U);
        const auto& book = report.items.front();
        QVERIFY(book.isArchive);
        QVERIFY(book.hashed());
        QVERIFY(!book.xml.empty());
        QCOMPARE(book.pages.size(), 2U);
        QCOMPARE(book.pages[0].name, second);
        QCOMPARE(book.pages[1].name, tenth);
        const auto bytes = readPageBytes(path, second, true);
        QCOMPARE(bytes.size(), book.pages[0].size);
        QCOMPARE(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex(), book.pages[0].digest.toLatin1());
        if (ext == ".rar" || ext == ".CBR") {
            QCOMPARE(book.lang, "RU");
            QCOMPARE(bytes, png(Qt::red));
        }
        mma::ui::ReaderSession session(book, 16384, 1);
        for (const int i : {0, 1, 0}) {
            const auto page = session.loadPageSync(i);
            QVERIFY2(page.ok, qPrintable(page.error));
            QCOMPARE(page.image.size(), QSize(24, 32));
            QCOMPARE(page.image.pixelColor(5, 5), QColor(i ? Qt::blue : Qt::red));
        }
        QCOMPARE(session.archiveOpenCount(), 1);
        session.shutdown();

        ScanOptions fast;
        fast.fast = true;
        auto lazy = scanLibrary({root}, fast);
        QCOMPARE(lazy.items.size(), 1U);
        QVERIFY(!lazy.items.front().hashed());
        QCOMPARE(ensureItemHashes(lazy.items.front()).digest, book.digest);
        ScanOptions cached;
        cached.previous = report.items;
        QCOMPARE(scanLibrary({root}, cached).cached, 2);
        QCOMPARE(QDir(root).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden).size(), 1);
    }

    void rarVariants_data() {
        QTest::addColumn<QByteArray>("data");
        QTest::newRow("RAR5 m1") << k03::rar5Compressed;
        QTest::newRow("legacy RAR Store") << k03::legacyStored;
    }

    void rarVariants() {
        QFETCH(QByteArray, data);
        QTemporaryDir dir;
        const auto path = normalizeWinPath(dir.filePath("compressed.cbr"));
        writeArchiveFile(path, data);
        const auto report = scanLibrary({normalizeWinPath(dir.path())});
        QVERIFY2(report.errors.isEmpty(), qPrintable(report.errors.join('\n')));
        QCOMPARE(report.items.size(), 1U);
        const auto& book = report.items.front();
        QCOMPARE(book.pages.size(), 1U);
        QCOMPARE(book.pages.front().size, 438);
        QCOMPARE(book.pages.front().digest, "e6d229265a97e1b3241635279d31f3162267d24ce4089a5248112104f80252bf");
        const auto image = QImage::fromData(readPageBytes(path, "page.bmp", true));
        QCOMPARE(image.size(), QSize(16, 8));
        QCOMPARE(image.pixelColor(5, 5), QColor(Qt::white));
    }

    void streamingLimitsAndCancellation() {
        QTemporaryDir dir;
        const auto path = normalizeWinPath(dir.filePath("solid.cb7"));
        writeArchiveFile(path, k03::sevenSolid);
        ArchiveReader reader(path);
        QCOMPARE(reader.entries().size(), 3U);
        const auto bytes = reader.readEntryBytes(second);
        QCOMPARE(reader.readEntryPrefix(second, 8), bytes.first(8));
        QVERIFY_THROWS_EXCEPTION(mma::diag::AppError, reader.readEntryBytes(second, 8));
        QVERIFY_THROWS_EXCEPTION(mma::diag::AppError, reader.readEntryBytes("no.png"));
        QByteArray output;
        reader.extractEntry(second, [&](QByteArrayView chunk) { output.append(chunk); });
        QCOMPARE(output, bytes);
        const auto cancel = [] { throw mma::diag::CancelledError(); };
        QVERIFY_THROWS_EXCEPTION(mma::diag::CancelledError, reader.hashEntrySha256(tenth, cancel));
        QVERIFY_THROWS_EXCEPTION(mma::diag::CancelledError, ArchiveReader(path, cancel));
        QCOMPARE(reader.readEntryBytes(second), bytes);
    }

    void rejected_data() {
        QTest::addColumn<QString>("ext");
        QTest::addColumn<QByteArray>("data");
        QTest::addColumn<QString>("reason");
        const auto rar = [](const QString& name) { return k03::rar5({{name, "test"}}); };
        QTest::newRow("parent") << QString(".rar") << rar("../outside.png") << QString("имя");
        QTest::newRow("drive") << QString(".cbr") << rar("C:/test.png") << QString("имя");
        QTest::newRow("absolute") << QString(".cbr") << rar("/root.png") << QString("имя");
        QTest::newRow("ADS") << QString(".rar") << rar("dir/book:stream.png") << QString("имя");
        QTest::newRow("collision") << QString(".rar")
            << k03::rar5({{"1.png", "x"}, {"1.PNG", "y"}}) << QString("Повтор");
        QTest::newRow("split volume") << QString(".cbr") << k03::rar5({{"1.png", "x"}}, true) << QString("том");
        QTest::newRow("symlink") << QString(".cbr")
            << k03::rar5({{"link.png", {}}}, false, QByteArray::fromHex("0905020005782e706e67")) << QString("ссыл");
        QTest::newRow("encrypted 7z") << QString(".cb7") << k03::sevenEncrypted << QString("парол");
        QTest::newRow("encrypted headers") << QString(".7z") << k03::sevenHidden << QString("парол");
        QTest::newRow("wrong signature") << QString(".cbr") << k03::sevenCopy << QString("сигнатур");
        QTest::newRow("truncated 7z") << QString(".cb7") << k03::sevenSolid.first(45) << QString("7z");
        auto corrupt = rar("1.png");
        corrupt[corrupt.indexOf("test")] = 'X';
        QTest::newRow("RAR5 CRC") << QString(".rar") << corrupt << QString("CRC");
        QTest::newRow("RAR5 incomplete") << QString(".rar") << k03::rar5Compressed.chopped(18) << QString("RAR5");
        auto badCopy = k03::sevenCopy;
        const auto pngStart = badCopy.indexOf(QByteArray::fromHex("89504e47"));
        QVERIFY(pngStart > 0);
        badCopy[pngStart] = 'X';
        QTest::newRow("7z Copy CRC") << QString(".7z") << badCopy << QString("7z");
    }

    void rejected() {
        QFETCH(QString, ext);
        QFETCH(QByteArray, data);
        QFETCH(QString, reason);
        QTemporaryDir dir;
        const auto path = normalizeWinPath(dir.filePath("bad" + ext));
        writeArchiveFile(path, data);
        const auto report = scanLibrary({normalizeWinPath(dir.path())});
        QVERIFY(report.items.empty());
        QCOMPARE(report.errors.size(), 1);
        QVERIFY2(report.errors.front().contains(reason, Qt::CaseInsensitive), qPrintable(report.errors.front()));
        if (reason == QStringLiteral("парол")) {
            ScanOptions options;
            options.fast = true;
            const auto quick = scanLibrary({normalizeWinPath(dir.path())}, options);
            QVERIFY(quick.items.empty());
            QCOMPARE(quick.errors.size(), 1);
            QVERIFY(quick.errors.front().contains(reason, Qt::CaseInsensitive));
        }
        QCOMPARE(QDir(dir.path()).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden).size(), 1);
    }
};

QTEST_MAIN(ArchivesK03)
#include "test_archives_k03.moc"
