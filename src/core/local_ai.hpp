#pragma once

#include "core/ai_models.hpp"
#include "core/json_codec.hpp"

#include <QByteArray>
#include <QMap>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

#include <functional>
#include <memory>
#include <optional>

namespace mma::core {

inline constexpr const char* kOllamaLocalModelName = "mma-local:7b";
inline constexpr qint64 kLocalAiMaxResponseBytes = 65536;

/// System prompts matching Python 1.8.0 core/local_ai.py (exact strings for cache-key compatibility).
QString localMatchPrompt();
QString localVerifyPrompt();

struct LoopbackHttpRequest {
    QString host = QStringLiteral("127.0.0.1");
    quint16 port = 0;
    QString method = QStringLiteral("GET");
    QString path;
    QByteArray body;
    QMap<QString, QString> headers;
    int timeoutMs = 60000;
    qint64 maxBodyBytes = kLocalAiMaxResponseBytes;
};

struct LoopbackHttpResponse {
    int statusCode = 0;
    QByteArray body;
    bool truncated = false;
    QString transportError;
};

/// Execute a direct loopback HTTP/1.1 request (no proxy, no cookies, no redirects).
/// Strictly allows only loopback hosts (`127.0.0.1`, `localhost`, `::1`).
LoopbackHttpResponse loopbackHttpRawRequest(const LoopbackHttpRequest& req,
                                            const std::function<void()>& check = {});

/// RAII override for loopback HTTP requests during tests (never touches real network/ports).
class ScopedLocalHttpTransport {
public:
    using Handler = std::function<LoopbackHttpResponse(const LoopbackHttpRequest&)>;

    explicit ScopedLocalHttpTransport(Handler handler);
    ~ScopedLocalHttpTransport();

    ScopedLocalHttpTransport(const ScopedLocalHttpTransport&) = delete;
    ScopedLocalHttpTransport& operator=(const ScopedLocalHttpTransport&) = delete;

private:
    Handler previous_;
};

/// High-level JSON loopback request matching Python local_ai.request(port, endpoint, data, timeout, secret).
/// Throws ModelError on non-200 HTTP status, body > 65536 bytes, invalid JSON, or "error" field.
JsonObject localHttpRequest(quint16 port,
                            const QString& endpoint,
                            const std::optional<JsonValue>& data = std::nullopt,
                            int timeoutMs = 60000,
                            const QString& secret = {});

/// Classify a bibliographic title against an opaque catalog map (or verify a single pair)
/// via a private loopback Unsloth (OpenAI JSON schema) or Ollama (/api/chat) server.
QString classifyTitle(quint16 port,
                      const JsonValue& catalogOrOriginal,
                      const QString& title,
                      bool verify = false,
                      const QString& secret = {});

/// Pick a currently unused ephemeral TCP port on 127.0.0.1.
quint16 pickFreeLoopbackPort();

struct ProcessLaunchSpec {
    QString program;
    QStringList args;
    QString workingDir;
    QProcessEnvironment env;
    bool noWindow = true;
};

/// Handle to a single spawned child process (abstracted for safe unit-test mocking).
class ILocalProcess {
public:
    virtual ~ILocalProcess() = default;
    virtual bool isRunning() const = 0;
    virtual int exitCode() const = 0;
    virtual void terminate() = 0;
    virtual bool waitForFinished(int msecs) = 0;
    virtual void kill() = 0;
};

/// Launch a real QProcess child (CREATE_NO_WINDOW on Windows when spec.noWindow is true).
std::unique_ptr<ILocalProcess> startLocalProcess(const ProcessLaunchSpec& spec);

/// Stop ONLY the given child process handle (terminate with timeout, then kill if still running).
void stopChildProcess(ILocalProcess& proc, int terminateTimeoutMs = 4000, int killTimeoutMs = 5000);

/// RAII override for spawning local child processes in tests.
class ScopedLocalProcessFactory {
public:
    using Factory = std::function<std::unique_ptr<ILocalProcess>(const ProcessLaunchSpec&)>;

