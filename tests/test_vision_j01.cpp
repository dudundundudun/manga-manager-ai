#include "core/vision.hpp"
#include "core/local_ai.hpp"
#include "core/win_paths.hpp"

#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

using namespace mma::core;

namespace {
void put(const QString& path, const QByteArray& bytes) {
    QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(f.write(bytes), qint64(bytes.size()));
}

struct Process final : ILocalProcess {
    explicit Process(int& count) : stops(count) {}
    int& stops;
    bool running = true;
    bool isRunning() const override { return running; }
    int exitCode() const override { return 0; }
    void terminate() override { ++stops; running = false; }
    void kill() override { terminate(); }
    bool waitForFinished(int) override { return !running; }
};

struct Server {
    ProcessLaunchSpec launch;
    int starts = 0, stops = 0, images = 0;
    bool wrong = false;
    QString prompt;
    ScopedLocalProcessFactory processes{[this](const ProcessLaunchSpec& spec) {
        ++starts;
        launch = spec;
        return std::make_unique<Process>(stops);
    }};
    ScopedLocalHttpTransport http{[this](const LoopbackHttpRequest& req) -> LoopbackHttpResponse {
        if (req.host != "127.0.0.1") return {403, {}, false, {}};
        if (req.path == "/health") return {200, "{\"status\":\"ok\"}", false, {}};
        if (req.method != "POST" || req.path != "/v1/chat/completions" ||
            !req.headers.value("Authorization").startsWith("Bearer ")) return {400, {}, false, {}};
        const auto messages = QJsonDocument::fromJson(req.body).object().value("messages").toArray();
        if (messages.isEmpty()) return {400, {}, false, {}};
        const auto content = messages.last().toObject().value("content").toArray();
        if (content.size() != 2) return {400, {}, false, {}};
        const auto url = content.first().toObject().value("image_url").toObject().value("url").toString();
        if (!url.startsWith("data:image/png;base64,")) return {400, {}, false, {}};
        const auto image = QImage::fromData(QByteArray::fromBase64(url.section(',', 1).toLatin1()), "PNG");
        if (image.isNull()) return {400, {}, false, {}};
        ++images;
        prompt = content.last().toObject().value("text").toString();
        const auto color = image.pixelColor(image.width()/2, image.height()/2);
        const QString answer = (color.red() > color.blue()) != wrong ? "RED" : "BLUE";
        const JsonObject choice{{"message", JsonObject{{"content", answer}}}, {"finish_reason", "stop"}};
        return {200, dumpJsonUtf8(JsonObject{{"choices", JsonArray{choice}}}), false, {}};
    }};
    QString arg(const QString& key) const {
        const auto pos = launch.args.indexOf(key);
        return pos < 0 ? QString() : launch.args.value(pos + 1);
    }
};

QString mtmd() { return winJoinPath(winParentPath(serverExe()), "mtmd.dll"); }
}  // namespace

class VisionJ01 : public QObject {
    Q_OBJECT
private slots:
    void bothProfilesProbeImagesAndKeepProjectorsOutOfChat() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ScopedModelHomeOverride home(normalizeWinPath(dir.path()));
        put(serverExe(), "server");
        put(mtmd(), "mtmd");
        const auto base = dir.filePath(".lmstudio/models/");
        put(base + "Qwen4/Qwen4-35B-A3B-Heretic-v3-UD-Q4_K_XL-00001-of-00002.gguf", "GGUF qwen4exp 35b");
        put(base + "Qwen4/Qwen4-35B-A3B-Heretic-v3-UD-Q4_K_XL-00002-of-00002.gguf", "GGUF split");
        put(base + "Qwen4/mmproj-Qwen4-35B.gguf", "GGUF clip qwen4exp 35b");
        put(base + "Gemma4/Gemma4-26B.gguf", "GGUF gemma4 26b");
        put(base + "Gemma4/mmproj-Gemma4-26B.gguf", "GGUF clip gemma4 26b");
        const auto paths = discoverModelPaths();
        for (const auto& entry : discoverAllGguf()) QVERIFY(!entry.path.contains("mmproj"));
        for (const auto& key : QStringList{"qwen35", "gemma26"}) {
            QVERIFY(paths.contains(key));
            const LocalModel model{key, paths.value(key)};
            const auto pair = visionPair(model);
            QVERIFY(!pair.fingerprint.isEmpty());
            QVERIFY(pair.projector.contains(key == "qwen35" ? "mmproj-Qwen4" : "mmproj-Gemma4"));
            Server server;
            {
                VisionSession session(pair);
                QVERIFY(server.images >= 1);
                QVERIFY(winPathsEqual(server.arg("--mmproj"), pair.projector));
                QVERIFY(winPathsEqual(server.arg("-m"), model.firstFile()));
                QCOMPARE(server.arg("--host"), QStringLiteral("127.0.0.1"));
                QVERIFY(server.launch.args.contains("--offline"));
                QImage img(64, 64, QImage::Format_RGB32);
                img.fill(Qt::blue);
                QCOMPARE(session.ask(img, "Цвет?"), QStringLiteral("BLUE"));
                QVERIFY(server.prompt.contains("Цвет?"));
            }
            QCOMPARE(server.starts, 1);
            QCOMPARE(server.stops, 1);
            QVERIFY(!QFile::exists(server.arg("--api-key-file")));
            server.wrong = true;
            QVERIFY_THROWS_EXCEPTION(mma::diag::AppError, (void)VisionSession(pair));
            QCOMPARE(server.stops, 2);
        }
    }

    void mismatchedOrMissingComponentsDoNotDisableText() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ScopedModelHomeOverride home(normalizeWinPath(dir.path()));
        Server server;
        put(serverExe(), "server");
        const auto root = dir.filePath(".lmstudio/models/Qwen4/");
        const LocalModel model{"qwen35", normalizeWinPath(root + "Qwen4-35B-A3B-Heretic-v3-UD-Q4_K_XL.gguf")};
        put(model.path, "GGUF qwen4exp 35b");
        const auto proj = root + "mmproj-Qwen4-35B.gguf";
        put(proj, "GGUF clip qwen4exp 35b");
        QVERIFY_THROWS_EXCEPTION(mma::diag::AppError, visionPair(model));
        put(mtmd(), "mtmd");
        const auto fingerprint = visionPair(model).fingerprint;
        put(proj, "GGUF clip qwen4exp 35b newer");
        QVERIFY(visionPair(model).fingerprint != fingerprint);
        QVERIFY(QFile::remove(proj));
        QVERIFY_THROWS_EXCEPTION(mma::diag::AppError, visionPair(model));
        put(root + "mmproj-Gemma4-26B.gguf", "GGUF clip gemma4 26b");
        QVERIFY_THROWS_EXCEPTION(mma::diag::AppError, visionPair(model));
        QCOMPARE(server.starts, 0);
        auto text = LocalAiSession::open(model);
        QVERIFY(text.isOpen());
        QVERIFY(!server.launch.args.contains("--mmproj"));
        QCOMPARE(server.images, 0);
    }
};

QTEST_GUILESS_MAIN(VisionJ01)
#include "test_vision_j01.moc"
