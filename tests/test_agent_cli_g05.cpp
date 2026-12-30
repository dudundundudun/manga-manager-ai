#include "core/agent_cli.hpp"
#include "core/ai_cluster.hpp"
#include "core/win_paths.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest>

#include <vector>

using namespace mma::core;

namespace {

void writeTextFile(const QString& path, const QByteArray& content = "stub") {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Truncate), qPrintable(path));
    QCOMPARE(f.write(content), qint64(content.size()));
    f.close();
}

}  // namespace

class TestAgentCliG05 : public QObject {
    Q_OBJECT

private slots:
    void discovery_codex_antigravity_and_unsloth_in_isolated_temp_env();
    void codex_and_antigravity_args_isolated_cwd_reply_and_errors();
    void cancellation_and_real_subprocess_timeout_guard();
    void agy_installer_and_desktop_launcher_verified_via_mock();
};

void TestAgentCliG05::discovery_codex_antigravity_and_unsloth_in_isolated_temp_env() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString home = normalizeWinPath(tmp.path() + QStringLiteral("/home"));
    const QString localApp = normalizeWinPath(tmp.path() + QStringLiteral("/localappdata"));
    const QString pkgOld = normalizeWinPath(tmp.path() + QStringLiteral("/pkgs/OpenAI.Codex_1.0.0"));
    const QString pkgNew = normalizeWinPath(tmp.path() + QStringLiteral("/pkgs/OpenAI.Codex_2.4.0"));

    const QString codexOld = pkgOld + QStringLiteral("\\app\\resources\\codex.exe");
    const QString codexNew = pkgNew + QStringLiteral("\\app\\resources\\codex.exe");
    const QString agyCli = localApp + QStringLiteral("\\Programs\\Antigravity\\bin\\agy.exe");
    const QString agyApp = localApp + QStringLiteral("\\Programs\\Antigravity\\Antigravity.exe");
    const QString unslothApp = localApp + QStringLiteral("\\Unsloth Studio (Desktop)\\unsloth-studio.exe");
    const QString gguf = home + QStringLiteral("\\.lmstudio\\models\\Qwen-27B-Q4.gguf");
    const QString llamaExe = home + QStringLiteral("\\.unsloth\\llama.cpp\\build\\bin\\Release\\llama-server.exe");

    writeTextFile(codexOld);
    writeTextFile(codexNew);
    writeTextFile(agyCli);
    writeTextFile(agyApp);
    writeTextFile(unslothApp);
    writeTextFile(gguf, "GGUF qwen 27b");
    writeTextFile(llamaExe);

    ScopedModelHomeOverride homeGuard(home);
    CliDiscoveryEnv env;
    env.homeDir = home;
    env.localAppData = localApp;
    env.codexPackageRoots = QStringList{pkgOld, pkgNew};
    env.skipRegistry = true;
    ScopedCliDiscoveryEnv cliGuard(env);

    const QMap<QString, CLIAgentInfo> agents = detectCliAgents();
    QVERIFY(agents.value(QStringLiteral("codex_cli")).available);
    // Must prefer newest package version lexicographically!
    QVERIFY(winPathsEqual(agents.value(QStringLiteral("codex_cli")).exePath, codexNew));

    QVERIFY(agents.value(QStringLiteral("agy_cli")).available);
    QVERIFY(winPathsEqual(agents.value(QStringLiteral("agy_cli")).exePath, agyCli));
    QVERIFY(winPathsEqual(agents.value(QStringLiteral("agy_cli")).desktopApp, agyApp));

    QVERIFY(!agents.value(QStringLiteral("claude_cli")).available);
    QVERIFY(!agents.value(QStringLiteral("gemini_cli")).available);

    QVERIFY(winPathsEqual(findUnslothStudioApp(), unslothApp));

    const UnslothLocalStatus us = detectUnslothLocal();
    QVERIFY(us.studioInstalled());
    QVERIFY(us.ggufReady());
    QCOMPARE(us.preferredMode(), QStringLiteral("gguf"));
    QVERIFY(winPathsEqual(us.defaultGgufPath, gguf));

    // When Studio API key is set, preferredMode switches to unsloth_studio.
    JsonObject savedAi;
    savedAi.insert(QStringLiteral("unsloth_api_key"), QStringLiteral("sk-unsloth-123"));
    const UnslothLocalStatus usKey = detectUnslothLocal(savedAi);
    QCOMPARE(usKey.preferredMode(), QStringLiteral("unsloth_studio"));
}

