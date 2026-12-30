#include "core/builder.hpp"
#include "core/diagnostics.hpp"
#include "core/planner.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"

#include <QBuffer>
#include <QColor>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <zlib.h>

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

void writeStoredZip(const QString& zipPath, const QList<QPair<QString, QByteArray>>& entries) {
    QDir().mkpath(QFileInfo(zipPath).absolutePath());
    QFile out(zipPath);
    QVERIFY2(out.open(QIODevice::WriteOnly | QIODevice::Truncate), qPrintable(zipPath));

    QByteArray central;
    QDataStream cdStream(&central, QIODevice::WriteOnly);
    cdStream.setByteOrder(QDataStream::LittleEndian);

    QDataStream fileStream(&out);
    fileStream.setByteOrder(QDataStream::LittleEndian);

    for (const auto& pair : entries) {
        const QByteArray nameUtf8 = pair.first.toUtf8();
        const QByteArray& data = pair.second;
        const quint32 crc = static_cast<quint32>(
            crc32(0L, reinterpret_cast<const Bytef*>(data.constData()), static_cast<uInt>(data.size())));
        const quint32 localOffset = static_cast<quint32>(out.pos());
        const quint32 sz = static_cast<quint32>(data.size());

        fileStream << quint32(0x04034b50) << quint16(20) << quint16(0x0800) << quint16(0)
                   << quint16(0) << quint16(0) << crc << sz << sz
                   << quint16(nameUtf8.size()) << quint16(0);
        out.write(nameUtf8);
        out.write(data);

        cdStream << quint32(0x02014b50) << quint16(20) << quint16(20) << quint16(0x0800)
                 << quint16(0) << quint16(0) << quint16(0) << crc << sz << sz
                 << quint16(nameUtf8.size()) << quint16(0) << quint16(0)
                 << quint16(0) << quint16(0) << quint32(0) << localOffset;
        cdStream.writeRawData(nameUtf8.constData(), static_cast<int>(nameUtf8.size()));
    }

    const quint32 cdOffset = static_cast<quint32>(out.pos());
    out.write(central);
    const quint32 cdSize = static_cast<quint32>(central.size());

    fileStream << quint32(0x06054b50) << quint16(0) << quint16(0)
               << quint16(entries.size()) << quint16(entries.size())
               << cdSize << cdOffset << quint16(0);
    out.close();
}

}  // namespace

class BuilderCopyE02Test : public QObject {
    Q_OBJECT

private slots:
    void mixed_folders_and_archives_copy_exact_names_bytes_sha256_and_independence() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = winJoinPath(tmp.path(), QStringLiteral("library"));
        const QString out = winJoinPath(tmp.path(), QStringLiteral("output"));
        const QString dbPath = winJoinPath(winJoinPath(tmp.path(), QStringLiteral("data")),
                                           QStringLiteral("test.db"));
        QDir().mkpath(lib);
        QDir().mkpath(out);
        Store store(dbPath);

        const QByteArray p1Bytes = makeImageBytes(Qt::red, "PNG");
        const QByteArray p2Bytes = makeImageBytes(Qt::darkRed, "JPG");
        const QByteArray p3Bytes = makeImageBytes(Qt::green, "PNG");
        const QByteArray p4Bytes = makeImageBytes(Qt::blue, "WEBP");

        const QString ch1 = winJoinPath(winJoinPath(lib, QStringLiteral("Mixed")), QStringLiteral("01"));
        writeFileBytes(winJoinPath(ch1, QStringLiteral("10.JPG")), p2Bytes);
        writeFileBytes(winJoinPath(ch1, QStringLiteral("2.png")), p1Bytes);

        const QString ch2 = winJoinPath(winJoinPath(lib, QStringLiteral("Mixed")), QStringLiteral("02.cbz"));
        writeStoredZip(ch2, {
            {QStringLiteral("001.png"), p3Bytes},
            {QStringLiteral("002.webp"), p4Bytes},
        });

        ScanOptions sopts;
        sopts.target = out;
        const ScanReport rep = scanLibrary({lib}, sopts);
        store.saveScan(rep);
        const auto active = store.active();
        Series s = groupSeries(rep.items, store.decisions(), &active).at(0);

        PlanOptions po;
        po.authorFolder = QStringLiteral("Аки Мори");
        JsonObject plan = makePlan(s, {lib}, out, QStringLiteral("Mixed"), po);

        QStringList progressPhases;
        const StagedCopyResult staged = stagePlanPages(
            plan,
            [&](int cur, int total, const QString& label) {
                progressPhases.append(QStringLiteral("%1/%2:%3").arg(cur).arg(total).arg(label));
            });

        QCOMPARE(progressPhases.size(), 4);
        QCOMPARE(progressPhases.last(), QStringLiteral("4/4:Копирование"));

        // Verify exact output names, bytes, SHA-256, and checkOutput on staged dir
        checkOutput(plan, staged.newDir);
        QCOMPARE(readAllBytes(winJoinPath(staged.newDir, QStringLiteral("0001.png"))), p1Bytes);
        QCOMPARE(readAllBytes(winJoinPath(staged.newDir, QStringLiteral("0002.JPG"))), p2Bytes);
        QCOMPARE(readAllBytes(winJoinPath(staged.newDir, QStringLiteral("0003.png"))), p3Bytes);
        QCOMPARE(readAllBytes(winJoinPath(staged.newDir, QStringLiteral("0004.webp"))), p4Bytes);

