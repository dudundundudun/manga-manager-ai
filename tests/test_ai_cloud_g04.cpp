#include "core/ai_cluster.hpp"
#include "core/diagnostics.hpp"
#include "core/online.hpp"

#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include <vector>

using namespace mma::core;

class TestAiCloudG04 : public QObject {
    Q_OBJECT

private slots:
    void presets_https_enforcement_and_chat_completions_normalization();
    void all_five_cloud_providers_probe_and_chat_via_mock();
    void error_explanations_and_zero_secret_leak_in_diagnostics_log();
    void unified_cloud_url_and_legacy_cloud_base_url_migration();
};

void TestAiCloudG04::presets_https_enforcement_and_chat_completions_normalization() {
    const auto& presets = cloudApiPresets();
    QCOMPARE(static_cast<int>(presets.size()), 5);
    QVERIFY(findCloudApiPreset(QStringLiteral("gemini")) != nullptr);
    QVERIFY(findCloudApiPreset(QStringLiteral("openai")) != nullptr);
    QVERIFY(findCloudApiPreset(QStringLiteral("openrouter")) != nullptr);
    QVERIFY(findCloudApiPreset(QStringLiteral("deepseek")) != nullptr);
    QVERIFY(findCloudApiPreset(QStringLiteral("custom")) != nullptr);

    // Strip /chat/completions and trailing slashes cleanly.
    QCOMPARE(normalizeCloudBaseUrl(QStringLiteral("https://api.openai.com/v1/chat/completions")),
             QStringLiteral("https://api.openai.com/v1"));
    QCOMPARE(normalizeCloudBaseUrl(QStringLiteral("https://openrouter.ai/api/v1/")),
             QStringLiteral("https://openrouter.ai/api/v1"));

    // Reject HTTP, empty, malformed, and embedded credentials.
    for (const QString& bad : {
             QStringLiteral("http://insecure.example.com/v1"),
             QStringLiteral("http://127.0.0.1:8080/v1"),
             QStringLiteral("ftp://api.example.com/v1"),
             QStringLiteral("https://user:pass@api.example.com/v1"),
             QStringLiteral("not-a-url"),
             QStringLiteral(""),
         }) {
        bool threw = false;
        try {
            (void)normalizeCloudBaseUrl(bad);
        } catch (const ModelError&) {
            threw = true;
        }
        QVERIFY2(threw, qPrintable(bad));
    }
}

