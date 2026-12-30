#include "core/ai_cluster.hpp"
#include "core/ai_models.hpp"
#include "core/online.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"
#include "ui/builder_view.hpp"
#include "ui/graph_view.hpp"
#include "ui/main_window.hpp"
#include "ui/smart_assistant_dialog.hpp"

#include <QDir>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>
#include <QtTest>

namespace {

using namespace mma::core;
using namespace mma::ui;

void makeManga(const QString& root, const QString& folder, int pages = 2) {
    const QString dir = QDir(root).filePath(folder);
    QDir().mkpath(dir);
    for (int i = 1; i <= pages; ++i) {
        QImage img(16, 24, QImage::Format_RGB32);
        img.fill(Qt::white);
        QVERIFY(img.save(QDir(dir).filePath(QStringLiteral("%1.png").arg(i, 3, 10, QLatin1Char('0'))), "PNG"));
    }
}

void writeBytes(const QString& path, const QByteArray& bytes) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(f.write(bytes), bytes.size());
}

}  // namespace

class TestSmartAssistantG13 : public QObject {
    Q_OBJECT

private slots:
    void single_entry_point_adapts_to_all_four_tab_contexts() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString fakeHome = tmp.filePath(QStringLiteral("empty_home"));
        ScopedModelHomeOverride homeGuard(fakeHome);
        const QString libDir = tmp.filePath(QStringLiteral("lib"));
        const QString profileDir = tmp.filePath(QStringLiteral("profile"));
        QDir().mkpath(profileDir);

        makeManga(libDir, QStringLiteral("[Sora] Star Tale 1"));
        makeManga(libDir, QStringLiteral("[Sora] Star Tale 2"));

        MainWindow win(profileDir);
        win.show();
        QVERIFY(win.smartAssistantButton() != nullptr);
        QVERIFY(win.smartAssistantButton()->text().contains(QStringLiteral("Умный помощник")));

        AppConfig cfg;
        cfg.sources = {libDir};
        win.applyConfig(cfg, true);
        QVERIFY(win.waitForTasks(10000));
        QCOMPARE(static_cast<int>(win.items().size()), 2);

        // Tab 0 -> Library context
        win.switchTab(0);
        {
            auto dlg = win.createSmartAssistantDialog();
            QCOMPARE(dlg->context(), SmartAssistantContext::Library);
            QVERIFY(dlg->contextHeaderLabel()->text().contains(QStringLiteral("Библиотека")));
        }

        // Tab 1 -> Graph context
        win.switchTab(1);
        {
            auto dlg = win.createSmartAssistantDialog();
            QCOMPARE(dlg->context(), SmartAssistantContext::Graph);
            QVERIFY(dlg->contextHeaderLabel()->text().contains(QStringLiteral("Связи")));
        }

        // Tab 2 -> Builder context
        win.sendToBuilder(win.items(), QStringLiteral("Star Tale"), QStringLiteral("Sora"), true);
        win.switchTab(2);
        {
            auto dlg = win.createSmartAssistantDialog();
            QCOMPARE(dlg->context(), SmartAssistantContext::Builder);
            QVERIFY(dlg->contextHeaderLabel()->text().contains(QStringLiteral("Сборка")));
        }

        // Tab 3 -> Ready context
        win.switchTab(3);
        {
            auto dlg = win.createSmartAssistantDialog();
            QCOMPARE(dlg->context(), SmartAssistantContext::Ready);
            QVERIFY(dlg->contextHeaderLabel()->text().contains(QStringLiteral("Готовые")));
        }