void TestAgentCliG05::codex_and_antigravity_args_isolated_cwd_reply_and_errors() {
    QMap<QString, CLIAgentInfo> fakeAgents;
    fakeAgents.insert(QStringLiteral("codex_cli"),
                      {QStringLiteral("codex_cli"), QStringLiteral("OpenAI Codex"),
                       QStringLiteral("C:\\fake\\codex.exe"), {}, true, {}});
    fakeAgents.insert(QStringLiteral("agy_cli"),
                      {QStringLiteral("agy_cli"), QStringLiteral("Google Antigravity"),
                       QStringLiteral("C:\\fake\\agy.exe"), {}, true, {}});
    fakeAgents.insert(QStringLiteral("claude_cli"),
                      {QStringLiteral("claude_cli"), QStringLiteral("Claude Code CLI"),
                       {}, {}, false, {}});
    fakeAgents.insert(QStringLiteral("gemini_cli"),
                      {QStringLiteral("gemini_cli"), QStringLiteral("Gemini CLI"),
                       {}, {}, false, {}});
    ScopedCliAgentsOverride agentsGuard(fakeAgents);

    std::vector<CliSubprocessRequest> seenReqs;
    QStringList observedCwds;
    bool allCwdsExistedAndEmpty = true;
    bool outFileOpened = true;

    ScopedCliSubprocessRunner runnerGuard(
        [&](const CliSubprocessRequest& req, const std::function<void()>& check) -> CliSubprocessResult {
            if (check) check();
            seenReqs.push_back(req);
            observedCwds.append(req.workingDir);
            // Working directory must exist, be isolated and empty before output file is written!
            if (!QDir(req.workingDir).exists() ||
                !QDir(req.workingDir).entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty()) {
                allCwdsExistedAndEmpty = false;
            }

            const int outIdx = req.args.indexOf(QStringLiteral("-o"));
            if (outIdx >= 0 && outIdx + 1 < req.args.size()) {
                const QString outPath = req.args[outIdx + 1];
                QFile f(outPath);
                if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                    outFileOpened = false;
                    return CliSubprocessResult{1, {}, QStringLiteral("cannot open outFile")};
                }
                f.write("{\"source\":\"codex\",\"order\":[1,2]}");
                f.close();
                return CliSubprocessResult{0, {}, {}};
            }
            return CliSubprocessResult{0, QStringLiteral("{\"source\":\"agy\",\"order\":[2,1]}"), {}};
        });

    // 1) Codex via ChatSession("cli_agent", "codex_cli", webSearch=true)
    {
        ChatSession s = ChatSession::open(
            AIEndpoint{QStringLiteral("cli_agent"), QStringLiteral("codex_cli"), {}, {}, true});
        const QString reply = s.send({
            {QStringLiteral("system"), QStringLiteral("Order chapters")},
            {QStringLiteral("user"), QStringLiteral("{\"chapters\":[1,2]}")},
        });
        const JsonObject obj = extractAiJsonObject(reply);
        QCOMPARE(obj.value(QStringLiteral("source")).toString(), QStringLiteral("codex"));
    }

    // 2) Antigravity agy via ChatSession("cli_agent", "agy_cli")
    {
        ChatSession s = ChatSession::open(
            AIEndpoint{QStringLiteral("cli_agent"), QStringLiteral("agy_cli"), {}, {}, false});
        const QString reply = s.send({
            {QStringLiteral("system"), QStringLiteral("Order chapters")},
            {QStringLiteral("user"), QStringLiteral("{\"chapters\":[1,2]}")},
        });
        const JsonObject obj = extractAiJsonObject(reply);
        QCOMPARE(obj.value(QStringLiteral("source")).toString(), QStringLiteral("agy"));
    }

    QVERIFY(allCwdsExistedAndEmpty);
    QVERIFY(outFileOpened);
    QCOMPARE(static_cast<int>(seenReqs.size()), 2);
    // Verify Codex args
    QVERIFY(seenReqs[0].args.contains(QStringLiteral("exec")));
    QVERIFY(seenReqs[0].args.contains(QStringLiteral("--sandbox")));
    QVERIFY(seenReqs[0].args.contains(QStringLiteral("read-only")));
    QVERIFY(seenReqs[0].args.contains(QStringLiteral("--skip-git-repo-check")));
    QVERIFY(seenReqs[0].args.contains(QStringLiteral("--ephemeral")));
    QVERIFY(seenReqs[0].args.contains(QStringLiteral("--web-search")));
    QVERIFY(seenReqs[0].args.contains(QStringLiteral("live")));
    QCOMPARE(seenReqs[0].args.last(), QStringLiteral("-"));
    // Verify agy args
    QVERIFY(seenReqs[1].args.contains(QStringLiteral("-p")));
    QCOMPARE(seenReqs[1].stdinText, QStringLiteral("{\"chapters\":[1,2]}"));

    // Isolated temporary working dirs must be cleaned up automatically after exit!
    for (const QString& cwd : observedCwds) {
        QVERIFY2(!QDir(cwd).exists(), qPrintable(cwd));
    }

    // 3) Unavailable agent error message
    bool threwMissing = false;
    try {
        (void)runCliAgentPrompt(QStringLiteral("claude_cli"), QStringLiteral("sys"), QStringLiteral("{}"));
    } catch (const ModelError& exc) {
        threwMissing = QString::fromUtf8(exc.what()).contains(QStringLiteral("claude_cli"));
    }
    QVERIFY(threwMissing);

    // 4) Non-zero exit code surfaces readable error
    ScopedCliSubprocessRunner failRunner(
        [](const CliSubprocessRequest&, const std::function<void()>&) -> CliSubprocessResult {
            return CliSubprocessResult{1, {}, QStringLiteral("Authentication required")};
        });
    bool threwAgyFail = false;
    try {
        (void)runCliAgentPrompt(QStringLiteral("agy_cli"), QStringLiteral("sys"), QStringLiteral("{}"));
    } catch (const ModelError& exc) {
        const QString msg = QString::fromUtf8(exc.what());
        threwAgyFail = msg.contains(QStringLiteral("Authentication required")) &&
                       msg.contains(QStringLiteral("agy"));
    }
    QVERIFY(threwAgyFail);
}

