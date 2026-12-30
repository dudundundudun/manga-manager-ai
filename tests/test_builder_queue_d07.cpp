#include "core/win_paths.hpp"
#include "ui/builder_view.hpp"
#include "ui/main_window.hpp"
#include "ui/research_dialog.hpp"

#include <QApplication>
#include <QDir>
#include <QDirIterator>
#include <QDropEvent>
#include <QImage>
#include <QMimeData>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QUrl>
#include <QtTest/QtTest>

using namespace mma;

namespace {

int countFilesInDir(const QString& dirPath) {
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

void writeSolidPng(const QString& path, const QColor& color) {
    QImage img(40, 56, QImage::Format_RGB32);
    img.fill(color);
    QVERIFY2(img.save(path, "PNG"), qPrintable(path));
}

}  // namespace

class TestBuilderQueueD07 final : public QObject {
    Q_OBJECT

private slots:
    void demo_library_builder_queue_reorder_version_and_dry_run_no_publish() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        ui::MainWindow w(tmp.path());
        w.show();
        w.switchDemo();
        QVERIFY(w.startScan());
        QVERIFY(w.waitForTasks(15000));

        // Demo library shows >= 10 cards and >= 3 authors (matches Python test_window)
        QCOMPARE(w.activeTab(), 0);
        QVERIFY2(w.libraryView()->gridWidget()->count() >= 10,
                 qPrintable(QStringLiteral("Expected >=10 cards, got %1").arg(w.libraryView()->gridWidget()->count())));
        QVERIFY(w.libraryView()->authorsList()->count() >= 3);

        // Filter to "Без автора", verify non-empty, return to "Все работы"
        w.libraryView()->selectAuthorKey(QStringLiteral("__none__"));
        QApplication::processEvents();
        QVERIFY(w.libraryView()->gridWidget()->count() > 0);
        w.libraryView()->selectAuthorKey(QStringLiteral("__all__"));
        QApplication::processEvents();

        // Collect 3 RU chapters of "После дождя" and send to Builder
        std::vector<core::Item> chosen;
        for (const auto& it : w.items()) {
            if (it.title == QStringLiteral("После дождя") && it.lang == QStringLiteral("RU")) {
                chosen.push_back(it);
            }
        }
        QCOMPARE(static_cast<int>(chosen.size()), 3);

        // Sort chapters 1, 2, 3 deterministically before sending
        std::sort(chosen.begin(), chosen.end(), [](const core::Item& a, const core::Item& b) {
            return a.number < b.number;
        });

        emit w.libraryView()->sendToBuilder(chosen);
        QApplication::processEvents();

        QCOMPARE(w.activeTab(), 2);
        QCOMPARE(w.builderView()->chaptersList()->count(), 3);
        QCOMPARE(w.builderView()->titleEdit()->text(), QStringLiteral("После дождя"));
        QCOMPARE(w.builderView()->authorEdit()->text(), QStringLiteral("Аки Мори"));
        QVERIFY(w.builderView()->buildButton()->isEnabled());
        QCOMPARE(w.builderView()->pageRangeForRow(0), QStringLiteral("001–003"));
        QCOMPARE(w.builderView()->pageRangeForRow(1), QStringLiteral("004–006"));
        QCOMPARE(w.builderView()->pageRangeForRow(2), QStringLiteral("007–009"));

        // Reorder first two chapters down then back up
        const QString firstUid = w.builderView()->queuedItems()[0].uid;
        const QString secondUid = w.builderView()->queuedItems()[1].uid;
        w.builderView()->chaptersList()->setCurrentRow(0);
        QVERIFY(w.builderView()->shiftRow(1));
        QCOMPARE(w.builderView()->queuedItems()[0].uid, secondUid);
        QCOMPARE(w.builderView()->queuedItems()[1].uid, firstUid);
        QVERIFY(w.builderView()->shiftRow(-1));
        QCOMPARE(w.builderView()->queuedItems()[0].uid, firstUid);
        QCOMPARE(w.builderView()->queuedItems()[1].uid, secondUid);

        // Version switch on chapter 2: demo has both RU and EN for "После дождя" chapter 2!
        const auto alts = w.builderView()->alternativeVersionsForRow(1);
        QVERIFY2(alts.size() >= 2, "Chapter 2 of 'После дождя' must have RU and EN editions");
        w.builderView()->chaptersList()->setCurrentRow(1);
        QVERIFY(w.builderView()->versionButton()->isEnabled());

