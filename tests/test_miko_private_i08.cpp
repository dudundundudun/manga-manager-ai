#include "core/diagnostics.hpp"
#include "core/miko_client.hpp"
#include "core/miko_private.hpp"

#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma::core;

namespace {
const QString endpoint = QStringLiteral("/translate_folder_local");

JsonObject localHealth() {
    const JsonObject guarantee{{"lock_id", "locked-123"}, {"scope", "run"}, {"model", "local-a"},
                               {"model_ready", true}, {"outbound", false}, {"cloud_fallback", false},
                               {"includes_retries", true}, {"locked", true}};
    return {{"runtime", "rust"}, {"status", "ready"}, {"version", "8.0.0"},
            {"engines_ready", true}, {"folder_job", JsonObject{{"status", "idle"}}},
            {"translation_profile", "local"}, {"supported_target_langs", JsonArray{"en", "ru", "romaji"}},
            {"ocr_capabilities", JsonObject{}}, {"inpaint_backend", "local"}, {"local_only_v1", guarantee}};
}

struct MockStudio {
    JsonObject health = localHealth();
    JsonObject reply{{"status", "started"}, {"run_id", "r1"}, {"lock_id", "locked-123"},
                     {"local_only_locked", true}, {"model", "local-a"}};
    int status = 200;
    std::vector<LoopbackHttpRequest> requests;

    LoopbackHttpResponse handle(const LoopbackHttpRequest& req) {
        requests.push_back(req);
        if (req.path == "/health" && req.method == "GET") return {200, dumpJsonUtf8(health), false, {}};
        if (req.path == endpoint && req.method == "POST") return {status, dumpJsonUtf8(reply), false, {}};
        return {404, {}, false, {}};
    }

    void checkTraffic(int expectedPosts) const {
        int posts = 0;
        bool checked = false;
        for (const auto& req : requests) {
            QCOMPARE(req.host, QStringLiteral("127.0.0.1"));
            QCOMPARE(req.port, quint16(8000));
            if (req.method == "GET") {
                QCOMPARE(req.path, QStringLiteral("/health"));
                QVERIFY(req.body.isEmpty());
                checked = true;
            } else {
                QVERIFY(checked);
                QCOMPARE(req.method, QStringLiteral("POST"));
                QCOMPARE(req.path, endpoint);
                const auto payload = parseJson(req.body);
                QVERIFY(payload && payload->isObject());
                QCOMPARE(payload->asObject().value(u"lock_id").toString(), QStringLiteral("locked-123"));
                QCOMPARE(payload->asObject().value(u"model").toString(), QStringLiteral("local-a"));
                ++posts;
            }
        }
        QVERIFY(checked);
        QCOMPARE(posts, expectedPosts);
    }
};

template<typename Fn>
bool rejected(Fn&& operation) {
    try {
        operation();
    } catch (const mma::diag::AppError&) {
        return true;
    }
    return false;
}
}  // namespace

class MikoPrivateI08Test : public QObject {
    Q_OBJECT
    QTemporaryDir temp_;
    JsonObject payload_;

private slots:
    void initTestCase() {
        QVERIFY(temp_.isValid());
        payload_ = JsonObject{{"folder_path", temp_.path()}, {"model", "local-a"}};
    }

    void ordinaryEditorIsNotAConfirmationOfPrivacy() {
        MockStudio mock;
        ScopedLocalHttpTransport guard([&](const auto& req) { return mock.handle(req); });
        mock.health.remove(u"local_only_v1");
        const auto regular = probeMiko(8000);
        QCOMPARE(mikoUiUrl(regular), QStringLiteral("http://127.0.0.1:8000/ui"));
        QVERIFY(rejected([&] { requireMikoLock(regular); }));
        mock.health = localHealth();
        const auto server = probeMiko(8000);
        QVERIFY(rejected([&] { requireMikoLock(server, "other-model"); }));
        const auto guarantee = mock.health.value(u"local_only_v1").asObject();
        for (const auto& entry : guarantee.entries()) {
            auto incomplete = guarantee;
            incomplete.remove(entry.first);
            mock.health.insert("local_only_v1", incomplete);
            QVERIFY2(rejected([&] { requireMikoLock(probeMiko(8000)); }), qPrintable(entry.first));
        }
        mock.checkTraffic(0);
    }

    void profileModelAndLockMustRemainValidBeforeEveryPost() {
        MockStudio mock;
        ScopedLocalHttpTransport guard([&](const auto& req) { return mock.handle(req); });
        const auto server = probeMiko(8000);
        const auto lock = requireMikoLock(server, "local-a");
        QCOMPARE(lock.id, QStringLiteral("locked-123"));
        QCOMPARE(lock.profile, QStringLiteral("local"));
        QCOMPARE(lock.model, QStringLiteral("local-a"));
        const auto blocked = [&] {
            mock.requests.clear();
            QVERIFY(rejected([&] { privateMikoRequest(server, lock, endpoint, payload_); }));
            mock.checkTraffic(0);
        };
        mock.health.insert("translation_profile", "cloud");
        blocked();
        mock.health = localHealth();
        mock.health.insert("engines_ready", false);
        blocked();
        mock.health = localHealth();
        mock.health.remove(u"local_only_v1");
        blocked();
        const JsonObject changes{{"model", "local-b"}, {"lock_id", "locked-456"}, {"scope", "page"},
                                 {"locked", false}, {"model_ready", false}, {"outbound", true},
                                 {"cloud_fallback", true}, {"includes_retries", false}};
        for (const auto& [key, value] : changes.entries()) {
            mock.health = localHealth();
            auto guarantee = mock.health.value(u"local_only_v1").asObject();
            guarantee.insert(key, value);
            mock.health.insert("local_only_v1", guarantee);
            blocked();
        }
    }

    void acceptedOnceThenStopsOnModelErrorOrMissingConfirmation() {
        MockStudio mock;
        ScopedLocalHttpTransport guard([&](const auto& req) { return mock.handle(req); });
        const auto server = probeMiko(8000);
        const auto lock = requireMikoLock(server);
        mock.requests.clear();
        const auto reply = privateMikoRequest(server, lock, endpoint, payload_);
        QCOMPARE(reply.asObject().value(u"run_id").toString(), QStringLiteral("r1"));
        mock.checkTraffic(1);
        mock.requests.clear();
        mock.reply.insert("local_only_locked", false);
        QVERIFY(rejected([&] { privateMikoRequest(server, lock, endpoint, payload_); }));
        mock.checkTraffic(1);
        mock.requests.clear();
        mock.reply = JsonObject{{"error", "local model unavailable"}};
        mock.status = 500;
        QVERIFY(rejected([&] { privateMikoRequest(server, lock, endpoint, payload_); }));
        mock.checkTraffic(1);
    }
};

QTEST_GUILESS_MAIN(MikoPrivateI08Test)
#include "test_miko_private_i08.moc"
