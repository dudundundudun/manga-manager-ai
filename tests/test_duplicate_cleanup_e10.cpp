#include "core/diagnostics.hpp"
#include "core/duplicate_cleanup.hpp"
#include "core/duplicates.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"
#include "ui/main_window.hpp"
#include "ui/order_center_dialog.hpp"

#include <QApplication>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QPainter>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest/QtTest>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using namespace mma;

namespace {

void writeDistinctPage(const QString& path, const QColor& bg, int seed) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QImage img(80, 100, QImage::Format_RGB32);
    img.fill(bg);
    QPainter p(&img);
    p.setBrush(QColor((seed * 53) % 255, (seed * 97) % 255, 200));
    p.drawRect(10 + (seed % 10), 15, 40, 50);
    p.end();
    QVERIFY2(img.save(path, "PNG"), qPrintable(path));
}

void writeFileBytes(const QString& path, const QByteArray& bytes) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Truncate), qPrintable(path));
    QCOMPARE(f.write(bytes), bytes.size());
}

}  // namespace

class TestDuplicateCleanupE10 final : public QObject {
    Q_OBJECT

private slots:
    void protects_last_copy_hardlinks_different_editions_xml_attachments_and_live_byte_mutations() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = core::winJoinPath(tmp.path(), QStringLiteral("library"));
        const QString dbPath = core::winJoinPath(core::winJoinPath(tmp.path(), QStringLiteral("data")),
                                                 QStringLiteral("test.db"));
        QDir().mkpath(lib);

        // Keeper + exact copy + copy with extra attachment + copy with differing XML + hardlinked copy + mutated copy
        const QString keeper = core::winJoinPath(lib, QStringLiteral("[Aki] Book Keeper"));
        const QString exact = core::winJoinPath(lib, QStringLiteral("[Aki] Book Exact Copy"));
        const QString extraAtt = core::winJoinPath(lib, QStringLiteral("[Aki] Book Extra Attachment"));
        const QString diffXml = core::winJoinPath(lib, QStringLiteral("[Aki] Book Diff XML"));
        const QString hardlinked = core::winJoinPath(lib, QStringLiteral("[Aki] Book Hardlinked"));
        const QString diffEdition = core::winJoinPath(lib, QStringLiteral("[Aki] Book Diff Edition"));

        for (const QString& dir : {keeper, exact, extraAtt, diffXml, diffEdition}) {
            writeDistinctPage(core::winJoinPath(dir, QStringLiteral("01.png")), QColor("#224466"), 7);
            writeDistinctPage(core::winJoinPath(dir, QStringLiteral("02.png")), QColor("#446688"), 8);
        }
        writeFileBytes(core::winJoinPath(extraAtt, QStringLiteral("bonus_notes.txt")), QByteArray("keep-me"));
        writeFileBytes(core::winJoinPath(diffXml, QStringLiteral("ComicInfo.xml")),
                       QByteArray("<ComicInfo><Title>Extra Metadata</Title></ComicInfo>"));
        // Different edition: byte differs on page 2
        writeDistinctPage(core::winJoinPath(diffEdition, QStringLiteral("02.png")), QColor("#992233"), 99);

        // Create genuine NTFS hard links inside `hardlinked` pointing to keeper's pages
        QVERIFY(QDir().mkpath(hardlinked));
#ifdef Q_OS_WIN
        QVERIFY(CreateHardLinkW(
            core::toWinLongPath(core::winJoinPath(hardlinked, QStringLiteral("01.png"))).toStdWString().c_str(),
            core::toWinLongPath(core::winJoinPath(keeper, QStringLiteral("01.png"))).toStdWString().c_str(),
            nullptr));
        QVERIFY(CreateHardLinkW(
            core::toWinLongPath(core::winJoinPath(hardlinked, QStringLiteral("02.png"))).toStdWString().c_str(),
            core::toWinLongPath(core::winJoinPath(keeper, QStringLiteral("02.png"))).toStdWString().c_str(),
            nullptr));
#endif

        core::Store store(dbPath);
        const core::ScanReport rep = core::scanLibrary({lib});
        store.saveScan(rep);

        // 1. Attempt to trash keeper itself (last copy) + all protected copies + one genuine exact copy
        core::DuplicateCleanupRequest req;
        req.keeperPath = keeper;
        req.targetPaths = {keeper, extraAtt, diffXml, hardlinked, diffEdition, exact};
        for (const QString& p : req.targetPaths) {
            QString foundUid;
            for (const auto& it : rep.items) {
                if (core::winPathsEqual(it.path, p)) {
                    foundUid = it.uid;
                    break;
                }
            }
            req.targetUids.append(foundUid);
        }

        const core::DuplicateCleanupVerification ver =
            core::verifyDuplicateCleanupBeforeTrash(req, {lib});
        QVERIFY(ver.ok);
        // ONLY `exact` passes verification! Keeper, extraAtt, diffXml, hardlinked, and diffEdition are ALL blocked!
        QCOMPARE(ver.verifiedTargetPaths.size(), 1);
        QCOMPARE(core::winPathKey(ver.verifiedTargetPaths[0]), core::winPathKey(exact));
        QCOMPARE(ver.blockedReasons.size(), 5);
        QVERIFY(ver.verifiedReclaimableBytes > 0);

