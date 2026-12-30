#include "core/json_codec.hpp"
#include "core/mcp_clients.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"
#include "ui/external_ai_dialog.hpp"
#include "ui/settings_dialog.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>

#ifndef MMA_MCP_EXE
#error "MMA_MCP_EXE must be defined by CMake"
#endif

namespace {

using namespace mma::core;
using namespace mma::ui;

void writeTextFile(const QString& path, const QString& text) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(f.write(text.toUtf8()), text.toUtf8().size());
    f.close();
}

QString readTextFile(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QString::fromUtf8(f.readAll());
}

}  // namespace

class TestMcpClientsG11 : public QObject {
    Q_OBJECT

private slots:
    void reconnect_all_four_clients_preserves_foreign_entries_and_uses_native_exe() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString fakeHome = tmp.filePath(QStringLiteral("home"));
        const QString fakeAppData = tmp.filePath(QStringLiteral("appdata"));
        const QString nativeExe = normalizeWinPath(QString::fromUtf8(MMA_MCP_EXE));
        const QString updatedExe = normalizeWinPath(tmp.filePath(QStringLiteral("v2/manga-manager-mcp.exe")));

        // Seed existing configs with foreign keys, servers, and TOML sections
        const QString agyPath = QDir(fakeHome).filePath(QStringLiteral(".gemini/config/mcp_config.json"));
        const QString codexPath = QDir(fakeHome).filePath(QStringLiteral(".codex/config.toml"));
        const QString claudePath = QDir(fakeAppData).filePath(QStringLiteral("Claude/claude_desktop_config.json"));
        const QString cursorPath = QDir(fakeHome).filePath(QStringLiteral(".cursor/mcp.json"));

        writeTextFile(agyPath, QStringLiteral(
            "{\n"
            "  \"theme\": \"dark\",\n"
            "  \"mcpServers\": {\n"
            "    \"foreign-agy\": { \"command\": \"C:/tools/other.exe\", \"args\": [\"--run\"] }\n"
            "  }\n"
            "}\n"));
        writeTextFile(codexPath, QStringLiteral(
            "model = \"gpt-5.4\"\n\n"
            "[features]\n"
            "web_search = true\n\n"
            "[mcp_servers.foreign_codex]\n"
            "command = \"npx\"\n"
            "args = [\"-y\", \"other-server\"]\n"));
        writeTextFile(claudePath, QStringLiteral(
            "{\n"
            "  \"globalShortcut\": \"Ctrl+Space\",\n"
            "  \"mcpServers\": {\n"
            "    \"foreign-claude\": { \"command\": \"node\", \"args\": [\"srv.js\"] }\n"
            "  }\n"
            "}\n"));
        writeTextFile(cursorPath, QStringLiteral(
            "{\n"
            "  \"mcpServers\": {\n"
            "    \"foreign-cursor\": { \"command\": \"custom.exe\", \"args\": [] }\n"
            "  }\n"
            "}\n"));

        // Initially installed but not yet connected
        const auto before = detectMcpClients(fakeHome, fakeAppData);
        QCOMPARE(before.size(), static_cast<std::size_t>(4));
        for (const MCPClientStatus& st : before) {
            QVERIFY(st.installed);
            QVERIFY(!st.connected);
        }

        // First connect of all 4 clients -> nativeExe (NO Python!)
        for (const QString& cid : {QStringLiteral("antigravity"), QStringLiteral("codex"),
                                   QStringLiteral("claude"), QStringLiteral("cursor")}) {
            const MCPClientStatus st = connectMcpClient(cid, fakeHome, fakeAppData, nativeExe);
            QVERIFY(st.installed);
            QVERIFY(st.connected);
        }

        // Second (repeat) connect of all 4 clients -> updatedExe (must update in place without duplicates!)
        for (const QString& cid : {QStringLiteral("antigravity"), QStringLiteral("codex"),
                                   QStringLiteral("claude"), QStringLiteral("cursor")}) {
            const MCPClientStatus st = connectMcpClient(cid, fakeHome, fakeAppData, updatedExe);
            QVERIFY(st.connected);
        }

