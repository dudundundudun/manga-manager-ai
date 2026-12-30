#include "core/ai_cluster.hpp"
#include "core/ai_models.hpp"
#include "core/authors.hpp"
#include "core/catalog.hpp"
#include "core/local_ai.hpp"
#include "core/order_verify.hpp"
#include "core/planner.hpp"
#include "core/research.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QTemporaryDir>
#include <QtTest>

#include <atomic>
#include <vector>

using namespace mma::core;

namespace {

void writeBytes(const QString& path, const QByteArray& data) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Truncate), qPrintable(path));
    QCOMPARE(f.write(data), qint64(data.size()));
    f.close();
}

void addFakeManga(const QString& rootDir, const QString& folderName, const QColor& color) {
    const QString dir = normalizeWinPath(rootDir + QLatin1Char('/') + folderName);
    QVERIFY(QDir().mkpath(dir));
    QImage img(16, 16, QImage::Format_RGB32);
    img.fill(color);
    QVERIFY(img.save(dir + QStringLiteral("/001.png"), "PNG"));
}

Catalog testCoastCatalog() {
    return Catalog::read(QStringLiteral("Coast"),
                         QStringLiteral("A (Mika) | Star"),
                         QStringLiteral("Publisher"),
                         QStringLiteral("3. Sky 2\n1. Sky\n2. Rain"));
}

}  // namespace

class TestAiResearchG06 : public QObject {
    Q_OBJECT

private slots:
    void order_chapters_unknown_dup_ids_caching_and_cancel();
    void cluster_author_works_unknown_dup_ids_caching_and_cancel();
    void conflict_resolution_and_external_prompt_roundtrip();
    void propose_relations_and_identify_authors_with_ai();
    void research_cache_is_model_specific_across_all_5_profiles();
    void research_cache_failure_and_anonymous_recheck();
    void research_bad_model_cancellation_and_plan_preserved();
    void research_structured_reply_and_context();
};

void TestAiResearchG06::order_chapters_unknown_dup_ids_caching_and_cancel() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString lib = normalizeWinPath(tmp.path() + QStringLiteral("/lib"));
    addFakeManga(lib, QStringLiteral("[Mika] Story Kouhen"), Qt::red);
    addFakeManga(lib, QStringLiteral("[Mika] Story Zenpen"), Qt::blue);
    addFakeManga(lib, QStringLiteral("[Mika] Story Omake"), Qt::green);

    const std::vector<Item> items = scanLibrary({lib}).items;
    QCOMPARE(static_cast<int>(items.size()), 3);

    Store store(normalizeWinPath(tmp.path() + QStringLiteral("/db.sqlite")));
    int calls = 0;
    ScopedChatSessionFactory chatGuard([&](const AIEndpoint&, const std::function<void()>& check) -> ChatFn {
        return [&, check](const std::vector<ChatMessage>&) -> QString {
            if (check) check();
            ++calls;
            // Include duplicate ID (3) and unknown ID (999) — both must be ignored cleanly,
            // and omitted ID (2) must be appended automatically!
            return QStringLiteral(
                "<think>sorting</think>\n```json\n"
                "{\"title\":\"Story\",\"order\":[3, 999, 1, 3],\"reason\":\"Zenpen, затем Kouhen, затем Omake\"}"
                "\n```");
        };
    });

    const AIEndpoint ep{QStringLiteral("server"), QStringLiteral("http://127.0.0.1:1234"),
                        QStringLiteral("qwen-27b")};
    const ProposedGroup res1 = orderChaptersWithAi(items, ep, &store);
    const ProposedGroup res2 = orderChaptersWithAi(items, ep, &store);  // SQLite cache hit!

    QCOMPARE(calls, 1);
    QCOMPARE(res1.title, QStringLiteral("Story"));
    QCOMPARE(static_cast<int>(res1.items.size()), 3);
    QCOMPARE(res1.items[0].uid, items[2].uid);
    QCOMPARE(res1.items[1].uid, items[0].uid);
    QCOMPARE(res1.items[2].uid, items[1].uid);
    QCOMPARE(res2.items[0].uid, res1.items[0].uid);
    QCOMPARE(res2.items[1].uid, res1.items[1].uid);
    QCOMPARE(res2.items[2].uid, res1.items[2].uid);

    // Cancellation on uncached model must throw CancelledError and not mutate store decisions.
    const AIEndpoint ep2{QStringLiteral("server"), QStringLiteral("http://127.0.0.1:1234"),
                         QStringLiteral("other-model")};
    bool threwCancel = false;
    try {
        (void)orderChaptersWithAi(items, ep2, &store, {},
                                  []() { throw mma::diag::CancelledError("cancel"); });
    } catch (const mma::diag::CancelledError&) {
        threwCancel = true;
    }
    QVERIFY(threwCancel);
    QVERIFY(store.decisions().isEmpty());
}

