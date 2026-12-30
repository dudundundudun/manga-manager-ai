#include "core/diagnostics.hpp"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSysInfo>
#include <QThread>
#include <QUuid>

#include <atomic>
#include <mutex>

namespace mma::diag {
namespace {

struct SinkState {
    std::mutex mutex;
    QFile file;
    QString filePath;
    QString sessionId;
    qint64 maxBytes = kDefaultMaxBytes;
    int backups = kDefaultBackups;
    bool open = false;
    bool failed = false;
};

SinkState& sinkState() {
    static SinkState state;
    return state;
}

std::atomic<bool> gDetailed{false};
thread_local QString gOperation = QStringLiteral("-");

QString levelName(Level level) {
    switch (level) {
        case Level::Debug: return QStringLiteral("DEBUG");
        case Level::Info: return QStringLiteral("INFO");
        case Level::Warning: return QStringLiteral("WARNING");
        case Level::Error: return QStringLiteral("ERROR");
    }
    return QStringLiteral("INFO");
}

bool checkUnfinishedLocked(const QString& path) {
    QFile f(path);
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) {
        return false;
    }
    const qint64 sz = f.size();
    if (sz <= 0) {
        return false;
    }
    const qint64 start = qMax<qint64>(0, sz - 4096);
    f.seek(start);
    const QByteArray tail = f.readAll().trimmed();
    if (tail.isEmpty()) {
        return false;
    }
    const QList<QByteArray> lines = tail.split('\n');
    for (auto it = lines.crbegin(); it != lines.crend(); ++it) {
        const QByteArray line = it->trimmed();
        if (!line.isEmpty()) {
            return !line.contains("event=session.end");
        }
    }
    return false;
}

void rotateLocked(SinkState& s) {
    if (s.file.isOpen()) {
        s.file.flush();
        s.file.close();
    }
    if (s.backups > 0) {
        const QString oldest = QStringLiteral("%1.%2").arg(s.filePath).arg(s.backups);
        QFile::remove(oldest);
        for (int i = s.backups - 1; i >= 1; --i) {
            const QString src = QStringLiteral("%1.%2").arg(s.filePath).arg(i);
            const QString dst = QStringLiteral("%1.%2").arg(s.filePath).arg(i + 1);
            if (QFile::exists(src)) {
                QFile::remove(dst);
                if (!QFile::rename(src, dst)) {
                    s.failed = true;
                }
            }
        }
        const QString firstBackup = QStringLiteral("%1.1").arg(s.filePath);
        QFile::remove(firstBackup);
        if (QFile::exists(s.filePath) && !QFile::rename(s.filePath, firstBackup)) {
            s.failed = true;
        }
    } else {
        QFile::remove(s.filePath);
    }
    s.file.setFileName(s.filePath);
    if (!s.file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        s.failed = true;
        s.open = false;
    }
}

void writeLineLocked(SinkState& s, Level level, const QString& message) {
    if (!s.open || s.failed) {
        return;
    }
    const QString stamp = QDateTime::currentDateTime().toString(Qt::ISODateWithMs);
    const QString clean = sanitizeText(message);
    const QString op = gOperation.isEmpty() ? QStringLiteral("-") : gOperation;
    const quintptr tid = reinterpret_cast<quintptr>(QThread::currentThreadId());
    const QString formatted = QStringLiteral("%1 [%2] session=%3 op=%4 thread=%5 | %6\n")
                                  .arg(stamp, levelName(level), s.sessionId, op)
                                  .arg(tid)
                                  .arg(clean);
    const QByteArray bytes = formatted.toUtf8();
    if (s.maxBytes > 0 && s.file.size() > 0 && s.file.size() + bytes.size() > s.maxBytes) {
        rotateLocked(s);
        if (!s.open || s.failed) {
            return;
        }
    }
    if (s.file.write(bytes) != bytes.size() || !s.file.flush()) {
        s.failed = true;
    }
}

QString shortSourceFile(const char* fileName) {
    if (!fileName || !*fileName) {
        return QStringLiteral("unknown");
    }
    return QFileInfo(QString::fromUtf8(fileName)).fileName();
}

QString describeReasonSafe(const QString& rawMsg) {
    const QString firstLine = rawMsg.section(QLatin1Char('\n'), 0, 0)
                                  .section(QChar(0x2022), 0, 0)
                                  .trimmed();
    if (firstLine.isEmpty()) {
        return {};
    }
    if (firstLine.contains(QLatin1Char('/')) || firstLine.contains(QLatin1Char('\\')) ||
        firstLine.contains(QLatin1Char(':')) || firstLine.contains(QLatin1Char('=')) ||
        firstLine.contains(QLatin1Char('@'))) {
        return {};
    }
    return firstLine.left(160);
}

}  // namespace

