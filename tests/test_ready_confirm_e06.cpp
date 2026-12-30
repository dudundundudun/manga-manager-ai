#include "core/builder.hpp"
#include "core/win_paths.hpp"
#include "ui/main_window.hpp"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest/QtTest>

#include <algorithm>

using namespace mma;

namespace {

void writeSolidPng(const QString& path, const QColor& color) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QImage img(30, 40, QImage::Format_RGB32);
    img.fill(color);
    QVERIFY2(img.save(path, "PNG"), qPrintable(path));
}

QStringList sortedFileNames(const QString& dirPath) {
    QStringList names = QDir(dirPath).entryList(QDir::Files | QDir::NoDotAndDotDot, QDir::Name);
    names.sort();
    return names;
}

}  // namespace

class TestReadyConfirmE06 final : public QObject {
    Q_OBJECT

private slots:
    void end_to_end_publish_open_edit_update_rollback_backups_and_forget() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        ui::MainWindow w(tmp.path());
        w.show();
        w.switchDemo();
        QVERIFY(w.startScan());
        QVERIFY(w.waitForTasks(15000));

        // Pick 3 RU chapters of "После дождя"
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

        w.sendToBuilder(rainRu);
        QApplication::processEvents();
        QCOMPARE(w.activeTab(), 2);

        // 1. Cancel in confirm dialog -> NOTHING published on disk!
        int confirmCalls = 0;
        w.setBuildConfirmHook([&](const core::JsonObject&, const std::optional<core::JsonObject>&) {
            ++confirmCalls;
            return false;
        });
        w.builderView()->buildButton()->click();
        QApplication::processEvents();
        QCOMPARE(confirmCalls, 1);
        QCOMPARE(w.readyView()->planCount(), 0);
        const QString expectedDest = core::winJoinPath(
            core::winJoinPath(w.config().target, QStringLiteral("Аки Мори")),
            QStringLiteral("После дождя"));
        QVERIFY(!QDir(expectedDest).exists());

        // 2. Confirm -> publishes 9 pages (001.png..009.png) and switches to Ready tab!
        w.setBuildConfirmHook([&](const core::JsonObject&, const std::optional<core::JsonObject>&) {
            ++confirmCalls;
            return true;
        });
        w.builderView()->buildButton()->click();
        QVERIFY(w.waitForTasks(15000));
        QCOMPARE(confirmCalls, 2);
        QCOMPARE(w.activeTab(), 3);
        QCOMPARE(w.readyView()->planCount(), 1);
        QVERIFY(QDir(expectedDest).exists());
        QCOMPARE(sortedFileNames(expectedDest),
                 QStringList({QStringLiteral("001.png"), QStringLiteral("002.png"), QStringLiteral("003.png"),
                              QStringLiteral("004.png"), QStringLiteral("005.png"), QStringLiteral("006.png"),
                              QStringLiteral("007.png"), QStringLiteral("008.png"), QStringLiteral("009.png")}));

        // 3. Open folder action invokes hook with exact destination path
        QString openedPath;
        w.setOpenFolderHook([&](const QString& path) {
            openedPath = path;
            return true;
        });
        w.readyView()->openButton()->click();
        QCOMPARE(core::winPathKey(openedPath), core::winPathKey(expectedDest));

        // 4. Edit ready collection reloads it into Builder with activePlan -> remove chapter 3 & publish update!
        QVERIFY(!w.readyView()->rollbackButton()->isEnabled());  // no previous version yet
        w.readyView()->editButton()->click();
        QApplication::processEvents();
        QCOMPARE(w.activeTab(), 2);
        QCOMPARE(w.builderView()->chaptersList()->count(), 3);
        QVERIFY(w.builderView()->removeRowAt(2));  // now 2 chapters (6 pages)
        w.builderView()->buildButton()->click();
        QVERIFY(w.waitForTasks(15000));

        QCOMPARE(w.activeTab(), 3);
        QCOMPARE(sortedFileNames(expectedDest).size(), 6);
        QVERIFY(w.readyView()->rollbackButton()->isEnabled());  // previous 9-page version in backup!
        QVERIFY(w.readyView()->backupCount() >= 1);
        QVERIFY(w.readyView()->cleanupBackupsButton()->isEnabled());

        // 5. Rollback restores all 9 pages cleanly!
        w.readyView()->rollbackButton()->click();
        QVERIFY(w.waitForTasks(15000));
        QCOMPARE(sortedFileNames(expectedDest).size(), 9);
        QVERIFY(w.readyView()->backupCount() >= 2);

        // 6. Separate backup cleanup removes ONLY .mma-* backups, leaving published folder intact!
        w.readyView()->cleanupBackupsButton()->click();
        QApplication::processEvents();
        QCOMPARE(w.readyView()->backupCount(), 0);
        QVERIFY(!w.readyView()->cleanupBackupsButton()->isEnabled());
        QCOMPARE(sortedFileNames(expectedDest).size(), 9);
        QCOMPARE(w.readyView()->planCount(), 1);

