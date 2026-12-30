#include "core/ai_cluster.hpp"
#include "core/ai_models.hpp"
#include "core/mcp_clients.hpp"
#include "core/online.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"
#include "ui/ai_dialog.hpp"
#include "ui/ai_identify_dialog.hpp"
#include "ui/external_ai_dialog.hpp"
#include "ui/main_window.hpp"
#include "ui/online_dialog.hpp"
#include "ui/order_dialog.hpp"
#include "ui/settings_dialog.hpp"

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

class TestSettingsModesG12 : public QObject {
    Q_OBJECT

private slots:
    void three_modes_visible_and_advanced_spoilers_hide_expert_controls_by_default() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString fakeHome = tmp.filePath(QStringLiteral("home"));
        const QString fakeAppData = tmp.filePath(QStringLiteral("appdata"));
        const QString profileDir = tmp.filePath(QStringLiteral("profile"));
        QDir().mkpath(profileDir);

        ScopedMcpClientsEnv mcpGuard(fakeHome, fakeAppData, tmp.filePath(QStringLiteral("manga-manager-mcp.exe")));
        Store store(QDir(profileDir).filePath(QStringLiteral("index.db")));

        SettingsDialog dlg(AppConfig{}, profileDir, QDir(profileDir).filePath(QStringLiteral("manager.log")),
                           false, false, {}, nullptr, &store);
        dlg.show();
        QTest::qWait(20);

        // Locate «ИИ и агенты» and «Сайты» tabs
        int aiTabIdx = -1;
        int sitesTabIdx = -1;
        for (int i = 0; i < dlg.tabs()->count(); ++i) {
            const QString t = dlg.tabs()->tabText(i);
            if (t.contains(QStringLiteral("ИИ"))) aiTabIdx = i;
            if (t.contains(QStringLiteral("Сайты"))) sitesTabIdx = i;
        }
        QVERIFY(aiTabIdx >= 0);
        QVERIFY(sitesTabIdx >= 0);

        // Switch to «ИИ и агенты»: 3 modes immediately visible!
        dlg.tabs()->setCurrentIndex(aiTabIdx);
        QTest::qWait(10);
        QVERIFY(dlg.modeAutoRadio()->isVisible());
        QVERIFY(dlg.modeOfflineRadio()->isVisible());
        QVERIFY(dlg.modeCloudRadio()->isVisible());
        QVERIFY(dlg.modeAutoRadio()->text().contains(QStringLiteral("Авто")));
        QVERIFY(dlg.modeOfflineRadio()->text().contains(QStringLiteral("Только офлайн на этом ПК")));
        QVERIFY(dlg.modeCloudRadio()->text().contains(QStringLiteral("Облачный ИИ по ключу")));
        QVERIFY(dlg.modeAutoRadio()->isChecked());

        // «Для опытных» spoiler collapsed by default — hides MCP, TOML/JSON, GGUF, CLI, SHA-1, API, ports!
        QVERIFY(dlg.advancedAiToggle()->isVisible());
        QVERIFY(!dlg.advancedAiToggle()->isChecked());
        QVERIFY(dlg.advancedAiContainer()->isHidden());
        QVERIFY(!dlg.cloudUrlEdit()->isVisible());
        QVERIFY(!dlg.unslothUrlEdit()->isVisible());
        QVERIFY(!dlg.ggufPathCombo()->isVisible());
        QVERIFY(!dlg.localServerUrlCombo()->isVisible());
        QVERIFY(!dlg.coverSha1Check()->isVisible());
        QVERIFY(!dlg.unslothMcpExportButton()->isVisible());

