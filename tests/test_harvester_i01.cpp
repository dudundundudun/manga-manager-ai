#include "core/harvester.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"
#include "core/zip_writer.hpp"
#include "ui/main_window.hpp"

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma::core;
using namespace mma::ui;

namespace {

QByteArray png(int width = 16) {
    QImage image(width, 24, QImage::Format_RGB32);
    image.fill(Qt::darkGreen);
    QByteArray bytes;
    QBuffer buffer(&bytes);
    if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG")) qFatal("PNG encode failed");
    return bytes;
}

QByteArray comicInfo(int count) {
    return "<ComicInfo><Title>Moon Garden</Title><PageCount>" + QByteArray::number(count) +
           "</PageCount></ComicInfo>";
}

void putFile(const QString& path, const QByteArray& bytes) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(file.write(bytes), bytes.size());
}

void makeBook(const QString& path, int expected = 1, bool unsafe = false) {
    StoredZipWriter writer(path);
    writer.addBytes(QStringLiteral("001.png"), png());
    if (expected > 0) writer.addBytes(QStringLiteral("ComicInfo.xml"), comicInfo(expected));
    if (unsafe) writer.addBytes(QStringLiteral("../outside.png"), png(20));
    writer.finish();
}

bool hasPath(const QStringList& paths, const QString& expected) {
    for (const QString& path : paths) {
        if (winPathsEqual(path, expected)) return true;
    }
    return false;
}

}  // namespace

class HarvesterI01Test : public QObject {
    Q_OBJECT

private slots:
    void disabledUntilSelectedAndRequiresTwoMatchingSnapshots() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        Store store(temp.filePath(QStringLiteral("profile/test.db")));
        const QString root = normalizeWinPath(temp.filePath(QStringLiteral("Загрузки 日本")));
        const QString folder = winJoinPath(root, QStringLiteral("Garden"));
        QVERIFY(QDir().mkpath(folder));
        putFile(winJoinPath(folder, QStringLiteral("001.png")), png());
        putFile(winJoinPath(folder, QStringLiteral(".complete")), "1");
        DownloadMonitor monitor;
        const auto disabled = pollDownloads(monitor, store, {});
        QVERIFY(!disabled.pending && !disabled.changed && disabled.ready.isEmpty());
        const auto first = pollDownloads(monitor, store, {root});
        QVERIFY(first.pending && first.ready.isEmpty());
        putFile(winJoinPath(folder, QStringLiteral("001.png")), png(180));
        const auto writing = pollDownloads(monitor, store, {root});
        QVERIFY(writing.pending && writing.ready.isEmpty());
        const auto stable = pollDownloads(monitor, store, {root});
        QVERIFY(hasPath(stable.ready, folder));
        QVERIFY(!stable.pending);
        QVERIFY(!pollDownloads(monitor, store, {root}).changed);
    }

    void earlyXmlNeedsExplicitCompletion() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        Store store(temp.filePath(QStringLiteral("profile/test.db")));
        const QString root = normalizeWinPath(temp.filePath(QStringLiteral("downloads")));
        const QString folder = winJoinPath(root, QStringLiteral("Early"));
        QVERIFY(QDir().mkpath(folder));
        putFile(winJoinPath(folder, QStringLiteral("001.png")), png());
        putFile(winJoinPath(folder, QStringLiteral("ComicInfo.xml")), comicInfo(1));
        DownloadMonitor monitor;
        pollDownloads(monitor, store, {root});
        const auto early = pollDownloads(monitor, store, {root});
        QVERIFY(early.ready.isEmpty());
        QVERIFY(!early.review.filter(QStringLiteral("Early")).isEmpty());
        putFile(winJoinPath(folder, QStringLiteral(".complete")), {});
        QVERIFY(pollDownloads(monitor, store, {root}).ready.isEmpty());
        QVERIFY(hasPath(pollDownloads(monitor, store, {root}).ready, folder));
    }

    void dubiousDownloadsStayInReview() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        Store store(temp.filePath(QStringLiteral("profile/test.db")));
        const QString root = normalizeWinPath(temp.filePath(QStringLiteral("downloads")));
        QVERIFY(QDir().mkpath(root));
        const QStringList names{QStringLiteral("Sea_partial_p1-2.cbz"), QStringLiteral("Moon_part1.zip"),
                                QStringLiteral("Sun_p1-2.cbz"), QStringLiteral("Missing.cbz"),
                                QStringLiteral("Traversal.cbz"), QStringLiteral("BrokenCRC.cbz")};
        for (int i = 0; i < 3; ++i) makeBook(winJoinPath(root, names.at(i)));
        makeBook(winJoinPath(root, names.at(3)), 2);
        makeBook(winJoinPath(root, names.at(4)), 1, true);
        const QString broken = winJoinPath(root, names.at(5));
        makeBook(broken);
        QFile archive(broken);
        QVERIFY(archive.open(QIODevice::ReadOnly));
        QByteArray bytes = archive.readAll();
        archive.close();
        const qsizetype offset = bytes.indexOf(png());
        QVERIFY(offset >= 0);
        bytes[offset] = 'X'; // Keep a readable central directory but break the page CRC.
        putFile(broken, bytes);

        DownloadMonitor monitor;
        pollDownloads(monitor, store, {root});
        const auto result = pollDownloads(monitor, store, {root});
        QVERIFY(result.ready.isEmpty());
        for (const QString& name : names) {
            QVERIFY2(!result.review.filter(name).isEmpty(), qPrintable(name));
        }
        QVERIFY(store.items().empty());
        QVERIFY(!QFile::exists(temp.filePath(QStringLiteral("outside.png"))));
    }

    void windowRemembersSelectionAndFindsMissedArchives() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString home = normalizeWinPath(temp.filePath(QStringLiteral("profile")));
        const QString root = normalizeWinPath(temp.filePath(QStringLiteral("downloads")));
        QVERIFY(QDir().mkpath(root));
        const QString first = winJoinPath(root, QStringLiteral("Moon Garden.zip"));
        const QString missed = winJoinPath(root, QStringLiteral("[123456] Night.cbz"));
        {
            MainWindow window(home);
            QVERIFY(window.config().harvesterRoots.isEmpty());
            makeBook(first);
            AppConfig config = window.config();
            config.harvesterRoots = {root};
            window.applyConfig(config);
            QTRY_VERIFY_WITH_TIMEOUT(hasPath(window.downloadReport().ready, first), 15000);
            window.close();
        }
        makeBook(missed, 0);
        MainWindow restarted(home);
        QVERIFY(hasPath(restarted.config().harvesterRoots, root));
        QTRY_VERIFY_WITH_TIMEOUT(hasPath(restarted.downloadReport().ready, missed), 15000);
        AppConfig disabled = restarted.config();
        disabled.harvesterRoots.clear();
        restarted.applyConfig(disabled);
        QVERIFY(restarted.config().harvesterRoots.isEmpty());
        restarted.close();
    }
};

QTEST_MAIN(HarvesterI01Test)
#include "test_harvester_i01.moc"
