#include "ui/dialogs.hpp"
#include "ui/library_view.hpp"
#include "ui/main_window.hpp"
#include "ui/style.hpp"

#include <QAbstractItemModel>
#include <QAction>
#include <QApplication>
#include <QFont>
#include <QFontMetrics>
#include <QMenu>
#include <QSignalSpy>
#include <QStyleOptionViewItem>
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

    void expanded_cards_fit_long_titles_chapter_badges_and_full_tooltips() {
        // 1. Chapter badge & title formatting (range, volume, marker, non-false-positive year check)
        core::Item rangeItem;
        rangeItem.uid = QStringLiteral("u1");
        rangeItem.path = QStringLiteral("C:/manga/[Kuroto] Gal Mama to Pakopako SEX 1-24.cbz");
        rangeItem.isArchive = true;
        rangeItem.title = QStringLiteral(
            "Gal Mama to Pakopako SEX ~ Hitozuma no Chouzetsu Teku ni Ore no Chinko wa Genkai Zecchou!!");
        rangeItem.author = QStringLiteral("Kuroto");
        rangeItem.number = QStringLiteral("1-24");

        QCOMPARE(ui::formatCardChapterBadge(rangeItem), QStringLiteral("Гл. 1-24"));
        const QString fullTitle = ui::formatCardDisplayTitle(rangeItem);
        QVERIFY(fullTitle.contains(QStringLiteral("Genkai Zecchou!!")));
        QVERIFY(fullTitle.endsWith(QStringLiteral("· Гл. 1-24")));

        // Does not confuse "24" inside "2024" with chapter 24
        core::Item yearItem;
        yearItem.title = QStringLiteral("Summer Anthology 2024");
        yearItem.number = QStringLiteral("24");
        QCOMPARE(ui::formatCardDisplayTitle(yearItem), QStringLiteral("Summer Anthology 2024 · Гл. 24"));

        // Does not duplicate when range is already standalone in title
        core::Item alreadyNamed;
        alreadyNamed.title = QStringLiteral("Gal Mama to Pakopako SEX Ch. 1-24");
        alreadyNamed.number = QStringLiteral("1-24");
        QCOMPARE(ui::formatCardDisplayTitle(alreadyNamed), QStringLiteral("Gal Mama to Pakopako SEX Ch. 1-24"));

        // Volume + chapter range combination
        core::Item volItem;
        volItem.title = QStringLiteral("После дождя");
        volItem.volume = QStringLiteral("2");
        volItem.number = QStringLiteral("10-18");
        QCOMPARE(ui::formatCardChapterBadge(volItem), QStringLiteral("Т.2 · Гл. 10-18"));
        QCOMPARE(ui::formatCardDisplayTitle(volItem), QStringLiteral("После дождя · Т.2 · Гл. 10-18"));

        // 2. Expanded 6-line title box fits long titles completely without ellipsis
        //    (scale test width only if Qt offscreen QPA has no system fonts and uses wide fallback glyphs)
        QFont cardFont(QStringLiteral("Segoe UI"));
        cardFont.setPixelSize(12);
        cardFont.setWeight(QFont::DemiBold);
        const int testWidth = std::max(198, QFontMetrics(cardFont).averageCharWidth() * 26);
        const QStringList lines = ui::wrapElidedLines(cardFont, testWidth, 6, fullTitle);
        QVERIFY(lines.size() >= 3 && lines.size() <= 6);
        const QString joined = lines.join(QLatin1Char(' '));
        QVERIFY2(!joined.contains(QChar(0x2026)), qPrintable(joined));
        QVERIFY2(joined.contains(QStringLiteral("Гл. 1-24")), qPrintable(joined));

        // Ultra-long text cleanly elides only on the 6th line
        const QString ultraLong = fullTitle + QLatin1Char(' ') + fullTitle + QLatin1Char(' ') + fullTitle;
        const QStringList elidedLines = ui::wrapElidedLines(cardFont, 198, 6, ultraLong);
        QCOMPARE(elidedLines.size(), 6);
        QVERIFY(elidedLines.last().endsWith(QChar(0x2026)));

        // 3. LibraryView card sizeHint is expanded and every card has an escaped full tooltip
        ui::LibraryView lv;
        lv.resize(1220, 760);
        lv.setData({rangeItem}, {}, {});
        QCOMPARE(lv.gridWidget()->count(), 1);

        QListWidgetItem* card = lv.gridWidget()->item(0);
        QVERIFY(card != nullptr);
        const QSize hint = lv.gridWidget()->itemDelegate()->sizeHint(QStyleOptionViewItem{},
                                                                     lv.gridWidget()->model()->index(0, 0));
        QVERIFY(hint.width() >= 220);
        QVERIFY(hint.height() >= 360);

        const QString tip = card->toolTip();
        QVERIFY(tip.contains(QStringLiteral("Genkai Zecchou!!")));
        QVERIFY(tip.contains(QStringLiteral("Гл. 1-24")));
        QVERIFY(tip.contains(QStringLiteral("[Kuroto] Gal Mama to Pakopako SEX 1-24.cbz")));
    }
};

QTEST_MAIN(TestLibraryUxD11)
#include "test_library_ux_d11.moc"
