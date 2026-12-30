#include "core/ai_models.hpp"
#include "core/local_ai.hpp"
#include "core/win_paths.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>

#include <atomic>
#include <memory>
#include <vector>

using namespace mma::core;

namespace {

void writeBytes(const QString& path, const QByteArray& data) {
    const QFileInfo fi(path);
    QDir().mkpath(fi.absolutePath());
    QFile f(path);
    QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Truncate), qPrintable(path));
    QCOMPARE(f.write(data), qint64(data.size()));
    f.close();
}

struct FakeProcessState {
    ProcessLaunchSpec spec;
    std::atomic<bool> running{true};
    std::atomic<int> exitCodeVal{0};
    std::atomic<int> terminateCalls{0};
    std::atomic<int> killCalls{0};
    bool ignoreTerminate = false;
    bool exitImmediately = false;
    QString keyFileContentAtLaunch;
    QString modelfileContentAtLaunch;
};

class FakeLocalProcess final : public ILocalProcess {
public:
    explicit FakeLocalProcess(std::shared_ptr<FakeProcessState> st) : st_(std::move(st)) {
        if (st_->exitImmediately) {
            st_->running.store(false);
        }
    }

    bool isRunning() const override { return st_->running.load(); }
    int exitCode() const override { return st_->exitCodeVal.load(); }

    void terminate() override {
        st_->terminateCalls.fetch_add(1);
        if (!st_->ignoreTerminate) {
            st_->running.store(false);
        }
    }

    bool waitForFinished(int /*msecs*/) override { return !st_->running.load(); }

    void kill() override {
        st_->killCalls.fetch_add(1);
        st_->running.store(false);
    }

private:
    std::shared_ptr<FakeProcessState> st_;
};

/// Minimal in-process loopback HTTP/1.1 test server running on its own QThread.
class MiniLoopbackServer : public QThread {
public:
    using Responder = std::function<QByteArray(const QByteArray& rawRequest)>;

    explicit MiniLoopbackServer(Responder fn) : responder_(std::move(fn)) {}
    ~MiniLoopbackServer() override { stopServer(); }

    bool startListening() {
        start();
        QElapsedTimer t;
        t.start();
        while (port_.load() == 0 && !failed_.load() && t.elapsed() < 3000) {
            QThread::msleep(5);
        }
        return port_.load() != 0;
    }

    quint16 port() const { return port_.load(); }

    void stopServer() {
        stop_.store(true);
        if (isRunning()) {
            wait(3000);
        }
    }

protected:
    void run() override {
        QTcpServer srv;
        if (!srv.listen(QHostAddress::LocalHost, 0)) {
            failed_.store(true);
            return;
        }
        port_.store(srv.serverPort());
        while (!stop_.load()) {
            if (!srv.waitForNewConnection(30)) {
                continue;
            }
            while (QTcpSocket* client = srv.nextPendingConnection()) {
                QByteArray reqData;
                QElapsedTimer readTimer;
                readTimer.start();
                while (readTimer.elapsed() < 1500) {
                    if (client->bytesAvailable() > 0 || client->waitForReadyRead(30)) {
                        reqData.append(client->readAll());
                        const qsizetype hdrEnd = reqData.indexOf("\r\n\r\n");
                        if (hdrEnd >= 0) {
                            const QByteArray hdrs = reqData.left(hdrEnd).toLower();
                            qint64 cl = 0;
                            for (const QByteArray& line : hdrs.split('\n')) {
                                if (line.startsWith("content-length:")) {
                                    cl = line.mid(15).trimmed().toLongLong();
                                }
                            }
                            if (reqData.size() >= hdrEnd + 4 + cl) {
                                break;
                            }
                        }
                    } else if (client->state() == QAbstractSocket::UnconnectedState) {
                        break;
                    }
                }
                const QByteArray reply = responder_(reqData);
                client->write(reply);
                client->flush();
                client->waitForBytesWritten(1000);
                client->disconnectFromHost();
                delete client;
            }
        }
        srv.close();
    }

private:
    Responder responder_;
    std::atomic<quint16> port_{0};
    std::atomic<bool> failed_{false};
    std::atomic<bool> stop_{false};
};

}  // namespace

