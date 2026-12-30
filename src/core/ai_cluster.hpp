#pragma once

#include "core/ai_models.hpp"
#include "core/json_codec.hpp"
#include "core/local_ai.hpp"
#include "core/models.hpp"
#include "core/order_verify.hpp"
#include "core/relations.hpp"
#include "core/storage.hpp"

#include <QMap>
#include <QPair>
#include <QString>
#include <QStringList>

#include <functional>
#include <vector>

namespace mma::core {

inline constexpr const char* kUnslothDefaultUrl = "http://127.0.0.1:8888";

struct LocalEndpointPreset {
    QString label;
    QString url;

    bool operator==(const LocalEndpointPreset& other) const = default;
};

struct CloudApiPreset {
    QString id;
    QString name;
    QString baseUrl;
    QString defaultModel;
    QString note;

    bool operator==(const CloudApiPreset& other) const = default;
};

enum class AiAccessMode {
    Auto,
    OfflineOnly,
    CloudByKey,
};

struct CloudConfigResolution {
    QString presetId;
    QString effectiveUrl;
    QString modelName;
    QString apiKey;
    bool hasExplicitCloudUrl = false;
    bool legacyBaseUrlFound = false;
    QString legacyBaseUrl;
    bool requiresMigrationPrompt = false;
    QString migrationHint;

    bool operator==(const CloudConfigResolution& other) const = default;
};

struct CloudProbeResult {
    bool ok = false;
    QString message;
    QStringList models;

    bool operator==(const CloudProbeResult& other) const = default;
};

struct UnslothLocalStatus {
    QString studioAppPath;
    QString llamaServerPath;
    std::vector<DiscoveredGguf> ggufModels;
    QString defaultGgufPath;
    QString defaultGgufLabel;
    QString studioUrl;
    QString studioApiKey;
    QString studioModel;

    bool studioInstalled() const noexcept { return !studioAppPath.isEmpty(); }
    bool ggufReady() const noexcept { return !llamaServerPath.isEmpty() && !defaultGgufPath.isEmpty(); }
    QString preferredMode() const {
        if (!studioApiKey.isEmpty()) {
            return QStringLiteral("unsloth_studio");
        }
        if (ggufReady()) {
            return QStringLiteral("gguf");
        }
        return QStringLiteral("unsloth_studio");
    }
};

/// Fast local filesystem check for Unsloth Studio Desktop, llama-server.exe, and GGUF weights.
UnslothLocalStatus detectUnslothLocal(const JsonObject& savedAi = {},
                                      const QString& homeDir = {});

struct AIEndpoint {
    QString mode;        ///< "unsloth_studio" | "server" | "gguf" | "cloud_api" | "cli_agent"
    QString target;      ///< loopback URL | .gguf path | HTTPS API URL | agent_id
    QString modelName;
    QString apiKey;
    bool webSearch = true;

    bool operator==(const AIEndpoint& other) const = default;
};

struct LocalServerProbeResult {
    bool ok = false;
    QString message;
    QStringList models;       ///< Models with loaded=true placed first.
    bool authRequired = false;

    bool operator==(const LocalServerProbeResult& other) const = default;
};

struct ChatMessage {
    QString role;
    QString content;

    bool operator==(const ChatMessage& other) const = default;
};

struct ProposedGroup {
    QString title;
    std::vector<Item> items;
    QString note;

    bool operator==(const ProposedGroup& other) const = default;
};

struct AIOrderResolution {
    std::vector<ProposedGroup> groups;
    QString summary;
    QStringList warnings;

    bool operator==(const AIOrderResolution& other) const = default;
};

struct AIIdentifiedWork {
    Item item;
    QString author;
    bool matchedLibrary = false;
    QString title;
    QString titleJp;
    QString releaseDate;
    QString sourceUrl;
    QString confidence = QStringLiteral("low");  ///< "high" | "medium" | "low"
    QString reason;

