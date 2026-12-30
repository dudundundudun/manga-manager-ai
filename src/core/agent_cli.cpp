#include "core/agent_cli.hpp"

#include "core/diagnostics.hpp"
#include "core/win_paths.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>

#include <algorithm>
#include <utility>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace mma::core {
namespace {

QMutex& cliHooksMutex() {
    static QMutex mutex;
    return mutex;
}

std::optional<CliDiscoveryEnv>& discoveryEnvStorage() {
    static std::optional<CliDiscoveryEnv> env;
    return env;
}

std::optional<QMap<QString, CLIAgentInfo>>& agentsOverrideStorage() {
    static std::optional<QMap<QString, CLIAgentInfo>> agents;
    return agents;
}

ScopedExternalLauncher::Handler& launcherHookStorage() {
    static ScopedExternalLauncher::Handler handler;
    return handler;
}

ScopedCliSubprocessRunner::Runner& subprocessHookStorage() {
    static ScopedCliSubprocessRunner::Runner runner;
    return runner;
}

void runCheck(const std::function<void()>& check) {
    if (check) {
        check();
    }
}

std::optional<CliDiscoveryEnv> currentDiscoveryEnv() {
    QMutexLocker lock(&cliHooksMutex());
    return discoveryEnvStorage();
}

QString effectiveHome(const std::optional<CliDiscoveryEnv>& env) {
    if (env.has_value() && !env->homeDir.trimmed().isEmpty()) {
        return normalizeWinPath(env->homeDir.trimmed());
    }
    return effectiveModelHomeDir();
}

QString effectiveLocalAppData(const std::optional<CliDiscoveryEnv>& env) {
    if (env.has_value() && !env->localAppData.trimmed().isEmpty()) {
        return normalizeWinPath(env->localAppData.trimmed());
    }
    const QString fromEnv = qEnvironmentVariable("LOCALAPPDATA").trimmed();
    if (!fromEnv.isEmpty() && !env.has_value()) {
        return normalizeWinPath(fromEnv);
    }
    return normalizeWinPath(effectiveHome(env) + QStringLiteral("\\AppData\\Local"));
}

QString findExeOnPath(const QString& name, const std::optional<CliDiscoveryEnv>& env) {
    if (env.has_value()) {
        if (env->findOnPath) {
            return env->findOnPath(name);
        }
        return {};
    }
    return QStandardPaths::findExecutable(name);
}

QStringList queryCodexStorePackageRoots(const std::optional<CliDiscoveryEnv>& env) {
    if (env.has_value()) {
        if (env->codexPackageRoots.has_value()) {
            return *env->codexPackageRoots;
        }
        if (env->skipRegistry) {
            return {};
        }
    }
#ifdef Q_OS_WIN
    QStringList roots;
    HKEY baseKey = nullptr;
    const wchar_t* regPath =
        L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\Repository\\Packages";
    if (RegOpenKeyExW(HKEY_CURRENT_USER, regPath, 0, KEY_READ, &baseKey) != ERROR_SUCCESS) {
        return roots;
    }

    DWORD index = 0;
    wchar_t subName[512];
    while (true) {
        DWORD nameLen = static_cast<DWORD>(std::size(subName));
        const LONG rc = RegEnumKeyExW(baseKey, index++, subName, &nameLen,
                                      nullptr, nullptr, nullptr, nullptr);
        if (rc != ERROR_SUCCESS) {
            break;
        }
        const QString sub = QString::fromWCharArray(subName, static_cast<int>(nameLen));
        if (!sub.startsWith(QStringLiteral("OpenAI.Codex_"))) {
            continue;
        }
        HKEY subKey = nullptr;
        if (RegOpenKeyExW(baseKey, subName, 0, KEY_READ, &subKey) == ERROR_SUCCESS) {
            DWORD type = 0;
            DWORD bytes = 0;
            if (RegQueryValueExW(subKey, L"PackageRootFolder", nullptr, &type, nullptr, &bytes) ==
                    ERROR_SUCCESS &&
                (type == REG_SZ || type == REG_EXPAND_SZ) && bytes > 0 && bytes < 32768) {
                std::wstring buf(bytes / sizeof(wchar_t) + 1, L'\0');
                DWORD outBytes = static_cast<DWORD>(buf.size() * sizeof(wchar_t));
                if (RegQueryValueExW(subKey, L"PackageRootFolder", nullptr, &type,
                                     reinterpret_cast<LPBYTE>(buf.data()), &outBytes) == ERROR_SUCCESS) {
                    const QString root = QString::fromWCharArray(buf.c_str()).trimmed();
                    if (!root.isEmpty()) {
                        roots.append(normalizeWinPath(root));
                    }
                }
            }
            RegCloseKey(subKey);
        }
    }
    RegCloseKey(baseKey);
    return roots;
#else
    return {};
#endif
}

QString findCodexExe(const std::optional<CliDiscoveryEnv>& env) {
    const QString onPath = findExeOnPath(QStringLiteral("codex"), env);
    if (!onPath.isEmpty()) {
        return normalizeWinPath(QFileInfo(onPath).canonicalFilePath().isEmpty()
                                    ? onPath
                                    : QFileInfo(onPath).canonicalFilePath());
    }
    QStringList candidates;
    for (const QString& root : queryCodexStorePackageRoots(env)) {
        const QString p = normalizeWinPath(root + QStringLiteral("\\app\\resources\\codex.exe"));
        if (QFileInfo(p).isFile()) {
            candidates.append(p);
        }
    }
    if (!candidates.isEmpty()) {
        std::sort(candidates.begin(), candidates.end(), std::greater<QString>());
        return candidates.front();
    }
    return {};
}

QPair<QString, QString> findAgyCliAndApp(const std::optional<CliDiscoveryEnv>& env) {
    const QString home = effectiveHome(env);
    const QString local = effectiveLocalAppData(env);

    QString cli = findExeOnPath(QStringLiteral("agy"), env);
    if (cli.isEmpty()) {
        const QStringList cliCandidates = {
            local + QStringLiteral("\\antigravity\\agy.exe"),
            local + QStringLiteral("\\Antigravity\\agy.exe"),
            local + QStringLiteral("\\Programs\\Antigravity CLI\\agy.exe"),
            local + QStringLiteral("\\Programs\\Antigravity\\bin\\agy.exe"),
            local + QStringLiteral("\\Programs\\Antigravity\\resources\\bin\\agy.exe"),
            home + QStringLiteral("\\.local\\bin\\agy.exe"),
            home + QStringLiteral("\\.gemini\\antigravity-cli\\agy.exe"),
        };
        for (const QString& cand : cliCandidates) {
            const QString normPath = normalizeWinPath(cand);
            if (QFileInfo(normPath).isFile()) {
                cli = normPath;
                break;
            }
        }
    }

    QString app;
    const QStringList appCandidates = {
        local + QStringLiteral("\\Programs\\Antigravity\\Antigravity.exe"),
        local + QStringLiteral("\\Programs\\Antigravity IDE\\Antigravity IDE.exe"),
    };
    for (const QString& cand : appCandidates) {
        const QString normPath = normalizeWinPath(cand);
        if (QFileInfo(normPath).isFile()) {
            app = normPath;
            break;
        }
    }
    return {cli, app};
}

QString lastNonEmptyLine(const QString& text, int maxChars = 200) {
    const QStringList lines = text.trimmed().split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    if (lines.isEmpty()) {
        return {};
    }
    return lines.last().trimmed().left(maxChars);
}

bool executeExternalLaunch(const ExternalLaunchSpec& spec) {
    ScopedExternalLauncher::Handler hook;
    {
        QMutexLocker lock(&cliHooksMutex());
        hook = launcherHookStorage();
    }
    if (hook) {
        return hook(spec);
    }

    QProcess proc;
    proc.setProgram(spec.program);
    proc.setArguments(spec.args);
#ifdef Q_OS_WIN
    if (spec.newConsole) {
        proc.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) {
            args->flags |= CREATE_NEW_CONSOLE;
        });
    }
