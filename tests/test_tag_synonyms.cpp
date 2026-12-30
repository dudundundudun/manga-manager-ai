#include "core/search.hpp"
#include "core/tag_synonyms.hpp"

#include <QSet>
#include <QtTest/QtTest>

using namespace mma::core;

namespace {

Item makeCard(const QString& uid,
              const QString& title,
              const QString& author,
              const QString& lang,
              int pageCount,
              bool isArchive = false) {
    Item it;
    it.uid = uid;
    it.root = QStringLiteral("C:/lib");
    it.path = isArchive ? QStringLiteral("C:/lib/%1.cbz").arg(uid) : QStringLiteral("C:/lib/%1").arg(uid);
    it.title = title;
    it.author = author;
    it.lang = lang;
    it.isArchive = isArchive;
    it.digest = QStringLiteral("sha:%1").arg(uid);
    for (int i = 0; i < pageCount; ++i) {
        Page p;
        p.name = QStringLiteral("%1.png").arg(i + 1, 3, 10, QLatin1Char('0'));
        p.size = 1000;
        it.pages.push_back(p);
    }
    return it;
}

QStringList uidsOf(const std::vector<Item>& items) {
    QStringList out;
    for (const Item& it : items) out.append(it.uid);
    return out;
}

}  // namespace

class TagSynonymsTest : public QObject {
    Q_OBJECT

private slots:
    void dictionary_is_versioned_has_at_least_500_unique_concepts_and_reverse_index() {
        const TagSynonymDictionary& dict = TagSynonymDictionary::builtin();
        QVERIFY(!dict.version().isEmpty());
        QCOMPARE(dict.version(), QString::fromUtf8(kTagSynonymsVersion));
        QVERIFY2(dict.conceptCount() >= 500,
                 qPrintable(QStringLiteral("Expected >= 500 concepts, got %1").arg(dict.conceptCount())));

        // Verify uniqueness of canonical English keys and non-empty Russian/English mappings
        QSet<QString> seenCanonical;
        for (const TagSynonymConcept& c : dict.concepts()) {
            QVERIFY(!c.canonicalEnglish.isEmpty());
            QVERIFY(!c.englishForms.isEmpty());
            QVERIFY(!c.russianForms.isEmpty());
            QVERIFY2(!seenCanonical.contains(c.canonicalEnglish),
                     qPrintable(QStringLiteral("Duplicate canonical concept: ") + c.canonicalEnglish));
            seenCanonical.insert(c.canonicalEnglish);
        }

        // Verify Russian word forms (inflections, ё/е, hyphen/slash variants) map cleanly
        QVERIFY(dict.englishTagsForRussian(QStringLiteral("цветная")).contains(QStringLiteral("full color")));
        QVERIFY(dict.englishTagsForRussian(QStringLiteral("цветную")).contains(QStringLiteral("full color")));
        QVERIFY(dict.englishTagsForRussian(QStringLiteral("цветной")).contains(QStringLiteral("full color")));
        QVERIFY(dict.englishTagsForRussian(QStringLiteral("полный цвет")).contains(QStringLiteral("full color")));
        QVERIFY(dict.englishTagsForRussian(QStringLiteral("ч/б")).contains(QStringLiteral("monochrome")));
        QVERIFY(dict.englishTagsForRussian(QStringLiteral("чёрно-белая")).contains(QStringLiteral("monochrome")));
        QVERIFY(dict.englishTagsForRussian(QStringLiteral("черно-белую")).contains(QStringLiteral("monochrome")));
        QVERIFY(dict.englishTagsForRussian(QStringLiteral("эльфийку")).contains(QStringLiteral("elf")));
        QVERIFY(dict.englishTagsForRussian(QStringLiteral("горничной")).contains(QStringLiteral("maid")));
        QVERIFY(dict.englishTagsForRussian(QStringLiteral("школьницы")).contains(QStringLiteral("schoolgirl")));
        QVERIFY(dict.englishTagsForRussian(QStringLiteral("повседневности")).contains(QStringLiteral("slice of life")));
        QVERIFY(dict.englishTagsForRussian(QStringLiteral("горячие источники")).contains(QStringLiteral("onsen")));

        // Reverse lookup works for FTS5 indexing (C12)
        const QStringList ruForColor = dict.russianSynonymsForEnglish(QStringLiteral("full color"));
        QVERIFY(ruForColor.contains(QStringLiteral("цветная")));
    }

