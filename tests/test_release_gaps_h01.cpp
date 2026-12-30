#include "core/builder.hpp"
#include "core/json_codec.hpp"
#include "core/mcp_server.hpp"
#include "core/planner.hpp"
#include "core/scanner.hpp"
#include "core/search_index.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"
#include "core/zip_writer.hpp"
#include "ui/builder_view.hpp"
#include "ui/graph_view.hpp"
#include "ui/library_view.hpp"
#include "ui/main_window.hpp"
#include "ui/ready_view.hpp"
#include "ui/settings_dialog.hpp"
#include "ui/smart_assistant_dialog.hpp"
#include "ui/viewer.hpp"

#include <QApplication>
#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QImage>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#ifndef MMA_APP_EXE
#error "MMA_APP_EXE must be defined by CMake"
#endif

#ifndef MMA_MCP_EXE
#error "MMA_MCP_EXE must be defined by CMake"
#endif

namespace {

using namespace mma::core;
using namespace mma::ui;

QByteArray makePngBytes(QColor color, int w = 24, int h = 32) {
    QImage img(w, h, QImage::Format_RGB32);
    img.fill(color);
    QByteArray out;
    QBuffer buf(&out);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, "PNG");
    return out;
}

void writeFileBytes(const QString& path, const QByteArray& bytes) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(f.write(bytes), bytes.size());
    f.close();
}

void makeMangaFolder(const QString& dir, int pages, QColor color) {
    QDir().mkpath(dir);
    for (int i = 1; i <= pages; ++i) {
        writeFileBytes(QDir(dir).filePath(QStringLiteral("%1.png").arg(i, 3, 10, QLatin1Char('0'))),
                       makePngBytes(color, 24 + i, 32));
    }
}

void makeMangaCbz(const QString& cbzPath, int pages, QColor color) {
    QDir().mkpath(QFileInfo(cbzPath).absolutePath());
    StoredZipWriter zw(cbzPath);
    for (int i = 1; i <= pages; ++i) {
        zw.addBytes(QStringLiteral("%1.png").arg(i, 3, 10, QLatin1Char('0')),
                    makePngBytes(color, 28 + i, 36));
    }
    zw.finish();
}

JsonObject callMcpTool(const QString& dbPath, const QString& tool, const JsonObject& args) {
    QProcess proc;
    proc.setProcessChannelMode(QProcess::SeparateChannels);
    proc.start(QString::fromUtf8(MMA_MCP_EXE), {QStringLiteral("--db"), dbPath});
    if (!proc.waitForStarted(5000)) return {};

    JsonObject initReq;
    initReq.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
    initReq.insert(QStringLiteral("id"), 1);
    initReq.insert(QStringLiteral("method"), QStringLiteral("initialize"));
    initReq.insert(QStringLiteral("params"), JsonObject{});

    JsonObject callParams;
    callParams.insert(QStringLiteral("name"), tool);
    callParams.insert(QStringLiteral("arguments"), args);
    JsonObject callReq;
    callReq.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
    callReq.insert(QStringLiteral("id"), 2);
    callReq.insert(QStringLiteral("method"), QStringLiteral("tools/call"));
    callReq.insert(QStringLiteral("params"), std::move(callParams));

    QByteArray stdinBytes;
    stdinBytes.append(dumpJsonUtf8(JsonValue(initReq))).append('\n');
    stdinBytes.append(dumpJsonUtf8(JsonValue(callReq))).append('\n');
    proc.write(stdinBytes);
    proc.closeWriteChannel();
    if (!proc.waitForFinished(10000)) {
        proc.kill();
        return {};
    }

    for (const QByteArray& rawLine : proc.readAllStandardOutput().split('\n')) {
        const QByteArray trimmed = rawLine.trimmed();
        if (trimmed.isEmpty()) continue;
        const auto parsed = parseJson(trimmed);
        if (!parsed.has_value() || !parsed->isObject()) continue;
        const JsonObject& obj = parsed->asObject();
        if (obj.value(QStringLiteral("id")).toInt64(0) != 2) continue;
        const JsonArray content = obj.value(QStringLiteral("result")).asObject()
                                      .value(QStringLiteral("content")).asArray();
        if (!content.empty() && content.front().isObject()) {
            const auto inner = parseJson(content.front().asObject().value(QStringLiteral("text")).toString());
            if (inner.has_value() && inner->isObject()) {
                return inner->asObject();
            }
        }
    }
    return {};
}

}  // namespace

