#include "ui/dialogs.hpp"
#include "ui/library_view.hpp"
#include "ui/main_window.hpp"

#include <QAbstractItemModel>
#include <QAction>
#include <QApplication>
#include <QMenu>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma;

namespace {

QStringList completerValues(QCompleter* comp) {
    QStringList out;
    if (comp == nullptr || comp->model() == nullptr) return out;
    QAbstractItemModel* m = comp->model();
    for (int i = 0; i < m->rowCount(); ++i) {
        out.append(m->index(i, 0).data().toString());
    }
    return out;
}

}  // namespace

class TestLibraryUxD11 final : public QObject {
    Q_OBJECT

private slots:
    void search_placeholder_removable_filter_chips_and_autocomplete() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        ui::MainWindow w(tmp.path());
        w.show();
        w.switchDemo();
        QVERIFY(w.startScan());
        QVERIFY(w.waitForTasks(15000));

        // Seed tags on first demo work so tag autocomplete has concrete tags
        QVERIFY(!w.items().empty());
        core::WorkMetaPatch patch;
        patch.tags = QStringLiteral("full color, drama, fantasy");
        w.store()->saveWorkMeta(w.items().front().uid, patch);
        w.refreshFromStore();

        ui::LibraryView* lv = w.libraryView();
        QVERIFY(lv != nullptr);

        // 1. Exact simplified search placeholder
        QCOMPARE(lv->searchEdit()->placeholderText(), QStringLiteral("Поиск по названию, автору или тегу…"));

        // 2. Autocomplete in LibraryView::searchEdit contains both authors and #tags
        QVERIFY(lv->searchCompleter() != nullptr);
        const QStringList searchComp = completerValues(lv->searchCompleter());
        QVERIFY(searchComp.contains(QStringLiteral("Аки Мори")));
        QVERIFY(searchComp.contains(QStringLiteral("Юки Аса")));
        QVERIFY(searchComp.contains(QStringLiteral("#full color")));
        QVERIFY(searchComp.contains(QStringLiteral("#drama")));

        // 3. Autocomplete in EditItemDialog (authors + comma-aware tags)
        auto editDlg = w.createEditItemDialog(w.items().front());
        QVERIFY(editDlg->authorCompleter() != nullptr);
        QVERIFY(editDlg->tagsCompleter() != nullptr);
        QVERIFY(completerValues(editDlg->authorCompleter()).contains(QStringLiteral("Аки Мори")));
        QVERIFY(completerValues(editDlg->tagsCompleter()).contains(QStringLiteral("full color")));
        QVERIFY(completerValues(editDlg->tagsCompleter()).contains(QStringLiteral("fantasy")));

        editDlg->tagsEdit()->setText(QStringLiteral("full color, fan"));
        editDlg->applyTagCompletion(QStringLiteral("fantasy"));
        QCOMPARE(editDlg->tagsEdit()->text(), QStringLiteral("full color, fantasy"));

        // 4. Removable active filter chips
        QVERIFY(!lv->filterChipsBar()->isVisible());
        QCOMPARE(lv->activeFilterChips().size(), std::size_t{0});

        const int totalCount = lv->gridWidget()->count();
        QVERIFY(totalCount >= 10);

        lv->selectAuthorKey(core::canonicalAuthorKey(QStringLiteral("Аки Мори")));
        const int ruIdx = lv->langCombo()->findData(QStringLiteral("RU"));
        QVERIFY(ruIdx >= 0);
        lv->langCombo()->setCurrentIndex(ruIdx);
        lv->minPagesSpin()->setValue(3);
        lv->addIncludeTagFilter(QStringLiteral("drama"));
        QApplication::processEvents();

        QVERIFY(lv->filterChipsBar()->isVisible());
        QCOMPARE(lv->activeFilterChips().size(), std::size_t{4});

        // Click each removable chip until all filters are cleared
        while (!lv->activeFilterChips().empty()) {
            const std::size_t before = lv->activeFilterChips().size();
            lv->activeFilterChips().front()->click();
            QApplication::processEvents();
            QCOMPARE(lv->activeFilterChips().size(), before - 1);
        }
        QVERIFY(!lv->filterChipsBar()->isVisible());
        QCOMPARE(lv->gridWidget()->count(), totalCount);

        w.close();
    }

    void compact_context_menu_has_core_actions_find_author_tags_and_more_submenu() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        ui::MainWindow w(tmp.path());
        w.show();
        w.switchDemo();
        QVERIFY(w.startScan());
        QVERIFY(w.waitForTasks(15000));

        ui::LibraryView* lv = w.libraryView();
        QVERIFY(!lv->visibleItems().empty());

        const std::vector<core::Item> sel = {lv->visibleItems().front()};
        auto menu = lv->buildCardContextMenu(sel);
        QVERIFY(menu != nullptr);

        int topLevelCount = 0;
        bool hasFindAuthorAndTags = false;
        QMenu* moreSubmenu = nullptr;
        QAction* findAction = nullptr;
        QAction* favAction = nullptr;

        for (QAction* act : menu->actions()) {
            if (act->isSeparator()) continue;
            ++topLevelCount;
            if (act->text() == QStringLiteral("Найти автора и теги")) {
                hasFindAuthorAndTags = true;
                findAction = act;
            }
            if (act->text().contains(QStringLiteral("избранн"), Qt::CaseInsensitive)) {
                favAction = act;
            }
            if (act->menu() != nullptr && act->text() == QStringLiteral("Ещё")) {
                moreSubmenu = act->menu();
            }
        }

        // Strictly 7-8 core top-level actions, rare ones grouped in «Ещё», «Найти автора и теги» present
        QVERIFY2(topLevelCount >= 7 && topLevelCount <= 8,
                 qPrintable(QStringLiteral("Expected 7-8 top-level items, got %1").arg(topLevelCount)));
        QVERIFY(hasFindAuthorAndTags);
        QVERIFY(moreSubmenu != nullptr);
        QVERIFY(moreSubmenu->actions().size() >= 2);
        QVERIFY(findAction != nullptr);
        QVERIFY(favAction != nullptr);

        QSignalSpy findSpy(lv, &ui::LibraryView::requestFindAuthorAndTags);
        QTimer::singleShot(20, this, []() {
            if (auto* dlg = qobject_cast<QDialog*>(QApplication::activeModalWidget())) {
                dlg->reject();
            }
        });
        findAction->trigger();
        QCOMPARE(findSpy.count(), 1);

        QSignalSpy favSpy(lv, &ui::LibraryView::requestToggleFavorite);
        favAction->trigger();
        QCOMPARE(favSpy.count(), 1);

        w.close();
    }
};

QTEST_MAIN(TestLibraryUxD11)
#include "test_library_ux_d11.moc"