class TestLocalAiG02 : public QObject {
    Q_OBJECT

private slots:
    void server_loopback_args_gpu_env_and_cleanup();
    void cancel_startup_and_timeout_terminate_private_server();
    void split_session_uses_first_file();
    void ollama_session_isolated_env_modelfile_and_cleanup();
    void real_loopback_http_and_child_only_termination();
};

void TestLocalAiG02::server_loopback_args_gpu_env_and_cleanup() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString home = normalizeWinPath(tmp.path());
    ScopedModelHomeOverride homeGuard(home);

    const QString qwenPath = normalizeWinPath(home + QStringLiteral("/.lmstudio/models/Qwen-27B-Q4.gguf"));
    const QString exePath = serverExe();
    const QString torchLib = normalizeWinPath(
        home + QStringLiteral("/.unsloth/studio/unsloth_studio/Lib/site-packages/torch/lib"));
    writeBytes(qwenPath, "GGUF qwen 27b");
    writeBytes(exePath, "fake llama-server");
    QVERIFY(QDir().mkpath(torchLib));

    std::vector<std::shared_ptr<FakeProcessState>> spawned;
    ScopedLocalProcessFactory procGuard([&](const ProcessLaunchSpec& spec) {
        auto st = std::make_shared<FakeProcessState>();
        st->spec = spec;
        const int keyIdx = spec.args.indexOf(QStringLiteral("--api-key-file"));
        if (keyIdx >= 0 && keyIdx + 1 < spec.args.size()) {
            QFile kf(spec.args[keyIdx + 1]);
            if (kf.open(QIODevice::ReadOnly)) {
                st->keyFileContentAtLaunch = QString::fromLatin1(kf.readAll()).trimmed();
            }
        }
        spawned.push_back(st);
        return std::make_unique<FakeLocalProcess>(st);
    });

    std::vector<LoopbackHttpRequest> httpRequests;
    ScopedLocalHttpTransport httpGuard([&](const LoopbackHttpRequest& req) {
        httpRequests.push_back(req);
        if (req.path == QStringLiteral("/health")) {
            return LoopbackHttpResponse{200, QByteArrayLiteral("{\"status\":\"ok\"}"), false, {}};
        }
        if (req.path == QStringLiteral("/v1/chat/completions")) {
            return LoopbackHttpResponse{
                200,
                QByteArrayLiteral(
                    "{\"choices\":[{\"message\":{\"content\":\"{\\\"id\\\":\\\"B\\\"}\"},\"finish_reason\":\"stop\"}]}"),
                false,
                {},
            };
        }
        return LoopbackHttpResponse{404, {}, false, {}};
    });

    const LocalModel model{QStringLiteral("qwen27"), qwenPath};
    QString keyfilePath;
    {
        LocalAiSession session = LocalAiSession::open(model);
        QCOMPARE(static_cast<int>(spawned.size()), 1);
        const auto& st = spawned.front();
        QVERIFY(winPathsEqual(st->spec.program, exePath));
        QVERIFY(st->spec.noWindow);
        QVERIFY(st->spec.args.contains(QStringLiteral("--offline")));
        QVERIFY(st->spec.args.contains(QStringLiteral("--no-webui")));
        QVERIFY(st->spec.args.contains(QStringLiteral("--log-disable")));
        const int hostIdx = st->spec.args.indexOf(QStringLiteral("--host"));
        QVERIFY(hostIdx >= 0);
        QCOMPARE(st->spec.args[hostIdx + 1], QStringLiteral("127.0.0.1"));
        const int keyIdx = st->spec.args.indexOf(QStringLiteral("--api-key-file"));
        QVERIFY(keyIdx >= 0);
        keyfilePath = st->spec.args[keyIdx + 1];
        QVERIFY(QFileInfo(keyfilePath).isFile());
        QVERIFY(st->keyFileContentAtLaunch.size() == 64);

        // GPU/CUDA torch/lib must be prepended in child PATH without altering global process env.
        QVERIFY(st->spec.env.value(QStringLiteral("PATH")).startsWith(torchLib + QLatin1Char(';')));
        QVERIFY(!qEnvironmentVariable("PATH").startsWith(torchLib + QLatin1Char(';')));

        JsonObject catalog;
        catalog.insert(QStringLiteral("A"), QStringLiteral("Sun"));
        catalog.insert(QStringLiteral("B"), QStringLiteral("Snow"));
        const QString answer = session.predict(JsonValue(catalog), QStringLiteral("Yuki"));
        QCOMPARE(answer, QStringLiteral("B"));

        QCOMPARE(static_cast<int>(httpRequests.size()), 2);
        const auto& chatReq = httpRequests[1];
        QCOMPARE(chatReq.host, QStringLiteral("127.0.0.1"));
        QCOMPARE(chatReq.path, QStringLiteral("/v1/chat/completions"));
        QCOMPARE(chatReq.headers.value(QStringLiteral("Authorization")),
                 QStringLiteral("Bearer ") + st->keyFileContentAtLaunch);
        // Never leak local GGUF path inside model request JSON!
        QVERIFY(!QString::fromUtf8(chatReq.body).contains(qwenPath));
    }

    // After leaving scope: keyfile is removed and child process terminated exactly once.
    QVERIFY(!QFileInfo::exists(keyfilePath));
    QCOMPARE(spawned.front()->terminateCalls.load(), 1);
    QVERIFY(!spawned.front()->running.load());
}