    bool operator==(const AIIdentifiedWork& other) const = default;
};

struct OrderAuditPromptResult {
    QString prompt;
    QMap<QString, QString> shortMap;  ///< "W1" / "1" -> uid
};

using AiProgressFn = std::function<void(int, int, const QString&)>;

/// Default loopback OpenAI-compatible local AI endpoints (Unsloth Studio, LM Studio, Ollama).
const std::vector<LocalEndpointPreset>& defaultLocalEndpoints();

/// Ready-to-use Cloud API presets (Gemini, OpenAI, OpenRouter, DeepSeek, custom HTTPS).
const std::vector<CloudApiPreset>& cloudApiPresets();
const CloudApiPreset* findCloudApiPreset(const QString& id);

/// Access-mode helpers shared by Settings, Online/AI dialogs, and Cloud API calls.
QString aiAccessModeToString(AiAccessMode mode);
AiAccessMode aiAccessModeFromString(const QString& value);
AiAccessMode readAiAccessMode(const JsonObject& savedAi);
bool isCloudAiAllowed(const JsonObject& savedAi);
bool isExternalNetworkAllowed(const JsonObject& savedAi);
bool isCoverSha1LookupAllowed(const JsonObject& savedAi);

/// Validate and normalize an external HTTPS OpenAI-compatible base URL (strips trailing `/chat/completions`).
/// Throws ModelError on non-HTTPS, empty host, whitespace, or embedded credentials.
QString normalizeCloudBaseUrl(const QString& url);

/// Resolve unified `cloud_url` settings from `ai_assistant` config.
/// If ONLY legacy `cloud_base_url` is present (and `cloud_url` is absent), NEVER silently substitutes
/// another server URL — returns `requiresMigrationPrompt = true` with `legacyBaseUrl` and `migrationHint`.
CloudConfigResolution resolveCloudApiSettings(const JsonObject& savedAi);

/// Apply user's choice for migrating legacy `cloud_base_url` -> `cloud_url` in `savedAi`.
bool migrateLegacyCloudUrl(JsonObject& savedAi, bool adoptLegacyUrl);

/// Build a validated `cloud_api` AIEndpoint from `savedAi` using unified `cloud_url`.
/// Throws ModelError if offline-only blocks cloud, consent is missing (when enforced),
/// legacy `cloud_base_url` awaits migration, or URL/key/model is invalid.
AIEndpoint buildCloudEndpointFromSettings(const JsonObject& savedAi,
                                          bool enforceAccessPolicy = false);

/// Verify an external OpenAI-compatible HTTPS API key and return available model IDs.
/// Never logs API keys or Authorization headers.
CloudProbeResult probeCloudApi(const QString& baseUrl,
                               const QString& apiKey,
                               int timeoutMs = 8000,
                               const std::function<void()>& check = {});

/// Send a chat completion request to an external HTTPS OpenAI-compatible Cloud API.
/// Explains HTTP/network errors in plain Russian and never logs secrets.
QString chatCloudOpenAi(const QString& baseUrl,
                        const QString& apiKey,
                        const std::vector<ChatMessage>& messages,
                        const QString& modelName,
                        int maxTokens = 2200,
                        int timeoutMs = 90000,
                        const std::function<void()>& check = {});

/// Validate and parse a loopback-only HTTP(S) URL (`127.0.0.1`, `localhost`, `::1`).
/// Throws ModelError on any remote/non-loopback host or invalid scheme.
QPair<QString, quint16> parseLocalUrl(const QString& url);

/// Extract model IDs from an OpenAI `/v1/models` JSON response, placing `loaded: true` models first.
QStringList extractModelIds(const JsonObject& data);

/// Probe a local OpenAI-compatible server (Unsloth Studio / LM Studio / Ollama).
/// Supports Bearer API keys, 401/403 detection, `/api/health`, and native Ollama `/api/tags`.
LocalServerProbeResult probeLocalServerDetailed(const QString& url = QString::fromLatin1(kUnslothDefaultUrl),
                                                const QString& apiKey = {},
                                                int timeoutMs = 2500);

/// Convenience wrapper returning discovered model IDs (empty if unreachable or unauthorized).
QStringList probeRunningServer(const QString& url = QStringLiteral("http://127.0.0.1:1234"),
                               int timeoutMs = 2500,
                               const QString& apiKey = {});

/// Send an OpenAI `/v1/chat/completions` request to a loopback server.
/// Throws ModelError on 401/403, non-200 status, empty choices, or transport errors.
QString chatLocalOpenAi(const QString& host,
                        quint16 port,
                        const std::vector<ChatMessage>& messages,
                        const QString& modelName = {},
                        const QString& secret = {},
                        int maxTokens = 2600,
                        int timeoutMs = 240000,
                        const QString& serverLabel = QStringLiteral("Локальный ИИ"),
                        const std::function<void()>& check = {});

/// Robustly extract the outermost JSON object from model output, stripping `<think>...</think>`
/// blocks and Markdown code fences. Throws ModelError if no valid JSON object is found.
JsonObject extractAiJsonObject(const QString& text);

using ChatFn = std::function<QString(const std::vector<ChatMessage>&)>;

/// RAII chat session across local HTTP servers, private GGUF llama-server, Cloud API, or CLI agents.
class ChatSession {
public:
    ChatSession() = default;
    ~ChatSession();

