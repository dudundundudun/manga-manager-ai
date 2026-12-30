#include "core/ai_cluster.hpp"

#include "core/agent_cli.hpp"
#include "core/authors.hpp"
#include "core/diagnostics.hpp"
#include "core/online.hpp"
#include "core/parser.hpp"
#include "core/win_paths.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QMutex>
#include <QRandomGenerator>
#include <QSet>
#include <QTemporaryDir>
#include <QThread>
#include <QUrl>

#include <algorithm>
#include <memory>
#include <utility>

namespace mma::core {
namespace {

QMutex& chatHookMutex() {
    static QMutex mutex;
    return mutex;
}

ScopedChatSessionFactory::Factory& chatHookStorage() {
    static ScopedChatSessionFactory::Factory fn;
    return fn;
}

void runCheck(const std::function<void()>& check) {
    if (check) {
        check();
    }
}

QString randomHexToken(int byteCount) {
    QByteArray raw(byteCount, '\0');
    auto* rng = QRandomGenerator::system();
    for (int i = 0; i < byteCount; i += 4) {
        const quint32 v = rng->generate();
        for (int b = 0; b < 4 && (i + b) < byteCount; ++b) {
            raw[i + b] = static_cast<char>((v >> (b * 8)) & 0xFF);
        }
    }
    return QString::fromLatin1(raw.toHex());
}

JsonArray messagesToJsonArray(const std::vector<ChatMessage>& messages) {
    JsonArray arr;
    arr.reserve(messages.size());
    for (const auto& m : messages) {
        JsonObject obj;
        obj.insert(QStringLiteral("role"), m.role);
        obj.insert(QStringLiteral("content"), m.content);
        arr.push_back(std::move(obj));
    }
    return arr;
}

void sleepInterruptibleMs(int totalMs, const std::function<void()>& check) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < totalMs) {
        runCheck(check);
        const int remain = static_cast<int>(totalMs - timer.elapsed());
        if (remain <= 0) {
            break;
        }
        QThread::msleep(static_cast<unsigned long>(std::min(remain, 25)));
    }
}

}  // namespace

const std::vector<LocalEndpointPreset>& defaultLocalEndpoints() {
    static const std::vector<LocalEndpointPreset> kDefaults = {
        {QStringLiteral("Unsloth Studio (127.0.0.1:8888)"), QString::fromLatin1(kUnslothDefaultUrl)},
        {QStringLiteral("LM Studio (127.0.0.1:1234)"), QStringLiteral("http://127.0.0.1:1234")},
        {QStringLiteral("Ollama (127.0.0.1:11434)"), QStringLiteral("http://127.0.0.1:11434")},
    };
    return kDefaults;
}

const std::vector<CloudApiPreset>& cloudApiPresets() {
    static const std::vector<CloudApiPreset> kPresets = {
        {QStringLiteral("gemini"),
         QStringLiteral("Google Gemini API"),
         QStringLiteral("https://generativelanguage.googleapis.com/v1beta/openai"),
         QStringLiteral("gemini-2.5-flash"),
         QStringLiteral("Быстро и точно понимает японские названия додзинси (ключ в Google AI Studio)")},
        {QStringLiteral("openai"),
         QStringLiteral("OpenAI (GPT / Codex)"),
         QStringLiteral("https://api.openai.com/v1"),
         QStringLiteral("gpt-4.1-mini"),
         QStringLiteral("Официальный API OpenAI (gpt-4.1-mini, gpt-4.1, o4-mini)")},
        {QStringLiteral("openrouter"),
         QStringLiteral("OpenRouter (Claude / Gemini / GPT / DeepSeek)"),
         QStringLiteral("https://openrouter.ai/api/v1"),
         QStringLiteral("google/gemini-2.5-flash"),
         QStringLiteral("Один ключ для всех топовых моделей (Claude, Gemini, GPT, DeepSeek)")},
        {QStringLiteral("deepseek"),
         QStringLiteral("DeepSeek API"),
         QStringLiteral("https://api.deepseek.com/v1"),
         QStringLiteral("deepseek-chat"),
         QStringLiteral("Недорогой облачный API с хорошим пониманием японского и английского")},
        {QStringLiteral("custom"),
         QStringLiteral("Свой OpenAI-совместимый сервер (HTTPS)"),
         {},
         {},
         QStringLiteral("Любой внешний OpenAI-совместимый API-адрес и ключ")},
    };
    return kPresets;
}

const CloudApiPreset* findCloudApiPreset(const QString& id) {
    const QString key = id.trimmed().toLower();
    for (const auto& p : cloudApiPresets()) {
        if (p.id == key) {
            return &p;
        }
    }
    return nullptr;
}

QString aiAccessModeToString(AiAccessMode mode) {
    switch (mode) {
        case AiAccessMode::Auto:
            return QStringLiteral("auto");
        case AiAccessMode::OfflineOnly:
            return QStringLiteral("offline_only");
        case AiAccessMode::CloudByKey:
            return QStringLiteral("cloud");
    }
    return QStringLiteral("auto");
}

AiAccessMode aiAccessModeFromString(const QString& value) {
    const QString v = value.trimmed().toLower();
    if (v == QStringLiteral("offline_only") || v == QStringLiteral("offline")) {
        return AiAccessMode::OfflineOnly;
    }
    if (v == QStringLiteral("cloud") || v == QStringLiteral("cloud_by_key") ||
        v == QStringLiteral("cloud_api")) {
        return AiAccessMode::CloudByKey;
    }
    return AiAccessMode::Auto;
}

AiAccessMode readAiAccessMode(const JsonObject& savedAi) {
    const QString raw = savedAi.value(QStringLiteral("access_mode")).toString().trimmed();
    if (!raw.isEmpty()) {
        return aiAccessModeFromString(raw);
    }
    if (savedAi.value(QStringLiteral("offline_only")).toBool(false)) {
        return AiAccessMode::OfflineOnly;
    }
    return AiAccessMode::Auto;
}

bool isCloudAiAllowed(const JsonObject& savedAi) {
    const AiAccessMode mode = readAiAccessMode(savedAi);
    if (mode == AiAccessMode::OfflineOnly) {
        return false;
    }
    if (mode == AiAccessMode::CloudByKey) {
        if (const JsonValue* consentVal = savedAi.find(QStringLiteral("cloud_consent"));
            consentVal != nullptr && !consentVal->isNull()) {
            return consentVal->toBool(false);
        }
        return true;
    }
    return savedAi.value(QStringLiteral("cloud_consent")).toBool(false);
}

bool isExternalNetworkAllowed(const JsonObject& savedAi) {
    return readAiAccessMode(savedAi) != AiAccessMode::OfflineOnly;
}

bool isCoverSha1LookupAllowed(const JsonObject& savedAi) {
    if (!isExternalNetworkAllowed(savedAi)) {
        return false;
    }
    if (const JsonValue* val = savedAi.find(QStringLiteral("allow_cover_sha1"));
        val != nullptr && !val->isNull()) {
        return val->toBool(true);
    }
    return true;
}

QString normalizeCloudBaseUrl(const QString& url) {
    QString clean = url.trimmed();
    while (clean.endsWith(QLatin1Char('/'))) {
        clean.chop(1);
    }
    if (clean.isEmpty() || clean.contains(QLatin1Char(' ')) ||
        clean.contains(QLatin1Char('\n')) || clean.contains(QLatin1Char('\r'))) {
        throw ModelError(
            QStringLiteral("Укажите корректный HTTPS-адрес внешнего API (начинается с https://)."));
    }
    const QUrl parsed(clean);
    if (!parsed.isValid() ||
        parsed.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) != 0 ||
        parsed.host().trimmed().isEmpty() ||
        !parsed.userInfo().isEmpty()) {
        throw ModelError(
            QStringLiteral("Укажите корректный HTTPS-адрес внешнего API (начинается с https://)."));
    }
    const QString suffix = QStringLiteral("/chat/completions");
    if (clean.endsWith(suffix, Qt::CaseInsensitive)) {
        clean.chop(suffix.size());
    }
    while (clean.endsWith(QLatin1Char('/'))) {
        clean.chop(1);
    }
    return clean;
}

CloudConfigResolution resolveCloudApiSettings(const JsonObject& savedAi) {
    CloudConfigResolution out;
    out.presetId = savedAi.value(QStringLiteral("cloud_preset")).toString().trimmed().toLower();
    if (out.presetId.isEmpty() || !findCloudApiPreset(out.presetId)) {
        out.presetId = QStringLiteral("gemini");
    }
    out.apiKey = savedAi.value(QStringLiteral("cloud_api_key")).toString().trimmed();
    out.modelName = savedAi.value(QStringLiteral("cloud_model")).toString().trimmed();

    const QString explicitUrl = savedAi.value(QStringLiteral("cloud_url")).toString().trimmed();
    const QString legacyUrl = savedAi.value(QStringLiteral("cloud_base_url")).toString().trimmed();

    if (!explicitUrl.isEmpty()) {
        out.effectiveUrl = explicitUrl;
        out.hasExplicitCloudUrl = true;
    } else if (!legacyUrl.isEmpty()) {
        // Never silently substitute another server URL when only old cloud_base_url exists!
        out.legacyBaseUrlFound = true;
        out.legacyBaseUrl = legacyUrl;
        out.requiresMigrationPrompt = true;
        out.migrationHint = QStringLiteral(
            "Обнаружен устаревший ключ адреса облачного API (cloud_base_url). "
            "Подтвердите перенос адреса в общий параметр cloud_url в Настройках, "
            "чтобы запросы не отправлялись на другой сервер.");
    } else if (const CloudApiPreset* preset = findCloudApiPreset(out.presetId)) {
        out.effectiveUrl = preset->baseUrl;
    }

    if (out.modelName.isEmpty()) {
        if (const CloudApiPreset* preset = findCloudApiPreset(out.presetId)) {
            out.modelName = preset->defaultModel;
        }
    }
    return out;
}

bool migrateLegacyCloudUrl(JsonObject& savedAi, bool adoptLegacyUrl) {
    const QString explicitUrl = savedAi.value(QStringLiteral("cloud_url")).toString().trimmed();
    const QString legacyUrl = savedAi.value(QStringLiteral("cloud_base_url")).toString().trimmed();
    if (legacyUrl.isEmpty()) {
        return false;
    }
    if (adoptLegacyUrl && explicitUrl.isEmpty()) {
        savedAi.insert(QStringLiteral("cloud_url"), legacyUrl);
    }
    savedAi.remove(QStringLiteral("cloud_base_url"));
    return true;
}

