#include "core/smart_vision.hpp"

#include "core/ai_models.hpp"
#include "core/diagnostics.hpp"
#include "core/version.hpp"
#include "core/win_paths.hpp"
#include "core/zip_reader.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QThread>
#include <QUrl>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d12.h>
#include <dxgi1_4.h>
#include <windows.h>
#endif

#include <algorithm>
#include <array>
#include <set>

namespace mma::core {
namespace {

constexpr qint64 kMaxManifestBytes = 1024LL * 1024LL;
constexpr quint64 kMaxSingleModuleFileBytes = 512ULL * 1024ULL * 1024ULL;
constexpr quint64 kMaxTotalModuleBytes = 1024ULL * 1024ULL * 1024ULL;
constexpr qint64 kMaxRemotePackageBytes = 256LL * 1024LL * 1024LL;

struct SemVer {
    int major = 0;
    int minor = 0;
    int patch = 0;

    bool operator<(const SemVer& o) const noexcept {
        if (major != o.major) return major < o.major;
        if (minor != o.minor) return minor < o.minor;
        return patch < o.patch;
    }
    bool operator>=(const SemVer& o) const noexcept { return !(*this < o); }
};

std::optional<SemVer> parseSemVer(const QString& raw) {
    static const QRegularExpression re(QStringLiteral(R"(^(\d+)\.(\d+)\.(\d+)(?:[-+][A-Za-z0-9._-]+)?$)"));
    const auto m = re.match(raw.trimmed());
    if (!m.hasMatch()) return std::nullopt;
    bool ok1 = false, ok2 = false, ok3 = false;
    const int maj = m.captured(1).toInt(&ok1);
    const int min = m.captured(2).toInt(&ok2);
    const int pat = m.captured(3).toInt(&ok3);
    if (!ok1 || !ok2 || !ok3) return std::nullopt;
    return SemVer{maj, min, pat};
}

bool isReservedWinSegment(const QString& segment) {
    static const QStringList kReserved = {
        QStringLiteral("CON"),  QStringLiteral("PRN"),  QStringLiteral("AUX"),  QStringLiteral("NUL"),
        QStringLiteral("COM1"), QStringLiteral("COM2"), QStringLiteral("COM3"), QStringLiteral("COM4"),
        QStringLiteral("COM5"), QStringLiteral("COM6"), QStringLiteral("COM7"), QStringLiteral("COM8"),
        QStringLiteral("COM9"), QStringLiteral("LPT1"), QStringLiteral("LPT2"), QStringLiteral("LPT3"),
        QStringLiteral("LPT4"), QStringLiteral("LPT5"), QStringLiteral("LPT6"), QStringLiteral("LPT7"),
        QStringLiteral("LPT8"), QStringLiteral("LPT9"),
    };
    QString base = segment;
    const qsizetype dot = base.indexOf(QLatin1Char('.'));
    if (dot >= 0) base = base.left(dot);
    return kReserved.contains(base.toUpper());
}

QString joinRelPathNative(const QString& baseDir, const QString& relPath) {
    QString out = normalizeWinPath(baseDir);
    const QStringList parts = relPath.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (const QString& part : parts) {
        out = winJoinPath(out, part);
    }
    return out;
}

bool isRemoteUrl(const QString& source) {
    const QString s = source.trimmed();
    return s.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive) ||
           s.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive);
}

bool isLoopbackHttpUrl(const QString& url) {
    const QUrl u(url);
    if (u.scheme().compare(QStringLiteral("http"), Qt::CaseInsensitive) != 0) return false;
    const QString h = u.host().toLower();
    return h == QLatin1String("127.0.0.1") || h == QLatin1String("localhost") || h == QLatin1String("::1");
}

void removeDirBestEffort(const QString& dirPath) {
    if (dirPath.isEmpty()) return;
    QDir dir(dirPath);
    for (int attempt = 0; attempt < 10 && dir.exists(); ++attempt) {
        if (dir.removeRecursively()) return;
        QThread::msleep(25);
    }
}

bool moveDirWithRetry(const QString& src, const QString& dst, unsigned long* lastErrorOut = nullptr) {
#ifdef Q_OS_WIN
    const std::wstring wSrc = toWinLongPath(normalizeWinPath(src)).toStdWString();
    const std::wstring wDst = toWinLongPath(normalizeWinPath(dst)).toStdWString();
    DWORD lastErr = 0;
    for (int attempt = 0; attempt < 20; ++attempt) {
        if (MoveFileExW(wSrc.c_str(), wDst.c_str(), 0)) {
            return true;
        }
        lastErr = GetLastError();
        if (lastErr != ERROR_ACCESS_DENIED && lastErr != ERROR_SHARING_VIOLATION &&
            lastErr != ERROR_LOCK_VIOLATION) {
            break;
        }
        QThread::msleep(30);
    }
    if (lastErrorOut) *lastErrorOut = lastErr;
    return false;
#else
    if (lastErrorOut) *lastErrorOut = 0;
    return QDir().rename(src, dst);
#endif
}

#ifdef Q_OS_WIN
struct OrtApi;
struct OrtApiBase {
    const OrtApi*(WINAPI* GetApi)(std::uint32_t version) noexcept;
    const char*(WINAPI* GetVersionString)() noexcept;
};
using OrtGetApiBaseFn = const OrtApiBase*(WINAPI*)() noexcept;

struct OrtProbeResult {
    bool loaded = false;
    bool directMlEp = false;
    QString runtimeVersion;
    QString error;
};