void TestAiResearchG06::cluster_author_works_unknown_dup_ids_caching_and_cancel() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString lib = normalizeWinPath(tmp.path() + QStringLiteral("/lib"));
    addFakeManga(lib, QStringLiteral("[Mika] Summer Trip"), Qt::red);
    addFakeManga(lib, QStringLiteral("[Mika] Summer Trip 2"), Qt::blue);
    addFakeManga(lib, QStringLiteral("[Mika] Winter Cafe"), Qt::green);

    const std::vector<Item> items = scanLibrary({lib}).items;
    QCOMPARE(static_cast<int>(items.size()), 3);

    Store store(normalizeWinPath(tmp.path() + QStringLiteral("/db.sqlite")));
    int calls = 0;
    ScopedChatSessionFactory chatGuard([&](const AIEndpoint&, const std::function<void()>&) -> ChatFn {
        return [&](const std::vector<ChatMessage>&) -> QString {
            ++calls;
            // Put smaller group first + duplicate ID 1 + unknown ID 42 to verify dedup & size sort.
            return QStringLiteral(
                "{\"groups\":["
                "{\"title\":\"Winter Cafe\",\"ids\":[3, 42],\"note\":\"Отдельная история\"},"
                "{\"title\":\"Summer Trip\",\"ids\":[1, 2, 1, 3],\"note\":\"Две части летней истории\"},"
                "{\"title\":\"Empty\",\"ids\":[999]}"
                "]}");
        };
    });

    const AIEndpoint ep{QStringLiteral("server"), QStringLiteral("http://127.0.0.1:1234"),
                        QStringLiteral("qwen-27b")};
    const auto g1 = clusterAuthorWorksWithAi(items, ep, &store);
    const auto g2 = clusterAuthorWorksWithAi(items, ep, &store);
    QCOMPARE(calls, 1);
    QCOMPARE(static_cast<int>(g1.size()), 2);
    QCOMPARE(g1[0].title, QStringLiteral("Summer Trip"));
    QCOMPARE(static_cast<int>(g1[0].items.size()), 2);
    QCOMPARE(g1[1].title, QStringLiteral("Winter Cafe"));
    QCOMPARE(static_cast<int>(g1[1].items.size()), 1);
    QCOMPARE(g2.size(), g1.size());
}

