#include "core/parser.hpp"
#include "reference_harness.hpp"

#include <QDir>
#include <QJsonArray>
#include <QJsonObject>
#include <QtTest/QtTest>

#include <algorithm>

using namespace mma::core;

class ParserTest : public QObject {
    Q_OBJECT

private slots:
    void matches_python_reference_snapshot() {
        QString err;
        const QString snapPath = QDir(QString::fromUtf8(MMA_FIXTURES_DIR))
                                     .filePath(QStringLiteral("reference_snapshot.json"));
        const QJsonObject ref = mma::test::loadReferenceSnapshot(snapPath, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));

        const QJsonArray cases = ref.value(QStringLiteral("parse_cases")).toArray();
        QVERIFY(cases.size() >= 9);
        for (const QJsonValue& v : cases) {
            const QJsonObject obj = v.toObject();
            const QString raw = obj.value(QStringLiteral("raw")).toString();
            const Parsed p = parse(raw);

            QCOMPARE(p.title, obj.value(QStringLiteral("title")).toString());
            QCOMPARE(p.author, obj.value(QStringLiteral("author")).toString());
            QCOMPARE(p.circle, obj.value(QStringLiteral("circle")).toString());
            QCOMPARE(p.artist, obj.value(QStringLiteral("artist")).toString());
            QCOMPARE(canonicalAuthorKey(p.author), obj.value(QStringLiteral("canonical_author_key")).toString());
            QCOMPARE(p.lang, obj.value(QStringLiteral("lang")).toString());
            QCOMPARE(p.number, obj.value(QStringLiteral("number")).toString());
            QCOMPARE(p.marker, obj.value(QStringLiteral("marker")).toString());
            QCOMPARE(p.volume, obj.value(QStringLiteral("volume")).toString());
            QCOMPARE(p.translator, obj.value(QStringLiteral("translator")).toString());

            QStringList expectedVariants;
            for (const QJsonValue& ev : obj.value(QStringLiteral("variants")).toArray()) {
                expectedVariants.append(ev.toString());
            }
            QCOMPARE(p.variants, expectedVariants);

            QStringList expectedCodes;
            for (const QJsonValue& ec : obj.value(QStringLiteral("codes")).toArray()) {
                expectedCodes.append(ec.toString());
            }
            QCOMPARE(p.codes, expectedCodes);
        }
    }

    void library_parser_examples() {
        // Mirrors tests/test_library.py Parser.test_examples
        const QString title = QStringLiteral(
            "[Gomikasu Tarou (Namaribou Nayonayo)] Boku... Josei You Fuuzoku de Beit Shitemashite.... ");
        const QStringList suffixes = {
            QStringLiteral("_ I"),
            QStringLiteral("Ch. 2"),
            QStringLiteral("Ch. 3"),
            QStringLiteral("Saishu"),
            QStringLiteral("Bangai"),
        };
        QList<Parsed> items;
        QSet<QString> titles;
        QStringList numOrMark;
        for (const QString& suf : suffixes) {
            const Parsed p = parse(title + suf);
            items.append(p);
            titles.insert(p.title);
            numOrMark.append(!p.number.isEmpty() ? p.number : p.marker);
        }
        QCOMPARE(titles.size(), 1);
        QCOMPARE(numOrMark, (QStringList{QStringLiteral("1"), QStringLiteral("2"), QStringLiteral("3"),
                                         QStringLiteral("saishu"), QStringLiteral("bangai")}));
        QCOMPARE(items[0].artist, QStringLiteral("Namaribou Nayonayo"));
        QCOMPARE(items[0].circle, QStringLiteral("Gomikasu Tarou"));

        const QList<QPair<QString, QString>> sameTitlePairs = {
            {QStringLiteral("Kanojo no Sentaku Zenpen"), QStringLiteral("Kanojo no Sentaku Kouhen")},
            {QStringLiteral("Kyouju no Tsuma"), QStringLiteral("Zoku Kyouju no Tsuma")},
            {QStringLiteral("海の声 前編"), QStringLiteral("海の声後編")},
            {QStringLiteral("Zecchou Yokkyuu [Decensored] [Ongoing] [Digital]"),
             QStringLiteral("Zecchou Yokkyuu [English] =Tigoris Translates= =Noraneko=")},
        };
        for (const auto& pair : sameTitlePairs) {
            QCOMPARE(parse(pair.first).title, parse(pair.second).title);
        }
        QCOMPARE(parse(QStringLiteral("Zecchou Yokkyuu [English] =Tigoris Translates= =Noraneko=")).translator,
                 QStringLiteral("Tigoris Translates + Noraneko"));

        const Parsed jp = parse(QStringLiteral("[真･聖堂☆本舗 (聖☆司)] 日本語の題名 ｜ English Title [英訳] [無修正] [DL版]"));
        QCOMPARE(jp.variants, (QStringList{QStringLiteral("日本語の題名"), QStringLiteral("English Title")}));
        QCOMPARE(jp.artist, QStringLiteral("聖☆司"));
        QCOMPARE(jp.lang, QStringLiteral("EN"));

        const Parsed trunc = parse(QStringLiteral("[Artist] Sea Ch. 2 [English] ["));
        QCOMPARE(trunc.author, QStringLiteral("Artist"));
        QCOMPARE(trunc.title, QStringLiteral("Sea"));
        QCOMPARE(trunc.number, QStringLiteral("2"));
        QCOMPARE(trunc.lang, QStringLiteral("EN"));

        QCOMPARE(parse(QStringLiteral("[English] Sea [RJ01234567]")).codes,
                 (QStringList{QStringLiteral("RJ01234567")}));
        QVERIFY(parse(QStringLiteral("[English] 2026")).number.isEmpty());
        QVERIFY(parse(QStringLiteral("[English] 2026")).author.isEmpty());
        QCOMPARE(parse(QStringLiteral("1LDK+JK_ title Ch. 1-63")).number, QStringLiteral("1-63"));
        QCOMPARE(parse(QStringLiteral("Sea 第２話")).number, QStringLiteral("2"));
        QCOMPARE(parse(QStringLiteral("Sea IV")).number, QStringLiteral("4"));
        QCOMPARE(parse(QStringLiteral("Sea Part 1a")).number, QStringLiteral("1a"));

        QVERIFY(numberKey(QStringLiteral("1.1")) != numberKey(QStringLiteral("1.10")));
        QVERIFY(numberKey(QStringLiteral("1.1")) < numberKey(QStringLiteral("1.10")));
        QCOMPARE(numberKey(QStringLiteral("01")), numberKey(QStringLiteral("1")));

        QStringList imgs = {QStringLiteral("10.jpg"), QStringLiteral("2.jpg")};
        std::sort(imgs.begin(), imgs.end(), [](const QString& a, const QString& b) {
            return natural(a) < natural(b);
        });
        QCOMPARE(imgs, (QStringList{QStringLiteral("2.jpg"), QStringLiteral("10.jpg")}));
    }

    void stage1_event_prefix_author_parsing() {
        const QList<QPair<QString, QString>> cases = {
            {QStringLiteral("(C84) [Takumi na Muchi] Tabegoro Mikan"), QStringLiteral("Takumi na Muchi")},
            {QStringLiteral("(COMITIA108) [AquaDrop (Mikami Mika)] Oyasumi Sex"),
             QStringLiteral("AquaDrop (Mikami Mika)")},
            {QStringLiteral("(SC51)_[Studio★ParM_(Kotobuki_Utage)]_PM_28"),
             QStringLiteral("Studio★ParM (Kotobuki Utage)")},
            {QStringLiteral("(同人誌) [桂あいり] カラミざかり"), QStringLiteral("桂あいり")},
        };
        for (const auto& c : cases) {
            QCOMPARE(parse(c.first).author, c.second);
        }
    }

    void unclosed_leading_bracket_parsing() {
        // Mirrors test_author_merge_and_identify.ParserAndAuthorCoreTest.test_unclosed_leading_bracket_parsing_and_generic_root_guard
        const Parsed p = parse(QStringLiteral("[TWILIGHT DUSK (Aya) Kakeochi Shoujo Netorare ~Soushuu Kanketsuhen~"));
        QCOMPARE(p.author, QStringLiteral("TWILIGHT DUSK (Aya)"));
        QCOMPARE(p.circle, QStringLiteral("TWILIGHT DUSK"));
        QCOMPARE(p.artist, QStringLiteral("Aya"));
        QCOMPARE(p.title, QStringLiteral("Kakeochi Shoujo Netorare ~Soushuu Kanketsuhen~"));

        const Parsed p2 = parse(QStringLiteral("[TWILIGHT DUSK (Aya) Kakeochi Shoujo Netorare [English]"));
        QCOMPARE(p2.author, QStringLiteral("TWILIGHT DUSK (Aya)"));
        QCOMPARE(p2.title, QStringLiteral("Kakeochi Shoujo Netorare"));
        QCOMPARE(p2.lang, QStringLiteral("EN"));

        const Parsed p3 = parse(QStringLiteral("(C99) [TWILIGHT DUSK (Aya) Event Story"));
        QCOMPARE(p3.author, QStringLiteral("TWILIGHT DUSK (Aya)"));
        QCOMPARE(p3.title, QStringLiteral("Event Story"));

        const Parsed p4 = parse(QStringLiteral("[MysteryAuthor Forgotten Bracket Story"));
        QCOMPARE(p4.title, QStringLiteral("MysteryAuthor Forgotten Bracket Story"));
        QVERIFY(p4.author.isEmpty());

        const Parsed p5 = parse(QStringLiteral("[Artist] Sea Ch. 2 [English] ["));
        QCOMPARE(p5.author, QStringLiteral("Artist"));
        QCOMPARE(p5.title, QStringLiteral("Sea"));
        QCOMPARE(p5.number, QStringLiteral("2"));
        QCOMPARE(p5.lang, QStringLiteral("EN"));
    }

    void b02_fixes_and_negative_examples() {
        // 1. {Translator} curly braces
        {
            const Parsed p = parse(QStringLiteral("[Aki] Red Leaves Ch. 1 {Team Sunrise} [EN]"));
            QCOMPARE(p.author, QStringLiteral("Aki"));
            QCOMPARE(p.title, QStringLiteral("Red Leaves"));
            QCOMPARE(p.number, QStringLiteral("1"));
            QCOMPARE(p.translator, QStringLiteral("Team Sunrise"));
            QCOMPARE(p.lang, QStringLiteral("EN"));

            const Parsed p2 = parse(QStringLiteral("[Aki] Red Leaves {Translator: Moon Press} =Owl="));
            QCOMPARE(p2.translator, QStringLiteral("Moon Press + Owl"));
            QCOMPARE(p2.title, QStringLiteral("Red Leaves"));
        }

        // 2. [Chapter 10-30] on BOTH edges (leading & trailing)
        {
            const Parsed right = parse(QStringLiteral("[Aki] Red Leaves [Chapter 10-30] [RU]"));
            QCOMPARE(right.author, QStringLiteral("Aki"));
            QCOMPARE(right.title, QStringLiteral("Red Leaves"));
            QCOMPARE(right.number, QStringLiteral("10-30"));
            QCOMPARE(right.lang, QStringLiteral("RU"));

            const Parsed left = parse(QStringLiteral("[Chapter 10-30] Red Leaves [EN]"));
            QVERIFY(left.author.isEmpty());
            QCOMPARE(left.title, QStringLiteral("Red Leaves"));
            QCOMPARE(left.number, QStringLiteral("10-30"));
            QCOMPARE(left.lang, QStringLiteral("EN"));

            const Parsed leftWithAuthor = parse(QStringLiteral("[Chapter 10-30] [Aki] Red Leaves"));
            QCOMPARE(leftWithAuthor.author, QStringLiteral("Aki"));
            QCOMPARE(leftWithAuthor.title, QStringLiteral("Red Leaves"));
            QCOMPARE(leftWithAuthor.number, QStringLiteral("10-30"));

            const Parsed ruBracket = parse(QStringLiteral("[Глава 1-5] [Аки Мори] После дождя {Сова}"));
            QCOMPARE(ruBracket.author, QStringLiteral("Аки Мори"));
            QCOMPARE(ruBracket.title, QStringLiteral("После дождя"));
            QCOMPARE(ruBracket.number, QStringLiteral("1-5"));
            QCOMPARE(ruBracket.translator, QStringLiteral("Сова"));
        }

        // 3. Zenpen/Kouhen/Chuhen in the MIDDLE of a title
        {
            const Parsed z1 = parse(QStringLiteral("[Aki] Kanojo no Sentaku Zenpen ~Special~"));
            QCOMPARE(z1.marker, QStringLiteral("zenpen"));
            QCOMPARE(z1.title, QStringLiteral("Kanojo no Sentaku ~Special~"));

            const Parsed k1 = parse(QStringLiteral("[Aki] Kanojo no Sentaku - Kouhen - Afterword"));
            QCOMPARE(k1.marker, QStringLiteral("kouhen"));
            QCOMPARE(k1.title, QStringLiteral("Kanojo no Sentaku - Afterword"));

            const Parsed zp = parse(QStringLiteral("[Aki] Sea (Zenpen) Director's Edition"));
            QCOMPARE(zp.marker, QStringLiteral("zenpen"));
            QCOMPARE(zp.title, QStringLiteral("Sea Director's Edition"));

            const Parsed jpMid = parse(QStringLiteral("海の声 前編 特装版"));
            QCOMPARE(jpMid.marker, QStringLiteral("前編"));
            QCOMPARE(jpMid.title, QStringLiteral("海の声 特装版"));
        }

        // 4. Old Manga Harvester Studio 1.2.0 numeric [gid]
        {
            const Parsed g1 = parse(QStringLiteral("[123456] Moon Garden [EN]"));
            QVERIFY(g1.author.isEmpty());
            QCOMPARE(g1.gid, QStringLiteral("123456"));
            QCOMPARE(g1.title, QStringLiteral("Moon Garden"));
            QCOMPARE(g1.lang, QStringLiteral("EN"));

            const Parsed g2 = parse(QStringLiteral("[123456] [Aki Mori] Moon Garden"));
            QCOMPARE(g2.author, QStringLiteral("Aki Mori"));
            QCOMPARE(g2.gid, QStringLiteral("123456"));
            QCOMPARE(g2.title, QStringLiteral("Moon Garden"));

            const Parsed g3 = parse(QStringLiteral("[Aki Mori] Moon Garden [2847192]"));
            QCOMPARE(g3.author, QStringLiteral("Aki Mori"));
            QCOMPARE(g3.gid, QStringLiteral("2847192"));
            QCOMPARE(g3.title, QStringLiteral("Moon Garden"));
        }

        // 5. Negative examples: words in parentheses/titles MUST NOT be falsely stripped
        {
            // Parenthesized words that are part of the title
            const Parsed neg1 = parse(QStringLiteral("[Aki] Love (Actually)"));
            QCOMPARE(neg1.author, QStringLiteral("Aki"));
            QCOMPARE(neg1.title, QStringLiteral("Love (Actually)"));

            const Parsed neg2 = parse(QStringLiteral("[Aki] Summer (Director's Cut) Ch. 1"));
            QCOMPARE(neg2.title, QStringLiteral("Summer (Director's Cut)"));
            QCOMPARE(neg2.number, QStringLiteral("1"));

            const Parsed neg3 = parse(QStringLiteral("(Love Story) After Rain"));
            QVERIFY(neg3.author.isEmpty());
            QCOMPARE(neg3.title, QStringLiteral("(Love Story) After Rain"));

            // Marker-like words inside normal titles or substrings
            const Parsed neg4 = parse(QStringLiteral("Final Fantasy"));
            QVERIFY(neg4.marker.isEmpty());
            QCOMPARE(neg4.title, QStringLiteral("Final Fantasy"));

            const Parsed neg5 = parse(QStringLiteral("Prezenpen Chronicles"));
            QVERIFY(neg5.marker.isEmpty());
            QCOMPARE(neg5.title, QStringLiteral("Prezenpen Chronicles"));

            // 3-digit mangaka pen name (e.g. [774]) is NOT treated as Harvester gid
            const Parsed neg6 = parse(QStringLiteral("[774] Short Artist Work"));
            QCOMPARE(neg6.author, QStringLiteral("774"));
            QVERIFY(neg6.gid.isEmpty());
            QCOMPARE(neg6.title, QStringLiteral("Short Artist Work"));

            // Invalid descending range inside [Chapter 30-10]
            const Parsed neg7 = parse(QStringLiteral("[Aki] Broken Range [Chapter 30-10]"));
            QVERIFY(neg7.number.isEmpty());
            QCOMPARE(neg7.title, QStringLiteral("Broken Range"));

            // Lowercase roman numeral is NOT parsed as chapter number
            const Parsed neg8 = parse(QStringLiteral("Sea iv"));
            QVERIFY(neg8.number.isEmpty());
            QCOMPARE(neg8.title, QStringLiteral("Sea iv"));
        }
    }

    void author_and_title_helpers() {
        QCOMPARE(cleanAuthorName(QStringLiteral("armjaw, armjaw")), QStringLiteral("armjaw"));
        QCOMPARE(canonicalAuthorKey(QStringLiteral("Circle A (Hijiri Tsukasa)")),
                 canonicalAuthorKey(QStringLiteral("Hijiri Tsukasa")));
        QCOMPARE(canonicalAuthorKey(QStringLiteral("Marked-two (Suga Hideo)")),
                 canonicalAuthorKey(QStringLiteral("suga hideo | maa-kun, marked-two")));
        QVERIFY(canonicalAuthorKey(QStringLiteral("Line Out (Nagumo Naruse)")) !=
                canonicalAuthorKey(QStringLiteral("ebisujima misato, line out")));

        QVERIFY(similarTitles(QStringLiteral("My Long Manga Story!"), QStringLiteral("My Long Manga Story")));
        QVERIFY(similarTitles(QStringLiteral("H na Fuushuu ga Aru Inaka de Itoko to Ofuro ni Hairu"),
                              QStringLiteral("H na Fuushuu ga Aru Inaka de Itoko")));
        QVERIFY(!similarTitles(QStringLiteral("Inaka no Shinseki Hanashi"),
                               QStringLiteral("Inaka no Shinseki Hanashi 2")));
    }
};

QTEST_MAIN(ParserTest)
#include "test_parser.moc"
