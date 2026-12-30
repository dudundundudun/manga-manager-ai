#include "core/mcp_clients.hpp"

#include "core/diagnostics.hpp"
#include "core/win_paths.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>

#include <tuple>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace mma::core {
namespace {

struct EnvOverrideState {
    bool active = false;
    QString homeDir;
    QString appDataDir;
    QString mcpExePath;
};

QMutex& envMutex() {
    static QMutex m;
    return m;
}

EnvOverrideState& envState() {
    static EnvOverrideState st;
    return st;
}

QString tomlEscape(const QString& value) {
    QString out = value;
    out.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    out.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return QStringLiteral("\"%1\"").arg(out);
}

QString prettyJsonObject(const JsonObject& obj) {
    const QByteArray compact = dumpJsonUtf8(JsonValue(obj));
    const QJsonDocument doc = QJsonDocument::fromJson(compact);
    if (!doc.isNull()) {
        return QString::fromUtf8(doc.toJson(QJsonDocument::Indented));
    }
    return QString::fromUtf8(compact);
}

struct ClientSpec {
    QString id;
    QString name;
    QString kind;
    QString configPath;
    QString parentMarker;
    QString note;
};

std::vector<ClientSpec> buildClientSpecs(const QString& homeArg, const QString& appDataArg) {
    QString home = homeArg.trimmed();
    QString appData = appDataArg.trimmed();

    {
        QMutexLocker lock(&envMutex());
        if (envState().active) {
            if (home.isEmpty()) home = envState().homeDir;
            if (appData.isEmpty()) appData = envState().appDataDir;
        }
    }

    if (home.isEmpty()) {
        home = QDir::homePath();
    }
    home = normalizeWinPath(home);

    if (appData.isEmpty()) {
        const QString envApp = qEnvironmentVariable("APPDATA").trimmed();
        appData = !envApp.isEmpty()
                      ? normalizeWinPath(envApp)
                      : normalizeWinPath(winJoinPath(winJoinPath(home, QStringLiteral("AppData")),
                                                     QStringLiteral("Roaming")));
    } else {
        appData = normalizeWinPath(appData);
    }

    const QString geminiDir = normalizeWinPath(winJoinPath(home, QStringLiteral(".gemini")));
    QString agyCfg = normalizeWinPath(
        winJoinPath(winJoinPath(geminiDir, QStringLiteral("config")), QStringLiteral("mcp_config.json")));
    const QString agyAlt = normalizeWinPath(
        winJoinPath(winJoinPath(geminiDir, QStringLiteral("antigravity")), QStringLiteral("mcp_config.json")));
    if (!QFileInfo::exists(agyCfg) && QFileInfo::exists(agyAlt)) {
        agyCfg = agyAlt;
    }

    const QString codexDir = normalizeWinPath(winJoinPath(home, QStringLiteral(".codex")));
    const QString claudeDir = normalizeWinPath(winJoinPath(appData, QStringLiteral("Claude")));
    const QString cursorDir = normalizeWinPath(winJoinPath(home, QStringLiteral(".cursor")));

    return {
        ClientSpec{
            QStringLiteral("antigravity"),
            QStringLiteral("Google Antigravity"),
            QStringLiteral("json"),
            agyCfg,
            geminiDir,
            QStringLiteral("Прямая работа с вашей библиотекой, графом «Связи» и очередью «Сборка»"),
        },
        ClientSpec{
            QStringLiteral("codex"),
            QStringLiteral("OpenAI Codex"),
            QStringLiteral("toml"),
            normalizeWinPath(winJoinPath(codexDir, QStringLiteral("config.toml"))),
            codexDir,
            QStringLiteral("Подключение через ~/.codex/config.toml (Codex CLI / приложение Codex)"),
        },
        ClientSpec{
            QStringLiteral("claude"),
            QStringLiteral("Claude Desktop"),
            QStringLiteral("json"),
            normalizeWinPath(winJoinPath(claudeDir, QStringLiteral("claude_desktop_config.json"))),
            claudeDir,
            QStringLiteral("Настольное приложение Claude (Anthropic)"),
        },
        ClientSpec{
            QStringLiteral("cursor"),
            QStringLiteral("Cursor"),
            QStringLiteral("json"),
            normalizeWinPath(winJoinPath(cursorDir, QStringLiteral("mcp.json"))),
            cursorDir,
            QStringLiteral("Редактор Cursor с ИИ-агентом"),
        },
    };
}

const QRegularExpression& codexSectionRegex() {
    static const QRegularExpression re(
        QStringLiteral("^\\[mcp_servers\\.(?:manga-manager-ai|\"manga-manager-ai\")\\][ \\t]*\\r?\\n.*?(?=^\\[|\\z)"),
        QRegularExpression::MultilineOption | QRegularExpression::DotMatchesEverythingOption);
    return re;
}

bool isJsonConnected(const QString& path) {
    QFile f(path);
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) {
        return false;
    }
    const auto parsed = parseJson(f.readAll());
    if (!parsed.has_value() || !parsed->isObject()) {
        return false;
    }
    const JsonValue* servers = parsed->asObject().find(QStringLiteral("mcpServers"));
    return servers != nullptr && servers->isObject() &&
           servers->asObject().contains(QString::fromLatin1(kMcpServerKey));
}

