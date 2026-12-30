#include "core/ai_models.hpp"

#include "core/models.hpp"
#include "core/win_paths.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <functional>
#include <limits>
#include <utility>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace mma::core {
namespace {

QMutex& homeOverrideMutex() {
    static QMutex mutex;
    return mutex;
}

std::optional<QString>& homeOverrideStorage() {
    static std::optional<QString> storage;
    return storage;
}

ScopedModelFingerprintOverride::Fn& fpOverrideStorage() {
    static ScopedModelFingerprintOverride::Fn fn;
    return fn;
}

struct FollowedFileStat {
    qint64 size = 0;
    qint64 mtimeNs = 0;
    quint64 ino = 0;
};

#ifdef Q_OS_WIN
qint64 fileTimeToUnixNs(const FILETIME& ft) noexcept {
    constexpr quint64 kEpochDiff100Ns = 116444736000000000ULL;
    const quint64 ticks = (static_cast<quint64>(ft.dwHighDateTime) << 32) |
                          static_cast<quint64>(ft.dwLowDateTime);
    if (ticks < kEpochDiff100Ns) {
        return 0;
    }
    const quint64 unix100Ns = ticks - kEpochDiff100Ns;
    constexpr quint64 kMaxSafe = static_cast<quint64>(std::numeric_limits<qint64>::max()) / 100ULL;
    if (unix100Ns > kMaxSafe) {
        return std::numeric_limits<qint64>::max();
    }
    return static_cast<qint64>(unix100Ns * 100ULL);
}
#endif

/// Stat a regular file following symlinks (matching Python Path.stat(), needed for Ollama .studio_links).
std::optional<FollowedFileStat> statRegularFileFollowLinks(const QString& path) {
#ifdef Q_OS_WIN
    const QString longPath = toWinLongPath(normalizeWinPath(path));
    const std::wstring wide = longPath.toStdWString();
    HANDLE handle = CreateFileW(
        wide.c_str(),
        FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return std::nullopt;
    }

    BY_HANDLE_FILE_INFORMATION info{};
    const BOOL ok = GetFileInformationByHandle(handle, &info);
    CloseHandle(handle);
    if (!ok || (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return std::nullopt;
    }

    FollowedFileStat st;
    st.size = (static_cast<qint64>(info.nFileSizeHigh) << 32) |
              static_cast<qint64>(info.nFileSizeLow);
    st.mtimeNs = fileTimeToUnixNs(info.ftLastWriteTime);
    st.ino = (static_cast<quint64>(info.nFileIndexHigh) << 32) |
             static_cast<quint64>(info.nFileIndexLow);
    return st;
#else
    const QFileInfo fi(path);
    if (!fi.exists() || !fi.isFile()) {
        return std::nullopt;
    }
    FollowedFileStat st;
    st.size = fi.size();
    st.mtimeNs = fi.lastModified().toMSecsSinceEpoch() * 1000000LL;
    st.ino = 0;
    return st;
#endif
}

QString joinPathSegment(const QString& base, const QString& child) {
    if (base.isEmpty()) {
        return child;
    }
    return normalizeWinPath(winJoinPath(base, child));
}

QStringList globFixedSegments(const QString& rootDir, const QStringList& segmentPatterns) {
    const QFileInfo rootInfo(rootDir);
    if (!rootInfo.exists() || !rootInfo.isDir()) {
        return {};
    }

    QStringList currentDirs{normalizeWinPath(rootDir)};
    for (int depth = 0; depth < segmentPatterns.size(); ++depth) {
        const bool isLast = (depth == segmentPatterns.size() - 1);
        const QString& pat = segmentPatterns[depth];
        QStringList nextPaths;

        for (const QString& dirPath : currentDirs) {
            QDir dir(dirPath);
            if (!dir.exists()) {
                continue;
            }
            if (isLast) {
                const QFileInfoList entries = dir.entryInfoList(
                    QStringList{pat}, QDir::Files | QDir::Readable | QDir::Hidden, QDir::Name);
                for (const QFileInfo& fi : entries) {
                    if (fi.isFile()) {
                        nextPaths.append(normalizeWinPath(fi.filePath()));
                    }
                }
            } else {
                const QFileInfoList entries = dir.entryInfoList(
                    QStringList{pat}, QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden, QDir::Name);
                for (const QFileInfo& fi : entries) {
                    if (fi.isDir()) {
                        nextPaths.append(normalizeWinPath(fi.filePath()));
                    }
                }
            }
        }
        currentDirs = std::move(nextPaths);
        if (currentDirs.isEmpty()) {
            break;
        }
    }

    std::sort(currentDirs.begin(), currentDirs.end());
    return currentDirs;
}

bool containsWordSize(const QString& haystack, const QString& sizeToken) {
    const QRegularExpression re(
        QStringLiteral("(?<!\\d)%1(?!\\d)").arg(QRegularExpression::escape(sizeToken)),
        QRegularExpression::CaseInsensitiveOption);
    return re.match(haystack).hasMatch();
}

}  // namespace

const std::vector<ModelProfile>& modelProfiles() {
    static const std::vector<ModelProfile> kProfiles = {
        {QStringLiteral("qwen27"), QStringLiteral("Qwen 27B"), QStringLiteral("основная"),
         QStringLiteral("qwen"), QStringLiteral("27b"), false, {}},
        {QStringLiteral("qwen35"), QStringLiteral("Qwen4 35B A3B"),
         QStringLiteral("Heretic v3 · UD-Q4_K_XL"),
         QStringLiteral("qwen4"), QStringLiteral("35b"), false,
         QStringLiteral("heretic-v3-ud-q4_k_xl")},
        {QStringLiteral("gemma26"), QStringLiteral("Gemma 4 26B"), QStringLiteral("альтернатива"),
         QStringLiteral("gemma"), QStringLiteral("26b"), false, {}},
        {QStringLiteral("qwen7"), QStringLiteral("Qwen2.5 7B"), QStringLiteral("быстрая"),
         QStringLiteral("qwen2.5"), QStringLiteral("7b"), false, {}},
        {QStringLiteral("ollama7"), QStringLiteral("Qwen2.5 7B"), QStringLiteral("совместимость"),
         QStringLiteral("qwen2.5"), QStringLiteral("7b"), true, {}},
    };
    return kProfiles;
}

const ModelProfile* findModelProfile(const QString& key) {
    for (const auto& p : modelProfiles()) {
        if (p.key == key) {
            return &p;
        }
    }
    return nullptr;
}

QString effectiveModelHomeDir(const QString& overrideHome) {
    if (!overrideHome.trimmed().isEmpty()) {
        return normalizeWinPath(overrideHome.trimmed());
    }
    {
        QMutexLocker lock(&homeOverrideMutex());
        if (homeOverrideStorage().has_value()) {
            return *homeOverrideStorage();
        }
    }
    const QString envModelHome = qEnvironmentVariable("MMA_MODEL_HOME").trimmed();
    if (!envModelHome.isEmpty()) {
        return normalizeWinPath(envModelHome);
    }
#ifdef Q_OS_WIN
    const QString envUserProfile = qEnvironmentVariable("USERPROFILE").trimmed();
    if (!envUserProfile.isEmpty()) {
        return normalizeWinPath(envUserProfile);
    }
#endif
    return normalizeWinPath(QDir::homePath());
}

ScopedModelHomeOverride::ScopedModelHomeOverride(const QString& fakeHomeDir) {
    QMutexLocker lock(&homeOverrideMutex());
    previous_ = homeOverrideStorage();
    homeOverrideStorage() = normalizeWinPath(fakeHomeDir);
}

ScopedModelHomeOverride::~ScopedModelHomeOverride() {
    QMutexLocker lock(&homeOverrideMutex());
    homeOverrideStorage() = previous_;
}

QStringList weightFiles(const QString& filePath) {
    static const QRegularExpression kShardRe(
        QStringLiteral("^(.+)-([0-9]{5})-of-([0-9]{5})\\.gguf$"),
        QRegularExpression::CaseInsensitiveOption);

    const QFileInfo fi(filePath);
    const QString fileName = fi.fileName();
    const QRegularExpressionMatch match = kShardRe.match(fileName);
    if (!match.hasMatch()) {
        return {filePath};
    }

    const int index = match.captured(2).toInt();
    const int count = match.captured(3).toInt();
    if (index < 1 || index > count || count > 128) {
        throw ModelError(QStringLiteral("Проверьте номера файлов составной модели GGUF."));
    }

    const QString stemPrefix = match.captured(1);
    const bool hasDir = filePath.contains(QLatin1Char('\\')) || filePath.contains(QLatin1Char('/'));
    const QString parentDir = hasDir ? winParentPath(normalizeWinPath(filePath)) : QString{};

    QStringList result;
    result.reserve(count);
    for (int i = 1; i <= count; ++i) {
        const QString shardName = QStringLiteral("%1-%2-of-%3.gguf")
                                      .arg(stemPrefix)
                                      .arg(i, 5, 10, QLatin1Char('0'))
                                      .arg(count, 5, 10, QLatin1Char('0'));
        if (hasDir) {
            result.append(joinPathSegment(parentDir, shardName));
        } else {
            result.append(shardName);
        }
    }
    return result;
}

QString serverExe(const QString& homeDir) {
    const QString home = effectiveModelHomeDir(homeDir);
    return normalizeWinPath(home + QStringLiteral("\\.unsloth\\llama.cpp\\build\\bin\\Release\\llama-server.exe"));
}

QProcessEnvironment serverEnv(const QString& homeDir) {
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    const QString home = effectiveModelHomeDir(homeDir);
    const QString torchLib = normalizeWinPath(
        home + QStringLiteral("\\.unsloth\\studio\\unsloth_studio\\Lib\\site-packages\\torch\\lib"));
    const QFileInfo fi(torchLib);
    if (fi.exists() && fi.isDir()) {
        const QString currentPath = env.value(QStringLiteral("PATH"));
        const QString updated = currentPath.isEmpty()
                                    ? torchLib
                                    : (torchLib + QLatin1Char(';') + currentPath);
        env.insert(QStringLiteral("PATH"), updated);
    }
    return env;
}

bool isNonChatGgufFilename(const QString& fileName) {
    const QString lower = fileName.toLower();
    static const QStringList kBadPrefixes = {
        QStringLiteral("mmproj"),
        QStringLiteral("mtp-"),
        QStringLiteral("projector"),
        QStringLiteral("whisper"),
    };
    for (const QString& prefix : kBadPrefixes) {
        if (lower.startsWith(prefix)) {
            return true;
        }
    }
    static const QStringList kBadTokens = {
        QStringLiteral("-asr-"),
        QStringLiteral("_asr_"),
        QStringLiteral("embed"),
        QStringLiteral("rerank"),
        QStringLiteral("-tts-"),
        QStringLiteral("_tts_"),
    };
    for (const QString& tok : kBadTokens) {
        if (lower.contains(tok)) {
            return true;
        }
    }
    return false;
}

QStringList modelFiles(const QString& homeDir) {
    const QString home = effectiveModelHomeDir(homeDir);

    struct SearchRule {
        QString relRoot;
        QStringList segments;
    };
    const std::vector<SearchRule> rules = {
        {QStringLiteral(".lmstudio\\models"), {QStringLiteral("*.gguf")}},
        {QStringLiteral(".lmstudio\\models"), {QStringLiteral("*"), QStringLiteral("*.gguf")}},
        {QStringLiteral(".lmstudio\\models"),
         {QStringLiteral("*"), QStringLiteral("*"), QStringLiteral("*.gguf")}},
        {QStringLiteral(".cache\\huggingface\\hub"),
         {QStringLiteral("models--*"), QStringLiteral("snapshots"), QStringLiteral("*"),
          QStringLiteral("*.gguf")}},
        {QStringLiteral(".ollama\\models\\.studio_links"),
         {QStringLiteral("*"), QStringLiteral("*.gguf")}},
        {QStringLiteral("Documents\\Codex\\Unsloth Models"),
         {QStringLiteral("*"), QStringLiteral("*"), QStringLiteral("*.gguf")}},
    };

    QStringList out;
    for (const auto& rule : rules) {
        const QString root = normalizeWinPath(home + QLatin1Char('\\') + rule.relRoot);
        const QStringList candidates = globFixedSegments(root, rule.segments);
        for (const QString& file : candidates) {
            const QFileInfo fi(file);
            if (!fi.isFile()) {
                continue;
            }
            if (!isNonChatGgufFilename(fi.fileName())) {
                out.append(file);
            }
        }
    }
    return out;
}

QMap<QString, QString> discoverModelPaths(const QString& homeDir) {
    QMap<QString, QString> paths;
    const QStringList files = modelFiles(homeDir);
    for (const QString& file : files) {
        QStringList parts;
        try {
            parts = weightFiles(file);
        } catch (const ModelError&) {
            continue;
        }
        if (parts.isEmpty() || !winPathsEqual(file, parts.front())) {
            continue;
        }
        bool allExist = true;
        for (const QString& p : parts) {
            if (!QFileInfo(p).isFile()) {
                allExist = false;
                break;
            }
        }
        if (!allExist) {
            continue;
        }

        QString name = QFileInfo(file).fileName().toLower();
        name.replace(QStringLiteral("qwen2-5"), QStringLiteral("qwen2.5"));
        name.replace(QStringLiteral("gemma-4"), QStringLiteral("gemma4"));

        for (const auto& profile : modelProfiles()) {
            if (paths.contains(profile.key)) {
                continue;
            }
            if (profile.ollama && parts.size() > 1) {
                continue;
            }
            if (!name.contains(profile.family)) {
                continue;
            }
            if (!containsWordSize(name, profile.size)) {
                continue;
            }
            if (!profile.variant.isEmpty() && !name.contains(profile.variant)) {
                continue;
            }
            paths.insert(profile.key, file);
        }
    }
    return paths;
}

std::vector<DiscoveredGguf> discoverAllGguf(const QString& homeDir) {
    std::vector<DiscoveredGguf> found;
    QSet<QString> seen;

    const QMap<QString, QString> presetPaths = discoverModelPaths(homeDir);
    for (const auto& profile : modelProfiles()) {
        if (profile.ollama) {
            continue;
        }
        const auto it = presetPaths.constFind(profile.key);
        if (it != presetPaths.constEnd()) {
            const QString& p = it.value();
            seen.insert(winPathKey(p));
            found.push_back(DiscoveredGguf{
                QStringLiteral("%1 (%2)").arg(profile.name, profile.purpose),
                p,
                profile.key,
            });
        }
    }

    for (const QString& file : modelFiles(homeDir)) {
        QStringList parts;
        try {
            parts = weightFiles(file);
        } catch (const ModelError&) {
            continue;
        }
        if (parts.isEmpty() || !winPathsEqual(file, parts.front())) {
            continue;
        }
        bool allExist = true;
        for (const QString& p : parts) {
            if (!QFileInfo(p).isFile()) {
                allExist = false;
                break;
            }
        }
        if (!allExist) {
            continue;
        }
        const QString keyPath = winPathKey(file);
        if (seen.contains(keyPath)) {
            continue;
        }
        seen.insert(keyPath);
        found.push_back(DiscoveredGguf{
            QFileInfo(file).completeBaseName(),
            file,
            {},
        });
    }
    return found;
}

QString discoverOllamaGguf(const QString& homeDir) {
    const QString home = effectiveModelHomeDir(homeDir);
    const QString root = normalizeWinPath(home + QStringLiteral("\\.ollama\\models\\.studio_links"));
    const QStringList matches = globFixedSegments(root, {QStringLiteral("*"), QStringLiteral("qwen2.5-7b*.gguf")});
    for (const QString& m : matches) {
        if (QFileInfo(m).isFile()) {
            return m;
        }
    }
    return {};
}

const ModelProfile& LocalModel::profile() const {
    const ModelProfile* p = findModelProfile(key);
    if (!p) {
        throw ModelError(QStringLiteral("Неизвестный профиль локальной модели: %1.").arg(key));
    }
    return *p;
}

QString LocalModel::name() const {
    return profile().name;
}

QString LocalModel::firstFile() const {
    const QStringList parts = weightFiles(path);
    return parts.isEmpty() ? path : parts.front();
}

JsonValue LocalModel::identity(const QString& homeDir) const {
    const ModelProfile& prof = profile();
    const QString normalizedPosix = QString(path).replace(QLatin1Char('\\'), QLatin1Char('/'));
    const bool hasForbiddenChar = path.contains(QLatin1Char('\n')) ||
                                  path.contains(QLatin1Char('\r')) ||
                                  path.contains(QLatin1Char('"'));
    if (path.isEmpty() || !isAbsoluteWinPath(path) ||
        !path.endsWith(QStringLiteral(".gguf"), Qt::CaseInsensitive) ||
        normalizedPosix.startsWith(QStringLiteral("//")) ||
        hasForbiddenChar) {
        throw ModelError(QStringLiteral("Укажите локальный GGUF для %1.").arg(prof.name));
    }

    const QStringList parts = weightFiles(path);
    if (prof.ollama && parts.size() != 1) {
        throw ModelError(QStringLiteral("Для Ollama выберите одиночный GGUF."));
    }

    JsonArray stamps;
    stamps.reserve(static_cast<std::size_t>(parts.size()));
    QByteArray header;

    for (int i = 0; i < parts.size(); ++i) {
        const int index = i + 1;
        const QString& part = parts[i];
        QFile file(part);
        if (!file.open(QIODevice::ReadOnly)) {
            throw ModelError(QStringLiteral("Недоступен файл GGUF %1 из %2. Проверьте папку модели.")
                                 .arg(index)
                                 .arg(parts.size()));
        }
        const QByteArray head = file.read(8192);
        file.close();

        const auto st = statRegularFileFollowLinks(part);
        if (!st.has_value()) {
            throw ModelError(QStringLiteral("Недоступен файл GGUF %1 из %2. Проверьте папку модели.")
                                 .arg(index)
                                 .arg(parts.size()));
        }

        if (!head.startsWith("GGUF")) {
            throw ModelError(QStringLiteral("Повреждён заголовок GGUF %1 из %2.")
                                 .arg(index)
                                 .arg(parts.size()));
        }

        if (index == 1) {
            header = head.toLower();
        }

        // Secondary shards contain split metadata (GGUF_TYPE_UINT16 = 2 LE uint32).
        const std::pair<QByteArray, int> splitChecks[] = {
            {QByteArrayLiteral("split.no"), index - 1},
            {QByteArrayLiteral("split.count"), static_cast<int>(parts.size())},
        };
        for (const auto& [field, expected] : splitChecks) {
            QByteArray prefix = field;
            prefix.append("\x02\x00\x00\x00", 4);
            if (head.contains(prefix)) {
                const quint16 expected16 = static_cast<quint16>(expected);
                QByteArray expectedFull = prefix;
                expectedFull.append(static_cast<char>(expected16 & 0xFF));
                expectedFull.append(static_cast<char>((expected16 >> 8) & 0xFF));
                if (!head.contains(expectedFull)) {
                    throw ModelError(QStringLiteral("Неверный номер или число частей GGUF в файле %1.")
                                         .arg(index));
                }
            }
        }

        stamps.push_back(JsonValue(JsonArray{
            JsonValue(normalizeWinPath(part)),
            JsonValue(st->size),
            JsonValue(st->mtimeNs),
            JsonValue(st->ino),
        }));
    }

    const QString headerText = QString::fromLatin1(header);
    const QString fileNameLower = QFileInfo(path).fileName().toLower();
    if (!header.contains(prof.family.toUtf8()) ||
        (!prof.variant.isEmpty() && !fileNameLower.contains(prof.variant)) ||
        !containsWordSize(headerText, prof.size) ||
        fileNameLower.startsWith(QStringLiteral("mtp-")) ||
        fileNameLower.startsWith(QStringLiteral("mmproj"))) {
        throw ModelError(QStringLiteral("Проверьте файл модели. Ожидается GGUF с весами %1.").arg(prof.name));
    }

    const JsonValue fingerprint = (stamps.size() == 1) ? stamps.front() : JsonValue(stamps);
    if (prof.ollama) {
        return fingerprint;
    }

    const auto engineStat = statRegularFileFollowLinks(serverExe(homeDir));
    if (!engineStat.has_value()) {
        throw ModelError(
            QStringLiteral("Сервер Unsloth не найден. Выберите Qwen2.5 7B с Ollama или проверку без ИИ."));
    }

    return JsonValue(JsonArray{
        JsonValue(QStringLiteral("unsloth-v1")),
        JsonValue(key),
        JsonValue(engineStat->size),
        JsonValue(engineStat->mtimeNs),
        fingerprint,
    });
}

QString LocalModel::identityCacheKey(const QString& homeDir) const {
    return identifier(JsonArray{identity(homeDir)});
}

LocalModel resolveLocalModel(const QString& rawPath) {
    return LocalModel{QStringLiteral("ollama7"), rawPath};
}

LocalModel resolveLocalModel(const LocalModel& model) {
    return model;
}

ScopedModelFingerprintOverride::ScopedModelFingerprintOverride(Fn fn) {
    QMutexLocker lock(&homeOverrideMutex());
    previous_ = std::move(fpOverrideStorage());
    fpOverrideStorage() = std::move(fn);
}

ScopedModelFingerprintOverride::~ScopedModelFingerprintOverride() {
    QMutexLocker lock(&homeOverrideMutex());
    fpOverrideStorage() = std::move(previous_);
}

JsonValue modelFingerprint(const QString& rawPath, const QString& homeDir) {
    return modelFingerprint(resolveLocalModel(rawPath), homeDir);
}

JsonValue modelFingerprint(const LocalModel& model, const QString& homeDir) {
    ScopedModelFingerprintOverride::Fn fn;
    {
        QMutexLocker lock(&homeOverrideMutex());
        fn = fpOverrideStorage();
    }
    if (fn) {
        return fn(model);
    }
    return model.identity(homeDir);
}

LocalModel selectLocalModel(const QString& preferredKey,
                            const QMap<QString, QString>& manualPaths,
                            const QString& homeDir) {
    const QMap<QString, QString> discovered = discoverModelPaths(homeDir);
    auto pathFor = [&](const QString& profileKey) -> QString {
        const QString manual = manualPaths.value(profileKey).trimmed();
        if (!manual.isEmpty()) {
            return manual;
        }
        return discovered.value(profileKey);
    };

    const QString chosenKey = findModelProfile(preferredKey) ? preferredKey
                                                             : QString::fromLatin1(kDefaultModelProfileKey);
    return LocalModel{chosenKey, pathFor(chosenKey)};
}

}  // namespace mma::core
