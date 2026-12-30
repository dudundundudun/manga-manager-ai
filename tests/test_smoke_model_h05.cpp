#include "core/ai_models.hpp"
#include "core/local_ai.hpp"
#include "core/win_paths.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QtTest>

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

class FakeRunningProcess : public ILocalProcess {
public:
    bool isRunning() const override { return running_; }
    int exitCode() const override { return 0; }
    void terminate() override { running_ = false; }
    bool waitForFinished(int) override { return !running_; }
    void kill() override { running_ = false; }

private:
    bool running_ = true;
};

}  // namespace

class TestSmokeModelH05 : public QObject {
    Q_OBJECT

private slots:
    void defaultModelSelfTestOnMocks();
    void split35bSelfTestOnMocks();
    void legacy7bSelfTestOnMocks();
    void packagedCliModelFlagsReturnTenWithoutWeights();
};

void TestSmokeModelH05::defaultModelSelfTestOnMocks() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString home = normalizeWinPath(tmp.path());
    ScopedModelHomeOverride homeGuard(home);

    // Missing weights -> exit code 10
    QCOMPARE(runLocalModelSelfTest(false, false), 10);

    // Create synthetic qwen27 GGUF + fake Unsloth llama-server.exe
    const QString ggufPath = home + QStringLiteral("/.lmstudio/models/Qwen-27B-Q4.gguf");
    writeBytes(ggufPath, "GGUF qwen35 27b");
    writeBytes(home + QStringLiteral("/.unsloth/llama.cpp/build/bin/Release/llama-server.exe"),
               "FAKE_LLAMA_SERVER");

    QString capturedModelArg;
    QString mockReplyId = QStringLiteral("B");
    int mockHttpStatus = 200;

    ScopedLocalProcessFactory procGuard(
        [&](const ProcessLaunchSpec& spec) -> std::unique_ptr<ILocalProcess> {
            const qsizetype mIdx = spec.args.indexOf(QStringLiteral("-m"));
            if (mIdx >= 0 && mIdx + 1 < spec.args.size()) {
                capturedModelArg = spec.args[mIdx + 1];
            }
            return std::make_unique<FakeRunningProcess>();
        });

    ScopedLocalHttpTransport httpGuard([&](const LoopbackHttpRequest& req) {
        LoopbackHttpResponse resp;
        if (req.path == QLatin1String("/health")) {
            resp.statusCode = 200;
            resp.body = "{\"status\":\"ok\"}";
            return resp;
        }
        if (req.path == QLatin1String("/v1/chat/completions")) {
            resp.statusCode = mockHttpStatus;
            if (mockHttpStatus == 200) {
                // Verify synthetic catalog and query match Python smoke.py exactly
                if (!req.body.contains("Winter Sea") || !req.body.contains("Sunrise")) {
                    resp.statusCode = 400;
                    resp.body = "{\"error\":\"missing synthetic title\"}";
                    return resp;
                }
                const QString payload = QStringLiteral(
                    "{\"choices\":[{\"finish_reason\":\"stop\",\"message\":"
                    "{\"content\":\"{\\\"id\\\":\\\"%1\\\"}\"}}]}")
                    .arg(mockReplyId);
                resp.body = payload.toUtf8();
            } else {
                resp.body = "{\"error\":\"simulated failure\"}";
            }
            return resp;
        }
        resp.statusCode = 404;
        return resp;
    });

    // Correct answer "B" -> exit code 0
    QCOMPARE(runLocalModelSelfTest(false, false), 0);
    QVERIFY2(winPathsEqual(capturedModelArg, ggufPath), qPrintable(capturedModelArg));

    // Wrong answer "A" -> exit code 11
    mockReplyId = QStringLiteral("A");
    QCOMPARE(runLocalModelSelfTest(false, false), 11);

    // Server error -> exit code 10
    mockHttpStatus = 500;
    QCOMPARE(runLocalModelSelfTest(false, false), 10);
}

