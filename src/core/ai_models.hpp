#pragma once

#include "core/diagnostics.hpp"
#include "core/json_codec.hpp"

#include <QMap>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>
#include <vector>

namespace mma::core {

/// Error thrown for invalid, missing, or incompatible local/cloud/CLI model configurations.
class ModelError : public mma::diag::AppError {
public:
    explicit ModelError(const std::string& msg, std::string cause = {})
        : AppError(msg, "ModelError", std::move(cause)) {}
    explicit ModelError(const QString& msg, std::string cause = {})
        : AppError(msg.toUtf8().toStdString(), "ModelError", std::move(cause)) {}
};

struct ModelProfile {
    QString key;
    QString name;
    QString purpose;
    QString family;
    QString size;
    bool ollama = false;
    QString variant;

    QString engine() const {
        return ollama ? QStringLiteral("Ollama") : QStringLiteral("Unsloth");
    }

    bool operator==(const ModelProfile& other) const = default;
};

struct DiscoveredGguf {
    QString label;
    QString path;
    QString profileKey;

    bool operator==(const DiscoveredGguf& other) const = default;
};

inline constexpr const char* kDefaultModelProfileKey = "qwen27";

/// Ordered local model profiles matching Python 1.8.0 core/models.py (Qwen 27B default priority).
const std::vector<ModelProfile>& modelProfiles();

/// Find a profile by key ("qwen27", "qwen35", "gemma26", "qwen7", "ollama7"), or nullptr.
const ModelProfile* findModelProfile(const QString& key);

/// Effective home directory used for model discovery (respects ScopedModelHomeOverride for tests).
QString effectiveModelHomeDir(const QString& overrideHome = {});

/// RAII override for the user home directory during tests so real user models/paths are never touched.
class ScopedModelHomeOverride {
public:
    explicit ScopedModelHomeOverride(const QString& fakeHomeDir);
    ~ScopedModelHomeOverride();

    ScopedModelHomeOverride(const ScopedModelHomeOverride&) = delete;
    ScopedModelHomeOverride& operator=(const ScopedModelHomeOverride&) = delete;

private:
    std::optional<QString> previous_;
};

/// Expand a numbered multi-shard GGUF path (`*-00001-of-00002.gguf`) into all shard paths in order.
/// For a single-file GGUF, returns `{filePath}`. Throws ModelError on invalid shard numbering.
QStringList weightFiles(const QString& filePath);

/// Expected Unsloth llama-server.exe path under the home directory.
QString serverExe(const QString& homeDir = {});

/// Build subprocess environment for llama-server, prepending Unsloth Studio torch/lib to PATH if present.
QProcessEnvironment serverEnv(const QString& homeDir = {});

/// True if a GGUF filename is a non-chat auxiliary artifact (mmproj, mtp-, projector, whisper, asr, embed, rerank, tts).
bool isNonChatGgufFilename(const QString& fileName);

/// Discover candidate chat GGUF files in known local model directories (sorted per search pattern).
QStringList modelFiles(const QString& homeDir = {});

/// Discover first-file paths for known model profiles (requires all shards present on disk).
QMap<QString, QString> discoverModelPaths(const QString& homeDir = {});

/// Discover all runnable GGUF files (non-Ollama profile presets first, then extra complete GGUF files).
std::vector<DiscoveredGguf> discoverAllGguf(const QString& homeDir = {});

/// Legacy Ollama 7B GGUF discovery matching local_ai.discover().
QString discoverOllamaGguf(const QString& homeDir = {});

struct LocalModel {
    QString key;
    QString path;

    const ModelProfile& profile() const;
    QString name() const;

    /// Always returns the first shard path (`00001-of-NNNNN`) for split GGUFs, or `path` for single GGUFs.
    QString firstFile() const;

    /// Validate GGUF header(s), shard metadata, model family/size/variant, and Unsloth engine (if non-Ollama),
    /// returning the exact cache-key identity JsonValue matching Python LocalModel.identity().
    JsonValue identity(const QString& homeDir = {}) const;

    /// Stable SHA-256 cache token derived from identity().
    QString identityCacheKey(const QString& homeDir = {}) const;

    bool operator==(const LocalModel& other) const = default;
};

/// Wrap a raw path as legacy "ollama7" LocalModel (matching Python models.resolve).
LocalModel resolveLocalModel(const QString& rawPath);
LocalModel resolveLocalModel(const LocalModel& model);

/// Fingerprint helper matching Python local_ai.fingerprint(path_or_model).
JsonValue modelFingerprint(const QString& rawPath, const QString& homeDir = {});
JsonValue modelFingerprint(const LocalModel& model, const QString& homeDir = {});

/// RAII override for modelFingerprint() during deterministic research cache tests.
class ScopedModelFingerprintOverride {
public:
    using Fn = std::function<JsonValue(const LocalModel&)>;

    explicit ScopedModelFingerprintOverride(Fn fn);
    ~ScopedModelFingerprintOverride();

    ScopedModelFingerprintOverride(const ScopedModelFingerprintOverride&) = delete;
    ScopedModelFingerprintOverride& operator=(const ScopedModelFingerprintOverride&) = delete;

private:
    Fn previous_;
};

/// Resolve active local model selection honoring manual overrides while defaulting to Qwen 27B.
LocalModel selectLocalModel(const QString& preferredKey = {},
                            const QMap<QString, QString>& manualPaths = {},
                            const QString& homeDir = {});

}  // namespace mma::core