OrtProbeResult probeOnnxRuntimeDll(const QString& moduleDir, const QString& expectedVersion) {
    OrtProbeResult out;
    const QString dllPath = winJoinPath(moduleDir, QStringLiteral("onnxruntime.dll"));
    if (!QFileInfo::exists(dllPath)) {
        out.error = QStringLiteral("Не найден файл onnxruntime.dll.");
        return out;
    }

    const std::wstring widePath = normalizeWinPath(dllPath).toStdWString();
    HMODULE mod = LoadLibraryExW(
        widePath.c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!mod) {
        const DWORD err = GetLastError();
        out.error = QStringLiteral("Не удалось загрузить onnxruntime.dll (код Windows %1).").arg(err);
        return out;
    }
    struct ModuleGuard {
        HMODULE h = nullptr;
        ~ModuleGuard() {
            if (h) FreeLibrary(h);
        }
    } guard{mod};

    const auto getApiBase = reinterpret_cast<OrtGetApiBaseFn>(GetProcAddress(mod, "OrtGetApiBase"));
    if (!getApiBase) {
        out.error = QStringLiteral("Библиотека onnxruntime.dll не экспортирует OrtGetApiBase.");
        return out;
    }

    const OrtApiBase* base = getApiBase();
    if (!base || !base->GetApi || !base->GetVersionString) {
        out.error = QStringLiteral("Некорректная таблица C API в onnxruntime.dll.");
        return out;
    }

    const char* rawVer = base->GetVersionString();
    out.runtimeVersion = rawVer ? QString::fromUtf8(rawVer).trimmed() : QString();
    if (!isSupportedSmartVisionVersion(out.runtimeVersion)) {
        out.error = QStringLiteral("Неподдерживаемая версия ONNX Runtime: %1 (требуется >= %2 и < %3).")
                        .arg(out.runtimeVersion.isEmpty() ? QStringLiteral("пусто") : out.runtimeVersion,
                             QString::fromLatin1(kSmartVisionMinVersion),
                             QString::fromLatin1(kSmartVisionMaxVersionExclusive));
        return out;
    }

    if (!expectedVersion.isEmpty() && out.runtimeVersion != expectedVersion) {
        out.error = QStringLiteral("Версия библиотеки ONNX Runtime (%1) не совпадает с манифестом (%2).")
                        .arg(out.runtimeVersion, expectedVersion);
        return out;
    }

    const OrtApi* api = base->GetApi(kSmartVisionMinOrtApiVersion);
    if (!api) {
        out.error = QStringLiteral("ONNX Runtime %1 не поддерживает требуемый уровень C API (%2).")
                        .arg(out.runtimeVersion)
                        .arg(kSmartVisionMinOrtApiVersion);
        return out;
    }

    out.directMlEp = GetProcAddress(mod, "OrtSessionOptionsAppendExecutionProvider_DML") != nullptr;
    out.loaded = true;
    return out;
}
#endif

}  // namespace

JsonObject SmartVisionManifest::toJson() const {
    JsonArray filesArr;
    for (const auto& f : files) {
        filesArr.emplace_back(JsonObject{
            {QStringLiteral("path"), f.relativePath},
            {QStringLiteral("sha256"), f.sha256},
            {QStringLiteral("size"), f.size},
            {QStringLiteral("required"), f.required},
        });
    }
    return JsonObject{
        {QStringLiteral("schema"), schema},
        {QStringLiteral("module"), moduleId},
        {QStringLiteral("abi_version"), abiVersion},
        {QStringLiteral("version"), version},
        {QStringLiteral("arch"), arch},
        {QStringLiteral("runtime"), runtime},
        {QStringLiteral("requires_python"), requiresPython},
        {QStringLiteral("files"), std::move(filesArr)},
    };
}

std::optional<SmartVisionManifest> SmartVisionManifest::fromJson(const JsonValue& val, QString* errorOut) {
    auto fail = [&](const QString& msg) -> std::optional<SmartVisionManifest> {
        if (errorOut) *errorOut = msg;
        return std::nullopt;
    };
    if (!val.isObject()) return fail(QStringLiteral("Манифест модуля должен быть JSON-объектом."));
    const JsonObject& obj = val.asObject();

    SmartVisionManifest m;
    m.schema = static_cast<int>(obj.value(u"schema").toInt64(0));
    m.moduleId = obj.value(u"module").toString().trimmed();
    m.abiVersion = static_cast<int>(obj.value(u"abi_version").toInt64(0));
    m.version = obj.value(u"version").toString().trimmed();
    m.arch = obj.value(u"arch").toString().trimmed().toLower();
    m.runtime = obj.value(u"runtime").toString().trimmed();
    m.requiresPython = obj.value(u"requires_python").toBool(false);

    if (m.schema != kSmartVisionSchemaVersion) {
        return fail(QStringLiteral("Неподдерживаемая схема манифеста (%1).").arg(m.schema));
    }
    if (m.moduleId != QLatin1String(kSmartVisionModuleId)) {
        return fail(QStringLiteral("Неверный идентификатор модуля: %1.").arg(m.moduleId));
    }
    if (m.abiVersion != kSmartVisionAbiVersion) {
        return fail(QStringLiteral("Несовместимая версия ABI модуля (%1, требуется %2).")
                        .arg(m.abiVersion)
                        .arg(kSmartVisionAbiVersion));
    }
    if (!isSupportedSmartVisionVersion(m.version)) {
        return fail(QStringLiteral("Неподдерживаемая версия модуля: %1 (требуется >= %2 и < %3).")
                        .arg(m.version.isEmpty() ? QStringLiteral("пусто") : m.version,
                             QString::fromLatin1(kSmartVisionMinVersion),
                             QString::fromLatin1(kSmartVisionMaxVersionExclusive)));
    }
    if (m.arch != QLatin1String("win-x64")) {
        return fail(QStringLiteral("Неподдерживаемая архитектура модуля: %1 (требуется win-x64).").arg(m.arch));
    }
    if (m.requiresPython) {
        return fail(QStringLiteral("Модуль не должен требовать Python для запуска."));
    }

    const JsonValue* filesVal = obj.find(u"files");
    if (!filesVal || !filesVal->isArray() || filesVal->asArray().empty()) {
        return fail(QStringLiteral("В манифесте модуля отсутствует список файлов."));
    }

    std::set<QString> seenPaths;
    bool hasOnnxDll = false;
    quint64 totalDeclaredBytes = 0;

    for (const JsonValue& entryVal : filesVal->asArray()) {
        if (!entryVal.isObject()) {
            return fail(QStringLiteral("Некорректная запись файла в манифесте."));
        }
        const JsonObject& fObj = entryVal.asObject();
        SmartVisionFileEntry f;
        f.relativePath = fObj.value(u"path").toString().trimmed();
        f.sha256 = normalizeSha256Hex(fObj.value(u"sha256").toString());
        f.size = fObj.value(u"size").toInt64(-1);
        f.required = fObj.value(u"required").toBool(true);

        if (!isSafeSmartVisionRelPath(f.relativePath)) {
            return fail(QStringLiteral("Небезопасный путь в манифесте: %1.").arg(f.relativePath));
        }
        if (f.sha256.isEmpty()) {
            return fail(QStringLiteral("Некорректная контрольная сумма SHA-256 для файла %1.").arg(f.relativePath));
        }
        if (f.size <= 0 || static_cast<quint64>(f.size) > kMaxSingleModuleFileBytes) {
            return fail(QStringLiteral("Недопустимый размер файла %1 в манифесте.").arg(f.relativePath));
        }
        totalDeclaredBytes += static_cast<quint64>(f.size);
        if (totalDeclaredBytes > kMaxTotalModuleBytes) {
            return fail(QStringLiteral("Суммарный размер модуля превышает допустимый предел 1 ГиБ."));
        }

        const QString key = f.relativePath.toLower();
        if (!seenPaths.insert(key).second) {
            return fail(QStringLiteral("Повторяющийся путь файла в манифесте: %1.").arg(f.relativePath));
        }
        if (key == QLatin1String("onnxruntime.dll")) {
            hasOnnxDll = true;
            f.required = true;
        }
        m.files.push_back(std::move(f));
    }

    if (!hasOnnxDll) {
        return fail(QStringLiteral("В манифесте отсутствует обязательный файл onnxruntime.dll."));
    }
    return m;
}