bool isTomlConnected(const QString& path) {
    QFile f(path);
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QString text = QString::fromUtf8(f.readAll());
    return codexSectionRegex().match(text).hasMatch();
}

void writeUtf8FileOrThrow(const QString& path, const QByteArray& bytes) {
    const QString parent = QFileInfo(path).absolutePath();
    if (!QDir().mkpath(parent)) {
        throw mma::diag::AppError(
            QStringLiteral("Не удалось создать папку для конфига MCP: %1").arg(parent).toStdString(),
            "OSError");
    }
    QFile out(path);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        throw mma::diag::AppError(
            QStringLiteral("Не удалось записать файл конфигурации %1: %2")
                .arg(QFileInfo(path).fileName(), out.errorString())
                .toStdString(),
            "OSError");
    }
    if (out.write(bytes) != bytes.size()) {
        throw mma::diag::AppError(
            QStringLiteral("Ошибка записи файла конфигурации %1").arg(QFileInfo(path).fileName()).toStdString(),
            "OSError");
    }
    out.close();
}

}  // namespace

ScopedMcpClientsEnv::ScopedMcpClientsEnv(QString homeDir, QString appDataDir, QString mcpExePath) {
    QMutexLocker lock(&envMutex());
    hadPrev_ = envState().active;
    prevHome_ = envState().homeDir;
    prevAppData_ = envState().appDataDir;
    prevExe_ = envState().mcpExePath;

    envState().active = true;
    envState().homeDir = std::move(homeDir);
    envState().appDataDir = std::move(appDataDir);
    envState().mcpExePath = std::move(mcpExePath);
}

ScopedMcpClientsEnv::~ScopedMcpClientsEnv() {
    QMutexLocker lock(&envMutex());
    envState().active = hadPrev_;
    envState().homeDir = prevHome_;
    envState().appDataDir = prevAppData_;
    envState().mcpExePath = prevExe_;
}

bool applyStagedMcpUpdate(const QString& exeDir) {
    QString dir = exeDir.trimmed();
    if (dir.isEmpty()) {
        dir = QCoreApplication::applicationDirPath();
    }
    if (dir.isEmpty()) {
        return false;
    }

    const QString normDir = normalizeWinPath(dir);
    const QString staged = normalizeWinPath(winJoinPath(normDir, QStringLiteral("manga-manager-mcp-new.exe")));
    const QString target = normalizeWinPath(winJoinPath(normDir, QStringLiteral("manga-manager-mcp.exe")));
    if (!QFileInfo(staged).isFile()) {
        return false;
    }

#ifdef Q_OS_WIN
    const std::wstring stagedWide = toWinLongPath(staged).toStdWString();
    const std::wstring targetWide = toWinLongPath(target).toStdWString();
    if (MoveFileExW(stagedWide.c_str(), targetWide.c_str(), MOVEFILE_REPLACE_EXISTING) != 0) {
        return true;
    }
    return false;
#else
    if (QFileInfo::exists(target) && !QFile::remove(target)) {
        return false;
    }
    return QFile::rename(staged, target);
#endif
}