QString reference(const QString& value) {
    const QByteArray hash = QCryptographicHash::hash(value.toUtf8(), QCryptographicHash::Sha256).toHex();
    return QString::fromLatin1(hash.left(12));
}

QString newId() {
    QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    id.remove(QLatin1Char('-'));
    return id.left(12).toLower();
}

QString sanitizeText(const QString& raw) {
    QString text = raw;
    text.replace(QLatin1Char('\r'), QStringLiteral("\\r"));
    text.replace(QLatin1Char('\n'), QStringLiteral("\\n"));

    // Scrub URLs, query secrets, cookies, API keys, and absolute local/UNC paths.
    static const QRegularExpression urlRe(QStringLiteral(R"(https?://[^\s,;\"'<>]+)"),
                                          QRegularExpression::CaseInsensitiveOption);
    text.replace(urlRe, QStringLiteral("[url]"));

    static const QRegularExpression cookieRe(
        QStringLiteral(R"(\b(?:ipb_member_id|ipb_pass_hash|igneous|cookie|authorization|bearer|api[_-]?key|token)\s*[:=]\s*[^\s;,|\"']+)"),
        QRegularExpression::CaseInsensitiveOption);
    text.replace(cookieRe, QStringLiteral("[redacted]"));

    static const QRegularExpression skRe(QStringLiteral(R"(\bsk-[A-Za-z0-9_-]{8,}\b)"));
    text.replace(skRe, QStringLiteral("[redacted-key]"));

    static const QRegularExpression winPathRe(QStringLiteral(R"((?:[A-Za-z]:\\|\\\\[^\s\\]+\\)[^\s|\"'<>]*)"));
    text.replace(winPathRe, QStringLiteral("[path]"));

    static const QRegularExpression slashPathRe(QStringLiteral(R"([A-Za-z]:/[^\s|\"'<>]*)"));
    text.replace(slashPathRe, QStringLiteral("[path]"));

    return text;
}

QString currentOperation() {
    return gOperation;
}

bool available() {
    auto& s = sinkState();
    std::lock_guard<std::mutex> lock(s.mutex);
    return s.open && !s.failed;
}

bool isDetailed() {
    return gDetailed.load(std::memory_order_relaxed);
}

void detailed(bool enabled) {
    gDetailed.store(enabled, std::memory_order_relaxed);
    info(QStringLiteral("Подробная запись %1")
             .arg(enabled ? QStringLiteral("включена") : QStringLiteral("выключена")));
}

void log(Level level, const QString& message) {
    if (level == Level::Debug && !isDetailed()) {
        return;
    }
    auto& s = sinkState();
    std::lock_guard<std::mutex> lock(s.mutex);
    writeLineLocked(s, level, message);
}

void debug(const QString& message) { log(Level::Debug, message); }
void info(const QString& message) { log(Level::Info, message); }
void warning(const QString& message) { log(Level::Warning, message); }
void error(const QString& message) { log(Level::Error, message); }

