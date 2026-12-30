#include "core/parser.hpp"
#include "reference_harness.hpp"

#include <QDir>
#include <QJsonArray>
#include <QJsonObject>
#include <QtTest/QtTest>

using namespace mma::core;

class PageOrderTest : public QObject {
    Q_OBJECT

private slots:
    void normalization_and_key() {
        // NFKC: halfwidth katakana middle dot, fullwidth pipe, fullwidth digits & letters, ideographic space
        QCOMPARE(norm(QStringLiteral("  [真･聖堂☆本舗]　１０｜ＡＢＣ  ")),
                 QStringLiteral("[真・聖堂☆本舗] 10|ABC"));

        // Casefold + whitespace collapse + strip " ._-"
        QCOMPARE(key(QStringLiteral("  __После   Дождя..  ")), QStringLiteral("после дождя"));
        QCOMPARE(key(QStringLiteral("Straße")), QStringLiteral("strasse"));
        QCOMPARE(key(QStringLiteral("  ---  ")), QString());

        // Path stem edge cases matching Python PurePath.stem
        QCOMPARE(pathStem(QStringLiteral("cover.jpg")), QStringLiteral("cover"));
        QCOMPARE(pathStem(QStringLiteral("00.cover.png")), QStringLiteral("00.cover"));
        QCOMPARE(pathStem(QStringLiteral(".hidden")), QStringLiteral(".hidden"));
        QCOMPARE(pathStem(QStringLiteral("file.")), QStringLiteral("file."));
        QCOMPARE(pathStem(QStringLiteral("..")), QStringLiteral(".."));
    }

    void matches_python_reference_snapshot() {
        QString err;
        const QString snapPath = QDir(QString::fromUtf8(MMA_FIXTURES_DIR))
                                     .filePath(QStringLiteral("reference_snapshot.json"));
        const QJsonObject ref = mma::test::loadReferenceSnapshot(snapPath, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));

        const QJsonObject pageOrder = ref.value(QStringLiteral("page_order")).toObject();
        QStringList input;
        for (const QJsonValue& v : pageOrder.value(QStringLiteral("input")).toArray()) {
            input.append(v.toString());
        }
        QStringList expected;
        for (const QJsonValue& v : pageOrder.value(QStringLiteral("expected")).toArray()) {
            expected.append(v.toString());
        }
        QVERIFY(!input.isEmpty());
        QCOMPARE(sortPageNames(input), expected);
    }

    void stage1_smart_page_order_cover_first_credits_last() {
        const QStringList names = {
            QStringLiteral("10.jpg"),
            QStringLiteral("credits.png"),
            QStringLiteral("2.jpg"),
            QStringLiteral("cover.jpg"),
            QStringLiteral("backcover.jpg"),
            QStringLiteral("01.jpg"),
            QStringLiteral("front.png"),
        };
        const QStringList ordered = sortPageNames(names);
        QCOMPARE(ordered.mid(0, 2), (QStringList{QStringLiteral("cover.jpg"), QStringLiteral("front.png")}));
        QCOMPARE(ordered.mid(2, 3), (QStringList{QStringLiteral("01.jpg"), QStringLiteral("2.jpg"), QStringLiteral("10.jpg")}));
        QCOMPARE(ordered.mid(5), (QStringList{QStringLiteral("backcover.jpg"), QStringLiteral("credits.png")}));
    }

    void ru_jp_nfkc_case_and_nested_paths() {
        // Russian and Japanese covers, back covers, credits, fullwidth NFKC, uppercase Cyrillic
        const QStringList mixed = {
            QStringLiteral("10.png"),
            QStringLiteral("２.png"),
            QStringLiteral("ОБЛОЖКА.png"),
            QStringLiteral("Обложка 01.png"),
            QStringLiteral("表紙.jpg"),
            QStringLiteral("裏表紙.jpg"),
            QStringLiteral("奥付.png"),
            QStringLiteral("00_front_cover.png"),
            QStringLiteral("99_tl_note.png"),
            QStringLiteral("ＣＯＶＥＲ.jpg"),
            QStringLiteral("1.png"),
            QStringLiteral("01.png"),
            QStringLiteral("00_back_cover.jpg"),
            QStringLiteral("fc.webp"),
        };
        const QStringList ordered = sortPageNames(mixed);
        // Exact full list order verified against Python 1.8.0 parser.page_sort_key
        const QStringList expectedMixed = {
            QStringLiteral("00_front_cover.png"),
            QStringLiteral("ＣＯＶＥＲ.jpg"),
            QStringLiteral("fc.webp"),
            QStringLiteral("Обложка 01.png"),
            QStringLiteral("ОБЛОЖКА.png"),
            QStringLiteral("表紙.jpg"),
            QStringLiteral("01.png"),
            QStringLiteral("1.png"),
            QStringLiteral("２.png"),
            QStringLiteral("10.png"),
            QStringLiteral("00_back_cover.jpg"),
            QStringLiteral("99_tl_note.png"),
            QStringLiteral("奥付.png"),
            QStringLiteral("裏表紙.jpg"),
        };
        QCOMPARE(ordered, expectedMixed);
        QCOMPARE(pageSortKey(ordered.first()).bucket, 0);
        for (const QString& back : {
                 QStringLiteral("00_back_cover.jpg"),
                 QStringLiteral("99_tl_note.png"),
                 QStringLiteral("奥付.png"),
                 QStringLiteral("裏表紙.jpg"),
             }) {
            QCOMPARE(pageSortKey(back).bucket, 2);
        }

        // Nested directory ordering with both '/' and '\' separators
        const QStringList nested = {
            QStringLiteral("ch10\\01.jpg"),
            QStringLiteral("ch2/10.jpg"),
            QStringLiteral("ch2\\credits.png"),
            QStringLiteral("ch2/2.jpg"),
            QStringLiteral("ch2/cover.jpg"),
            QStringLiteral("01.jpg"),
            QStringLiteral("ch10/cover.jpg"),
        };
        const QStringList expectedNested = {
            QStringLiteral("01.jpg"),
            QStringLiteral("ch2/cover.jpg"),
            QStringLiteral("ch2/2.jpg"),
            QStringLiteral("ch2/10.jpg"),
            QStringLiteral("ch2\\credits.png"),
            QStringLiteral("ch10/cover.jpg"),
            QStringLiteral("ch10\\01.jpg"),
        };
        QCOMPARE(sortPageNames(nested), expectedNested);

        // Huge numbers beyond uint64_t must not overflow
        const QStringList huge = {
            QStringLiteral("99999999999999999999999999910.png"),
            QStringLiteral("9999999999999999999999999992.png"),
        };
        QCOMPARE(sortPageNames(huge),
                 (QStringList{QStringLiteral("9999999999999999999999999992.png"),
                              QStringLiteral("99999999999999999999999999910.png")}));
    }
};

QTEST_MAIN(PageOrderTest)
#include "test_page_order.moc"