QString resolveNativeMcpExePath(const QString& overrideMcpExe) {
    if (!overrideMcpExe.trimmed().isEmpty()) {
        return normalizeWinPath(overrideMcpExe.trimmed());
    }
    {
        QMutexLocker lock(&envMutex());
        if (envState().active && !envState().mcpExePath.trimmed().isEmpty()) {
            return normalizeWinPath(envState().mcpExePath.trimmed());
        }
    }

    const QString appDir = QCoreApplication::applicationDirPath();
    if (!appDir.isEmpty()) {
        const QString sibling = normalizeWinPath(winJoinPath(appDir, QStringLiteral("manga-manager-mcp.exe")));
        return sibling;
    }
    return QStringLiteral("manga-manager-mcp.exe");
}

JsonObject mcpServerEntry(const QString& overrideMcpExe) {
    JsonObject entry;
    entry.insert(QStringLiteral("command"), resolveNativeMcpExePath(overrideMcpExe));
    entry.insert(QStringLiteral("args"), JsonArray{});
    return entry;
}

QString buildJsonMcpSnippet(const QString& overrideMcpExe) {
    JsonObject servers;
    servers.insert(QString::fromLatin1(kMcpServerKey), JsonValue(mcpServerEntry(overrideMcpExe)));
    JsonObject root;
    root.insert(QStringLiteral("mcpServers"), JsonValue(std::move(servers)));
    return prettyJsonObject(root);
}

QString buildCodexTomlSnippet(const QString& overrideMcpExe) {
    const JsonObject entry = mcpServerEntry(overrideMcpExe);
    const QString cmd = entry.value(QStringLiteral("command")).toString();
    const QStringList argsList = toStringList(entry.value(QStringLiteral("args")));

    QStringList escapedArgs;
    escapedArgs.reserve(argsList.size());
    for (const QString& a : argsList) {
        escapedArgs.push_back(tomlEscape(a));
    }

    QStringList lines;
    lines.push_back(QStringLiteral("[mcp_servers.\"%1\"]").arg(QString::fromLatin1(kMcpServerKey)));
    lines.push_back(QStringLiteral("command = %1").arg(tomlEscape(cmd)));
    lines.push_back(QStringLiteral("args = [%1]").arg(escapedArgs.join(QStringLiteral(", "))));
    return lines.join(QLatin1Char('\n'));
}

bool exportUnslothMcpJson(const QString& filePath,
                          const QString& overrideMcpExe,
                          QString* errorOut) {
    try {
        QString payload = buildJsonMcpSnippet(overrideMcpExe);
        if (!payload.endsWith(QLatin1Char('\n'))) {
            payload.append(QLatin1Char('\n'));
        }
        writeUtf8FileOrThrow(filePath, payload.toUtf8());
        return true;
    } catch (const std::exception& exc) {
        if (errorOut) {
            *errorOut = QString::fromUtf8(exc.what());
        }
        return false;
    }
}

std::vector<MCPClientStatus> detectMcpClients(const QString& homeDir, const QString& appDataDir) {
    const std::vector<ClientSpec> specs = buildClientSpecs(homeDir, appDataDir);
    std::vector<MCPClientStatus> out;
    out.reserve(specs.size());

    for (const ClientSpec& sp : specs) {
        const bool cfgExists = QFileInfo(sp.configPath).isFile();
        const bool markerExists = QFileInfo(sp.parentMarker).isDir();
        const bool installed = cfgExists || markerExists;
        const bool connected = (sp.kind == QLatin1String("json"))
                                   ? isJsonConnected(sp.configPath)
                                   : isTomlConnected(sp.configPath);
        out.push_back(MCPClientStatus{
            sp.id,
            sp.name,
            sp.kind,
            sp.configPath,
            installed,
            connected,
            sp.note,
        });
    }
    return out;
}

