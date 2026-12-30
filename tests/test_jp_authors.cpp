#include "core/authors.hpp"
#include "core/jp_authors.hpp"
#include "core/parser.hpp"
#include "core/search.hpp"
#include "core/storage.hpp"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma::core;

namespace {

Item makeWork(const QString& uid, const QString& author, const QString& title, const QString& lang = QStringLiteral("JA")) {
    Item it;
    it.uid = uid;
    it.root = QStringLiteral("C:/lib");
    it.path = QStringLiteral("C:/lib/%1").arg(uid);
    it.title = title;
    it.author = author;
    it.lang = lang;
    it.digest = QStringLiteral("sha:%1").arg(uid);
    Page p;
    p.name = QStringLiteral("01.png");
    p.size = 100;
    it.pages.push_back(p);
    return it;
}

}  // namespace

class JpAuthorsTest : public QObject {
    Q_OBJECT

private slots:
    void extracts_jp_artist_and_circle_from_title_jp() {
        // 1. Standard (Event) [Circle (Artist)] Title
        const auto c1 = extractJpCreatorFromTitle(QStringLiteral("(C104) [真・聖堂☆本舗 (聖☆司)] 夏の記憶"));
        QVERIFY(c1.hasCreator());
        QCOMPARE(c1.circle, QStringLiteral("真・聖堂☆本舗"));
        QCOMPARE(c1.artist, QStringLiteral("聖☆司"));
        QCOMPARE(c1.cleanTitle, QStringLiteral("夏の記憶"));
        QVERIFY(!c1.multipleArtists);

        // 2. Fullwidth CJK brackets 【】 and （） with preceding non-creator tag [DL版]
        const auto c2 = extractJpCreatorFromTitle(QStringLiteral("(同人誌) [DL版] 【月工房（秋森）】 雨のあと"));
        QVERIFY(c2.hasCreator());
        QCOMPARE(c2.circle, QStringLiteral("月工房"));
        QCOMPARE(c2.artist, QStringLiteral("秋森"));
        QCOMPARE(c2.cleanTitle, QStringLiteral("雨のあと"));
        QVERIFY(!c2.multipleArtists);

        // 3. Artist-only bracket [Artist] Title
        const auto c3 = extractJpCreatorFromTitle(QStringLiteral("[春風さくら] 花びら"));
        QVERIFY(c3.hasCreator());
        QVERIFY(c3.circle.isEmpty());
        QCOMPARE(c3.artist, QStringLiteral("春風さくら"));
        QCOMPARE(c3.cleanTitle, QStringLiteral("花びら"));

        // 4. Multi-artist anthology bracket flagged safely
        const auto c4 = extractJpCreatorFromTitle(QStringLiteral("(C103) [月工房 (秋森, 春風)] 合同誌"));
        QVERIFY(c4.hasCreator());
        QVERIFY(c4.multipleArtists);
        QCOMPARE(c4.artists.size(), 2);
    }

    void shared_work_evidence_confirm_dual_search_and_undo_across_restart() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dbPath = QDir(tmp.path()).filePath(QStringLiteral("profile.db"));

        const Item wLat1 = makeWork(QStringLiteral("w_lat_1"),
                                    QStringLiteral("Shin Seidou Honpo (Hijiri Tsukasa)"),
                                    QStringLiteral("Summer Memories"),
                                    QStringLiteral("EN"));
        const Item wLat2 = makeWork(QStringLiteral("w_lat_2"),
                                    QStringLiteral("Shin Seidou Honpo (Hijiri Tsukasa)"),
                                    QStringLiteral("Autumn Wind"),
                                    QStringLiteral("RU"));
        const Item wJp1 = makeWork(QStringLiteral("w_jp_1"),
                                   QStringLiteral("真・聖堂☆本舗 (聖☆司)"),
                                   QStringLiteral("冬の空"),
                                   QStringLiteral("JA"));
        const Item wOther = makeWork(QStringLiteral("w_other"),
                                     QStringLiteral("Kobo (Other Artist)"),
                                     QStringLiteral("Unrelated"),
                                     QStringLiteral("EN"));

        const std::vector<Item> rawItems = {wLat1, wLat2, wJp1, wOther};

        WorkMeta m1;
        m1.uid = wLat1.uid;
        m1.titleJp = QStringLiteral("(C104) [真・聖堂☆本舗 (聖☆司)] 夏の記憶");

        QMap<QString, WorkMeta> metaMap;
        metaMap.insert(m1.uid, m1);

        Store store(dbPath);
        WorkMetaPatch patch1;
        patch1.titleJp = m1.titleJp;
        store.saveWorkMeta(m1.uid, patch1);