        // Verify physical independence (not hardlinked; mutating staged copy never alters source)
        const FileIdentity srcId = fileId(winJoinPath(ch1, QStringLiteral("2.png")));
        const FileIdentity dstId = fileId(winJoinPath(staged.newDir, QStringLiteral("0001.png")));
        QVERIFY(srcId != dstId);
        QCOMPARE(lstatWin(winJoinPath(ch1, QStringLiteral("2.png"))).linkCount, quint32(1));
        QCOMPARE(lstatWin(winJoinPath(staged.newDir, QStringLiteral("0001.png"))).linkCount, quint32(1));

        // Cleanup removes only staged temporary entries
        discardTemporary(staged.created);
        QVERIFY(!QDir(staged.stageDir).exists());
        QVERIFY(!QDir(winJoinPath(out, QStringLiteral("Аки Мори"))).exists());
        // Originals remain untouched
        QCOMPARE(readAllBytes(winJoinPath(ch1, QStringLiteral("2.png"))), p1Bytes);
    }

    void cancel_removes_only_own_temporary_files_and_protects_foreign_objects() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = winJoinPath(tmp.path(), QStringLiteral("library"));
        const QString out = winJoinPath(tmp.path(), QStringLiteral("output"));
        const QString dbPath = winJoinPath(winJoinPath(tmp.path(), QStringLiteral("data")),
                                           QStringLiteral("test.db"));
        QDir().mkpath(lib);
        QDir().mkpath(out);
        Store store(dbPath);

        // Pre-existing foreign file & folder in output MUST NOT be touched on cancel
        const QString foreignFile = winJoinPath(out, QStringLiteral("keep.txt"));
        writeFileBytes(foreignFile, QByteArray("foreign-data"));
        const QString existingAuthor = winJoinPath(out, QStringLiteral("ExistingAuthor"));
        QDir().mkpath(existingAuthor);
        const QString existingNote = winJoinPath(existingAuthor, QStringLiteral("notes.txt"));
        writeFileBytes(existingNote, QByteArray("author-note"));

        const QString ch1 = winJoinPath(winJoinPath(lib, QStringLiteral("Sea")), QStringLiteral("01"));
        const QString ch2 = winJoinPath(winJoinPath(lib, QStringLiteral("Sea")), QStringLiteral("02"));
        writeFileBytes(winJoinPath(ch1, QStringLiteral("1.png")), makeImageBytes(Qt::red));
        writeFileBytes(winJoinPath(ch1, QStringLiteral("2.png")), makeImageBytes(Qt::blue));
        writeFileBytes(winJoinPath(ch2, QStringLiteral("1.png")), makeImageBytes(Qt::green));

        ScanOptions sopts;
        sopts.target = out;
        const ScanReport rep = scanLibrary({lib}, sopts);
        store.saveScan(rep);
        const auto active = store.active();
        Series s = groupSeries(rep.items, store.decisions(), &active).at(0);

        PlanOptions po;
        po.authorFolder = QStringLiteral("ExistingAuthor");
        JsonObject plan = makePlan(s, {lib}, out, QStringLiteral("Sea"), po);

        bool cancelled = false;
        try {
            (void)stagePlanPages(
                plan,
                [](int cur, int, const QString& label) {
                    if (label == QStringLiteral("Копирование") && cur == 2) {
                        throw mma::diag::CancelledError();
                    }
                });
        } catch (const mma::diag::CancelledError&) {
            cancelled = true;
        }
        QVERIFY(cancelled);

        // All our .mma-* stage files/folders are gone
        const QString stageDir = winJoinPath(existingAuthor,
                                             QStringLiteral(".mma-") + plan.value(QStringLiteral("id")).toString());
        QVERIFY(!QDir(stageDir).exists());
        // Pre-existing author dir & foreign files are completely untouched!
        QVERIFY(QDir(existingAuthor).exists());
        QCOMPARE(readAllBytes(existingNote), QByteArray("author-note"));
        QCOMPARE(readAllBytes(foreignFile), QByteArray("foreign-data"));

        // Also test ownership protection in discardTemporary: if a file is replaced by a foreign file
        // with a different FileIdentity, discardTemporary MUST leave the foreign file untouched!
        const QString foreignSwapDir = winJoinPath(out, QStringLiteral("swap_test"));
        QDir().mkpath(foreignSwapDir);
        const QString targetPath = winJoinPath(foreignSwapDir, QStringLiteral("temp.bin"));
        writeFileBytes(targetPath, QByteArray("ours"));
        const FileIdentity oldOwner = fileId(targetPath);
        QVERIFY(QFile::remove(targetPath));
        writeFileBytes(targetPath, QByteArray("foreign-replacement"));
        const FileIdentity newOwner = fileId(targetPath);
        if (oldOwner != newOwner) {
            discardTemporary({CreatedEntry{targetPath, oldOwner, false}});
            QVERIFY(QFile::exists(targetPath));
            QCOMPARE(readAllBytes(targetPath), QByteArray("foreign-replacement"));
        }
    }
};

QTEST_MAIN(BuilderCopyE02Test)
#include "test_builder_copy_e02.moc"