void TestAiCloudG04::all_five_cloud_providers_probe_and_chat_via_mock() {
    struct Case {
        QString label;
        QString baseUrl;
        QString model;
        QString apiKey;
        QByteArray modelsResp;
    };
    const std::vector<Case> cases = {
        {QStringLiteral("gemini"),
         QStringLiteral("https://generativelanguage.googleapis.com/v1beta/openai"),
         QStringLiteral("gemini-2.5-flash"),
         QStringLiteral("AIza-fake-gemini-key"),
         "{\"data\":[{\"id\":\"models/gemini-2.5-flash\"},{\"id\":\"models/gemini-2.5-pro\"}]}"},
        {QStringLiteral("openai"),
         QStringLiteral("https://api.openai.com/v1"),
         QStringLiteral("gpt-4.1-mini"),
         QStringLiteral("sk-fake-openai-key"),
         "{\"data\":[{\"id\":\"gpt-4.1-mini\"},{\"id\":\"gpt-4.1\"}]}"},
        {QStringLiteral("openrouter"),
         QStringLiteral("https://openrouter.ai/api/v1"),
         QStringLiteral("google/gemini-2.5-flash"),
         QStringLiteral("sk-or-v1-fake-openrouter-key"),
         "{\"data\":[{\"id\":\"google/gemini-2.5-flash\"}]}"},
        {QStringLiteral("deepseek"),
         QStringLiteral("https://api.deepseek.com/v1"),
         QStringLiteral("deepseek-chat"),
         QStringLiteral("sk-fake-deepseek-key"),
         "{\"data\":[{\"id\":\"deepseek-chat\"}]}"},
        {QStringLiteral("custom"),
         QStringLiteral("https://llm.my-custom-gateway.example/v1/chat/completions"),
         QStringLiteral("my-custom-model"),
         QStringLiteral("sk-custom-secret-key"),
         "{\"data\":[{\"id\":\"my-custom-model\"}]}"},
    };

    for (const auto& c : cases) {
        std::vector<HttpRequest> seen;
        ScopedHttpTransport guard([&](const HttpRequest& req, const OnlineCancelCheck&) -> HttpResponse {
            seen.push_back(req);
            if (req.method == QStringLiteral("GET") && req.url.endsWith(QStringLiteral("/models"))) {
                return HttpResponse{200, c.modelsResp, {}, false, false};
            }
            if (req.method == QStringLiteral("POST") &&
                req.url.endsWith(QStringLiteral("/chat/completions"))) {
                return HttpResponse{
                    200,
                    "{\"choices\":[{\"message\":{\"content\":\"{\\\"provider\\\":\\\"" +
                        c.label.toUtf8() + "\\\"}\"}}]}",
                    {},
                    false,
                    false,
                };
            }
            return HttpResponse{404, "{}", {}, false, false};
        });

        const CloudProbeResult probe = probeCloudApi(c.baseUrl, c.apiKey);
        QVERIFY2(probe.ok, qPrintable(c.label + ": " + probe.message));
        QVERIFY2(!probe.models.isEmpty(), qPrintable(c.label));
        // Gemini "models/" prefix must be stripped cleanly.
        QCOMPARE(probe.models.front(), c.model);

        ChatSession session = ChatSession::open(
            AIEndpoint{QStringLiteral("cloud_api"), c.baseUrl, c.model, c.apiKey});
        const QString reply = session.send({
            {QStringLiteral("system"), QStringLiteral("Return JSON")},
            {QStringLiteral("user"), QStringLiteral("ping")},
        });
        const JsonObject parsed = extractAiJsonObject(reply);
        QCOMPARE(parsed.value(QStringLiteral("provider")).toString(), c.label);

        QCOMPARE(static_cast<int>(seen.size()), 2);
        QCOMPARE(seen[0].headers.value(QStringLiteral("Authorization")),
                 QStringLiteral("Bearer ") + c.apiKey);
        QCOMPARE(seen[1].headers.value(QStringLiteral("Authorization")),
                 QStringLiteral("Bearer ") + c.apiKey);
        QVERIFY(!seen[1].url.contains(QStringLiteral("/chat/completions/chat/completions")));
    }
}

