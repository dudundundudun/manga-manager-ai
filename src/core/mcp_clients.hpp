#pragma once

#include "core/json_codec.hpp"

#include <QString>

#include <vector>

namespace mma::core {

inline constexpr const char* kMcpServerKey = "manga-manager-ai";

struct MCPClientStatus {
    QString id;          ///< "antigravity" | "codex" | "claude" | "cursor"
    QString name;
    QString kind;        ///< "json" | "toml"
    QString configPath;
    bool installed = false;
    bool connected = false;
    QString note;

    bool operator==(const MCPClientStatus& other) const = default;
};

/// Test-only RAII override for user home / APPDATA / native MCP EXE path so UI & core tests
/// never inspect or write real user client configs (~/.gemini, ~/.codex, %APPDATA%/Claude, ~/.cursor).
class ScopedMcpClientsEnv {
public:
    ScopedMcpClientsEnv(QString homeDir, QString appDataDir, QString mcpExePath = {});
    ~ScopedMcpClientsEnv();

    ScopedMcpClientsEnv(const ScopedMcpClientsEnv&) = delete;
    ScopedMcpClientsEnv& operator=(const ScopedMcpClientsEnv&) = delete;

private:
    bool hadPrev_ = false;
    QString prevHome_;
    QString prevAppData_;
    QString prevExe_;
};

/// Silently promote staged `manga-manager-mcp-new.exe` -> `manga-manager-mcp.exe`
/// when no external MCP client (Antigravity, Codex, Claude, Cursor) holds a lock on the EXE.
/// Returns true if a staged binary existed and was successfully promoted; false otherwise.
bool applyStagedMcpUpdate(const QString& exeDir = {});

/// Resolve the native `manga-manager-mcp.exe` path (never points to Python).
QString resolveNativeMcpExePath(const QString& overrideMcpExe = {});

/// Return exact MCP server entry `{ "command": "<native manga-manager-mcp.exe>", "args": [] }`.
JsonObject mcpServerEntry(const QString& overrideMcpExe = {});

/// Build ready-to-paste JSON snippet (`mcpServers.manga-manager-ai`) for Antigravity, Claude, Cursor,
/// and Unsloth Studio MCP import. Always references the native `manga-manager-mcp.exe`.
QString buildJsonMcpSnippet(const QString& overrideMcpExe = {});

/// Build ready-to-paste TOML block (`[mcp_servers."manga-manager-ai"]`) for OpenAI Codex.
QString buildCodexTomlSnippet(const QString& overrideMcpExe = {});

/// Export Unsloth Studio MCP JSON config pointing to native `manga-manager-mcp.exe`.
bool exportUnslothMcpJson(const QString& filePath,
                          const QString& overrideMcpExe = {},
                          QString* errorOut = nullptr);

/// Inspect Antigravity, Codex, Claude Desktop, and Cursor config locations.
std::vector<MCPClientStatus> detectMcpClients(const QString& homeDir = {},
                                              const QString& appDataDir = {});

/// Safely register or update `manga-manager-ai` in the specified client's JSON or TOML config
/// while preserving all foreign keys, servers, and TOML sections intact.
/// Throws mma::diag::AppError on unknown client ID, corrupt JSON, or write errors.
MCPClientStatus connectMcpClient(const QString& clientId,
                                 const QString& homeDir = {},
                                 const QString& appDataDir = {},
                                 const QString& overrideMcpExe = {});

}  // namespace mma::core
