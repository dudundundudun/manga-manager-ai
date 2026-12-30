#include "core/ai_cluster.hpp"

#include <QElapsedTimer>
#include <QHostAddress>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QtTest>

#include <atomic>
#include <functional>
#include <vector>

using namespace mma::core;

namespace {

/// Minimal real loopback HTTP/1.1 mock server for LM Studio / Ollama / Unsloth Studio tests.
class FakeLoopbackHttpServer : public QThread {
public:
    struct Request {
        QString method;
        QString path;
        QMap<QString, QString> headers;  // lowercase keys
        QByteArray body;
    };
    struct Response {
        int status = 200;
        QByteArray body;
        QByteArray contentType = "application/json";
    };
    using Handler = std::function<Response(const Request&)>;

    explicit FakeLoopbackHttpServer(Handler fn) : handler_(std::move(fn)) {}
    ~FakeLoopbackHttpServer() override { stopServer(); }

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
                QByteArray raw;
                QElapsedTimer rt;
                rt.start();
                qsizetype hdrEnd = -1;
                qint64 contentLen = 0;
                while (rt.elapsed() < 2000) {
                    if (client->bytesAvailable() > 0 || client->waitForReadyRead(30)) {
                        raw.append(client->readAll());
                        if (hdrEnd < 0) {
                            hdrEnd = raw.indexOf("\r\n\r\n");
                            if (hdrEnd >= 0) {
                                for (const QByteArray& line : raw.left(hdrEnd).toLower().split('\n')) {
                                    if (line.startsWith("content-length:")) {
                                        contentLen = line.mid(15).trimmed().toLongLong();
                                    }
                                }
                            }
                        }
                        if (hdrEnd >= 0 && raw.size() >= hdrEnd + 4 + contentLen) {
                            break;
                        }
                    } else if (client->state() == QAbstractSocket::UnconnectedState) {
                        break;
                    }
                }

                Request req;
                if (hdrEnd >= 0) {
                    const QList<QByteArray> lines = raw.left(hdrEnd).split('\n');
                    if (!lines.isEmpty()) {
                        const QList<QByteArray> first = lines.first().trimmed().split(' ');
                        if (first.size() >= 2) {
                            req.method = QString::fromLatin1(first[0]);
                            req.path = QString::fromLatin1(first[1]);
                        }
                    }
                    for (int i = 1; i < lines.size(); ++i) {
                        const QByteArray line = lines[i].trimmed();
                        const qsizetype colon = line.indexOf(':');
                        if (colon > 0) {
                            req.headers.insert(
                                QString::fromLatin1(line.left(colon).trimmed().toLower()),
                                QString::fromUtf8(line.mid(colon + 1).trimmed()));
                        }
                    }
                    req.body = raw.mid(hdrEnd + 4, static_cast<qsizetype>(contentLen));
                }

                const Response resp = handler_(req);
                const QByteArray wire =
                    "HTTP/1.1 " + QByteArray::number(resp.status) + " OK\r\n"
                    "Content-Type: " + resp.contentType + "\r\n"
                    "Content-Length: " + QByteArray::number(resp.body.size()) + "\r\n"
                    "Connection: close\r\n\r\n" + resp.body;
                client->write(wire);
                client->flush();
                client->waitForBytesWritten(1000);
                client->disconnectFromHost();
                delete client;
            }
        }
        srv.close();
    }

private:
    Handler handler_;
    std::atomic<quint16> port_{0};
    std::atomic<bool> failed_{false};
    std::atomic<bool> stop_{false};
};

}  // namespace

class TestAiClusterHttpG03 : public QObject {
    Q_OBJECT

private slots:
    void only_loopback_servers_allowed();
    void unsloth_studio_auth_401_key_and_loaded_priority();
    void lm_studio_and_ollama_native_tags_and_missing_server();
    void extract_json_strips_think_and_fences();
};

void TestAiClusterHttpG03::only_loopback_servers_allowed() {
    for (const QString& bad : {
             QStringLiteral("https://api.openai.com/v1"),
             QStringLiteral("http://192.168.1.50:1234"),
             QStringLiteral("http://example.org:8888"),
             QStringLiteral("ftp://127.0.0.1:1234"),
             QStringLiteral(""),
         }) {
        bool threw = false;
        try {
            (void)parseLocalUrl(bad);
        } catch (const ModelError&) {
            threw = true;
        }
        QVERIFY2(threw, qPrintable(bad));

        // probeLocalServerDetailed must also refuse remote URLs without touching network.
        const LocalServerProbeResult probe = probeLocalServerDetailed(bad);
        QVERIFY(!probe.ok);
        QVERIFY(probe.message.contains(QStringLiteral("127.0.0.1")));
    }

    const auto p1 = parseLocalUrl(QStringLiteral("http://127.0.0.1:1234/"));
    QCOMPARE(p1.first, QStringLiteral("127.0.0.1"));
    QCOMPARE(p1.second, quint16(1234));

    const auto p2 = parseLocalUrl(QStringLiteral("http://localhost:8888"));
    QCOMPARE(p2.first, QStringLiteral("127.0.0.1"));
    QCOMPARE(p2.second, quint16(8888));

    const auto p3 = parseLocalUrl(QStringLiteral("http://[::1]:11434"));
    QCOMPARE(p3.first, QStringLiteral("::1"));
    QCOMPARE(p3.second, quint16(11434));

    QCOMPARE(static_cast<int>(defaultLocalEndpoints().size()), 3);
}