void fault(const QString& label,
           const std::exception& exc,
           bool asWarning,
           const std::source_location& loc) {
    if (dynamic_cast<const CancelledError*>(&exc) != nullptr) {
        info(QStringLiteral("%1 | Операция прервана").arg(label));
        return;
    }
    QString typeName = QStringLiteral("std::exception");
    QString causeText;
    if (const auto* appErr = dynamic_cast<const AppError*>(&exc)) {
        typeName = QString::fromUtf8(appErr->typeTag().c_str());
        causeText = QString::fromUtf8(appErr->cause().c_str());
    } else if (dynamic_cast<const std::runtime_error*>(&exc) != nullptr) {
        typeName = QStringLiteral("RuntimeError");
    } else if (dynamic_cast<const std::invalid_argument*>(&exc) != nullptr) {
        typeName = QStringLiteral("ValueError");
    }

    QStringList parts;
    parts << typeName;
    const QString rawMsg = QString::fromUtf8(exc.what());
    const QString safeReason = describeReasonSafe(rawMsg);
    if (!safeReason.isEmpty()) {
        parts << safeReason;
    }
    const QString tail = rawMsg.section(QChar(0x2022), -1, -1).section(QLatin1Char('\n'), -1, -1).trimmed();
    if (QDir::isAbsolutePath(tail)) {
        parts << QStringLiteral("file=%1").arg(reference(tail));
    }
    const QString site = QStringLiteral("%1:%2").arg(shortSourceFile(loc.file_name())).arg(loc.line());
    parts << site;

    QString chain = parts.join(QStringLiteral(" | "));
    if (!causeText.isEmpty()) {
        chain += QStringLiteral(" ← ") + sanitizeText(causeText);
    }
    log(asWarning ? Level::Warning : Level::Error, QStringLiteral("%1 | %2").arg(label, chain));
}

OperationScope::OperationScope(const QString& token) : previous_(gOperation) {
    gOperation = token.isEmpty() ? QStringLiteral("-") : token;
}

OperationScope::~OperationScope() {
    gOperation = previous_;
}

Session::Session(const QString& homeDir,
                 const QString& version,
                 const QString& qtVersion,
                 qint64 maxBytes,
                 int backups)
    : uncaughtOnEnter_(std::uncaught_exceptions()) {
    auto& s = sinkState();
    std::lock_guard<std::mutex> lock(s.mutex);

    const QString logsDirPath = QDir(homeDir).filePath(QStringLiteral("logs"));
    logPath_ = QDir(logsDirPath).filePath(QString::fromLatin1(kFilename));

    QFileInfo logsInfo(logsDirPath);
    if (logsInfo.exists() && !logsInfo.isDir()) {
        s.open = false;
        s.failed = true;
        return;
    }
    if (!QDir().mkpath(logsDirPath)) {
        s.open = false;
        s.failed = true;
        return;
    }

    const bool unfinished = checkUnfinishedLocked(logPath_);
    s.filePath = logPath_;
    s.sessionId = newId();
    s.maxBytes = maxBytes;
    s.backups = backups;
    s.failed = false;
    s.file.setFileName(logPath_);
    if (!s.file.open(QIODevice::WriteOnly | QIODevice::Append)) {
        s.open = false;
        s.failed = true;
        return;
    }
    s.open = true;
    active_ = true;

    writeLineLocked(s, Level::Info,
                    QStringLiteral("Запуск | version=%1 os=%2 qt=%3 pid=%4")
                        .arg(version, QSysInfo::prettyProductName(), qtVersion)
                        .arg(QCoreApplication::applicationPid()));
    if (unfinished) {
        writeLineLocked(s, Level::Warning, QStringLiteral("Предыдущий сеанс без записи о штатном завершении"));
    }
}

Session::~Session() {
    if (!active_) {
        gDetailed.store(false, std::memory_order_relaxed);
        return;
    }
    const bool crashed = abnormal_ || (std::uncaught_exceptions() > uncaughtOnEnter_);
    auto& s = sinkState();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (s.open && !s.failed) {
        if (crashed && !abnormal_) {
            writeLineLocked(s, Level::Error, QStringLiteral("Сбой приложения | Необработанное исключение"));
        } else if (!crashed) {
            writeLineLocked(s, Level::Info, QStringLiteral("Приложение закрыто | event=session.end"));
        }
        s.file.flush();
        s.file.close();
    }
    s.open = false;
    s.failed = false;
    gDetailed.store(false, std::memory_order_relaxed);
}

}  // namespace mma::diag
