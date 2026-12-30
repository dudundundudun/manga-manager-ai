#include "core/diagnostics.hpp"
#include "core/miko_copy.hpp"
#include "core/scanner.hpp"
#include "core/zip_writer.hpp"

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest/QtTest>

using namespace mma::core;

namespace {

QByteArray imageBytes(Qt::GlobalColor color, const char* format = "PNG") {
    QImage image(24, 32, QImage::Format_RGB32);
    image.fill(color);
    QByteArray data;
    QBuffer buffer(&data);
    if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, format)) qFatal("Image encode failed");
    return data;
}

void writeFile(const QString& path, const QByteArray& bytes) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(file.write(bytes), bytes.size());
}

QByteArray contents(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

template<typename Fn>
bool rejected(Fn&& operation) {
    try {
        operation();
    } catch (const mma::diag::AppError&) {
        return true;
    }
    return false;
}

}  // namespace

class MikoCopyI04Test : public QObject {
    Q_OBJECT

private slots:
    void copyFolderAndKeepTranslationAcrossReopeningAndSourceChanges() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = normalizeWinPath(temp.filePath(QStringLiteral("Манга")));
        const auto original = winJoinPath(root, QStringLiteral("夏の雨_RU"));
        const auto workspace = normalizeWinPath(temp.filePath(QStringLiteral("Workspace")));
        QVERIFY(QDir().mkpath(original));
        QVERIFY(QDir().mkpath(workspace));
        const auto input = winJoinPath(original, QStringLiteral("1.png"));
        const auto before = imageBytes(Qt::darkGreen);
        writeFile(input, before);
        const auto scan = scanLibrary({root});
        QCOMPARE(scan.items.size(), std::size_t{1});
        const auto& item = scan.items.front();
        QVERIFY_THROWS_EXCEPTION(mma::diag::CancelledError, prepareMikoCopy(item, workspace, {root}, [] {
            throw mma::diag::CancelledError();
        }));
        QVERIFY(enumerateDirectory(workspace).empty());
        const auto copy = prepareMikoCopy(item, workspace, {root});
        QCOMPARE(copy.uid, item.uid);
        QVERIFY(winPathsEqual(copy.source, original));
        QVERIFY(isRelativeTo(copy.folder, workspace));
        QVERIFY(!isRelativeTo(copy.folder, root));
        QCOMPARE(winFileName(copy.folder), QStringLiteral("pages"));
        QVERIFY(!copy.revision.isEmpty());
        QCOMPARE(copy.filenames, QStringList{QStringLiteral("0001.png")});
        const auto workingPage = winJoinPath(copy.folder, copy.filenames.front());
        QCOMPARE(contents(workingPage), before);
        QVERIFY(lstatWin(input).ino != lstatWin(workingPage).ino);
        const auto mapPath = winJoinPath(winParentPath(copy.folder), QStringLiteral("map.json"));
        const auto mapBytes = contents(mapPath);
        QVERIFY(QJsonDocument::fromJson(mapBytes).isObject());
        QVERIFY(mapBytes.contains(copy.uid.toUtf8()));
        QVERIFY(mapBytes.contains(copy.revision.toUtf8()));
        verifyMikoCopy(item, copy);

        const auto translated = copy.folder + QStringLiteral("_RU");
        QVERIFY(QDir().mkpath(translated));
        const auto result = winJoinPath(translated, copy.filenames.front());
        const auto edited = imageBytes(Qt::blue);
        writeFile(result, edited);
        const auto repeated = prepareMikoCopy(item, workspace, {root});
        QCOMPARE(repeated.folder, copy.folder);
        QCOMPARE(repeated.revision, copy.revision);
        QCOMPARE(contents(result), edited);
        QCOMPARE(contents(input), before);