void TestAiCloudG04::error_explanations_and_zero_secret_leak_in_diagnostics_log() {
    QTemporaryDir logDir;
    QVERIFY(logDir.isValid());
    const QString secretApiKey = QStringLiteral("sk-SUPER-SECRET-TOKEN-99887766");
    const QString customGateway = QStringLiteral("https://private-llm.example.org/v1");

    QString logPath;
    {
        mma::diag::Session diagSession(logDir.path(), QStringLiteral("1.8.0"), QStringLiteral("6.8.3"));
        logPath = diagSession.logPath();

        // 401/403 key rejected
        {
            ScopedHttpTransport guard([](const HttpRequest&, const OnlineCancelCheck&) {
                return HttpResponse{401, "{\"error\":\"bad key\"}", {}, false, false};
            });
            const CloudProbeResult p = probeCloudApi(customGateway, secretApiKey);
            QVERIFY(!p.ok);
            QVERIFY(p.message.contains(QStringLiteral("401")));
            QVERIFY(!p.message.contains(secretApiKey));

            bool threw = false;
            try {
                ChatSession s = ChatSession::open(
                    AIEndpoint{QStringLiteral("cloud_api"), customGateway, QStringLiteral("m1"), secretApiKey});
                (void)s.send({{QStringLiteral("user"), QStringLiteral("hi")}});
            } catch (const ModelError& exc) {
                threw = true;
                const QString msg = QString::fromUtf8(exc.what());
                QVERIFY(msg.contains(QStringLiteral("401")));
                QVERIFY(!msg.contains(secretApiKey));
                mma::diag::fault(QStringLiteral("Ошибка облачного ИИ"), exc, true);
            }
            QVERIFY(threw);
        }

        // 429 quota/rate limit
        {
            ScopedHttpTransport guard([](const HttpRequest&, const OnlineCancelCheck&) {
                return HttpResponse{429, "{}", {}, false, false};
            });
            const CloudProbeResult p = probeCloudApi(customGateway, secretApiKey);
            QVERIFY(!p.ok);
            QVERIFY(p.message.contains(QStringLiteral("429")));

            bool threw429 = false;
            try {
                (void)chatCloudOpenAi(customGateway, secretApiKey,
                                      {{QStringLiteral("user"), QStringLiteral("hi")}},
                                      QStringLiteral("m1"));
            } catch (const ModelError& exc) {
                threw429 = QString::fromUtf8(exc.what()).contains(QStringLiteral("429"));
            }
            QVERIFY(threw429);
        }

        // Network failure / VPN hint
        {
            ScopedHttpTransport guard([](const HttpRequest&, const OnlineCancelCheck&) {
                return HttpResponse{0, {}, QStringLiteral("Connection timed out"), true, false};
            });
            const CloudProbeResult p = probeCloudApi(customGateway, secretApiKey);
            QVERIFY(!p.ok);
            QVERIFY(p.message.contains(QStringLiteral("VPN")));

            bool threwNet = false;
            try {
                (void)chatCloudOpenAi(customGateway, secretApiKey,
                                      {{QStringLiteral("user"), QStringLiteral("hi")}},
                                      QStringLiteral("m1"));
            } catch (const ModelError& exc) {
                threwNet = QString::fromUtf8(exc.what()).contains(QStringLiteral("VPN"));
            }
            QVERIFY(threwNet);
        }

        // Invalid JSON response
        {
            ScopedHttpTransport guard([](const HttpRequest&, const OnlineCancelCheck&) {
                return HttpResponse{200, "not-json", {}, false, false};
            });
            bool threwJson = false;
            try {
                (void)chatCloudOpenAi(customGateway, secretApiKey,
                                      {{QStringLiteral("user"), QStringLiteral("hi")}},
                                      QStringLiteral("m1"));
            } catch (const ModelError& exc) {
                threwJson = QString::fromUtf8(exc.what()).contains(QStringLiteral("JSON"));
            }
            QVERIFY(threwJson);
        }
    }

    QFile logFile(logPath);
    QVERIFY(logFile.open(QIODevice::ReadOnly));
    const QString logText = QString::fromUtf8(logFile.readAll());
    QVERIFY2(!logText.contains(secretApiKey), "Secret API key leaked to diagnostics log!");
    QVERIFY2(!logText.contains(QStringLiteral("Bearer")), "Authorization Bearer leaked to diagnostics log!");
    QVERIFY2(!logText.contains(QStringLiteral("private-llm.example.org")),
             "Private URL leaked to diagnostics log!");
}