#endif
    return proc.startDetached();
}

}  // namespace

ScopedCliDiscoveryEnv::ScopedCliDiscoveryEnv(CliDiscoveryEnv env) {
    QMutexLocker lock(&cliHooksMutex());
    previous_ = std::move(discoveryEnvStorage());
    discoveryEnvStorage() = std::move(env);
}

ScopedCliDiscoveryEnv::~ScopedCliDiscoveryEnv() {
    QMutexLocker lock(&cliHooksMutex());
    discoveryEnvStorage() = std::move(previous_);
}

ScopedCliAgentsOverride::ScopedCliAgentsOverride(QMap<QString, CLIAgentInfo> agents) {
    QMutexLocker lock(&cliHooksMutex());
    previous_ = std::move(agentsOverrideStorage());
    agentsOverrideStorage() = std::move(agents);
}

ScopedCliAgentsOverride::~ScopedCliAgentsOverride() {
    QMutexLocker lock(&cliHooksMutex());
    agentsOverrideStorage() = std::move(previous_);
}

ScopedExternalLauncher::ScopedExternalLauncher(Handler handler) {
    QMutexLocker lock(&cliHooksMutex());
    previous_ = std::move(launcherHookStorage());
    launcherHookStorage() = std::move(handler);
}

ScopedExternalLauncher::~ScopedExternalLauncher() {
    QMutexLocker lock(&cliHooksMutex());
    launcherHookStorage() = std::move(previous_);
}