    ChatSession(ChatSession&& other) noexcept;
    ChatSession& operator=(ChatSession&& other) noexcept;

    ChatSession(const ChatSession&) = delete;
    ChatSession& operator=(const ChatSession&) = delete;

    static ChatSession open(const AIEndpoint& endpoint,
                            const std::function<void()>& check = {},
                            const LocalSessionOptions& localOpts = {});

    bool isOpen() const noexcept { return static_cast<bool>(chatFn_); }
    QString resolvedModel() const { return resolvedModel_; }
    QString send(const std::vector<ChatMessage>& messages) const;
    void close();

private:
    ChatFn chatFn_;
    std::function<void()> cleanupFn_;
    QString resolvedModel_;
};

/// RAII override for ChatSession::open during unit tests.
class ScopedChatSessionFactory {
public:
    using Factory = std::function<ChatFn(const AIEndpoint& endpoint,
                                         const std::function<void()>& check)>;

    explicit ScopedChatSessionFactory(Factory factory);
    ~ScopedChatSessionFactory();

    ScopedChatSessionFactory(const ScopedChatSessionFactory&) = delete;
    ScopedChatSessionFactory& operator=(const ScopedChatSessionFactory&) = delete;

private:
    Factory previous_;
};

/// Order an already-chosen list of chapters cleanly using local or cloud AI (cached in SQLite).
ProposedGroup orderChaptersWithAi(const std::vector<Item>& items,
                                  const AIEndpoint& endpoint,
                                  Store* store = nullptr,
                                  const AiProgressFn& progress = {},
                                  const std::function<void()>& check = {});

/// Verify reading order & resolve multi-site conflicts (single group or split stories, cached in SQLite).
AIOrderResolution resolveOrderWithAi(const std::vector<Item>& items,
                                     const OrderReport* siteReport,
                                     const AIEndpoint& endpoint,
                                     Store* store = nullptr,
                                     const AiProgressFn& progress = {},
                                     const std::function<void()>& check = {});

/// Build a copy-pasteable prompt for Antigravity / Codex / ChatGPT / Claude with multi-site evidence.
OrderAuditPromptResult buildOrderAuditExternalPrompt(const std::vector<Item>& items,
                                                     const OrderReport* siteReport = nullptr,
                                                     const QString& authorHint = {});

/// Parse JSON returned by an external AI for Builder order verification (ignores unknown/duplicate IDs).
AIOrderResolution parseOrderAuditReply(const QString& rawText,
                                       const std::vector<Item>& items,
                                       const QMap<QString, QString>& shortMap = {});

/// Group messy folders of an author into separate ordered stories without TOC (cached in SQLite).
std::vector<ProposedGroup> clusterAuthorWorksWithAi(const std::vector<Item>& items,
                                                    const AIEndpoint& endpoint,
                                                    Store* store = nullptr,
                                                    const AiProgressFn& progress = {},
                                                    const std::function<void()>& check = {});

/// Build an AniDB-style ExternalProposal directly via Unsloth, local server, CLI agent, or Cloud API.
ExternalProposal proposeRelationsWithAi(const std::vector<Item>& items,
                                        const std::vector<GraphEdge>& existingEdges,
                                        const AIEndpoint& endpoint,
                                        const QString& authorLabel = {},
                                        Store* store = nullptr,
                                        const AiProgressFn& progress = {},
                                        const std::function<void()>& check = {},
                                        const QString& sourceLabel = {});

/// Identify authors & metadata via AI agent, snapping against existing library authors.
std::vector<AIIdentifiedWork> identifyAuthorsWithAi(const std::vector<Item>& items,
                                                    const QMap<QString, QString>& existingAuthorMap,
                                                    const AIEndpoint& endpoint,
                                                    Store* store = nullptr,
                                                    const AiProgressFn& progress = {},
                                                    const std::function<void()>& check = {});

}  // namespace mma::core