AIEndpoint buildCloudEndpointFromSettings(const JsonObject& savedAi, bool enforceAccessPolicy) {
    if (enforceAccessPolicy) {
        const AiAccessMode mode = readAiAccessMode(savedAi);
        if (mode == AiAccessMode::OfflineOnly) {
            throw ModelError(QStringLiteral(
                "Включён режим «Только офлайн на этом ПК» — обращение к облачному ИИ отключено."));
        }
        if (!isCloudAiAllowed(savedAi)) {
            throw ModelError(QStringLiteral(
                "Облачный ИИ требует явного согласия. Выберите «Облачный ИИ по ключу» в Настройках."));
        }
    }

    const CloudConfigResolution cfg = resolveCloudApiSettings(savedAi);
    if (cfg.requiresMigrationPrompt) {
        throw ModelError(cfg.migrationHint);
    }
    const QString cleanUrl = normalizeCloudBaseUrl(cfg.effectiveUrl);
    if (cfg.apiKey.isEmpty()) {
        throw ModelError(QStringLiteral("Не указан API-ключ для внешней облачной модели."));
    }
    if (cfg.modelName.isEmpty()) {
        throw ModelError(
            QStringLiteral("Укажите название модели (например: gemini-2.5-flash или gpt-4.1-mini)."));
    }
    return AIEndpoint{
        QStringLiteral("cloud_api"),
        cleanUrl,
        cfg.modelName,
        cfg.apiKey,
        true,
    };
}

UnslothLocalStatus detectUnslothLocal(const JsonObject& savedAi, const QString& homeDir) {
    const QString exe = serverExe(homeDir);
    const QString llamaPath = QFileInfo(exe).isFile() ? exe : QString{};
    const auto ggufs = discoverAllGguf(homeDir);

    const QString savedGguf = savedAi.value(QStringLiteral("gguf_path")).toString().trimmed();
    QString defaultGguf;
    QString defaultLabel;
    if (!savedGguf.isEmpty() && QFileInfo(savedGguf).isFile()) {
        defaultGguf = normalizeWinPath(savedGguf);
        for (const auto& g : ggufs) {
            if (winPathsEqual(g.path, defaultGguf)) {
                defaultLabel = g.label;
                break;
            }
        }
        if (defaultLabel.isEmpty()) {
            defaultLabel = QFileInfo(defaultGguf).completeBaseName();
        }
    } else if (!ggufs.empty()) {
        defaultGguf = ggufs.front().path;
        defaultLabel = ggufs.front().label;
    }

    const QString studioUrl = savedAi.value(QStringLiteral("unsloth_url")).toString().trimmed();
    return UnslothLocalStatus{
        findUnslothStudioApp(),
        llamaPath,
        ggufs,
        defaultGguf,
        defaultLabel,
        studioUrl.isEmpty() ? QString::fromLatin1(kUnslothDefaultUrl) : studioUrl,
        savedAi.value(QStringLiteral("unsloth_api_key")).toString().trimmed(),
        savedAi.value(QStringLiteral("unsloth_model")).toString().trimmed(),
    };
}

CloudProbeResult probeCloudApi(const QString& baseUrl,
                               const QString& apiKey,
                               int timeoutMs,
                               const std::function<void()>& check) {
    QString cleanBase;
    try {
        cleanBase = normalizeCloudBaseUrl(baseUrl);
    } catch (const ModelError& exc) {
        return {false, QString::fromUtf8(exc.what()), {}};
    }

    const QString keyStr = apiKey.trimmed();
    if (keyStr.isEmpty()) {
        return {false, QStringLiteral("Введите API-ключ для подключения к внешней модели."), {}};
    }

    HttpRequest req;
    req.url = cleanBase + QStringLiteral("/models");
    req.method = QStringLiteral("GET");
    req.headers.insert(QStringLiteral("Authorization"), QStringLiteral("Bearer ") + keyStr);
    req.headers.insert(QStringLiteral("Accept"), QStringLiteral("application/json"));
    req.headers.insert(QStringLiteral("User-Agent"), QStringLiteral("MangaManagerAI/1.8"));
    req.timeoutMs = timeoutMs;
    req.maxBodyBytes = 524288;

    const HttpResponse resp = httpExecuteRaw(req, check);
    if (resp.cancelled) {
        throw mma::diag::CancelledError("Проверка облачного API отменена.");
    }
    if (resp.statusCode == 200) {
        const auto parsed = parseJson(resp.body);
        if (!parsed.has_value() || !parsed->isObject()) {
            return {false, QStringLiteral("Внешний API вернул неожиданный ответ."), {}};
        }
        QStringList models;
        const JsonValue* dataVal = parsed->asObject().find(QStringLiteral("data"));
        if (dataVal && dataVal->isArray()) {
            for (const JsonValue& m : dataVal->asArray()) {
                if (!m.isObject()) {
                    continue;
                }
                QString mid = m.asObject().value(QStringLiteral("id")).toString().trimmed();
                if (mid.startsWith(QStringLiteral("models/"))) {
                    mid.remove(0, 7);
                }
                if (!mid.isEmpty()) {
                    models.append(mid);
                }
            }
        }
        if (!models.isEmpty()) {
            const int total = models.size();
            if (models.size() > 60) {
                models = models.mid(0, 60);
            }
            return {true, QStringLiteral("Подключено! Доступно моделей: %1").arg(total), models};
        }
        return {true, QStringLiteral("Подключение к API работает!"), {}};
    }
    if (resp.statusCode == 401 || resp.statusCode == 403) {
        return {
            false,
            QStringLiteral("API отклонил ключ (HTTP %1). Проверьте правильность API-ключа.")
                .arg(resp.statusCode),
            {},
        };
    }
    if (resp.statusCode == 429) {
        return {
            false,
            QStringLiteral("Превышен лимит запросов (HTTP 429) — ключ рабочий, но закончилась квота."),
            {},
        };
    }
    if (resp.statusCode > 0) {
        return {
            false,
            QStringLiteral("Внешний API вернул HTTP %1. Проверьте адрес и VPN.").arg(resp.statusCode),
            {},
        };
    }
    return {
        false,
        QStringLiteral("Не удалось связаться с внешним API. Проверьте интернет или включите VPN."),
        {},
    };
}

QString chatCloudOpenAi(const QString& baseUrl,
                        const QString& apiKey,
                        const std::vector<ChatMessage>& messages,
                        const QString& modelName,
                        int maxTokens,
                        int timeoutMs,
                        const std::function<void()>& check) {
    const QString cleanBase = normalizeCloudBaseUrl(baseUrl);
    const QString keyStr = apiKey.trimmed();
    if (keyStr.isEmpty()) {
        throw ModelError(QStringLiteral("Не указан API-ключ для внешней облачной модели."));
    }
    const QString cleanModel = modelName.trimmed();
    if (cleanModel.isEmpty()) {
        throw ModelError(
            QStringLiteral("Укажите название модели (например: gemini-2.5-flash или gpt-4.1-mini)."));
    }

    JsonObject payload;
    payload.insert(QStringLiteral("model"), cleanModel);
    payload.insert(QStringLiteral("messages"), messagesToJsonArray(messages));
    payload.insert(QStringLiteral("temperature"), 0);
    payload.insert(QStringLiteral("max_tokens"), maxTokens);
    payload.insert(QStringLiteral("stream"), false);

    HttpRequest req;
    req.url = cleanBase + QStringLiteral("/chat/completions");
    req.method = QStringLiteral("POST");
    req.body = dumpJsonUtf8(JsonValue(std::move(payload)));
    req.headers.insert(QStringLiteral("Content-Type"), QStringLiteral("application/json"));
    req.headers.insert(QStringLiteral("Accept"), QStringLiteral("application/json"));
    req.headers.insert(QStringLiteral("Authorization"), QStringLiteral("Bearer ") + keyStr);
    req.headers.insert(QStringLiteral("User-Agent"), QStringLiteral("MangaManagerAI/1.8"));
    req.timeoutMs = timeoutMs;
    req.maxBodyBytes = 1048576;

    const HttpResponse resp = httpExecuteRaw(req, check);
    if (resp.cancelled) {
        throw mma::diag::CancelledError("Запрос к облачному API отменён.");
    }
    if (resp.statusCode == 401 || resp.statusCode == 403) {
        throw ModelError(
            QStringLiteral("Внешний API отклонил ключ (HTTP %1). Проверьте API-ключ в Настройках → ИИ и агенты.")
                .arg(resp.statusCode));
    }
    if (resp.statusCode == 429) {
        throw ModelError(
            QStringLiteral("Внешний API ограничил частоту запросов или закончилась квота (HTTP 429)."));
    }
    if (resp.statusCode != 200) {
        if (resp.statusCode > 0) {
            throw ModelError(
                QStringLiteral("Ошибка внешнего API (HTTP %1). Проверьте модель и VPN.").arg(resp.statusCode));
        }
        throw ModelError(
            QStringLiteral("Не удалось подключиться к внешнему API. Проверьте интернет или VPN."));
    }

    const auto parsed = parseJson(resp.body);
    if (!parsed.has_value() || !parsed->isObject()) {
        throw ModelError(QStringLiteral("Внешняя нейросеть вернула некорректный JSON."));
    }
    const JsonValue* choicesVal = parsed->asObject().find(QStringLiteral("choices"));
    if (!choicesVal || !choicesVal->isArray() || choicesVal->asArray().empty() ||
        !choicesVal->asArray().front().isObject()) {
        throw ModelError(QStringLiteral("Внешняя нейросеть вернула пустой ответ."));
    }
    const JsonValue* msgVal = choicesVal->asArray().front().asObject().find(QStringLiteral("message"));
    if (!msgVal || !msgVal->isObject()) {
        return {};
    }
    return msgVal->asObject().value(QStringLiteral("content")).toString();
}

QPair<QString, quint16> parseLocalUrl(const QString& url) {
    QString clean = url.trimmed();
    while (clean.endsWith(QLatin1Char('/'))) {
        clean.chop(1);
    }
    const QUrl parsed(clean);
    const QString scheme = parsed.scheme().toLower();
    const QString hostLower = parsed.host().toLower();
    if (!parsed.isValid() ||
        (scheme != QStringLiteral("http") && scheme != QStringLiteral("https")) ||
        (hostLower != QStringLiteral("127.0.0.1") &&
         hostLower != QStringLiteral("localhost") &&
         hostLower != QStringLiteral("::1"))) {
        throw ModelError(
            QStringLiteral("Для безопасности разрешены только локальные адреса (127.0.0.1 или localhost)."));
    }

    const QString host =
        (hostLower == QStringLiteral("localhost")) ? QStringLiteral("127.0.0.1") : hostLower;
    const int rawPort = parsed.port(scheme == QStringLiteral("https") ? 443 : 80);
    if (rawPort <= 0 || rawPort > 65535) {
        throw ModelError(
            QStringLiteral("Для безопасности разрешены только локальные адреса (127.0.0.1 или localhost)."));
    }
    return {host, static_cast<quint16>(rawPort)};
}

