#include "core/diagnostics.hpp"
#include "core/miko_client.hpp"
#include "core/miko_copy.hpp"
#include "core/miko_job.hpp"
#include "core/scanner.hpp"

#include <QDir>
#include <QImage>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma::core;

namespace {
const QString token = QStringLiteral("0123456789abcdef0123456789abcdef");

struct Editor {
    JsonObject health{{"runtime", "rust"}, {"status", "ready"}, {"version", "8.0.0"},
                      {"engines_ready", true}, {"folder_job", JsonObject{{"status", "idle"}}},
                      {"translation_profile", "default"}, {"supported_target_langs", JsonArray{"en", "ru", "romaji"}},
                      {"ocr_capabilities", JsonObject{}}, {"inpaint_backend", "local"}};
    JsonObject request, opened;
    QStringList operations;
    QString issuedToken = token;
    bool singleUse = true;
    bool wrongNonce = false;

    LoopbackHttpResponse handle(const LoopbackHttpRequest& req) {
        if (req.path == "/health" && req.method == "GET") return {200, dumpJsonUtf8(health), false, {}};
        operations.append(req.method + " " + req.path);
        if (req.path == "/open_job" && req.method == "POST") {
            const auto parsed = parseJson(req.body);
            if (!parsed || !parsed->isObject()) return {400, {}, false, {}};
            request = parsed->asObject();
            const auto nonce = wrongNonce ? QStringLiteral("different") : request.value(u"request_id").toString();
            const JsonObject reply{{"status", "created"}, {"token", issuedToken},
                                   {"request_id", nonce}, {"single_use", singleUse}};
            return {200, dumpJsonUtf8(reply), false, {}};
        }
        if (req.path == "/open_job/" + token && req.method == "GET")
            return {200, dumpJsonUtf8(opened), false, {}};
        return {404, {}, false, {}};
    }
};

}  // namespace

class MikoJobI06Test : public QObject {
    Q_OBJECT
    QTemporaryDir temp_;
    MikoCopy copy_;

private slots:
    void initTestCase() {
        QVERIFY(temp_.isValid());
        const auto root = normalizeWinPath(temp_.filePath(QStringLiteral("Library")));
        const auto workspace = normalizeWinPath(temp_.filePath(QStringLiteral("Копии 日本")));
        const auto folder = winJoinPath(root, QStringLiteral("Original_RU"));
        QVERIFY(QDir().mkpath(folder));
        QVERIFY(QDir().mkpath(workspace));
        QImage page(24, 32, QImage::Format_RGB32);
        page.fill(Qt::darkGreen);
        QVERIFY(page.save(winJoinPath(folder, "001.png")));
        const auto scan = scanLibrary({root});
        QCOMPARE(scan.items.size(), std::size_t{1});
        copy_ = prepareMikoCopy(scan.items.front(), workspace, {root});
    }

    void oldStudioOffersManualModeWithoutSendingTheFolder() {
        Editor editor;
        ScopedLocalHttpTransport transport([&](const auto& req) { return editor.handle(req); });
        const auto server = probeMiko(8000);
        const auto job = requestMikoOpening(server, copy_, "ru");
        QVERIFY(job.token.isEmpty());
        QCOMPARE(job.url, QStringLiteral("http://127.0.0.1:8000/ui"));
        QVERIFY(editor.operations.isEmpty());
    }

    void openingRequiresAnExactAcknowledgement() {
        Editor editor;
        editor.health.insert("open_job_v1", true);
        ScopedLocalHttpTransport transport([&](const auto& req) { return editor.handle(req); });
        const auto server = probeMiko(8000);
        const auto job = requestMikoOpening(server, copy_, "en");
        QCOMPARE(job.token, token);
        QCOMPARE(job.url, QStringLiteral("http://127.0.0.1:8000/ui#job=") + token);
        QVERIFY(!job.nonce.isEmpty());
        QCOMPARE(job.lang, QStringLiteral("en"));
        QCOMPARE(editor.operations, QStringList{"POST /open_job"});
        QCOMPARE(editor.request.value(u"folder_path").toString(), copy_.folder);
        QCOMPARE(editor.request.value(u"target_lang").toString(), job.lang);
        QCOMPARE(editor.request.value(u"revision").toString(), copy_.revision);
        QCOMPARE(editor.request.value(u"request_id").toString(), job.nonce);
        QVERIFY(!editor.request.contains(u"source"));
        const JsonObject valid{{"status", "opened"}, {"request_id", job.nonce}, {"source_dir", copy_.folder},
                               {"target_lang", job.lang}, {"revision", copy_.revision}};
        const JsonObject mismatches{{"status", "created"}, {"request_id", "other"}, {"source_dir", copy_.source},
                                    {"target_lang", "ru"}, {"revision", "old"}};
        for (const auto& [key, value] : mismatches.entries()) {
            editor.opened = valid;
            editor.opened.insert(key, value);
            bool accepted = false;
            try {
                accepted = confirmMikoOpening(server, job, copy_);
            } catch (const mma::diag::AppError&) {
                // A rejected acknowledgement must not be displayed as a successful opening.
            }
            QVERIFY2(!accepted, qPrintable(key));
        }
        editor.opened = valid;
        QVERIFY(confirmMikoOpening(server, job, copy_));
        for (const auto& operation : editor.operations.mid(1))
            QCOMPARE(operation, QStringLiteral("GET /open_job/") + token);
        const auto next = requestMikoOpening(server, copy_, "ru");
        QVERIFY(!next.nonce.isEmpty() && next.nonce != job.nonce);
    }

    void cannotUseAReusableOrUntrustedToken() {
        Editor editor;
        editor.health.insert("open_job_v1", true);
        ScopedLocalHttpTransport transport([&](const auto& req) { return editor.handle(req); });
        const auto server = probeMiko(8000);
        const auto rejected = [&] {
            try {
                const auto job = requestMikoOpening(server, copy_, "ru");
                return job.token.isEmpty() && job.url == mikoUiUrl(server);
            } catch (const mma::diag::AppError&) {
                return true;
            }
        };
        editor.singleUse = false;
        QVERIFY(rejected());
        editor.singleUse = true;
        editor.wrongNonce = true;
        QVERIFY(rejected());
        editor.wrongNonce = false;
        editor.issuedToken = QStringLiteral("../outside?folder=invalid");
        QVERIFY(rejected());
    }
};

QTEST_GUILESS_MAIN(MikoJobI06Test)
#include "test_miko_job_i06.moc"