ScopedCliSubprocessRunner::ScopedCliSubprocessRunner(Runner runner) {
    QMutexLocker lock(&cliHooksMutex());
    previous_ = std::move(subprocessHookStorage());
    subprocessHookStorage() = std::move(runner);
}

ScopedCliSubprocessRunner::~ScopedCliSubprocessRunner() {
    QMutexLocker lock(&cliHooksMutex());
    subprocessHookStorage() = std::move(previous_);
}

QMap<QString, CLIAgentInfo> detectCliAgents() {
    {
        QMutexLocker lock(&cliHooksMutex());
        if (agentsOverrideStorage().has_value()) {
            return *agentsOverrideStorage();
        }
    }

    const auto env = currentDiscoveryEnv();
    const QString codexExe = findCodexExe(env);
    const auto [agyCli, agyApp] = findAgyCliAndApp(env);
    const QString claudeExe = findExeOnPath(QStringLiteral("claude"), env);
    const QString geminiExe = findExeOnPath(QStringLiteral("gemini"), env);

    QMap<QString, CLIAgentInfo> result;
    result.insert(QStringLiteral("codex_cli"), CLIAgentInfo{
        QStringLiteral("codex_cli"),
        QStringLiteral("OpenAI Codex"),
        codexExe,
        {},
        !codexExe.isEmpty(),
        !codexExe.isEmpty()
            ? QStringLiteral("Готов к автозапуску в 1 клик (использует ваш вход в Codex, без API-ключа)")
            : QStringLiteral("Установите приложение OpenAI Codex или Codex CLI"),
    });
    result.insert(QStringLiteral("agy_cli"), CLIAgentInfo{
        QStringLiteral("agy_cli"),
        QStringLiteral("Google Antigravity"),
        agyCli,
        agyApp,
        !agyCli.isEmpty(),
        !agyCli.isEmpty()
            ? QStringLiteral("Готов к автозапуску в 1 клик через agy CLI (без API-ключа)")
            : (!agyApp.isEmpty()
                   ? QStringLiteral("Приложение Antigravity найдено. Установите agy CLI для полностью автоматического ответа прямо в программу")
                   : QStringLiteral("Установите Antigravity CLI (agy)")),
    });
    result.insert(QStringLiteral("claude_cli"), CLIAgentInfo{
        QStringLiteral("claude_cli"),
        QStringLiteral("Claude Code CLI"),
        claudeExe,
        {},
        !claudeExe.isEmpty(),
        !claudeExe.isEmpty() ? QStringLiteral("Готов к запуску в 1 клик")
                             : QStringLiteral("Не установлен"),
    });
    result.insert(QStringLiteral("gemini_cli"), CLIAgentInfo{
        QStringLiteral("gemini_cli"),
        QStringLiteral("Gemini CLI"),
        geminiExe,
        {},
        !geminiExe.isEmpty(),
        !geminiExe.isEmpty() ? QStringLiteral("Готов к запуску в 1 клик")
                             : QStringLiteral("Не установлен"),
    });
    return result;
}