        writeFile(input, imageBytes(Qt::red));
        QVERIFY(rejected([&] { verifyMikoCopy(item, copy); }));
        ScanOptions options;
        options.previous = scan.items;
        const auto updated = scanLibrary({root}, options);
        QCOMPARE(updated.items.size(), std::size_t{1});
        const auto& changed = updated.items.front();
        QCOMPARE(changed.uid, item.uid);
        QVERIFY(rejected([&] { prepareMikoCopy(changed, workspace, {root}); }));
        QCOMPARE(contents(workingPage), before);
        QCOMPARE(contents(result), edited);
        QCOMPARE(contents(mapPath), mapBytes);
    }

    void archiveFlattensInReaderOrderAndDetectsReplacement() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = normalizeWinPath(temp.filePath(QStringLiteral("Library")));
        const auto workspace = normalizeWinPath(temp.filePath(QStringLiteral("Work")));
        QVERIFY(QDir().mkpath(root));
        QVERIFY(QDir().mkpath(workspace));
        const auto archive = winJoinPath(root, QStringLiteral("Sea_EN.cbz"));
        const auto png = imageBytes(Qt::magenta);
        const auto jpeg = imageBytes(Qt::darkYellow, "JPEG");
        const auto last = imageBytes(Qt::darkBlue);
        StoredZipWriter writer(archive);
        writer.addBytes(QStringLiteral("part10/2.png"), last);
        writer.addBytes(QStringLiteral("part2/10.jpg"), jpeg);
        writer.addBytes(QStringLiteral("part2/2.png"), png);
        writer.finish();
        const auto archiveDigest = hashFile(archive);
        const auto scan = scanLibrary({root});
        QCOMPARE(scan.items.size(), std::size_t{1});
        const auto& item = scan.items.front();
        const auto copy = prepareMikoCopy(item, workspace, {root});
        QCOMPARE(copy.filenames, (QStringList{"0001.png", "0002.jpg", "0003.png"}));
        QCOMPARE(contents(winJoinPath(copy.folder, "0001.png")), png);
        QCOMPARE(contents(winJoinPath(copy.folder, "0002.jpg")), jpeg);
        QCOMPARE(contents(winJoinPath(copy.folder, "0003.png")), last);
        const auto map = contents(winJoinPath(winParentPath(copy.folder), QStringLiteral("map.json")));
        QVERIFY(map.contains("part2/2.png"));
        QVERIFY(map.contains("part2/10.jpg"));
        QVERIFY(map.contains("part10/2.png"));
        verifyMikoCopy(item, copy);
        writeFile(winJoinPath(copy.folder, "0001.png"), last);
        QVERIFY(rejected([&] { verifyMikoCopy(item, copy); }));
        QVERIFY(rejected([&] { prepareMikoCopy(item, workspace, {root}); }));
        QCOMPARE(contents(winJoinPath(copy.folder, "0001.png")), last);
        QCOMPARE(hashFile(archive), archiveDigest);
    }

    void rejectsUnsupportedPageUnsafeZipAndWorkspaceInsideLibrary() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = normalizeWinPath(temp.filePath(QStringLiteral("Library")));
        const auto workspace = normalizeWinPath(temp.filePath(QStringLiteral("Work")));
        const auto chapter = winJoinPath(root, "Chapter");
        const auto nested = winJoinPath(root, "Workspace");
        const auto gif = winJoinPath(root, "Animation");
        QVERIFY(QDir().mkpath(workspace));
        QVERIFY(QDir().mkpath(chapter));
        QVERIFY(QDir().mkpath(nested));
        QVERIFY(QDir().mkpath(gif));
        const auto png = imageBytes(Qt::cyan);
        writeFile(winJoinPath(chapter, "1.png"), png);
        writeFile(winJoinPath(gif, "1.gif"),
                  QByteArray::fromBase64("R0lGODlhAQABAIAAAAAAAP///ywAAAAAAQABAAACAUwAOw=="));
        StoredZipWriter writer(winJoinPath(root, "Unsafe.zip"));
        writer.addBytes("1.png", png);
        writer.addBytes("../outside.png", png);
        writer.finish();
        const auto scan = scanLibrary({root});
        QCOMPARE(scan.items.size(), std::size_t{3});
        for (const auto& item : scan.items) {
            if (winPathsEqual(item.path, chapter)) {
                QVERIFY(rejected([&] { prepareMikoCopy(item, nested, {root}); }));
                auto tooMany = item;
                tooMany.pages.resize(10000, item.pages.front());
                QVERIFY(rejected([&] { prepareMikoCopy(tooMany, workspace, {root}); }));
                auto tooLarge = item;
                tooLarge.pages.front().size = (256LL << 20) + 1;
                QVERIFY(rejected([&] { prepareMikoCopy(tooLarge, workspace, {root}); }));
            } else {
                // The ordinary scanner skips ../ entries. Preparation must recheck the entire archive.
                QVERIFY(rejected([&] { prepareMikoCopy(item, workspace, {root}); }));
            }
        }
        QVERIFY(!QFile::exists(winJoinPath(workspace, "outside.png")));
        QVERIFY(!QFile::exists(winJoinPath(root, "outside.png")));
        QCOMPARE(contents(winJoinPath(chapter, "1.png")), png);
    }

    void limitsDeclaredSizesBeforeExtractingAnyPage() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = normalizeWinPath(temp.filePath(QStringLiteral("Library")));
        const auto workspace = normalizeWinPath(temp.filePath(QStringLiteral("Work")));
        QVERIFY(QDir().mkpath(root));
        QVERIFY(QDir().mkpath(workspace));
        // Tiny ZIPs with exaggerated metadata. No large allocation or inflation is required.
        for (const int count : {1, 16}) {
            const auto archive = winJoinPath(root, QString::number(count) + ".zip");
            StoredZipWriter writer(archive);
            writer.addBytes("1.png", imageBytes(Qt::cyan));
            for (int i = 0; i < count; ++i) writer.addBytes(QString::number(i) + ".txt", "x");
            writer.finish();
            auto bytes = contents(archive);
            const auto signature = QByteArray::fromHex("504b0102");
            qsizetype pos = bytes.indexOf(signature);
            QVERIFY(pos >= 0);
            for (int i = 0; i < count; ++i) {
                pos = bytes.indexOf(signature, pos + 4);
                QVERIFY(pos >= 0 && pos + 28 <= bytes.size());
                const quint32 claimed = (256U << 20) + (count == 1 ? 1U : 0U);
                qToLittleEndian(claimed, bytes.data() + pos + 24);
            }
            writeFile(archive, bytes);
        }
        const auto scan = scanLibrary({root});
        QCOMPARE(scan.items.size(), std::size_t{2});
        for (const auto& item : scan.items) {
            QVERIFY(rejected([&] { prepareMikoCopy(item, workspace, {root}); }));
        }
        QVERIFY(enumerateDirectory(workspace).empty());
    }
};

QTEST_GUILESS_MAIN(MikoCopyI04Test)
#include "test_miko_copy_i04.moc"
