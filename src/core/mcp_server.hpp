#pragma once

#include "core/json_codec.hpp"

#include <QByteArray>
#include <QString>

#include <optional>

namespace mma::core {

inline constexpr const char* kMcpProtocolVersion = "2024-11-05";

/// Default local SQLite index path (`%LOCALAPPDATA%\Manga Manager AI\manga_manager_ai.db`).
QString defaultMcpDbPath();

/// Full MCP `tools/list` schema for all six Manga Manager AI tools (exact Python 1.8.0 parity).
JsonArray mcpToolsSchema();

/// Execute one of the six MCP tools against `dbPath` and return its structured JSON payload.
/// Throws mma::diag::AppError on invalid arguments or unknown tool names.
JsonObject handleMcpToolCall(const QString& dbPath,
                             const QString& toolName,
                             const JsonObject& arguments);

/// Handle a single decoded JSON-RPC 2.0 request object.
/// Returns `std::nullopt` for notifications that must not emit a response.
std::optional<JsonObject> handleMcpRpc(const QString& dbPath, const JsonObject& request);

/// Handle a single raw UTF-8 line from stdin, returning compact single-line JSON-RPC 2.0 response bytes
/// (or `std::nullopt` for blank lines / notifications). Emits `-32700` Parse error on invalid JSON.
std::optional<QByteArray> handleMcpRpcLine(const QString& dbPath, const QByteArray& lineUtf8);

/// Parse `--db <path>` or `--db=<path>` from CLI arguments (returning empty string if omitted).
QString parseMcpDbArgs(const QStringList& args);
QString parseMcpDbArg(int argc, char* argv[]);

/// Run the newline-delimited UTF-8 JSON-RPC 2.0 MCP server loop over stdin/stdout.
/// Redirects Qt diagnostics away from stdout so stdout contains strictly protocol messages.
int serveMcpStdio(const QString& dbPath = {});

}  // namespace mma::core
