#include "core/builder.hpp"
#include "core/diagnostics.hpp"
#include "core/planner.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"
#include "core/zip_reader.hpp"
#include "core/zip_writer.hpp"

#include <QBuffer>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma::core;

namespace {

QByteArray makeImageBytes(const QColor& color, const char* fmt = "PNG", int w = 24, int h = 16) {
    QImage img(w, h, QImage::Format_RGB32);
    img.fill(color);
    QByteArray out;
    QBuffer buf(&out);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, fmt);
    return out;
}

void writeFileBytes(const QString& path, const QByteArray& bytes) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Truncate), qPrintable(path));
    QCOMPARE(f.write(bytes), bytes.size());
}

QByteArray readAllBytes(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return {};
    }
    return f.readAll();
}

}  // namespace

class BuilderArchiveE03Test : public QObject {
    Q_OBJECT

private slots:
    void cbz_zip_and_no_archive_verify_order_crc_stored_content_and_format_switch() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = winJoinPath(tmp.path(), QStringLiteral("library"));
        const QString out = winJoinPath(tmp.path(), QStringLiteral("output"));
        const QString dbPath = winJoinPath(winJoinPath(tmp.path(), QStringLiteral("data")),
                                           QStringLiteral("test.db"));
        QDir().mkpath(lib);
        QDir().mkpath(out);
        Store store(dbPath);

        const QByteArray p1 = makeImageBytes(Qt::red, "PNG");
        const QByteArray p2 = makeImageBytes(Qt::yellow, "JPG");
        const QByteArray p3 = makeImageBytes(Qt::blue, "PNG");

        const QString ch1 = winJoinPath(winJoinPath(lib, QStringLiteral("Sea")), QStringLiteral("01"));
        const QString ch3 = winJoinPath(winJoinPath(lib, QStringLiteral("Sea")), QStringLiteral("03"));
        writeFileBytes(winJoinPath(ch1, QStringLiteral("10.JPG")), p2);
        writeFileBytes(winJoinPath(ch1, QStringLiteral("2.png")), p1);
        writeFileBytes(winJoinPath(ch3, QStringLiteral("1.png")), p3);

        ScanOptions sopts;
        sopts.target = out;
        const ScanReport rep = scanLibrary({lib}, sopts);
        store.saveScan(rep);
        const auto active = store.active();
        Series s = groupSeries(rep.items, store.decisions(), &active).at(0);

        const QStringList expectedOrder = {
            QStringLiteral("0001.png"),
            QStringLiteral("0002.JPG"),
            QStringLiteral("0003.png"),
        };
        const QList<QByteArray> expectedBytes = {p1, p2, p3};