        // 1. Suggest JP <-> Latin pairs with concrete evidence
        const auto pairs = suggestJpLatinAuthorPairs(rawItems, metaMap);
        QCOMPARE(pairs.size(), std::size_t{1});
        const JpLatinAuthorPair& p = pairs[0];
        QCOMPARE(p.matchKind, QStringLiteral("shared_work"));
        QCOMPARE(p.confidence, QStringLiteral("high"));
        QCOMPARE(p.jpArtist, QStringLiteral("聖☆司"));
        QCOMPARE(p.jpCircle, QStringLiteral("真・聖堂☆本舗"));
        QCOMPARE(p.latinName, QStringLiteral("Shin Seidou Honpo (Hijiri Tsukasa)"));
        QCOMPARE(p.jpItemCount, 1);
        QCOMPARE(p.latinItemCount, 2);
        QVERIFY(!p.evidence.empty());
        QCOMPARE(p.evidence[0].uid, wLat1.uid);
        QCOMPARE(p.evidence[0].extractedArtist, QStringLiteral("聖☆司"));

        // 2. Confirm pairing -> persists into SQLite
        const JpAuthorPairConfirmation conf =
            confirmJpLatinAuthorPair(store, rawItems, store.decisions(), p);
        QVERIFY(!conf.writtenAliasSubjects.isEmpty());

        // Reopen Store to verify persistence across restart
        {
            Store reopened(dbPath);
            const DecisionsMap dec = reopened.decisions();
            const std::vector<Item> eff = applyEffectiveItems(rawItems, dec);
            const QMap<QString, QString> disp = buildAuthorDisplayMap(eff);
            const QMap<QString, QStringList> altNames = buildAuthorAlternateNamesMap(dec, &eff, &metaMap);

            // Effective author of the JP work is now unified with the Latin author
            QCOMPARE(eff[2].author, QStringLiteral("Shin Seidou Honpo (Hijiri Tsukasa)"));
            QCOMPARE(eff[3].author, QStringLiteral("Kobo (Other Artist)"));

            // Search by Latin spelling finds ALL 3 works (including the original JP work!)
            SearchFilter fLat;
            fLat.query = QStringLiteral("автор:\"Hijiri Tsukasa\"");
            const auto resLat = filterAndSort(eff, fLat, &metaMap, nullptr, &disp, &altNames);
            QCOMPARE(resLat.size(), std::size_t{3});

            // Search by JP spelling (both `автор:` and free text) ALSO finds ALL 3 works
            // (including wLat2 which did NOT have title_jp at all!)
            SearchFilter fJpAuth;
            fJpAuth.query = QStringLiteral("автор:聖☆司");
            const auto resJpAuth = filterAndSort(eff, fJpAuth, &metaMap, nullptr, &disp, &altNames);
            QCOMPARE(resJpAuth.size(), std::size_t{3});

            SearchFilter fJpText;
            fJpText.query = QStringLiteral("聖☆司");
            const auto resJpText = filterAndSort(eff, fJpText, &metaMap, nullptr, &disp, &altNames);
            QCOMPARE(resJpText.size(), std::size_t{3});

            // 3. Undo pairing cleanly
            const int reverted = undoJpLatinAuthorPair(reopened, conf);
            QVERIFY(reverted > 0);
        }

