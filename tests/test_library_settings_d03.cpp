#include "core/diagnostics.hpp"
#include "core/planner.hpp"
#include "core/scanner.hpp"
#include "core/win_paths.hpp"
#include "ui/dialogs.hpp"
#include "ui/library_view.hpp"
#include "ui/main_window.hpp"
#include "ui/settings_dialog.hpp"
#include "ui/style.hpp"

#include <QApplication>
#include <QBuffer>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma::core;
using namespace mma::ui;

namespace {

void writePngPages(const QString& dirPath, const QColor& color, int count) {
    QDir().mkpath(dirPath);
    QImage img(160, 220, QImage::Format_RGB32);
    img.fill(color);
    QByteArray pngBytes;
    QBuffer buf(&pngBytes);
    if (!buf.open(QIODevice::WriteOnly) || !img.save(&buf, "PNG")) qFatal("PNG encode failed");

    for (int i = 1; i <= count; ++i) {
        QFile f(QDir(dirPath).filePath(QStringLiteral("%1.png").arg(i, 3, 10, QLatin1Char('0'))));
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) qFatal("write failed");
        f.write(pngBytes);
    }
}

}  // namespace

class LibrarySettingsD03Test : public QObject {
    Q_OBJECT

private slots:
    void library_view_smart_search_filters_and_covers() {
        // Mirrors test_search.SmartSearchCoreTest.test_library_view_smart_search_ui
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));

        writePngPages(QDir(lib).filePath(QStringLiteral("[Aki Mori] After Rain 1 [RU]")), QColor("#aa3344"), 18);
        writePngPages(QDir(lib).filePath(QStringLiteral("[Aki Mori] After Rain 2 [Full Color] [RU]")), QColor("#3355aa"), 64);
        writePngPages(QDir(lib).filePath(QStringLiteral("[Ren Sato] Night Train [EN]")), QColor("#33aa66"), 120);

        const auto items = scanLibrary({lib}).items;
        QCOMPARE(items.size(), std::size_t{3});

        QMap<QString, WorkMeta> meta;
        for (const Item& it : items) {
            if (it.title.contains(QStringLiteral("After Rain")) && it.pages.size() == 18) {
                meta[it.uid].tags = QStringLiteral("романтика, драма");
                meta[it.uid].releaseDate = QStringLiteral("2024-03-01");
            } else if (it.title.contains(QStringLiteral("After Rain"))) {
                meta[it.uid].tags = QStringLiteral("романтика, фэнтези");
                meta[it.uid].releaseDate = QStringLiteral("2025-01-10");
            } else {
                meta[it.uid].tags = QStringLiteral("мистика");
                meta[it.uid].releaseDate = QStringLiteral("2025-06-20");
            }
        }

        // Verify cover thumbnail loader decodes real pixmap and caches cleanly
        clearCoverCache();
        const QPixmap cov = loadCoverPixmap(items[0], 168, 216);
        QVERIFY(!cov.isNull());
        QVERIFY(cov.width() > 0 && cov.height() > 0);

        LibraryView view;
        view.resize(1220, 760);
        view.setData(items, {}, meta);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QCOMPARE(view.gridWidget()->count(), 3);
        QCOMPARE(view.authorsList()->count(), 3);  // Все работы + Aki Mori + Ren Sato

        // Open filter panel, apply pages >= 50 -> 2 cards + badge "Фильтры (1)"
        view.toggleFilterPanel();
        QVERIFY(view.filterPanel()->isVisible());
        view.minPagesSpin()->setValue(50);
        QCoreApplication::processEvents();
        QCOMPARE(view.gridWidget()->count(), 2);
        QVERIFY(view.filterToggleButton()->text().contains(QStringLiteral("1")));

        // Combine with inline tag query "#фэнтези" -> 1 card
        view.searchEdit()->setText(QStringLiteral("#фэнтези"));
        QCoreApplication::processEvents();
        QCOMPARE(view.gridWidget()->count(), 1);

        // Russian synonym "цветная" finds the [Full Color] item!
        view.resetFilters();
        QCOMPARE(view.gridWidget()->count(), 3);
        QCOMPARE(view.filterToggleButton()->text(), QStringLiteral("Фильтры"));
        view.searchEdit()->setText(QStringLiteral("цветная"));
        QCoreApplication::processEvents();
        QCOMPARE(view.gridWidget()->count(), 1);

        view.close();
    }

    void settings_sources_target_rescan_edit_log_and_restart_persistence() {
        // Mirrors test_window.Interface.test_settings_dialog_and_edit + D03 restart persistence
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString homeDir = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("profile")));
        const QString libDir = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("sources")));
        const QString targetDir = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("catalog")));
        QDir().mkpath(targetDir);

        writePngPages(QDir(libDir).filePath(QStringLiteral("[Аки Мори] После дождя 01 [RU]")), QColor("#5544aa"), 12);
        writePngPages(QDir(libDir).filePath(QStringLiteral("[Юки Аса] Тихая орбита 01 [RU]")), QColor("#4488aa"), 24);

        mma::diag::Session sess(homeDir, QStringLiteral("1.8.0"), QStringLiteral("6.8.3"));

        QString editedUid;
        {
            MainWindow win(homeDir);
            win.show();
            QVERIFY(QTest::qWaitForWindowExposed(&win));

            // 1. Configure sources, target, layout, digits, archive via SettingsDialog
            auto settingsDlg = win.createSettingsDialog(&win);
            settingsDlg->setSources({libDir});
            settingsDlg->setTargetPath(targetDir);
            settingsDlg->setCatalogLayout(QString::fromUtf8(kCatalogBracketFlat));
            settingsDlg->setPageDigits(4);
            settingsDlg->setArchiveFormat(QStringLiteral(".cbz"));
            QVERIFY(settingsDlg->applyAndAccept());
            win.applyConfig(settingsDlg->outcome().config, true);
            QVERIFY(win.waitForTasks(15000));

            QCOMPARE(win.items().size(), std::size_t{2});
            QCOMPARE(win.libraryView()->gridWidget()->count(), 2);

            // 2. Edit metadata on first item via EditItemDialog
            const Item targetItem = win.items()[0];
            editedUid = targetItem.uid;
            auto editDlg = win.createEditItemDialog(targetItem, &win);
            editDlg->authorEdit()->setText(QStringLiteral("Новый Автор"));
            editDlg->titleJpEdit()->setText(QStringLiteral("日本語タイトル"));
            editDlg->tagsEdit()->setText(QStringLiteral("romance, full color"));
            QVERIFY(editDlg->saveToStore());
            win.refreshFromStore();

            bool sawEditedAuthor = false;
            for (const Item& it : win.items()) {
                if (it.uid == editedUid && it.author == QStringLiteral("Новый Автор")) {
                    sawEditedAuthor = true;
                }
            }
            QVERIFY(sawEditedAuthor);
            QCOMPARE(win.store()->getWorkMeta(editedUid)->titleJp, QStringLiteral("日本語タイトル"));

            // 3. Select author + search query so UI state persists across restart
            win.libraryView()->selectAuthorKey(canonicalAuthorKey(QStringLiteral("Новый Автор")));
            win.libraryView()->searchEdit()->setText(QStringLiteral("цветная"));
            QCoreApplication::processEvents();
            QCOMPARE(win.libraryView()->gridWidget()->count(), 1);

            // 4. Open diagnostics log viewer and confirm real log entries appear
            auto logDlg = win.createLogViewerDialog(&win);
            QVERIFY(!logDlg->logText().isEmpty());
            QVERIFY(logDlg->logText().contains(QStringLiteral("Открытие профиля")));

            win.close();
        }

        // 5. Restart MainWindow on the SAME profile -> settings, edits, author choice & filters restored!
        MainWindow restarted(homeDir);
        restarted.show();
        QVERIFY(QTest::qWaitForWindowExposed(&restarted));

        QCOMPARE(restarted.config().sources, QStringList{libDir});
        QCOMPARE(restarted.config().target, targetDir);
        QCOMPARE(restarted.config().catalogLayout, QString::fromUtf8(kCatalogBracketFlat));
        QCOMPARE(restarted.config().pageDigits, 4);
        QCOMPARE(restarted.config().archive, QStringLiteral(".cbz"));

        QCOMPARE(restarted.items().size(), std::size_t{2});
        QCOMPARE(restarted.libraryView()->selectedAuthorKey(),
                 canonicalAuthorKey(QStringLiteral("Новый Автор")));
        QCOMPARE(restarted.libraryView()->searchEdit()->text(), QStringLiteral("цветная"));
        QCOMPARE(restarted.libraryView()->gridWidget()->count(), 1);
        QCOMPARE(restarted.store()->getWorkMeta(editedUid)->titleJp, QStringLiteral("日本語タイトル"));

        restarted.close();
    }
};

QTEST_MAIN(LibrarySettingsD03Test)
#include "test_library_settings_d03.moc"
