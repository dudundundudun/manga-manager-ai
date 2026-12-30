#include "core/agent_cli.hpp"
#include "core/ai_cluster.hpp"
#include "core/ai_models.hpp"
#include "core/local_ai.hpp"
#include "core/online.hpp"
#include "core/order_verify.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"
#include "ui/ai_dialog.hpp"
#include "ui/ai_identify_dialog.hpp"
#include "ui/main_window.hpp"
#include "ui/order_dialog.hpp"
#include "ui/research_dialog.hpp"
#include "ui/settings_dialog.hpp"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>
#include <QtTest>

#include <vector>

using namespace mma::core;
using namespace mma::ui;

namespace {

void writeBytes(const QString& path, const QByteArray& data) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Truncate), qPrintable(path));
    QCOMPARE(f.write(data), qint64(data.size()));
    f.close();
}

void addManga(const QString& root, const QString& folder, const QColor& color) {
    const QString dir = normalizeWinPath(root + QLatin1Char('/') + folder);
    QVERIFY(QDir().mkpath(dir));
    QImage img(16, 16, QImage::Format_RGB32);
    img.fill(color);
    QVERIFY(img.save(dir + QStringLiteral("/001.png"), "PNG"));
}

}  // namespace

class TestAiDialogsG07 : public QObject {
    Q_OBJECT

private slots:
    void ai_dialog_renders_both_unsloth_modes_applies_and_rejects_cleanly();
    void ai_identify_uses_custom_cloud_url_migrates_legacy_and_enforces_offline_only();
    void research_model_picker_default_qwen27_restart_persistence_and_ai_match();
    void settings_ai_tab_and_order_verify_conflict_handoff();
};

void TestAiDialogsG07::ai_dialog_renders_both_unsloth_modes_applies_and_rejects_cleanly() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString home = normalizeWinPath(tmp.path() + QStringLiteral("/home"));
    const QString lib = normalizeWinPath(tmp.path() + QStringLiteral("/lib"));
    ScopedModelHomeOverride homeGuard(home);

    const QString ggufPath = normalizeWinPath(home + QStringLiteral("/.lmstudio/models/Qwen-27B-Q4.gguf"));
    writeBytes(ggufPath, "GGUF qwen 27b");
    writeBytes(serverExe(), "fake llama-server");

    addManga(lib, QStringLiteral("[Mika] Alpha"), Qt::red);
    addManga(lib, QStringLiteral("[Mika] Beta"), Qt::blue);
    const std::vector<Item> items = scanLibrary({lib}).items;
    QCOMPARE(static_cast<int>(items.size()), 2);

    Store store(normalizeWinPath(tmp.path() + QStringLiteral("/db.sqlite")));

    // 1) Unsloth Studio mode
    {
        AIDialog dlg(&store, items, items, QStringLiteral("Mika"), std::nullopt,
                     QStringLiteral("unsloth_studio"), false);
        dlg.show();
        QApplication::processEvents();
        QCOMPARE(dlg.providerBox()->currentData().toString(), QStringLiteral("unsloth_studio"));
        const AIEndpoint ep = dlg.buildEndpoint();
        QCOMPARE(ep.mode, QStringLiteral("unsloth_studio"));
        QCOMPARE(ep.target, QString::fromLatin1(kUnslothDefaultUrl));

        // Present preview and REJECT -> outcome must stay unapplied!
        dlg.presentProposals({ProposedGroup{QStringLiteral("Mika Arc"), {items[1], items[0]}, QStringLiteral("Готово")}});
        QVERIFY(dlg.applyButton()->isEnabled());
        dlg.reject();
        QVERIFY(!dlg.outcome().applied);
        QVERIFY(dlg.outcome().items.empty());
    }

    // 2) Unsloth GGUF mode + apply
    {
        AIDialog dlg(&store, items, items, QStringLiteral("Mika"), std::nullopt,
                     QStringLiteral("gguf"), false);
        dlg.show();
        QApplication::processEvents();
        QCOMPARE(dlg.providerBox()->currentData().toString(), QStringLiteral("gguf"));
        const AIEndpoint ep = dlg.buildEndpoint();
        QCOMPARE(ep.mode, QStringLiteral("gguf"));
        QVERIFY(winPathsEqual(ep.target, ggufPath));

        dlg.presentProposals({ProposedGroup{QStringLiteral("Mika Arc"), {items[1], items[0]}, QStringLiteral("Готово")}});
        QVERIFY(dlg.applySelectedGroup());
        QVERIFY(dlg.outcome().applied);
        QCOMPARE(dlg.outcome().title, QStringLiteral("Mika Arc"));
        QCOMPARE(dlg.outcome().items[0].uid, items[1].uid);
        QCOMPARE(dlg.outcome().items[1].uid, items[0].uid);
    }
}