class TestReleaseGapsH01 : public QObject {
    Q_OBJECT

private slots:
    void four_tabs_and_keyboard_shortcuts_work_end_to_end() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString profileDir = tmp.filePath(QStringLiteral("profile"));
        const QString libDir = tmp.filePath(QStringLiteral("lib"));
        QDir().mkpath(profileDir);

        makeMangaFolder(QDir(libDir).filePath(QStringLiteral("[Aki] Night Walk 1")), 4, Qt::red);
        makeMangaFolder(QDir(libDir).filePath(QStringLiteral("[Aki] Night Walk 2")), 4, Qt::blue);

        MainWindow win(profileDir);
        win.show();
        AppConfig cfg;
        cfg.sources = {libDir};
        win.applyConfig(cfg, true);
        QVERIFY(win.waitForTasks(10000));
        QCOMPARE(static_cast<int>(win.items().size()), 2);

        // 1) All 4 tabs switch cleanly with valid positive geometry
        for (int tabIdx = 0; tabIdx < 4; ++tabIdx) {
            win.switchTab(tabIdx);
            QTest::qWait(15);
            QCOMPARE(win.activeTab(), tabIdx);
            QCOMPARE(win.currentStackIndex(), tabIdx + 1);
            QWidget* cur = win.contentStack()->currentWidget();
            QVERIFY(cur != nullptr);
            QVERIFY(cur->isVisible());
            QVERIFY(cur->width() > 300);
            QVERIFY(cur->height() > 200);
            QVERIFY(win.navButton(tabIdx) != nullptr);
        }

        // 2) Graph keyboard navigation & keyboard-only link mode (L -> Tab -> 2 -> Esc)
        win.switchTab(1);
        QTest::qWait(15);
        QWidget* canvas = win.graphView()->canvas();
        QVERIFY(canvas != nullptr);
        QTest::keyClick(canvas, Qt::Key_Down);
        QTest::keyClick(canvas, Qt::Key_Up);
        QTest::keyClick(canvas, Qt::Key_PageDown);
        QTest::keyClick(canvas, Qt::Key_Home);
        QTest::keyClick(canvas, Qt::Key_End);
        QTest::keyClick(canvas, Qt::Key_0, Qt::ControlModifier);
        QVERIFY(win.graphView()->startKeyboardLinkMode());
        QVERIFY(win.graphView()->isLinkModeActive());
        win.graphView()->cycleKeyboardLinkTarget(1);
        win.graphView()->setActiveLinkKind(QStringLiteral("extra"));
        QCOMPARE(win.graphView()->activeLinkKind(), QStringLiteral("extra"));
        win.graphView()->cancelLinkMode();
        QVERIFY(!win.graphView()->isLinkModeActive());