QStringList extractModelIds(const JsonObject& data) {
    const JsonValue* rawVal = data.find(QStringLiteral("data"));
    if (!rawVal || !rawVal->isArray()) {
        return {};
    }
    QStringList loaded;
    QStringList other;
    for (const JsonValue& entry : rawVal->asArray()) {
        if (!entry.isObject()) {
            continue;
        }
        const JsonObject& obj = entry.asObject();
        const QString mid = obj.value(QStringLiteral("id")).toString().trimmed();
        if (mid.isEmpty()) {
            continue;
        }
        const JsonValue* loadedVal = obj.find(QStringLiteral("loaded"));
        if (loadedVal && loadedVal->isBool() && loadedVal->toBool(false)) {
            loaded.append(mid);
        } else {
            other.append(mid);
        }
    }
    loaded.append(other);
    return loaded;
}

LocalServerProbeResult probeLocalServerDetailed(const QString& url,
                                                const QString& apiKey,
                                                int timeoutMs) {
    QString host;
    quint16 port = 0;
    try {
        const auto parsed = parseLocalUrl(url);
        host = parsed.first;
        port = parsed.second;
    } catch (const ModelError& exc) {
        return {false, QString::fromUtf8(exc.what()), {}, false};
    }

    const QString keyStr = apiKey.trimmed();
    bool authRequired = false;
    bool reachable = false;

    // 1) OpenAI-compatible /v1/models (Unsloth Studio, LM Studio, Ollama OpenAI shim)
    {
        LoopbackHttpRequest req;
        req.host = host;
        req.port = port;
        req.method = QStringLiteral("GET");
        req.path = QStringLiteral("/v1/models");
        req.headers.insert(QStringLiteral("Accept"), QStringLiteral("application/json"));
        if (!keyStr.isEmpty()) {
            req.headers.insert(QStringLiteral("Authorization"), QStringLiteral("Bearer ") + keyStr);
        }
        req.timeoutMs = timeoutMs;
        req.maxBodyBytes = 524288;

        const LoopbackHttpResponse resp = loopbackHttpRawRequest(req);
        if (resp.transportError.isEmpty() && resp.statusCode > 0) {
            reachable = true;
            if (resp.statusCode == 200) {
                const auto parsed = parseJson(resp.body);
                if (parsed.has_value() && parsed->isObject()) {
                    const JsonObject& obj = parsed->asObject();
                    const QStringList models = extractModelIds(obj);
                    if (!models.isEmpty()) {
                        bool anyLoaded = false;
                        const JsonValue* rawData = obj.find(QStringLiteral("data"));
                        if (rawData && rawData->isArray()) {
                            for (const JsonValue& m : rawData->asArray()) {
                                if (m.isObject()) {
                                    const JsonValue* lv = m.asObject().find(QStringLiteral("loaded"));
                                    if (lv && lv->isBool() && lv->toBool(false)) {
                                        anyLoaded = true;
                                        break;
                                    }
                                }
                            }
                        }
                        const QString loadedHint = anyLoaded ? QStringLiteral(" (загружена)") : QString{};
                        return {
                            true,
                            QStringLiteral("Подключено: %1%2 (всего моделей: %3)")
                                .arg(models.front().left(40), loadedHint)
                                .arg(models.size()),
                            models,
                            false,
                        };
                    }
                    return {
                        true,
                        QStringLiteral("Сервер отвечает, но модель ещё не загружена — загрузите модель в приложении."),
                        {},
                        false,
                    };
                }
            } else if (resp.statusCode == 401 || resp.statusCode == 403) {
                authRequired = true;
            }
        }
    }

    if (authRequired) {
        return {
            false,
            QStringLiteral(
                "Unsloth Studio запущен, но нужен API-ключ. В Unsloth Studio откройте Settings → API, "
                "создайте ключ (sk-unsloth-…) и вставьте сюда."),
            {},
            true,
        };
    }

    // 2) Unsloth Studio health endpoint fallback when server was reachable
    if (reachable) {
        LoopbackHttpRequest req;
        req.host = host;
        req.port = port;
        req.method = QStringLiteral("GET");
        req.path = QStringLiteral("/api/health");
        req.headers.insert(QStringLiteral("Accept"), QStringLiteral("application/json"));
        req.timeoutMs = timeoutMs;
        req.maxBodyBytes = 4096;

        const LoopbackHttpResponse resp = loopbackHttpRawRequest(req);
        if (resp.transportError.isEmpty() && resp.statusCode == 200) {
            return {
                true,
                QStringLiteral("Unsloth Studio запущен, но список моделей пока пуст."),
                {},
                false,
            };
        }
    }

    // 3) Native Ollama /api/tags fallback
    {
        LoopbackHttpRequest req;
        req.host = host;
        req.port = port;
        req.method = QStringLiteral("GET");
        req.path = QStringLiteral("/api/tags");
        req.headers.insert(QStringLiteral("Accept"), QStringLiteral("application/json"));
        req.timeoutMs = timeoutMs;
        req.maxBodyBytes = 262144;

        const LoopbackHttpResponse resp = loopbackHttpRawRequest(req);
        if (resp.transportError.isEmpty() && resp.statusCode == 200) {
            const auto parsed = parseJson(resp.body);
            if (parsed.has_value() && parsed->isObject()) {
                QStringList models;
                const JsonValue* modelsVal = parsed->asObject().find(QStringLiteral("models"));
                if (modelsVal && modelsVal->isArray()) {
                    for (const JsonValue& m : modelsVal->asArray()) {
                        if (m.isObject()) {
                            const QString name = m.asObject().value(QStringLiteral("name")).toString().trimmed();
                            if (!name.isEmpty()) {
                                models.append(name);
                            }
                        }
                    }
                }
                if (!models.isEmpty()) {
                    return {
                        true,
                        QStringLiteral("Подключено (Ollama): %1").arg(models.front().left(38)),
                        models,
                        false,
                    };
                }
                return {true, QStringLiteral("Ollama запущена, но модели не найдены."), {}, false};
            }
        }
    }

    return {
        false,
        QStringLiteral("Сервер на %1:%2 не отвечает. Запустите приложение и проверьте порт.")
            .arg(host)
            .arg(port),
        {},
        false,
    };
}

QStringList probeRunningServer(const QString& url, int timeoutMs, const QString& apiKey) {
    return probeLocalServerDetailed(url, apiKey, timeoutMs).models;
}

QString chatLocalOpenAi(const QString& host,
                        quint16 port,
                        const std::vector<ChatMessage>& messages,
                        const QString& modelName,
                        const QString& secret,
                        int maxTokens,
                        int timeoutMs,
                        const QString& serverLabel,
                        const std::function<void()>& check) {
    JsonObject payload;
    payload.insert(QStringLiteral("messages"), messagesToJsonArray(messages));
    payload.insert(QStringLiteral("temperature"), 0);
    payload.insert(QStringLiteral("seed"), 42);
    payload.insert(QStringLiteral("max_tokens"), maxTokens);
    payload.insert(QStringLiteral("stream"), false);
    if (!modelName.trimmed().isEmpty()) {
        payload.insert(QStringLiteral("model"), modelName.trimmed());
    }

    LoopbackHttpRequest req;
    req.host = host;
    req.port = port;
    req.method = QStringLiteral("POST");
    req.path = QStringLiteral("/v1/chat/completions");
    req.body = dumpJsonUtf8(JsonValue(std::move(payload)));
    req.headers.insert(QStringLiteral("Content-Type"), QStringLiteral("application/json"));
    req.headers.insert(QStringLiteral("Accept"), QStringLiteral("application/json"));
    if (!secret.trimmed().isEmpty()) {
        req.headers.insert(QStringLiteral("Authorization"), QStringLiteral("Bearer ") + secret.trimmed());
    }
    req.timeoutMs = timeoutMs;
    req.maxBodyBytes = 1048576;

    const LoopbackHttpResponse resp = loopbackHttpRawRequest(req, check);
    if (!resp.transportError.isEmpty() || resp.statusCode == 0) {
        throw ModelError(QStringLiteral(
                             "Не удалось получить ответ от %1. Проверьте, запущено ли приложение и загружена ли модель.")
                             .arg(serverLabel));
    }
    if (resp.statusCode == 401 || resp.statusCode == 403) {
        throw ModelError(
            QStringLiteral("%1 отклонил запрос (HTTP %2) — нужен правильный API-ключ.\n"
                           "Если это Unsloth Studio, откройте в нём Settings → API, создайте ключ "
                           "(sk-unsloth-…) и вставьте его в поле ключа.")
                .arg(serverLabel)
                .arg(resp.statusCode));
    }
    if (resp.statusCode != 200) {
        QString detail;
        const auto errObj = parseJson(resp.body);
        if (errObj.has_value() && errObj->isObject()) {
            const JsonValue* ev = errObj->asObject().find(QStringLiteral("error"));
            if (ev && ev->isObject()) {
                const QString msg = ev->asObject().value(QStringLiteral("message")).toString().trimmed();
                if (!msg.isEmpty()) {
                    detail = QStringLiteral(" (%1)").arg(msg.left(160));
                }
            }
        }
        throw ModelError(
            QStringLiteral("%1 вернул HTTP %2%3. Проверьте, загружена ли модель.")
                .arg(serverLabel)
                .arg(resp.statusCode)
                .arg(detail));
    }

    const auto parsed = parseJson(resp.body);
    if (!parsed.has_value() || !parsed->isObject()) {
        throw ModelError(QStringLiteral(
                             "Не удалось получить ответ от %1. Проверьте, запущено ли приложение и загружена ли модель.")
                             .arg(serverLabel));
    }
    const JsonValue* choicesVal = parsed->asObject().find(QStringLiteral("choices"));
    if (!choicesVal || !choicesVal->isArray() || choicesVal->asArray().empty() ||
        !choicesVal->asArray().front().isObject()) {
        throw ModelError(QStringLiteral("%1 вернул пустой ответ.").arg(serverLabel));
    }
    const JsonValue* msgVal = choicesVal->asArray().front().asObject().find(QStringLiteral("message"));
    if (!msgVal || !msgVal->isObject()) {
        return {};
    }
    return msgVal->asObject().value(QStringLiteral("content")).toString();
}