void TestLocalAiG02::cancel_startup_and_timeout_terminate_private_server() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString home = normalizeWinPath(tmp.path());
    ScopedModelHomeOverride homeGuard(home);

    const QString qwen7Path = normalizeWinPath(home + QStringLiteral("/.lmstudio/models/qwen2.5-7b.gguf"));
    writeBytes(qwen7Path, "GGUF qwen2.5 7b");
    writeBytes(serverExe(), "fake llama-server");

    std::vector<std::shared_ptr<FakeProcessState>> spawned;
    ScopedLocalProcessFactory procGuard([&](const ProcessLaunchSpec& spec) {
        auto st = std::make_shared<FakeProcessState>();
        st->spec = spec;
        spawned.push_back(st);
        return std::make_unique<FakeLocalProcess>(st);
    });

    // 1) Cancellation during startup terminates private child server cleanly.
    bool threwCancel = false;
    try {
        LocalSessionOptions opts;
        opts.startupTimeoutMs = 5000;
        (void)LocalAiSession::openUnsloth(
            qwen7Path, 12345, []() { throw mma::diag::CancelledError("cancel test"); }, opts);
    } catch (const mma::diag::CancelledError&) {
        threwCancel = true;
    }
    QVERIFY(threwCancel);
    QCOMPARE(static_cast<int>(spawned.size()), 1);
    QCOMPARE(spawned[0]->terminateCalls.load(), 1);
    const int kIdx0 = spawned[0]->spec.args.indexOf(QStringLiteral("--api-key-file"));
    QVERIFY(!QFileInfo::exists(spawned[0]->spec.args[kIdx0 + 1]));

    // 2) Startup timeout (health never returns ok) terminates child and raises ModelError.
    ScopedLocalHttpTransport failHttp([](const LoopbackHttpRequest&) {
        return LoopbackHttpResponse{0, {}, false, QStringLiteral("Connection refused")};
    });
    bool threwTimeout = false;
    QString timeoutMsg;
    try {
        LocalSessionOptions opts;
        opts.startupTimeoutMs = 90;
        opts.pollIntervalMs = 20;
        (void)LocalAiSession::openUnsloth(qwen7Path, 12346, {}, opts);
    } catch (const ModelError& exc) {
        threwTimeout = true;
        timeoutMsg = QString::fromUtf8(exc.what());
    }
    QVERIFY(threwTimeout);
    QVERIFY2(timeoutMsg.contains(QStringLiteral("время запуска")), qPrintable(timeoutMsg));
    QCOMPARE(static_cast<int>(spawned.size()), 2);
    QCOMPARE(spawned[1]->terminateCalls.load(), 1);

    // 3) Process resisting terminate falls back to kill().
    spawned.clear();
    ScopedLocalProcessFactory stubbornGuard([&](const ProcessLaunchSpec& spec) {
        auto st = std::make_shared<FakeProcessState>();
        st->spec = spec;
        st->ignoreTerminate = true;
        spawned.push_back(st);
        return std::make_unique<FakeLocalProcess>(st);
    });
    bool threwTimeout2 = false;
    try {
        LocalSessionOptions opts;
        opts.startupTimeoutMs = 50;
        opts.pollIntervalMs = 15;
        opts.stopTerminateTimeoutMs = 10;
        opts.stopKillTimeoutMs = 10;
        (void)LocalAiSession::openUnsloth(qwen7Path, 12347, {}, opts);
    } catch (const ModelError&) {
        threwTimeout2 = true;
    }
    QVERIFY(threwTimeout2);
    QCOMPARE(spawned.front()->terminateCalls.load(), 1);
    QCOMPARE(spawned.front()->killCalls.load(), 1);
}