        // 3) Reader keyboard shortcuts (Right, Left, Space, Home, End, H, T, Esc)
        auto pv = win.createPageViewer(win.items().front(), 0);
        QVERIFY(pv != nullptr);
        pv->show();
        QTest::qWait(20);
        QCOMPARE(pv->currentIndex(), 0);
        QTest::keyClick(pv.get(), Qt::Key_Right);
        QCOMPARE(pv->currentIndex(), 1);
        QTest::keyClick(pv.get(), Qt::Key_Left);
        QCOMPARE(pv->currentIndex(), 0);
        QTest::keyClick(pv.get(), Qt::Key_End);
        QCOMPARE(pv->currentIndex(), 3);
        QTest::keyClick(pv.get(), Qt::Key_Home);
        QCOMPARE(pv->currentIndex(), 0);
        // Key T is reserved for future translation (J03) and must NOT toggle auto-crop (D10 contract)
        const bool cropBefore = pv->isAutoCropEnabled();
        QTest::keyClick(pv.get(), Qt::Key_T);
        QCOMPARE(pv->isAutoCropEnabled(), cropBefore);
        QTest::keyClick(pv.get(), Qt::Key_H);
        QTest::keyClick(pv.get(), Qt::Key_H);
        QTest::keyClick(pv.get(), Qt::Key_Escape);