        // Verify all 4 detected as connected
        for (const MCPClientStatus& st : detectMcpClients(fakeHome, fakeAppData)) {
            QVERIFY(st.connected);
        }

        // Verify JSON clients preserved foreign keys & servers and updated command to updatedExe
        auto checkJsonClient = [&](const QString& path, const QString& foreignServerKey, const QString& foreignTopKey) {
            const auto parsed = parseJson(readTextFile(path));
            QVERIFY(parsed.has_value() && parsed->isObject());
            const JsonObject& root = parsed->asObject();
            if (!foreignTopKey.isEmpty()) {
                QVERIFY(root.contains(foreignTopKey));
            }
            const JsonObject servers = root.value(QStringLiteral("mcpServers")).asObject();
            QVERIFY(servers.contains(foreignServerKey));
            QVERIFY(servers.contains(QStringLiteral("manga-manager-ai")));
            const JsonObject mma = servers.value(QStringLiteral("manga-manager-ai")).asObject();
            QCOMPARE(mma.value(QStringLiteral("command")).toString(), updatedExe);
            QVERIFY(!mma.value(QStringLiteral("command")).toString().contains(QStringLiteral("python"), Qt::CaseInsensitive));
            QVERIFY(mma.value(QStringLiteral("args")).asArray().empty());
        };

        checkJsonClient(agyPath, QStringLiteral("foreign-agy"), QStringLiteral("theme"));
        checkJsonClient(claudePath, QStringLiteral("foreign-claude"), QStringLiteral("globalShortcut"));
        checkJsonClient(cursorPath, QStringLiteral("foreign-cursor"), {});