QString findUnslothStudioApp() {
    const auto env = currentDiscoveryEnv();
    const QString local = effectiveLocalAppData(env);
    const QStringList candidates = {
        local + QStringLiteral("\\Unsloth Studio (Desktop)\\unsloth-studio.exe"),
        local + QStringLiteral("\\Unsloth Studio\\unsloth-studio.exe"),
        local + QStringLiteral("\\Programs\\Unsloth Studio\\unsloth-studio.exe"),
    };
    for (const QString& cand : candidates) {
        const QString normPath = normalizeWinPath(cand);
        if (QFileInfo(normPath).isFile()) {
            return normPath;
        }
    }
    return {};
}

ExternalLaunchSpec buildAgyCliInstallerSpec() {
    const QString script = QStringLiteral(
        "Write-Host 'Установка Google Antigravity CLI (agy)...' -ForegroundColor Cyan; "
        "%1; "
        "Write-Host ''; "
        "Write-Host 'Готово! Теперь выполните команду agy один раз для входа в аккаунт Google, затем перезапустите Manga Manager AI.' -ForegroundColor Green")
        .arg(QString::fromLatin1(kAgyInstallCmd));
    return ExternalLaunchSpec{
        QStringLiteral("powershell.exe"),
        {QStringLiteral("-NoExit"), QStringLiteral("-ExecutionPolicy"), QStringLiteral("Bypass"),
         QStringLiteral("-Command"), script},
        true,
    };
}

bool launchDesktopApp(const QString& exePath) {
    if (exePath.trimmed().isEmpty() || !QFileInfo(exePath).isFile()) {
        return false;
    }
    return executeExternalLaunch(ExternalLaunchSpec{normalizeWinPath(exePath), {}, false});
}

bool launchAgyCliInstaller() {
#ifdef Q_OS_WIN
    return executeExternalLaunch(buildAgyCliInstallerSpec());
#else
    return false;
#endif
}

CliSubprocessResult runCliSubprocessCancellable(const CliSubprocessRequest& req,
                                                const std::function<void()>& check) {
    runCheck(check);

    ScopedCliSubprocessRunner::Runner hook;
    {
        QMutexLocker lock(&cliHooksMutex());
        hook = subprocessHookStorage();
    }
    if (hook) {
        return hook(req, check);
    }

    if (req.args.isEmpty()) {
        throw ModelError(QStringLiteral("Не указана команда запуска CLI-агента."));
    }

    QProcess proc;
    proc.setProgram(req.args.front());
    proc.setArguments(req.args.mid(1));
    if (!req.workingDir.isEmpty()) {
        proc.setWorkingDirectory(req.workingDir);
    }
#ifdef Q_OS_WIN
    proc.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) {
        args->flags |= CREATE_NO_WINDOW;
    });