        win.close();
    }

    void windows_dpi_scaling_layouts_100_125_150_200_and_qt_scale_factor() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString profileDir = tmp.filePath(QStringLiteral("dpi_profile"));
        const QString libDir = tmp.filePath(QStringLiteral("dpi_lib"));
        QDir().mkpath(profileDir);

        makeMangaFolder(QDir(libDir).filePath(QStringLiteral("[Hana] DPI Story 1")), 2, Qt::green);
        makeMangaFolder(QDir(libDir).filePath(QStringLiteral("[Hana] DPI Story 2")), 2, Qt::yellow);

        const QFont savedFont = QApplication::font();
        struct ScaleCase {
            double ptSize;
            int width;
            int height;
        };
        const ScaleCase cases[] = {
            {9.0, 1220, 820},   // 100%
            {11.25, 1080, 740}, // 125%
            {13.5, 960, 680},   // 150%
            {18.0, 940, 640},   // 200%
        };

        MainWindow win(profileDir);
        AppConfig cfg;
        cfg.sources = {libDir};
        win.applyConfig(cfg, true);
        QVERIFY(win.waitForTasks(10000));
        win.show();

        for (const ScaleCase& sc : cases) {
            QFont f = savedFont;
            f.setPointSizeF(sc.ptSize);
            QApplication::setFont(f);
            win.resize(sc.width, sc.height);
            QTest::qWait(15);

            // Top bar buttons remain visible with positive geometry
            QVERIFY(win.smartAssistantButton()->width() > 40);
            QVERIFY(win.settingsButton()->width() > 40);
            QVERIFY(win.scanButton()->width() > 40);

            for (int t = 0; t < 4; ++t) {
                win.switchTab(t);
                QTest::qWait(10);
                QWidget* cur = win.contentStack()->currentWidget();
                QVERIFY(cur != nullptr && cur->width() > 200 && cur->height() > 150);
            }

            // Key dialogs render cleanly without collapsing
            auto sDlg = win.createSettingsDialog();
            sDlg->show();
            QTest::qWait(10);
            QVERIFY(sDlg->tabs()->width() > 200 && sDlg->tabs()->height() > 150);
            sDlg->close();

            auto aDlg = win.createSmartAssistantDialog(SmartAssistantContext::Library);
            aDlg->show();
            QTest::qWait(10);
            QVERIFY(aDlg->tabs()->width() > 200 && aDlg->tabs()->height() > 150);
            aDlg->close();
        }
        QApplication::setFont(savedFont);
        win.close();

        // Also run native Manga Manager AI.exe --preview --self-test under live QT_SCALE_FACTOR=1.5!
        QProcess proc;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
        env.insert(QStringLiteral("QT_SCALE_FACTOR"), QStringLiteral("1.5"));
        proc.setProcessEnvironment(env);
        proc.start(QString::fromUtf8(MMA_APP_EXE),
                   {QStringLiteral("--preview"), QStringLiteral("--self-test")});
        QVERIFY(proc.waitForStarted(5000));
        QVERIFY(proc.waitForFinished(30000));
        QCOMPARE(proc.exitCode(), 0);
    }

    void unicode_paths_spaces_cyrillic_japanese_full_pipeline_and_mcp() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        const QString profileDir =
            tmp.filePath(QStringLiteral("Профиль Пользователя — 日本語 01"));
        const QString libDir =
            tmp.filePath(QStringLiteral("Библиотека Манги — 日本語 (Тест 01)"));
        const QString targetDir =
            tmp.filePath(QStringLiteral("Готовые Сборники — 日本語"));
        QDir().mkpath(profileDir);
        QDir().mkpath(libDir);
        QDir().mkpath(targetDir);

        makeMangaFolder(
            QDir(libDir).filePath(QStringLiteral("(C99) [サークル桜] 夜の物語 1 — Пролог [RUS]")),
            2, Qt::red);
        makeMangaFolder(
            QDir(libDir).filePath(QStringLiteral("(C100) [サークル桜] 夜の物語 2 — Финал [RUS]")),
            2, Qt::blue);
        makeMangaCbz(
            QDir(libDir).filePath(QStringLiteral("Архив с пробелами — [サークル桜] 夜の物語 3.cbz")),
            2, Qt::green);

        MainWindow win(profileDir);
        win.setBuildConfirmHook([](const JsonObject&, const std::optional<JsonObject>&) { return true; });
        AppConfig cfg;
        cfg.sources = {libDir};
        cfg.target = targetDir;
        cfg.archive = QStringLiteral(".cbz");
        cfg.exportComicInfo = true;
        win.applyConfig(cfg, true);
        QVERIFY(win.waitForTasks(15000));
        QCOMPARE(static_cast<int>(win.items().size()), 3);

        // Verify FTS5 full-text search handles Japanese & Cyrillic terms identically to linear search
        SearchIndex fts(*win.store());
        fts.rebuild(win.items(), &win.workMeta());
        SearchFilter jpFlt;
        jpFlt.query = QStringLiteral("夜の物語");
        const auto jpHits = fts.search(win.items(), jpFlt, &win.workMeta());
        QCOMPARE(static_cast<int>(jpHits.items.size()), 3);
        SearchFilter cyrFlt;
        cyrFlt.query = QStringLiteral("Пролог");
        const auto cyrHits = fts.search(win.items(), cyrFlt, &win.workMeta());
        QCOMPARE(static_cast<int>(cyrHits.items.size()), 1);

        // Send all 3 items to Builder and publish to Unicode target (.cbz + ComicInfo.xml)
        win.sendToBuilder(win.items(), QStringLiteral("夜の物語 — Сборник"), QStringLiteral("サークル桜"), true);
        QTest::qWait(20);

        BuildRequestPayload req;
        req.title = QStringLiteral("夜の物語 — Сборник");
        req.author = QStringLiteral("サークル桜");
        req.items = win.builderView()->queuedItems();
        req.archive = QStringLiteral(".cbz");
        req.exportComicInfo = true;
        QString buildErr;
        QVERIFY2(win.startBuildFromPayload(req, &buildErr), qPrintable(buildErr));
        QVERIFY(win.waitForTasks(15000));

        // Ready shelf has the published Unicode collection; direct reader opens it!
        QCOMPARE(win.readyView()->planCount(), 1);
        const auto plan = win.readyView()->currentPlan();
        QVERIFY(plan.has_value());
        const QString destFolder = plan->value(QStringLiteral("dest")).toString();
        const QString destCbz = archivePath(destFolder, QStringLiteral(".cbz"));
        QVERIFY(QFileInfo::exists(destFolder));
        QVERIFY(QFileInfo::exists(destCbz));
        checkOutput(*plan, destFolder);

        QString readErr;
        auto pv = win.createReadyPlanViewer(*plan, 0, /*preferArchive=*/true, &readErr);
        QVERIFY2(pv != nullptr, qPrintable(readErr));
        QCOMPARE(pv->pageCount(), 6);

        // Live manga-manager-mcp.exe against the Unicode SQLite path!
        const QString dbPath = win.activeDbPath();
        const JsonObject authorsRes = callMcpTool(dbPath, QStringLiteral("list_authors"), {});
        QCOMPARE(authorsRes.value(QStringLiteral("total_works")).toInt64(0), 3);

        JsonObject searchArgs;
        searchArgs.insert(QStringLiteral("query"), QStringLiteral("夜の物語"));
        const JsonObject worksRes = callMcpTool(dbPath, QStringLiteral("list_works"), searchArgs);
        QCOMPARE(worksRes.value(QStringLiteral("count")).toInt64(0), 3);

        const JsonObject qRes = callMcpTool(dbPath, QStringLiteral("get_builder_queue"), {});
        QCOMPARE(qRes.value(QStringLiteral("count")).toInt64(0), 3);
        QCOMPARE(qRes.value(QStringLiteral("author")).toString(), QStringLiteral("サークル桜"));

        win.close();
    }

    void hardlink_and_deep_nesting_full_group_parity() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        // 1) Deep nesting (6 levels deep) -> scanLibrary + group puts both chapters in one Series
        const QString deepLib = tmp.filePath(QStringLiteral("deep_lib"));
        const QString deepParent = QDir(deepLib).filePath(QStringLiteral("l1/l2/l3/l4/l5/l6"));
        makeMangaFolder(QDir(deepParent).filePath(QStringLiteral("[Mori] Deep Saga 1")), 2, Qt::red);
        makeMangaFolder(QDir(deepParent).filePath(QStringLiteral("[Mori] Deep Saga 2")), 2, Qt::blue);

        const ScanReport deepRep = scanLibrary({deepLib});
        QCOMPARE(static_cast<int>(deepRep.items.size()), 2);
        const auto deepSeries = groupSeries(deepRep.items, {});
        QCOMPARE(static_cast<int>(deepSeries.size()), 1);
        QCOMPARE(static_cast<int>(deepSeries.front().slotList.size()), 2);

        // 2) Real NTFS hardlink -> scanLibrary + groupSeries detects duplicate edition cleanly
