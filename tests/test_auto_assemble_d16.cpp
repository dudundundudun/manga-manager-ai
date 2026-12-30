#include "ui/builder_view.hpp"
#include "ui/main_window.hpp"

#include <QApplication>
#include <QDir>
#include <QDirIterator>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma;

namespace {

int countFilesRecursive(const QString& dirPath) {
    QDir d(dirPath);
    if (!d.exists()) return 0;
    int count = 0;
    QDirIterator it(dirPath, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        ++count;
    }
    return count;
}

}  // namespace

class TestAutoAssembleD16 final : public QObject {
    Q_OBJECT

private slots:
    void empty_queue_suggests_series_one_click_fills_respecting_versions_order_skips_and_zero_publish() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        ui::MainWindow w(tmp.path());
        w.show();
        w.switchDemo();
        QVERIFY(w.startScan());
        QVERIFY(w.waitForTasks(15000));

        // Switch to empty "Сборка" tab -> "Автособрать серию" panel is visible with available series 1..N!
        w.switchTab(2);
        QApplication::processEvents();

        ui::BuilderView* bv = w.builderView();
        QVERIFY(bv != nullptr);
        QCOMPARE(bv->chaptersList()->count(), 0);
        QVERIFY(bv->autoAssemblePanel()->isVisible());
        QVERIFY(bv->autoAssembleOptions().size() >= 3);

        // Verify demo series are listed (including "После дождя" and partial "Сад комет" with gap note!)
        const ui::AutoAssembleOption* rainOpt = nullptr;
        const ui::AutoAssembleOption* cometOpt = nullptr;
        for (const auto& opt : bv->autoAssembleOptions()) {
            if (opt.title == QStringLiteral("После дождя")) rainOpt = &opt;
            if (opt.title == QStringLiteral("Сад комет")) cometOpt = &opt;
        }
        QVERIFY(rainOpt != nullptr);
        QVERIFY(cometOpt != nullptr);
        QVERIFY(cometOpt->partial);
        QCOMPARE(rainOpt->chapterCount, 3);
        QCOMPARE(rainOpt->totalPages, 9);
        QVERIFY(rainOpt->assembleButton != nullptr);

        const QString targetDir = w.config().target;
        QCOMPARE(countFilesRecursive(targetDir), 0);

        // 1. One click fills queue for "После дождя" -> selects 1 RU, 2 RU (not EN!), 3 RU; panel hides; ZERO files written!
        rainOpt->assembleButton->click();
        QApplication::processEvents();

        QVERIFY(!bv->autoAssemblePanel()->isVisible());
        QCOMPARE(bv->chaptersList()->count(), 3);
        QCOMPARE(bv->titleEdit()->text(), QStringLiteral("После дождя"));
        QCOMPARE(bv->authorEdit()->text(), QStringLiteral("Аки Мори"));

        const auto q1 = bv->queuedItems();
        QCOMPARE(q1[0].number, QStringLiteral("1"));
        QCOMPARE(q1[0].lang, QStringLiteral("RU"));
        QCOMPARE(q1[1].number, QStringLiteral("2"));
        QCOMPARE(q1[1].lang, QStringLiteral("RU"));
        QCOMPARE(q1[2].number, QStringLiteral("3"));
        QCOMPARE(q1[2].lang, QStringLiteral("RU"));
        QCOMPARE(countFilesRecursive(targetDir), 0);

        // 2. Clear queue -> "Автособрать серию" panel reappears!
        bv->clearQueue();
        QApplication::processEvents();
        QVERIFY(bv->autoAssemblePanel()->isVisible());

        // 3. Set explicit user choices: pick 2 EN, skip Ch 3, and reverse order [Ch 2, Ch 1]
        QString rainSid;
        QString slot1Sid, slot2Sid, slot3Sid;
        core::Item ch2En;
        bool foundEn = false;
        for (const auto& s : w.series()) {
            if (s.title != QStringLiteral("После дождя")) continue;
            rainSid = s.sid;
            for (const auto& sl : s.slotList) {
                for (const auto& opt : sl.options) {
                    if (opt.number == QStringLiteral("1")) slot1Sid = sl.sid;
                    if (opt.number == QStringLiteral("2")) {
                        slot2Sid = sl.sid;
                        if (opt.lang == QStringLiteral("EN")) {
                            ch2En = opt;
                            foundEn = true;
                        }
                    }
                    if (opt.number == QStringLiteral("3")) slot3Sid = sl.sid;
                }
            }
        }
        QVERIFY(!rainSid.isEmpty() && !slot1Sid.isEmpty() && !slot2Sid.isEmpty() && !slot3Sid.isEmpty() && foundEn);

        core::JsonArray enChoice;
        enChoice.push_back(core::JsonValue(ch2En.uid));
        enChoice.push_back(core::JsonValue(ch2En.digest));
        w.store()->decide(QStringLiteral("choice"), slot2Sid, core::JsonValue(std::move(enChoice)));
        w.store()->decide(QStringLiteral("choice"), slot3Sid, core::JsonValue(QStringLiteral("skip")));

        core::JsonArray customOrder;
        customOrder.push_back(core::JsonValue(slot2Sid));
        customOrder.push_back(core::JsonValue(slot1Sid));
        customOrder.push_back(core::JsonValue(slot3Sid));
        w.store()->decide(QStringLiteral("order"), rainSid, core::JsonValue(std::move(customOrder)));
        w.refreshFromStore();

        // Click "Автособрать серию" for "После дождя" again -> strictly honors 2 EN, reversed order, and Ch 3 skipped!
        const ui::AutoAssembleOption* rainOpt2 = nullptr;
        for (const auto& opt : bv->autoAssembleOptions()) {
            if (opt.title == QStringLiteral("После дождя")) rainOpt2 = &opt;
        }
        QVERIFY(rainOpt2 != nullptr);
        QCOMPARE(rainOpt2->chapterCount, 2);
        rainOpt2->assembleButton->click();
        QApplication::processEvents();

        const auto q2 = bv->queuedItems();
        QCOMPARE(q2.size(), std::size_t{2});
        QCOMPARE(q2[0].uid, ch2En.uid);
        QCOMPARE(q2[0].lang, QStringLiteral("EN"));
        QCOMPARE(q2[1].number, QStringLiteral("1"));
        QCOMPARE(q2[1].lang, QStringLiteral("RU"));

        // CRITICAL D16 guardrail: auto-assemble NEVER publishes or creates files in targetDir!
        QCOMPARE(countFilesRecursive(targetDir), 0);

        w.close();
    }
};

QTEST_MAIN(TestAutoAssembleD16)
#include "test_auto_assemble_d16.moc"
