#include "core/json_codec.hpp"
#include "core/parser.hpp"
#include "ui/author_dialogs.hpp"
#include "ui/builder_view.hpp"
#include "ui/library_view.hpp"
#include "ui/main_window.hpp"

#include <QApplication>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest/QtTest>

#include <memory>

using namespace mma;

namespace {

bool sendDragAndDrop(QWidget* target, const QPoint& pos, const QMimeData* mime) {
    QDragEnterEvent enterEv(pos, Qt::CopyAction, mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(target, &enterEv);
    if (!enterEv.isAccepted()) {
        return false;
    }
    QDragMoveEvent moveEv(pos, Qt::CopyAction, mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(target, &moveEv);
    if (!moveEv.isAccepted()) {
        return false;
    }
    QDropEvent dropEv(QPointF(pos), Qt::CopyAction, mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(target, &dropEv);
    return dropEv.isAccepted();
}

QPoint itemCenter(QListWidget* list, int row) {
    QListWidgetItem* li = list->item(row);
    return li != nullptr ? list->visualItemRect(li).center() : QPoint(-1, -1);
}

}  // namespace

class TestDragDropD15 final : public QObject {
    Q_OBJECT

private slots:
    void shift_range_and_ctrl_multiselect_encode_cards_in_display_order() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        ui::MainWindow w(tmp.path());
        w.show();
        w.switchDemo();
        QVERIFY(w.startScan());
        QVERIFY(w.waitForTasks(15000));

        ui::LibraryCardGrid* grid = w.libraryView()->cardGrid();
        QVERIFY(grid != nullptr);
        QVERIFY(grid->count() >= 8);
        QApplication::processEvents();

        // Click row 1, then Shift-click row 4 -> contiguous range [1, 2, 3, 4]
        QTest::mouseClick(grid->viewport(), Qt::LeftButton, Qt::NoModifier, itemCenter(grid, 1));
        QTest::mouseClick(grid->viewport(), Qt::LeftButton, Qt::ShiftModifier, itemCenter(grid, 4));
        QApplication::processEvents();

        QVERIFY(!grid->item(0)->isSelected());
        QVERIFY(grid->item(1)->isSelected());
        QVERIFY(grid->item(2)->isSelected());
        QVERIFY(grid->item(3)->isSelected());
        QVERIFY(grid->item(4)->isSelected());
        QVERIFY(!grid->item(5)->isSelected());

        // Ctrl-click row 2 -> deselects row 2; Ctrl-click row 6 -> adds row 6 -> [1, 3, 4, 6]
        QTest::mouseClick(grid->viewport(), Qt::LeftButton, Qt::ControlModifier, itemCenter(grid, 2));
        QTest::mouseClick(grid->viewport(), Qt::LeftButton, Qt::ControlModifier, itemCenter(grid, 6));
        QApplication::processEvents();

        const QStringList expectedUids = {
            w.libraryView()->visibleItems()[1].uid,
            w.libraryView()->visibleItems()[3].uid,
            w.libraryView()->visibleItems()[4].uid,
            w.libraryView()->visibleItems()[6].uid,
        };
        QCOMPARE(grid->selectedUidsInDisplayOrder(), expectedUids);

        std::unique_ptr<QMimeData> mime(grid->createDragMimeData());
        QVERIFY(mime != nullptr);
        QVERIFY(mime->hasFormat(QString::fromUtf8(ui::kItemUidsMime)));
        const auto parsed = core::parseJson(mime->data(QString::fromUtf8(ui::kItemUidsMime)));
        QVERIFY(parsed.has_value() && parsed->isArray());
        QCOMPARE(parsed->asArray().size(), std::size_t{4});
        for (int i = 0; i < 4; ++i) {
            QCOMPARE(parsed->asArray()[static_cast<std::size_t>(i)].toString(), expectedUids[i]);
        }

        w.close();
    }

    void drop_cards_on_author_offers_reassign_cancel_undo_self_repeat_and_rejects_invalid_target() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        ui::MainWindow w(tmp.path());
        w.show();
        w.switchDemo();
        QVERIFY(w.startScan());
        QVERIFY(w.waitForTasks(15000));
        QApplication::processEvents();

        ui::LibraryView* lv = w.libraryView();
        ui::AuthorListWidget* authors = lv->authorsList();

        // Find 2 cards authored by "Аки Мори"
        QStringList akiUids;
        for (const auto& it : lv->visibleItems()) {
            if (it.author == QStringLiteral("Аки Мори")) {
                akiUids.append(it.uid);
                if (akiUids.size() == 2) break;
            }
        }
        QCOMPARE(akiUids.size(), 2);

        QMimeData mime;
        mime.setData(QString::fromUtf8(ui::kItemUidsMime),
                     core::dumpJson(core::JsonValue(core::toJsonArray(akiUids))).toUtf8());

        // Find rows for "__all__", "__none__", "Аки Мори", and "Юки Аса"
        int allRow = -1, noneRow = -1, akiRow = -1, yukiRow = -1;
        const QString akiKey = core::canonicalAuthorKey(QStringLiteral("Аки Мори"));
        const QString yukiKey = core::canonicalAuthorKey(QStringLiteral("Юки Аса"));
        for (int r = 0; r < authors->count(); ++r) {
            const QString k = authors->item(r)->data(Qt::UserRole).toString();
            if (k == QLatin1String("__all__")) allRow = r;
            else if (k == QLatin1String("__none__")) noneRow = r;
            else if (k == akiKey) akiRow = r;
            else if (k == yukiKey) yukiRow = r;
        }
        QVERIFY(allRow >= 0 && noneRow >= 0 && akiRow >= 0 && yukiRow >= 0);

        // 1. Dropping onto invalid targets (__all__ and __none__) is safely rejected!
        QVERIFY(!sendDragAndDrop(authors->viewport(), itemCenter(authors, allRow), &mime));
        QVERIFY(!sendDragAndDrop(authors->viewport(), itemCenter(authors, noneRow), &mime));

        // 2. Dropping onto self-author ("Аки Мори") is a safe no-op (no dialog, no change)
        QVERIFY(sendDragAndDrop(authors->viewport(), itemCenter(authors, akiRow), &mime));
        QApplication::processEvents();
        for (const auto& it : w.items()) {
            if (akiUids.contains(it.uid)) QCOMPARE(it.author, QStringLiteral("Аки Мори"));
        }

        // 3. Drop onto "Юки Аса" -> offers ReassignAuthorDialog -> click CANCEL -> no change!
        bool sawDialogOnCancel = false;
        QTimer::singleShot(25, this, [&sawDialogOnCancel]() {
            if (auto* dlg = qobject_cast<ui::ReassignAuthorDialog*>(QApplication::activeModalWidget())) {
                sawDialogOnCancel = (dlg->chosenAuthor() == QStringLiteral("Юки Аса"));
                dlg->reject();
            }
        });
        QVERIFY(sendDragAndDrop(authors->viewport(), itemCenter(authors, yukiRow), &mime));
        QVERIFY(sawDialogOnCancel);
        for (const auto& it : w.items()) {
            if (akiUids.contains(it.uid)) QCOMPARE(it.author, QStringLiteral("Аки Мори"));
        }

        // 4. Drop onto "Юки Аса" -> CONFIRM -> both items reassigned -> UNDO restores "Аки Мори"!
        bool confirmedDialog = false;
        QTimer::singleShot(25, this, [&confirmedDialog]() {
            if (auto* dlg = qobject_cast<ui::ReassignAuthorDialog*>(QApplication::activeModalWidget())) {
                confirmedDialog = true;
                dlg->applyButton()->click();
            }
        });
        QVERIFY(sendDragAndDrop(authors->viewport(), itemCenter(authors, yukiRow), &mime));
        QVERIFY(confirmedDialog);

        int movedCount = 0;
        for (const auto& it : w.items()) {
            if (akiUids.contains(it.uid) && it.author == QStringLiteral("Юки Аса")) {
                ++movedCount;
            }
        }
        QCOMPARE(movedCount, 2);

        // Undo toast restores both cards back to "Аки Мори"
        QVERIFY(w.toastBar()->isVisible());
        w.toastBar()->undoButton()->click();
        QApplication::processEvents();
        for (const auto& it : w.items()) {
            if (akiUids.contains(it.uid)) QCOMPARE(it.author, QStringLiteral("Аки Мори"));
        }

        w.close();
    }

    void drop_cards_on_builder_tab_adds_in_order_deduplicates_undoes_and_rejects_other_tabs() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        ui::MainWindow w(tmp.path());
        w.show();
        w.switchDemo();
        QVERIFY(w.startScan());
        QVERIFY(w.waitForTasks(15000));
        QApplication::processEvents();

        const auto& vis = w.libraryView()->visibleItems();
        QVERIFY(vis.size() >= 5);
        const QStringList batch1 = {vis[0].uid, vis[1].uid, vis[2].uid};
        QMimeData mime1;
        mime1.setData(QString::fromUtf8(ui::kItemUidsMime),
                      core::dumpJson(core::JsonValue(core::toJsonArray(batch1))).toUtf8());

        // 1. Invalid tab targets (Библиотека=0, Связи=1, Готовые=3) safely reject drops!
        QVERIFY(!sendDragAndDrop(w.navButton(0), QPoint(10, 10), &mime1));
        QVERIFY(!sendDragAndDrop(w.navButton(1), QPoint(10, 10), &mime1));
        QVERIFY(!sendDragAndDrop(w.navButton(3), QPoint(10, 10), &mime1));
        QCOMPARE(w.builderView()->chaptersList()->count(), 0);

        // 2. Valid target ("Сборка" = tab 2) appends exact 3 chapters in exact order!
        QVERIFY(sendDragAndDrop(w.navButton(2), QPoint(10, 10), &mime1));
        QCOMPARE(w.builderView()->chaptersList()->count(), 3);
        QCOMPARE(w.navButton(2)->text(), QStringLiteral("Сборка · 3"));
        const auto q1 = w.builderView()->queuedItems();
        QCOMPARE(q1[0].uid, batch1[0]);
        QCOMPARE(q1[1].uid, batch1[1]);
        QCOMPARE(q1[2].uid, batch1[2]);

        // 3. Repeat/overlapping drop ([vis[1], vis[2], vis[4]]) deduplicates and appends ONLY vis[4]!
        const QStringList batch2 = {vis[1].uid, vis[2].uid, vis[4].uid};
        QMimeData mime2;
        mime2.setData(QString::fromUtf8(ui::kItemUidsMime),
                      core::dumpJson(core::JsonValue(core::toJsonArray(batch2))).toUtf8());
        QVERIFY(sendDragAndDrop(w.navButton(2), QPoint(10, 10), &mime2));
        QCOMPARE(w.builderView()->chaptersList()->count(), 4);
        const auto q2 = w.builderView()->queuedItems();
        QCOMPARE(q2[0].uid, batch1[0]);
        QCOMPARE(q2[1].uid, batch1[1]);
        QCOMPARE(q2[2].uid, batch1[2]);
        QCOMPARE(q2[3].uid, vis[4].uid);

        // 4. Undo removes only the newly added chapter (vis[4]), keeping the first 3 intact!
        QVERIFY(w.toastBar()->isVisible());
        w.toastBar()->undoButton()->click();
        QApplication::processEvents();
        QCOMPARE(w.builderView()->chaptersList()->count(), 3);
        QCOMPARE(w.builderView()->queuedItems()[2].uid, batch1[2]);

        w.close();
    }
};

QTEST_MAIN(TestDragDropD15)
#include "test_drag_drop_d15.moc"