    explicit ScopedLocalProcessFactory(Factory factory);
    ~ScopedLocalProcessFactory();

    ScopedLocalProcessFactory(const ScopedLocalProcessFactory&) = delete;
    ScopedLocalProcessFactory& operator=(const ScopedLocalProcessFactory&) = delete;

private:
    Factory previous_;
};

struct LocalSessionOptions {
    QString homeDir;
    QString ollamaExeOverride;
    int startupTimeoutMs = 180000;
    int pollIntervalMs = 200;
    int ollamaPollMaxIterations = 80;
    int ollamaPollIntervalMs = 150;
    int ollamaCreatePollIntervalMs = 120;
    int stopTerminateTimeoutMs = 4000;
    int stopKillTimeoutMs = 5000;
};

using LocalPredictFn = std::function<QString(const JsonValue& catalogOrOriginal,
                                             const QString& title,
                                             bool verify)>;

/// RAII owner of a private loopback llama-server or Ollama child process and temporary working folder.
class LocalAiSession {
public:
    LocalAiSession() = default;
    ~LocalAiSession();

    LocalAiSession(LocalAiSession&& other) noexcept;
    LocalAiSession& operator=(LocalAiSession&& other) noexcept;

    LocalAiSession(const LocalAiSession&) = delete;
    LocalAiSession& operator=(const LocalAiSession&) = delete;

    /// Validate model.identity(), allocate a loopback port, and start Unsloth or Ollama on model.firstFile().
    static LocalAiSession open(const LocalModel& model,
                               const std::function<void()>& check = {},
                               const LocalSessionOptions& opts = {});

    /// Start a private Unsloth llama-server session directly for a first-shard GGUF path and port.
    static LocalAiSession openUnsloth(const QString& firstFilePath,
                                      quint16 port,
                                      const std::function<void()>& check = {},
                                      const LocalSessionOptions& opts = {},
                                      const QString& projector = {});

    /// Start a private isolated Ollama session directly for a single GGUF path and port.
    static LocalAiSession openOllama(const QString& firstFilePath,
                                     quint16 port,
                                     const std::function<void()>& check = {},
                                     const LocalSessionOptions& opts = {});

    bool isOpen() const noexcept { return static_cast<bool>(predictFn_); }
    quint16 port() const noexcept { return port_; }
    QString keyFilePath() const { return keyFilePath_; }
    QString workingDir() const { return workDir_; }

    QString predict(const JsonValue& catalogOrOriginal,
                    const QString& title,
                    bool verify = false) const;

    void close();

private:
    LocalPredictFn predictFn_;
    std::function<void()> cleanupFn_;
    quint16 port_ = 0;
    QString keyFilePath_;
    QString workDir_;
};

/// RAII override for LocalAiSession::open (used by G06 research tests to inject a deterministic predictor).
class ScopedLocalSessionFactory {
public:
    using Factory = std::function<LocalPredictFn(const LocalModel& model,
                                                 const std::function<void()>& check)>;

    explicit ScopedLocalSessionFactory(Factory factory);
    ~ScopedLocalSessionFactory();

    ScopedLocalSessionFactory(const ScopedLocalSessionFactory&) = delete;
    ScopedLocalSessionFactory& operator=(const ScopedLocalSessionFactory&) = delete;

private:
    Factory previous_;
};

/// Explicit opt-in self-test for local GGUF models matching Python `smoke.py::test_local_model`.
/// Tests a single synthetic title (`{"A": "Winter Sea", "B": "Sunrise"}` -> `"Sunrise"`):
/// - returns `0` when the model picks `"B"`;
/// - returns `11` when the model returns a wrong answer;
/// - returns `10` when model weights / runtime are missing or raise ModelError/AppError.
int runLocalModelSelfTest(bool legacy7b = false, bool split35b = false, const QString& homeDir = {});

}  // namespace mma::core