JsonObject SmartVisionConfig::toJson() const {
    return JsonObject{
        {QStringLiteral("enabled"), enabled},
        {QStringLiteral("preferred_provider"), preferredProvider},
    };
}

SmartVisionConfig SmartVisionConfig::fromJson(const JsonValue& val) {
    SmartVisionConfig cfg;
    if (!val.isObject()) return cfg;
    const JsonObject& obj = val.asObject();
    cfg.enabled = obj.value(u"enabled").toBool(false);
    const QString prov = obj.value(u"preferred_provider").toString().trimmed().toLower();
    if (prov == QLatin1String("auto") || prov == QLatin1String("dml") || prov == QLatin1String("cpu")) {
        cfg.preferredProvider = prov;
    }
    return cfg;
}

JsonObject SmartVisionStatus::toJson() const {
    return JsonObject{
        {QStringLiteral("installed"), installed},
        {QStringLiteral("verified"), verified},
        {QStringLiteral("enabled"), enabled},
        {QStringLiteral("ready"), ready},
        {QStringLiteral("requires_python"), requiresPython},
        {QStringLiteral("module_dir"), moduleDir},
        {QStringLiteral("installed_version"), installedVersion},
        {QStringLiteral("runtime_version"), runtimeVersion},
        {QStringLiteral("abi_version"), abiVersion},
        {QStringLiteral("onnx_runtime_loaded"), onnxRuntimeLoaded},
        {QStringLiteral("directml_ep_available"), directMlEpAvailable},
        {QStringLiteral("directml_supported"), directMl.supported},
        {QStringLiteral("directml_dll_available"), directMl.directMlDllAvailable},
        {QStringLiteral("d3d12_available"), directMl.d3d12Available},
        {QStringLiteral("gpu_name"), directMl.adapterName},
        {QStringLiteral("gpu_vram_mib"), directMl.dedicatedVramMiB},
        {QStringLiteral("active_provider"), activeProvider},
        {QStringLiteral("summary"), summary},
        {QStringLiteral("error"), error},
    };
}

QString smartVisionModuleDir(const QString& userRoot) {
    QString base = userRoot.trimmed();
    if (base.isEmpty()) {
        const QString modelHome = effectiveModelHomeDir();
        const QString envLocal = qEnvironmentVariable("LOCALAPPDATA").trimmed();
        const QString realHome = QDir::homePath();
        // If ScopedModelHomeOverride is active in tests, never touch real %LOCALAPPDATA%.
        if (!winPathsEqual(modelHome, realHome)) {
            base = winJoinPath(winJoinPath(winJoinPath(modelHome, QStringLiteral("AppData")),
                                           QStringLiteral("Local")),
                               QString::fromUtf8(mma::kAppName));
        } else if (!envLocal.isEmpty()) {
            base = winJoinPath(envLocal, QString::fromUtf8(mma::kAppName));
        } else {
            base = winJoinPath(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation),
                               QString::fromUtf8(mma::kAppName));
        }
    }
    return normalizeWinPath(
        winJoinPath(winJoinPath(base, QStringLiteral("modules")), QString::fromLatin1(kSmartVisionModuleId)));
}

QString smartVisionModelsDir(const QString& moduleDir) {
    return normalizeWinPath(winJoinPath(moduleDir, QStringLiteral("models")));
}

bool isSupportedSmartVisionVersion(const QString& version) {
    const auto parsed = parseSemVer(version);
    const auto minV = parseSemVer(QString::fromLatin1(kSmartVisionMinVersion));
    const auto maxV = parseSemVer(QString::fromLatin1(kSmartVisionMaxVersionExclusive));
    if (!parsed || !minV || !maxV) return false;
    return (*parsed >= *minV) && (*parsed < *maxV);
}

QString normalizeSha256Hex(const QString& hex) {
    static const QRegularExpression re(QStringLiteral("^[0-9a-fA-F]{64}$"));
    const QString trimmed = hex.trimmed();
    if (!re.match(trimmed).hasMatch()) return {};
    return trimmed.toLower();
}

