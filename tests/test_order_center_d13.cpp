#include "core/win_paths.hpp"
#include "ui/main_window.hpp"
#include "ui/order_center_dialog.hpp"

#include <QApplication>
#include <QColor>
#include <QDir>
#include <QFileInfo>
#include <QImage>
#include <QPainter>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma;

namespace {

void writeDistinctPage(const QString& path, const QColor& bg, int seed) {
    QImage img(120, 160, QImage::Format_RGB32);
    img.fill(bg);
    QPainter p(&img);
    p.setBrush(QColor((seed * 53) % 255, (seed * 97) % 255, 200));
    p.drawRect(20 + (seed % 15), 25, 60, 80);
    p.end();
    QVERIFY2(img.save(path, "PNG"), qPrintable(path));
}

void createFolderWithPages(const QString& dirPath, const QColor& c1, const QColor& c2, int seed) {
    QVERIFY(QDir().mkpath(dirPath));
    writeDistinctPage(QDir(dirPath).filePath(QStringLiteral("01.png")), c1, seed);
    writeDistinctPage(QDir(dirPath).filePath(QStringLiteral("02.png")), c2, seed + 1);
}

}  // namespace

class TestOrderCenterD13 final : public QObject {
    Q_OBJECT

private slots:
    void order_center_aggregates_all_five_categories_previews_applies_undoes_and_never_deletes_copies() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = core::normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));
        const QString profile = core::normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("profile")));

        // 1. Duplicate authors (Haruharudo vs Haurharudo)
        createFolderWithPages(QDir(lib).filePath(QStringLiteral("[Haruharudo] Good Book")), QColor("#304080"), QColor("#405090"), 1);
        createFolderWithPages(QDir(lib).filePath(QStringLiteral("[Haurharudo] Typo Book")), QColor("#803040"), QColor("#904050"), 2);

        // 2. Unassigned work matching an existing library work ("Konoka Press" -> Ryoh-zoh)
        createFolderWithPages(QDir(lib).filePath(QStringLiteral("[Ryoh-zoh] Konoka Press Ch 02")), QColor("#308040"), QColor("#409050"), 3);
        createFolderWithPages(QDir(lib).filePath(QStringLiteral("Konoka Press")), QColor("#707030"), QColor("#808040"), 4);

        // 3. Two byte-for-byte exact copies of the exact same pages
        const QString copyA = QDir(lib).filePath(QStringLiteral("[CopyAuth] Exact Copy A"));
        const QString copyB = QDir(lib).filePath(QStringLiteral("[CopyAuth] Exact Copy B"));
        createFolderWithPages(copyA, QColor("#225577"), QColor("#336688"), 9);
        createFolderWithPages(copyB, QColor("#225577"), QColor("#336688"), 9);

        // 4. Competing editions (Version stack: RU vs EN)
        createFolderWithPages(QDir(lib).filePath(QStringLiteral("[Aki] Rain 02 [RU]")), QColor("#553388"), QColor("#664499"), 11);
        createFolderWithPages(QDir(lib).filePath(QStringLiteral("[Aki] Rain 02 [EN]")), QColor("#553388"), QColor("#7755aa"), 12);

        ui::MainWindow w(profile);
        w.show();
        ui::AppConfig cfg = w.config();
        cfg.sources = {lib};
        w.applyConfig(cfg, true);
        QVERIFY(w.waitForTasks(15000));
        QCOMPARE(w.items().size(), std::size_t{8});

        // Verify badge "Навести порядок · N" shows total count > 0
        const ui::OrderCenterSummary& summary = w.orderCenterSummary();
        QVERIFY(summary.similarAuthorsCount() >= 1);
        QVERIFY(summary.unassignedCount() >= 1);
        QVERIFY(summary.exactCopiesCount() >= 1);
        QVERIFY(summary.versionStacksCount() >= 1);
        QVERIFY(summary.untaggedCount() >= 1);
        const int initialTotal = summary.totalCount();
        QVERIFY(initialTotal >= 5);
        QCOMPARE(w.libraryView()->orderCenterButton()->text(),
                 QStringLiteral("Навести порядок · %1").arg(initialTotal));

        // Open OrderCenterDialog and verify all 5 tabs & reasons
        auto dlg = w.createOrderCenterDialog();
        QVERIFY(dlg != nullptr);
        QCOMPARE(dlg->tabs()->count(), 5);
        QVERIFY(!dlg->applyButton()->isEnabled());

        // Check one duplicate-author merge + one author suggestion
        QVERIFY(dlg->authorsList()->count() >= 1);
        dlg->authorsList()->item(0)->setCheckState(Qt::Checked);
        QVERIFY(dlg->unassignedList()->count() >= 1);
        dlg->unassignedList()->item(0)->setCheckState(Qt::Checked);
        QApplication::processEvents();

        // Preview lists both actions and Apply button enables
        QVERIFY(dlg->applyButton()->isEnabled());
        const QString preview = dlg->previewEdit()->toPlainText();
        QVERIFY(preview.contains(QStringLiteral("Объединить авторов")));
        QVERIFY(preview.contains(QStringLiteral("Назначить автора")));

        const ui::OrderCenterPlan plan = dlg->currentPlan();
        QCOMPARE(plan.actionableCount(), 2);

        // Apply plan -> duplicate author merged, unassigned item receives Ryoh-zoh, badge N decreases!
        QCOMPARE(w.applyOrderCenterPlan(plan), 2);
        QVERIFY(w.orderCenterSummary().totalCount() < initialTotal);

        bool konokaAssigned = false;
        int haruharudoCount = 0;
        for (const auto& it : w.items()) {
            if (it.title == QStringLiteral("Konoka Press") && it.author == QStringLiteral("Ryoh-zoh")) {
                konokaAssigned = true;
            }
            if (it.author == QStringLiteral("Haruharudo")) {
                ++haruharudoCount;
            }
        }
        QVERIFY(konokaAssigned);
        QCOMPARE(haruharudoCount, 2);

        // Undo toast restores everything cleanly!
        QVERIFY(w.toastBar()->isVisible());
        w.toastBar()->undoButton()->click();
        QApplication::processEvents();
        QCOMPARE(w.orderCenterSummary().totalCount(), initialTotal);

        // Exact copies on disk are NEVER deleted in D13 (deletion stays strictly in E10!)
        QVERIFY(QFileInfo::exists(QDir(copyA).filePath(QStringLiteral("01.png"))));
        QVERIFY(QFileInfo::exists(QDir(copyB).filePath(QStringLiteral("01.png"))));

        w.close();
    }
};

QTEST_MAIN(TestOrderCenterD13)
#include "test_order_center_d13.moc"