void TestAiCloudG04::unified_cloud_url_and_legacy_cloud_base_url_migration() {
    // 1) Legacy config containing ONLY cloud_base_url (and cloud_preset=gemini) must NOT
    //    silently substitute Gemini's server! It must request migration instead.
    JsonObject legacyCfg;
    legacyCfg.insert(QStringLiteral("cloud_preset"), QStringLiteral("gemini"));
    legacyCfg.insert(QStringLiteral("cloud_base_url"), QStringLiteral("https://proxy.my-company.example/v1"));
    legacyCfg.insert(QStringLiteral("cloud_api_key"), QStringLiteral("sk-my-key"));
    legacyCfg.insert(QStringLiteral("cloud_model"), QStringLiteral("custom-flash"));

    const CloudConfigResolution before = resolveCloudApiSettings(legacyCfg);
    QVERIFY(before.legacyBaseUrlFound);
    QVERIFY(before.requiresMigrationPrompt);
    QVERIFY(!before.hasExplicitCloudUrl);
    QCOMPARE(before.legacyBaseUrl, QStringLiteral("https://proxy.my-company.example/v1"));
    QVERIFY(before.effectiveUrl.isEmpty());
    QVERIFY(before.migrationHint.contains(QStringLiteral("cloud_base_url")));
    QVERIFY(before.migrationHint.contains(QStringLiteral("cloud_url")));

    // Attempting to build endpoint before migration must fail rather than silently sending key to Gemini!
    bool threwMigrationNeeded = false;
    try {
        (void)buildCloudEndpointFromSettings(legacyCfg);
    } catch (const ModelError& exc) {
        threwMigrationNeeded = QString::fromUtf8(exc.what()).contains(QStringLiteral("cloud_base_url"));
    }
    QVERIFY(threwMigrationNeeded);

    // 2) User accepts migration -> legacy cloud_base_url moves cleanly to unified cloud_url.
    QVERIFY(migrateLegacyCloudUrl(legacyCfg, true));
    QVERIFY(!legacyCfg.contains(QStringLiteral("cloud_base_url")));
    QCOMPARE(legacyCfg.value(QStringLiteral("cloud_url")).toString(),
             QStringLiteral("https://proxy.my-company.example/v1"));

    const CloudConfigResolution after = resolveCloudApiSettings(legacyCfg);
    QVERIFY(!after.requiresMigrationPrompt);
    QVERIFY(after.hasExplicitCloudUrl);
    QCOMPARE(after.effectiveUrl, QStringLiteral("https://proxy.my-company.example/v1"));

    const AIEndpoint ep = buildCloudEndpointFromSettings(legacyCfg);
    QCOMPARE(ep.mode, QStringLiteral("cloud_api"));
    QCOMPARE(ep.target, QStringLiteral("https://proxy.my-company.example/v1"));
    QCOMPARE(ep.modelName, QStringLiteral("custom-flash"));

    // 3) User declines migration -> legacy cloud_base_url removed, falls back to chosen preset URL.
    JsonObject declinedCfg;
    declinedCfg.insert(QStringLiteral("cloud_preset"), QStringLiteral("openai"));
    declinedCfg.insert(QStringLiteral("cloud_base_url"), QStringLiteral("https://old.example/v1"));
    declinedCfg.insert(QStringLiteral("cloud_api_key"), QStringLiteral("sk-openai"));
    QVERIFY(migrateLegacyCloudUrl(declinedCfg, false));
    const AIEndpoint epOpenAi = buildCloudEndpointFromSettings(declinedCfg);
    QCOMPARE(epOpenAi.target, QStringLiteral("https://api.openai.com/v1"));
    QCOMPARE(epOpenAi.modelName, QStringLiteral("gpt-4.1-mini"));

    // 4) Strict offline_only policy blocks cloud endpoint completely.
    legacyCfg.insert(QStringLiteral("access_mode"), QStringLiteral("offline_only"));
    bool threwOffline = false;
    try {
        (void)buildCloudEndpointFromSettings(legacyCfg, true);
    } catch (const ModelError& exc) {
        threwOffline = QString::fromUtf8(exc.what()).contains(QStringLiteral("Только офлайн"));
    }
    QVERIFY(threwOffline);

    // 5) Auto mode without explicit cloud_consent also blocks cloud when access policy is enforced.
    legacyCfg.insert(QStringLiteral("access_mode"), QStringLiteral("auto"));
    bool threwConsent = false;
    try {
        (void)buildCloudEndpointFromSettings(legacyCfg, true);
    } catch (const ModelError& exc) {
        threwConsent = QString::fromUtf8(exc.what()).contains(QStringLiteral("согласия"));
    }
    QVERIFY(threwConsent);

    // 6) Explicit cloud mode permits cloud endpoint cleanly.
    legacyCfg.insert(QStringLiteral("access_mode"), QStringLiteral("cloud"));
    const AIEndpoint allowedEp = buildCloudEndpointFromSettings(legacyCfg, true);
    QCOMPARE(allowedEp.target, QStringLiteral("https://proxy.my-company.example/v1"));
}

QTEST_MAIN(TestAiCloudG04)
#include "test_ai_cloud_g04.moc"