        core::Item enEdition;
        bool foundEn = false;
        for (const auto& opt : alts) {
            if (opt.lang == QStringLiteral("EN")) {
                enEdition = opt;
                foundEn = true;
                break;
            }
        }
        QVERIFY(foundEn);
        QVERIFY(w.builderView()->replaceRowItem(1, enEdition));
        QCOMPARE(w.builderView()->queuedItems()[1].lang, QStringLiteral("EN"));
        QCOMPARE(w.builderView()->queuedItems()[1].uid, enEdition.uid);

        // Switch back via VersionPickerDialog selection logic
        ui::VersionPickerDialog vDlg(QStringLiteral("Глава 2"), alts, enEdition.uid, &w);
        QVERIFY(vDlg.listWidget()->count() >= 2);
        QVERIFY(w.builderView()->replaceRowItem(1, chosen[1]));
        QCOMPARE(w.builderView()->queuedItems()[1].lang, QStringLiteral("RU"));

        // Dry-run confirmation preview: plan builds cleanly, Cancel & Confirm NEVER write files to target!
        const QString targetDir = w.config().target;
        QCOMPARE(countFilesInDir(targetDir), 0);

        ui::BuildRequestPayload payload;
        payload.title = w.builderView()->titleEdit()->text();
        payload.author = w.builderView()->authorEdit()->text();
        payload.items = w.builderView()->queuedItems();
        payload.archive = w.builderView()->archiveCombo()->currentData().toString();

        QString err;
        auto confirmDlg = w.createBuildConfirmDialog(payload, &err);
        QVERIFY2(confirmDlg != nullptr, qPrintable(err));
        QVERIFY(confirmDlg->destinationText().contains(QStringLiteral("Аки Мори")));
        QVERIFY(confirmDlg->destinationText().contains(QStringLiteral("После дождя")));
        QVERIFY(confirmDlg->previewDetails().contains(QStringLiteral("001.png")));

        // Cancel leaves queue intact and target empty
        confirmDlg->cancelButton()->click();
        QVERIFY(!confirmDlg->wasConfirmed());
        QCOMPARE(w.builderView()->chaptersList()->count(), 3);
        QCOMPARE(countFilesInDir(targetDir), 0);

        // Even confirming dry-run preview in Stage D creates ZERO files in targetDir!
        auto confirmDlg2 = w.createBuildConfirmDialog(payload, &err);
        QVERIFY(confirmDlg2 != nullptr);
        confirmDlg2->confirmButton()->click();
        QVERIFY(confirmDlg2->wasConfirmed());
        QCOMPARE(countFilesInDir(targetDir), 0);

        w.close();
    }

    void external_explorer_drop_loads_queue_without_publishing() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        const QString droppedDir = QDir(tmp.path()).filePath(QStringLiteral("drop_folder/[DropAuthor] Dropped Story Ch. 1"));
        QVERIFY(QDir().mkpath(droppedDir));
        writeSolidPng(QDir(droppedDir).filePath(QStringLiteral("cover.png")), QColor(120, 40, 180));
        writeSolidPng(QDir(droppedDir).filePath(QStringLiteral("01.png")), QColor(40, 80, 200));

        const QString profileDir = QDir(tmp.path()).filePath(QStringLiteral("profile"));
        ui::MainWindow w(profileDir);
        w.show();