JsonObject extractAiJsonObject(const QString& text) {
    QString cleaned = text.trimmed();
    const qsizetype thinkEnd = cleaned.indexOf(QStringLiteral("</think>"));
    if (thinkEnd >= 0) {
        cleaned = cleaned.mid(thinkEnd + 8).trimmed();
    }
    if (cleaned.startsWith(QStringLiteral("```"))) {
        QStringList kept;
        const QStringList lines = cleaned.split(QLatin1Char('\n'));
        for (const QString& line : lines) {
            if (!line.trimmed().startsWith(QStringLiteral("```"))) {
                kept.append(line);
            }
        }
        cleaned = kept.join(QLatin1Char('\n')).trimmed();
    }
    const qsizetype start = cleaned.indexOf(QLatin1Char('{'));
    const qsizetype end = cleaned.lastIndexOf(QLatin1Char('}'));
    if (start < 0 || end <= start) {
        throw ModelError(QStringLiteral("Модель вернула ответ не в формате JSON."));
    }
    const auto parsed = parseJson(cleaned.mid(start, end - start + 1));
    if (!parsed.has_value()) {
        throw ModelError(QStringLiteral("Не удалось разобрать JSON из ответа модели."));
    }
    if (!parsed->isObject()) {
        throw ModelError(QStringLiteral("Ожидался JSON-объект от модели."));
    }
    return parsed->asObject();
}

ScopedChatSessionFactory::ScopedChatSessionFactory(Factory factory) {
    QMutexLocker lock(&chatHookMutex());
    previous_ = std::move(chatHookStorage());
    chatHookStorage() = std::move(factory);
}

ScopedChatSessionFactory::~ScopedChatSessionFactory() {
    QMutexLocker lock(&chatHookMutex());
    chatHookStorage() = std::move(previous_);
}

ChatSession::~ChatSession() {
    close();
}

ChatSession::ChatSession(ChatSession&& other) noexcept
    : chatFn_(std::move(other.chatFn_)),
      cleanupFn_(std::move(other.cleanupFn_)),
      resolvedModel_(std::move(other.resolvedModel_)) {
    other.chatFn_ = nullptr;
    other.cleanupFn_ = nullptr;
}

ChatSession& ChatSession::operator=(ChatSession&& other) noexcept {
    if (this != &other) {
        close();
        chatFn_ = std::move(other.chatFn_);
        cleanupFn_ = std::move(other.cleanupFn_);
        resolvedModel_ = std::move(other.resolvedModel_);
        other.chatFn_ = nullptr;
        other.cleanupFn_ = nullptr;
    }
    return *this;
}

void ChatSession::close() {
    chatFn_ = nullptr;
    auto fn = std::move(cleanupFn_);
    cleanupFn_ = nullptr;
    if (fn) {
        fn();
    }
}

QString ChatSession::send(const std::vector<ChatMessage>& messages) const {
    if (!chatFn_) {
        throw ModelError(QStringLiteral("Сеанс ИИ не открыт."));
    }
    return chatFn_(messages);
}

ChatSession ChatSession::open(const AIEndpoint& endpoint,
                              const std::function<void()>& check,
                              const LocalSessionOptions& localOpts) {
    runCheck(check);

    ScopedChatSessionFactory::Factory hook;
    {
        QMutexLocker lock(&chatHookMutex());
        hook = chatHookStorage();
    }
    if (hook) {
        ChatSession s;
        s.resolvedModel_ = endpoint.modelName;
        s.chatFn_ = hook(endpoint, check);
        return s;
    }

    if (endpoint.mode == QStringLiteral("cli_agent")) {
        ChatSession s;
        s.resolvedModel_ = endpoint.target;
        s.chatFn_ = [agentId = endpoint.target, webSearch = endpoint.webSearch, check](
                        const std::vector<ChatMessage>& messages) {
            QStringList sysParts;
            QStringList usrParts;
            for (const auto& m : messages) {
                if (m.role == QStringLiteral("system")) {
                    sysParts.append(m.content);
                } else {
                    usrParts.append(m.content);
                }
            }
            return runCliAgentPrompt(agentId, sysParts.join(QStringLiteral("\n\n")),
                                     usrParts.join(QStringLiteral("\n\n")),
                                     webSearch, 240000, check);
        };
        return s;
    }

    if (endpoint.mode == QStringLiteral("cloud_api")) {
        const QString cleanBase = normalizeCloudBaseUrl(endpoint.target);
        // Never log API keys or URLs with sensitive paths — only safe model name.
        mma::diag::info(QStringLiteral("Подключение к внешнему облачному API | model=%1")
                            .arg(endpoint.modelName.trimmed()));
        ChatSession s;
        s.resolvedModel_ = endpoint.modelName.trimmed();
        s.chatFn_ = [cleanBase, apiKey = endpoint.apiKey, modelName = endpoint.modelName, check](
                        const std::vector<ChatMessage>& messages) {
            return chatCloudOpenAi(cleanBase, apiKey, messages, modelName, 2200, 90000, check);
        };
        return s;
    }

    if (endpoint.mode == QStringLiteral("unsloth_studio")) {
        const QString targetUrl =
            endpoint.target.trimmed().isEmpty() ? QString::fromLatin1(kUnslothDefaultUrl)
                                                : endpoint.target.trimmed();
        const auto [host, port] = parseLocalUrl(targetUrl);
        const QString keyStr = endpoint.apiKey.trimmed();
        QString modelName = endpoint.modelName.trimmed();
        if (modelName.isEmpty()) {
            const LocalServerProbeResult probe = probeLocalServerDetailed(targetUrl, keyStr);
            if (probe.authRequired) {
                throw ModelError(probe.message);
            }
            if (!probe.ok || probe.models.isEmpty()) {
                throw ModelError(
                    QStringLiteral("Unsloth Studio на %1 не отвечает или в нём не загружена модель.\n"
                                   "Запустите Unsloth Studio (и загрузите модель / укажите API-ключ из Settings → API) "
                                   "либо выберите режим «Unsloth — локальный файл .gguf».")
                        .arg(targetUrl));
            }
            modelName = probe.models.front();
        }
        mma::diag::info(
            QStringLiteral("Подключение к Unsloth Studio | port=%1 model=%2").arg(port).arg(modelName));
        ChatSession s;
        s.resolvedModel_ = modelName;
        s.chatFn_ = [host, port, modelName, keyStr, check](const std::vector<ChatMessage>& messages) {
            return chatLocalOpenAi(host, port, messages, modelName, keyStr, 2600, 240000,
                                   QStringLiteral("Unsloth Studio"), check);
        };
        return s;
    }

    if (endpoint.mode == QStringLiteral("server")) {
        const auto [host, port] = parseLocalUrl(endpoint.target);
        const QString keyStr = endpoint.apiKey.trimmed();
        QString modelName = endpoint.modelName.trimmed();
        if (modelName.isEmpty()) {
            const LocalServerProbeResult probe = probeLocalServerDetailed(endpoint.target, keyStr);
            if (probe.authRequired) {
                throw ModelError(probe.message);
            }
            if (!probe.ok || probe.models.isEmpty()) {
                throw ModelError(
                    QStringLiteral("Сервер на %1 не отвечает или в нём не загружена модель.\n"
                                   "Запустите Unsloth Studio / LM Studio / Ollama (и загрузите модель) "
                                   "либо выберите файл .gguf.")
                        .arg(endpoint.target));
            }
            modelName = probe.models.front();
        }
        mma::diag::info(QStringLiteral("Подключение к локальному серверу ИИ | port=%1").arg(port));
        ChatSession s;
        s.resolvedModel_ = modelName;
        s.chatFn_ = [host, port, modelName, keyStr, check](const std::vector<ChatMessage>& messages) {
            return chatLocalOpenAi(host, port, messages, modelName, keyStr, 2600, 240000,
                                   QStringLiteral("Локальный ИИ"), check);
        };
        return s;
    }

    if (endpoint.mode == QStringLiteral("gguf")) {
        const QString target = endpoint.target;
        if (target.isEmpty() || !isAbsoluteWinPath(target) ||
            !target.endsWith(QStringLiteral(".gguf"), Qt::CaseInsensitive)) {
            throw ModelError(QStringLiteral("Выберите локальный файл модели .gguf."));
        }
        const QStringList parts = weightFiles(target);
        for (int i = 0; i < parts.size(); ++i) {
            const QFileInfo fi(parts[i]);
            if (!fi.isFile()) {
                throw ModelError(QStringLiteral("Не найден файл модели %1 из %2.")
                                     .arg(i + 1)
                                     .arg(parts.size()));
            }
            QFile f(parts[i]);
            if (!f.open(QIODevice::ReadOnly) || f.read(4) != "GGUF") {
                throw ModelError(
                    QStringLiteral("Файл %1 не является корректным GGUF.").arg(fi.fileName()));
            }
        }
        const QString exe = serverExe(localOpts.homeDir);
        if (!QFileInfo(exe).isFile()) {
            throw ModelError(QStringLiteral(
                "Не найден локальный движок llama-server.exe.\n"
                "Запустите модель в LM Studio / Ollama или выберите внешний ИИ (Antigravity / облачный API)."));
        }
        const quint16 port = pickFreeLoopbackPort();
        const QString secret = randomHexToken(24);
        auto tempDir = std::make_shared<QTemporaryDir>(
            QDir::tempPath() + QStringLiteral("/mma-ai-XXXXXX"));
        if (!tempDir->isValid()) {
            throw ModelError(QStringLiteral("Не удалось создать временную папку для запуска GGUF."));
        }
        const QString folder = normalizeWinPath(tempDir->path());
        const QString keyfile = normalizeWinPath(winJoinPath(folder, QStringLiteral("session.key")));
        {
            QFile kf(keyfile);
            if (!kf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                throw ModelError(QStringLiteral("Не удалось записать ключ сеанса GGUF."));
            }
            kf.write((secret + QLatin1Char('\n')).toLatin1());
            kf.close();
        }

        ProcessLaunchSpec spec;
        spec.program = exe;
        spec.args = {
            QStringLiteral("-m"), parts.front(),
            QStringLiteral("--host"), QStringLiteral("127.0.0.1"),
            QStringLiteral("--port"), QString::number(port),
            QStringLiteral("--api-key-file"), keyfile,
            QStringLiteral("--offline"),
            QStringLiteral("--no-webui"),
            QStringLiteral("--log-disable"),
            QStringLiteral("-c"), QStringLiteral("8192"),
            QStringLiteral("-np"), QStringLiteral("1"),
            QStringLiteral("--fit"), QStringLiteral("on"),
            QStringLiteral("--fit-target"), QStringLiteral("1536"),
            QStringLiteral("--reasoning"), QStringLiteral("off"),
            QStringLiteral("-b"), QStringLiteral("512"),
            QStringLiteral("-ub"), QStringLiteral("256"),
        };
        spec.workingDir = folder;
        spec.env = serverEnv(localOpts.homeDir);
        spec.noWindow = true;

        mma::diag::info(QStringLiteral("Запуск локального GGUF для группировки | parts=%1").arg(parts.size()));
        auto proc = std::shared_ptr<ILocalProcess>(startLocalProcess(spec).release());
        auto cleanup = [proc, tempDir, termMs = localOpts.stopTerminateTimeoutMs,
                        killMs = localOpts.stopKillTimeoutMs]() {
            if (proc) {
                stopChildProcess(*proc, termMs, killMs);
            }
            tempDir->remove();
        };

        try {
            QElapsedTimer timer;
            timer.start();
            bool ready = false;
            while (timer.elapsed() < localOpts.startupTimeoutMs) {
                runCheck(check);
                if (!proc->isRunning()) {
                    throw ModelError(
                        QStringLiteral("Не удалось загрузить файл GGUF. Проверьте свободную видеопамять."));
                }
                LoopbackHttpRequest hreq;
                hreq.host = QStringLiteral("127.0.0.1");
                hreq.port = port;
                hreq.method = QStringLiteral("GET");
                hreq.path = QStringLiteral("/health");
                hreq.headers.insert(QStringLiteral("Authorization"), QStringLiteral("Bearer ") + secret);
                hreq.timeoutMs = 1000;
                const LoopbackHttpResponse hresp = loopbackHttpRawRequest(hreq, check);
                if (hresp.transportError.isEmpty() && hresp.statusCode == 200) {
                    ready = true;
                    break;
                }
                sleepInterruptibleMs(localOpts.pollIntervalMs, check);
            }
            if (!ready) {
                throw ModelError(QStringLiteral("Истекло время запуска модели GGUF."));
            }
        } catch (...) {
            cleanup();
            throw;
        }

        ChatSession s;
        s.resolvedModel_ = QFileInfo(parts.front()).completeBaseName();
        s.cleanupFn_ = std::move(cleanup);
        s.chatFn_ = [port, secret, check](const std::vector<ChatMessage>& messages) {
            return chatLocalOpenAi(QStringLiteral("127.0.0.1"), port, messages, {}, secret,
                                   2600, 240000, QStringLiteral("Unsloth (GGUF)"), check);
        };
        return s;
    }

    throw ModelError(QStringLiteral("Неподдерживаемый режим ИИ: %1.").arg(endpoint.mode));
}

