#include "core/catalog.hpp"
#include "core/diagnostics.hpp"
#include "core/planner.hpp"
#include "core/research.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"

#include <QDir>
#include <QFile>
#include <QSet>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <algorithm>

using namespace mma::core;

namespace {

QString addWork(const QString& root, const QString& rel, const QByteArray& tag = QByteArrayLiteral("red")) {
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

Catalog sampleCatalog(const QString& unit = QStringLiteral("Том")) {
    return Catalog::read(QStringLiteral("Coast"),
                         QStringLiteral("A (Mika) | Star"),
                         QStringLiteral("Publisher"),
                         QStringLiteral("3. Sky 2\n1. Sky\n2. Rain"),
                         unit);
}

}  // namespace

class ResearchTest : public QObject {
    Q_OBJECT

private slots:
    void catalog_order_and_builtin_kobo() {
        // Mirrors test_research.ResearchTest.test_catalog_order
        const Catalog c = sampleCatalog();
        QCOMPARE(c.titles, (QStringList{QStringLiteral("Sky"), QStringLiteral("Rain"), QStringLiteral("Sky 2")}));
        for (const QString& alias : {QStringLiteral("Mika"), QStringLiteral("Star"), QStringLiteral("A (Mika)")}) {
            QVERIFY(c.recognizes(alias));
        }
        QVERIFY(!c.recognizes(QStringLiteral("Miki")));

        const Catalog& kobo = koboCatalog();
        QVERIFY(kobo.recognizes(QStringLiteral("Shin Hijiridou Honpo (Hijiri Tsukasa)")));
        QCOMPARE(kobo.titles.size(), 12);
        QCOMPARE(Catalog::read(QStringLiteral("Test"), QString(), QString(), kobo.numbered()).titles,
                 kobo.titles);

        for (const QString& bad : {
                 QStringLiteral("1. Sky"),
                 QStringLiteral("1. First\n1. Other"),
                 QStringLiteral("1. Rain\n3. Sun"),
                 QStringLiteral("Rain\nSun"),
                 QStringLiteral("0. Heaven\n1. Moon"),
             }) {
            bool threw = false;
            try {
                (void)Catalog::read(QStringLiteral("Test"), QString(), QString(), bad);
            } catch (const mma::diag::AppError& exc) {
                threw = (exc.typeTag() == "ValueError");
            }
            QVERIFY2(threw, qPrintable(bad));
        }
    }

    void exact_partial_and_stale_story() {
        // Mirrors test_research.ResearchTest.test_exact_partial_and_stale
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));
        const QString dbPath = QDir(tmp.path()).filePath(QStringLiteral("profile.db"));

        addWork(lib, QStringLiteral("[A] Sky"), "red");
        addWork(lib, QStringLiteral("[Star] Sky 2"), "blue");
        addWork(lib, QStringLiteral("[Other] Rain"), "orange");

        auto items = scanLibrary({lib}).items;
        const ResearchResult r = investigateOffline(items, sampleCatalog());
        QCOMPARE(r.rows.size(), std::size_t{3});
        QCOMPARE(r.rows[0].size(), std::size_t{1});
        QCOMPARE(r.rows[1].size(), std::size_t{0});
        QCOMPARE(r.rows[2].size(), std::size_t{1});

        std::vector<std::optional<ResearchCandidate>> choices;
        for (const auto& row : r.rows) {
            choices.push_back(row.empty() ? std::nullopt : std::optional<ResearchCandidate>(row.front()));
        }
        const JsonObject story = r.buildStory(choices);

        {
            Store store(dbPath);
            store.decide(QStringLiteral("story"), QStringLiteral("s"), JsonValue(story));
        }

        Store store2(dbPath);
        auto getSelected = [&]() -> Series {
            const auto groups = groupSeries(items, store2.decisions());
            for (const Series& s : groups) {
                if (s.sid == QStringLiteral("s")) return s;
            }
            qFatal("story s not found");
            return {};
        };

        const Series s1 = getSelected();
        QCOMPARE(s1.slotList.size(), std::size_t{2});
        QCOMPARE(s1.slotList[0].label, QStringLiteral("Том 1"));
        QCOMPARE(s1.slotList[1].label, QStringLiteral("Том 3"));
        QVERIFY(s1.partial);
        QVERIFY(s1.coverage.contains(QStringLiteral("2 из 3")));

        // Mutating an item digest flags the story as stale/conflict
        items[0].digest = QStringLiteral("updated");
        QVERIFY(!getSelected().errors.isEmpty());

