#include "core/harvester.hpp"
#include "core/win_paths.hpp"

#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma::core;

namespace {

const QString chapterId = QStringLiteral("11111111-2222-4333-8444-555555555555");

void createBook(const QString& folder, int width) {
    QVERIFY(QDir().mkpath(folder));
    QImage image(width, 32, QImage::Format_RGB32);
    image.fill(Qt::darkRed);
    QVERIFY(image.save(winJoinPath(folder, QStringLiteral("001.png"))));
    // No .complete marker. Only an accepted event can make this folder ready.
}

QJsonObject query(const QString& eventId, const QString& id, const QString& provider = "gallery") {
    return {{"version", 1}, {"type", "exists"}, {"event_id", eventId},
            {"provider", provider}, {"publication_id", id}};
}

QJsonObject completion(const QString& eventId, const QString& id, const QString& root,
                       const QString& path, const QString& provider = "gallery") {
    auto object = query(eventId, id, provider);
    object.insert("type", "completed");
    object.insert("root", root);
    object.insert("path", path);
    object.insert("expected_pages", 1);
    return object;
}

void sendRequest(const QString& inbox, const QJsonObject& object, QString filename = {}) {
    if (filename.isEmpty()) filename = object.value("event_id").toString();
    QFile file(winJoinPath(inbox, filename + ".request.json"));
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    const auto bytes = QJsonDocument(object).toJson(QJsonDocument::Compact);
    QCOMPARE(file.write(bytes), bytes.size());
}

void checkAnswer(const QString& inbox, const QString& id, bool expected) {
    QFile file(winJoinPath(inbox, id + ".reply.json"));
    QVERIFY2(file.open(QIODevice::ReadOnly), qPrintable(file.fileName()));
    const auto answer = QJsonDocument::fromJson(file.readAll()).object().value("downloaded");
    QVERIFY(answer.isBool());
    QCOMPARE(answer.toBool(), expected);
}

}  // namespace

class EventsI03Test : public QObject {
    Q_OBJECT

private slots:
    void stableDownloadsAndExactQueriesSurviveRepeatedSignals() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString db = temp.filePath(QStringLiteral("profile/test.db"));
        const auto root = normalizeWinPath(temp.filePath(QStringLiteral("downloads")));
        const auto inbox = normalizeWinPath(temp.filePath(QStringLiteral("inbox")));
        QVERIFY(QDir().mkpath(inbox));
        const auto gallery = QStringLiteral("Работы/Moon Garden");
        const auto chapter = QStringLiteral("雨のあと/Chapter 7");
        createBook(QDir(root).filePath(gallery), 16);
        createBook(QDir(root).filePath(chapter), 17);
        const auto first = completion("evt-1", "123456", root, gallery);
        const auto second = completion("evt-2", chapterId, root, chapter, "mangadex");
        QMap<QString, QString> saved;
        {
            Store store(db);
            sendRequest(inbox, first);
            sendRequest(inbox, second);
            DownloadMonitor disabled;
            pollDownloads(disabled, store, {root});
            pollDownloads(disabled, store, {root});
            QVERIFY(store.items().empty());
            store.set(QStringLiteral("harvester_inbox"), inbox);
            DownloadMonitor monitor;
            QVERIFY(pollDownloads(monitor, store, {root}).pending);
            QVERIFY(store.items().empty());
            const auto report = pollDownloads(monitor, store, {root});
            QCOMPARE(report.ready.size(), 2);
            for (const auto& item : store.items()) {
                saved.insert(item.xml.value(QStringLiteral("harvester_id")).toString(), item.uid);
            }
            QCOMPARE(saved.size(), 2);
            QVERIFY(saved.contains(QStringLiteral("gid:123456")));
            QVERIFY(saved.contains(QStringLiteral("md:") + chapterId));
        }

        Store reopened(db);
        sendRequest(inbox, first);
        sendRequest(inbox, second);
        DownloadMonitor restarted;
        pollDownloads(restarted, reopened, {root});
        pollDownloads(restarted, reopened, {root});
        QCOMPARE(reopened.items().size(), std::size_t{2});
        for (const auto& item : reopened.items()) {
            QVERIFY(!item.offline);
            QCOMPARE(item.uid, saved.value(item.xml.value(QStringLiteral("harvester_id")).toString()));
        }
        sendRequest(inbox, query("exact", "123456"));
        sendRequest(inbox, query("prefix", "12345"));
        sendRequest(inbox, query("chapter", chapterId, "mangadex"));
        sendRequest(inbox, query("other", "11111111-2222-4333-8444-555555555556", "mangadex"));
        pollDownloads(restarted, reopened, {root});
        pollDownloads(restarted, reopened, {root});
        checkAnswer(inbox, "exact", true);
        checkAnswer(inbox, "prefix", false);
        checkAnswer(inbox, "chapter", true);
        checkAnswer(inbox, "other", false);

        // Changing the payload cannot turn an already accepted event into another book.
        createBook(winJoinPath(root, QStringLiteral("Other")), 18);
        sendRequest(inbox, completion("evt-1", "987654", root, "Other"));
        pollDownloads(restarted, reopened, {root});
        pollDownloads(restarted, reopened, {root});
        QCOMPARE(reopened.items().size(), std::size_t{2});
    }

    void rejectsBadEventsAndNeverWritesOutsideInbox() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        Store store(temp.filePath(QStringLiteral("profile/index.db")));
        const auto root = normalizeWinPath(temp.filePath(QStringLiteral("downloads")));
        const auto inbox = normalizeWinPath(temp.filePath(QStringLiteral("inbox")));
        const auto other = normalizeWinPath(temp.filePath(QStringLiteral("unselected")));
        QVERIFY(QDir().mkpath(inbox));
        store.set(QStringLiteral("harvester_inbox"), inbox);
        createBook(winJoinPath(other, QStringLiteral("Outside")), 8);
        sendRequest(inbox, completion("unlisted", "111110", other, "Outside"));
        sendRequest(inbox, completion("traversal", "111111", root, "../unselected/Outside"));
        int publicationId = 222222;
        const auto invalid = [&](const QString& name, const QString& key, const QJsonValue& value) {
            createBook(winJoinPath(root, name), 24);
            auto request = completion(name, QString::number(publicationId++), root, name);
            request.insert(key, value);
            sendRequest(inbox, request, name);
        };
        invalid("absolute", "path", winJoinPath(root, QStringLiteral("absolute")));
        invalid("parent", "path", "absolute/../parent");
        invalid("version", "version", 2);
        invalid("kind", "type", "other");
        invalid("event", "event_id", "../escaped");
        invalid("unknown", "provider", "unknown");
        invalid("badgid", "publication_id", "123abc");
        invalid("badmd", "provider", "mangadex"); // Gallery number is not a chapter UUID.
        invalid("zero", "expected_pages", 0);
        invalid("short", "expected_pages", 2);
        createBook(winJoinPath(root, "654321_Mismatch"), 26);
        sendRequest(inbox, completion("mismatch", "123456", root, "654321_Mismatch"));
        DownloadMonitor monitor;
        pollDownloads(monitor, store, {root});
        const auto result = pollDownloads(monitor, store, {root});
        QVERIFY(!result.review.isEmpty());
        QVERIFY(result.ready.isEmpty());
        QVERIFY(store.items().empty());
        QVERIFY(!QFile::exists(temp.filePath(QStringLiteral("escaped.reply.json"))));
    }
};

QTEST_GUILESS_MAIN(EventsI03Test)
#include "test_events_i03.moc"