        // Expanding «Для опытных» reveals all expert controls
        dlg.advancedAiToggle()->click();
        QTest::qWait(10);
        QVERIFY(dlg.advancedAiToggle()->isChecked());
        QVERIFY(!dlg.advancedAiContainer()->isHidden());
        QVERIFY(dlg.cloudUrlEdit()->isVisible());
        QVERIFY(dlg.unslothUrlEdit()->isVisible());
        QVERIFY(dlg.ggufPathCombo()->isVisible());
        QVERIFY(dlg.localServerUrlCombo()->isVisible());
        QVERIFY(dlg.coverSha1Check()->isVisible());
        QVERIFY(dlg.unslothMcpExportButton()->isVisible());

        // Switch to «Сайты»: cookies, SHA-1, and site URL templates hidden under «Для опытных» by default!
        dlg.tabs()->setCurrentIndex(sitesTabIdx);
        QTest::qWait(10);
        QVERIFY(dlg.advancedSitesToggle()->isVisible());
        QVERIFY(!dlg.advancedSitesToggle()->isChecked());
        QVERIFY(dlg.advancedSitesContainer()->isHidden());
        QVERIFY(!dlg.exMemberEdit()->isVisible());
        QVERIFY(!dlg.sitesTable()->isVisible());

        // Expanding «Для опытных» on Sites reveals cookies & templates
        dlg.advancedSitesToggle()->click();
        QTest::qWait(10);
        QVERIFY(!dlg.advancedSitesContainer()->isHidden());
        QVERIFY(dlg.exMemberEdit()->isVisible());
        QVERIFY(dlg.sitesTable()->isVisible());
        dlg.close();
    }

    void cloud_requires_explicit_consent_and_is_blocked_until_checked() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString libDir = tmp.filePath(QStringLiteral("lib"));
        const QString profileDir = tmp.filePath(QStringLiteral("profile"));
        QDir().mkpath(profileDir);
        makeManga(libDir, QStringLiteral("Mystery Work 1"));

        const auto items = scanLibrary({libDir}).items;
        Store store(QDir(profileDir).filePath(QStringLiteral("index.db")));

        int httpCalls = 0;
        ScopedHttpTransport netGuard([&](const HttpRequest& req, const OnlineCancelCheck&) {
            ++httpCalls;
            if (req.url.endsWith(QStringLiteral("/models"))) {
                return HttpResponse{200, "{\"data\":[{\"id\":\"cloud-test-model\"}]}", {}, false, false};
            }
            return HttpResponse{
                200,
                "{\"choices\":[{\"message\":{\"content\":\"{\\\"items\\\":[{\\\"id\\\":1,\\\"author\\\":\\\"Ren\\\",\\\"confidence\\\":\\\"high\\\",\\\"reason\\\":\\\"OK\\\"}]}\"}}]}",
                {},
                false,
                false,
            };
        });

        // 1) Selecting «Облачный ИИ по ключу» WITHOUT checking explicit consent checkbox must block cloud!
        {
            SettingsDialog dlg(AppConfig{}, profileDir, {}, false, false, {}, nullptr, &store);
            dlg.setAiAccessMode(QStringLiteral("cloud"));
            dlg.setCloudConsent(false);
            dlg.cloudUrlEdit()->setText(QStringLiteral("https://cloud-consent.example/v1"));
            dlg.cloudModelEdit()->setText(QStringLiteral("cloud-test-model"));
            dlg.cloudKeyEdit()->setText(QStringLiteral("sk-consent-test"));

            const CloudProbeResult blockedProbe = dlg.probeCloudApi();
            QVERIFY(!blockedProbe.ok);
            QVERIFY(blockedProbe.message.contains(QStringLiteral("соглас")));
            QCOMPARE(httpCalls, 0);

            QVERIFY(dlg.applyAndAccept());
            const JsonObject saved = store.get(QStringLiteral("ai_assistant"))->asObject();
            QVERIFY(!isCloudAiAllowed(saved));
        }

        // 2) AIDialog, AIIdentifyDialog, and ExternalAIDialog must ALL block cloud without consent (0 HTTP hits!)
        {
            AIDialog aiDlg(&store, items, items);
            aiDlg.providerBox()->setCurrentIndex(aiDlg.providerBox()->findData(QStringLiteral("cloud_api")));
            const CloudProbeResult p = aiDlg.probeCloud();
            QVERIFY(!p.ok);
            aiDlg.runAi();
            aiDlg.waitForWorker(2000);
            QVERIFY(aiDlg.lastError().contains(QStringLiteral("соглас")));

            AIIdentifyDialog idDlg(&store, items, {});
            const int cIdx = idDlg.providerBox()->findText(QStringLiteral("облачный API"), Qt::MatchContains);
            QVERIFY(cIdx >= 0);
            idDlg.providerBox()->setCurrentIndex(cIdx);
            idDlg.startSearch();
            idDlg.waitForWorker(2000);
            QVERIFY(idDlg.lastError().contains(QStringLiteral("соглас")));

            ExternalAIDialog extDlg(&store, items, items);
            extDlg.directProviderBox()->setCurrentIndex(
                extDlg.directProviderBox()->findData(QStringLiteral("cloud_api")));
            bool threw = false;
            try {
                (void)extDlg.buildDirectEndpoint();
            } catch (const ModelError& exc) {
                threw = QString::fromUtf8(exc.what()).contains(QStringLiteral("соглас"));
            }
            QVERIFY(threw);
            QCOMPARE(httpCalls, 0);
        }

        // 3) After user explicitly checks consent in SettingsDialog -> cloud succeeds!
        {
            SettingsDialog dlg(AppConfig{}, profileDir, {}, false, false, {}, nullptr, &store);
            dlg.setAiAccessMode(QStringLiteral("cloud"));
            dlg.setCloudConsent(true);
            const CloudProbeResult okProbe = dlg.probeCloudApi();
            QVERIFY(okProbe.ok);
            QCOMPARE(httpCalls, 1);
            QVERIFY(dlg.applyAndAccept());

            const JsonObject saved = store.get(QStringLiteral("ai_assistant"))->asObject();
            QVERIFY(isCloudAiAllowed(saved));

            AIIdentifyDialog idDlg(&store, items, {});
            const int cIdx = idDlg.providerBox()->findText(QStringLiteral("облачный API"), Qt::MatchContains);
            idDlg.providerBox()->setCurrentIndex(cIdx);
            idDlg.startSearch();
            idDlg.waitForWorker(5000);
            QCOMPARE(httpCalls, 2);
            QCOMPARE(static_cast<int>(idDlg.results().size()), 1);
            QCOMPARE(idDlg.results()[0].author, QStringLiteral("Ren"));
        }
    }

    void offline_only_mode_blocks_all_external_network_across_app_while_local_works() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString fakeHome = tmp.filePath(QStringLiteral("home"));
        const QString libDir = tmp.filePath(QStringLiteral("lib"));
        const QString profileDir = tmp.filePath(QStringLiteral("profile"));
        QDir().mkpath(profileDir);

        ScopedModelHomeOverride homeGuard(fakeHome);
        writeBytes(QDir(fakeHome).filePath(QStringLiteral(".lmstudio/models/Qwen-27B-Q4.gguf")), "GGUF fake");
        writeBytes(serverExe(), "fake llama-server");

        makeManga(libDir, QStringLiteral("(C86) [Aki] Rain Finale"));
        makeManga(libDir, QStringLiteral("(COMITIA108) [Aki] Rain Prologue"));

        MainWindow win(profileDir);
        AppConfig cfg;
        cfg.sources = {libDir};
        win.applyConfig(cfg, true);
        QVERIFY(win.waitForTasks(10000));
        QCOMPARE(static_cast<int>(win.items().size()), 2);

        // Switch to «Только офлайн на этом ПК» via SettingsDialog
        {
            auto sDlg = win.createSettingsDialog();
            sDlg->setAiAccessMode(QStringLiteral("offline_only"));
            QVERIFY(sDlg->applyAndAccept());
            win.applyConfig(sDlg->outcome().config, false);
        }

        int externalHttpCalls = 0;
        ScopedHttpTransport netGuard([&](const HttpRequest&, const OnlineCancelCheck&) {
            ++externalHttpCalls;
            return HttpResponse{200, "{}", {}, false, false};
        });

        // 1) SettingsDialog cloud & ExHentai probes blocked
        {
            auto sDlg = win.createSettingsDialog();
            QVERIFY(sDlg->modeOfflineRadio()->isChecked());
            QVERIFY(!sDlg->probeCloudApi().ok);
            QVERIFY(!sDlg->probeExhentaiCookies().first);
        }

        // 2) OnlineDialog blocks auto-search & URL fetch, while manual pasted TOC match STILL works locally!
        {
            auto oDlg = win.createOnlineDialog(win.items().front(), 0);
            QVERIFY(!oDlg->errorBanner()->isHidden());
            QVERIFY(!oDlg->searchButton()->isEnabled());
            QVERIFY(!oDlg->fetchUrlButton()->isEnabled());
            oDlg->queryEdit()->setText(QStringLiteral("Rain"));
            oDlg->runAutoSearch();
            oDlg->urlEdit()->setText(QStringLiteral("https://www.dlsite.com/maniax/work/=/product_id/RJ01234567.html"));
            oDlg->fetchFromUrl();
            oDlg->waitForNetwork(1000);

            // Local manual TOC match works 100% offline!
            oDlg->tocEdit()->setPlainText(QStringLiteral("1. Rain Prologue\n2. Rain Finale"));
            oDlg->applyLocalMatch();
            QCOMPARE(oDlg->outcome().action, OnlineDialogOutcome::Action::LoadBuilder);
            QCOMPARE(static_cast<int>(oDlg->outcome().items.size()), 2);
        }

        // 3) OrderVerifyDialog blocks auto-search (even with autoStart=true) & URL fetch, while local analysis works!
        win.sendToBuilder(win.items(), QStringLiteral("Rain"), QStringLiteral("Aki"), true);
        {
            auto vDlg = win.createOrderVerifyDialog(/*autoStart=*/true);
            QVERIFY(vDlg->isOfflineOnly());
            QVERIFY(!vDlg->errorBanner()->isHidden());
            QVERIFY(!vDlg->recheckButton()->isEnabled());
            QTest::qWait(120);
            vDlg->startAutoSearch();
            vDlg->urlEdit()->setText(QStringLiteral("https://www.dlsite.com/maniax/fsr/=/keyword/SRI00001"));
            vDlg->fetchUrl();
            vDlg->waitForNetwork(1000);
            QVERIFY(vDlg->report().has_value());
            QCOMPARE(static_cast<int>(vDlg->report()->orderedItems().size()), 2);
        }

        // 4) AIIdentifyDialog & AIDialog block cloud/web-CLI while keeping local offline providers available!
        {
            auto idDlg = win.createAiIdentifyDialog(win.items());
            QVERIFY(idDlg->isOfflineOnly());
            QCOMPARE(idDlg->providerBox()->findText(QStringLiteral("облачный API"), Qt::MatchContains), -1);
            const QString localMode = idDlg->buildEndpoint().mode;
            QVERIFY(localMode == QStringLiteral("gguf") ||
                    localMode == QStringLiteral("unsloth_studio") ||
                    localMode == QStringLiteral("server"));

            auto aiDlg = win.createAiDialog();
            QVERIFY(aiDlg->isOfflineOnly());
            aiDlg->providerBox()->setCurrentIndex(aiDlg->providerBox()->findData(QStringLiteral("cloud_api")));
            aiDlg->runAi();
            aiDlg->waitForWorker(1000);
        }

        // ZERO external network requests occurred anywhere!
        QCOMPARE(externalHttpCalls, 0);
        win.close();
    }
};

QTEST_MAIN(TestSettingsModesG12)
#include "test_settings_modes_g12.moc"
