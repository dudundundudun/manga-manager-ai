#pragma once

#include <QString>

#include <exception>
#include <functional>
#include <source_location>
#include <stdexcept>
#include <string>

namespace mma::diag {

inline constexpr qint64 kDefaultMaxBytes = 2 * 1024 * 1024;
inline constexpr int kDefaultBackups = 4;
inline constexpr const char* kFilename = "manager.log";

enum class Level {
    Debug,
    Info,
    Warning,
    Error,
};

class CancelledError : public std::runtime_error {
public:
    explicit CancelledError(const std::string& msg = "Операция прервана")
        : std::runtime_error(msg) {}
};

class AppError : public std::runtime_error {
public:
    explicit AppError(const std::string& msg, std::string typeTag = "ValueError", std::string cause = {})
        : std::runtime_error(msg), typeTag_(std::move(typeTag)), cause_(std::move(cause)) {}

    const std::string& typeTag() const noexcept { return typeTag_; }
    const std::string& cause() const noexcept { return cause_; }

private:
    std::string typeTag_;
    std::string cause_;
};

QString reference(const QString& value);
QString newId();
QString sanitizeText(const QString& raw);
QString currentOperation();

bool available();
bool isDetailed();
void detailed(bool enabled);

void log(Level level, const QString& message);
void debug(const QString& message);
void info(const QString& message);
void warning(const QString& message);
void error(const QString& message);

void fault(const QString& label,
           const std::exception& exc,
           bool asWarning = false,
           const std::source_location& loc = std::source_location::current());

class OperationScope {
public:
    explicit OperationScope(const QString& token);
    ~OperationScope();

    OperationScope(const OperationScope&) = delete;
    OperationScope& operator=(const OperationScope&) = delete;

private:
    QString previous_;
};

class Session {
public:
    Session(const QString& homeDir,
            const QString& version,
            const QString& qtVersion,
            qint64 maxBytes = kDefaultMaxBytes,
            int backups = kDefaultBackups);
    ~Session();

    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    void markFailed() noexcept { abnormal_ = true; }
    QString logPath() const { return logPath_; }

private:
    QString logPath_;
    bool active_ = false;
    bool abnormal_ = false;
    int uncaughtOnEnter_ = 0;
};

template <typename Fn>
auto guardedRun(Session& session,
                Fn&& fn,
                const std::source_location& loc = std::source_location::current()) {
    try {
        return fn();
    } catch (const CancelledError&) {
        info(QStringLiteral("Операция прервана пользователем"));
        throw;
    } catch (const std::exception& exc) {
        session.markFailed();
        fault(QStringLiteral("Сбой приложения"), exc, false, loc);
        throw;
    } catch (...) {
        session.markFailed();
        error(QStringLiteral("Сбой приложения | Неизвестное исключение"));
        throw;
    }
}

}  // namespace mma::diag