void TestAiResearchG06::conflict_resolution_and_external_prompt_roundtrip() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString lib = normalizeWinPath(tmp.path() + QStringLiteral("/lib"));
    addFakeManga(lib, QStringLiteral("(C86) [Mika] Story Part 2"), Qt::red);
    addFakeManga(lib, QStringLiteral("(COMITIA108) [Mika] Story Part 1"), Qt::blue);

    const std::vector<Item> items = scanLibrary({lib}).items;
    QCOMPARE(static_cast<int>(items.size()), 2);
    const Item* p1 = nullptr;
    const Item* p2 = nullptr;
    for (const Item& it : items) {
        if (winFileName(it.path).contains(QStringLiteral("Part 1"))) p1 = &it;
        if (winFileName(it.path).contains(QStringLiteral("Part 2"))) p2 = &it;
    }
    QVERIFY(p1 && p2);

    Store store(normalizeWinPath(tmp.path() + QStringLiteral("/db.sqlite")));
    int calls = 0;
    ScopedChatSessionFactory chatGuard([&](const AIEndpoint& ep, const std::function<void()>&) -> ChatFn {
        return [&, ep](const std::vector<ChatMessage>&) -> QString {
            ++calls;
            return QStringLiteral(
                "{\"summary\":\"Официально COMITIA108 вышел раньше C86.\","
                "\"warnings\":[\"На E-Hentai даты загрузки перепутаны.\"],"
                "\"groups\":[{\"title\":\"Story\",\"ids\":[\"%1\",\"%2\",\"%1\",\"unknown-uid\"],"
                "\"note\":\"COMITIA108 -> C86\"}]}")
                .arg(p1->uid, p2->uid);
        };
    });

    const AIEndpoint ep{QStringLiteral("cloud_api"), QStringLiteral("https://api.openai.com/v1"),
                        QStringLiteral("gpt-4.1-mini"), QStringLiteral("sk-test")};
    const AIOrderResolution res1 = resolveOrderWithAi(items, nullptr, ep, &store);
    const AIOrderResolution res2 = resolveOrderWithAi(items, nullptr, ep, &store);  // cached!
    QCOMPARE(calls, 1);
    QCOMPARE(static_cast<int>(res1.groups.size()), 1);
    QCOMPARE(static_cast<int>(res1.groups[0].items.size()), 2);
    QCOMPARE(res1.groups[0].items[0].uid, p1->uid);
    QCOMPARE(res1.groups[0].items[1].uid, p2->uid);
    QCOMPARE(res1.warnings.size(), 1);
    QCOMPARE(res2.groups[0].items[0].uid, p1->uid);

    // Copy/paste external AI prompt + reply parser roundtrip
    const OrderAuditPromptResult ext = buildOrderAuditExternalPrompt(items, nullptr, QStringLiteral("Mika"));
    QVERIFY(ext.prompt.contains(QStringLiteral("propose_builder_order")));
    const AIOrderResolution parsed = parseOrderAuditReply(
        QStringLiteral("{\"summary\":\"OK\",\"warnings\":[\"Внимание\"],"
                       "\"groups\":[{\"title\":\"Story\",\"ids\":[\"W2\",\"W1\",\"W99\"]}]}"),
        items, ext.shortMap);
    QCOMPARE(static_cast<int>(parsed.groups.size()), 1);
    QCOMPARE(static_cast<int>(parsed.groups[0].items.size()), 2);
    QCOMPARE(parsed.groups[0].items[0].uid, items[1].uid);
    QCOMPARE(parsed.groups[0].items[1].uid, items[0].uid);
}