void TestAiClusterHttpG03::unsloth_studio_auth_401_key_and_loaded_priority() {
    const QString secretKey = QStringLiteral("sk-unsloth-test-secret");
    QString lastChatModel;
    QString lastAuthHeader;

    FakeLoopbackHttpServer srv([&](const FakeLoopbackHttpServer::Request& req)
                                   -> FakeLoopbackHttpServer::Response {
        if (req.path == QStringLiteral("/api/health")) {
            return {200, "{\"status\":\"ok\"}"};
        }
        if (req.headers.value(QStringLiteral("authorization")) !=
            QStringLiteral("Bearer ") + secretKey) {
            return {401, "{\"detail\":\"Invalid API key\"}"};
        }
        if (req.path == QStringLiteral("/v1/models")) {
            return {200,
                    "{\"object\":\"list\",\"data\":["
                    "{\"id\":\"unsloth/unloaded-7b\",\"loaded\":false},"
                    "{\"id\":\"unsloth/qwen-27b-active\",\"loaded\":true},"
                    "{\"id\":\"unsloth/other-14b\"}"
                    "]}"};
        }
        if (req.path == QStringLiteral("/v1/chat/completions")) {
            lastAuthHeader = req.headers.value(QStringLiteral("authorization"));
            const auto body = parseJson(req.body);
            if (body.has_value() && body->isObject()) {
                lastChatModel = body->asObject().value(QStringLiteral("model")).toString();
            }
            return {200,
                    "{\"choices\":[{\"message\":{\"content\":\"{\\\"ok\\\":true}\"},\"finish_reason\":\"stop\"}]}"};
        }
        return {404, "{}"};
    });
    QVERIFY(srv.startListening());
    const QString baseUrl = QStringLiteral("http://127.0.0.1:%1").arg(srv.port());

    // 1) Without key -> cleanly detects authRequired=true on 401
    const LocalServerProbeResult noKey = probeLocalServerDetailed(baseUrl);
    QVERIFY(!noKey.ok);
    QVERIFY(noKey.authRequired);
    QVERIFY(noKey.models.isEmpty());
    QVERIFY(noKey.message.contains(QStringLiteral("API")));

    // Opening session without key throws ModelError explaining API key requirement
    bool threw401 = false;
    try {
        (void)ChatSession::open(AIEndpoint{QStringLiteral("unsloth_studio"), baseUrl});
    } catch (const ModelError& exc) {
        threw401 = QString::fromUtf8(exc.what()).contains(QStringLiteral("API"));
    }
    QVERIFY(threw401);

    // 2) With valid key -> returns models with loaded=true FIRST!
    const LocalServerProbeResult withKey = probeLocalServerDetailed(baseUrl, secretKey);
    QVERIFY(withKey.ok);
    QVERIFY(!withKey.authRequired);
    QCOMPARE(withKey.models.size(), 3);
    QCOMPARE(withKey.models[0], QStringLiteral("unsloth/qwen-27b-active"));
    QVERIFY(withKey.message.contains(QStringLiteral("загружена")));

    // 3) ChatSession auto-picks loaded=true model and passes Bearer key!
    ChatSession session = ChatSession::open(
        AIEndpoint{QStringLiteral("unsloth_studio"), baseUrl, {}, secretKey});
    QCOMPARE(session.resolvedModel(), QStringLiteral("unsloth/qwen-27b-active"));
    const QString reply = session.send({
        {QStringLiteral("system"), QStringLiteral("Reply JSON")},
        {QStringLiteral("user"), QStringLiteral("Hi")},
    });
    QCOMPARE(lastChatModel, QStringLiteral("unsloth/qwen-27b-active"));
    QCOMPARE(lastAuthHeader, QStringLiteral("Bearer ") + secretKey);
    const JsonObject obj = extractAiJsonObject(reply);
    QCOMPARE(obj.value(QStringLiteral("ok")).toBool(false), true);

    // 4) Wrong key during direct chatLocalOpenAi throws 401 ModelError
    bool threwChat401 = false;
    try {
        (void)chatLocalOpenAi(QStringLiteral("127.0.0.1"), srv.port(),
                              {{QStringLiteral("user"), QStringLiteral("Hi")}},
                              QStringLiteral("unsloth/qwen-27b-active"),
                              QStringLiteral("wrong-key"));
    } catch (const ModelError& exc) {
        threwChat401 = QString::fromUtf8(exc.what()).contains(QStringLiteral("401"));
    }
    QVERIFY(threwChat401);

    srv.stopServer();
}