void TestLocalAiG02::split_session_uses_first_file() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString home = normalizeWinPath(tmp.path());
    ScopedModelHomeOverride homeGuard(home);

    const QString firstRel =
        QStringLiteral(".lmstudio/models/Qwen4/Qwen4-35B-A3B-Heretic-v3-UD-Q4_K_XL-00001-of-00002.gguf");
    const QString secondRel =
        QStringLiteral(".lmstudio/models/Qwen4/Qwen4-35B-A3B-Heretic-v3-UD-Q4_K_XL-00002-of-00002.gguf");
    const QString firstPath = normalizeWinPath(home + QLatin1Char('/') + firstRel);
    const QString secondPath = normalizeWinPath(home + QLatin1Char('/') + secondRel);
    writeBytes(firstPath, "GGUF qwen4exp 35b");
    writeBytes(secondPath, "GGUF split");
    writeBytes(serverExe(), "fake llama-server");

    QString launchedModelArg;
    ScopedLocalProcessFactory procGuard([&](const ProcessLaunchSpec& spec) {
        auto st = std::make_shared<FakeProcessState>();
        st->spec = spec;
        const int mIdx = spec.args.indexOf(QStringLiteral("-m"));
        if (mIdx >= 0 && mIdx + 1 < spec.args.size()) {
            launchedModelArg = spec.args[mIdx + 1];
        }
        return std::make_unique<FakeLocalProcess>(st);
    });
    ScopedLocalHttpTransport httpGuard([](const LoopbackHttpRequest& req) {
        if (req.path == QStringLiteral("/health")) {
            return LoopbackHttpResponse{200, QByteArrayLiteral("{\"status\":\"ok\"}"), false, {}};
        }
        return LoopbackHttpResponse{404, {}, false, {}};
    });

    // Pass shard #2 into LocalAiSession::open — must launch llama-server with shard #1!
    LocalAiSession session = LocalAiSession::open(LocalModel{QStringLiteral("qwen35"), secondPath});
    QVERIFY(session.isOpen());
    QVERIFY2(winPathsEqual(launchedModelArg, firstPath),
             qPrintable(QStringLiteral("launched=%1 expected=%2").arg(launchedModelArg, firstPath)));
}

