#include "core/chronology.hpp"
#include "core/planner.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma::core;

namespace {

QString addWork(const QString& root, const QString& rel, const QByteArray& tag) {
    const QString dir = QDir(root).filePath(rel);
    if (!QDir().mkpath(dir)) {
        qFatal("mkpath failed");
    }
    QFile f(QDir(dir).filePath(QStringLiteral("1.png")));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        qFatal("open failed");
    }
    f.write(QByteArrayLiteral("PNG_") + tag);
    return normalizeWinPath(dir);
}

}  // namespace

class ChronologyTest : public QObject {
    Q_OBJECT

private slots:
    void orders_and_editions() {
        // Mirrors tests/test_chronology.py Chronology.test_orders_and_editions
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));

        const ReadingList& series = builtinReadingLists().front();
        for (int idx = static_cast<int>(series.releases.size()) - 1; idx >= 0; --idx) {
            const auto& rel = series.releases[static_cast<std::size_t>(idx)];
            addWork(lib, QStringLiteral("[%1] %2").arg(series.author, rel.titles.first()),
                    QByteArray::number(idx));
        }
        addWork(lib, QStringLiteral("[%1] %2_EN").arg(series.author, series.releases.back().titles.first()),
                "pink");
        addWork(lib, QStringLiteral("[%1] %2").arg(series.aliases.first(), series.releases.front().titles.at(1)),
                "green");
        addWork(lib, QStringLiteral("[%1] Unrelated").arg(series.author), "u");
        addWork(lib, QStringLiteral("[Other] %1").arg(series.releases.front().titles.first()), "o");

        const auto groups = groupSeries(scanLibrary({lib}).items, {});
        QCOMPARE(groups.size(), std::size_t{3});

        const Series* target = nullptr;
        for (const Series& s : groups) {
            if (s.title == series.name) {
                target = &s;
                break;
            }
        }
        QVERIFY(target != nullptr);
        QCOMPARE(target->slotList.size(), std::size_t{6});

        QList<int> optCounts;
        for (const Slot& sl : target->slotList) {
            optCounts.append(static_cast<int>(sl.options.size()));
        }
        QCOMPARE(optCounts, (QList<int>{2, 1, 1, 1, 1, 2}));
        QVERIFY(target->slotList[3].sample().path.contains(QStringLiteral("Wagaya")));
        QVERIFY(target->slotList[4].sample().path.contains(QStringLiteral("Hanashi 2")));
        QCOMPARE(target->errors.size(), 2);
        QVERIFY(target->notes.first().startsWith(QStringLiteral("Предложен порядок цифровых выпусков")));
    }

    void custom_story_order_across_different_titles_and_undo() {
        // Mirrors tests/test_chronology.py Chronology.test_custom
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));
        const QString dbPath = QDir(tmp.path()).filePath(QStringLiteral("profile.db"));

        addWork(lib, QStringLiteral("[Team] Rain"), "red");
        addWork(lib, QStringLiteral("[Team] Sun"), "blue");
        addWork(lib, QStringLiteral("[Team] Cloud"), "green");

        const auto items = scanLibrary({lib}).items;
        QCOMPARE(items.size(), std::size_t{3});

        {
            Store store(dbPath);
            JsonObject story;
            story.insert(QStringLiteral("title"), QStringLiteral("Sky"));
            story.insert(QStringLiteral("author"), QStringLiteral("Team"));
            JsonArray entries;
            entries.emplace_back(toJsonArray({items[2].uid, items[2].digest}));
            entries.emplace_back(toJsonArray({items[1].uid, items[1].digest}));
            story.insert(QStringLiteral("entries"), std::move(entries));
            store.decide(QStringLiteral("story"), QStringLiteral("new"), JsonValue(std::move(story)));
        }

        // Reopen Store after restart
        {
            Store store(dbPath);
            const auto groups = groupSeries(items, store.decisions());
            const Series* sky = nullptr;
            for (const Series& s : groups) {
                if (s.sid == QStringLiteral("new")) {
                    sky = &s;
                    break;
                }
            }
            QVERIFY(sky != nullptr);
            const auto sel = sky->selected();
            QCOMPARE(sel.size(), std::size_t{2});
            QCOMPARE(sel[0]->uid, items[2].uid);
            QCOMPARE(sel[1]->uid, items[1].uid);
            QVERIFY(sky->errors.isEmpty());

            // Undo story -> back to 3 separate series
            store.decide(QStringLiteral("story"), QStringLiteral("new"), std::nullopt);
            QCOMPARE(groupSeries(items, store.decisions()).size(), std::size_t{3});
        }
    }

    void manual_alias_order_hide_split_and_undo() {
        // Mirrors tests/test_library.py Catalog.test_manual
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));
        const QString dbPath = QDir(tmp.path()).filePath(QStringLiteral("profile.db"));

        addWork(lib, QStringLiteral("[ABC] Sea Ch. 2"), "red");
        addWork(lib, QStringLiteral("[XYZ] Sea Ch. 3"), "pink");

        QString seriesSid;
        QString firstUid;
        {
            Store store(dbPath);
            store.saveScan(scanLibrary({lib}));
            store.decide(QStringLiteral("alias"), QStringLiteral("xyz"), JsonValue(QStringLiteral("ABC")));

            const auto g1 = groupSeries(store.items(), store.decisions());
            QCOMPARE(g1.size(), std::size_t{1});
            QCOMPARE(g1[0].slotList.size(), std::size_t{2});
            seriesSid = g1[0].sid;

            // Reverse manual order + hide
            store.decide(QStringLiteral("order"), seriesSid,
                         JsonValue(toJsonArray({g1[0].slotList[1].sid, g1[0].slotList[0].sid})));
            store.decide(QStringLiteral("hide"), seriesSid, JsonValue(true));
        }

        // Reopen Store after restart
        {
            Store store(dbPath);
            const auto g2 = groupSeries(store.items(), store.decisions());
            QCOMPARE(g2.size(), std::size_t{1});
            QVERIFY(g2[0].hidden);
            QCOMPARE(g2[0].selected()[0]->number, QStringLiteral("3"));
            firstUid = g2[0].selected()[0]->uid;

            store.decide(QStringLiteral("split"), firstUid, JsonValue(true));
        }

        // Reopen again -> 2 series; undo split -> back to 1
        {
            Store store(dbPath);
            QCOMPARE(groupSeries(store.items(), store.decisions()).size(), std::size_t{2});
            store.decide(QStringLiteral("split"), firstUid, std::nullopt);
            QCOMPARE(groupSeries(store.items(), store.decisions()).size(), std::size_t{1});
        }
    }

    void coverage_gaps_skip_and_exact_python_signature() {
        // Exact Python 1.8.0 golden signature & coverage check
        Page p1;
        p1.name = QStringLiteral("cover.png");
        p1.size = 10;
        p1.mtime = 100;
        p1.dev = 1;
        p1.ino = 1;
        p1.digest = QString(64, QLatin1Char('a'));

        Page p2;
        p2.name = QStringLiteral("01.png");
        p2.size = 20;
        p2.mtime = 101;
        p2.dev = 1;
        p2.ino = 2;
        p2.digest = QString(64, QLatin1Char('b'));

        Item it1;
        it1.uid = QStringLiteral("u1");
        it1.root = QStringLiteral("C:/Lib");
        it1.path = QStringLiteral("C:/Lib/Sea/1");
        it1.parsed = parse(QStringLiteral("1"), true);
        it1.pages = {p1, p2};
        it1.title = QStringLiteral("Sea");
        it1.author = QStringLiteral("Аки Мори");
        it1.number = QStringLiteral("1");
        it1.lang = QStringLiteral("RU");
        it1.digest = QStringLiteral("d1").repeated(32);

        Page p3 = p2;
        p3.ino = 3;

        Item it3 = it1;
        it3.uid = QStringLiteral("u3");
        it3.path = QStringLiteral("C:/Lib/Sea/3");
        it3.parsed = parse(QStringLiteral("3"), true);
        it3.pages = {p3};
        it3.number = QStringLiteral("3");
        it3.digest = QStringLiteral("d3").repeated(32);

        const auto baseGroups = groupSeries({it1, it3}, {});
        QCOMPARE(baseGroups.size(), std::size_t{1});
        const QString expectedSid =
            QStringLiteral("7eb7def0fd78130e0b8ca23737650b771ee41799a0db8eb46527d42f6feeaf72");
        QCOMPARE(baseGroups[0].sid, expectedSid);
        QVERIFY(baseGroups[0].partial);
        QVERIFY(baseGroups[0].notes.contains(QStringLiteral("Возможный пропуск • 2")));

        DecisionsMap decs;
        decs.insert({QStringLiteral("total"), expectedSid}, JsonValue(4));
        const auto withTotal = groupSeries({it1, it3}, decs);
        const Series& s = withTotal[0];

        QCOMPARE(s.coverage, QStringLiteral("2 из 4 вышедших"));
        QCOMPARE(s.notes, (QStringList{QStringLiteral("Нет в плане • 2, 4")}));
        QVERIFY(s.partial);

        const QByteArray expectedSig =
            R"([["u1","d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1","","1","","RU","b316154349735df94fe3f4cf6cee862520806bd5dce5056f27e4d530cd34af0f"],["u3","d3d3d3d3d3d3d3d3d3d3d3d3d3d3d3d3d3d3d3d3d3d3d3d3d3d3d3d3d3d3d3d3","","3","","RU","1ab33f9b894ab0e52bfc22ade23343eb2e80f8315ddc6d76762453e2cac64837"]])";
        QCOMPARE(dumpJsonUtf8(JsonValue(s.signature())), expectedSig);

        // Verify `changed()` reacts when total or signature differs from active plan
        JsonObject activePlan;
        activePlan.insert(QStringLiteral("signature"), JsonValue(s.signature()));
        activePlan.insert(QStringLiteral("total"), 4);
        QMap<QString, JsonObject> activeMap;
        activeMap.insert(expectedSid, activePlan);
        const auto readyGroups = groupSeries({it1, it3}, decs, &activeMap);
        QVERIFY(!readyGroups[0].changed());
        QCOMPARE(readyGroups[0].category, QString::fromUtf8(kCategoryReady));

        decs.insert({QStringLiteral("total"), expectedSid}, JsonValue(5));
        const auto updGroups = groupSeries({it1, it3}, decs, &activeMap);
        QVERIFY(updGroups[0].changed());
        QCOMPARE(updGroups[0].category, QString::fromUtf8(kCategoryUpdate));
    }
};

QTEST_MAIN(ChronologyTest)
#include "test_chronology.moc"
