#include "core/reading_state.hpp"
#include "ui/library_view.hpp"
#include "ui/main_window.hpp"
#include "ui/viewer.hpp"

#include <QApplication>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <algorithm>

using namespace mma;

class TestReadingStateD08 final : public QObject {
    Q_OBJECT

private slots:
    void restore_position_bookmarks_favorites_and_page_id_resilience_across_restart() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        QString targetUid;
        core::Item savedItem;

        {
            ui::MainWindow w(tmp.path());
            w.show();
            w.switchDemo();
            QVERIFY(w.startScan());
            QVERIFY(w.waitForTasks(15000));

            // Pick a 3-page demo item ("Тихая орбита" ch 1)
            for (const auto& it : w.items()) {
                if (it.title == QStringLiteral("Тихая орбита") && it.number == QStringLiteral("1")) {
                    savedItem = it;
                    targetUid = it.uid;
                    break;
                }
            }
            QVERIFY(!targetUid.isEmpty());
            QCOMPARE(savedItem.pages.size(), std::size_t{3});

            // Open viewer, bookmark page 3 (index 2), read back to page 2 (index 1), mark favorite
            auto pv = w.createPageViewer(savedItem, -1);
            pv->show();
            QCOMPARE(pv->currentIndex(), 0);
            pv->go(2);
            QVERIFY(pv->toggleBookmarkOnCurrentPage(QStringLiteral("Важный момент")));
            QVERIFY(pv->isCurrentPageBookmarked());
            pv->go(1);
            QVERIFY(!pv->isCurrentPageBookmarked());
            pv->toggleFavorite();
            QVERIFY(pv->isFavorite());
            pv->close();

            // Verify cover card data in LibraryView reflects progress & favorite immediately
            bool foundCard = false;
            for (int i = 0; i < w.libraryView()->gridWidget()->count(); ++i) {
                QListWidgetItem* card = w.libraryView()->gridWidget()->item(i);
                const int idx = card->data(ui::kCardRoleIndex).toInt();
                if (w.libraryView()->visibleItems()[static_cast<std::size_t>(idx)].uid == targetUid) {
                    QVERIFY(card->data(ui::kCardRoleProgress).toDouble() > 0.6);
                    QCOMPARE(card->data(ui::kCardRoleFavorite).toBool(), true);
                    QCOMPARE(card->data(ui::kCardRoleBookmarkCount).toInt(), 1);
                    foundCard = true;
                    break;
                }
            }
            QVERIFY(foundCard);
            w.close();
        }