        // 2. If `exact` is mutated RIGHT BEFORE execution (live byte check!), execution MUST block and trash NOTHING!
        QFile p2(core::winJoinPath(exact, QStringLiteral("02.png")));
        QVERIFY(p2.open(QIODevice::ReadWrite));
        QByteArray origBytes = p2.readAll();
        QByteArray mutated = origBytes;
        mutated[mutated.size() - 5] = static_cast<char>(mutated[mutated.size() - 5] ^ 0xFF);
        p2.seek(0);
        p2.write(mutated);
        p2.close();

        bool recycled = false;
        bool blockedAfterMutation = false;
        try {
            (void)core::executeDuplicateCleanupToTrash(
                store, req, {lib}, [&](const QStringList&) { recycled = true; });
        } catch (const mma::diag::AppError& err) {
            blockedAfterMutation = (err.typeTag() == "FileOpError");
        }
        QVERIFY(blockedAfterMutation);
        QVERIFY(!recycled);

        // Restore exact bytes -> now verify & trash succeeds cleanly via Recycle Bin hook (never permanent delete!)
        writeFileBytes(core::winJoinPath(exact, QStringLiteral("02.png")), origBytes);
        QStringList trashed;
        const core::DuplicateCleanupOutcome out = core::executeDuplicateCleanupToTrash(
            store, req, {lib}, [&](const QStringList& ps) { trashed = ps; });
        QVERIFY(out.executed);
        QCOMPARE(trashed.size(), 1);
        QCOMPARE(core::winPathKey(trashed[0]), core::winPathKey(exact));
        // Keeper and all protected folders remain untouched in Store & on disk!
        QVERIFY(QDir(keeper).exists());
        QVERIFY(QDir(extraAtt).exists());
        QVERIFY(QDir(diffXml).exists());
        QVERIFY(QDir(hardlinked).exists());
        QVERIFY(QDir(diffEdition).exists());
    }

    void order_center_separate_trash_command_shows_paths_and_keeper_supports_cancel_and_executes() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = core::winJoinPath(tmp.path(), QStringLiteral("library"));
        const QString profile = core::winJoinPath(tmp.path(), QStringLiteral("profile"));
        QDir().mkpath(lib);

        const QString copyA = core::winJoinPath(lib, QStringLiteral("[CopyAuth] Exact Copy A"));
        const QString copyB = core::winJoinPath(lib, QStringLiteral("[CopyAuth] Exact Copy B"));
        for (const QString& dir : {copyA, copyB}) {
            writeDistinctPage(core::winJoinPath(dir, QStringLiteral("01.png")), QColor("#225577"), 9);
            writeDistinctPage(core::winJoinPath(dir, QStringLiteral("02.png")), QColor("#336688"), 10);
        }

        ui::MainWindow w(profile);
        w.show();
        ui::AppConfig cfg = w.config();
        cfg.sources = {lib};
        w.applyConfig(cfg, true);
        QVERIFY(w.waitForTasks(15000));
        QCOMPARE(static_cast<int>(w.items().size()), 2);

        QStringList trashed;
        w.setRecycleHook([&](const QStringList& ps) { trashed.append(ps); });

        // 1. Open Order Center -> separate "В Корзину…" button shows keeper + target paths, Cancel does NOTHING!
        {
            auto dlg = w.createOrderCenterDialog();
            QVERIFY(dlg != nullptr);
            QVERIFY(dlg->trashCopiesButton()->isEnabled());
            const auto req = dlg->selectedCopyCleanupRequest();
            QVERIFY(req.has_value());
            QVERIFY(!req->keeperPath.isEmpty());
            QCOMPARE(req->targetPaths.size(), 1);

            ui::DuplicateCleanupConfirmDialog confirmDlg(*req, nullptr, &w);
            QVERIFY(confirmDlg.keeperText().contains(req->keeperPath));
            QVERIFY(confirmDlg.targetsText().contains(req->targetPaths[0]));
            confirmDlg.cancelButton()->click();
            QVERIFY(!confirmDlg.wasConfirmed());
            QVERIFY(trashed.isEmpty());
            QCOMPARE(static_cast<int>(w.items().size()), 2);
        }

        // 2. Confirm inside OrderCenterDialog -> moves ONLY duplicate to Recycle Bin, keeps keeper intact!
        bool clickedConfirm = false;
        QTimer::singleShot(30, this, [&]() {
            if (auto* oc = qobject_cast<ui::OrderCenterDialog*>(QApplication::activeModalWidget())) {
                QTimer::singleShot(30, this, [&]() {
                    if (auto* cd = qobject_cast<ui::DuplicateCleanupConfirmDialog*>(
                            QApplication::activeModalWidget())) {
                        clickedConfirm = true;
                        cd->trashButton()->click();
                    }
                });
                oc->trashCopiesButton()->click();
            }
        });
        QVERIFY(w.openOrderCenterDialog());
        QVERIFY(clickedConfirm);
        QCOMPARE(trashed.size(), 1);
        QCOMPARE(static_cast<int>(w.items().size()), 1);
        QCOMPARE(w.orderCenterSummary().exactCopiesCount(), 0);

        w.close();
    }
};

QTEST_MAIN(TestDuplicateCleanupE10)
#include "test_duplicate_cleanup_e10.moc"