void TestAiResearchG06::propose_relations_and_identify_authors_with_ai() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString lib = normalizeWinPath(tmp.path() + QStringLiteral("/lib"));
    addFakeManga(lib, QStringLiteral("(COMITIA108) [Mika] Story Part 1"), Qt::blue);
    addFakeManga(lib, QStringLiteral("(C86) [Mika] Story Part 2"), Qt::red);
    addFakeManga(lib, QStringLiteral("Unknown Bonus Omake"), Qt::green);

    const std::vector<Item> items = scanLibrary({lib}).items;
    QCOMPARE(static_cast<int>(items.size()), 3);

    Store store(normalizeWinPath(tmp.path() + QStringLiteral("/db.sqlite")));
    int relCalls = 0;
    ScopedChatSessionFactory chatGuard([&](const AIEndpoint&, const std::function<void()>&) -> ChatFn {
        return [&](const std::vector<ChatMessage>& msgs) -> QString {
            const QString sys = msgs.empty() ? QString{} : msgs.front().content;
            if (sys.contains(QStringLiteral("relation graph"))) {
                ++relCalls;
                const auto userObj = parseJson(msgs.back().content)->asObject();
                QMap<QString, QString> byFolder;
                for (const JsonValue& wv : userObj.value(QStringLiteral("works")).asArray()) {
                    const JsonObject& wo = wv.asObject();
                    byFolder.insert(wo.value(QStringLiteral("folder")).toString(),
                                    wo.value(QStringLiteral("id")).toString());
                }
                const QString w1 = byFolder.value(QStringLiteral("(COMITIA108) [Mika] Story Part 1"));
                const QString w2 = byFolder.value(QStringLiteral("(C86) [Mika] Story Part 2"));
                const QString wb = byFolder.value(QStringLiteral("Unknown Bonus Omake"));
                // Also inject a forbidden sequel back-edge (w2 -> w1) and unknown W99 to verify filtering!
                return QStringLiteral(
                    "{\"series_title\":\"Mika Story\",\"summary\":\"Связи построены\","
                    "\"author_updates\":{\"%1\":\"Mika\"},"
                    "\"edges\":["
                    "{\"from\":\"%2\",\"to\":\"%3\",\"kind\":\"sequel\"},"
                    "{\"from\":\"%3\",\"to\":\"%2\",\"kind\":\"sequel\"},"
                    "{\"from\":\"%3\",\"to\":\"%1\",\"kind\":\"extra\"},"
                    "{\"from\":\"W99\",\"to\":\"%1\",\"kind\":\"related\"}"
                    "]}")
                    .arg(wb, w1, w2);
            }
            return QStringLiteral(
                "{\"items\":[{\"id\":3,\"author\":\"Mika\",\"confidence\":\"high\","
                "\"source_url\":\"https://e-hentai.org/g/1/abc/\",\"reason\":\"Найдено на E-Hentai\"},"
                "{\"id\":1,\"author\":\"\",\"confidence\":\"low\",\"source_url\":\"javascript:alert(1)\"}]}"
            );
        };
    });

    const AIEndpoint ep{QStringLiteral("unsloth_studio"), QStringLiteral("http://127.0.0.1:8888"),
                        QStringLiteral("qwen-27b")};
    const ExternalProposal prop1 = proposeRelationsWithAi(items, {}, ep, QStringLiteral("Mika"), &store);
    const ExternalProposal prop2 = proposeRelationsWithAi(items, {}, ep, QStringLiteral("Mika"), &store);
    QCOMPARE(relCalls, 1);  // 2nd call hit SQLite cache!
    QCOMPARE(prop1.source, QStringLiteral("Unsloth Studio"));
    QCOMPARE(static_cast<int>(prop1.edges.size()), 2);  // cycle & W99 filtered out!
    QCOMPARE(static_cast<int>(prop2.edges.size()), 2);
    QCOMPARE(prop1.authorUpdates.size(), 1);

    // identifyAuthorsWithAi snaps to existing library author spelling & drops unsafe source_url
    const QMap<QString, QString> authorMap = buildAuthorDisplayMap(items);
    const auto identified = identifyAuthorsWithAi(items, authorMap, ep, &store);
    QCOMPARE(static_cast<int>(identified.size()), 3);
    QVERIFY(identified[0].sourceUrl.isEmpty());  // javascript: stripped!
    QCOMPARE(identified[2].author, QStringLiteral("Mika"));
    QVERIFY(identified[2].matchedLibrary);
    QCOMPARE(identified[2].confidence, QStringLiteral("high"));
    QCOMPARE(identified[2].sourceUrl, QStringLiteral("https://e-hentai.org/g/1/abc/"));
}