void TestAgentCliG05::cancellation_and_real_subprocess_timeout_guard() {
    QMap<QString, CLIAgentInfo> fakeAgents;
    fakeAgents.insert(QStringLiteral("agy_cli"),
                      {QStringLiteral("agy_cli"), QStringLiteral("Google Antigravity"),
                       QStringLiteral("C:\\fake\\agy.exe"), {}, true, {}});
    ScopedCliAgentsOverride agentsGuard(fakeAgents);

    // 1) Cancellation before subprocess executes propagates CancelledError cleanly.
    bool threwCancel = false;
    try {
        (void)runCliAgentPrompt(
            QStringLiteral("agy_cli"), QStringLiteral("sys"), QStringLiteral("{}"), true, 10000,
            []() { throw mma::diag::CancelledError("user cancelled"); });
    } catch (const mma::diag::CancelledError&) {
        threwCancel = true;
    }
    QVERIFY(threwCancel);

    // 2) Real Windows subprocess timeout (ping.exe sleeping 10s, aborted at 150ms).
    const QString pingExe = QStandardPaths::findExecutable(QStringLiteral("ping"));
    QVERIFY(!pingExe.isEmpty());
    QTemporaryDir cwd;
    QVERIFY(cwd.isValid());
    bool threwTimeout = false;
    try {
        (void)runCliSubprocessCancellable(CliSubprocessRequest{
            {pingExe, QStringLiteral("-n"), QStringLiteral("10"), QStringLiteral("127.0.0.1")},
            {},
            cwd.path(),
            150,
        });
    } catch (const ModelError& exc) {
        threwTimeout = QString::fromUtf8(exc.what()).contains(QStringLiteral("время ожидания"));
    }
    QVERIFY(threwTimeout);
}

void TestAgentCliG05::agy_installer_and_desktop_launcher_verified_via_mock() {
    std::vector<ExternalLaunchSpec> launched;
    ScopedExternalLauncher launcherGuard([&](const ExternalLaunchSpec& spec) {
        launched.push_back(spec);
        return true;
    });

    // Verify agy CLI installer command WITHOUT executing the real installer!
    QVERIFY(launchAgyCliInstaller());
    QCOMPARE(static_cast<int>(launched.size()), 1);
    QCOMPARE(launched[0].program, QStringLiteral("powershell.exe"));
    QVERIFY(launched[0].newConsole);
    QVERIFY(launched[0].args.contains(QStringLiteral("-ExecutionPolicy")));
    QVERIFY(launched[0].args.contains(QStringLiteral("Bypass")));
    QVERIFY(launched[0].args.last().contains(QString::fromLatin1(kAgyInstallCmd)));

    // Verify launchDesktopApp rejects non-existent path and forwards existing file to launcher.
    QVERIFY(!launchDesktopApp(QStringLiteral("C:\\definitely-nonexistent-app-12345.exe")));
    QCOMPARE(static_cast<int>(launched.size()), 1);

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString fakeApp = normalizeWinPath(tmp.path() + QStringLiteral("/Antigravity.exe"));
    writeTextFile(fakeApp);
    QVERIFY(launchDesktopApp(fakeApp));
    QCOMPARE(static_cast<int>(launched.size()), 2);
    QVERIFY(winPathsEqual(launched[1].program, fakeApp));
    QVERIFY(!launched[1].newConsole);
}

QTEST_MAIN(TestAgentCliG05)
#include "test_agent_cli_g05.moc"