MCPClientStatus connectMcpClient(const QString& clientId,
                                 const QString& homeDir,
                                 const QString& appDataDir,
                                 const QString& overrideMcpExe) {
    const std::vector<MCPClientStatus> detected = detectMcpClients(homeDir, appDataDir);
    const MCPClientStatus* target = nullptr;
    for (const MCPClientStatus& st : detected) {
        if (st.id == clientId) {
            target = &st;
            break;
        }
    }
    if (target == nullptr) {
        throw mma::diag::AppError(
            QStringLiteral("Неизвестный клиент MCP: %1").arg(clientId).toStdString(),
            "ValueError");
    }

    const QString cfgPath = target->configPath;

    if (target->kind == QLatin1String("json")) {
        JsonObject rootObj;
        if (QFileInfo(cfgPath).isFile()) {
            QFile f(cfgPath);
            if (!f.open(QIODevice::ReadOnly)) {
                throw mma::diag::AppError(
                    QStringLiteral("Не удалось прочитать файл %1: %2")
                        .arg(QFileInfo(cfgPath).fileName(), f.errorString())
                        .toStdString(),
                    "OSError");
            }
            const QByteArray raw = f.readAll().trimmed();
            if (!raw.isEmpty()) {
                const auto parsed = parseJson(raw);
                if (!parsed.has_value()) {
                    throw mma::diag::AppError(
                        QStringLiteral("Файл конфигурации %1 повреждён (неверный JSON). "
                                       "Скопируйте конфиг вручную.")
                            .arg(QFileInfo(cfgPath).fileName())
                            .toStdString(),
                        "ValueError");
                }
                if (parsed->isObject()) {
                    rootObj = parsed->asObject();
                } else {
                    throw mma::diag::AppError(
                        QStringLiteral("Файл конфигурации %1 должен содержать JSON-объект.")
                            .arg(QFileInfo(cfgPath).fileName())
                            .toStdString(),
                        "ValueError");
                }
            }
        }

        JsonObject servers;
        if (const JsonValue* existingServers = rootObj.find(QStringLiteral("mcpServers"));
            existingServers != nullptr && !existingServers->isNull()) {
            if (!existingServers->isObject()) {
                throw mma::diag::AppError(
                    QStringLiteral("В файле %1 поле mcpServers имеет неожиданный формат.")
                        .arg(QFileInfo(cfgPath).fileName())
                        .toStdString(),
                    "ValueError");
            }
            servers = existingServers->asObject();
        }

        servers.insert(QString::fromLatin1(kMcpServerKey), JsonValue(mcpServerEntry(overrideMcpExe)));
        rootObj.insert(QStringLiteral("mcpServers"), JsonValue(std::move(servers)));

        QString outText = prettyJsonObject(rootObj);
        if (!outText.endsWith(QLatin1Char('\n'))) {
            outText.append(QLatin1Char('\n'));
        }
        writeUtf8FileOrThrow(cfgPath, outText.toUtf8());
    } else {
        const QString snippet = buildCodexTomlSnippet(overrideMcpExe);
        QString existing;
        if (QFileInfo(cfgPath).isFile()) {
            QFile f(cfgPath);
            if (!f.open(QIODevice::ReadOnly)) {
                throw mma::diag::AppError(
                    QStringLiteral("Не удалось прочитать файл %1: %2")
                        .arg(QFileInfo(cfgPath).fileName(), f.errorString())
                        .toStdString(),
                    "OSError");
            }
            existing = QString::fromUtf8(f.readAll());
        }

        QString updated;
        const QRegularExpressionMatch m = codexSectionRegex().match(existing);
        if (m.hasMatch()) {
            const QString prefix = existing.left(m.capturedStart());
            const QString suffix = existing.mid(m.capturedEnd());
            QString mid = snippet + QLatin1Char('\n');
            if (!suffix.isEmpty() && !suffix.startsWith(QLatin1Char('\n'))) {
                mid.append(QLatin1Char('\n'));
            }
            updated = prefix + mid + suffix;
        } else {
            QString trimmed = existing;
            while (trimmed.endsWith(QLatin1Char('\n')) || trimmed.endsWith(QLatin1Char('\r')) ||
                   trimmed.endsWith(QLatin1Char(' ')) || trimmed.endsWith(QLatin1Char('\t'))) {
                trimmed.chop(1);
            }
            const QString sep = trimmed.isEmpty() ? QString() : QStringLiteral("\n\n");
            updated = trimmed + sep + snippet + QLatin1Char('\n');
        }
        writeUtf8FileOrThrow(cfgPath, updated.toUtf8());
    }

    MCPClientStatus result = *target;
    result.installed = true;
    result.connected = true;
    return result;
}

}  // namespace mma::core