        win.close();
    }

    void cascade_runs_allowed_catalogs_first_and_escalates_to_ai_only_on_gap_or_conflict() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString fakeHome = tmp.filePath(QStringLiteral("home"));
        const QString libDir = tmp.filePath(QStringLiteral("lib"));
        const QString profileDir = tmp.filePath(QStringLiteral("profile"));
        QDir().mkpath(profileDir);

        ScopedModelHomeOverride homeGuard(fakeHome);
        writeBytes(QDir(fakeHome).filePath(QStringLiteral(".lmstudio/models/Qwen-27B-Q4.gguf")), "GGUF fake");
        writeBytes(serverExe(), "fake llama-server");

        makeManga(libDir, QStringLiteral("Moonlit Garden [RJ01999111]"));
        makeManga(libDir, QStringLiteral("Obscure Unknown Work"));

        MainWindow win(profileDir);
        AppConfig cfg;
        cfg.sources = {libDir};
        win.applyConfig(cfg, true);
        QVERIFY(win.waitForTasks(10000));
        QCOMPARE(static_cast<int>(win.items().size()), 2);

        Item knownItem;
        Item gapItem;
        for (const Item& it : win.items()) {
            if (it.path.contains(QStringLiteral("Moonlit Garden"))) knownItem = it;
            else gapItem = it;
        }
        QVERIFY(!knownItem.uid.isEmpty() && !gapItem.uid.isEmpty());

        int aiCalls = 0;
        ScopedChatSessionFactory aiGuard([&](const AIEndpoint&, const std::function<void()>&) -> ChatFn {
            ++aiCalls;
            return [](const std::vector<ChatMessage>&) -> QString {
                return QStringLiteral(
                    "{\"items\":[{\"id\":1,\"author\":\"AI Circle\",\"title\":\"Obscure Unknown Work\","
                    "\"confidence\":\"high\",\"reason\":\"Found by AI\"}]}");
            };
        });

        // --- Case 1: Library item cleanly resolved by DLsite catalog -> 0 AI calls! ---
        {
            HttpTransport dlsiteHitTransport = [](const HttpRequest& req, const OnlineCancelCheck&) {
                if (req.url.contains(QStringLiteral("product.json")) &&
                    req.url.contains(QStringLiteral("RJ01999111"))) {
                    const QByteArray body =
                        "[{\"work_name\":\"Moonlit Garden\",\"maker_name\":\"Circle Luna\","
                        "\"work_type\":\"MNG\",\"regist_date\":\"2024-05-01 00:00:00\","
                        "\"genres\":[{\"name\":\"Romance\"}]}]";
                    return HttpResponse{200, body, {}, false, false};
                }
                return HttpResponse{200, "[]", {}, false, false};
            };

            SmartAssistantDialog dlg(win.store(), cfg, SmartAssistantContext::Library,
                                     win.items(), {knownItem});
            dlg.setHttpTransport(dlsiteHitTransport);
            dlg.runSmartCascade();
            dlg.waitForCascade(8000);

            QCOMPARE(aiCalls, 0);
            QVERIFY(!dlg.didEscalateToAi());
            QCOMPARE(static_cast<int>(dlg.previewMeta().size()), 1);
            QCOMPARE(dlg.previewMeta().front().update.author, QStringLiteral("Circle Luna"));
            QVERIFY(dlg.previewMeta().front().sourceLabel.contains(QStringLiteral("DLsite")));
            QVERIFY(dlg.sourcesList()->count() >= 1);
            QVERIFY(dlg.applyButton()->isEnabled());

            // Reject leaves store untouched
            dlg.reject();
            QVERIFY(!win.applySmartAssistantOutcome(dlg.outcome()));
            for (const Item& it : win.items()) {
                if (it.uid == knownItem.uid) QVERIFY(it.author.isEmpty());
            }

            // Accept applies author & tags cleanly
            QVERIFY(dlg.applyPreview());
            QVERIFY(win.applySmartAssistantOutcome(dlg.outcome()));
            bool updatedAuthor = false;
            for (const Item& it : win.items()) {
                if (it.uid == knownItem.uid && it.author == QStringLiteral("Circle Luna")) {
                    updatedAuthor = true;
                }
            }
            QVERIFY(updatedAuthor);
        }

        // --- Case 2: Library item with catalog gap -> escalates to allowed local AI! ---
        {
            HttpTransport emptyCatalogs = [](const HttpRequest&, const OnlineCancelCheck&) {
                return HttpResponse{200, "<html></html>", {}, false, false};
            };
            SmartAssistantDialog dlg(win.store(), cfg, SmartAssistantContext::Library,
                                     win.items(), {gapItem});
            dlg.setHttpTransport(emptyCatalogs);
            dlg.runSmartCascade();
            dlg.waitForCascade(8000);

            QCOMPARE(aiCalls, 1);
            QVERIFY(dlg.didEscalateToAi());
            QVERIFY(dlg.escalationReason().contains(QStringLiteral("Пробел")));
            QCOMPARE(static_cast<int>(dlg.previewMeta().size()), 1);
            QCOMPARE(dlg.previewMeta().front().update.author, QStringLiteral("AI Circle"));
            QVERIFY(dlg.previewMeta().front().fromAi);
            QVERIFY(dlg.applyPreview());
            QVERIFY(win.applySmartAssistantOutcome(dlg.outcome()));
        }

        // --- Case 3: Builder cross-site conflict escalates to allowed AI, keeps preview/cancel/apply! ---
        {
            const QString lib2 = tmp.filePath(QStringLiteral("lib2"));
            makeManga(lib2, QStringLiteral("[Hana] Blossom Episode B [RJ01000002]"));
            makeManga(lib2, QStringLiteral("[Hana] Blossom Episode A [RJ01000001]"));
            const auto seqItems = scanLibrary({lib2}).items;
            QCOMPARE(static_cast<int>(seqItems.size()), 2);

            Item epA;
            Item epB;
            for (const Item& it : seqItems) {
                if (it.path.contains(QStringLiteral("Episode A"))) epA = it;
                else epB = it;
            }
            win.store()->saveScan(scanLibrary({lib2}));
            win.refreshFromStore();
            win.sendToBuilder({epB, epA}, QStringLiteral("Blossom"), QStringLiteral("Hana"), true);

            int orderAiCalls = 0;
            ScopedChatSessionFactory orderAiGuard([&](const AIEndpoint&, const std::function<void()>&) -> ChatFn {
                ++orderAiCalls;
                return [](const std::vector<ChatMessage>& msgs) -> QString {
                    const QString userMsg = msgs.empty() ? QString() : msgs.back().content;
                    // Place Start before Finale based on whichever ID was assigned to Start
                    const int posStart = userMsg.indexOf(QStringLiteral("Start"));
                    const int posFinale = userMsg.indexOf(QStringLiteral("Finale"));
                    const QString ids = (posStart >= 0 && (posFinale < 0 || posStart < posFinale))
                                            ? QStringLiteral("[1,2]")
                                            : QStringLiteral("[2,1]");
                    return QStringLiteral(
                        "{\"summary\":\"Resolved DLsite vs E-Hentai conflict: Start -> Finale\","
                        "\"warnings\":[\"E-Hentai had reversed upload order\"],"
                        "\"groups\":[{\"title\":\"Blossom Verified\",\"ids\":%1,\"note\":\"Official order\"}]}")
                        .arg(ids);
                };
            });

            // --- Case 3a: Clean DLsite SRI agreement (no conflict, 100% coverage) -> 0 AI calls! ---
            {
                HttpTransport cleanCatalogTransport = [](const HttpRequest& req, const OnlineCancelCheck&) {
                    const QString lower = QUrl::fromPercentEncoding(req.url.toUtf8()).toLower();
                    if (lower.contains(QStringLiteral("product.json")) &&
                        lower.contains(QStringLiteral("rj01000001"))) {
                        return HttpResponse{
                            200,
                            "[{\"work_name\":\"Blossom Episode A\",\"maker_name\":\"Hana\",\"work_type\":\"MNG\","
                            "\"series_id\":\"SRI0000999\",\"series_name\":\"Blossom\",\"regist_date\":\"2024-01-10 00:00:00\"}]",
                            {}, false, false};
                    }
                    if (lower.contains(QStringLiteral("product.json")) &&
                        lower.contains(QStringLiteral("rj01000002"))) {
                        return HttpResponse{
                            200,
                            "[{\"work_name\":\"Blossom Episode B\",\"maker_name\":\"Hana\",\"work_type\":\"MNG\","
                            "\"series_id\":\"SRI0000999\",\"series_name\":\"Blossom\",\"regist_date\":\"2024-06-10 00:00:00\"}]",
                            {}, false, false};
                    }
                    if (lower.contains(QStringLiteral("series_id/sri0000999"))) {
                        return HttpResponse{200, "<div>RJ01000001</div><div>RJ01000002</div>", {}, false, false};
                    }
                    if (lower.contains(QStringLiteral("chaika.moe"))) {
                        return HttpResponse{200, "{\"galleries\":[]}", {}, false, false};
                    }
                    return HttpResponse{200, "<html></html>", {}, false, false};
                };

                auto cleanDlg = win.createSmartAssistantDialog(SmartAssistantContext::Builder);
                cleanDlg->setOrderVerifyDelayMs(0);
                cleanDlg->setHttpTransport(cleanCatalogTransport);
                cleanDlg->runSmartCascade();
                cleanDlg->waitForCascade(8000);

                QCOMPARE(orderAiCalls, 0);
                QVERIFY(!cleanDlg->didEscalateToAi());
                QCOMPARE(static_cast<int>(cleanDlg->previewOrder().size()), 2);
                QCOMPARE(cleanDlg->previewOrder()[0].uid, epA.uid);
                QCOMPARE(cleanDlg->previewOrder()[1].uid, epB.uid);
            }

            // --- Case 3b: Cross-site conflict (DLsite SRI vs reversed E-Hentai) -> escalates to allowed AI! ---
            {
                const QString lib3 = tmp.filePath(QStringLiteral("lib3"));
                makeManga(lib3, QStringLiteral("(C86) [Hana] Blossom Finale"));
                makeManga(lib3, QStringLiteral("(COMITIA108) [Hana] Blossom Start"));
                const auto cItems = scanLibrary({lib3}).items;
                QCOMPARE(static_cast<int>(cItems.size()), 2);
                Item cStart;
                Item cFinale;
                for (const Item& it : cItems) {
                    if (it.path.contains(QStringLiteral("Start"))) cStart = it;
                    else cFinale = it;
                }
                win.store()->saveScan(scanLibrary({lib3}));
                win.refreshFromStore();
                win.sendToBuilder({cFinale, cStart}, QStringLiteral("Blossom"), QStringLiteral("Hana"), true);

                HttpTransport conflictTransport = [](const HttpRequest& req, const OnlineCancelCheck&) {
                    const QString decoded = QUrl::fromPercentEncoding(req.url.toUtf8());
                    const QString lower = decoded.toLower();
                    if (lower.contains(QStringLiteral("e-hentai.org/?f_search="))) {
                        if (lower.contains(QStringLiteral("finale"))) {
                            return HttpResponse{200, "<a href=\"https://e-hentai.org/g/102/bbbbbbbbbb/\">Blossom Finale</a>", {}, false, false};
                        }
                        if (lower.contains(QStringLiteral("start"))) {
                            return HttpResponse{200, "<a href=\"https://e-hentai.org/g/101/aaaaaaaaaa/\">Blossom Start</a>", {}, false, false};
                        }
                        return HttpResponse{200, "<div>none</div>", {}, false, false};
                    }
                    if (lower.contains(QStringLiteral("api.e-hentai.org/api.php"))) {
                        // Reversed upload dates on E-Hentai: Finale (2018) < Start (2020), conflicting with COMITIA108/C86 & DLsite!
                        if (req.body.contains("101")) {
                            return HttpResponse{
                                200,
                                "{\"gmetadata\":[{\"gid\":101,\"token\":\"aaaaaaaaaa\","
                                "\"title\":\"(COMITIA108) [Hana] Blossom Start\","
                                "\"title_jpn\":\"(COMITIA108) [\\u30cf\\u30ca] \\u82b1\\u7269\\u8a9e \\u5e8f\\u7ae0\","
                                "\"posted\":\"1590000000\",\"tags\":[\"artist:hana\"]}]}",
                                {}, false, false};
                        }
                        return HttpResponse{
                            200,
                            "{\"gmetadata\":[{\"gid\":102,\"token\":\"bbbbbbbbbb\","
                            "\"title\":\"(C86) [Hana] Blossom Finale\","
                            "\"title_jpn\":\"(C86) [\\u30cf\\u30ca] \\u82b1\\u7269\\u8a9e \\u7d42\\u7ae0\","
                            "\"posted\":\"1515000000\",\"tags\":[\"artist:hana\"]}]}",
                            {}, false, false};
                    }
                    if (lower.contains(QStringLiteral("series_id/sri0000999"))) {
                        return HttpResponse{200, "<div>RJ01000001</div><div>RJ01000002</div>", {}, false, false};
                    }
                    if (lower.contains(QStringLiteral("dlsite.com/maniax/fsr/"))) {
                        if (decoded.contains(QStringLiteral("\u5e8f\u7ae0"))) {
                            return HttpResponse{200, "<div class=\"work_name\"><a href=\"/maniax/work/=/product_id/RJ01000001.html\">RJ01000001</a></div>", {}, false, false};
                        }
                        if (decoded.contains(QStringLiteral("\u7d42\u7ae0"))) {
                            return HttpResponse{200, "<div class=\"work_name\"><a href=\"/maniax/work/=/product_id/RJ01000002.html\">RJ01000002</a></div>", {}, false, false};
                        }
                        return HttpResponse{200, "<div>nothing</div>", {}, false, false};
                    }
                    if (lower.contains(QStringLiteral("product.json")) &&
                        lower.contains(QStringLiteral("rj01000001"))) {
                        return HttpResponse{
                            200,
                            "[{\"work_name\":\"\u82b1\u7269\u8a9e \u5e8f\u7ae0\",\"maker_name\":\"Hana\",\"work_type\":\"MNG\","
                            "\"series_id\":\"SRI0000999\",\"series_name\":\"Blossom\",\"regist_date\":\"2014-05-05 00:00:00\"}]",
                            {}, false, false};
                    }
                    if (lower.contains(QStringLiteral("product.json")) &&
                        lower.contains(QStringLiteral("rj01000002"))) {
                        return HttpResponse{
                            200,
                            "[{\"work_name\":\"\u82b1\u7269\u8a9e \u7d42\u7ae0\",\"maker_name\":\"Hana\",\"work_type\":\"MNG\","
                            "\"series_id\":\"SRI0000999\",\"series_name\":\"Blossom\",\"regist_date\":\"2014-08-16 00:00:00\"}]",
                            {}, false, false};
                    }
                    if (lower.contains(QStringLiteral("chaika.moe"))) {
                        return HttpResponse{200, "{\"galleries\":[]}", {}, false, false};
                    }
                    return HttpResponse{200, "<html></html>", {}, false, false};
                };

                auto dlg = win.createSmartAssistantDialog(SmartAssistantContext::Builder);
                dlg->setOrderVerifyDelayMs(0);
                dlg->setHttpTransport(conflictTransport);
                dlg->runSmartCascade();
                dlg->waitForCascade(8000);

                QCOMPARE(orderAiCalls, 1);
                QVERIFY(dlg->didEscalateToAi());
                QVERIFY(dlg->escalationReason().contains(QStringLiteral("Расхождение")));
                QCOMPARE(static_cast<int>(dlg->previewOrder().size()), 2);
                QCOMPARE(dlg->previewOrder()[0].uid, cStart.uid);
                QCOMPARE(dlg->previewOrder()[1].uid, cFinale.uid);

                // Reject keeps Builder queue untouched ([cFinale, cStart])
                dlg->reject();
                QVERIFY(!win.applySmartAssistantOutcome(dlg->outcome()));
                QCOMPARE(win.builderView()->queuedItems()[0].uid, cFinale.uid);

                // Accept applies verified order ([cStart, cFinale])!
                QVERIFY(dlg->applyPreview());
                QVERIFY(win.applySmartAssistantOutcome(dlg->outcome()));
                QCOMPARE(win.builderView()->queuedItems()[0].uid, cStart.uid);
                QCOMPARE(win.builderView()->queuedItems()[1].uid, cFinale.uid);
            }
        }

        win.close();
    }

    void offline_mode_skips_catalogs_and_manual_exchange_and_mcp_inbox_work_with_cancel() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString fakeHome = tmp.filePath(QStringLiteral("empty_home"));
        ScopedModelHomeOverride homeGuard(fakeHome);
        const QString libDir = tmp.filePath(QStringLiteral("lib"));
        const QString profileDir = tmp.filePath(QStringLiteral("profile"));
        QDir().mkpath(profileDir);

        makeManga(libDir, QStringLiteral("(C86) [Aki] Rain Finale"));
        makeManga(libDir, QStringLiteral("(COMITIA108) [Aki] Rain Prologue"));

        MainWindow win(profileDir);
        AppConfig cfg;
        cfg.sources = {libDir};
        cfg.offlineOnly = true;
        win.applyConfig(cfg, true);
        QVERIFY(win.waitForTasks(10000));

        JsonObject off;
        off.insert(QStringLiteral("access_mode"), QStringLiteral("offline_only"));
        off.insert(QStringLiteral("offline_only"), true);
        win.store()->set(QStringLiteral("ai_assistant"), JsonValue(off));

        Item prologue;
        Item finale;
        for (const Item& it : win.items()) {
            if (it.path.contains(QStringLiteral("Prologue"))) prologue = it;
            else finale = it;
        }
        win.sendToBuilder({finale, prologue}, QStringLiteral("Rain"), QStringLiteral("Aki"), true);

        // 1) Offline cascade makes ZERO external HTTP calls!
        int httpCalls = 0;
        ScopedHttpTransport netGuard([&](const HttpRequest&, const OnlineCancelCheck&) {
            ++httpCalls;
            return HttpResponse{200, "{}", {}, false, false};
        });
        {
            auto dlg = win.createSmartAssistantDialog(SmartAssistantContext::Builder);
            QVERIFY(dlg->isOfflineOnly());
            dlg->runSmartCascade();
            dlg->waitForCascade(5000);
            QCOMPARE(httpCalls, 0);
            QCOMPARE(static_cast<int>(dlg->previewOrder().size()), 2);
            QCOMPARE(dlg->previewOrder()[0].uid, prologue.uid);
            QCOMPARE(dlg->previewOrder()[1].uid, finale.uid);
        }

        // 2) Manual TOC exchange -> preview -> reject keeps queue untouched -> accept applies order!
        {
            auto dlg = win.createSmartAssistantDialog(SmartAssistantContext::Builder);
            dlg->manualInputEdit()->setPlainText(QStringLiteral("1. Rain Prologue\n2. Rain Finale"));
            QVERIFY(dlg->parseManualInput());
            QCOMPARE(static_cast<int>(dlg->previewOrder().size()), 2);
            QCOMPARE(dlg->previewOrder()[0].uid, prologue.uid);

            dlg->reject();
            QVERIFY(!win.applySmartAssistantOutcome(dlg->outcome()));
            QCOMPARE(win.builderView()->queuedItems()[0].uid, finale.uid);

            QVERIFY(dlg->applyPreview());
            QVERIFY(win.applySmartAssistantOutcome(dlg->outcome()));
            QCOMPARE(win.builderView()->queuedItems()[0].uid, prologue.uid);
        }

        // 3) Manual JSON exchange in Graph context -> sends preview onto GraphView without auto-writing!
        {
            win.switchTab(1);
            auto dlg = win.createSmartAssistantDialog(SmartAssistantContext::Graph);
            const QString jsonReply = QStringLiteral(
                "{\"series_title\":\"Rain\",\"summary\":\"Manual graph\","
                "\"edges\":[{\"from\":\"%1\",\"to\":\"%2\",\"kind\":\"sequel\"}]}")
                                          .arg(prologue.uid, finale.uid);
            dlg->manualInputEdit()->setPlainText(jsonReply);
            QVERIFY(dlg->parseManualInput());
            QVERIFY(dlg->previewGraphProposal().has_value());
            QCOMPARE(static_cast<int>(dlg->previewGraphProposal()->edges.size()), 1);

            QVERIFY(dlg->applyPreview());
            QVERIFY(win.applySmartAssistantOutcome(dlg->outcome()));
            QVERIFY(win.graphView()->hasProposalPreview());
            // Rejecting on GraphView keeps store edges at 0
            win.graphView()->rejectProposal();
            QCOMPARE(static_cast<int>(win.store()->listEdges().size()), 0);
        }

        QCOMPARE(httpCalls, 0);
        win.close();
    }
};

QTEST_MAIN(TestSmartAssistantG13)
#include "test_smart_assistant_g13.moc"