void TestSmokeModelH05::split35bSelfTestOnMocks() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString home = normalizeWinPath(tmp.path());
    ScopedModelHomeOverride homeGuard(home);

    const QString shard1 = home +
        QStringLiteral("/.lmstudio/models/Qwen4/Qwen4-35B-A3B-Heretic-v3-UD-Q4_K_XL-00001-of-00002.gguf");
    const QString shard2 = home +
        QStringLiteral("/.lmstudio/models/Qwen4/Qwen4-35B-A3B-Heretic-v3-UD-Q4_K_XL-00002-of-00002.gguf");
    writeBytes(shard1, "GGUF qwen4exp 35b");
    writeBytes(home + QStringLiteral("/.unsloth/llama.cpp/build/bin/Release/llama-server.exe"),
               "FAKE_LLAMA_SERVER");

    // Incomplete split model (shard 2 missing) -> exit code 10
    QCOMPARE(runLocalModelSelfTest(false, true), 10);

    // Complete 2-part split GGUF
    writeBytes(shard2, "GGUF split");

    QString capturedModelArg;
    QString mockReplyId = QStringLiteral("B");
    ScopedLocalProcessFactory procGuard(
        [&](const ProcessLaunchSpec& spec) -> std::unique_ptr<ILocalProcess> {
            const qsizetype mIdx = spec.args.indexOf(QStringLiteral("-m"));
            if (mIdx >= 0 && mIdx + 1 < spec.args.size()) {
                capturedModelArg = spec.args[mIdx + 1];
            }
            return std::make_unique<FakeRunningProcess>();
        });
    ScopedLocalHttpTransport httpGuard([&](const LoopbackHttpRequest& req) {
        LoopbackHttpResponse resp;
        if (req.path == QLatin1String("/health")) {
            resp.statusCode = 200;
            resp.body = "{\"status\":\"ok\"}";
            return resp;
        }
        resp.statusCode = 200;
        const QString payload = QStringLiteral(
            "{\"choices\":[{\"finish_reason\":\"stop\",\"message\":"
            "{\"content\":\"{\\\"id\\\":\\\"%1\\\"}\"}}]}")
            .arg(mockReplyId);
        resp.body = payload.toUtf8();
        return resp;
    });

    QCOMPARE(runLocalModelSelfTest(false, true), 0);
    QVERIFY2(winPathsEqual(capturedModelArg, shard1),
             "Split 35B self-test must launch Unsloth from shard 00001-of-00002");

    mockReplyId = QStringLiteral("NONE");
    QCOMPARE(runLocalModelSelfTest(false, true), 11);
}

void TestSmokeModelH05::legacy7bSelfTestOnMocks() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString home = normalizeWinPath(tmp.path());
    ScopedModelHomeOverride homeGuard(home);

    // Missing 7B weights -> 10
    QCOMPARE(runLocalModelSelfTest(true, false), 10);

    const QString ollamaGguf =
        home + QStringLiteral("/.ollama/models/.studio_links/rev/qwen2.5-7b.gguf");
    writeBytes(ollamaGguf, "GGUF qwen2.5 7b");

    QString capturedKey;
    QString capturedPath;
    QString reply = QStringLiteral("B");
    bool throwModelErr = false;

    ScopedLocalSessionFactory sessGuard(
        [&](const LocalModel& model, const std::function<void()>&) -> LocalPredictFn {
            capturedKey = model.key;
            capturedPath = model.path;
            if (throwModelErr) {
                throw ModelError(QStringLiteral("Simulated Ollama failure"));
            }
            return [&](const JsonValue& catalog, const QString& title, bool verify) -> QString {
                if (verify || !catalog.isObject() || title != QLatin1String("Sunrise")) {
                    return QStringLiteral("NONE");
                }
                if (catalog.asObject().value(QStringLiteral("A")).toString() != QLatin1String("Winter Sea") ||
                    catalog.asObject().value(QStringLiteral("B")).toString() != QLatin1String("Sunrise")) {
                    return QStringLiteral("NONE");
                }
                return reply;
            };
        });

    QCOMPARE(runLocalModelSelfTest(true, false), 0);
    QCOMPARE(capturedKey, QStringLiteral("ollama7"));
    QVERIFY(winPathsEqual(capturedPath, ollamaGguf));

    reply = QStringLiteral("A");
    QCOMPARE(runLocalModelSelfTest(true, false), 11);

    throwModelErr = true;
    QCOMPARE(runLocalModelSelfTest(true, false), 10);
}

void TestSmokeModelH05::packagedCliModelFlagsReturnTenWithoutWeights() {
    const QString appExe = QString::fromUtf8(MMA_APP_EXE);
    QVERIFY2(QFileInfo(appExe).isFile(), "Built Manga Manager AI.exe must exist");

    QTemporaryDir emptyHome;
    QVERIFY(emptyHome.isValid());
    const QString fakeProfile = normalizeWinPath(emptyHome.path());

    const QStringList flags = {
        QStringLiteral("--self-test-model"),
        QStringLiteral("--self-test-7b"),
        QStringLiteral("--self-test-35b"),
    };
    for (const QString& flag : flags) {
        QProcess proc;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("MMA_MODEL_HOME"), fakeProfile);
        env.insert(QStringLiteral("USERPROFILE"), fakeProfile);
        env.insert(QStringLiteral("HOME"), fakeProfile);
        env.insert(QStringLiteral("PATH"),
                   QString::fromUtf8(MMA_QT6_BIN_DIR) + QLatin1Char(';') +
                       QStringLiteral("C:\\Windows\\System32;C:\\Windows"));
        proc.setProcessEnvironment(env);
        proc.start(appExe, QStringList{flag});
        QVERIFY2(proc.waitForFinished(15000), qPrintable(flag));
        QCOMPARE(proc.exitStatus(), QProcess::NormalExit);
        QCOMPARE(proc.exitCode(), 10);
    }
}

QTEST_MAIN(TestSmokeModelH05)
#include "test_smoke_model_h05.moc"