namespace {

QString orderPromptText() {
    return QStringLiteral(
        "You organize a user's local manga / doujinshi chapters into the correct reading order. "
        "Input is a JSON list of items with numeric ids and folder/title names (often Japanese, romaji, or English). "
        "Sort ALL given ids from first chapter to last chapter based on chapter/volume numbers, Roman numerals, "
        "Japanese markers (Zenpen/前編 < Chuhen/中編 < Kouhen/後編, base work < Zoku/続 < 2 < 3 < Final/Saishu < Extra/Omake/Bangai), "
        "and sequel/title clues. Keep every input id exactly once. "
        "Write a very short Russian explanation (1 sentence) in 'reason'. "
        "Return ONLY valid JSON: {\"title\": \"...\", \"order\": [1, 2, ...], \"reason\": \"...\"}.");
}

QString conflictOrderPromptText() {
    return QStringLiteral(
        "You are an expert manga & Japanese doujinshi archivist verifying reading order across multiple online catalogs. "
        "Input JSON contains: (1) 'chapters' with numeric id, folder name, Japanese title, pages, language, event tag "
        "(e.g. C86, COMITIA108) and per-site findings (Japanese retail stores marked jp_store=true: DLsite / DLsite Books, "
        "BookWalker JP, Rakuten Kobo JP, Melonbooks, DoujinLabo/FANZA official release dates and store series order; plus "
        "E-Hentai/ExHentai/Chaika upload dates and AniList relations), and (2) 'warnings' listing detected discrepancies.\n"
        "Rules:\n"
        "- STRICT TOP PRIORITY: Japanese retail stores where the manga is officially sold (DLsite / DLsite Books, "
        "BookWalker JP, Rakuten Kobo JP, FANZA/DMM/DoujinLabo, Melonbooks, Comic Cmoa, Amazon JP). "
        "Verify BOTH when each chapter/volume appeared on that Japanese store AND the exact series order listed on that store's site, "
        "and ALWAYS prioritize that Japanese store over scanlation/upload sites (E-Hentai, ExHentai, Chaika, nHentai) or Western databases.\n"
        "- Only when no Japanese retail store lists the work, fall back to Comiket/COMITIA print event dates and explicit sequel numbers "
        "(Part 1 < Part 2, Zenpen < Kouhen).\n"
        "- If the list clearly contains MULTIPLE UNRELATED stories/series of the same author, separate them into multiple objects in 'groups', "
        "each in chronological reading order. If they belong to one story/series, put them into a single group.\n"
        "- Every input id must appear at most once (keep all chapters unless clearly duplicate translations — if duplicates exist, keep them right after the main chapter and warn in 'warnings').\n"
        "- Explain in plain Russian ('summary' and 'warnings') which Japanese store confirmed the chronology and why conflicts between sites were resolved this way, and flag compilations (Soushuuhen) or different languages.\n"
        "Return ONLY valid JSON:\n"
        "{\"summary\": \"Короткий вывод на русском\", "
        "\"warnings\": [\"Предупреждение о расхождении сайтов или дублях на русском\"], "
        "\"groups\": [{\"title\": \"Чистое название истории\", \"ids\": [1, 2, 3], \"note\": \"Короткое пояснение порядка\"}]}");
}

QString clusterPromptText() {
    return QStringLiteral(
        "You organize a user's local manga / doujinshi folders (possibly from the same author) into separate stories "
        "and put each story's chapters in reading order. "
        "Input is a JSON list of items with numeric ids and titles (may be in Japanese, romaji, or English). "
        "Group together items that belong to the SAME story/series (including sequels, parts, or translations of the same story). "
        "Do NOT merge completely unrelated stories just because the author is the same. "
        "Put each group's ids in chronological reading order. Every input id must appear at most once. "
        "For each group, give a clean 'title', the ordered 'ids' list, and a short Russian 'note' (1 sentence). "
        "Return ONLY valid JSON: {\"groups\": [{\"title\": \"...\", \"ids\": [1, 2], \"note\": \"...\"}]}.");
}

QString relationsPromptText() {
    return QStringLiteral(
        "You are an expert manga & Japanese doujinshi archivist building an AniDB-style relation graph for local folders. "
        "Input JSON has 'works' (each with short id W1, W2..., folder name, title, author, pages, lang), "
        "optional 'author_hint', and optional 'existing_links'.\n"
        "Rules:\n"
        "- When determining chronological release order (when web search is available), STRICTLY PRIORITIZE Japanese retail stores "
        "selling the manga (DLsite / DLsite Books, BookWalker JP, Rakuten Kobo JP, FANZA/DMM/DoujinLabo, Melonbooks, Comic Cmoa, Amazon JP): "
        "check when each release appeared on that Japanese store AND the exact series order listed on that store's site over scanlation upload dates.\n"
        "- Link chapters of the SAME story in chronological reading order using edges with kind='sequel' (earlier -> later).\n"
        "- Never create cycles in 'sequel' edges.\n"
        "- Use kind='extra' for bonuses/omake/epilogues/fanbooks, kind='alt' for another translation/uncensored/edition "
        "of the exact same chapter, and kind='related' for spin-offs or shared universe.\n"
        "- Do NOT link completely unrelated stories just because they share an author.\n"
        "- If an item has an empty author and clearly belongs to an author seen in other items or 'author_hint', "
        "suggest it in 'author_updates' (e.g. {\"W4\": \"Author Name\"}).\n"
        "- If a numbered chapter is clearly missing between existing chapters (e.g. Ch. 1 and Ch. 3 exist, Ch. 2 is missing), "
        "you may add a placeholder in 'missing' with id 'M1', 'M2'... and link it in 'edges'.\n"
        "- Write 'summary' and edge 'note' in short plain Russian.\n"
        "Return ONLY valid JSON:\n"
        "{\"series_title\": \"...\", \"summary\": \"Короткое пояснение на русском\", "
        "\"author_updates\": {}, \"missing\": [], "
        "\"edges\": [{\"from\": \"W1\", \"to\": \"W2\", \"kind\": \"sequel\", \"note\": \"Часть 1 -> Часть 2\"}]}");
}

QString identifyAuthorPromptText() {
    return QStringLiteral(
        "You are an expert manga & Japanese doujinshi archivist. "
        "Input JSON contains 'works' (list of local folders/archives with numeric id, folder name, parsed title, "
        "current_author, pages, lang, codes) and 'known_library_authors' (sample of authors already in the user's library).\n"
        "Task: For each work, use web search (when available) to verify the exact author / circle on manga & doujinshi catalogs "
        "(E-Hentai, DLsite, MangaUpdates, MangaDex, AniList, Chaika, Melonbooks, BookWalker JP, Pixiv, etc.).\n"
        "Rules:\n"
        "- Format doujinshi authors as 'Circle (Artist)' when both are known, or 'Artist' / 'Circle' otherwise.\n"
        "- If the true author matches someone in 'known_library_authors', prefer that EXACT spelling so no duplicate is created.\n"
        "- NEVER guess or fabricate an author! If you cannot reliably verify the author, return author='' and confidence='low'.\n"
        "- Optionally include cleaned 'title' (only if current title is broken/missing), 'title_jp', 'release_date' (YYYY-MM-DD or YYYY), "
        "'source_url' (direct catalog URL where you verified it), and a short 1-sentence Russian 'reason'.\n"
        "Return ONLY valid JSON:\n"
        "{\"items\": [{\"id\": 1, \"author\": \"Circle (Artist)\", \"title\": \"\", \"title_jp\": \"\", "
        "\"release_date\": \"\", \"source_url\": \"https://...\", \"confidence\": \"high\", "
        "\"reason\": \"Найдено на ... (коротко по-русски)\"}]}");
}

void emitProgress(const AiProgressFn& progress, int done, int total, const QString& text) {
    if (progress) {
        progress(done, total, text);
    }
}

JsonObject itemBriefJson(int idx, const Item& item) {
    const QString name = item.isArchive ? QFileInfo(item.path).completeBaseName() : winFileName(item.path);
    JsonObject obj;
    obj.insert(QStringLiteral("id"), idx);
    obj.insert(QStringLiteral("name"), name.left(220));
    obj.insert(QStringLiteral("title"), item.title.left(180));
    obj.insert(QStringLiteral("pages"), static_cast<int>(item.pages.size()));
    obj.insert(QStringLiteral("lang"), item.lang);
    return obj;
}

std::optional<int> parseJsonIntId(const JsonValue& v) {
    if (v.isInt64()) {
        return static_cast<int>(v.toInt64());
    }
    if (v.isUInt64()) {
        return static_cast<int>(v.toUInt64());
    }
    if (v.isString()) {
        bool ok = false;
        const int parsed = v.toString().trimmed().toInt(&ok);
        if (ok) {
            return parsed;
        }
    }
    return std::nullopt;
}

QString jsonTokenToString(const JsonValue& v) {
    if (v.isNull() || v.isBool()) {
        return {};
    }
    if (v.isInt64()) {
        return QString::number(v.toInt64());
    }
    if (v.isUInt64()) {
        return QString::number(v.toUInt64());
    }
    if (v.isString()) {
        return v.toString().trimmed();
    }
    return {};
}

QString endpointSourceLabel(const AIEndpoint& endpoint, const QString& fallback = QStringLiteral("ИИ")) {
    if (endpoint.mode == QStringLiteral("unsloth_studio")) {
        return QStringLiteral("Unsloth Studio");
    }
    if (endpoint.mode == QStringLiteral("gguf")) {
        return QStringLiteral("Unsloth (GGUF)");
    }
    if (endpoint.mode == QStringLiteral("cloud_api")) {
        return QStringLiteral("Облачный API");
    }
    if (endpoint.mode == QStringLiteral("server")) {
        return QStringLiteral("Локальный сервер");
    }
    if (endpoint.mode == QStringLiteral("cli_agent")) {
        if (endpoint.target == QStringLiteral("codex_cli")) return QStringLiteral("OpenAI Codex");
        if (endpoint.target == QStringLiteral("agy_cli")) return QStringLiteral("Google Antigravity");
        if (endpoint.target == QStringLiteral("claude_cli")) return QStringLiteral("Claude Code");
        if (endpoint.target == QStringLiteral("gemini_cli")) return QStringLiteral("Gemini CLI");
        return QStringLiteral("Внешний агент");
    }
    return fallback;
}

AIOrderResolution parseOrderResolutionDict(const JsonObject& data,
                                           const std::vector<Item>& items,
                                           const QMap<QString, QString>& idMap) {
    QHash<QString, const Item*> byUid;
    QHash<QString, QString> lookup;
    for (auto it = idMap.constBegin(); it != idMap.constEnd(); ++it) {
        lookup.insert(it.key(), it.value());
    }
    for (std::size_t idx = 0; idx < items.size(); ++idx) {
        const Item& it = items[idx];
        byUid.insert(it.uid, &it);
        const QString numStr = QString::number(idx + 1);
        if (!lookup.contains(numStr)) {
            lookup.insert(numStr, it.uid);
        }
        const QString wCode = QStringLiteral("W%1").arg(idx + 1);
        if (!lookup.contains(wCode)) {
            lookup.insert(wCode, it.uid);
        }
        lookup.insert(it.uid, it.uid);
        lookup.insert(winFileName(it.path), it.uid);
    }

    auto resolve = [&](const JsonValue& tok) -> const Item* {
        const QString s = jsonTokenToString(tok);
        if (s.isEmpty()) {
            return nullptr;
        }
        const auto uidIt = lookup.constFind(s);
        if (uidIt == lookup.constEnd()) {
            return nullptr;
        }
        return byUid.value(uidIt.value(), nullptr);
    };

    std::vector<ProposedGroup> groups;
    QSet<QString> usedUids;

    const JsonValue* groupsVal = data.find(QStringLiteral("groups"));
    const JsonValue* orderVal = data.find(QStringLiteral("order"));
    if (groupsVal && groupsVal->isArray() && !groupsVal->asArray().empty()) {
        for (const JsonValue& entryVal : groupsVal->asArray()) {
            if (!entryVal.isObject()) {
                continue;
            }
            const JsonObject& entry = entryVal.asObject();
            const JsonValue* idsVal = entry.find(QStringLiteral("ids"));
            if (!idsVal || !idsVal->isArray()) {
                idsVal = entry.find(QStringLiteral("order"));
            }
            std::vector<Item> members;
            if (idsVal && idsVal->isArray()) {
                for (const JsonValue& rawId : idsVal->asArray()) {
                    const Item* it = resolve(rawId);
                    if (it && !usedUids.contains(it->uid)) {
                        usedUids.insert(it->uid);
                        members.push_back(*it);
                    }
                }
            }
            if (!members.empty()) {
                QString title = entry.value(QStringLiteral("title")).toString().trimmed();
                if (title.isEmpty()) {
                    title = members.front().title;
                }
                QString note = entry.value(QStringLiteral("note")).toString().trimmed();
                if (note.isEmpty()) {
                    note = entry.value(QStringLiteral("reason")).toString().trimmed();
                }
                groups.push_back(ProposedGroup{title, std::move(members), note});
            }
        }
    } else if (orderVal && orderVal->isArray() && !orderVal->asArray().empty()) {
        std::vector<Item> members;
        for (const JsonValue& rawId : orderVal->asArray()) {
            const Item* it = resolve(rawId);
            if (it && !usedUids.contains(it->uid)) {
                usedUids.insert(it->uid);
                members.push_back(*it);
            }
        }
        for (const Item& it : items) {
            if (!usedUids.contains(it.uid)) {
                usedUids.insert(it.uid);
                members.push_back(it);
            }
        }
        if (!members.empty()) {
            QString title = data.value(QStringLiteral("title")).toString().trimmed();
            if (title.isEmpty()) {
                title = data.value(QStringLiteral("series_title")).toString().trimmed();
            }
            if (title.isEmpty()) {
                title = members.front().title;
            }
            QString note = data.value(QStringLiteral("reason")).toString().trimmed();
            if (note.isEmpty()) {
                note = data.value(QStringLiteral("summary")).toString().trimmed();
            }
            groups.push_back(ProposedGroup{title, std::move(members), note});
        }
    }

    if (groups.empty()) {
        throw ModelError(QStringLiteral("ИИ не вернул ни одной группы или порядка глав."));
    }

    QStringList warnings;
    if (const JsonValue* wVal = data.find(QStringLiteral("warnings")); wVal && wVal->isArray()) {
        for (const JsonValue& w : wVal->asArray()) {
            const QString s = w.toString().trimmed();
            if (!s.isEmpty()) {
                warnings.append(s);
            }
        }
    }
    QString summary = data.value(QStringLiteral("summary")).toString().trimmed();
    if (summary.isEmpty()) {
        summary = data.value(QStringLiteral("reason")).toString().trimmed();
    }
    return AIOrderResolution{std::move(groups), summary, warnings};
}

}  // namespace