        // --- Simulated restart: reopen same profile and verify persistence ---
        {
            ui::MainWindow w2(tmp.path());
            w2.show();
            w2.switchDemo();
            QVERIFY(w2.waitForTasks(15000));

            // SQLite schema version stayed strictly 1 (Python 1.8.0 compatible!)
            QCOMPARE(w2.store()->schemaVersion(), 1);

            const auto& rsMap = w2.readingStates();
            QVERIFY(rsMap.contains(targetUid));
            QCOMPARE(rsMap.value(targetUid).favorite, true);
            QCOMPARE(rsMap.value(targetUid).pageIndex, 1);
            QCOMPARE(rsMap.value(targetUid).bookmarks.size(), std::size_t{1});

            // Reopen PageViewer with startIndex=-1 -> restores page 2 (index 1) & bookmark on page 3 (index 2)
            core::Item reloaded;
            for (const auto& it : w2.items()) {
                if (it.uid == targetUid) {
                    reloaded = it;
                    break;
                }
            }
            QCOMPARE(reloaded.uid, targetUid);

            auto pv2 = w2.createPageViewer(reloaded, -1);
            QCOMPARE(pv2->currentIndex(), 1);
            QVERIFY(pv2->isFavorite());
            const auto bmIndices = pv2->resolvedBookmarkPageIndices();
            QCOMPARE(bmIndices.size(), std::size_t{1});
            QCOMPARE(bmIndices[0], 2);
            QVERIFY(pv2->jumpToBookmark(0));
            QCOMPARE(pv2->currentIndex(), 2);
            QVERIFY(pv2->isCurrentPageBookmarked());
            pv2->close();

            // Restore position back to index 1, then simulate a bonus cover inserted at front of edition!
            core::updateReadingPosition(*w2.store(), reloaded, 1);
            core::Item shiftedItem = reloaded;
            core::Page bonusCover;
            bonusCover.name = QStringLiteral("000_bonus.png");
            bonusCover.digest = QStringLiteral("aaaa1111bbbb2222");
            shiftedItem.pages.insert(shiftedItem.pages.begin(), bonusCover);

            auto pvShifted = std::make_unique<ui::PageViewer>(shiftedItem, w2.store(), -1, &w2);
            // Restored by page identifier (name/digest) -> old index 1 shifted to index 2!
            QCOMPARE(pvShifted->currentIndex(), 2);
            const auto shiftedBms = pvShifted->resolvedBookmarkPageIndices();
            QCOMPARE(shiftedBms.size(), std::size_t{1});
            // Old bookmark on index 2 ("3.png") shifted to index 3!
            QCOMPARE(shiftedBms[0], 3);
            pvShifted->close();

            w2.close();
        }
    }

    void next_chapter_respects_manual_story_order_and_skips() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        ui::MainWindow w(tmp.path());
        w.show();
        w.switchDemo();
        QVERIFY(w.startScan());
        QVERIFY(w.waitForTasks(15000));

        // Gather all 4 chapters of "Тихая орбита" sorted by chapter number 1..4
        std::vector<core::Item> orbit;
        for (const auto& it : w.items()) {
            if (it.title == QStringLiteral("Тихая орбита")) {
                orbit.push_back(it);
            }
        }
        QCOMPARE(static_cast<int>(orbit.size()), 4);
        std::sort(orbit.begin(), orbit.end(), [](const core::Item& a, const core::Item& b) {
            return a.number.toInt() < b.number.toInt();
        });

        // 1. Default order: Ch 1 -> Ch 2; banner hidden on page 0, visible on last page
        {
            auto pv = w.createPageViewer(orbit[0], 0);
            pv->show();
            QVERIFY(pv->nextChapter().has_value());
            QCOMPARE(pv->nextChapter()->uid, orbit[1].uid);
            QVERIFY(!pv->nextChapterBanner()->isVisible());

            pv->go(pv->pageCount() - 1);
            QVERIFY(pv->nextChapterBanner()->isVisible());

            QSignalSpy nextSpy(pv.get(), &ui::PageViewer::nextChapterRequested);
            pv->nextChapterButton()->click();
            QCOMPARE(nextSpy.count(), 1);
            QVERIFY(pv->pendingNextChapter().has_value());
            QCOMPARE(pv->pendingNextChapter()->uid, orbit[1].uid);
        }

        // 2. Skip Ch 2 slot via ("choice", slotSid, "skip") decision -> Ch 1 jumps directly to Ch 3!
        QString ch2SlotSid;
        for (const auto& s : w.series()) {
            if (s.title == QStringLiteral("Тихая орбита")) {
                for (const auto& sl : s.slotList) {
                    if (sl.selected.has_value() && sl.selected->uid == orbit[1].uid) {
                        ch2SlotSid = sl.sid;
                        break;
                    }
                }
            }
        }
        QVERIFY(!ch2SlotSid.isEmpty());
        w.store()->decide(QStringLiteral("choice"), ch2SlotSid, core::JsonValue(QStringLiteral("skip")),
                          QStringLiteral("skip ch2"));
        w.refreshFromStore();

        const auto nextAfterSkip = core::findNextChapter(orbit[0], w.items(), w.decisions(), w.series());
        QVERIFY(nextAfterSkip.has_value());
        QCOMPARE(nextAfterSkip->uid, orbit[2].uid);

        // Remove skip decision before testing custom manual story order
        w.store()->decide(QStringLiteral("choice"), ch2SlotSid, std::nullopt);

        // 3. Manual story order: Ch 4 -> Ch 1 -> Ch 3 (with Ch 2 excluded from story)
        core::JsonArray entries;
        auto addEntry = [&](const core::Item& it, const QString& lbl) {
            core::JsonArray pair;
            pair.push_back(core::JsonValue(it.uid));
            pair.push_back(core::JsonValue(lbl));
            entries.push_back(core::JsonValue(std::move(pair)));
        };
        addEntry(orbit[3], QStringLiteral("Глава 4"));
        addEntry(orbit[0], QStringLiteral("Глава 1"));
        addEntry(orbit[2], QStringLiteral("Глава 3"));

        core::JsonObject storyVal;
        storyVal.insert(QStringLiteral("title"), core::JsonValue(QStringLiteral("Тихая орбита (свой порядок)")));
        storyVal.insert(QStringLiteral("author"), core::JsonValue(QStringLiteral("Юки Аса")));
        storyVal.insert(QStringLiteral("entries"), core::JsonValue(std::move(entries)));
        w.store()->decide(QStringLiteral("story"), QStringLiteral("custom_orbit_story"),
                          core::JsonValue(std::move(storyVal)));
        w.refreshFromStore();

        const auto nextFrom4 = core::findNextChapter(orbit[3], w.items(), w.decisions(), w.series());
        QVERIFY(nextFrom4.has_value());
        QCOMPARE(nextFrom4->uid, orbit[0].uid);

        const auto nextFrom1 = core::findNextChapter(orbit[0], w.items(), w.decisions(), w.series());
        QVERIFY(nextFrom1.has_value());
        QCOMPARE(nextFrom1->uid, orbit[2].uid);

        const auto nextFrom3 = core::findNextChapter(orbit[2], w.items(), w.decisions(), w.series());
        QVERIFY(!nextFrom3.has_value());

        w.close();
    }
};

QTEST_MAIN(TestReadingStateD08)
#include "test_reading_state_d08.moc"