void TestLocalAiG02::ollama_session_isolated_env_modelfile_and_cleanup() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString home = normalizeWinPath(tmp.path());
    ScopedModelHomeOverride homeGuard(home);

    const QString ggufPath = normalizeWinPath(home + QStringLiteral("/.ollama/models/.studio_links/rev/qwen2.5-7b.gguf"));
    writeBytes(ggufPath, "GGUF qwen2.5 7b");

    std::vector<std::shared_ptr<FakeProcessState>> spawned;
    ScopedLocalProcessFactory procGuard([&](const ProcessLaunchSpec& spec) {
        auto st = std::make_shared<FakeProcessState>();
        st->spec = spec;
        if (!spec.args.isEmpty() && spec.args.front() == QStringLiteral("create")) {
            st->exitImmediately = true;
            st->exitCodeVal.store(0);
            const int fIdx = spec.args.indexOf(QStringLiteral("-f"));
            if (fIdx >= 0 && fIdx + 1 < spec.args.size()) {
                QFile mf(spec.args[fIdx + 1]);
                if (mf.open(QIODevice::ReadOnly)) {
                    st->modelfileContentAtLaunch = QString::fromUtf8(mf.readAll());
                }
            }
        }
        spawned.push_back(st);
        return std::make_unique<FakeLocalProcess>(st);
    });

    bool sawGenerateUnload = false;
    ScopedLocalHttpTransport httpGuard([&](const LoopbackHttpRequest& req) {
        if (req.path == QStringLiteral("/api/tags")) {
            return LoopbackHttpResponse{200, QByteArrayLiteral("{\"models\":[]}"), false, {}};
        }
        if (req.path == QStringLiteral("/api/chat")) {
            return LoopbackHttpResponse{
                200,
                QByteArrayLiteral(
                    "{\"done\":true,\"done_reason\":\"stop\",\"message\":{\"content\":\"{\\\"id\\\":\\\"YES\\\"}\"}}"),
                false,
                {},
            };
        }
        if (req.path == QStringLiteral("/api/generate")) {
            if (req.body.contains("\"keep_alive\":0")) {
                sawGenerateUnload = true;
            }
            return LoopbackHttpResponse{200, QByteArrayLiteral("{\"done\":true}"), false, {}};
        }
        return LoopbackHttpResponse{404, {}, false, {}};
    });

    QString workDir;
    {
        LocalSessionOptions opts;
        opts.ollamaExeOverride = QStringLiteral("C:\\fake\\ollama.exe");
        opts.ollamaPollIntervalMs = 10;
        opts.ollamaCreatePollIntervalMs = 10;
        LocalAiSession session = LocalAiSession::open(
            LocalModel{QStringLiteral("ollama7"), ggufPath}, {}, opts);
        workDir = session.workingDir();
        QCOMPARE(static_cast<int>(spawned.size()), 2);

        // Verify isolated env on `ollama serve`
        const auto& serve = spawned[0];
        QCOMPARE(serve->spec.args, QStringList{QStringLiteral("serve")});
        QCOMPARE(serve->spec.env.value(QStringLiteral("OLLAMA_NO_CLOUD")), QStringLiteral("1"));
        QCOMPARE(serve->spec.env.value(QStringLiteral("NO_PROXY")), QStringLiteral("127.0.0.1,localhost"));
        QVERIFY(serve->spec.env.value(QStringLiteral("OLLAMA_HOST"))
                    .startsWith(QStringLiteral("http://127.0.0.1:")));
        QCOMPARE(serve->spec.env.value(QStringLiteral("HOME")), workDir);
        QCOMPARE(serve->spec.env.value(QStringLiteral("USERPROFILE")), workDir);

        // Verify Modelfile on `ollama create`
        const auto& create = spawned[1];
        QCOMPARE(create->spec.args[0], QStringLiteral("create"));
        QCOMPARE(create->spec.args[1], QString::fromLatin1(kOllamaLocalModelName));
        QVERIFY(create->modelfileContentAtLaunch.startsWith(QStringLiteral("FROM \"")));
        QVERIFY(create->modelfileContentAtLaunch.contains(QStringLiteral("qwen2.5-7b.gguf")));

        // Verify /api/chat verify mode
        const QString verdict = session.predict(
            JsonValue(QStringLiteral("Original Title")), QStringLiteral("Query Title"), true);
        QCOMPARE(verdict, QStringLiteral("YES"));
    }

    QVERIFY(sawGenerateUnload);
    QCOMPARE(spawned[0]->terminateCalls.load(), 1);
    QVERIFY(!QFileInfo::exists(workDir));
}

