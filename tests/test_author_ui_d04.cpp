#include "core/parser.hpp"
#include "core/win_paths.hpp"
#include "ui/author_dialogs.hpp"
#include "ui/library_view.hpp"
#include "ui/main_window.hpp"

#include <QApplication>
#include <QBuffer>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest/QtTest>

using namespace mma::core;
using namespace mma::ui;

namespace {

void addWorkFolder(const QString& root, const QString& folderName, const QColor& color) {
    const QString dir = QDir(root).filePath(folderName);
    QDir().mkpath(dir);
    QImage img(48, 64, QImage::Format_RGB32);
    img.fill(color);
    QByteArray png;
    QBuffer buf(&png);
    if (!buf.open(QIODevice::WriteOnly) || !img.save(&buf, "PNG")) qFatal("png failed");
    QFile f(QDir(dir).filePath(QStringLiteral("01.png")));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) qFatal("write failed");
    f.write(png);
}

}  // namespace

class AuthorUiD04Test : public QObject {
    Q_OBJECT

private slots:
    void multiselect_drag_merge_dupes_unmerge_reassign_and_suggestions_persist() {
        // Mirrors test_author_merge_and_identify::test_window_author_merge_drag_multiselect_dupes_and_ai_identify (D04 part)
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("МАНГА")));
        const QString profile = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("profile")));

        addWorkFolder(lib, QStringLiteral("[ANIM] First Work"), QColor("#3355aa"));
        addWorkFolder(lib, QStringLiteral("[ANIM×ノーリミット] Collab Work"), QColor("#5533aa"));
        addWorkFolder(lib, QStringLiteral("[Haruharudo] Good Spelling"), QColor("#33aa55"));
        addWorkFolder(lib, QStringLiteral("[Haurharudo] Typo Spelling"), QColor("#aa5533"));
        addWorkFolder(lib, QStringLiteral("[Ryoh-zoh] Konoka Press Ch 02"), QColor("#8844aa"));
        addWorkFolder(lib, QStringLiteral("[TWILIGHT DUSK (Aya) Kakeochi Shoujo"), QColor("#4488aa"));
        addWorkFolder(lib, QStringLiteral("Konoka Press"), QColor("#aa8833"));

        const QString animKey = canonicalAuthorKey(QStringLiteral("ANIM"));
        const QString animCollabKey = canonicalAuthorKey(QStringLiteral("ANIM×ノーリミット"));
        const QString haruKey = canonicalAuthorKey(QStringLiteral("Haruharudo"));
        const QString typoKey = canonicalAuthorKey(QStringLiteral("Haurharudo"));

        {
            MainWindow win(profile);
            win.show();
            QVERIFY(QTest::qWaitForWindowExposed(&win));

            AppConfig cfg = win.config();
            cfg.sources = {lib};
            win.applyConfig(cfg, true);
            QVERIFY(win.waitForTasks(15000));
            QCOMPARE(win.items().size(), std::size_t{7});

            // 1. Duplicate badge detects ANIM/ANIM× and Haruharudo/Haurharudo
            QVERIFY(win.libraryView()->duplicatePairs().size() >= 2);
            QVERIFY(win.libraryView()->dupesButton()->isVisible());
            QVERIFY(win.libraryView()->dupesButton()->text().contains(QStringLiteral("Дубли ·")));

            // 2. Suggestions badge detects Konoka Press -> Ryoh-zoh
            QVERIFY(!win.libraryView()->authorSuggestions().empty());
            QVERIFY(win.libraryView()->suggestAuthorsButton()->isVisible());

            // 3. Multi-select 2 authors in sidebar -> grid shows BOTH works & mergeSelectedButton visible
            AuthorListWidget* authors = win.libraryView()->authorsList();
            authors->clearSelection();
            int selectedCount = 0;
            for (int i = 0; i < authors->count(); ++i) {
                const QString k = authors->item(i)->data(Qt::UserRole).toString();
                if (k == animKey || k == animCollabKey) {
                    authors->item(i)->setSelected(true);
                    ++selectedCount;
                }
            }
            QCOMPARE(selectedCount, 2);
            QCoreApplication::processEvents();
            QVERIFY(win.libraryView()->mergeSelectedButton()->isVisible());
            QCOMPARE(win.libraryView()->gridWidget()->count(), 2);

            // 4. Drag-and-drop merge signal opens MergeAuthorsDialog and persists merge
            QTimer::singleShot(30, [&]() {
                if (auto* dlg = qobject_cast<MergeAuthorsDialog*>(QApplication::activeModalWidget())) {
                    dlg->mergeButton()->click();
                }
            });
            emit authors->mergeAuthorsDropped({animCollabKey}, animKey);
            QCoreApplication::processEvents();

            int animCount = 0;
            for (const Item& it : win.items()) {
                if (it.author == QStringLiteral("ANIM")) ++animCount;
            }
            QCOMPARE(animCount, 2);

            // 5. DuplicateAuthorsDialog merges Haruharudo / Haurharudo
            auto dupDlg = win.createDuplicateAuthorsDialog(&win);
            bool mergedHaru = false;
            for (const auto& pair : dupDlg->selectedPairs()) {
                if ((pair.keyA == haruKey && pair.keyB == typoKey) ||
                    (pair.keyA == typoKey && pair.keyB == haruKey)) {
                    win.mergeAuthors({pair.keyA, pair.keyB}, QStringLiteral("Haruharudo"));
                    mergedHaru = true;
                }
            }
            QVERIFY(mergedHaru);
            int haruCount = 0;
            for (const Item& it : win.items()) {
                if (it.author == QStringLiteral("Haruharudo")) ++haruCount;
            }
            QCOMPARE(haruCount, 2);

            // 6. LibraryAuthorSuggestionsDialog assigns Ryoh-zoh to Konoka Press
            auto sugDlg = win.createAuthorSuggestionsDialog(&win);
            const auto selectedSugs = sugDlg->selectedSuggestions();
            QVERIFY(!selectedSugs.empty());
            win.applyAuthorSuggestions(selectedSugs);
            int ryohCount = 0;
            for (const Item& it : win.items()) {
                if (it.author == QStringLiteral("Ryoh-zoh")) ++ryohCount;
            }
            QCOMPARE(ryohCount, 2);

            // 7. Reassign item directly (and test undo toast!)
            const Item target = win.items()[0];
            const QString origAuthor = target.author;
            win.assignAuthorToItems({target}, QStringLiteral("Custom Reassigned"));
            bool sawReassigned = false;
            for (const Item& it : win.items()) {
                if (it.uid == target.uid && it.author == QStringLiteral("Custom Reassigned")) {
                    sawReassigned = true;
                }
            }
            QVERIFY(sawReassigned);
            QVERIFY(win.toastBar()->isVisible());
            win.toastBar()->undoButton()->click();
            QCoreApplication::processEvents();
            for (const Item& it : win.items()) {
                if (it.uid == target.uid) QCOMPARE(it.author, origAuthor);
            }

            win.close();
        }

        // 8. Restart window -> merges & suggestions survived, AND Unmerge splits ANIM back cleanly!
        MainWindow restarted(profile);
        restarted.show();
        QVERIFY(QTest::qWaitForWindowExposed(&restarted));

        int animAfterRestart = 0;
        int ryohAfterRestart = 0;
        for (const Item& it : restarted.items()) {
            if (it.author == QStringLiteral("ANIM")) ++animAfterRestart;
            if (it.author == QStringLiteral("Ryoh-zoh")) ++ryohAfterRestart;
        }
        QCOMPARE(animAfterRestart, 2);
        QCOMPARE(ryohAfterRestart, 2);

        auto unmergeDlg = restarted.createUnmergeAuthorDialog(animKey, QStringLiteral("ANIM"), &restarted);
        const QStringList subs = unmergeDlg->selectedSubjects();
        QVERIFY(!subs.isEmpty());
        QVERIFY(restarted.unmergeAuthorAliases(subs) > 0);

        int animAfterUnmerge = 0;
        int collabAfterUnmerge = 0;
        for (const Item& it : restarted.items()) {
            if (it.author == QStringLiteral("ANIM")) ++animAfterUnmerge;
            if (it.author == QStringLiteral("ANIM×ノーリミット")) ++collabAfterUnmerge;
        }
        QCOMPARE(animAfterUnmerge, 1);
        QCOMPARE(collabAfterUnmerge, 1);

        restarted.close();
    }
};

QTEST_MAIN(AuthorUiD04Test)
#include "test_author_ui_d04.moc"