#endif

    proc.start(QIODevice::ReadWrite);
    if (!proc.waitForStarted(5000)) {
        throw ModelError(QStringLiteral("Не удалось запустить внешний CLI-агент: %1")
                             .arg(proc.errorString()));
    }

    auto stopProc = [&]() {
        if (proc.state() != QProcess::NotRunning) {
            proc.terminate();
            if (!proc.waitForFinished(2000) && proc.state() != QProcess::NotRunning) {
                proc.kill();
                proc.waitForFinished(3000);
            }
        }
    };

    try {
        const QByteArray stdinBytes = req.stdinText.toUtf8();
        if (!stdinBytes.isEmpty()) {
            proc.write(stdinBytes);
            proc.waitForBytesWritten(5000);
        }
        proc.closeWriteChannel();

        QByteArray stdoutBuf;
        QByteArray stderrBuf;
        QElapsedTimer timer;
        timer.start();
        while (proc.state() != QProcess::NotRunning) {
            runCheck(check);
            if (timer.elapsed() >= req.timeoutMs) {
                throw ModelError(QStringLiteral("Истекло время ожидания ответа от внешнего агента."));
            }
            if (proc.waitForReadyRead(50)) {
                stdoutBuf.append(proc.readAllStandardOutput());
                stderrBuf.append(proc.readAllStandardError());
            } else {
                stdoutBuf.append(proc.readAllStandardOutput());
                stderrBuf.append(proc.readAllStandardError());
            }
        }
        stdoutBuf.append(proc.readAllStandardOutput());
        stderrBuf.append(proc.readAllStandardError());
        return CliSubprocessResult{
            proc.exitCode(),
            QString::fromUtf8(stdoutBuf),
            QString::fromUtf8(stderrBuf),
        };
    } catch (...) {
        stopProc();
        throw;
    }
}