void TestLocalAiG02::real_loopback_http_and_child_only_termination() {
    // 1) Non-loopback host must be refused by loopbackHttpRawRequest.
    bool threwRemote = false;
    try {
        LoopbackHttpRequest bad;
        bad.host = QStringLiteral("192.168.1.50");
        bad.port = 8080;
        bad.path = QStringLiteral("/health");
        (void)loopbackHttpRawRequest(bad);
    } catch (const ModelError&) {
        threwRemote = true;
    }
    QVERIFY(threwRemote);

    // 2) Real QTcpServer on 127.0.0.1:0 testing Content-Length, chunked encoding, and >64 KiB guard.
    MiniLoopbackServer srv([](const QByteArray& req) -> QByteArray {
        if (req.startsWith("GET /health ")) {
            const QByteArray body = "{\"status\":\"ok\"}";
            return "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                   QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
        }
        if (req.startsWith("POST /v1/chat/completions ")) {
            const QByteArray body =
                "{\"choices\":[{\"message\":{\"content\":\"{\\\"id\\\":\\\"A\\\"}\"},\"finish_reason\":\"stop\"}]}";
            const QByteArray chunk = QByteArray::number(body.size(), 16) + "\r\n" + body + "\r\n0\r\n\r\n";
            return "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n" + chunk;
        }
        if (req.startsWith("GET /huge ")) {
            const QByteArray huge(70000, 'x');
            return "HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(huge.size()) +
                   "\r\nConnection: close\r\n\r\n" + huge;
        }
        return "HTTP/1.1 500 Error\r\nContent-Length: 2\r\nConnection: close\r\n\r\n{}";
    });
    QVERIFY(srv.startListening());

    const JsonObject health = localHttpRequest(srv.port(), QStringLiteral("health"),
                                               std::nullopt, 5000, QStringLiteral("tok"));
    QCOMPARE(health.value(QStringLiteral("status")).toString(), QStringLiteral("ok"));

    JsonObject cat;
    cat.insert(QStringLiteral("A"), QStringLiteral("Moon"));
    QCOMPARE(classifyTitle(srv.port(), JsonValue(cat), QStringLiteral("Tsuki"), false,
                           QStringLiteral("tok")),
             QStringLiteral("A"));

    bool threwOversize = false;
    try {
        (void)localHttpRequest(srv.port(), QStringLiteral("huge"),
                               std::nullopt, 5000, QStringLiteral("tok"));
    } catch (const ModelError&) {
        threwOversize = true;
    }
    QVERIFY(threwOversize);
    srv.stopServer();

    // 3) Real Windows child-only termination: spawn two independent findstr.exe processes
    //    Wait: RealLocalProcess redirects stdin to nullDevice so findstr exits immediately.
    //    Use ping.exe -n 20 127.0.0.1 which sleeps cleanly without grandchildren and ignores stdin!
    const QString pingExe = QStandardPaths::findExecutable(QStringLiteral("ping"));
    QVERIFY2(!pingExe.isEmpty(), "ping.exe not found on Windows");
    ProcessLaunchSpec spec;
    spec.program = pingExe;
    spec.args = {QStringLiteral("-n"), QStringLiteral("20"), QStringLiteral("127.0.0.1")};
    spec.env = QProcessEnvironment::systemEnvironment();
    spec.noWindow = true;

    auto childA = startLocalProcess(spec);
    auto childB = startLocalProcess(spec);
    QVERIFY(childA->isRunning());
    QVERIFY(childB->isRunning());

    stopChildProcess(*childA, 150, 2000);
    QVERIFY(!childA->isRunning());
    QVERIFY2(childB->isRunning(), "Stopping child A must NOT affect sibling process B");

    stopChildProcess(*childB, 150, 2000);
    QVERIFY(!childB->isRunning());
}

QTEST_MAIN(TestLocalAiG02)
#include "test_local_ai_g02.moc"