        // Test all three archive modes: .cbz, .zip, "" (no archive)
        for (const QString& ext : {QStringLiteral(".cbz"), QStringLiteral(".zip"), QString()}) {
            PlanOptions po;
            po.archive = ext;
            JsonObject plan = makePlan(s, {lib}, out, QStringLiteral("Sea"), po);

            std::vector<CreatedEntry> created;
            const StagedCopyResult staged = stagePlanPages(plan, {}, {}, &created);
            QStringList progressLabels;
            writeArchive(
                plan, staged.newDir,
                [&](int, int, const QString& label) { progressLabels.append(label); },
                {}, created);

            // Output passes full checkOutput (dir + archive identity & SHA-256)
            checkOutput(plan, staged.newDir);

            if (!ext.isEmpty()) {
                QCOMPARE(progressLabels.size(), 3);
                QCOMPARE(progressLabels.last(), QStringLiteral("Упаковка ") + ext.mid(1).toUpper());

                const QString arcFile = archivePath(staged.newDir, ext);
                QVERIFY(QFile::exists(arcFile));
                QVERIFY(plan.contains(QStringLiteral("archive_id")));
                QVERIFY(!plan.value(QStringLiteral("archive_hash")).toString().isEmpty());

                // Independently verify entries, ZIP_STORED method, CRC-32, and exact bytes via ZipReader
                ZipReader zr(arcFile);
                QCOMPARE(static_cast<int>(zr.entries().size()), expectedOrder.size());
                for (int i = 0; i < expectedOrder.size(); ++i) {
                    const ZipEntryInfo& info = zr.entries()[static_cast<std::size_t>(i)];
                    QCOMPARE(info.name, expectedOrder[i]);
                    QCOMPARE(info.method, quint16(0));  // ZIP_STORED
                    QCOMPARE(zr.readEntryBytes(info.name), expectedBytes[i]);
                }
            } else {
                QVERIFY(progressLabels.isEmpty());
                QVERIFY(!plan.contains(QStringLiteral("archive_id")));
                QVERIFY(!QFile::exists(archivePath(staged.newDir, QStringLiteral(".cbz"))));
                QVERIFY(!QFile::exists(archivePath(staged.newDir, QStringLiteral(".zip"))));
            }

            discardTemporary(created);
            QVERIFY(!QDir(staged.stageDir).exists());
        }
    }

    void refuses_to_overwrite_foreign_archive_and_cleans_up_on_cancel() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = winJoinPath(tmp.path(), QStringLiteral("library"));
        const QString out = winJoinPath(tmp.path(), QStringLiteral("output"));
        const QString dbPath = winJoinPath(winJoinPath(tmp.path(), QStringLiteral("data")),
                                           QStringLiteral("test.db"));
        QDir().mkpath(lib);
        QDir().mkpath(out);
        Store store(dbPath);

        const QString ch1 = winJoinPath(winJoinPath(lib, QStringLiteral("Sky")), QStringLiteral("01"));
        const QString ch2 = winJoinPath(winJoinPath(lib, QStringLiteral("Sky")), QStringLiteral("02"));
        writeFileBytes(winJoinPath(ch1, QStringLiteral("1.png")), makeImageBytes(Qt::red));
        writeFileBytes(winJoinPath(ch2, QStringLiteral("1.png")), makeImageBytes(Qt::green));

        ScanOptions sopts;
        sopts.target = out;
        const ScanReport rep = scanLibrary({lib}, sopts);
        store.saveScan(rep);
        const auto active = store.active();
        Series s = groupSeries(rep.items, store.decisions(), &active).at(0);

        PlanOptions po;
        po.archive = QStringLiteral(".cbz");
        JsonObject plan = makePlan(s, {lib}, out, QStringLiteral("Sky"), po);

        std::vector<CreatedEntry> created;
        const StagedCopyResult staged = stagePlanPages(plan, {}, {}, &created);

        // Pre-place a foreign archive right next to staged.newDir -> writeArchive MUST refuse!
        const QString foreignArc = archivePath(staged.newDir, QStringLiteral(".cbz"));
        writeFileBytes(foreignArc, QByteArray("foreign-archive-bytes"));
        bool threw = false;
        try {
            writeArchive(plan, staged.newDir, {}, {}, created);
        } catch (const mma::diag::AppError& err) {
            threw = (err.typeTag() == "OSError");
        }
        QVERIFY(threw);
        QCOMPARE(readAllBytes(foreignArc), QByteArray("foreign-archive-bytes"));

        // Remove foreign archive and test cancellation mid-packing cleans up partial archive
        QVERIFY(QFile::remove(foreignArc));
        bool cancelled = false;
        try {
            writeArchive(
                plan, staged.newDir,
                [](int cur, int, const QString&) {
                    if (cur == 1) {
                        throw mma::diag::CancelledError();
                    }
                },
                {}, created);
        } catch (const mma::diag::CancelledError&) {
            cancelled = true;
        }
        QVERIFY(cancelled);
        discardTemporary(created);
        QVERIFY(!QFile::exists(foreignArc));
        QVERIFY(!QDir(staged.stageDir).exists());

        // Also verify StoredZipWriter refuses to overwrite an existing file at target path
        const QString destForeign = winJoinPath(out, QStringLiteral("Sky.zip"));
        writeFileBytes(destForeign, QByteArray("keep-my-zip"));
        bool writerRefused = false;
        try {
            StoredZipWriter w(destForeign);
            Q_UNUSED(w);
        } catch (const mma::diag::AppError& err) {
            writerRefused = (err.typeTag() == "OSError");
        }
        QVERIFY(writerRefused);
        QCOMPARE(readAllBytes(destForeign), QByteArray("keep-my-zip"));
    }
};

QTEST_MAIN(BuilderArchiveE03Test)
#include "test_builder_archive_e03.moc"