        // Verify MainWindow accepts Explorer URL drops directly (even from empty Welcome screen)
        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(droppedDir)});
        QDragEnterEvent enterEv(QPoint(10, 10), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&w, &enterEv);
        QVERIFY(enterEv.isAccepted());
        QDropEvent dropEv(QPointF(10, 10), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&w, &dropEv);
        QVERIFY(dropEv.isAccepted());

        QVERIFY(w.waitForTasks(15000));
        QCOMPARE(w.activeTab(), 2);
        QCOMPARE(w.builderView()->chaptersList()->count(), 1);
        QCOMPARE(w.builderView()->authorEdit()->text(), QStringLiteral("DropAuthor"));
        QCOMPARE(w.builderView()->titleEdit()->text(), QStringLiteral("Dropped Story"));
        QCOMPARE(w.builderView()->queuedItems()[0].pages.size(), std::size_t{2});

        // Also verify BuilderView (now visible) emits externalPathsDropped on Explorer URL drop
        QSignalSpy dropSpy(w.builderView(), &ui::BuilderView::externalPathsDropped);
        QDragEnterEvent enterEv2(QPoint(10, 10), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(w.builderView(), &enterEv2);
        QVERIFY(enterEv2.isAccepted());
        QDropEvent dropEv2(QPointF(10, 10), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(w.builderView(), &dropEv2);
        QCOMPARE(dropSpy.count(), 1);
        QVERIFY(w.waitForTasks(15000));
        // Duplicate drop does not duplicate the chapter in the queue
        QCOMPARE(w.builderView()->chaptersList()->count(), 1);

        // No output directory or published files created
        QVERIFY(w.config().target.isEmpty());
        w.close();
    }

    void manual_toc_dialog_matches_applies_cancels_and_undoes() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        ui::MainWindow w(tmp.path());
        w.show();
        w.switchDemo();
        QVERIFY(w.startScan());
        QVERIFY(w.waitForTasks(15000));

        // Seed initial queue with 1 chapter so we can verify Cancel and Undo
        std::vector<core::Item> rainRu;
        for (const auto& it : w.items()) {
            if (it.title == QStringLiteral("После дождя") && it.lang == QStringLiteral("RU")) {
                rainRu.push_back(it);
            }
        }
        std::sort(rainRu.begin(), rainRu.end(), [](const core::Item& a, const core::Item& b) {
            return a.number < b.number;
        });
        QCOMPARE(static_cast<int>(rainRu.size()), 3);

        w.sendToBuilder({rainRu[0]}, QStringLiteral("Исходная"), QStringLiteral("Аки Мори"), true);
        QCOMPARE(w.builderView()->chaptersList()->count(), 1);

        // 1. Open ManualTocDialog, match reverse order (Chapter 3, Chapter 1), then CANCEL -> queue untouched!
        {
            auto dlg = w.createManualTocDialog();
            dlg->titleEdit()->setText(QStringLiteral("После дождя"));
            dlg->authorEdit()->setText(QStringLiteral("Аки Мори"));
            dlg->tocEdit()->setPlainText(QStringLiteral(
                "1. После дождя 3\n"
                "2. После дождя 1"));
            QVERIFY(dlg->runMatch());
            QCOMPARE(dlg->rowCount(), 2);
            QCOMPARE(dlg->matchedRowCount(), 2);
            QVERIFY(dlg->applyButton()->isEnabled());
            dlg->cancelButton()->click();
            QVERIFY(!dlg->outcome().applied);
        }
        QCOMPARE(w.builderView()->chaptersList()->count(), 1);
        QCOMPARE(w.builderView()->titleEdit()->text(), QStringLiteral("Исходная"));

        // 2. Match & APPLY manual TOC order via QTimer modal trigger on openManualTocDialog()
        bool modalMatched = false;
        bool modalApplied = false;
        QTimer::singleShot(30, this, [&modalMatched, &modalApplied]() {
            auto* dlg = qobject_cast<ui::ManualTocDialog*>(QApplication::activeModalWidget());
            if (dlg == nullptr) return;
            dlg->titleEdit()->setText(QStringLiteral("После дождя (свой порядок)"));
            dlg->authorEdit()->setText(QStringLiteral("Аки Мори"));
            dlg->tocEdit()->setPlainText(QStringLiteral(
                "1. После дождя 3\n"
                "2. После дождя 1"));
            modalMatched = dlg->runMatch();
            if (modalMatched) {
                modalApplied = dlg->applySelectedOrder();
            }
            if (!modalApplied) {
                dlg->reject();
            }
        });

        QVERIFY(w.openManualTocDialog());
        QVERIFY(modalMatched);
        QVERIFY(modalApplied);
        QCOMPARE(w.activeTab(), 2);
        QCOMPARE(w.builderView()->chaptersList()->count(), 2);
        QCOMPARE(w.builderView()->titleEdit()->text(), QStringLiteral("После дождя (свой порядок)"));
        QCOMPARE(w.builderView()->queuedItems()[0].number, QStringLiteral("3"));
        QCOMPARE(w.builderView()->queuedItems()[1].number, QStringLiteral("1"));

        // 3. Undo toast restores previous 1-chapter queue!
        QVERIFY(w.toastBar()->isVisible());
        w.toastBar()->undoButton()->click();
        QApplication::processEvents();
        QCOMPARE(w.builderView()->chaptersList()->count(), 1);
        QCOMPARE(w.builderView()->titleEdit()->text(), QStringLiteral("Исходная"));

        // Still zero files published in targetDir
        QCOMPARE(countFilesInDir(w.config().target), 0);
        w.close();
    }
};

QTEST_MAIN(TestBuilderQueueD07)
#include "test_builder_queue_d07.moc"