ProposedGroup orderChaptersWithAi(const std::vector<Item>& items,
                                  const AIEndpoint& endpoint,
                                  Store* store,
                                  const AiProgressFn& progress,
                                  const std::function<void()>& check) {
    if (items.size() < 2) {
        return ProposedGroup{items.empty() ? QString{} : items.front().title,
                             items,
                             QStringLiteral("Всего одна глава")};
    }

    JsonArray briefs;
    briefs.reserve(items.size());
    for (std::size_t i = 0; i < items.size(); ++i) {
        briefs.push_back(JsonValue(itemBriefJson(static_cast<int>(i + 1), items[i])));
    }

    const QString cacheKey =
        QStringLiteral("ai_order/") +
        identifier(JsonArray{endpoint.mode, endpoint.target, endpoint.modelName, JsonValue(briefs)});

    JsonObject data;
    bool hitCache = false;
    if (store) {
        const auto cached = store->get(cacheKey);
        if (cached.has_value() && cached->isObject()) {
            const JsonValue* ov = cached->asObject().find(QStringLiteral("order"));
            if (ov && ov->isArray()) {
                data = cached->asObject();
                hitCache = true;
            }
        }
    }

    if (!hitCache) {
        emitProgress(progress, 0, 1, QStringLiteral("Подключение к ИИ…"));
        ChatSession session = ChatSession::open(endpoint, check);
        runCheck(check);
        emitProgress(progress, 0, 1, QStringLiteral("ИИ анализирует порядок глав…"));
        JsonObject reqObj;
        reqObj.insert(QStringLiteral("chapters"), JsonValue(briefs));
        const QString raw = session.send({
            {QStringLiteral("system"), orderPromptText()},
            {QStringLiteral("user"), dumpJson(JsonValue(std::move(reqObj)))},
        });
        data = extractAiJsonObject(raw);
        if (store) {
            store->set(cacheKey, JsonValue(data));
        }
    }
    emitProgress(progress, 1, 1, QStringLiteral("Готово"));

    std::vector<Item> ordered;
    ordered.reserve(items.size());
    QSet<int> seen;
    if (const JsonValue* orderVal = data.find(QStringLiteral("order")); orderVal && orderVal->isArray()) {
        for (const JsonValue& rawId : orderVal->asArray()) {
            const auto num = parseJsonIntId(rawId);
            if (num.has_value() && *num >= 1 && *num <= static_cast<int>(items.size()) &&
                !seen.contains(*num)) {
                seen.insert(*num);
                ordered.push_back(items[static_cast<std::size_t>(*num - 1)]);
            }
        }
    }
    for (int i = 1; i <= static_cast<int>(items.size()); ++i) {
        if (!seen.contains(i)) {
            ordered.push_back(items[static_cast<std::size_t>(i - 1)]);
        }
    }

    QString title = data.value(QStringLiteral("title")).toString().trimmed();
    if (title.isEmpty()) {
        title = items.front().title;
    }
    QString note = data.value(QStringLiteral("reason")).toString().trimmed();
    if (note.isEmpty()) {
        note = QStringLiteral("Порядок предложен ИИ");
    }
    return ProposedGroup{title, std::move(ordered), note};
}