void TestAiResearchG06::research_cache_is_model_specific_across_all_5_profiles() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString home = normalizeWinPath(tmp.path() + QStringLiteral("/home"));
    const QString lib = normalizeWinPath(tmp.path() + QStringLiteral("/lib"));
    ScopedModelHomeOverride homeGuard(home);

    const std::vector<std::pair<QString, QByteArray>> modelFixtures = {
        {QStringLiteral(".lmstudio/models/Qwen-27B-Q4.gguf"), "GGUF qwen35 27b"},
        {QStringLiteral(".lmstudio/models/Qwen4/Qwen4-35B-A3B-Heretic-v3-UD-Q4_K_XL-00001-of-00002.gguf"),
         "GGUF qwen4exp 35b"},
        {QStringLiteral(".lmstudio/models/Qwen4/Qwen4-35B-A3B-Heretic-v3-UD-Q4_K_XL-00002-of-00002.gguf"),
         "GGUF split"},
        {QStringLiteral(".cache/huggingface/hub/models--test/snapshots/rev/Gemma4-26B.gguf"),
         "GGUF gemma4 26b"},
        {QStringLiteral(".ollama/models/.studio_links/rev/qwen2.5-7b.gguf"), "GGUF qwen2.5 7b"},
        {QStringLiteral(".unsloth/llama.cpp/build/bin/Release/llama-server.exe"), "placeholder"},
    };
    for (const auto& [rel, data] : modelFixtures) {
        writeBytes(home + QLatin1Char('/') + rel, data);
    }
    const QMap<QString, QString> paths = discoverModelPaths();
    QCOMPARE(paths.size(), 5);

    addFakeManga(lib, QStringLiteral("[A] Sora"), Qt::red);
    const std::vector<Item> items = scanLibrary({lib}).items;
    const Catalog c = Catalog::read(QStringLiteral("Test"), QStringLiteral("A"), {},
                                    QStringLiteral("1. Sky\n2. Rain"));
    Store store(normalizeWinPath(tmp.path() + QStringLiteral("/db.sqlite")));

    int sessionOpens = 0;
    ScopedLocalSessionFactory sessionGuard(
        [&](const LocalModel&, const std::function<void()>&) -> LocalPredictFn {
            ++sessionOpens;
            return [](const JsonValue& options, const QString&, bool) -> QString {
                for (const auto& [k, v] : options.asObject().entries()) {
                    if (v.toString() == QStringLiteral("Sky")) {
                        return k;
                    }
                }
                return QStringLiteral("NONE");
            };
        });

    ResearchResult lastReport;
    for (const QString& key : {QStringLiteral("qwen27"), QStringLiteral("qwen7"),
                               QStringLiteral("ollama7"), QStringLiteral("gemma26"),
                               QStringLiteral("qwen35"), QStringLiteral("qwen27")}) {
        const LocalModel m{key, paths.value(key)};
        lastReport = investigateWithModel(items, c, m, &store);
        QCOMPARE(static_cast<int>(lastReport.rows[0].size()), 1);
        QCOMPARE(lastReport.rows[0][0].reason, m.name());
        QCOMPARE(lastReport.engine, m.profile().engine());
    }
    QCOMPARE(sessionOpens, 5);
    QCOMPARE(lastReport.requests, 0);
    QCOMPARE(lastReport.cached, 1);
}