        // Verify clean split after another restart
        Store afterUndo(dbPath);
        const std::vector<Item> effAfterUndo = applyEffectiveItems(rawItems, afterUndo.decisions());
        QCOMPARE(effAfterUndo[2].author, QStringLiteral("真・聖堂☆本舗 (聖☆司)"));
        QCOMPARE(effAfterUndo[0].author, QStringLiteral("Shin Seidou Honpo (Hijiri Tsukasa)"));
    }

    void preserves_distinct_artists_sharing_the_same_circle() {
        // Guardrail test: Two different artists in the EXACT SAME circle ("Moon Studio" / "月工房")
        // MUST stay separate and NEVER be merged or cross-paired!
        const Item latAki = makeWork(QStringLiteral("lat_aki"),
                                     QStringLiteral("Moon Studio (Aki Mori)"),
                                     QStringLiteral("Rainy Day"));
        const Item latHaru = makeWork(QStringLiteral("lat_haru"),
                                      QStringLiteral("Moon Studio (Haru Kaze)"),
                                      QStringLiteral("Spring Breeze"));
        const Item jpAki = makeWork(QStringLiteral("jp_aki"),
                                    QStringLiteral("月工房 (秋森)"),
                                    QStringLiteral("雨の日"));
        const Item jpHaru = makeWork(QStringLiteral("jp_haru"),
                                     QStringLiteral("月工房 (春風)"),
                                     QStringLiteral("春の風"));
        // Also add a circle-only JP work without artist: must NOT collapse into either artist!
        const Item jpCircleOnly = makeWork(QStringLiteral("jp_circle_only"),
                                           QStringLiteral("月工房"),
                                           QStringLiteral("合同本"));

        WorkMeta mAki;
        mAki.uid = latAki.uid;
        mAki.titleJp = QStringLiteral("(C104) [月工房 (秋森)] 雨の日");

        WorkMeta mHaru;
        mHaru.uid = latHaru.uid;
        mHaru.titleJp = QStringLiteral("(C104) [月工房 (春風)] 春の風");

        QMap<QString, WorkMeta> metaMap;
        metaMap.insert(mAki.uid, mAki);
        metaMap.insert(mHaru.uid, mHaru);

        const std::vector<Item> items = {latAki, latHaru, jpAki, jpHaru, jpCircleOnly};
        const auto pairs = suggestJpLatinAuthorPairs(items, metaMap);

        // Must suggest exactly 2 clean pairs: 秋森 <-> Aki Mori, and 春風 <-> Haru Kaze.
        // Zero cross-pairs, and circle-only "月工房" is NOT wrongly merged into either artist!
        QCOMPARE(pairs.size(), std::size_t{2});
        bool matchedAki = false;
        bool matchedHaru = false;
        for (const JpLatinAuthorPair& p : pairs) {
            QVERIFY(p.jpName != QStringLiteral("月工房"));
            if (p.jpArtist == QStringLiteral("秋森")) {
                QCOMPARE(p.latinArtist, QStringLiteral("Aki Mori"));
                matchedAki = true;
            } else if (p.jpArtist == QStringLiteral("春風")) {
                QCOMPARE(p.latinArtist, QStringLiteral("Haru Kaze"));
                matchedHaru = true;
            }
        }
        QVERIFY(matchedAki && matchedHaru);
    }

    void offline_kana_and_optional_kanji_dictionary_work_without_python() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        // Kana -> Romaji conversion (Hiragana + Katakana + digraphs + sokuon + long vowels)
        QCOMPARE(kanaToRomaji(QStringLiteral("さくら はね")), QStringLiteral("sakura hane"));
        QCOMPARE(kanaToRomaji(QStringLiteral("シュウ・ミヤコ")), QStringLiteral("shuu・miyako"));
        QCOMPARE(kanaToRomaji(QStringLiteral("みっくす")), QStringLiteral("mikkusu"));
        QCOMPARE(normalizeRomajiPhonetic(QStringLiteral("Hijiri Tsukasa")),
                 normalizeRomajiPhonetic(QStringLiteral("Hiziri Tukasa")));

        // Built-in kanji dictionary matches without any title_jp bridge (and handles Family/Given order!)
        const Item wLatKanji = makeWork(QStringLiteral("k1"), QStringLiteral("Aki Mori"), QStringLiteral("Book A"));
        const Item wJpKanji = makeWork(QStringLiteral("k2"), QStringLiteral("森秋"), QStringLiteral("本A"));

        // Kana-only artist matches without kanji dict
        const Item wLatKana = makeWork(QStringLiteral("n1"), QStringLiteral("Sakura Hane"), QStringLiteral("Book B"));
        const Item wJpKana = makeWork(QStringLiteral("n2"), QStringLiteral("さくら羽"), QStringLiteral("本B"));

        const QMap<QString, WorkMeta> emptyMeta;
        const auto builtinPairs = suggestJpLatinAuthorPairs({wLatKanji, wJpKanji, wLatKana, wJpKana}, emptyMeta);
        QCOMPARE(builtinPairs.size(), std::size_t{2});

        // Optional external local TSV kanji reading file works 100% offline without Python
        const QString dictFile = QDir(tmp.path()).filePath(QStringLiteral("custom_kanji.tsv"));
        {
            QFile f(dictFile);
            if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) qFatal("cannot write dict");
            f.write("# Custom local kanji readings\n"
                    "紅蓮\tguren\n"
                    "焔\thomura,en\n");
        }
        KanjiReadingDict customDict = KanjiReadingDict::builtin();
        QString err;
        const int loaded = customDict.loadFromFile(dictFile, &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(loaded, 2);

        const Item wCustomLat = makeWork(QStringLiteral("c1"), QStringLiteral("Guren Homura"), QStringLiteral("Flame"));
        const Item wCustomJp = makeWork(QStringLiteral("c2"), QStringLiteral("紅蓮焔"), QStringLiteral("炎"));

        JpAuthorPairOptions opts;
        opts.readingDict = &customDict;
        opts.allowReadingDict = true;
        const auto customPairs = suggestJpLatinAuthorPairs({wCustomLat, wCustomJp}, emptyMeta, nullptr, opts);
        QCOMPARE(customPairs.size(), std::size_t{1});
        QCOMPARE(customPairs[0].matchKind, QStringLiteral("kanji_reading"));
        QCOMPARE(customPairs[0].latinName, QStringLiteral("Guren Homura"));
        QCOMPARE(customPairs[0].jpName, QStringLiteral("紅蓮焔"));

        // When optional reading dict is disabled, only shared-work pairs are suggested
        opts.allowReadingDict = false;
        const auto disabledPairs = suggestJpLatinAuthorPairs({wCustomLat, wCustomJp}, emptyMeta, nullptr, opts);
        QVERIFY(disabledPairs.empty());
    }
};

QTEST_MAIN(JpAuthorsTest)
#include "test_jp_authors.moc"