void TestAiDialogsG07::ai_identify_uses_custom_cloud_url_migrates_legacy_and_enforces_offline_only() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString home = normalizeWinPath(tmp.path() + QStringLiteral("/home"));
    const QString lib = normalizeWinPath(tmp.path() + QStringLiteral("/lib"));
    ScopedModelHomeOverride homeGuard(home);

    CliDiscoveryEnv cliEnv;
    cliEnv.homeDir = home;
    cliEnv.localAppData = home + QStringLiteral("\\local");
    cliEnv.skipRegistry = true;
    ScopedCliDiscoveryEnv cliGuard(cliEnv);

    addManga(lib, QStringLiteral("Mystery Story"), Qt::darkGreen);
    const std::vector<Item> items = scanLibrary({lib}).items;
    QCOMPARE(static_cast<int>(items.size()), 1);

    Store store(normalizeWinPath(tmp.path() + QStringLiteral("/db.sqlite")));
    QMap<QString, QString> existingAuthors;
    existingAuthors.insert(canonicalAuthorKey(QStringLiteral("Mika")), QStringLiteral("Mika"));

    // 1) Custom cloud_url saved in Settings MUST be honored by AIIdentifyDialog (fixing Python 1.8.0 bug!)
    const QString customGateway = QStringLiteral("https://custom-llm.myhost.example/v1");
    {
        JsonObject ai;
        ai.insert(QStringLiteral("access_mode"), QStringLiteral("cloud"));
        ai.insert(QStringLiteral("cloud_preset"), QStringLiteral("custom"));
        ai.insert(QStringLiteral("cloud_url"), customGateway);
        ai.insert(QStringLiteral("cloud_model"), QStringLiteral("my-custom-flash"));
        ai.insert(QStringLiteral("cloud_api_key"), QStringLiteral("sk-custom-key"));
        store.set(QStringLiteral("ai_assistant"), JsonValue(ai));

        AIIdentifyDialog dlg(&store, items, existingAuthors);
        const int cloudIdx = dlg.providerBox()->findText(QStringLiteral("облачный API"), Qt::MatchContains);
        QVERIFY(cloudIdx >= 0);
        dlg.providerBox()->setCurrentIndex(cloudIdx);

        const AIEndpoint ep = dlg.buildEndpoint();
        QCOMPARE(ep.mode, QStringLiteral("cloud_api"));
        QCOMPARE(ep.target, customGateway);
        QCOMPARE(ep.modelName, QStringLiteral("my-custom-flash"));

        // Verify live search hits the EXACT custom cloud_url (and NOT Gemini!)
        QString requestedUrl;
        ScopedHttpTransport httpGuard([&](const HttpRequest& req, const OnlineCancelCheck&) {
            requestedUrl = req.url;
            return HttpResponse{
                200,
                "{\"choices\":[{\"message\":{\"content\":\"{\\\"items\\\":[{\\\"id\\\":1,\\\"author\\\":\\\"Mika\\\",\\\"confidence\\\":\\\"high\\\",\\\"reason\\\":\\\"OK\\\"}]}\"}}]}",
                {},
                false,
                false,
            };
        });
        dlg.startSearch();
        dlg.waitForWorker(5000);
        QVERIFY2(requestedUrl.startsWith(customGateway), qPrintable(requestedUrl));
        QCOMPARE(static_cast<int>(dlg.results().size()), 1);
        QCOMPARE(dlg.results()[0].author, QStringLiteral("Mika"));
        QVERIFY(dlg.results()[0].matchedLibrary);

        // User can reject preliminary result cleanly (acceptedUpdates remains empty)
        dlg.reject();
        QVERIFY(dlg.acceptedUpdates().empty());
    }

    // 2) Legacy cloud_base_url without cloud_url prompts migration instead of silently calling Gemini
    {
        JsonObject legacy;
        legacy.insert(QStringLiteral("cloud_preset"), QStringLiteral("gemini"));
        legacy.insert(QStringLiteral("cloud_base_url"), QStringLiteral("https://legacy-proxy.example/v1"));
        legacy.insert(QStringLiteral("cloud_api_key"), QStringLiteral("sk-legacy"));
        store.set(QStringLiteral("ai_assistant"), JsonValue(legacy));

        AIIdentifyDialog dlg(&store, items, existingAuthors);
        QVERIFY(dlg.needsCloudMigration());
        QVERIFY(!dlg.migrationBanner()->isHidden());
        const int cloudIdx = dlg.providerBox()->findText(QStringLiteral("облачный API"), Qt::MatchContains);
        QVERIFY(cloudIdx >= 0);
        dlg.providerBox()->setCurrentIndex(cloudIdx);
        QVERIFY(!dlg.runButton()->isEnabled());

        // Migrate -> now points to legacy proxy in unified cloud_url!
        QVERIFY(dlg.migrateLegacyCloudConfig(true));
        QVERIFY(!dlg.needsCloudMigration());
        const int cloudIdx2 = dlg.providerBox()->findText(QStringLiteral("облачный API"), Qt::MatchContains);
        dlg.providerBox()->setCurrentIndex(cloudIdx2);
        QCOMPARE(dlg.buildEndpoint().target, QStringLiteral("https://legacy-proxy.example/v1"));
    }

    // 3) Strict «Только офлайн» mode disables Cloud API & external CLI in BOTH AIIdentifyDialog and AIDialog!
    {
        const QString ggufPath = normalizeWinPath(home + QStringLiteral("/.lmstudio/models/Qwen-27B-Q4.gguf"));
        writeBytes(ggufPath, "GGUF qwen 27b");
        writeBytes(serverExe(), "fake llama-server");

        JsonObject off;
        off.insert(QStringLiteral("access_mode"), QStringLiteral("offline_only"));
        off.insert(QStringLiteral("cloud_url"), customGateway);
        off.insert(QStringLiteral("cloud_api_key"), QStringLiteral("sk-custom"));
        off.insert(QStringLiteral("cloud_model"), QStringLiteral("m1"));
        store.set(QStringLiteral("ai_assistant"), JsonValue(off));

        bool anyNetworkHit = false;
        ScopedHttpTransport netGuard([&](const HttpRequest&, const OnlineCancelCheck&) {
            anyNetworkHit = true;
            return HttpResponse{500, "{}", {}, false, false};
        });

        AIIdentifyDialog idDlg(&store, items, existingAuthors);
        QVERIFY(idDlg.isOfflineOnly());
        QVERIFY(!idDlg.offlineBanner()->isHidden());
        // Cloud API & CLI agents must NOT appear in provider list under offline_only!
        QCOMPARE(idDlg.providerBox()->findText(QStringLiteral("облачный API"), Qt::MatchContains), -1);
        QCOMPARE(idDlg.providerBox()->findText(QStringLiteral("веб-поиском"), Qt::MatchContains), -1);
        // Local GGUF remains available offline!
        QCOMPARE(idDlg.buildEndpoint().mode, QStringLiteral("gguf"));

        AIDialog aiDlg(&store, items, items, QStringLiteral("Mika"));
        QVERIFY(aiDlg.isOfflineOnly());
        QVERIFY(!aiDlg.offlineBanner()->isHidden());
        const int cIdx = aiDlg.providerBox()->findData(QStringLiteral("cloud_api"));
        aiDlg.providerBox()->setCurrentIndex(cIdx);
        QVERIFY(!aiDlg.startButton()->isEnabled());
        const CloudProbeResult probe = aiDlg.probeCloud();
        QVERIFY(!probe.ok);
        QVERIFY(probe.message.contains(QStringLiteral("Только офлайн")));
        QVERIFY(!anyNetworkHit);
    }
}