    void russian_synonyms_work_with_legacy_operators_quotes_and_exclusions() {
        // Direct verification of IMPROVEMENTS.md scenario ("цветная" finds "full color"!)
        // PLUS combinations of Russian forms, quoted phrases, hashtags, exclusions, pages, year, format.
        const std::vector<Item> items = {
            makeCard(QStringLiteral("c1"), QStringLiteral("Forest Tale"), QStringLiteral("Aki"), QStringLiteral("RU"), 40),
            makeCard(QStringLiteral("c2"), QStringLiteral("Dark Dungeon"), QStringLiteral("Aki"), QStringLiteral("EN"), 60, true),
            makeCard(QStringLiteral("c3"), QStringLiteral("Hot Spring Day"), QStringLiteral("Mika"), QStringLiteral("RU"), 24),
            makeCard(QStringLiteral("c4"), QStringLiteral("Black Ink"), QStringLiteral("Mika"), QStringLiteral("JA"), 32),
        };

        QMap<QString, WorkMeta> meta;
        meta[QStringLiteral("c1")].tags = QStringLiteral("full color, elf, fantasy, romance");
        meta[QStringLiteral("c1")].releaseDate = QStringLiteral("2024-06-01");

        meta[QStringLiteral("c2")].tags = QStringLiteral("full color, dungeon, horror, dark fantasy");
        meta[QStringLiteral("c2")].releaseDate = QStringLiteral("2025-01-10");

        meta[QStringLiteral("c3")].tags = QStringLiteral("onsen, schoolgirl, slice of life, uncensored");
        meta[QStringLiteral("c3")].releaseDate = QStringLiteral("2024-09-15");

        meta[QStringLiteral("c4")].tags = QStringLiteral("monochrome, samurai, historical");
        meta[QStringLiteral("c4")].releaseDate = QStringLiteral("2022-03-20");

        // 1. Plain Russian word `цветная` finds BOTH `full color` items (c1, c2)!
        {
            SearchFilter f;
            f.query = QStringLiteral("цветная");
            const auto res = filterAndSort(items, f, &meta);
            QCOMPARE(uidsOf(res), (QStringList{QStringLiteral("c2"), QStringLiteral("c1")}));
        }

        // 2. Quoted Russian phrase `"полный цвет"` + Russian exclusion `-ужасы` + page filter `стр>=30`
        {
            SearchFilter f;
            f.query = QStringLiteral(R"("полный цвет" -ужасы стр>=30)");
            const auto res = filterAndSort(items, f, &meta);
            QCOMPARE(uidsOf(res), (QStringList{QStringLiteral("c1")}));
        }

        // 3. Inflected Russian forms combined with legacy `#tag`, `год>=`, `язык:`
        {
            SearchFilter f;
            f.query = QStringLiteral("цветную #эльфийку язык:ru год>=2024");
            const auto res = filterAndSort(items, f, &meta);
            QCOMPARE(uidsOf(res), (QStringList{QStringLiteral("c1")}));
        }

        // 4. `тег:` and `-тег:` / `-#` exclusions with Russian forms + format operator
        {
            SearchFilter f;
            f.query = QStringLiteral("тег:цветная -тег:романтика формат:архив");
            const auto res = filterAndSort(items, f, &meta);
            QCOMPARE(uidsOf(res), (QStringList{QStringLiteral("c2")}));
        }

        // 5. Multi-word Russian phrases in quotes + `-#цветная`
        {
            SearchFilter f;
            f.query = QStringLiteral(R"("горячие источники" "без цензуры" -#цветная)");
            const auto res = filterAndSort(items, f, &meta);
            QCOMPARE(uidsOf(res), (QStringList{QStringLiteral("c3")}));
        }

        // 6. B&W variant (`ч/б` and `чёрно-белая`) + `самурай`
        {
            SearchFilter f;
            f.query = QStringLiteral("чёрно-белая самурай");
            const auto res = filterAndSort(items, f, &meta);
            QCOMPARE(uidsOf(res), (QStringList{QStringLiteral("c4")}));
        }
    }
};

QTEST_MAIN(TagSynonymsTest)
#include "test_tag_synonyms.moc"
