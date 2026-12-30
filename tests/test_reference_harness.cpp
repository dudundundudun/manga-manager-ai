#include "reference_harness.hpp"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest/QtTest>

class ReferenceHarnessTest : public QObject {
    Q_OBJECT

private slots:
    void loads_ru_jp_reference_and_creates_isolated_temp_dirs() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString libRoot = temp.filePath(QStringLiteral("Библиотека 日本語"));
        QVERIFY(mma::test::createRuJpTempFixtureTree(libRoot));

        QVERIFY(QFileInfo::exists(QDir(libRoot).filePath(QStringLiteral("После дождя/Глава 1 [RU]/cover.png"))));
        QVERIFY(QFileInfo::exists(QDir(libRoot).filePath(QStringLiteral("После дождя/Глава 1 [RU]/ComicInfo.xml"))));
        QVERIFY(QFileInfo::exists(QDir(libRoot).filePath(
            QStringLiteral("[真・聖堂☆本舗 (聖☆司)] 日本語の物語 前編 [JP]/表紙.png"))));

        QString err;
        const QString snapPath = QDir(QString::fromUtf8(MMA_FIXTURES_DIR))
                                     .filePath(QStringLiteral("reference_snapshot.json"));
        const QJsonObject ref = mma::test::loadReferenceSnapshot(snapPath, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(ref.value(QStringLiteral("schema")).toString(), QStringLiteral("mma-reference-v1"));
        QCOMPARE(ref.value(QStringLiteral("python_version")).toString(), QStringLiteral("1.8.0"));
        QVERIFY(ref.value(QStringLiteral("parse_cases")).toArray().size() >= 8);
        QVERIFY(ref.value(QStringLiteral("scan_items")).toArray().size() >= 6);
        QVERIFY(ref.value(QStringLiteral("series")).toArray().size() >= 3);

        // Exact self-comparison produces zero diffs.
        QVERIFY(mma::test::compareSnapshots(ref, ref).isEmpty());
    }

    void detects_deliberate_corruptions_in_ru_jp_results() {
        QString err;
        const QString snapPath = QDir(QString::fromUtf8(MMA_FIXTURES_DIR))
                                     .filePath(QStringLiteral("reference_snapshot.json"));
        const QJsonObject expected = mma::test::loadReferenceSnapshot(snapPath, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));

        // Corrupt a Russian parsed title, a Japanese artist, a page order item, and a reference hash.
        QJsonObject corrupted = expected;

        QJsonArray parseCases = corrupted.value(QStringLiteral("parse_cases")).toArray();
        QJsonObject ruCase = parseCases[0].toObject();
        ruCase[QStringLiteral("title")] = QStringLiteral("Испорченное название");
        parseCases[0] = ruCase;

        QJsonObject jpCase = parseCases[2].toObject();
        jpCase[QStringLiteral("artist")] = QStringLiteral("WrongArtist");
        parseCases[2] = jpCase;
        corrupted[QStringLiteral("parse_cases")] = parseCases;

        QJsonObject pageOrder = corrupted.value(QStringLiteral("page_order")).toObject();
        QJsonArray pages = pageOrder.value(QStringLiteral("expected")).toArray();
        const QJsonValue first = pages[0];
        pages[0] = pages[pages.size() - 1];
        pages[pages.size() - 1] = first;
        pageOrder[QStringLiteral("expected")] = pages;
        corrupted[QStringLiteral("page_order")] = pageOrder;

        QJsonObject hashes = corrupted.value(QStringLiteral("reference_hashes")).toObject();
        const QString firstKey = hashes.keys().first();
        hashes[firstKey] = QStringLiteral("000000000000");
        corrupted[QStringLiteral("reference_hashes")] = hashes;

        const QStringList diffs = mma::test::compareSnapshots(expected, corrupted);
        QVERIFY2(diffs.size() >= 5, qPrintable(diffs.join(QStringLiteral("\n"))));
        const QString joined = diffs.join(QStringLiteral("\n"));
        QVERIFY(joined.contains(QStringLiteral("parse_cases[0].title")));
        QVERIFY(joined.contains(QStringLiteral("parse_cases[2].artist")));
        QVERIFY(joined.contains(QStringLiteral("page_order.expected[0]")));
        QVERIFY(joined.contains(QStringLiteral("reference_hashes.")));
    }
};

QTEST_MAIN(ReferenceHarnessTest)
#include "test_reference_harness.moc"