void TestAiClusterHttpG03::lm_studio_and_ollama_native_tags_and_missing_server() {
    // 1) LM Studio mock (/v1/models without auth + /v1/chat/completions)
    FakeLoopbackHttpServer lmStudio([](const FakeLoopbackHttpServer::Request& req)
                                        -> FakeLoopbackHttpServer::Response {
        if (req.path == QStringLiteral("/v1/models")) {
            return {200, "{\"data\":[{\"id\":\"lmstudio/qwen2.5-14b-instruct\"}]}"};
        }
        if (req.path == QStringLiteral("/v1/chat/completions")) {
            return {200,
                    "{\"choices\":[{\"message\":{\"content\":\"{\\\"answer\\\":42}\"},\"finish_reason\":\"stop\"}]}"};
        }
        return {404, "{}"};
    });
    QVERIFY(lmStudio.startListening());
    const QString lmUrl = QStringLiteral("http://127.0.0.1:%1").arg(lmStudio.port());
    const QStringList lmModels = probeRunningServer(lmUrl);
    QCOMPARE(lmModels, QStringList{QStringLiteral("lmstudio/qwen2.5-14b-instruct")});
    {
        ChatSession s = ChatSession::open(AIEndpoint{QStringLiteral("server"), lmUrl});
        QCOMPARE(s.resolvedModel(), QStringLiteral("lmstudio/qwen2.5-14b-instruct"));
        const JsonObject obj = extractAiJsonObject(
            s.send({{QStringLiteral("user"), QStringLiteral("test")}}));
        QCOMPARE(obj.value(QStringLiteral("answer")).toInt64(), qint64(42));
    }
    lmStudio.stopServer();

    // 2) Native Ollama mock (/v1/models 404 -> falls back to /api/tags)
    FakeLoopbackHttpServer ollama([](const FakeLoopbackHttpServer::Request& req)
                                      -> FakeLoopbackHttpServer::Response {
        if (req.path == QStringLiteral("/v1/models")) {
            return {404, "{\"error\":\"not found\"}"};
        }
        if (req.path == QStringLiteral("/api/tags")) {
            return {200, "{\"models\":[{\"name\":\"qwen2.5:7b\"},{\"name\":\"gemma3:12b\"}]}"};
        }
        return {404, "{}"};
    });
    QVERIFY(ollama.startListening());
    const QString ollamaUrl = QStringLiteral("http://127.0.0.1:%1").arg(ollama.port());
    const LocalServerProbeResult ollamaProbe = probeLocalServerDetailed(ollamaUrl);
    QVERIFY(ollamaProbe.ok);
    QVERIFY(ollamaProbe.message.contains(QStringLiteral("Ollama")));
    QCOMPARE(ollamaProbe.models, (QStringList{QStringLiteral("qwen2.5:7b"), QStringLiteral("gemma3:12b")}));
    ollama.stopServer();

    // 3) Missing server (closed loopback port) cleanly reports unreachable
    const quint16 deadPort = pickFreeLoopbackPort();
    const QString deadUrl = QStringLiteral("http://127.0.0.1:%1").arg(deadPort);
    const LocalServerProbeResult deadProbe = probeLocalServerDetailed(deadUrl, {}, 500);
    QVERIFY(!deadProbe.ok);
    QVERIFY(!deadProbe.authRequired);
    QVERIFY(deadProbe.models.isEmpty());
    QVERIFY(deadProbe.message.contains(QStringLiteral("не отвечает")));
}

void TestAiClusterHttpG03::extract_json_strips_think_and_fences() {
    const QString raw = QStringLiteral(
        "<think>reasoning...</think>\n```json\n{\"order\": [2, 1], \"title\": \"My Story\", \"reason\": \"ok\"}\n```");
    const JsonObject obj = extractAiJsonObject(raw);
    QCOMPARE(obj.value(QStringLiteral("title")).toString(), QStringLiteral("My Story"));
    const JsonValue* order = obj.find(QStringLiteral("order"));
    QVERIFY(order && order->isArray() && order->asArray().size() == 2);
    QCOMPARE(order->asArray()[0].toInt64(), qint64(2));
    QCOMPARE(order->asArray()[1].toInt64(), qint64(1));

    bool threwNotJson = false;
    try {
        (void)extractAiJsonObject(QStringLiteral("just plain text without braces"));
    } catch (const ModelError&) {
        threwNotJson = true;
    }
    QVERIFY(threwNotJson);
}

QTEST_MAIN(TestAiClusterHttpG03)
#include "test_ai_cluster_http_g03.moc"