AIOrderResolution resolveOrderWithAi(const std::vector<Item>& items,
                                     const OrderReport* siteReport,
                                     const AIEndpoint& endpoint,
                                     Store* store,
                                     const AiProgressFn& progress,
                                     const std::function<void()>& check) {
    if (items.size() < 2) {
        ProposedGroup g{items.empty() ? QString{} : items.front().title,
                        items,
                        QStringLiteral("Всего одна глава")};
        return AIOrderResolution{{std::move(g)}, QStringLiteral("Всего одна глава."), {}};
    }

    JsonObject payload;
    QMap<QString, QString> idMap;
    if (siteReport != nullptr) {
        payload = siteReport->toAiPayload();
        if (const JsonValue* chVal = payload.find(QStringLiteral("chapters")); chVal && chVal->isArray()) {
            for (const JsonValue& entry : chVal->asArray()) {
                if (!entry.isObject()) continue;
                const JsonObject& ch = entry.asObject();
                const QString idKey = jsonTokenToString(ch.value(QStringLiteral("id")));
                const QString uid = ch.value(QStringLiteral("uid")).toString();
                if (!idKey.isEmpty() && !uid.isEmpty()) {
                    idMap.insert(idKey, uid);
                }
            }
        }
    } else {
        JsonArray briefs;
        briefs.reserve(items.size());
        for (std::size_t i = 0; i < items.size(); ++i) {
            briefs.push_back(JsonValue(itemBriefJson(static_cast<int>(i + 1), items[i])));
            idMap.insert(QString::number(i + 1), items[i].uid);
        }
        payload.insert(QStringLiteral("chapters"), JsonValue(std::move(briefs)));
        payload.insert(QStringLiteral("warnings"), JsonValue(JsonArray{}));
        payload.insert(QStringLiteral("source_orders"), JsonValue(JsonArray{}));
    }

    const QString cacheKey =
        QStringLiteral("ai_resolve/") +
        identifier(JsonArray{endpoint.mode, endpoint.target, endpoint.modelName, JsonValue(payload)});

    JsonObject data;
    bool hitCache = false;
    if (store) {
        const auto cached = store->get(cacheKey);
        if (cached.has_value() && cached->isObject()) {
            const JsonObject& obj = cached->asObject();
            const JsonValue* gv = obj.find(QStringLiteral("groups"));
            const JsonValue* ov = obj.find(QStringLiteral("order"));
            if ((gv && gv->isArray() && !gv->asArray().empty()) ||
                (ov && ov->isArray() && !ov->asArray().empty())) {
                data = obj;
                hitCache = true;
            }
        }
    }

    if (!hitCache) {
        const QString who = endpointSourceLabel(endpoint, QStringLiteral("локальному ИИ"));
        emitProgress(progress, 0, 1, QStringLiteral("Запуск: %1…").arg(who));
        ChatSession session = ChatSession::open(endpoint, check);
        runCheck(check);
        emitProgress(progress, 0, 1, QStringLiteral("%1: сверка порядка и расхождений сайтов…").arg(who));
        const QString raw = session.send({
            {QStringLiteral("system"), conflictOrderPromptText()},
            {QStringLiteral("user"), dumpJson(JsonValue(payload))},
        });
        data = extractAiJsonObject(raw);
        if (store) {
            store->set(cacheKey, JsonValue(data));
        }
    }
    emitProgress(progress, 1, 1, QStringLiteral("Готово"));
    return parseOrderResolutionDict(data, items, idMap);
}

OrderAuditPromptResult buildOrderAuditExternalPrompt(const std::vector<Item>& items,
                                                     const OrderReport* siteReport,
                                                     const QString& authorHint) {
    JsonObject payload;
    QMap<QString, QString> shortMap;

    if (siteReport != nullptr) {
        payload = siteReport->toAiPayload();
        if (JsonValue* chVal = payload.find(QStringLiteral("chapters")); chVal && chVal->isArray()) {
            JsonArray rewritten;
            for (const JsonValue& entry : chVal->asArray()) {
                if (!entry.isObject()) continue;
                JsonObject ch = entry.asObject();
                const QString idStr = jsonTokenToString(ch.value(QStringLiteral("id")));
                const QString uid = ch.value(QStringLiteral("uid")).toString();
                const QString code = QStringLiteral("W%1").arg(idStr);
                shortMap.insert(code, uid);
                shortMap.insert(idStr, uid);
                ch.insert(QStringLiteral("id"), code);
                rewritten.push_back(JsonValue(std::move(ch)));
            }
            payload.insert(QStringLiteral("chapters"), JsonValue(std::move(rewritten)));
        }
    } else {
        JsonArray chapters;
        for (std::size_t idx = 0; idx < items.size(); ++idx) {
            const Item& it = items[idx];
            const QString numStr = QString::number(idx + 1);
            const QString code = QStringLiteral("W%1").arg(idx + 1);
            shortMap.insert(code, it.uid);
            shortMap.insert(numStr, it.uid);

            JsonObject ch;
            ch.insert(QStringLiteral("id"), code);
            ch.insert(QStringLiteral("folder"), winFileName(it.path));
            ch.insert(QStringLiteral("title"), it.title);
            ch.insert(QStringLiteral("author"), it.author);
            ch.insert(QStringLiteral("lang"), it.lang);
            ch.insert(QStringLiteral("pages"), static_cast<int>(it.pages.size()));
            chapters.push_back(JsonValue(std::move(ch)));
        }
        payload.insert(QStringLiteral("author_hint"), authorHint);
        payload.insert(QStringLiteral("warnings"), JsonValue(JsonArray{}));
        payload.insert(QStringLiteral("chapters"), JsonValue(std::move(chapters)));
    }

    const QByteArray prettyJson =
        QJsonDocument::fromJson(dumpJsonUtf8(JsonValue(payload))).toJson(QJsonDocument::Indented);

    const QString prompt =
        QStringLiteral(
            "Помоги проверить и расставить правильный хронологический порядок чтения для глав из моей «Сборки» в Manga Manager AI.\n"
            "Ниже — список глав и то, что программа уже автоматически нашла на сайтах (японские магазины DLsite, BookWalker JP, Rakuten Kobo JP, "
            "DoujinLabo/FANZA, Melonbooks, а также E-Hentai, Chaika и даты Comiket/COMITIA), плюс найденные расхождения.\n"
            "Пожалуйста:\n"
            "1. Главный приоритет — японские сайты-магазины, где официально продаётся эта манга (DLsite / DLsite Books, BookWalker JP, Rakuten Kobo JP, "
            "FANZA/DMM/DoujinLabo, Melonbooks, Comic Cmoa, Amazon JP). Сверь, когда каждая часть появилась на этом японском сайте и в каком порядке она указана "
            "в серии на их сайте — при расхождениях отдавай строгий приоритет именно японскому сайту-продавцу, а не датам загрузки переводов на E-Hentai/Chaika.\n"
            "2. Если среди папок смешаны РАЗНЫЕ отдельные истории одного автора — раздели их на разные группы в массиве groups.\n"
            "3. Предупреди в warnings, если на каких-то сайтах были ошибки, перепутаны даты загрузки или есть дубликаты / сборники (Soushuuhen).\n\n"
            "Верни ТОЛЬКО JSON вот такого формата (или отправь его напрямую через MCP-инструмент propose_builder_order):\n"
            "```json\n"
            "{\n"
            "  \"summary\": \"Короткий вывод на русском, с какого японского магазина взят правильный порядок\",\n"
            "  \"warnings\": [\"На E-Hentai дата загрузки была позже, верный порядок взят с DLsite / BookWalker JP...\"],\n"
            "  \"groups\": [\n"
            "    {\"title\": \"Название серии 1\", \"ids\": [\"W2\", \"W1\"], \"note\": \"DLsite 2024-05 -> 2024-08\"}\n"
            "  ]\n"
            "}\n"
            "```\n\n"
            "Данные Сборки и сверки сайтов:\n") +
        QString::fromUtf8(prettyJson);

    return OrderAuditPromptResult{prompt, shortMap};
}

AIOrderResolution parseOrderAuditReply(const QString& rawText,
                                       const std::vector<Item>& items,
                                       const QMap<QString, QString>& shortMap) {
    const JsonObject data = extractAiJsonObject(rawText);
    return parseOrderResolutionDict(data, items, shortMap);
}

std::vector<ProposedGroup> clusterAuthorWorksWithAi(const std::vector<Item>& items,
                                                    const AIEndpoint& endpoint,
                                                    Store* store,
                                                    const AiProgressFn& progress,
                                                    const std::function<void()>& check) {
    if (items.empty()) {
        return {};
    }
    const std::size_t count = std::min<std::size_t>(items.size(), 60);
    std::vector<Item> working(items.begin(), items.begin() + static_cast<std::ptrdiff_t>(count));

    JsonArray briefs;
    briefs.reserve(working.size());
    for (std::size_t i = 0; i < working.size(); ++i) {
        briefs.push_back(JsonValue(itemBriefJson(static_cast<int>(i + 1), working[i])));
    }

    const QString cacheKey =
        QStringLiteral("ai_cluster/") +
        identifier(JsonArray{endpoint.mode, endpoint.target, endpoint.modelName, JsonValue(briefs)});

    JsonObject data;
    bool hitCache = false;
    if (store) {
        const auto cached = store->get(cacheKey);
        if (cached.has_value() && cached->isObject()) {
            const JsonValue* gv = cached->asObject().find(QStringLiteral("groups"));
            if (gv && gv->isArray()) {
                data = cached->asObject();
                hitCache = true;
            }
        }
    }

    if (!hitCache) {
        emitProgress(progress, 0, 1, QStringLiteral("Подключение к ИИ…"));
        ChatSession session = ChatSession::open(endpoint, check);
        runCheck(check);
        emitProgress(progress, 0, 1, QStringLiteral("ИИ разбирает работы по историям…"));
        JsonObject reqObj;
        reqObj.insert(QStringLiteral("works"), JsonValue(briefs));
        const QString raw = session.send({
            {QStringLiteral("system"), clusterPromptText()},
            {QStringLiteral("user"), dumpJson(JsonValue(std::move(reqObj)))},
        });
        data = extractAiJsonObject(raw);
        if (store) {
            store->set(cacheKey, JsonValue(data));
        }
    }
    emitProgress(progress, 1, 1, QStringLiteral("Готово"));

    QSet<int> used;
    std::vector<ProposedGroup> groups;
    if (const JsonValue* gv = data.find(QStringLiteral("groups")); gv && gv->isArray()) {
        for (const JsonValue& entryVal : gv->asArray()) {
            if (!entryVal.isObject()) {
                continue;
            }
            const JsonObject& entry = entryVal.asObject();
            std::vector<Item> members;
            if (const JsonValue* idsVal = entry.find(QStringLiteral("ids")); idsVal && idsVal->isArray()) {
                for (const JsonValue& rawId : idsVal->asArray()) {
                    const auto num = parseJsonIntId(rawId);
                    if (num.has_value() && *num >= 1 && *num <= static_cast<int>(working.size()) &&
                        !used.contains(*num)) {
                        used.insert(*num);
                        members.push_back(working[static_cast<std::size_t>(*num - 1)]);
                    }
                }
            }
            if (!members.empty()) {
                QString title = entry.value(QStringLiteral("title")).toString().trimmed();
                if (title.isEmpty()) {
                    title = members.front().title;
                }
                const QString note = entry.value(QStringLiteral("note")).toString().trimmed();
                groups.push_back(ProposedGroup{title, std::move(members), note});
            }
        }
    }

    std::stable_sort(groups.begin(), groups.end(), [](const ProposedGroup& a, const ProposedGroup& b) {
        return a.items.size() > b.items.size();
    });
    return groups;
}