void TestAiDialogsG07::research_model_picker_default_qwen27_restart_persistence_and_ai_match() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString home = normalizeWinPath(tmp.path() + QStringLiteral("/home"));
    const QString lib = normalizeWinPath(tmp.path() + QStringLiteral("/lib"));
    ScopedModelHomeOverride homeGuard(home);

    writeBytes(home + QStringLiteral("/.lmstudio/models/Qwen-27B-Q4.gguf"), "GGUF qwen35 27b");
    writeBytes(home + QStringLiteral("/.lmstudio/models/Qwen4/Qwen4-35B-A3B-Heretic-v3-UD-Q4_K_XL-00001-of-00002.gguf"),
               "GGUF qwen4exp 35b");
    writeBytes(home + QStringLiteral("/.lmstudio/models/Qwen4/Qwen4-35B-A3B-Heretic-v3-UD-Q4_K_XL-00002-of-00002.gguf"),
               "GGUF split");
    writeBytes(home + QStringLiteral("/.cache/huggingface/hub/models--test/snapshots/rev/Gemma4-26B.gguf"),
               "GGUF gemma4 26b");
    writeBytes(home + QStringLiteral("/.ollama/models/.studio_links/rev/qwen2.5-7b.gguf"),
               "GGUF qwen2.5 7b");
    writeBytes(serverExe(), "fake llama-server");

    addManga(lib, QStringLiteral("[A] Sora"), Qt::red);
    addManga(lib, QStringLiteral("[A] Ame"), Qt::blue);
    const std::vector<Item> items = scanLibrary({lib}).items;
    Store store(normalizeWinPath(tmp.path() + QStringLiteral("/db.sqlite")));

    ScopedLocalSessionFactory sessionGuard(
        [](const LocalModel&, const std::function<void()>&) -> LocalPredictFn {
            return [](const JsonValue& options, const QString& title, bool) -> QString {
                const QString want = (title == QStringLiteral("Sora")) ? QStringLiteral("Sky")
                                                                       : QStringLiteral("Rain");
                for (const auto& [k, v] : options.asObject().entries()) {
                    if (v.toString() == want) return k;
                }
                return QStringLiteral("NONE");
            };
        });

    // Cycle through profiles across dialog restarts, checking default qwen27 first!
    QStringList observedDefaults;
    for (const QString& target : {QStringLiteral("gemma26"), QStringLiteral("qwen7"),
                                  QStringLiteral("qwen35"), QStringLiteral("qwen27")}) {
        ManualTocDialog dlg(items, &store, QStringLiteral("Test"), QStringLiteral("A"));
        auto* picker = dlg.findChild<QComboBox*>(QStringLiteral("modelPicker"));
        QVERIFY(picker != nullptr);
        observedDefaults.append(picker->currentData().toString());
        picker->setCurrentIndex(picker->findData(target));
        dlg.tocEdit()->setPlainText(QStringLiteral("1. Sky\n2. Rain"));
        QVERIFY(dlg.runMatchWithAi());
        QCOMPARE(dlg.matchedRowCount(), 2);
    }
    QCOMPARE(observedDefaults, (QStringList{QStringLiteral("qwen27"), QStringLiteral("gemma26"),
                                            QStringLiteral("qwen7"), QStringLiteral("qwen35")}));
}

