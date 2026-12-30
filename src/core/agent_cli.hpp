#pragma once

#include "core/ai_models.hpp"

#include <QMap>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>

namespace mma::core {

inline constexpr const char* kAgyInstallCmd =
    "irm https://antigravity.google/cli/install.ps1 | iex";

struct CLIAgentInfo {
    QString id;           ///< "codex_cli" | "agy_cli" | "claude_cli" | "gemini_cli"
    QString name;
    QString exePath;      ///< empty if CLI binary not found
    QString desktopApp;   ///< optional desktop launcher (e.g. Antigravity.exe)
    bool available = false;
    QString note;

    bool operator==(const CLIAgentInfo& other) const = default;
};

struct CliDiscoveryEnv {
    QString homeDir;
    QString localAppData;
    std::function<QString(const QString&)> findOnPath;  ///< Optional override for PATH lookup
    std::optional<QStringList> codexPackageRoots;       ///< Optional override for Windows Store registry
    bool skipRegistry = false;
};

/// RAII override for CLI/app discovery paths during tests (never touches real user profile/registry).
class ScopedCliDiscoveryEnv {
public:
    explicit ScopedCliDiscoveryEnv(CliDiscoveryEnv env);
    ~ScopedCliDiscoveryEnv();

    ScopedCliDiscoveryEnv(const ScopedCliDiscoveryEnv&) = delete;
    ScopedCliDiscoveryEnv& operator=(const ScopedCliDiscoveryEnv&) = delete;

private:
    std::optional<CliDiscoveryEnv> previous_;
};

/// RAII override for detectCliAgents() results during unit tests.
class ScopedCliAgentsOverride {
public:
    explicit ScopedCliAgentsOverride(QMap<QString, CLIAgentInfo> agents);
    ~ScopedCliAgentsOverride();

    ScopedCliAgentsOverride(const ScopedCliAgentsOverride&) = delete;
    ScopedCliAgentsOverride& operator=(const ScopedCliAgentsOverride&) = delete;

private:
    std::optional<QMap<QString, CLIAgentInfo>> previous_;
};

/// Auto-detect installed CLI agents (Codex, Antigravity agy, Claude Code, Gemini CLI) & Antigravity app.
QMap<QString, CLIAgentInfo> detectCliAgents();

/// Locate installed Unsloth Studio Desktop executable on Windows (empty if absent).
QString findUnslothStudioApp();

struct ExternalLaunchSpec {
    QString program;
    QStringList args;
    bool newConsole = false;

    bool operator==(const ExternalLaunchSpec& other) const = default;
};

/// Build the official PowerShell command spec for installing Google Antigravity CLI (agy).
ExternalLaunchSpec buildAgyCliInstallerSpec();

/// RAII override for launchDesktopApp / launchAgyCliInstaller so tests verify invocations without executing them.
class ScopedExternalLauncher {
public:
    using Handler = std::function<bool(const ExternalLaunchSpec&)>;

    explicit ScopedExternalLauncher(Handler handler);
    ~ScopedExternalLauncher();

    ScopedExternalLauncher(const ScopedExternalLauncher&) = delete;
    ScopedExternalLauncher& operator=(const ScopedExternalLauncher&) = delete;

private:
    Handler previous_;
};

/// Launch an installed desktop AI application (e.g. Antigravity.exe or unsloth-studio.exe).
bool launchDesktopApp(const QString& exePath);

/// Launch PowerShell window running the official Google Antigravity CLI installer (`kAgyInstallCmd`).
bool launchAgyCliInstaller();

struct CliSubprocessRequest {
    QStringList args;       ///< args[0] = executable path, args[1..] = CLI arguments
    QString stdinText;
    QString workingDir;
    int timeoutMs = 240000;
};

struct CliSubprocessResult {
    int exitCode = -1;
    QString stdoutText;
    QString stderrText;
};

/// RAII override for running CLI subprocesses cleanly in unit tests.
class ScopedCliSubprocessRunner {
public:
    using Runner = std::function<CliSubprocessResult(const CliSubprocessRequest&,
                                                     const std::function<void()>&)>;

    explicit ScopedCliSubprocessRunner(Runner runner);
    ~ScopedCliSubprocessRunner();

    ScopedCliSubprocessRunner(const ScopedCliSubprocessRunner&) = delete;
    ScopedCliSubprocessRunner& operator=(const ScopedCliSubprocessRunner&) = delete;

private:
    Runner previous_;
};

/// Run a CLI agent subprocess without console flash, supporting cancellation and timeout.
CliSubprocessResult runCliSubprocessCancellable(const CliSubprocessRequest& req,
                                                const std::function<void()>& check = {});

/// Execute a non-interactive read-only prompt in Codex, Antigravity (agy), Claude, or Gemini CLI
/// inside an isolated empty temporary working directory.
QString runCliAgentPrompt(const QString& agentId,
                          const QString& systemPrompt,
                          const QString& userPayload,
                          bool webSearch = true,
                          int timeoutMs = 240000,
                          const std::function<void()>& check = {});

}  // namespace mma::core