void TestAiResearchG06::research_cache_failure_and_anonymous_recheck() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString lib = normalizeWinPath(tmp.path() + QStringLiteral("/lib"));
    addFakeManga(lib, QStringLiteral("Ame"), Qt::yellow);
    addFakeManga(lib, QStringLiteral("[A] Sora"), Qt::magenta);
    addFakeManga(lib, QStringLiteral("Snow"), Qt::darkMagenta);
    const std::vector<Item> items = scanLibrary({lib}).items;

    Store store(normalizeWinPath(tmp.path() + QStringLiteral("/db.sqlite")));
    const Catalog c = testCoastCatalog();
    const LocalModel model = resolveLocalModel(QStringLiteral("gguf"));

    QString activeFp = QStringLiteral("model-1");
    ScopedModelFingerprintOverride fpGuard([&](const LocalModel&) -> JsonValue {
        return JsonValue(activeFp);
    });

    int calls = 0;
    {
        ScopedLocalSessionFactory sessionGuard(
            [&](const LocalModel&, const std::function<void()>&) -> LocalPredictFn {
                return [&](const JsonValue& options, const QString& title, bool verify) -> QString {
                    ++calls;
                    if (verify) {
                        return title == QStringLiteral("Ame") ? QStringLiteral("YES") : QStringLiteral("NO");
                    }
                    const QString wanted =
                        (title == QStringLiteral("Sora")) ? QStringLiteral("Sky") : QStringLiteral("Rain");
                    for (const auto& [k, v] : options.asObject().entries()) {
                        if (v.toString() == wanted) {
                            return k;
                        }
                    }
                    return QStringLiteral("NONE");
                };
            });

        const ResearchResult r = investigateWithModel(items, c, model, &store);
        QCOMPARE(r.found(), 2);
        QCOMPARE(r.rejected, 1);
        QCOMPARE(calls, 5);
        QCOMPARE(r.rows[1][0].title, QStringLiteral("Ame"));
    }

    // Now model fails offline: cached run still succeeds (requests=0, cached=5),
    // and switching fingerprint falls back cleanly to exact matches only!
    {
        ScopedLocalSessionFactory offlineGuard(
            [](const LocalModel&, const std::function<void()>&) -> LocalPredictFn {
                throw ModelError(QStringLiteral("offline"));
            });

        const ResearchResult rCached = investigateWithModel(items, c, model, &store);
        QCOMPARE(rCached.found(), 2);
        QCOMPARE(rCached.requests, 0);
        QCOMPARE(rCached.cached, 5);
        QVERIFY(rCached.failure.isEmpty());

        activeFp = QStringLiteral("model-2");
        addFakeManga(lib, QStringLiteral("[A] Sky"), Qt::black);
        const std::vector<Item> items2 = scanLibrary({lib}).items;
        const ResearchResult rFail = investigateWithModel(items2, c, model, &store);
        QCOMPARE(rFail.found(), 1);
        QCOMPARE(rFail.failure, QStringLiteral("offline"));
        QCOMPARE(rFail.unmatched, 0);
    }
}

void TestAiResearchG06::research_bad_model_cancellation_and_plan_preserved() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString lib = normalizeWinPath(tmp.path() + QStringLiteral("/lib"));
    addFakeManga(lib, QStringLiteral("[A] Sora"), Qt::magenta);
    addFakeManga(lib, QStringLiteral("[Star] Rain"), Qt::blue);
    const std::vector<Item> items = scanLibrary({lib}).items;

    Store store(normalizeWinPath(tmp.path() + QStringLiteral("/db.sqlite")));
    // Pre-populate an existing user plan decision to prove a model failure NEVER mutates it!
    store.decide(QStringLiteral("order"), QStringLiteral("existing-series"),
                 JsonValue(toJsonArray({items[0].uid, items[1].uid})));
    const auto decisionsBefore = store.decisions();

    const Catalog c = testCoastCatalog();
    const ResearchResult r = investigateWithModel(
        items, c, resolveLocalModel(QStringLiteral("nonexistent")), &store);
    QCOMPARE(r.found(), 1);
    QVERIFY(!r.failure.isEmpty());
    QCOMPARE(store.decisions(), decisionsBefore);

    // Cancellation propagates cleanly and leaves store untouched.
    bool threwCancel = false;
    try {
        (void)investigateWithModel(
            items, c, std::nullopt, &store, {},
            []() { throw mma::diag::CancelledError("halt"); });
    } catch (const mma::diag::CancelledError&) {
        threwCancel = true;
    }
    QVERIFY(threwCancel);
    QCOMPARE(store.decisions(), decisionsBefore);

    // Exact series & number match does NOT even trigger model error when all items match directly.
    QTemporaryDir tmp2;
    QVERIFY(tmp2.isValid());
    const QString lib2 = normalizeWinPath(tmp2.path() + QStringLiteral("/lib"));
    addFakeManga(lib2, QStringLiteral("[A] Coast Ch 1"), Qt::red);
    addFakeManga(lib2, QStringLiteral("[A] Coast Ch 3"), Qt::yellow);
    addFakeManga(lib2, QStringLiteral("[A] Coast Ch 8"), Qt::blue);
    Catalog chCat = testCoastCatalog();
    chCat.unit = QStringLiteral("Глава");
    const ResearchResult rExact = investigateWithModel(
        scanLibrary({lib2}).items, chCat, resolveLocalModel(QStringLiteral("bad.gguf")), &store);
    QCOMPARE(static_cast<int>(rExact.rows[0].size()), 1);
    QCOMPARE(static_cast<int>(rExact.rows[1].size()), 0);
    QCOMPARE(static_cast<int>(rExact.rows[2].size()), 1);
    QCOMPARE(rExact.unanswered, 1);
    QVERIFY(rExact.failure.isEmpty());
    QCOMPARE(rExact.requests, 0);
}