QString runCliAgentPrompt(const QString& agentId,
                          const QString& systemPrompt,
                          const QString& userPayload,
                          bool webSearch,
                          int timeoutMs,
                          const std::function<void()>& check) {
    const QMap<QString, CLIAgentInfo> agents = detectCliAgents();
    const auto it = agents.constFind(agentId);
    if (it == agents.constEnd() || !it->available) {
        if (agentId == QStringLiteral("agy_cli")) {
            throw ModelError(QStringLiteral(
                "Не найден Antigravity CLI (agy).\n"
                "Нажмите «Установить agy CLI» в Настройках → ИИ и агенты (или в этом окне), "
                "войдите в аккаунт Google один раз — и Antigravity начнёт отвечать прямо в программу в 1 клик."));
        }
        if (agentId == QStringLiteral("codex_cli")) {
            throw ModelError(QStringLiteral(
                "Не найден OpenAI Codex CLI (codex.exe).\n"
                "Установите приложение OpenAI Codex из Microsoft Store или Codex CLI."));
        }
        throw ModelError(
            QStringLiteral("Внешний CLI-агент %1 не найден на этом компьютере.").arg(agentId));
    }

    const QString fullPrompt = QStringLiteral(
        "%1\n\n"
        "IMPORTANT: Return ONLY the raw JSON object described above with no extra commentary.\n\n"
        "INPUT DATA:\n%2")
        .arg(systemPrompt.trimmed(), userPayload);

    QTemporaryDir tmpDir(QDir::tempPath() + QStringLiteral("/mma-cli-agent-XXXXXX"));
    if (!tmpDir.isValid()) {
        throw ModelError(QStringLiteral("Не удалось создать изолированную временную папку для CLI-агента."));
    }
    const QString cwd = normalizeWinPath(tmpDir.path());
    const QString outFile = normalizeWinPath(winJoinPath(cwd, QStringLiteral("last_message.txt")));

    if (agentId == QStringLiteral("codex_cli")) {
        QStringList args = {
            it->exePath,
            QStringLiteral("exec"),
            QStringLiteral("--sandbox"), QStringLiteral("read-only"),
            QStringLiteral("--skip-git-repo-check"),
            QStringLiteral("--ephemeral"),
            QStringLiteral("-c"), QStringLiteral("approval_policy=\"never\""),
            QStringLiteral("-C"), cwd,
            QStringLiteral("-o"), outFile,
        };
        if (webSearch) {
            args.append(QStringLiteral("--web-search"));
            args.append(QStringLiteral("live"));
        }
        args.append(QStringLiteral("-"));

        mma::diag::info(QStringLiteral("Запуск OpenAI Codex CLI | web_search=%1")
                            .arg(webSearch ? QStringLiteral("true") : QStringLiteral("false")));
        const CliSubprocessResult res = runCliSubprocessCancellable(
            CliSubprocessRequest{args, fullPrompt, cwd, timeoutMs}, check);
        if (QFileInfo(outFile).isFile()) {
            QFile f(outFile);
            if (f.open(QIODevice::ReadOnly)) {
                const QString reply = QString::fromUtf8(f.readAll()).trimmed();
                if (!reply.isEmpty()) {
                    return reply;
                }
            }
        }
        if (res.exitCode != 0) {
            QString tail = lastNonEmptyLine(!res.stderrText.trimmed().isEmpty()
                                                ? res.stderrText
                                                : res.stdoutText);
            if (tail.isEmpty()) {
                tail = QStringLiteral("код выхода %1").arg(res.exitCode);
            }
            throw ModelError(QStringLiteral(
                "Codex не смог выполнить запрос (%1). Проверьте, что вы вошли в аккаунт Codex и включён VPN.")
                                 .arg(tail));
        }
        return res.stdoutText.trimmed();
    }

    if (agentId == QStringLiteral("agy_cli")) {
        const QStringList args = {
            it->exePath,
            QStringLiteral("-p"),
            QStringLiteral("%1\nRead the JSON data from stdin and return ONLY the requested JSON object.")
                .arg(systemPrompt.trimmed()),
        };
        mma::diag::info(QStringLiteral("Запуск Google Antigravity CLI (agy)"));
        const CliSubprocessResult res = runCliSubprocessCancellable(
            CliSubprocessRequest{args, userPayload, cwd, timeoutMs}, check);
        if (res.exitCode != 0 && res.stdoutText.trimmed().isEmpty()) {
            QString tail = lastNonEmptyLine(res.stderrText);
            if (tail.isEmpty()) {
                tail = QStringLiteral("код выхода %1").arg(res.exitCode);
            }
            throw ModelError(QStringLiteral(
                "Antigravity CLI (agy) вернул ошибку (%1). Убедитесь, что вы вошли в аккаунт командой `agy`.")
                                 .arg(tail));
        }
        return res.stdoutText.trimmed();
    }

    if (agentId == QStringLiteral("claude_cli")) {
        const QStringList args = {
            it->exePath,
            QStringLiteral("-p"),
            QStringLiteral("%1\nRead the JSON data from stdin and return ONLY the requested JSON object.")
                .arg(systemPrompt.trimmed()),
            QStringLiteral("--output-format"), QStringLiteral("text"),
        };
        mma::diag::info(QStringLiteral("Запуск Claude Code CLI"));
        const CliSubprocessResult res = runCliSubprocessCancellable(
            CliSubprocessRequest{args, userPayload, cwd, timeoutMs}, check);
        if (res.exitCode != 0 && res.stdoutText.trimmed().isEmpty()) {
            throw ModelError(QStringLiteral("Claude CLI вернул ошибку (код %1).").arg(res.exitCode));
        }
        return res.stdoutText.trimmed();
    }

    if (agentId == QStringLiteral("gemini_cli")) {
        const QStringList args = {
            it->exePath,
            QStringLiteral("-p"),
            QStringLiteral("%1\nRead the JSON data from stdin and return ONLY the requested JSON object.")
                .arg(systemPrompt.trimmed()),
        };
        mma::diag::info(QStringLiteral("Запуск Gemini CLI"));
        const CliSubprocessResult res = runCliSubprocessCancellable(
            CliSubprocessRequest{args, userPayload, cwd, timeoutMs}, check);
        if (res.exitCode != 0 && res.stdoutText.trimmed().isEmpty()) {
            throw ModelError(QStringLiteral("Gemini CLI вернул ошибку (код %1).").arg(res.exitCode));
        }
        return res.stdoutText.trimmed();
    }

    throw ModelError(QStringLiteral("Неподдерживаемый агент: %1").arg(agentId));
}

}  // namespace mma::core
