#include "core/authors.hpp"
#include "core/parser.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"

#include <QDir>
#include <QFile>
#include <QSet>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma::core;

namespace {

QString addWork(const QString& root, const QString& rel, const QByteArray& imgBytes = QByteArrayLiteral("IMG"),
                const QByteArray& xml = {}) {
    const QString dir = QDir(root).filePath(rel);
    if (!QDir().mkpath(dir)) {
        qFatal("mkpath failed");
    }
    QFile img(QDir(dir).filePath(QStringLiteral("01.png")));
    if (!img.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        qFatal("open img failed");
    }
    img.write(imgBytes);
    img.close();
    if (!xml.isEmpty()) {
        QFile xf(QDir(dir).filePath(QStringLiteral("ComicInfo.xml")));
        if (!xf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            qFatal("open xml failed");
        }
        xf.write(xml);
        xf.close();
    }
    return normalizeWinPath(dir);
}

bool hasPair(const std::vector<DuplicateAuthorPair>& pairs, const QString& a, const QString& b) {
    for (const auto& p : pairs) {
        if ((p.nameA == a && p.nameB == b) || (p.nameA == b && p.nameB == a)) {
            return true;
        }
    }
    return false;
}

}  // namespace

class AuthorsTest : public QObject {
    Q_OBJECT

private slots:
    void comicinfo_author_deduplication_and_display_map() {
        // Mirrors test_author_merge_and_identify.test_comicinfo_author_deduplication_and_generic_series_guard
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));

        addWork(lib, QStringLiteral("[Lithium no Kojin Circle (Lithium)] Tanaka-kun ga Bangaihen 5"), "R");
        const QString d2 = addWork(
            lib, QStringLiteral("[Lithium no Kojin Circle (Lithium)] Boku no Kanojo"), "B",
            "<ComicInfo><Series>original</Series><Writer>lithium, lithium no kojin circle</Writer></ComicInfo>");
        addWork(lib, QStringLiteral("[Marked-two (Suga Hideo)] Story A"), "G");
        addWork(lib, QStringLiteral("Story B"), "Y",
                "<ComicInfo><Writer>suga hideo | maa-kun, marked-two</Writer></ComicInfo>");
        const QString d5 = addWork(lib, QStringLiteral("Story C"), "P",
                                   "<ComicInfo><Writer>armjaw, armjaw</Writer></ComicInfo>");
        addWork(lib, QStringLiteral("[Line Out (Nagumo Naruse)] Work X"), "R2");
        addWork(lib, QStringLiteral("Work Y"), "B2",
                "<ComicInfo><Writer>ebisujima misato, line out</Writer></ComicInfo>");

        const ScanReport rep = scanLibrary({lib});
        QVERIFY(rep.errors.isEmpty());

        QHash<QString, Item> byName;
        for (const Item& it : rep.items) {
            byName.insert(winFileName(it.path), it);
        }
        QCOMPARE(byName.value(winFileName(d2)).title, QStringLiteral("Boku no Kanojo"));
        QCOMPARE(byName.value(winFileName(d5)).author, QStringLiteral("armjaw"));

        const auto disp = buildAuthorDisplayMap(rep.items);
        QCOMPARE(canonicalAuthorKey(QStringLiteral("Lithium no Kojin Circle (Lithium)")),
                 canonicalAuthorKey(QStringLiteral("lithium, lithium no kojin circle")));
        QCOMPARE(disp.value(canonicalAuthorKey(QStringLiteral("lithium, lithium no kojin circle"))),
                 QStringLiteral("Lithium no Kojin Circle (Lithium)"));

        QCOMPARE(canonicalAuthorKey(QStringLiteral("Marked-two (Suga Hideo)")),
                 canonicalAuthorKey(QStringLiteral("suga hideo | maa-kun, marked-two")));
        QCOMPARE(disp.value(canonicalAuthorKey(QStringLiteral("suga hideo | maa-kun, marked-two"))),
                 QStringLiteral("Marked-two (Suga Hideo)"));

        // Different artists sharing circle "Line Out" remain distinct
        QVERIFY(canonicalAuthorKey(QStringLiteral("Line Out (Nagumo Naruse)")) !=
                canonicalAuthorKey(QStringLiteral("ebisujima misato, line out")));

        // matchExistingAuthor snaps online hit to library format without touching unrelated names
        QCOMPARE(matchExistingAuthor(QStringLiteral("Lithium"), disp),
                 QStringLiteral("Lithium no Kojin Circle (Lithium)"));
        QCOMPARE(matchExistingAuthor(QStringLiteral("Brand New Author"), disp),
                 QStringLiteral("Brand New Author"));
    }

    void duplicate_detector_and_chained_merge_unmerge_across_restart() {
        // Mirrors test_author_merge_and_identify.test_duplicate_detector_and_chained_merge_unmerge
        // + explicitly verifies persistence & reversibility across Store restart!
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));
        const QString dbPath = QDir(tmp.path()).filePath(QStringLiteral("profile.db"));

        addWork(lib, QStringLiteral("[ANIM] Story 1"), "1");
        addWork(lib, QStringLiteral("[ANIM×ノーリミット] Story 2"), "2");
        addWork(lib, QStringLiteral("[Haruharudo] Story 3"), "3");
        addWork(lib, QStringLiteral("[Haurharudo] Story 4"), "4");
        addWork(lib, QStringLiteral("[WalterWolf] Story 5"), "5");
        addWork(lib, QStringLiteral("Story 6"), "6",
                "<ComicInfo><Writer>walter wolf | the orz</Writer></ComicInfo>");
        addWork(lib, QStringLiteral("[squeezecandyheaven (Ichihaya)] Story 7"), "7");
        addWork(lib, QStringLiteral("[squeezecandyheaven (いちはや)] Story 8"), "8");
        addWork(lib, QStringLiteral("Edited Online Work"), "9");

        const ScanReport rep = scanLibrary({lib});
        QVERIFY(rep.errors.isEmpty());

        {
            Store store(dbPath);
            store.saveScan(rep);

            const Item* edited = nullptr;
            for (const Item& it : rep.items) {
                if (it.title == QStringLiteral("Edited Online Work")) {
                    edited = &it;
                    break;
                }
            }
            QVERIFY(edited != nullptr);

            JsonObject editDec;
            editDec.insert(QStringLiteral("digest"), edited->digest);
            JsonObject fields;
            fields.insert(QStringLiteral("title"), edited->title);
            fields.insert(QStringLiteral("author"), QStringLiteral("ANIM×ノーリミット"));
            fields.insert(QStringLiteral("number"), QString());
            fields.insert(QStringLiteral("volume"), QString());
            fields.insert(QStringLiteral("lang"), QString());
            fields.insert(QStringLiteral("translator"), QString());
            fields.insert(QStringLiteral("marker"), QString());
            editDec.insert(QStringLiteral("fields"), std::move(fields));
            store.decide(QStringLiteral("edit"), edited->uid, JsonValue(std::move(editDec)), edited->path);

            const auto eff = applyEffectiveItems(rep.items, store.decisions());
            const auto pairs = findDuplicateAuthorCandidates(eff);
            QVERIFY(hasPair(pairs, QStringLiteral("ANIM"), QStringLiteral("ANIM×ノーリミット")));
            QVERIFY(hasPair(pairs, QStringLiteral("Haruharudo"), QStringLiteral("Haurharudo")));
            QVERIFY(hasPair(pairs, QStringLiteral("WalterWolf"), QStringLiteral("walter wolf | the orz")));
            QVERIFY(hasPair(pairs, QStringLiteral("squeezecandyheaven (Ichihaya)"),
                            QStringLiteral("squeezecandyheaven (いちはや)")));

            // Step 1: Merge ANIM×ノーリミット into ANIM (covers raw + edited items!)
            const auto m1 = mergeAuthorsInStore(
                store, rep.items, store.decisions(),
                {canonicalAuthorKey(QStringLiteral("ANIM")),
                 canonicalAuthorKey(QStringLiteral("ANIM×ノーリミット"))},
                QStringLiteral("ANIM"));
            QCOMPARE(m1.affectedItems, 3);

            const auto eff2 = applyEffectiveItems(rep.items, store.decisions());
            int animCnt = 0;
            for (const Item& it : eff2) {
                if (canonicalAuthorKey(it.author) == canonicalAuthorKey(QStringLiteral("ANIM"))) {
                    ++animCnt;
                }
            }
            QCOMPARE(animCnt, 3);

            // Step 2: Chained merge/rename ANIM -> ANIM Studio (all 3 items follow!)
            const auto m2 = mergeAuthorsInStore(
                store, rep.items, store.decisions(),
                {canonicalAuthorKey(QStringLiteral("ANIM"))},
                QStringLiteral("ANIM Studio"));
            QCOMPARE(m2.affectedItems, 3);
        }

        // Reopen Store after restart: verify chained merge persisted and unmerges cleanly!
        {
            Store store(dbPath);
            const auto items = store.items();
            const auto eff3 = applyEffectiveItems(items, store.decisions());
            int studioCnt = 0;
            for (const Item& it : eff3) {
                if (it.author == QStringLiteral("ANIM Studio")) {
                    ++studioCnt;
                }
            }
            QCOMPARE(studioCnt, 3);

            const auto als = aliasesForAuthor(
                canonicalAuthorKey(QStringLiteral("ANIM Studio")), QStringLiteral("ANIM Studio"), store);
            QVERIFY(!als.empty());

            QStringList subjects;
            for (const auto& a : als) {
                subjects.append(a.subject);
            }
            unmergeAuthorAliases(store, subjects);
        }

        // Reopen Store again after unmerge: original authors fully restored!
        {
            Store store(dbPath);
            const auto eff4 = applyEffectiveItems(store.items(), store.decisions());
            int animCnt = 0;
            int collabCnt = 0;
            for (const Item& it : eff4) {
                if (it.author == QStringLiteral("ANIM")) ++animCnt;
                if (it.author == QStringLiteral("ANIM×ノーリミット")) ++collabCnt;
            }
            QCOMPARE(animCnt, 1);
            QCOMPARE(collabCnt, 2);
        }
    }

    void suggest_authors_from_library_matches_exact_and_series_without_false_positives() {
        // Mirrors test_author_merge_and_identify.test_suggest_authors_from_library_matches_exact_and_series_without_false_positives
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));

        addWork(lib, QStringLiteral("[Ryoh-zoh] Konoka Press Ch 02 [English]"), "1");
        addWork(lib, QStringLiteral("[Ryoh-zoh] Konoka Press Ch 3 (COMIC Ananga Ranga Vol 119) [English]"), "2");
        addWork(lib, QStringLiteral("[Lithium no Kojin Circle (Lithium)] Tanaka-kun ga Bangaihen 5"), "3");
        addWork(lib,
                QStringLiteral("[Lithium no Kojin Circle (Lithium)] Tanaka-kun ga Boku-tachi no Mae de The day that Tanaka had"),
                "4");
        // Author named Tanaka Aji MUST NOT hijack Tanaka-kun title!
        addWork(lib, QStringLiteral("[Tanaka Aji] Exposing my Family"), "5");

        // Unassigned works
        addWork(lib, QStringLiteral("Konoka Press"), "6");
        addWork(lib, QStringLiteral("_The day Tanaka-kun _ Side Story CH 1-4 [English MTL]"), "7");
        addWork(lib, QStringLiteral("Completely Unrelated Brand New Story"), "8");

        const ScanReport rep = scanLibrary({lib});
        QVERIFY(rep.errors.isEmpty());

        const auto suggs = suggestAuthorsFromLibrary(rep.items);
        QHash<QString, TitleAuthorSuggestion> byFolder;
        for (const auto& s : suggs) {
            byFolder.insert(winFileName(s.item.path), s);
        }

        QVERIFY(byFolder.contains(QStringLiteral("Konoka Press")));
        QCOMPARE(byFolder.value(QStringLiteral("Konoka Press")).authorName, QStringLiteral("Ryoh-zoh"));
        QCOMPARE(byFolder.value(QStringLiteral("Konoka Press")).confidence, QStringLiteral("exact"));
        QCOMPARE(byFolder.value(QStringLiteral("Konoka Press")).matchedCount, 2);

        const QString tanakaFolder = QStringLiteral("_The day Tanaka-kun _ Side Story CH 1-4 [English MTL]");
        QVERIFY(byFolder.contains(tanakaFolder));
        QCOMPARE(byFolder.value(tanakaFolder).authorName,
                 QStringLiteral("Lithium no Kojin Circle (Lithium)"));
        QCOMPARE(byFolder.value(tanakaFolder).confidence, QStringLiteral("probable"));

        // Unrelated work must NEVER get a false author suggestion
        QVERIFY(!byFolder.contains(QStringLiteral("Completely Unrelated Brand New Story")));
    }
};

QTEST_MAIN(AuthorsTest)
#include "test_authors.moc"