void TestAiResearchG06::research_structured_reply_and_context() {
    QVERIFY(!safeResearchTitle(QStringLiteral("C:\\private\\book")));
    QVERIFY(!safeResearchTitle(QStringLiteral("https://example.org/")));

    Catalog big = testCoastCatalog();
    big.titles.clear();
    for (int i = 0; i < 77; ++i) {
        big.titles.append(QString(80, QChar(0x6708)) + QString::number(i));
    }
    QList<int> covered;
    for (const auto& pack : catalogBatches(big)) {
        for (auto it = pack.constBegin(); it != pack.constEnd(); ++it) {
            covered.append(it.value());
        }
    }
    std::sort(covered.begin(), covered.end());
    QCOMPARE(covered.size(), 77);
    QCOMPARE(covered.front(), 1);
    QCOMPARE(covered.back(), 77);

    // classifyTitle rejects malformed/unknown/extra-key/non-string JSON replies
    JsonObject catOpt;
    catOpt.insert(QStringLiteral("A"), QStringLiteral("Sky"));

    for (const QByteArray& badContent : {
             QByteArrayLiteral("{}"),
             QByteArrayLiteral("{\"id\":\"NO\"}"),
             QByteArrayLiteral("{\"id\":\"A\",\"path\":\"B\"}"),
             QByteArrayLiteral("not JSON"),
             QByteArrayLiteral("[]"),
             QByteArrayLiteral("{\"id\":true}"),
         }) {
        ScopedLocalHttpTransport guard([&](const LoopbackHttpRequest&) {
            JsonObject msg;
            msg.insert(QStringLiteral("content"), QString::fromUtf8(badContent));
            JsonObject resp;
            resp.insert(QStringLiteral("done"), true);
            resp.insert(QStringLiteral("message"), std::move(msg));
            return LoopbackHttpResponse{200, dumpJsonUtf8(JsonValue(resp)), false, {}};
        });
        bool threw = false;
        try {
            (void)classifyTitle(1000, JsonValue(catOpt), QStringLiteral("Sora"));
        } catch (const ModelError&) {
            threw = true;
        }
        QVERIFY2(threw, badContent.constData());
    }

    // Valid reply returns "A" and request body contains exact catalog+query without "tools".
    QByteArray capturedBody;
    {
        ScopedLocalHttpTransport guard([&](const LoopbackHttpRequest& req) {
            capturedBody = req.body;
            return LoopbackHttpResponse{
                200,
                "{\"done\":true,\"message\":{\"content\":\"{\\\"id\\\":\\\"A\\\"}\"}}",
                false,
                {},
            };
        });
        QCOMPARE(classifyTitle(1000, JsonValue(catOpt), QStringLiteral("Sora")), QStringLiteral("A"));
    }
    const auto reqJson = parseJson(capturedBody)->asObject();
    QVERIFY(!reqJson.contains(QStringLiteral("tools")));
    const auto msgs = reqJson.value(QStringLiteral("messages")).asArray();
    QCOMPARE(static_cast<int>(msgs.size()), 2);
    const auto userPayload = parseJson(msgs[1].asObject().value(QStringLiteral("content")).toString())->asObject();
    QCOMPARE(userPayload.value(QStringLiteral("query")).toString(), QStringLiteral("Sora"));
    QCOMPARE(userPayload.value(QStringLiteral("catalog")).asObject().value(QStringLiteral("A")).toString(),
             QStringLiteral("Sky"));
}

QTEST_MAIN(TestAiResearchG06)
#include "test_ai_research_g06.moc"