        // Verify Codex TOML preserved foreign sections and has strictly ONE manga-manager-ai section with updatedExe
        const QString codexText = readTextFile(codexPath);
        QVERIFY(codexText.contains(QStringLiteral("model = \"gpt-5.4\"")));
        QVERIFY(codexText.contains(QStringLiteral("[features]")));
        QVERIFY(codexText.contains(QStringLiteral("[mcp_servers.foreign_codex]")));
        QCOMPARE(codexText.count(QStringLiteral("[mcp_servers.\"manga-manager-ai\"]")), 1);
        QVERIFY(codexText.contains(QStringLiteral("manga-manager-mcp.exe")));
        QVERIFY(codexText.contains(QStringLiteral("v2")));
        QVERIFY(!codexText.contains(QStringLiteral("python"), Qt::CaseInsensitive));
    }

    void corrupt_json_reports_error_without_overwriting_and_alt_antigravity_path_detected() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString fakeHome = tmp.filePath(QStringLiteral("home"));
        const QString fakeAppData = tmp.filePath(QStringLiteral("appdata"));

        // Alt Antigravity location (~/.gemini/antigravity/mcp_config.json) when config/ does not exist
        const QString altAgy = QDir(fakeHome).filePath(QStringLiteral(".gemini/antigravity/mcp_config.json"));
        writeTextFile(altAgy, QStringLiteral("{ \"mcpServers\": { \"other\": {} } }\n"));

        const auto clients = detectMcpClients(fakeHome, fakeAppData);
        QCOMPARE(normalizeWinPath(clients[0].configPath), normalizeWinPath(altAgy));
        QVERIFY(clients[0].installed);
        QVERIFY(!clients[0].connected);

        // Corrupt Cursor JSON -> must throw and leave original file untouched!
        const QString cursorPath = QDir(fakeHome).filePath(QStringLiteral(".cursor/mcp.json"));
        const QString broken = QStringLiteral("{ broken json !!!");
        writeTextFile(cursorPath, broken);

        bool threw = false;
        try {
            (void)connectMcpClient(QStringLiteral("cursor"), fakeHome, fakeAppData);
        } catch (const std::exception&) {
            threw = true;
        }
        QVERIFY(threw);
        QCOMPARE(readTextFile(cursorPath), broken);
    }

    void unsloth_json_export_and_settings_and_external_ai_dialogs_use_native_exe() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString fakeHome = tmp.filePath(QStringLiteral("home"));
        const QString fakeAppData = tmp.filePath(QStringLiteral("appdata"));
        const QString profileDir = tmp.filePath(QStringLiteral("profile"));
        const QString dbPath = tmp.filePath(QStringLiteral("profile/index.db"));
        const QString nativeExe = normalizeWinPath(QString::fromUtf8(MMA_MCP_EXE));
        QDir().mkpath(profileDir);

        // Scope test environment so UI dialogs never touch real user configs!
        ScopedMcpClientsEnv envGuard(fakeHome, fakeAppData, nativeExe);

        // 1. Export Unsloth JSON directly and verify native manga-manager-mcp.exe
        const QString unslothJsonPath = tmp.filePath(QStringLiteral("unsloth-mcp.json"));
        QString exportErr;
        QVERIFY(exportUnslothMcpJson(unslothJsonPath, {}, &exportErr));
        QVERIFY(exportErr.isEmpty());

        const auto parsed = parseJson(readTextFile(unslothJsonPath));
        QVERIFY(parsed.has_value() && parsed->isObject());
        const JsonObject entry = parsed->asObject()
                                     .value(QStringLiteral("mcpServers")).asObject()
                                     .value(QStringLiteral("manga-manager-ai")).asObject();
        QCOMPARE(entry.value(QStringLiteral("command")).toString(), nativeExe);
        QVERIFY(entry.value(QStringLiteral("command")).toString().endsWith(QStringLiteral("manga-manager-mcp.exe")));
        QVERIFY(!entry.value(QStringLiteral("command")).toString().contains(QStringLiteral("python"), Qt::CaseInsensitive));
        QVERIFY(entry.value(QStringLiteral("args")).asArray().empty());

        // 2. SettingsDialog 1-click connect for Codex & Unsloth export
        Store store(dbPath);
        SettingsDialog settingsDlg(AppConfig{}, profileDir, tmp.filePath(QStringLiteral("manager.log")),
                                   false, false, {}, nullptr, &store);
        QVERIFY(settingsDlg.mcpConnectButton(QStringLiteral("codex")) != nullptr);
        QVERIFY(settingsDlg.unslothMcpExportButton() != nullptr);

        QString uiErr;
        QVERIFY(settingsDlg.connectMcpClientById(QStringLiteral("codex"), &uiErr));
        QVERIFY(uiErr.isEmpty());
        QCOMPARE(settingsDlg.mcpClientBadge(QStringLiteral("codex"))->text(), QStringLiteral("Подключён"));

        const QString uiExportPath = tmp.filePath(QStringLiteral("unsloth-ui.json"));
        QVERIFY(settingsDlg.exportUnslothMcpJsonTo(uiExportPath, &uiErr));
        QVERIFY(QFileInfo::exists(uiExportPath));
        QVERIFY(readTextFile(uiExportPath).contains(QStringLiteral("manga-manager-mcp.exe")));

        // 3. ExternalAIDialog 1-click connect for Antigravity
        ExternalAIDialog extDlg(&store, {}, {}, {}, {}, nullptr);
        QVERIFY(extDlg.connectMcpClientById(QStringLiteral("antigravity"), &uiErr));
        QVERIFY(uiErr.isEmpty());
        const QString agyPath = QDir(fakeHome).filePath(QStringLiteral(".gemini/config/mcp_config.json"));
        QVERIFY(QFileInfo::exists(agyPath));
        QVERIFY(readTextFile(agyPath).contains(QStringLiteral("manga-manager-mcp.exe")));
    }
};

QTEST_MAIN(TestMcpClientsG11)
#include "test_mcp_clients_g11.moc"