void TestAiDialogsG07::settings_ai_tab_and_order_verify_conflict_handoff() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString home = normalizeWinPath(tmp.path() + QStringLiteral("/profile"));
    const QString lib = normalizeWinPath(tmp.path() + QStringLiteral("/lib"));
    addManga(lib, QStringLiteral("(C86) [Mika] Story Part 2"), Qt::red);
    addManga(lib, QStringLiteral("(COMITIA108) [Mika] Story Part 1"), Qt::blue);

    MainWindow win(home, false);
    win.show();
    AppConfig cfg;
    cfg.sources = {lib};
    win.applyConfig(cfg, true);
    QVERIFY(win.waitForTasks(10000));
    QCOMPARE(static_cast<int>(win.items().size()), 2);

    // 1) SettingsDialog has «ИИ и агенты» tab and persists unified cloud_url & access_mode
    {
        auto dlg = win.createSettingsDialog();
        int aiIdx = -1;
        for (int i = 0; i < dlg->tabs()->count(); ++i) {
            if (dlg->tabs()->tabText(i).contains(QStringLiteral("ИИ"))) {
                aiIdx = i;
                break;
            }
        }
        QVERIFY(aiIdx >= 0);
        dlg->tabs()->setCurrentIndex(aiIdx);
        dlg->cloudUrlEdit()->setText(QStringLiteral("https://gw.example.org/v1"));
        dlg->cloudModelEdit()->setText(QStringLiteral("gw-flash"));
        dlg->cloudKeyEdit()->setText(QStringLiteral("sk-gw"));
        QVERIFY(dlg->applyAndAccept());

        const auto saved = win.store()->get(QStringLiteral("ai_assistant"));
        QVERIFY(saved.has_value() && saved->isObject());
        QCOMPARE(saved->asObject().value(QStringLiteral("cloud_url")).toString(),
                 QStringLiteral("https://gw.example.org/v1"));
        QVERIFY(!saved->asObject().contains(QStringLiteral("cloud_base_url")));
    }

    // 2) Conflict handoff from OrderVerifyDialog -> AIDialog -> apply to Builder queue
    win.sendToBuilder(win.items(), QStringLiteral("Story"), QStringLiteral("Mika"), true);
    OrderReport rep = analyzeOrderEvidence(win.items());
    auto aiDlg = win.createAiDialog(rep, QStringLiteral("unsloth_studio"), false);
    QVERIFY(aiDlg != nullptr);
    QCOMPARE(aiDlg->providerBox()->currentData().toString(), QStringLiteral("unsloth_studio"));
    const std::vector<Item> reordered = rep.orderedItems();
    aiDlg->presentProposals({ProposedGroup{QStringLiteral("Story"), reordered, QStringLiteral("COMITIA108 -> C86")}},
                            QStringLiteral("Конфликт устранён"),
                            {QStringLiteral("E-Hentai имел обратный порядок")});
    QVERIFY(!aiDlg->aiWarnBanner()->isHidden());
    QVERIFY(aiDlg->applySelectedGroup());
    QVERIFY(win.applyAiDialogOutcome(aiDlg->outcome()));
    QCOMPARE(win.builderView()->queuedItems().front().uid, reordered.front().uid);
    win.close();
}

QTEST_MAIN(TestAiDialogsG07)
#include "test_ai_dialogs_g07.moc"