        // 7. Forget detaches from registry WITHOUT deleting published files on disk!
        w.readyView()->forgetButton()->click();
        QApplication::processEvents();
        QCOMPARE(w.readyView()->planCount(), 0);
        QVERIFY(w.store()->active().isEmpty());
        QCOMPARE(sortedFileNames(expectedDest).size(), 9);

        w.close();
    }

    void confirm_dialog_handles_new_author_subfolder_and_remembers_target() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = core::winJoinPath(tmp.path(), QStringLiteral("library"));
        const QString src = core::winJoinPath(lib, QStringLiteral("[AMAM (Ame Arare)] Test Ch. 1"));
        writeSolidPng(core::winJoinPath(src, QStringLiteral("01.png")), QColor(40, 180, 60));

        const QString catalog = core::winJoinPath(tmp.path(), QStringLiteral("manga_catalogue"));
        QVERIFY(QDir().mkpath(catalog));
        const QString profileDir = core::winJoinPath(tmp.path(), QStringLiteral("profile"));

        ui::MainWindow w(profileDir);
        w.show();
        ui::AppConfig cfg = w.config();
        cfg.sources = {lib};
        w.applyConfig(cfg, true);
        QVERIFY(w.waitForTasks(15000));
        QCOMPARE(static_cast<int>(w.items().size()), 1);

        // Default browse dir for target points to parent of source, never cwd/dist
        QCOMPARE(core::winPathKey(w.defaultBrowseDir(/*forTarget=*/true)), core::winPathKey(tmp.path()));

        w.sendToBuilder(w.items());
        QApplication::processEvents();

        int pickerCalls = 0;
        w.setTargetPickerHook([&](const QString&) {
            ++pickerCalls;
            return catalog;
        });

        // Click REAL BuildConfirmDialog "Подтвердить" button via QTimer even though catalog/AMAM (Ame Arare) does NOT exist yet!
        bool sawRealConfirmDialog = false;
        QTimer::singleShot(40, this, [&]() {
            if (auto* dlg = qobject_cast<ui::BuildConfirmDialog*>(QApplication::activeModalWidget())) {
                sawRealConfirmDialog = true;
                dlg->confirmButton()->click();
            }
        });
        w.builderView()->buildButton()->click();
        QVERIFY(w.waitForTasks(15000));
        QCOMPARE(pickerCalls, 1);
        QVERIFY(sawRealConfirmDialog);

        const QString built1 = core::winJoinPath(
            core::winJoinPath(core::winJoinPath(catalog, QStringLiteral("AMAM (Ame Arare)")),
                              w.items()[0].title),
            QStringLiteral("001.png"));
        QVERIFY2(QFile::exists(built1), qPrintable(built1));
        QCOMPARE(core::winPathKey(w.config().target), core::winPathKey(catalog));

        // Second build with new title: target already saved -> picker must NOT be called again!
        w.sendToBuilder(w.items(), QStringLiteral("Second Build"), QStringLiteral("AMAM (Ame Arare)"), true);
        QApplication::processEvents();

        QTimer::singleShot(40, this, [&]() {
            if (auto* dlg = qobject_cast<ui::BuildConfirmDialog*>(QApplication::activeModalWidget())) {
                dlg->confirmButton()->click();
            }
        });
        w.builderView()->buildButton()->click();
        QVERIFY(w.waitForTasks(15000));
        QCOMPARE(pickerCalls, 1);

        const QString built2 = core::winJoinPath(
            core::winJoinPath(core::winJoinPath(catalog, QStringLiteral("AMAM (Ame Arare)")),
                              QStringLiteral("Second Build")),
            QStringLiteral("001.png"));
        QVERIFY2(QFile::exists(built2), qPrintable(built2));

        w.close();
    }

    void preview_mode_blocks_real_publish_even_from_build_button() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        ui::MainWindow w(tmp.path(), /*preview=*/true);
        w.show();
        w.switchDemo();
        QVERIFY(w.startScan());
        QVERIFY(w.waitForTasks(15000));

        std::vector<core::Item> rainRu;
        for (const auto& it : w.items()) {
            if (it.title == QStringLiteral("После дождя") && it.lang == QStringLiteral("RU")) {
                rainRu.push_back(it);
            }
        }
        w.sendToBuilder(rainRu);
        QApplication::processEvents();
        w.builderView()->buildButton()->click();
        QApplication::processEvents();
        QVERIFY(!w.isBackgroundTaskRunning());
        QCOMPARE(w.readyView()->planCount(), 0);
        QVERIFY(QDir(w.config().target).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty());
        w.close();
    }
};

QTEST_MAIN(TestReadyConfirmE06)
#include "test_ready_confirm_e06.moc"