ExternalProposal proposeRelationsWithAi(const std::vector<Item>& items,
                                        const std::vector<GraphEdge>& existingEdges,
                                        const AIEndpoint& endpoint,
                                        const QString& authorLabel,
                                        Store* store,
                                        const AiProgressFn& progress,
                                        const std::function<void()>& check,
                                        const QString& sourceLabel) {
    const std::size_t count = std::min<std::size_t>(items.size(), 60);
    if (count < 2) {
        throw ModelError(QStringLiteral("На графе меньше двух папок — связывать нечего."));
    }
    std::vector<Item> working(items.begin(), items.begin() + static_cast<std::ptrdiff_t>(count));

    QMap<QString, QString> shortMap;
    QHash<QString, QString> uidToShort;
    JsonArray worksArr;
    worksArr.reserve(working.size());
    for (std::size_t idx = 0; idx < working.size(); ++idx) {
        const Item& it = working[idx];
        const QString code = QStringLiteral("W%1").arg(idx + 1);
        shortMap.insert(code, it.uid);
        uidToShort.insert(it.uid, code);

        JsonObject w;
        w.insert(QStringLiteral("id"), code);
        w.insert(QStringLiteral("folder"), winFileName(it.path));
        w.insert(QStringLiteral("title"), it.title.left(180));
        w.insert(QStringLiteral("author"), it.author);
        w.insert(QStringLiteral("pages"), static_cast<int>(it.pages.size()));
        w.insert(QStringLiteral("lang"), it.lang);
        worksArr.push_back(JsonValue(std::move(w)));
    }

    JsonArray knownLinks;
    for (const GraphEdge& e : existingEdges) {
        if (e.origin == QStringLiteral("auto")) {
            continue;
        }
        const auto sIt = uidToShort.constFind(e.src);
        const auto dIt = uidToShort.constFind(e.dst);
        if (sIt != uidToShort.constEnd() && dIt != uidToShort.constEnd()) {
            JsonObject link;
            link.insert(QStringLiteral("from"), sIt.value());
            link.insert(QStringLiteral("to"), dIt.value());
            link.insert(QStringLiteral("kind"), e.kind);
            knownLinks.push_back(JsonValue(std::move(link)));
        }
    }

    JsonObject payload;
    payload.insert(QStringLiteral("works"), JsonValue(std::move(worksArr)));
    if (!authorLabel.isEmpty()) {
        payload.insert(QStringLiteral("author_hint"), authorLabel);
    }
    if (!knownLinks.empty()) {
        payload.insert(QStringLiteral("existing_links"), JsonValue(std::move(knownLinks)));
    }

    const QString labelWho =
        sourceLabel.trimmed().isEmpty() ? endpointSourceLabel(endpoint) : sourceLabel.trimmed();

    const QString cacheKey =
        QStringLiteral("ai_relations/") +
        identifier(JsonArray{endpoint.mode, endpoint.target, endpoint.modelName, JsonValue(payload)});

    JsonObject data;
    bool hitCache = false;
    if (store) {
        const auto cached = store->get(cacheKey);
        if (cached.has_value() && cached->isObject()) {
            const JsonObject& obj = cached->asObject();
            const JsonValue* ev = obj.find(QStringLiteral("edges"));
            const JsonValue* av = obj.find(QStringLiteral("author_updates"));
            const JsonValue* mv = obj.find(QStringLiteral("missing"));
            if ((ev && ev->isArray() && !ev->asArray().empty()) ||
                (av && av->isObject() && !av->asObject().empty()) ||
                (mv && mv->isArray() && !mv->asArray().empty())) {
                data = obj;
                hitCache = true;
            }
        }
    }

    if (!hitCache) {
        emitProgress(progress, 0, 1, QStringLiteral("Подключение: %1…").arg(labelWho));
        ChatSession session = ChatSession::open(endpoint, check);
        runCheck(check);
        emitProgress(progress, 0, 1,
                     QStringLiteral("%1 анализирует связи (%2 папок)…")
                         .arg(labelWho)
                         .arg(working.size()));
        const QString raw = session.send({
            {QStringLiteral("system"), relationsPromptText()},
            {QStringLiteral("user"), dumpJson(JsonValue(payload))},
        });
        data = extractAiJsonObject(raw);
        if (store) {
            store->set(cacheKey, JsonValue(data));
        }
    }
    emitProgress(progress, 1, 1, QStringLiteral("Готово"));

    try {
        return parseExternalAiReply(dumpJson(JsonValue(data)), working, shortMap, labelWho);
    } catch (const mma::diag::AppError& exc) {
        throw ModelError(QString::fromUtf8(exc.what()));
    }
}

std::vector<AIIdentifiedWork> identifyAuthorsWithAi(const std::vector<Item>& items,
                                                    const QMap<QString, QString>& existingAuthorMap,
                                                    const AIEndpoint& endpoint,
                                                    Store* /*store*/,
                                                    const AiProgressFn& progress,
                                                    const std::function<void()>& check) {
    if (items.empty()) {
        return {};
    }
    const std::size_t count = std::min<std::size_t>(items.size(), 20);
    std::vector<Item> working(items.begin(), items.begin() + static_cast<std::ptrdiff_t>(count));

    QSet<QString> hintWords;
    for (const Item& it : working) {
        const QString combined = key(winFileName(it.path) + QLatin1Char(' ') + it.title);
        for (const QString& tok : combined.split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
            if (tok.size() >= 3) {
                hintWords.insert(tok);
            }
        }
    }

    QSet<QString> uniqueKnown;
    for (auto it = existingAuthorMap.constBegin(); it != existingAuthorMap.constEnd(); ++it) {
        if (!it.value().trimmed().isEmpty()) {
            uniqueKnown.insert(it.value());
        }
    }
    QStringList allKnown = uniqueKnown.values();
    std::sort(allKnown.begin(), allKnown.end());

    QStringList prioritized;
    QStringList remaining;
    for (const QString& author : allKnown) {
        const QString ak = key(author);
        bool matchesHint = false;
        for (const QString& w : hintWords) {
            if (ak.contains(w)) {
                matchesHint = true;
                break;
            }
        }
        if (matchesHint) {
            prioritized.append(author);
        } else {
            remaining.append(author);
        }
    }
    QStringList knownSample = prioritized + remaining;
    if (knownSample.size() > 120) {
        knownSample = knownSample.mid(0, 120);
    }

    JsonArray worksArr;
    worksArr.reserve(working.size());
    for (std::size_t idx = 0; idx < working.size(); ++idx) {
        const Item& it = working[idx];
        JsonObject w;
        w.insert(QStringLiteral("id"), static_cast<int>(idx + 1));
        w.insert(QStringLiteral("folder"), winFileName(it.path));
        w.insert(QStringLiteral("title"), it.title);
        w.insert(QStringLiteral("current_author"), it.author);
        w.insert(QStringLiteral("pages"), static_cast<int>(it.pages.size()));
        w.insert(QStringLiteral("lang"), it.lang);
        w.insert(QStringLiteral("codes"), toJsonArray(it.parsed.codes));
        worksArr.push_back(JsonValue(std::move(w)));
    }

    JsonObject payload;
    payload.insert(QStringLiteral("works"), JsonValue(std::move(worksArr)));
    payload.insert(QStringLiteral("known_library_authors"), toJsonArray(knownSample));

    const QString labelWho = endpointSourceLabel(endpoint);
    emitProgress(progress, 0, 1, QStringLiteral("Подключение: %1…").arg(labelWho));
    ChatSession session = ChatSession::open(endpoint, check);
    runCheck(check);
    emitProgress(progress, 0, 1,
                 QStringLiteral("%1 ищет авторов (%2 папок)…")
                     .arg(labelWho)
                     .arg(working.size()));
    const QString raw = session.send({
        {QStringLiteral("system"), identifyAuthorPromptText()},
        {QStringLiteral("user"), dumpJson(JsonValue(std::move(payload)))},
    });
    const JsonObject data = extractAiJsonObject(raw);

    QHash<int, JsonObject> byId;
    if (const JsonValue* iv = data.find(QStringLiteral("items")); iv && iv->isArray()) {
        for (const JsonValue& entry : iv->asArray()) {
            if (!entry.isObject()) continue;
            const JsonObject& obj = entry.asObject();
            const JsonValue* idVal = obj.find(QStringLiteral("id"));
            if (idVal && idVal->isInteger()) {
                byId.insert(static_cast<int>(idVal->toInt64()), obj);
            }
        }
    }

    std::vector<AIIdentifiedWork> results;
    results.reserve(working.size());
    for (std::size_t idx = 0; idx < working.size(); ++idx) {
        const Item& it = working[idx];
        const JsonObject rec = byId.value(static_cast<int>(idx + 1));
        const QString rawAuthor = rec.value(QStringLiteral("author")).toString().trimmed();
        const QString matchedAuthor =
            rawAuthor.isEmpty() ? QString{} : matchExistingAuthor(rawAuthor, existingAuthorMap);
        const bool matchedLib =
            !matchedAuthor.isEmpty() &&
            existingAuthorMap.contains(canonicalAuthorKey(matchedAuthor));
        QString conf = rec.value(QStringLiteral("confidence")).toString().trimmed().toLower();
        if (conf != QStringLiteral("high") && conf != QStringLiteral("medium") &&
            conf != QStringLiteral("low")) {
            conf = matchedAuthor.isEmpty() ? QStringLiteral("low") : QStringLiteral("medium");
        }
        QString url = rec.value(QStringLiteral("source_url")).toString().trimmed();
        if (!url.isEmpty() && !url.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive) &&
            !url.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive)) {
            url.clear();
        }
        results.push_back(AIIdentifiedWork{
            it,
            matchedAuthor,
            matchedLib,
            rec.value(QStringLiteral("title")).toString().trimmed(),
            rec.value(QStringLiteral("title_jp")).toString().trimmed(),
            rec.value(QStringLiteral("release_date")).toString().trimmed().left(16),
            url.left(500),
            conf,
            rec.value(QStringLiteral("reason")).toString().trimmed().left(300),
        });
    }

    emitProgress(progress, 1, 1, QStringLiteral("Готово"));
    return results;
}

}  // namespace mma::core