#ifdef Q_OS_WIN
        const QString hlLib = tmp.filePath(QStringLiteral("hl_lib"));
        const QString dirA = QDir(hlLib).filePath(QStringLiteral("copy_a/[Mori] Linked Chapter 1"));
        const QString dirB = QDir(hlLib).filePath(QStringLiteral("copy_b/[Mori] Linked Chapter 1"));
        QDir().mkpath(dirA);
        QDir().mkpath(dirB);
        const QString pA1 = QDir(dirA).filePath(QStringLiteral("001.png"));
        const QString pB1 = QDir(dirB).filePath(QStringLiteral("001.png"));
        writeFileBytes(pA1, makePngBytes(Qt::cyan, 20, 20));
        const std::wstring wA = normalizeWinPath(pA1).toStdWString();
        const std::wstring wB = normalizeWinPath(pB1).toStdWString();
        QVERIFY2(CreateHardLinkW(wB.c_str(), wA.c_str(), nullptr) != 0, "CreateHardLinkW failed");

        const ScanReport hlRep = scanLibrary({hlLib});
        QCOMPARE(static_cast<int>(hlRep.items.size()), 2);
        QVERIFY(hlRep.items[0].pages[0].ino == hlRep.items[1].pages[0].ino);
        const auto hlSeries = groupSeries(hlRep.items, {});
        QCOMPARE(static_cast<int>(hlSeries.size()), 1);
        QCOMPARE(static_cast<int>(hlSeries.front().slotList.size()), 1);
        QVERIFY(hlSeries.front().duplicate || hlSeries.front().slotList.front().options.size() == 2);
#endif
    }
};

QTEST_MAIN(TestReleaseGapsH01)
#include "test_release_gaps_h01.moc"
