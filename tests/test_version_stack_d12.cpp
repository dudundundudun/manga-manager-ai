#include "ui/library_view.hpp"
#include "ui/main_window.hpp"
#include "ui/version_stack.hpp"

#include <QApplication>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma;

class TestVersionStackD12 final : public QObject {
    Q_OBJECT

private slots:
    void stack_versions_compare_reasons_pin_persist_expand_split_and_open_edition() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        QString groupKey;
        QString ruUid;
        QString enUid;

        {
            ui::MainWindow w(tmp.path());
            w.show();
            w.switchDemo();
            QVERIFY(w.startScan());
            QVERIFY(w.waitForTasks(15000));

            ui::LibraryView* lv = w.libraryView();
            const int unstackedCount = lv->gridWidget()->count();
            QCOMPARE(unstackedCount, 13);

            // Demo has 2 editions of "После дождя" Chapter 2 (RU & EN) -> 1 version stack
            QVERIFY(!lv->allVersionStacks().empty());
            const auto& firstStack = lv->allVersionStacks().front();
            groupKey = firstStack.groupKey;
            QCOMPARE(firstStack.versions.size(), std::size_t{2});
            QVERIFY(firstStack.languages.contains(QStringLiteral("RU")));
            QVERIFY(firstStack.languages.contains(QStringLiteral("EN")));

            for (const auto& v : firstStack.versions) {
                if (v.lang == QStringLiteral("RU")) ruUid = v.uid;
                if (v.lang == QStringLiteral("EN")) enUid = v.uid;
            }
            QVERIFY(!ruUid.isEmpty());
            QVERIFY(!enUid.isEmpty());

            // Auto recommendation prefers RU over EN with transparent Russian reasons
            QCOMPARE(firstStack.ranking.recommendedUid, ruUid);
            QVERIFY(!firstStack.ranking.versions.front().reasons.isEmpty());

            // 1. Enable "Стек версий" -> collapses 13 cards into 12!
            lv->setStackVersionsEnabled(true);
            QApplication::processEvents();
            QCOMPARE(lv->gridWidget()->count(), 12);

            bool foundStackCard = false;
            for (int i = 0; i < lv->gridWidget()->count(); ++i) {
                QListWidgetItem* card = lv->gridWidget()->item(i);
                if (card->data(ui::kCardRoleStackKey).toString() == groupKey) {
                    QCOMPARE(card->data(ui::kCardRoleStackCount).toInt(), 2);
                    QVERIFY(card->data(ui::kCardRoleStackLanguages).toString().contains(QStringLiteral("EN")));
                    QVERIFY(card->data(ui::kCardRoleStackLanguages).toString().contains(QStringLiteral("RU")));
                    QVERIFY(!card->data(ui::kCardRoleStackReason).toString().isEmpty());
                    foundStackCard = true;
                    break;
                }
            }
            QVERIFY(foundStackCard);

            // 2. Open VersionStackDialog -> verifies comparison info, reasons, and "Открыть" specific edition
            auto dlg = w.createVersionStackDialog(groupKey);
            QVERIFY(dlg != nullptr);
            QCOMPARE(dlg->editionRows().size(), std::size_t{2});
            for (const auto& row : dlg->editionRows()) {
                QVERIFY(!row.qualityLabel->text().isEmpty());
                QVERIFY(row.qualityLabel->text().contains(QStringLiteral("стр.")));
                QVERIFY(!row.reasonsLabel->text().isEmpty());
                if (row.uid == enUid) {
                    row.openBtn->click();
                }
            }
            QCOMPARE(dlg->chosenAction(), ui::VersionStackDialog::Action::OpenEdition);
            QVERIFY(dlg->chosenEdition().has_value());
            QCOMPARE(dlg->chosenEdition()->uid, enUid);

            // 3. Pin EN edition as best -> overrides C10 auto score!
            w.pinVersionInStack(groupKey, enUid);
            const auto pinnedOpt = lv->findVersionStack(groupKey);
            QVERIFY(pinnedOpt.has_value());
            QVERIFY(pinnedOpt->isPinned);
            QCOMPARE(pinnedOpt->representative.uid, enUid);
            QCOMPARE(pinnedOpt->ranking.recommendedUid, enUid);
            QVERIFY(pinnedOpt->ranking.manualOverride);

            // 4. Expand inline in grid -> restores 13 visible cards while stack toggle stays ON!
            lv->expandVersionStack(groupKey);
            QCOMPARE(lv->gridWidget()->count(), 13);
            lv->collapseAllVersionStacks();
            QCOMPARE(lv->gridWidget()->count(), 12);

            w.close();
        }

        // 5. Restart MainWindow -> stack toggle AND pinned EN edition survive restart!
        {
            ui::MainWindow w2(tmp.path());
            w2.show();
            w2.switchDemo();
            QVERIFY(w2.waitForTasks(15000));

            ui::LibraryView* lv2 = w2.libraryView();
            QVERIFY(lv2->isStackVersionsEnabled());
            QCOMPARE(lv2->gridWidget()->count(), 12);
            const auto pinnedAfterRestart = lv2->findVersionStack(groupKey);
            QVERIFY(pinnedAfterRestart.has_value());
            QVERIFY(pinnedAfterRestart->isPinned);
            QCOMPARE(pinnedAfterRestart->representative.uid, enUid);

            // 6. Split group permanently -> 13 cards, stack gone; Undo toast restores stack (12 cards)!
            w2.splitVersionStack(groupKey);
            QCOMPARE(lv2->gridWidget()->count(), 13);
            QVERIFY(!lv2->findVersionStack(groupKey).has_value());

            QVERIFY(w2.toastBar()->isVisible());
            w2.toastBar()->undoButton()->click();
            QApplication::processEvents();
            QCOMPARE(lv2->gridWidget()->count(), 12);
            QVERIFY(lv2->findVersionStack(groupKey).has_value());

            w2.close();
        }
    }
};

QTEST_MAIN(TestVersionStackD12)
#include "test_version_stack_d12.moc"
