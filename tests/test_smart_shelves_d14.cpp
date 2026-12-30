#include "core/reading_state.hpp"
#include "core/win_paths.hpp"
#include "ui/library_view.hpp"
#include "ui/main_window.hpp"

#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma;

class TestSmartShelvesD14 final : public QObject {
    Q_OBJECT

private slots:
    void all_six_smart_shelves_filter_and_update_dynamically() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        ui::MainWindow w(tmp.path());
        w.show();
        w.switchDemo();
        QVERIFY(w.startScan());
        QVERIFY(w.waitForTasks(15000));

        ui::LibraryView* lv = w.libraryView();
        QVERIFY(lv != nullptr);
        QVERIFY(lv->smartShelvesList() != nullptr);
        QCOMPARE(lv->smartShelvesList()->count(), 6);

        // Verify all 6 required shelf labels exist
        QStringList labels;
        for (int i = 0; i < lv->smartShelvesList()->count(); ++i) {
            labels.append(lv->smartShelvesList()->item(i)->text());
        }
        QVERIFY(labels[0].startsWith(QStringLiteral("Продолжить чтение")));
        QVERIFY(labels[1].startsWith(QStringLiteral("Избранное")));
        QVERIFY(labels[2].startsWith(QStringLiteral("Новое за неделю")));
        QVERIFY(labels[3].startsWith(QStringLiteral("Дубликаты и версии")));
        QVERIFY(labels[4].startsWith(QStringLiteral("Неполные серии")));
        QVERIFY(labels[5].startsWith(QStringLiteral("На разбор")));

        // Initial demo state:
        // - Continue reading: 0
        // - Favorites: 0
        // - New this week: all 13 demo works (just generated)
        // - Dupes & versions: 2 ("После дождя" ch 2 RU & EN)
        // - Incomplete series: 2 ("Сад комет" ch 1 & ch 3, missing ch 2!)
        // - To sort: > 0 (unassigned + untagged works)
        QCOMPARE(lv->smartShelfCount(QStringLiteral("continue")), 0);
        QCOMPARE(lv->smartShelfCount(QStringLiteral("favorites")), 0);
        QCOMPARE(lv->smartShelfCount(QStringLiteral("new_week")), 13);
        QCOMPARE(lv->smartShelfCount(QStringLiteral("dupes_versions")), 2);
        QCOMPARE(lv->smartShelfCount(QStringLiteral("incomplete_series")), 2);
        const int initialToSort = lv->smartShelfCount(QStringLiteral("to_sort"));
        QVERIFY(initialToSort > 0);

        // 1. Backdate one work's files to 30 days ago and rescan -> "Новое за неделю" drops from 13 to 12!
        const core::Item agedItem = w.items().front();
        const QDateTime oldTime = QDateTime::currentDateTimeUtc().addDays(-30);
        for (const auto& pg : agedItem.pages) {
            QFile f(QDir(agedItem.path).filePath(pg.name));
            if (f.open(QIODevice::ReadWrite)) {
                f.setFileTime(oldTime, QFileDevice::FileModificationTime);
                f.close();
            }
        }
        QVERIFY(w.startScan());
        QVERIFY(w.waitForTasks(15000));
        QCOMPARE(lv->smartShelfCount(QStringLiteral("new_week")), 12);

        // 2. Reading progress updates "Продолжить чтение" live (0 -> 1 -> 0 when finished!)
        const core::Item readingItem = w.items()[0];
        QVERIFY(readingItem.pages.size() >= 3);
        {
            auto pv = w.createPageViewer(readingItem, 0);
            pv->go(1);  // page 2 of 3 -> in progress!
            pv->close();
        }
        QCOMPARE(lv->smartShelfCount(QStringLiteral("continue")), 1);
        lv->selectSmartShelf(QStringLiteral("continue"));
        QCOMPARE(lv->gridWidget()->count(), 1);
        QCOMPARE(lv->visibleItems().front().uid, readingItem.uid);

        // Finish reading last page -> leaves "Продолжить чтение"!
        {
            auto pv = w.createPageViewer(readingItem, 2);  // page 3 of 3 -> finished!
            pv->close();
        }
        QCOMPARE(lv->smartShelfCount(QStringLiteral("continue")), 0);
        QCOMPARE(lv->gridWidget()->count(), 0);

        // 3. Favorites shelf updates live when toggling favorite!
        w.toggleFavorite(w.items()[0].uid);
        w.toggleFavorite(w.items()[1].uid);
        QCOMPARE(lv->smartShelfCount(QStringLiteral("favorites")), 2);
        lv->selectSmartShelf(QStringLiteral("favorites"));
        QCOMPARE(lv->gridWidget()->count(), 2);

        // Clicking the removable shelf chip clears the active shelf cleanly
        QVERIFY(lv->filterChipsBar()->isVisible());
        QVERIFY(!lv->activeFilterChips().empty());
        lv->activeFilterChips().front()->click();
        QApplication::processEvents();
        QVERIFY(lv->activeSmartShelf().isEmpty());
        QCOMPARE(lv->gridWidget()->count(), 13);

        // 4. Incomplete series shelf filters strictly to "Сад комет" (2 chapters)
        lv->selectSmartShelf(QStringLiteral("incomplete_series"));
        QCOMPARE(lv->gridWidget()->count(), 2);
        for (const auto& it : lv->visibleItems()) {
            QCOMPARE(it.title, QStringLiteral("Сад комет"));
        }
        lv->selectSmartShelf({});

        // 5. Adding tags to an already-authored, non-conflict work removes it from "На разбор"!
        QString cleanItemUid;
        for (const auto& it : w.items()) {
            if (!it.author.isEmpty() && it.conflicts.isEmpty()) {
                cleanItemUid = it.uid;
                break;
            }
        }
        QVERIFY(!cleanItemUid.isEmpty());
        core::WorkMetaPatch tagPatch;
        tagPatch.tags = QStringLiteral("slice of life");
        w.store()->saveWorkMeta(cleanItemUid, tagPatch);
        w.refreshFromStore();
        QCOMPARE(lv->smartShelfCount(QStringLiteral("to_sort")), initialToSort - 1);

        // 6. Splitting the version stack updates "Дубликаты и версии" live (2 -> 0)!
        QVERIFY(!lv->allVersionStacks().empty());
        w.splitVersionStack(lv->allVersionStacks().front().groupKey);
        QCOMPARE(lv->smartShelfCount(QStringLiteral("dupes_versions")), 0);

        w.close();
    }
};

QTEST_MAIN(TestSmartShelvesD14)
#include "test_smart_shelves_d14.moc"