bool isSafeSmartVisionRelPath(const QString& relPath) {
    if (relPath.isEmpty() || relPath.size() > 240) return false;
    if (relPath.contains(QLatin1Char('\\')) || relPath.contains(QLatin1Char(':')) ||
        relPath.startsWith(QLatin1Char('/')) || relPath.endsWith(QLatin1Char('/'))) {
        return false;
    }
    for (const QChar c : relPath) {
        if (c.unicode() < 32 || c == QLatin1Char('*') || c == QLatin1Char('?') ||
            c == QLatin1Char('"') || c == QLatin1Char('<') || c == QLatin1Char('>') || c == QLatin1Char('|')) {
            return false;
        }
    }
    const QStringList segments = relPath.split(QLatin1Char('/'));
    if (segments.isEmpty()) return false;
    for (const QString& seg : segments) {
        if (seg.isEmpty() || seg == QLatin1String(".") || seg == QLatin1String("..")) return false;
        if (seg.endsWith(QLatin1Char(' ')) || seg.endsWith(QLatin1Char('.'))) return false;
        if (isReservedWinSegment(seg)) return false;
    }
    if (relPath.compare(QStringLiteral("manifest.json"), Qt::CaseInsensitive) == 0) return false;
    return true;
}

QString sha256BytesHex(QByteArrayView data) {
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

QString sha256FileHex(const QString& filePath, qint64* sizeOut, const std::function<void()>& check) {
    QFile file(toWinLongPath(normalizeWinPath(filePath)));
    if (!file.open(QIODevice::ReadOnly)) {
        throw diag::AppError(QStringLiteral("Не удалось открыть файл для проверки контрольной суммы: %1.")
                                 .arg(winFileName(filePath))
                                 .toStdString(),
                             "OSError");
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    qint64 total = 0;
    std::array<char, 65536> buf{};
    while (true) {
        if (check) check();
        const qint64 n = file.read(buf.data(), static_cast<qint64>(buf.size()));
        if (n < 0) {
            throw diag::AppError("Ошибка чтения файла при проверке контрольной суммы.", "OSError");
        }
        if (n == 0) break;
        hash.addData(QByteArrayView(buf.data(), static_cast<qsizetype>(n)));
        total += n;
    }
    if (sizeOut) *sizeOut = total;
    return QString::fromLatin1(hash.result().toHex());
}

SmartVisionConfig loadSmartVisionConfig(Store& store) {
    return SmartVisionConfig::fromJson(store.getOr(QString::fromLatin1(kSmartVisionStoreKey), {}));
}

void saveSmartVisionConfig(Store& store, const SmartVisionConfig& cfg) {
    store.set(QString::fromLatin1(kSmartVisionStoreKey), cfg.toJson());
}

DirectMlProbe probeDirectMlSupport(const QString& moduleDir) {
    DirectMlProbe out;
#ifdef Q_OS_WIN
    HMODULE hDxgi = LoadLibraryExW(L"dxgi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    HMODULE hD3d12 = LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    struct DllCloser {
        HMODULE h = nullptr;
        ~DllCloser() {
            if (h) FreeLibrary(h);
        }
    } dxgiGuard{hDxgi}, d3d12Guard{hD3d12};

    using CreateFactory1Fn = HRESULT(WINAPI*)(REFIID, void**);
    using D3D12CreateDeviceFn = HRESULT(WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);

    const auto createFactory =
        hDxgi ? reinterpret_cast<CreateFactory1Fn>(GetProcAddress(hDxgi, "CreateDXGIFactory1")) : nullptr;
    const auto createD3d12 =
        hD3d12 ? reinterpret_cast<D3D12CreateDeviceFn>(GetProcAddress(hD3d12, "D3D12CreateDevice")) : nullptr;

    if (createFactory) {
        out.dxgiAvailable = true;
        IDXGIFactory1* factory = nullptr;
        if (SUCCEEDED(createFactory(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))) && factory) {
            quint64 bestVram = 0;
            IDXGIAdapter1* bestAdapter = nullptr;
            QString bestName;
            for (UINT i = 0;; ++i) {
                IDXGIAdapter1* adapter = nullptr;
                if (factory->EnumAdapters1(i, &adapter) == DXGI_ERROR_NOT_FOUND) break;
                if (!adapter) continue;
                DXGI_ADAPTER_DESC1 desc{};
                if (SUCCEEDED(adapter->GetDesc1(&desc))) {
                    const bool isSoftware = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
                    if (!isSoftware) {
                        const quint64 vram = static_cast<quint64>(desc.DedicatedVideoMemory);
                        if (!bestAdapter || vram > bestVram) {
                            if (bestAdapter) bestAdapter->Release();
                            bestAdapter = adapter;
                            bestVram = vram;
                            bestName = QString::fromWCharArray(desc.Description).trimmed();
                            adapter = nullptr;
                        }
                    }
                }
                if (adapter) adapter->Release();
            }
            if (bestAdapter) {
                out.hardwareAdapterFound = true;
                out.adapterName = bestName;
                out.dedicatedVramMiB = bestVram / (1024ULL * 1024ULL);
                if (createD3d12) {
                    const HRESULT hr = createD3d12(bestAdapter, D3D_FEATURE_LEVEL_11_0,
                                                   __uuidof(ID3D12Device), nullptr);
                    out.d3d12Available = SUCCEEDED(hr);
                }
                bestAdapter->Release();
            }
            factory->Release();
        }
    }

    // Prefer bundled DirectML.dll inside moduleDir if present; otherwise probe system DirectML.dll.
    HMODULE hDml = nullptr;
    if (!moduleDir.isEmpty()) {
        const QString bundledDml = winJoinPath(moduleDir, QStringLiteral("DirectML.dll"));
        if (QFileInfo::exists(bundledDml)) {
            const std::wstring wBundled = normalizeWinPath(bundledDml).toStdWString();
            hDml = LoadLibraryExW(wBundled.c_str(), nullptr,
                                  LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
            if (hDml) out.directMlPath = normalizeWinPath(bundledDml);
        }
    }
    if (!hDml) {
        hDml = LoadLibraryExW(L"DirectML.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (hDml) {
            wchar_t pathBuf[MAX_PATH] = {};
            const DWORD len = GetModuleFileNameW(hDml, pathBuf, MAX_PATH);
            if (len > 0 && len < MAX_PATH) {
                out.directMlPath = normalizeWinPath(QString::fromWCharArray(pathBuf, static_cast<int>(len)));
            }
        }
    }
    if (hDml) {
        DllCloser dmlGuard{hDml};
        out.directMlDllAvailable =
            GetProcAddress(hDml, "DMLCreateDevice1") != nullptr ||
            GetProcAddress(hDml, "DMLCreateDevice") != nullptr;
    }

    out.supported = out.hardwareAdapterFound && out.d3d12Available && out.directMlDllAvailable;
    if (out.supported) {
        out.detail = QStringLiteral("DirectML готов · %1 (%2 МиБ)")
                         .arg(out.adapterName)
                         .arg(out.dedicatedVramMiB);
    } else if (!out.hardwareAdapterFound) {
        out.detail = QStringLiteral("Аппаратный GPU DirectX 12 не обнаружен (доступен режим CPU).");
    } else if (!out.d3d12Available) {
        out.detail = QStringLiteral("Direct3D 12 недоступен для %1 (доступен режим CPU).").arg(out.adapterName);
    } else {
        out.detail = QStringLiteral("Библиотека DirectML.dll недоступна (доступен режим CPU).");
    }
#else
    Q_UNUSED(moduleDir);
    out.detail = QStringLiteral("DirectML доступен только на Windows x64.");
#endif
    return out;
}

SmartVisionVerifyResult verifySmartVisionInstallation(const QString& moduleDir,
                                                      const std::function<void()>& check) {
    SmartVisionVerifyResult res;
    if (check) check();
    const QString normDir = normalizeWinPath(moduleDir);
    if (normDir.isEmpty() || !QDir(normDir).exists()) {
        res.reason = QStringLiteral("Модуль «Умное зрение» не установлен.");
        return res;
    }

    const QString manifestPath = winJoinPath(normDir, QStringLiteral("manifest.json"));
    if (!QFileInfo::exists(manifestPath)) {
        res.installed = true;
        res.reason = QStringLiteral("В каталоге модуля отсутствует manifest.json.");
        return res;
    }
    res.installed = true;

    QFile mf(toWinLongPath(manifestPath));
    if (!mf.open(QIODevice::ReadOnly)) {
        res.reason = QStringLiteral("Не удалось прочитать manifest.json.");
        return res;
    }
    if (mf.size() <= 0 || mf.size() > kMaxManifestBytes) {
        res.reason = QStringLiteral("Некорректный размер manifest.json.");
        return res;
    }
    const QByteArray raw = mf.readAll();
    QString parseErr;
    const auto parsed = parseJson(raw, &parseErr);
    if (!parsed) {
        res.reason = QStringLiteral("Повреждённый JSON в manifest.json: %1").arg(parseErr);
        return res;
    }

    QString manifestErr;
    const auto manifest = SmartVisionManifest::fromJson(*parsed, &manifestErr);
    if (!manifest) {
        res.reason = manifestErr;
        return res;
    }

    res.version = manifest->version;
    res.abiVersion = manifest->abiVersion;

    for (const SmartVisionFileEntry& entry : manifest->files) {
        if (check) check();
        const QString fullPath = joinRelPathNative(normDir, entry.relativePath);
        if (!isRelativeTo(fullPath, normDir)) {
            res.reason = QStringLiteral("Путь файла выходит за пределы каталога модуля: %1.").arg(entry.relativePath);
            return res;
        }
        const auto st = tryLstatWin(fullPath);
        if (!st || !st->isRegularFile() || st->isLink()) {
            if (!entry.required) continue;
            res.reason = QStringLiteral("Отсутствует обязательный файл модуля: %1.").arg(entry.relativePath);
            return res;
        }
        qint64 actualSize = 0;
        QString actualHash;
        try {
            actualHash = sha256FileHex(fullPath, &actualSize, check);
        } catch (const diag::CancelledError&) {
            throw;
        } catch (const std::exception& e) {
            res.reason = QString::fromUtf8(e.what());
            return res;
        }
        if (actualSize != entry.size) {
            res.reason = QStringLiteral("Не совпадает размер файла %1 (ожидалось %2 Б, получено %3 Б).")
                             .arg(entry.relativePath)
                             .arg(entry.size)
                             .arg(actualSize);
            return res;
        }
        if (actualHash != entry.sha256) {
            res.reason = QStringLiteral("Не совпадает контрольная сумма SHA-256 файла %1.").arg(entry.relativePath);
            return res;
        }
    }

    res.ok = true;
    res.manifest = *manifest;
    res.reason = QStringLiteral("Модуль проверен (версия %1, ABI %2).").arg(manifest->version).arg(manifest->abiVersion);
    return res;
}

SmartVisionStatus probeSmartVisionCapabilities(const QString& moduleDir,
                                               const SmartVisionConfig& cfg,
                                               const std::function<void()>& check) {
    SmartVisionStatus status;
    status.moduleDir = normalizeWinPath(moduleDir);
    status.enabled = cfg.enabled;
    status.requiresPython = false;

    const auto verify = verifySmartVisionInstallation(status.moduleDir, check);
    status.installed = verify.installed;
    status.verified = verify.ok;
    status.installedVersion = verify.version;
    status.abiVersion = verify.abiVersion;
    status.directMl = probeDirectMlSupport(verify.ok ? status.moduleDir : QString());

    if (!verify.installed) {
        status.summary = QStringLiteral("Модуль «Умное зрение» не установлен · %1").arg(status.directMl.detail);
        return status;
    }
    if (!verify.ok) {
        status.error = verify.reason;
        status.summary = QStringLiteral("Модуль повреждён или не прошёл проверку: %1").arg(verify.reason);
        return status;
    }
    if (!cfg.enabled) {
        status.summary = QStringLiteral("Модуль установлен (v%1), но отключён · %2")
                             .arg(status.installedVersion, status.directMl.detail);
        return status;
    }

#ifdef Q_OS_WIN
    const auto ort = probeOnnxRuntimeDll(status.moduleDir, status.installedVersion);
    status.onnxRuntimeLoaded = ort.loaded;
    status.runtimeVersion = ort.runtimeVersion;
    status.directMlEpAvailable = ort.directMlEp;
    if (!ort.loaded) {
        status.error = ort.error;
        status.summary = QStringLiteral("Не удалось запустить ONNX Runtime: %1").arg(ort.error);
        return status;
    }

    const bool canUseDml = status.directMlEpAvailable && status.directMl.supported;
    if (cfg.preferredProvider == QLatin1String("cpu")) {
        status.activeProvider = QStringLiteral("CPU");
    } else if (cfg.preferredProvider == QLatin1String("dml")) {
        if (canUseDml) {
            status.activeProvider = QStringLiteral("DirectML");
        } else {
            status.error = QStringLiteral("Выбран режим DirectML, но аппаратный DirectML недоступен.");
            status.summary = status.error;
            return status;
        }
    } else {
        status.activeProvider = canUseDml ? QStringLiteral("DirectML") : QStringLiteral("CPU");
    }

    status.ready = true;
    status.summary = QStringLiteral("Умное зрение готово · ONNX Runtime %1 · %2%3")
                         .arg(status.runtimeVersion,
                              status.activeProvider,
                              status.activeProvider == QLatin1String("DirectML") && !status.directMl.adapterName.isEmpty()
                                  ? QStringLiteral(" (%1, %2 МиБ)")
                                        .arg(status.directMl.adapterName)
                                        .arg(status.directMl.dedicatedVramMiB)
                                  : QString());
#else
    status.error = QStringLiteral("Подключаемый модуль ONNX Runtime / DirectML поддерживается только на Windows x64.");
    status.summary = status.error;
#endif
    return status;
}

SmartVisionInstallResult installSmartVisionModule(const QString& moduleDir,
                                                  const SmartVisionPackageSpec& spec,
                                                  const std::function<void()>& check,
                                                  const HttpTransport& transport) {
    SmartVisionInstallResult res;
    res.moduleDir = normalizeWinPath(moduleDir);

    auto fail = [&](const QString& msg) {
        res.ok = false;
        res.error = msg;
        res.status = probeSmartVisionCapabilities(res.moduleDir, SmartVisionConfig{false, QStringLiteral("auto")});
        return res;
    };

    if (res.moduleDir.isEmpty()) {
        return fail(QStringLiteral("Не указан пользовательский каталог установки модуля."));
    }
    const QString source = spec.source.trimmed();
    if (source.isEmpty()) {
        return fail(QStringLiteral("Не указан путь или адрес пакета модуля «Умное зрение»."));
    }

    const QString expectedSha = spec.expectedSha256.trimmed().isEmpty()
                                    ? QString()
                                    : normalizeSha256Hex(spec.expectedSha256);
    if (!spec.expectedSha256.trimmed().isEmpty() && expectedSha.isEmpty()) {
        return fail(QStringLiteral("Ожидаемая контрольная сумма SHA-256 должна состоять из 64 шестнадцатеричных символов."));
    }

    if (!spec.expectedVersion.trimmed().isEmpty() && !isSupportedSmartVisionVersion(spec.expectedVersion)) {
        return fail(QStringLiteral("Запрошена неподдерживаемая версия модуля: %1.").arg(spec.expectedVersion));
    }

    const QString parentDir = winParentPath(res.moduleDir);
    if (parentDir.isEmpty() || !QDir().mkpath(parentDir)) {
        return fail(QStringLiteral("Не удалось создать пользовательский каталог для модулей."));
    }

    const QString runToken = diag::newId();
    const QString stagingDir = winJoinPath(parentDir, QStringLiteral("smart_vision.staging-%1").arg(runToken));
    const QString downloadedZip = winJoinPath(parentDir, QStringLiteral("smart_vision.pkg-%1.zip").arg(runToken));
    const QString backupDir = winJoinPath(parentDir, QStringLiteral("smart_vision.backup-%1").arg(runToken));

    struct CleanupGuard {
        QString staging;
        QString downloaded;
        ~CleanupGuard() {
            removeDirBestEffort(staging);
            if (!downloaded.isEmpty() && QFileInfo::exists(downloaded)) {
                QFile::remove(toWinLongPath(downloaded));
            }
        }
    } cleanup{stagingDir, {}};

    QString zipPath;
    if (isRemoteUrl(source)) {
        if (!spec.allowRemote) {
            return fail(QStringLiteral("Сетевая загрузка модуля отключена. Разрешите загрузку или укажите локальный ZIP-пакет."));
        }
        if (!source.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive) && !isLoopbackHttpUrl(source)) {
            return fail(QStringLiteral("Для загрузки модуля допускается только защищённый адрес HTTPS."));
        }
        if (expectedSha.isEmpty()) {
            return fail(QStringLiteral("Для сетевой установки требуется ожидаемая контрольная сумма SHA-256 пакета."));
        }
        HttpFetchOptions opts;
        opts.check = check;
        opts.transport = transport;
        opts.maxBodyBytes = kMaxRemotePackageBytes;
        QByteArray pkgBytes;
        try {
            pkgBytes = httpFetchBytes(source, QStringLiteral("Модуль «Умное зрение»"), opts);
        } catch (const diag::CancelledError&) {
            throw;
        } catch (const std::exception& e) {
            return fail(QString::fromUtf8(e.what()));
        }
        cleanup.downloaded = downloadedZip;
        QFile outZip(toWinLongPath(downloadedZip));
        if (!outZip.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
            outZip.write(pkgBytes) != pkgBytes.size()) {
            return fail(QStringLiteral("Не удалось сохранить загруженный архив модуля во временный файл."));
        }
        outZip.close();
        zipPath = downloadedZip;
    } else {
        zipPath = normalizeWinPath(source);
        if (!QFileInfo::exists(zipPath)) {
            return fail(QStringLiteral("Файл пакета модуля не найден."));
        }
    }

    try {
        if (check) check();
        res.packageSha256 = sha256FileHex(zipPath, nullptr, check);
        if (!expectedSha.isEmpty() && res.packageSha256 != expectedSha) {
            return fail(QStringLiteral("Контрольная сумма SHA-256 архива не совпадает с ожидаемой."));
        }

        ZipReader zip(zipPath);
        const ZipEntryInfo* manifestEntry = zip.findEntry(QStringLiteral("manifest.json"));
        if (!manifestEntry) {
            return fail(QStringLiteral("В пакете модуля отсутствует файл manifest.json."));
        }
        if (manifestEntry->uncompressedSize == 0 || manifestEntry->uncompressedSize > static_cast<quint64>(kMaxManifestBytes)) {
            return fail(QStringLiteral("Некорректный размер manifest.json в пакете."));
        }

        const QByteArray manifestBytes =
            zip.readEntryBytes(QStringLiteral("manifest.json"), static_cast<quint64>(kMaxManifestBytes), check);
        QString parseErr;
        const auto parsedManifest = parseJson(manifestBytes, &parseErr);
        if (!parsedManifest) {
            return fail(QStringLiteral("Повреждённый JSON в manifest.json: %1").arg(parseErr));
        }

        QString manifestErr;
        const auto manifest = SmartVisionManifest::fromJson(*parsedManifest, &manifestErr);
        if (!manifest) {
            return fail(manifestErr);
        }

        if (!spec.expectedVersion.trimmed().isEmpty() && manifest->version != spec.expectedVersion.trimmed()) {
            return fail(QStringLiteral("Версия пакета (%1) не совпадает с ожидаемой (%2).")
                            .arg(manifest->version, spec.expectedVersion.trimmed()));
        }

        if (!QDir().mkpath(stagingDir)) {
            return fail(QStringLiteral("Не удалось создать временную папку установки модуля."));
        }

        // Write verified manifest first.
        {
            QFile mf(toWinLongPath(winJoinPath(stagingDir, QStringLiteral("manifest.json"))));
            if (!mf.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
                mf.write(manifestBytes) != manifestBytes.size()) {
                return fail(QStringLiteral("Не удалось записать manifest.json во временную папку."));
            }
        }

        // Extract only files explicitly listed in manifest.json and verify exact byte size + SHA-256.
        for (const SmartVisionFileEntry& entry : manifest->files) {
            if (check) check();
            const ZipEntryInfo* ze = zip.findEntry(entry.relativePath);
            if (!ze) {
                if (!entry.required) continue;
                return fail(QStringLiteral("В архиве отсутствует обязательный файл: %1.").arg(entry.relativePath));
            }
            if (ze->isDirectory() || ze->isEncrypted()) {
                return fail(QStringLiteral("Некорректная или зашифрованная запись в архиве: %1.").arg(entry.relativePath));
            }
            if (ze->uncompressedSize != static_cast<quint64>(entry.size)) {
                return fail(QStringLiteral("Размер файла %1 в архиве не совпадает с манифестом.").arg(entry.relativePath));
            }

            const QString targetPath = joinRelPathNative(stagingDir, entry.relativePath);
            if (!isRelativeTo(targetPath, stagingDir)) {
                return fail(QStringLiteral("Путь %1 выходит за пределы каталога установки.").arg(entry.relativePath));
            }
            const QString targetParent = winParentPath(targetPath);
            if (!QDir().mkpath(targetParent)) {
                return fail(QStringLiteral("Не удалось создать подкаталог для %1.").arg(entry.relativePath));
            }

            QFile outFile(toWinLongPath(targetPath));
            if (!outFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                return fail(QStringLiteral("Не удалось создать файл %1.").arg(entry.relativePath));
            }

            QCryptographicHash hasher(QCryptographicHash::Sha256);
            qint64 written = 0;
            zip.extractEntry(
                entry.relativePath,
                [&](QByteArrayView chunk) {
                    const qint64 n = outFile.write(chunk.data(), chunk.size());
                    if (n != chunk.size()) {
                        throw diag::AppError("Ошибка записи файла модуля на диск.", "OSError");
                    }
                    hasher.addData(chunk);
                    written += n;
                },
                check, kMaxSingleModuleFileBytes);
            outFile.close();

            if (written != entry.size) {
                return fail(QStringLiteral("Фактический размер файла %1 не совпадает с манифестом.").arg(entry.relativePath));
            }
            const QString actualSha = QString::fromLatin1(hasher.result().toHex());
            if (actualSha != entry.sha256) {
                return fail(QStringLiteral("Контрольная сумма SHA-256 файла %1 не совпадает с манифестом.").arg(entry.relativePath));
            }
        }

        QDir().mkpath(smartVisionModelsDir(stagingDir));

        // Verify staged installation before activation.
        const auto stagedVerify = verifySmartVisionInstallation(stagingDir, check);
        if (!stagedVerify.ok) {
            return fail(stagedVerify.reason);
        }
        if (spec.verifyLoad) {
            const auto stagedProbe =
                probeSmartVisionCapabilities(stagingDir, SmartVisionConfig{true, QStringLiteral("auto")}, check);
            if (!stagedProbe.ready) {
                return fail(!stagedProbe.error.isEmpty() ? stagedProbe.error : stagedProbe.summary);
            }
        }

        // Atomic swap with rollback on failure (retried briefly against transient AV/loader locks).
        const bool hadPrevious = QDir(res.moduleDir).exists();
        unsigned long winErr = 0;
        if (hadPrevious) {
            if (!moveDirWithRetry(res.moduleDir, backupDir, &winErr)) {
                return fail(QStringLiteral("Не удалось заменить существующий модуль (код Windows %1).").arg(winErr));
            }
        }
        if (!moveDirWithRetry(stagingDir, res.moduleDir, &winErr)) {
            if (hadPrevious && QDir(backupDir).exists()) {
                (void)moveDirWithRetry(backupDir, res.moduleDir);
            }
            return fail(QStringLiteral("Не удалось активировать установленный модуль «Умное зрение» (код Windows %1).")
                            .arg(winErr));
        }
        cleanup.staging.clear();
        removeDirBestEffort(backupDir);

        res.ok = true;
        res.version = manifest->version;
        res.status = probeSmartVisionCapabilities(res.moduleDir, SmartVisionConfig{true, QStringLiteral("auto")}, check);
        return res;
    } catch (const diag::CancelledError&) {
        throw;
    } catch (const std::exception& e) {
        return fail(QString::fromUtf8(e.what()));
    }
}

bool uninstallSmartVisionModule(const QString& moduleDir, QString* errorOut) {
    const QString normDir = normalizeWinPath(moduleDir);
    if (normDir.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Не указан каталог модуля.");
        return false;
    }
    const QStringList parts = winPathParts(normDir);
    if (parts.size() < 2 || parts.last().compare(QString::fromLatin1(kSmartVisionModuleId), Qt::CaseInsensitive) != 0) {
        if (errorOut) *errorOut = QStringLiteral("Отказ удаления: путь не указывает на каталог smart_vision.");
        return false;
    }
    if (!QDir(normDir).exists()) {
        return true;
    }
    QDir dir(normDir);
    bool removed = false;
    for (int attempt = 0; attempt < 15; ++attempt) {
        if (dir.removeRecursively() || !dir.exists()) {
            removed = true;
            break;
        }
        QThread::msleep(30);
    }
    if (!removed) {
        if (errorOut) *errorOut = QStringLiteral("Не удалось полностью удалить каталог модуля (возможно, файл занят).");
        return false;
    }
    return true;
}

QString formatSmartVisionInstallCommand(const QString& appExePath,
                                        const QString& packageSource,
                                        const QString& expectedSha256,
                                        const QString& expectedVersion,
                                        const QString& homeDir) {
    QStringList parts;
    parts << QStringLiteral("\"%1\"").arg(appExePath.isEmpty() ? QStringLiteral("Manga Manager AI.exe") : appExePath);
    parts << QStringLiteral("--install-smart-vision");
    parts << QStringLiteral("\"%1\"").arg(packageSource);
    if (!expectedSha256.trimmed().isEmpty()) {
        parts << QStringLiteral("--sha256") << expectedSha256.trimmed().toLower();
    }
    if (!expectedVersion.trimmed().isEmpty()) {
        parts << QStringLiteral("--version") << expectedVersion.trimmed();
    }
    if (isRemoteUrl(packageSource)) {
        parts << QStringLiteral("--allow-remote");
    }
    if (!homeDir.trimmed().isEmpty()) {
        parts << QStringLiteral("--home") << QStringLiteral("\"%1\"").arg(homeDir.trimmed());
    }
    return parts.join(QLatin1Char(' '));
}

std::optional<int> handleSmartVisionCliArgs(const QStringList& args,
                                            QString* stdoutOut,
                                            QString* stderrOut) {
    const bool wantStatus = args.contains(QStringLiteral("--smart-vision-status"));
    const qsizetype installIdx = args.indexOf(QStringLiteral("--install-smart-vision"));
    const bool wantUninstall = args.contains(QStringLiteral("--uninstall-smart-vision"));
    if (!wantStatus && installIdx < 0 && !wantUninstall) {
        return std::nullopt;
    }

    auto valueAfter = [&](const QString& flag) -> QString {
        const qsizetype idx = args.indexOf(flag);
        return (idx >= 0 && idx + 1 < args.size()) ? args[idx + 1] : QString();
    };

    const QString homeDir = valueAfter(QStringLiteral("--home"));
    const QString moduleDir = smartVisionModuleDir(homeDir);

    if (wantUninstall) {
        QString err;
        if (!uninstallSmartVisionModule(moduleDir, &err)) {
            if (stderrOut) *stderrOut = err;
            return 1;
        }
        if (stdoutOut) {
            *stdoutOut = dumpJson(JsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("action"), QStringLiteral("uninstall")},
                {QStringLiteral("module_dir"), moduleDir},
            });
        }
        return 0;
    }

    if (installIdx >= 0) {
        if (installIdx + 1 >= args.size() || args[installIdx + 1].startsWith(QStringLiteral("--"))) {
            if (stderrOut) *stderrOut = QStringLiteral("После --install-smart-vision укажите путь или HTTPS-адрес пакета.");
            return 1;
        }
        SmartVisionPackageSpec spec;
        spec.source = args[installIdx + 1];
        spec.expectedSha256 = valueAfter(QStringLiteral("--sha256"));
        spec.expectedVersion = valueAfter(QStringLiteral("--version"));
        spec.allowRemote = args.contains(QStringLiteral("--allow-remote"));
        const auto res = installSmartVisionModule(moduleDir, spec);
        if (!res.ok) {
            if (stderrOut) *stderrOut = res.error;
            return 1;
        }
        if (stdoutOut) {
            *stdoutOut = dumpJson(JsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("action"), QStringLiteral("install")},
                {QStringLiteral("version"), res.version},
                {QStringLiteral("package_sha256"), res.packageSha256},
                {QStringLiteral("status"), res.status.toJson()},
            });
        }
        return 0;
    }

    const auto status = probeSmartVisionCapabilities(moduleDir, SmartVisionConfig{true, QStringLiteral("auto")});
    if (stdoutOut) {
        *stdoutOut = dumpJson(status.toJson());
    }
    return 0;
}

}  // namespace mma::core
