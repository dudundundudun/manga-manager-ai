#pragma once

#include "core/json_codec.hpp"
#include "core/online.hpp"
#include "core/storage.hpp"

#include <QString>
#include <QStringList>

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace mma::core {

inline constexpr const char* kSmartVisionModuleId = "smart_vision";
inline constexpr int kSmartVisionSchemaVersion = 1;
inline constexpr int kSmartVisionAbiVersion = 1;
inline constexpr std::uint32_t kSmartVisionMinOrtApiVersion = 17;
inline constexpr const char* kSmartVisionMinVersion = "1.17.0";
inline constexpr const char* kSmartVisionMaxVersionExclusive = "2.0.0";
inline constexpr const char* kSmartVisionStoreKey = "smart_vision";

struct SmartVisionFileEntry {
    QString relativePath;
    QString sha256;
    qint64 size = 0;
    bool required = true;

    bool operator==(const SmartVisionFileEntry& other) const = default;
};

struct SmartVisionManifest {
    int schema = 0;
    QString moduleId;
    int abiVersion = 0;
    QString version;
    QString arch;
    QString runtime;
    bool requiresPython = false;
    std::vector<SmartVisionFileEntry> files;

    JsonObject toJson() const;
    static std::optional<SmartVisionManifest> fromJson(const JsonValue& val, QString* errorOut = nullptr);
};

struct SmartVisionConfig {
    bool enabled = false;
    QString preferredProvider = QStringLiteral("auto");  ///< "auto" | "dml" | "cpu"

    JsonObject toJson() const;
    static SmartVisionConfig fromJson(const JsonValue& val);
    bool operator==(const SmartVisionConfig& other) const = default;
};

struct DirectMlProbe {
    bool dxgiAvailable = false;
    bool d3d12Available = false;
    bool directMlDllAvailable = false;
    bool hardwareAdapterFound = false;
    bool supported = false;
    QString adapterName;
    quint64 dedicatedVramMiB = 0;
    QString directMlPath;
    QString detail;
};

struct SmartVisionVerifyResult {
    bool installed = false;
    bool ok = false;
    QString version;
    int abiVersion = 0;
    QString reason;
    std::optional<SmartVisionManifest> manifest;
};

struct SmartVisionStatus {
    bool installed = false;
    bool verified = false;
    bool enabled = false;
    bool ready = false;
    bool requiresPython = false;
    QString moduleDir;
    QString installedVersion;
    QString runtimeVersion;
    int abiVersion = 0;
    bool onnxRuntimeLoaded = false;
    bool directMlEpAvailable = false;
    DirectMlProbe directMl;
    QString activeProvider;  ///< "DirectML" | "CPU" | ""
    QString summary;
    QString error;

    JsonObject toJson() const;
};

struct SmartVisionPackageSpec {
    QString source;           ///< Local .zip path or https:// URL
    QString expectedVersion;  ///< Optional exact semver requirement (e.g. "1.20.1")
    QString expectedSha256;   ///< 64-hex SHA-256 of the ZIP package (required for remote URLs)
    bool allowRemote = false; ///< Explicit user opt-in for remote HTTPS download
    bool verifyLoad = true;   ///< Probe staged onnxruntime.dll before atomic activation
};

struct SmartVisionInstallResult {
    bool ok = false;
    QString version;
    QString packageSha256;
    QString moduleDir;
    QString error;
    SmartVisionStatus status;
};

/// Resolve the per-user installation directory for the optional Smart Vision module.
/// If `userRoot` is empty, uses `%LOCALAPPDATA%/Manga Manager AI` (or `ScopedModelHomeOverride` in tests).
QString smartVisionModuleDir(const QString& userRoot = {});

/// Resolve the models cache directory inside the Smart Vision module (`<moduleDir>/models`).
QString smartVisionModelsDir(const QString& moduleDir);

/// Validate semver (`X.Y.Z`) and check compatibility with `[kSmartVisionMinVersion, kSmartVisionMaxVersionExclusive)`.
bool isSupportedSmartVisionVersion(const QString& version);

/// Validate a 64-character hexadecimal SHA-256 string (returns lowercase normalized form or empty).
QString normalizeSha256Hex(const QString& hex);

/// Validate that a manifest relative file path is strictly inside the module directory (no Zip-Slip / reserved names).
bool isSafeSmartVisionRelPath(const QString& relPath);

/// Compute lowercase SHA-256 hex of raw bytes.
QString sha256BytesHex(QByteArrayView data);

/// Compute lowercase SHA-256 hex of a local file (streaming, no full-file buffering).
QString sha256FileHex(const QString& filePath, qint64* sizeOut = nullptr, const std::function<void()>& check = {});

/// Load / save optional Smart Vision enablement & provider preference in the SQLite profile.
SmartVisionConfig loadSmartVisionConfig(Store& store);
void saveSmartVisionConfig(Store& store, const SmartVisionConfig& cfg);

/// Probe Windows DXGI / D3D12 / DirectML runtime availability without static library links or Python.
DirectMlProbe probeDirectMlSupport(const QString& moduleDir = {});

/// Verify manifest, version, ABI, and SHA-256 checksums of all installed files in `moduleDir`.
SmartVisionVerifyResult verifySmartVisionInstallation(const QString& moduleDir,
                                                      const std::function<void()>& check = {});

/// Verify installation and dynamically probe ONNX Runtime + DirectML execution provider capabilities.
/// Never crashes if the module is absent, disabled, corrupted, or incompatible; always releases DLL handles.
SmartVisionStatus probeSmartVisionCapabilities(const QString& moduleDir,
                                               const SmartVisionConfig& cfg = SmartVisionConfig{true, QStringLiteral("auto")},
                                               const std::function<void()>& check = {});

/// One-command atomic installation of the optional Smart Vision package into `moduleDir`
/// with archive SHA-256, manifest version/ABI, per-file SHA-256, and optional runtime load verification.
/// Never leaves partial files on error; preserves any prior working installation on failure.
SmartVisionInstallResult installSmartVisionModule(const QString& moduleDir,
                                                  const SmartVisionPackageSpec& spec,
                                                  const std::function<void()>& check = {},
                                                  const HttpTransport& transport = {});

/// Safely remove an installed Smart Vision module from `moduleDir` without touching user data or reading state.
bool uninstallSmartVisionModule(const QString& moduleDir, QString* errorOut = nullptr);

/// Build a ready-to-run one-command CLI invocation string for installing the optional module.
QString formatSmartVisionInstallCommand(const QString& appExePath,
                                        const QString& packageSource,
                                        const QString& expectedSha256 = {},
                                        const QString& expectedVersion = {},
                                        const QString& homeDir = {});

/// Handle headless CLI flags (`--smart-vision-status`, `--install-smart-vision`, `--uninstall-smart-vision`).
/// Returns `std::nullopt` if none of those flags are present; otherwise returns the process exit code.
std::optional<int> handleSmartVisionCliArgs(const QStringList& args,
                                            QString* stdoutOut = nullptr,
                                            QString* stderrOut = nullptr);

}  // namespace mma::core