        // Removing story decision clears it cleanly
        store2.decide(QStringLiteral("story"), QStringLiteral("s"), std::nullopt);
        for (const Series& s : groupSeries(items, store2.decisions())) {
            QVERIFY(s.sid != QStringLiteral("s"));
        }
    }

    void exclusions_and_alternate_author() {
        // Mirrors test_research.ResearchTest.test_exclusions_and_alternate_author
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));

        const QStringList names = {
            QStringLiteral("(COMITIA12) [Else] Sky"),
            QStringLiteral("(C11) [Star] Rain"),
            QStringLiteral("Sky"),
            QStringLiteral("[A] Sky 2"),
            QStringLiteral("Cloud"),
            QStringLiteral("Far"),
        };
        for (int i = 0; i < names.size(); ++i) {
            addWork(lib, names[i], QByteArray::number(i));
        }
        const auto items = scanLibrary({lib}).items;
        const Catalog cat = sampleCatalog();
        QCOMPARE(compatibleCandidates(items, cat).size(), std::size_t{5});

        const Item* sky = nullptr;
        const Item* farIt = nullptr;
        for (const Item& it : items) {
            if (it.author == QStringLiteral("A")) sky = &it;
            if (it.title == QStringLiteral("Far")) farIt = &it;
        }
        QVERIFY(sky != nullptr && farIt != nullptr);

        QString cloudSid;
        for (const Series& s : groupSeries(items, {})) {
            if (s.title == QStringLiteral("Cloud")) cloudSid = s.sid;
        }
        QVERIFY(!cloudSid.isEmpty());

        DecisionsMap decs;
        decs.insert({QStringLiteral("split"), sky->uid}, JsonValue(true));
        decs.insert({QStringLiteral("hide"), cloudSid}, JsonValue(true));
        JsonObject otherStory;
        otherStory.insert(QStringLiteral("title"), QStringLiteral("Old"));
        otherStory.insert(QStringLiteral("author"), QString());
        otherStory.insert(QStringLiteral("entries"),
                          JsonArray{JsonValue(toJsonArray({farIt->uid, farIt->digest}))});
        decs.insert({QStringLiteral("story"), QStringLiteral("other")}, JsonValue(std::move(otherStory)));

        const auto grouped = groupSeries(items, decs);
        const auto found = availableForResearch(items, grouped, decs, QStringLiteral("new"));
        QSet<QString> compatTitles;
        for (const auto& c : compatibleCandidates(found, cat)) {
            compatTitles.insert(c.title);
        }
        QCOMPARE(compatTitles, (QSet<QString>{QStringLiteral("Rain"), QStringLiteral("Sky")}));
        QCOMPARE(availableForResearch(items, grouped, decs, QStringLiteral("other")).size(),
                 found.size() + 1);
    }

    void number_guard_and_exact_series_and_number() {
        // 1. Mirrors test_research.ResearchTest.test_number_guard
        {
            QTemporaryDir tmp;
            QVERIFY(tmp.isValid());
            const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));
            addWork(lib, QStringLiteral("[A] Sky Ch. 2"), "r");
            addWork(lib, QStringLiteral("[A] Sky Ch. 1"), "p");
            addWork(lib, QStringLiteral("[A] Sky Ch. 3"), "b");

            const Catalog c = Catalog::read(QStringLiteral("Test"), QStringLiteral("A"), QString(),
                                            QStringLiteral("1. Sky\n2. Sky\n3. Blue"),
                                            QStringLiteral("Глава"));
            const ResearchResult r = investigateOffline(scanLibrary({lib}).items, c);
            QCOMPARE(r.rows[0].size(), std::size_t{1});
            QCOMPARE(r.rows[0][0].item.number, QStringLiteral("1"));
            QCOMPARE(r.rows[1].size(), std::size_t{1});
            QCOMPARE(r.rows[1][0].item.number, QStringLiteral("2"));
            QCOMPARE(r.rows[2].size(), std::size_t{0});
            QCOMPARE(r.unanswered, 1);
        }

        // 2. Mirrors test_research.ResearchTest.test_exact_series_and_number
        {
            QTemporaryDir tmp;
            QVERIFY(tmp.isValid());
            const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));
            addWork(lib, QStringLiteral("[A] Coast Ch 1"), "r");
            addWork(lib, QStringLiteral("[A] Coast Ch 3"), "y");
            addWork(lib, QStringLiteral("[A] Coast Ch 8"), "b");

            const ResearchResult r = investigateOffline(scanLibrary({lib}).items,
                                                        sampleCatalog(QStringLiteral("Глава")));
            QCOMPARE(r.rows[0].size(), std::size_t{1});
            QCOMPARE(r.rows[1].size(), std::size_t{0});
            QCOMPARE(r.rows[2].size(), std::size_t{1});
            QCOMPARE(r.unanswered, 1);
            QVERIFY(r.failure.isEmpty());
            QCOMPARE(r.requests, 0);
        }
    }

    void no_duplicate_editions_suffix_batches_safety_and_cancel() {
        // 1. Mirrors test_research.ResearchTest.test_no_duplicate_editions (same image bytes -> same digest!)
        {
            QTemporaryDir tmp;
            QVERIFY(tmp.isValid());
            const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));
            addWork(lib, QStringLiteral("[A] Sky"), "identical");
            addWork(lib, QStringLiteral("[A] Rain"), "identical");
            const ResearchResult r = investigateOffline(scanLibrary({lib}).items, sampleCatalog());
            QCOMPARE(r.rows[0].size(), std::size_t{1});
            QCOMPARE(r.rows[1].size(), std::size_t{1});

            bool threw = false;
            try {
                (void)r.buildStory({r.rows[0][0], r.rows[1][0], std::nullopt});
            } catch (const mma::diag::AppError& exc) {
                threw = (exc.typeTag() == "ValueError");
            }
            QVERIFY(threw);

            // Verify cancellation stops investigateOffline cleanly
            bool cancelled = false;
            try {
                (void)investigateOffline(scanLibrary({lib}).items, sampleCatalog(), {}, []() {
                    throw mma::diag::CancelledError();
                });
            } catch (const mma::diag::CancelledError&) {
                cancelled = true;
            }
            QVERIFY(cancelled);
        }

        // 2. Mirrors test_research.ResearchTest.test_suffix_requires_evidence
        {
            const QStringList names = {QStringLiteral("空。"), QStringLiteral("雨"), QStringLiteral("空。2")};
            QCOMPARE(suffixPosition(names, 3, QStringLiteral("Sky"),
                                    {QStringLiteral("Sky"), QStringLiteral("Sky 2")}),
                     1);
            QCOMPARE(suffixPosition(names, 1, QStringLiteral("Sky 2"),
                                    {QStringLiteral("Sky"), QStringLiteral("Sky 2")}),
                     3);
            QCOMPARE(suffixPosition(names, 3, QStringLiteral("Sky"), {QStringLiteral("Sky")}), 3);
            QCOMPARE(suffixPosition(names, 2, QStringLiteral("Sky"),
                                    {QStringLiteral("Sky"), QStringLiteral("Sky 2")}),
                     2);
        }

        // 3. Safe title & deterministic batch coverage
        QVERIFY(!safeResearchTitle(QStringLiteral("C:\\private\\book")));
        QVERIFY(!safeResearchTitle(QStringLiteral("https://example.org/")));
        QVERIFY(safeResearchTitle(QStringLiteral("После дождя")));

        Catalog big = sampleCatalog();
        big.titles.clear();
        for (int i = 0; i < 77; ++i) {
            big.titles.append(QString(80, QChar(0x6708)) + QString::number(i));
        }
        QList<int> covered;
        for (const auto& pack : catalogBatches(big)) {
            for (int n : pack.values()) {
                covered.append(n);
            }
        }
        std::sort(covered.begin(), covered.end());
        QCOMPARE(covered.size(), 77);
        QCOMPARE(covered.first(), 1);
        QCOMPARE(covered.last(), 77);
    }

    void flexible_toc_and_local_matching() {
        // Mirrors test_online.OnlineCoreTest.test_flexible_toc_and_local_matching
        const QString raw = QStringLiteral(
            "\n"
            "        0. Prologue\n"
            "        1. First Encounter!\n"
            "        1.5 Extra Interlude\n"
            "        Second Morning\n");
        const QStringList titles = parseFlexibleToc(raw);
        QCOMPARE(titles, (QStringList{
                             QStringLiteral("Prologue"),
                             QStringLiteral("First Encounter!"),
                             QStringLiteral("Extra Interlude"),
                             QStringLiteral("Second Morning"),
                         }));

        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));
        addWork(lib, QStringLiteral("[Mika] First Encounter"), "red");
        addWork(lib, QStringLiteral("Second Morning"), "blue");
        addWork(lib, QStringLiteral("[OtherAuthor] Prologue"), "green");

        const auto items = scanLibrary({lib}).items;
        const auto rows = matchTocToItems(titles, items, QStringLiteral("Mika"));
        QCOMPARE(rows.size(), std::size_t{4});
        QCOMPARE(rows[0].size(), std::size_t{0});  // OtherAuthor filtered out!
        QCOMPARE(rows[1].size(), std::size_t{1});
        QCOMPARE(rows[2].size(), std::size_t{0});
        QCOMPARE(rows[3].size(), std::size_t{1});
    }
};

QTEST_MAIN(ResearchTest)
#include "test_research.moc"
