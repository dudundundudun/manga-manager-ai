#include "core/builder.hpp"

#include "core/diagnostics.hpp"
#include "core/metadata.hpp"
#include "core/parser.hpp"
#include "core/scanner.hpp"
#include "core/win_paths.hpp"
#include "core/zip_reader.hpp"
#include "core/zip_writer.hpp"

#include <QBuffer>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QImageReader>
#include <QSet>
#include <QSqlError>
#include <QSqlQuery>
#include <QStorageInfo>
#include <QUuid>

#include <set>
#include <tuple>
#include <variant>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace mma::core {

namespace {

constexpr qint64 kMaxVerifiedImagePixels = 90'000'000;
constexpr qint64 kCopyBlockBytes = 1024 * 1024;

bool isSupportedArchiveExt(const QString& ext) {
    return ext.isEmpty() || ext == QLatin1String(".cbz") || ext == QLatin1String(".zip");
}

bool isAllowedImageFormat(const QByteArray& formatLower) {
    return formatLower == "jpeg" || formatLower == "jpg" || formatLower == "png" ||
           formatLower == "bmp" || formatLower == "webp" || formatLower == "gif";
}

bool pathExistsNoFollow(const QString& path) {
    return tryLstatWin(path).has_value();
}

QString posixBaseName(const QString& memberPath) {
    QString s = memberPath;
    while (s.endsWith(QLatin1Char('/'))) {
        s.chop(1);
    }
    const qsizetype slash = s.lastIndexOf(QLatin1Char('/'));
    return slash >= 0 ? s.mid(slash + 1) : s;
}

void callCheck(const CancelCheck& check) {
    if (check) {
        check();
    }
}

void callProgress(const ProgressCallback& progress, int current, int total, const QString& label) {
    if (progress) {
        progress(current, total, label);
    }
}

struct PlannedPageTuple {
    QString srcName;
    qint64 size = 0;
    QString digest;
    QString outName;
};

std::vector<PlannedPageTuple> extractSrcPages(const JsonObject& srcObj) {
    std::vector<PlannedPageTuple> out;
    const JsonValue* pagesVal = srcObj.find(QStringLiteral("pages"));
    if (pagesVal == nullptr || !pagesVal->isArray()) {
        return out;
    }
    const JsonArray& arr = pagesVal->asArray();
    out.reserve(arr.size());
    for (const JsonValue& rowVal : arr) {
        if (!rowVal.isArray() || rowVal.asArray().size() < 4) {
            throw mma::diag::AppError("Повреждён список страниц плана", "ValueError");
        }
        const JsonArray& row = rowVal.asArray();
        PlannedPageTuple pt;
        pt.srcName = row[0].toString();
        pt.size = row[1].toInt64(-1);
        pt.digest = row[2].toString();
        pt.outName = row[3].toString();
        out.push_back(std::move(pt));
    }
    return out;
}

int countPlanPages(const JsonObject& plan) {
    int total = 0;
    if (const JsonValue* inputsVal = plan.find(QStringLiteral("inputs"));
        inputsVal != nullptr && inputsVal->isArray()) {
        for (const JsonValue& srcVal : inputsVal->asArray()) {
            if (srcVal.isObject()) {
                if (const JsonValue* pagesVal = srcVal.asObject().find(QStringLiteral("pages"));
                    pagesVal != nullptr && pagesVal->isArray()) {
                    total += static_cast<int>(pagesVal->asArray().size());
                }
            }
        }
    }
    return total;
}

}  // namespace

QImage decodeVerifiedImage(QImageReader& reader, const QString& label) {
    const QByteArray fmt = reader.format().toLower();
    if (fmt.isEmpty() || !isAllowedImageFormat(fmt)) {
        const QString msg = QStringLiteral("Страница повреждена или не читается • %1").arg(label);
        throw mma::diag::AppError(
            msg.toStdString(), "ValueError",
            fmt.isEmpty()
                ? "builder.check_image: UnidentifiedImageError"
                : ("builder.check_image: UnidentifiedImageError (unsupported format: " +
                   fmt.toStdString() + ")"));
    }

    const QSize declaredSize = reader.size();
    if (declaredSize.isValid()) {
        if (declaredSize.width() <= 0 || declaredSize.height() <= 0 ||
            static_cast<qint64>(declaredSize.width()) * static_cast<qint64>(declaredSize.height()) >
                kMaxVerifiedImagePixels) {
            const QString msg = QStringLiteral("Страница повреждена или не читается • %1").arg(label);
            throw mma::diag::AppError(
                msg.toStdString(), "ValueError",
                "builder.check_image: DecompressionBombWarning (pixel limit exceeded)");
        }
    }

    const QImage img = reader.read();
    if (img.isNull() || img.width() <= 0 || img.height() <= 0) {
        const QString detail = reader.errorString().trimmed();
        const QString msg = QStringLiteral("Страница повреждена или не читается • %1").arg(label);
        const std::string cause =
            "builder.check_image: UnidentifiedImageError" +
            (detail.isEmpty() ? std::string() : (" (" + detail.toStdString() + ")"));
        throw mma::diag::AppError(msg.toStdString(), "ValueError", cause);
    }

    if (static_cast<qint64>(img.width()) * static_cast<qint64>(img.height()) > kMaxVerifiedImagePixels) {
        const QString msg = QStringLiteral("Страница повреждена или не читается • %1").arg(label);
        throw mma::diag::AppError(
            msg.toStdString(), "ValueError",
            "builder.check_image: DecompressionBombWarning (decoded pixel limit exceeded)");
    }
    return img;
}

namespace {

#ifdef Q_OS_WIN
QString winErrorText(DWORD code) {
    wchar_t* buf = nullptr;
    const DWORD len = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, 0, reinterpret_cast<LPWSTR>(&buf), 0, nullptr);
    QString msg = (len > 0 && buf != nullptr) ? QString::fromWCharArray(buf, static_cast<int>(len)).trimmed()
                                              : QStringLiteral("Win32 error %1").arg(code);
    if (buf != nullptr) {
        LocalFree(buf);
    }
    return msg;
}

class ExclusiveWinFile {
public:
    explicit ExclusiveWinFile(const QString& targetPath) {
        const std::wstring wide = toWinLongPath(normalizeWinPath(targetPath)).toStdWString();
        handle_ = CreateFileW(
            wide.c_str(),
            GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_DELETE,
            nullptr,
            CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (handle_ == INVALID_HANDLE_VALUE) {
            const DWORD err = GetLastError();
            throw mma::diag::AppError(winErrorText(err).toStdString(), "OSError");
        }
    }

    ~ExclusiveWinFile() { close(); }

    ExclusiveWinFile(const ExclusiveWinFile&) = delete;
    ExclusiveWinFile& operator=(const ExclusiveWinFile&) = delete;

    void writeAll(const char* data, qsizetype len) {
        qsizetype offset = 0;
        while (offset < len) {
            const DWORD chunk = static_cast<DWORD>(std::min<qsizetype>(len - offset, 16 * 1024 * 1024));
            DWORD written = 0;
            if (!WriteFile(handle_, data + offset, chunk, &written, nullptr) || written == 0) {
                const DWORD err = GetLastError();
                throw mma::diag::AppError(winErrorText(err).toStdString(), "OSError");
            }
            offset += static_cast<qsizetype>(written);
        }
    }

    void close() noexcept {
        if (handle_ != INVALID_HANDLE_VALUE) {
            CloseHandle(handle_);
            handle_ = INVALID_HANDLE_VALUE;
        }
    }

private:
    HANDLE handle_ = INVALID_HANDLE_VALUE;
};

FileIdentity createExclusiveDir(const QString& dirPath, std::vector<CreatedEntry>& created) {
    const QString norm = normalizeWinPath(dirPath);
    const std::wstring wide = toWinLongPath(norm).toStdWString();
    if (!CreateDirectoryW(wide.c_str(), nullptr)) {
        const DWORD err = GetLastError();
        throw mma::diag::AppError(winErrorText(err).toStdString(), "OSError");
    }
    const FileIdentity owner = fileId(norm);
    created.push_back(CreatedEntry{norm, owner, true});
    return owner;
}

void copyArchiveMemberChecked(ArchiveReader& reader,
                              const QString& memberName,
                              const QString& targetRaw,
                              const QString& expectedDigest,
                              const QString& label,
                              const CancelCheck& check,
                              std::vector<CreatedEntry>& created) {
    const QString target = normalizeWinPath(targetRaw);
    QCryptographicHash actual(QCryptographicHash::Sha256);
    {
        ExclusiveWinFile writer(target);
        created.push_back(CreatedEntry{target, fileId(target), false});
        reader.extractEntry(
            memberName,
            [&](QByteArrayView chunk) {
                callCheck(check);
                actual.addData(chunk);
                writer.writeAll(chunk.data(), chunk.size());
            },
            check);
        writer.close();
    }
    const QString streamHex = QString::fromLatin1(actual.result().toHex());
    if (streamHex != expectedDigest || hashFile(target, check) != expectedDigest) {
        const QString msg = QStringLiteral("Не удалось подтвердить копию • %1").arg(label);
        throw mma::diag::AppError(msg.toStdString(), "ValueError");
    }
}
#endif

}  // namespace

JsonArray FileIdentity::toJson() const {
    JsonArray arr;
    arr.emplace_back(dev);
    arr.emplace_back(ino);
    return arr;
}

std::optional<FileIdentity> FileIdentity::fromJson(const JsonValue& val) {
    if (!val.isArray() || val.asArray().size() != 2) {
        return std::nullopt;
    }
    const JsonArray& arr = val.asArray();
    if (!arr[0].isInteger() || !arr[1].isInteger()) {
        return std::nullopt;
    }
    FileIdentity id;
    id.dev = arr[0].toUInt64(0);
    id.ino = arr[1].toUInt64(0);
    if (!id.isValid()) {
        return std::nullopt;
    }
    return id;
}

bool isPlanArchiveOnly(const JsonObject& plan) noexcept {
    return plan.value(QStringLiteral("archive_only")).toBool(false);
}

QString planPublishedPath(const JsonObject& plan) {
    const QString dest = normalizeWinPath(plan.value(QStringLiteral("dest")).toString());
    if (dest.isEmpty()) return {};
    if (isPlanArchiveOnly(plan)) {
        const QString ext = plan.value(QStringLiteral("archive")).toString();
        if (!ext.isEmpty()) return archivePath(dest, ext);
    }
    return dest;
}

bool planBackupExists(const JsonObject& plan) {
    const QString backup = normalizeWinPath(plan.value(QStringLiteral("backup")).toString());
    if (backup.isEmpty()) return false;
    if (QDir(backup).exists()) return true;
    return QFileInfo::exists(archivePath(backup, QStringLiteral(".cbz"))) ||
           QFileInfo::exists(archivePath(backup, QStringLiteral(".zip")));
}

QString archivePath(const QString& dest, const QString& ext) {
    return normalizeWinPath(dest) + ext;
}

qint64 requiredSpace(const JsonObject& plan) {
    const qint64 size = plan.value(QStringLiteral("size")).toInt64(0);
    const bool hasArchive = !plan.value(QStringLiteral("archive")).toString().isEmpty();
    const qint64 pageTotal = static_cast<qint64>(countPlanPages(plan));
    qint64 extra = 0;
    if (plan.value(QStringLiteral("export_comic_info")).toBool(false)) {
        const qint64 xmlSize = plan.value(QStringLiteral("comic_info_size")).toInt64(0);
        extra = xmlSize * (hasArchive ? 2LL : 1LL) + 4096LL;
    }
    return size * (hasArchive ? 2LL : 1LL) + 4096LL * (1LL + pageTotal) + extra;
}

qint64 freeDiskSpaceBytes(const QString& dirPath) {
    const QStorageInfo storage(dirPath);
    if (!storage.isValid() || !storage.isReady()) {
        return 0;
    }
    const qint64 avail = storage.bytesAvailable();
    return avail >= 0 ? avail : 0;
}

FileIdentity fileId(const QString& path) {
    const WinFileStat st = lstatWin(path);
    if (st.isLink() || st.ino == 0) {
        const QString msg = QStringLiteral("Нельзя проверить владельца • %1").arg(normalizeWinPath(path));
        throw mma::diag::AppError(msg.toStdString(), "ValueError");
    }
    return FileIdentity{st.dev, st.ino};
}

WinFileStat regularFile(const QString& path) {
    const WinFileStat st = lstatWin(path);
    if (st.isLink() || !st.isRegularFile()) {
        const QString msg = QStringLiteral("Нужен обычный файл • %1").arg(normalizeWinPath(path));
        throw mma::diag::AppError(msg.toStdString(), "ValueError");
    }
    return st;
}

void checkImageBytes(const QByteArray& bytes, const QString& label) {
    if (bytes.isEmpty()) {
        const QString msg = QStringLiteral("Страница повреждена или не читается • %1").arg(label);
        throw mma::diag::AppError(msg.toStdString(), "ValueError",
                                  "builder.check_image: UnidentifiedImageError (empty stream)");
    }
    QBuffer buf;
    buf.setData(bytes);
    if (!buf.open(QIODevice::ReadOnly)) {
        const QString msg = QStringLiteral("Страница повреждена или не читается • %1").arg(label);
        throw mma::diag::AppError(msg.toStdString(), "ValueError",
                                  "builder.check_image: UnidentifiedImageError (buffer open failed)");
    }
    QImageReader reader(&buf);
    reader.setDecideFormatFromContent(true);
    decodeVerifiedImage(reader, label);
}

void checkImageFile(const QString& filePath, const QString& label) {
    const QString display = label.isEmpty() ? normalizeWinPath(filePath) : label;
    QFile file(toWinLongPath(normalizeWinPath(filePath)));
    if (!file.open(QIODevice::ReadOnly)) {
        const QString msg = QStringLiteral("Страница повреждена или не читается • %1").arg(display);
        throw mma::diag::AppError(msg.toStdString(), "ValueError",
                                  "builder.check_image: OSError (" + file.errorString().toStdString() + ")");
    }
    QImageReader reader(&file);
    reader.setDecideFormatFromContent(true);
    decodeVerifiedImage(reader, display);
}

void verifyPlanSeal(const JsonObject& plan) {
    const QString expected = plan.value(QStringLiteral("seal")).toString();
    if (expected.isEmpty() || expected != computeSeal(plan)) {
        throw mma::diag::AppError("План изменён • подтвердите заново", "ValueError");
    }
}

void checkDestination(const JsonObject& plan,
                      const std::optional<JsonObject>& oldActive,
                      const FreeSpaceProvider& freeSpace) {
    const QString dest = normalizeWinPath(plan.value(QStringLiteral("dest")).toString());
    const QString destName = winFileName(dest);
    const QString destParent = winParentPath(dest);
    const QString authorFolder = plan.value(QStringLiteral("author_folder")).toString();

    if (destName.isEmpty() || safeName(destName) != destName) {
        throw mma::diag::AppError("Путь к результату изменился", "ValueError");
    }

    QString spaceProbe;
    if (!authorFolder.isEmpty()) {
        if (safeName(authorFolder) != authorFolder || winFileName(destParent) != authorFolder) {
            throw mma::diag::AppError("Путь к результату изменился", "ValueError");
        }
        const QString baseRoot = winParentPath(destParent);
        try {
            if (!winPathsEqual(realDir(baseRoot), baseRoot)) {
                throw mma::diag::AppError("Путь к результату изменился", "ValueError");
            }
        } catch (const mma::diag::AppError&) {
            throw mma::diag::AppError("Путь к результату изменился", "ValueError");
        }

        if (pathExistsNoFollow(destParent)) {
            try {
                if (!winPathsEqual(realDir(destParent), destParent)) {
                    throw mma::diag::AppError("Путь к результату изменился", "ValueError");
                }
            } catch (const mma::diag::AppError&) {
                throw mma::diag::AppError("Путь к результату изменился", "ValueError");
            }
            for (const WinDirEntry& entry : enumerateDirectory(destParent)) {
                if (isPageFile(entry.name)) {
                    throw mma::diag::AppError("Нельзя создавать серию внутри папки с картинками", "ValueError");
                }
            }
            spaceProbe = destParent;
        } else {
            spaceProbe = baseRoot;
        }
    } else {
        try {
            if (!winPathsEqual(realDir(destParent), destParent)) {
                throw mma::diag::AppError("Путь к результату изменился", "ValueError");
            }
        } catch (const mma::diag::AppError&) {
            throw mma::diag::AppError("Путь к результату изменился", "ValueError");
        }
        spaceProbe = destParent;
    }

    if (oldActive.has_value()) {
        const QString oldDest = normalizeWinPath(oldActive->value(QStringLiteral("dest")).toString());
        const QString oldId = oldActive->value(QStringLiteral("id")).toString();
        const QString baseId = plan.value(QStringLiteral("base")).toString();
        if (!winPathsEqual(oldDest, dest) || oldId != baseId) {
            throw mma::diag::AppError("Активная версия изменилась", "ValueError");
        }
    }

    const bool newArchiveOnly = isPlanArchiveOnly(plan);
    const bool oldArchiveOnly = oldActive.has_value() && isPlanArchiveOnly(*oldActive);
    const QString ext = plan.value(QStringLiteral("archive")).toString();
    if (newArchiveOnly && ext != QStringLiteral(".cbz")) {
        throw mma::diag::AppError("Режим «Только CBZ» требует формат архива .cbz", "ValueError");
    }

    if (!newArchiveOnly && (!oldActive.has_value() || oldArchiveOnly) && pathExistsNoFollow(dest)) {
        const QString msg = QStringLiteral("Папка уже существует • %1").arg(dest);
        throw mma::diag::AppError(msg.toStdString(), "ValueError");
    }

    if (!ext.isEmpty()) {
        const QString oldExt =
            oldActive.has_value() ? oldActive->value(QStringLiteral("archive")).toString() : QString();
        if ((!oldActive.has_value() || ext != oldExt) && pathExistsNoFollow(archivePath(dest, ext))) {
            throw mma::diag::AppError("Такой архив уже существует • выберите другое имя", "ValueError");
        }
    }

    const qint64 freeBytes = freeSpace ? freeSpace(spaceProbe) : freeDiskSpaceBytes(spaceProbe);
    if (freeBytes < requiredSpace(plan)) {
        throw mma::diag::AppError("Недостаточно места для временной копии", "ValueError");
    }
}

void checkSources(const JsonObject& plan,
                  const ProgressCallback& progress,
                  const CancelCheck& check,
                  bool decode) {
    mma::diag::info(QStringLiteral("Проверка состава и контрольных сумм | decode=%1")
                        .arg(decode ? QStringLiteral("true") : QStringLiteral("false")));

    using PhysicalKey = std::variant<std::tuple<quint64, quint64, QString>, QString>;
    std::set<PhysicalKey> seen;

    const int count = countPlanPages(plan);
    int n = 0;

    const JsonValue* inputsVal = plan.find(QStringLiteral("inputs"));
    if (inputsVal == nullptr || !inputsVal->isArray()) {
        return;
    }

    for (const JsonValue& srcVal : inputsVal->asArray()) {
        if (!srcVal.isObject()) {
            throw mma::diag::AppError("Повреждён список исходников плана", "ValueError");
        }
        const JsonObject& src = srcVal.asObject();
        const QString srcPathRaw = src.value(QStringLiteral("path")).toString();
        const bool isArc = src.value(QStringLiteral("is_archive")).toBool(false);
        const JsonObject expectedXml =
            src.value(QStringLiteral("xml")).isObject() ? src.value(QStringLiteral("xml")).asObject() : JsonObject{};
        const std::vector<PlannedPageTuple> expectedPages = extractSrcPages(src);

        QSet<QString> expectedNames;
        for (const PlannedPageTuple& p : expectedPages) {
            expectedNames.insert(p.srcName);
        }

        mma::diag::debug(
            QStringLiteral("Проверка главы | folder=%1").arg(mma::diag::reference(srcPathRaw)));

        if (isArc) {
            const QString arcPath = normalizeWinPath(srcPathRaw);
            (void)realDir(winParentPath(arcPath));
            const WinFileStat st = regularFile(arcPath);

            ArchiveReader zf(arcPath, check);
            QSet<QString> files;
            const ZipEntryInfo* xmlMember = nullptr;
            for (const ZipEntryInfo& entry : zf.entries()) {
                callCheck(check);
                if (entry.isDirectory() || !safeZipMember(entry.name)) {
                    continue;
                }
                const QString base = posixBaseName(entry.name);
                if (isPageFile(base)) {
                    files.insert(entry.name);
                } else if (casefold(base) == QLatin1String("comicinfo.xml") && xmlMember == nullptr) {
                    xmlMember = &entry;
                }
            }

            JsonObject actualXml;
            if (xmlMember != nullptr) {
                const QByteArray rawXml = zf.readEntryPrefix(
                    xmlMember->name, static_cast<quint64>(kXmlLimitBytes) + 1ULL, check);
                const XmlReadResult xmlRes = readXmlBytes(rawXml, arcPath);
                actualXml = comicInfoToJsonObject(xmlRes.info);
            }

            if (files != expectedNames || actualXml != expectedXml) {
                const QString msg =
                    QStringLiteral("Состав архива изменился • повторите сканирование\n%1").arg(arcPath);
                throw mma::diag::AppError(msg.toStdString(), "ValueError");
            }

            for (const PlannedPageTuple& p : expectedPages) {
                callCheck(check);
                const QString pageLabel = QStringLiteral("%1 / %2").arg(arcPath, p.srcName);
                if (mma::diag::isDetailed()) {
                    mma::diag::debug(QStringLiteral("Проверка страницы | page=%1 file=%2")
                                         .arg(n + 1)
                                         .arg(mma::diag::reference(pageLabel)));
                }
                const PhysicalKey phys =
                    (st.ino != 0)
                        ? PhysicalKey(std::tuple<quint64, quint64, QString>{st.dev, st.ino, p.srcName})
                        : PhysicalKey(winPathKey(arcPath) + QLatin1Char('|') + p.srcName);
                if (!seen.insert(phys).second) {
                    const QString msg = QStringLiteral("Повторный файл • %1").arg(pageLabel);
                    throw mma::diag::AppError(msg.toStdString(), "ValueError");
                }

                const ZipEntryInfo* entry = zf.findEntry(p.srcName);
                if (entry == nullptr || static_cast<qint64>(entry->uncompressedSize) != p.size) {
                    const QString msg =
                        QStringLiteral("Страница изменилась • повторите сканирование\n%1").arg(arcPath);
                    throw mma::diag::AppError(msg.toStdString(), "ValueError");
                }
                const QByteArray data =
                    zf.readEntryBytes(p.srcName, 256ULL * 1024ULL * 1024ULL, check);
                const QString actualDigest = QString::fromLatin1(
                    QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
                if (actualDigest != p.digest) {
                    const QString msg =
                        QStringLiteral("Страница изменилась • повторите сканирование\n%1").arg(arcPath);
                    throw mma::diag::AppError(msg.toStdString(), "ValueError");
                }
                if (decode) {
                    checkImageBytes(data, pageLabel);
                }
                ++n;
                callProgress(progress, n, count, QStringLiteral("Проверка страниц"));
            }
            continue;
        }

        const QString folder = realDir(srcPathRaw);
        QSet<QString> files;
        QString xmlPath;
        for (const WinDirEntry& entry : enumerateDirectory(folder)) {
            callCheck(check);
            if (casefold(entry.name) == QLatin1String("comicinfo.xml")) {
                (void)regularFile(entry.fullPath);
                xmlPath = entry.fullPath;
            }
            if (isPageFile(entry.name)) {
                (void)regularFile(entry.fullPath);
                files.insert(entry.name);
            }
        }

        const JsonObject actualXml =
            xmlPath.isEmpty() ? JsonObject{} : comicInfoToJsonObject(readXmlFile(xmlPath).info);
        if (files != expectedNames || actualXml != expectedXml) {
            const QString msg =
                QStringLiteral("Состав изменился • повторите сканирование\n%1").arg(folder);
            throw mma::diag::AppError(msg.toStdString(), "ValueError");
        }

        for (const PlannedPageTuple& p : expectedPages) {
            callCheck(check);
            const QString pagePath = winJoinPath(folder, p.srcName);
            if (mma::diag::isDetailed()) {
                mma::diag::debug(QStringLiteral("Проверка страницы | page=%1 file=%2")
                                     .arg(n + 1)
                                     .arg(mma::diag::reference(pagePath)));
            }
            const WinFileStat st = regularFile(pagePath);
            const PhysicalKey phys =
                (st.ino != 0)
                    ? PhysicalKey(std::tuple<quint64, quint64, QString>{st.dev, st.ino, QString()})
                    : PhysicalKey(winPathKey(pagePath));
            if (!seen.insert(phys).second) {
                const QString msg = QStringLiteral("Повторный файл • %1").arg(pagePath);
                throw mma::diag::AppError(msg.toStdString(), "ValueError");
            }
            if (st.size != p.size || hashFile(pagePath, check) != p.digest) {
                const QString msg =
                    QStringLiteral("Страница изменилась • повторите сканирование\n%1").arg(pagePath);
                throw mma::diag::AppError(msg.toStdString(), "ValueError");
            }
            if (decode) {
                checkImageFile(pagePath);
            }
            ++n;
            callProgress(progress, n, count, QStringLiteral("Проверка страниц"));
        }
    }
}

void checkOutput(const JsonObject& plan,
                 const QString& destRaw,
                 const CancelCheck& check,
                 bool checkIdentity) {
    const QString dest = normalizeWinPath(destRaw);
    const QString versionPrefix = plan.value(QStringLiteral("id")).toString().left(12);
    mma::diag::info(QStringLiteral("Проверка готового комплекта | version=%1 dir=%2")
                        .arg(versionPrefix, mma::diag::reference(dest)));

    if (isPlanArchiveOnly(plan)) {
        const QString ext = plan.value(QStringLiteral("archive")).toString();
        if (ext.isEmpty()) {
            throw mma::diag::AppError("Не указан формат архива в режиме «Только CBZ»", "ValueError");
        }
        const QString arc = archivePath(dest, ext);
        const QString arcParent = winParentPath(arc);
        try {
            if (!winPathsEqual(realDir(arcParent), arcParent)) {
                const QString msg = QStringLiteral("Архив был изменён • %1").arg(arc);
                throw mma::diag::AppError(msg.toStdString(), "ValueError");
            }
        } catch (const mma::diag::AppError&) {
            const QString msg = QStringLiteral("Архив был изменён • %1").arg(arc);
            throw mma::diag::AppError(msg.toStdString(), "ValueError");
        }
        (void)regularFile(arc);
        if (checkIdentity) {
            const std::optional<FileIdentity> expectedArcId =
                FileIdentity::fromJson(plan.value(QStringLiteral("archive_id")));
            if (!expectedArcId.has_value() || fileId(arc) != *expectedArcId) {
                const QString msg = QStringLiteral("Архив был изменён • %1").arg(arc);
                throw mma::diag::AppError(msg.toStdString(), "ValueError");
            }
        }
        const QString expectedArcHash = plan.value(QStringLiteral("archive_hash")).toString();
        if (expectedArcHash.isEmpty() || hashFile(arc, check) != expectedArcHash) {
            const QString msg = QStringLiteral("Архив был изменён • %1").arg(arc);
            throw mma::diag::AppError(msg.toStdString(), "ValueError");
        }

        // Verify exact page order, SHA-256 digests, optional ComicInfo.xml, and absence of foreign entries.
        std::vector<PlannedPageTuple> allPages;
        if (const JsonValue* inputsVal = plan.find(QStringLiteral("inputs"));
            inputsVal != nullptr && inputsVal->isArray()) {
            for (const JsonValue& srcVal : inputsVal->asArray()) {
                if (!srcVal.isObject()) continue;
                for (auto& pt : extractSrcPages(srcVal.asObject())) {
                    allPages.push_back(std::move(pt));
                }
            }
        }
        const bool includeXml = plan.value(QStringLiteral("export_comic_info")).toBool(false);
        const QString xmlName = QStringLiteral("ComicInfo.xml");
        const QString expectedXmlHash = plan.value(QStringLiteral("comic_info_hash")).toString();
        const qint64 expectedXmlSize = plan.value(QStringLiteral("comic_info_size")).toInt64(-1);

        ZipReader zf(arc);
        const std::size_t expectedCount = allPages.size() + (includeXml ? 1U : 0U);
        if (zf.entries().size() != expectedCount) {
            const QString msg = QStringLiteral("Архив был изменён • %1").arg(arc);
            throw mma::diag::AppError(msg.toStdString(), "ValueError");
        }
        for (std::size_t idx = 0; idx < allPages.size(); ++idx) {
            callCheck(check);
            const auto& ze = zf.entries()[idx];
            if (ze.name != allPages[idx].outName ||
                static_cast<qint64>(ze.uncompressedSize) != allPages[idx].size ||
                zf.hashEntrySha256(allPages[idx].outName, check) != allPages[idx].digest) {
                const QString msg = QStringLiteral("Не совпадает с сохранённой версией • %1").arg(arc);
                throw mma::diag::AppError(msg.toStdString(), "ValueError");
            }
        }
        if (includeXml) {
            callCheck(check);
            const auto& ze = zf.entries()[allPages.size()];
            if (ze.name != xmlName || expectedXmlHash.isEmpty() ||
                (expectedXmlSize >= 0 && static_cast<qint64>(ze.uncompressedSize) != expectedXmlSize) ||
                zf.hashEntrySha256(xmlName, check) != expectedXmlHash) {
                const QString msg = QStringLiteral("Не совпадает с сохранённой версией • %1").arg(arc);
                throw mma::diag::AppError(msg.toStdString(), "ValueError");
            }
        }
        return;
    }

    QString resolvedDest;
    try {
        resolvedDest = realDir(dest);
    } catch (const mma::diag::AppError&) {
        const QString msg = QStringLiteral("Папка была заменена • %1").arg(dest);
        throw mma::diag::AppError(msg.toStdString(), "ValueError");
    }
    if (!winPathsEqual(resolvedDest, dest)) {
        const QString msg = QStringLiteral("Папка была заменена • %1").arg(dest);
        throw mma::diag::AppError(msg.toStdString(), "ValueError");
    }
    if (checkIdentity) {
        const std::optional<FileIdentity> expectedFolderId =
            FileIdentity::fromJson(plan.value(QStringLiteral("folder_id")));
        if (!expectedFolderId.has_value() || fileId(dest) != *expectedFolderId) {
            const QString msg = QStringLiteral("Папка была заменена • %1").arg(dest);
            throw mma::diag::AppError(msg.toStdString(), "ValueError");
        }
    }

    QSet<QString> listing;
    for (const WinDirEntry& entry : enumerateDirectory(dest)) {
        listing.insert(entry.name);
    }

    if (const JsonValue* inputsVal = plan.find(QStringLiteral("inputs"));
        inputsVal != nullptr && inputsVal->isArray()) {
        for (const JsonValue& srcVal : inputsVal->asArray()) {
            if (!srcVal.isObject()) {
                continue;
            }
            for (const PlannedPageTuple& p : extractSrcPages(srcVal.asObject())) {
                callCheck(check);
                const QString outFile = winJoinPath(dest, p.outName);
                if (!listing.contains(p.outName)) {
                    const QString msg =
                        QStringLiteral("Не совпадает с сохранённой версией • %1").arg(outFile);
                    throw mma::diag::AppError(msg.toStdString(), "ValueError");
                }
                const WinFileStat st = regularFile(outFile);
                if (st.size != p.size || hashFile(outFile, check) != p.digest) {
                    const QString msg =
                        QStringLiteral("Не совпадает с сохранённой версией • %1").arg(outFile);
                    throw mma::diag::AppError(msg.toStdString(), "ValueError");
                }
                listing.remove(p.outName);
            }
        }
    }

    if (plan.value(QStringLiteral("export_comic_info")).toBool(false)) {
        callCheck(check);
        const QString xmlName = QStringLiteral("ComicInfo.xml");
        const QString xmlOut = winJoinPath(dest, xmlName);
        const QString expectedXmlHash = plan.value(QStringLiteral("comic_info_hash")).toString();
        const qint64 expectedXmlSize = plan.value(QStringLiteral("comic_info_size")).toInt64(-1);
        if (!listing.contains(xmlName) || expectedXmlHash.isEmpty()) {
            const QString msg =
                QStringLiteral("Не совпадает с сохранённой версией • %1").arg(xmlOut);
            throw mma::diag::AppError(msg.toStdString(), "ValueError");
        }
        const WinFileStat st = regularFile(xmlOut);
        if ((expectedXmlSize >= 0 && st.size != expectedXmlSize) ||
            hashFile(xmlOut, check) != expectedXmlHash) {
            const QString msg =
                QStringLiteral("Не совпадает с сохранённой версией • %1").arg(xmlOut);
            throw mma::diag::AppError(msg.toStdString(), "ValueError");
        }
        listing.remove(xmlName);
    }

    if (!listing.isEmpty()) {
        const QString msg = QStringLiteral("Посторонние файлы • %1").arg(dest);
        throw mma::diag::AppError(msg.toStdString(), "ValueError");
    }

    const QString ext = plan.value(QStringLiteral("archive")).toString();
    if (!ext.isEmpty()) {
        const QString arc = archivePath(dest, ext);
        (void)regularFile(arc);
        if (checkIdentity) {
            const std::optional<FileIdentity> expectedArcId =
                FileIdentity::fromJson(plan.value(QStringLiteral("archive_id")));
            if (!expectedArcId.has_value() || fileId(arc) != *expectedArcId) {
                const QString msg = QStringLiteral("Архив был изменён • %1").arg(arc);
                throw mma::diag::AppError(msg.toStdString(), "ValueError");
            }
        }
        const QString expectedArcHash = plan.value(QStringLiteral("archive_hash")).toString();
        if (expectedArcHash.isEmpty() || hashFile(arc, check) != expectedArcHash) {
            const QString msg = QStringLiteral("Архив был изменён • %1").arg(arc);
            throw mma::diag::AppError(msg.toStdString(), "ValueError");
        }
    }
}

bool hasRunningJobForDestination(const Store& store, const QString& dest) {
    QSqlQuery q(store.database());
    q.prepare(QStringLiteral(
        "SELECT 1 FROM jobs WHERE destination=? AND state NOT IN ('done','reverted') LIMIT 1"));
    q.addBindValue(winPathKey(dest));
    if (!q.exec()) {
        throw mma::diag::AppError(q.lastError().text().toStdString(), "OperationalError");
    }
    return q.next();
}

JsonObject revalidatePlanBeforeWrite(const Store& store,
                                     const JsonObject& snapshot,
                                     const VerifyOptions& options) {
    const QByteArray canonical = dumpJsonUtf8(JsonValue(snapshot));
    const std::optional<JsonValue> parsed = parseJson(canonical);
    if (!parsed.has_value() || !parsed->isObject()) {
        throw mma::diag::AppError("План повреждён • подтвердите заново", "ValueError");
    }
    JsonObject plan = parsed->asObject();
    verifyPlanSeal(plan);

    const QMap<QString, JsonObject> activeMap = store.active();
    const QString sid = plan.value(QStringLiteral("series")).toString();
    const std::optional<JsonObject> old =
        activeMap.contains(sid) ? std::optional<JsonObject>(activeMap.value(sid)) : std::nullopt;
    const QString oldId = old.has_value() ? old->value(QStringLiteral("id")).toString() : QString();
    if (oldId != plan.value(QStringLiteral("base")).toString()) {
        throw mma::diag::AppError("Устаревший план • обновите список", "ValueError");
    }

    const QString dest = normalizeWinPath(plan.value(QStringLiteral("dest")).toString());
    if (hasRunningJobForDestination(store, dest)) {
        throw mma::diag::AppError("Папка публикации занята другой операцией", "IntegrityError");
    }

    checkDestination(plan, old, options.freeSpace);

    const QString restorePath = plan.value(QStringLiteral("restore")).toString();
    const QString targetRoot = plan.value(QStringLiteral("target_root")).toString().isEmpty()
                                   ? winParentPath(dest)
                                   : plan.value(QStringLiteral("target_root")).toString();
    if (restorePath.isEmpty()) {
        const QStringList roots = toStringList(plan.value(QStringLiteral("roots")));
        (void)validateDirs(roots, targetRoot, winParentPath(store.path()));
    }

    if (old.has_value()) {
        callProgress(options.progress, 0, 0, QStringLiteral("Проверка предыдущей версии"));
        checkOutput(*old, dest, options.check);
        if (restorePath.isEmpty()) {
            if (const JsonValue* oldInputs = old->find(QStringLiteral("inputs"));
                oldInputs != nullptr && oldInputs->isArray()) {
                for (const JsonValue& srcVal : oldInputs->asArray()) {
                    if (!srcVal.isObject()) {
                        continue;
                    }
                    const JsonObject& src = srcVal.asObject();
                    const QString srcPath = src.value(QStringLiteral("path")).toString();
                    if (src.value(QStringLiteral("is_archive")).toBool(false)) {
                        (void)regularFile(srcPath);
                    } else {
                        (void)realDir(srcPath);
                    }
                }
            }
        }
    }

    if (!restorePath.isEmpty()) {
        checkOutput(plan, restorePath, options.check);
    } else {
        checkSources(plan, options.progress, options.check, options.decode);
    }
    callCheck(options.check);
    return plan;
}

void copyChecked(const QString& srcRaw,
                 const QString& targetRaw,
                 const QString& expectedDigest,
                 const CancelCheck& check,
                 std::vector<CreatedEntry>& created) {
    const QString src = normalizeWinPath(srcRaw);
    const QString target = normalizeWinPath(targetRaw);
    (void)regularFile(src);

    QFile reader(toWinLongPath(src));
    if (!reader.open(QIODevice::ReadOnly)) {
        throw mma::diag::AppError(reader.errorString().toStdString(), "OSError");
    }

    QCryptographicHash actual(QCryptographicHash::Sha256);
    {
        ExclusiveWinFile writer(target);
        created.push_back(CreatedEntry{target, fileId(target), false});
        QByteArray buf;
        buf.resize(static_cast<qsizetype>(kCopyBlockBytes));
        while (true) {
            const qint64 n = reader.read(buf.data(), buf.size());
            if (n < 0) {
                throw mma::diag::AppError(reader.errorString().toStdString(), "OSError");
            }
            if (n == 0) {
                break;
            }
            callCheck(check);
            actual.addData(QByteArrayView(buf.constData(), static_cast<qsizetype>(n)));
            writer.writeAll(buf.constData(), static_cast<qsizetype>(n));
        }
        writer.close();
    }

    const QString streamHex = QString::fromLatin1(actual.result().toHex());
    if (streamHex != expectedDigest || hashFile(target, check) != expectedDigest) {
        const QString msg = QStringLiteral("Не удалось подтвердить копию • %1").arg(src);
        throw mma::diag::AppError(msg.toStdString(), "ValueError");
    }
}

void discardTemporary(const std::vector<CreatedEntry>& created) {
    for (auto it = created.crbegin(); it != created.crend(); ++it) {
        try {
            const QString parent = winParentPath(it->path);
            if (!winPathsEqual(realDir(parent), parent) || fileId(it->path) != it->owner) {
                continue;
            }
            const std::wstring wide = toWinLongPath(it->path).toStdWString();
            const BOOL ok = it->isDir ? RemoveDirectoryW(wide.c_str()) : DeleteFileW(wide.c_str());
            if (!ok) {
                const DWORD err = GetLastError();
                throw mma::diag::AppError(winErrorText(err).toStdString(), "OSError");
            }
        } catch (const std::exception& exc) {
            mma::diag::fault(QStringLiteral("Не удалось убрать временный объект"), exc, true);
        }
    }
}

StagedCopyResult stagePlanPages(JsonObject& plan,
                                const ProgressCallback& progress,
                                const CancelCheck& check,
                                std::vector<CreatedEntry>* externalCreated) {
    std::vector<CreatedEntry> localCreated;
    std::vector<CreatedEntry>& created = (externalCreated != nullptr) ? *externalCreated : localCreated;
    const bool ownsCleanup = (externalCreated == nullptr);

    const QString dest = normalizeWinPath(plan.value(QStringLiteral("dest")).toString());
    const QString destParent = winParentPath(dest);
    const QString authorFolder = plan.value(QStringLiteral("author_folder")).toString();
    const QString planId = plan.value(QStringLiteral("id")).toString();
    const QString stage = winJoinPath(destParent, QStringLiteral(".mma-") + planId);
    const QString newDir = winJoinPath(stage, QStringLiteral("new"));
    const QString restorePath = plan.value(QStringLiteral("restore")).toString();

    try {
        callCheck(check);
        if (!authorFolder.isEmpty() && !pathExistsNoFollow(destParent)) {
            (void)createExclusiveDir(destParent, created);
        }
        (void)createExclusiveDir(stage, created);
        const FileIdentity folderId = createExclusiveDir(newDir, created);
        plan.insert(QStringLiteral("folder_id"), JsonValue(folderId.toJson()));

        const int total = countPlanPages(plan);
        mma::diag::info(QStringLiteral("Копирование во временную папку | pages=%1").arg(total));

        const bool restoreFromArchive = !restorePath.isEmpty() && isPlanArchiveOnly(plan);
        std::unique_ptr<ZipReader> restoreZip;
        if (restoreFromArchive) {
            const QString ext = plan.value(QStringLiteral("archive")).toString();
            restoreZip = std::make_unique<ZipReader>(archivePath(restorePath, ext));
        }

        int pageIndex = 0;
        const JsonValue* inputsVal = plan.find(QStringLiteral("inputs"));
        if (inputsVal != nullptr && inputsVal->isArray()) {
            for (const JsonValue& srcVal : inputsVal->asArray()) {
                if (!srcVal.isObject()) {
                    continue;
                }
                const JsonObject& src = srcVal.asObject();
                const std::vector<PlannedPageTuple> pages = extractSrcPages(src);
                if (restoreFromArchive) {
                    for (const PlannedPageTuple& p : pages) {
                        callCheck(check);
                        ++pageIndex;
                        copyArchiveMemberChecked(*restoreZip, p.outName, winJoinPath(newDir, p.outName),
                                                 p.digest, p.outName, check, created);
                        callProgress(progress, pageIndex, total, QStringLiteral("Копирование"));
                    }
                } else if (!restorePath.isEmpty()) {
                    for (const PlannedPageTuple& p : pages) {
                        callCheck(check);
                        ++pageIndex;
                        copyChecked(winJoinPath(restorePath, p.outName),
                                    winJoinPath(newDir, p.outName),
                                    p.digest, check, created);
                        callProgress(progress, pageIndex, total, QStringLiteral("Копирование"));
                    }
                } else if (src.value(QStringLiteral("is_archive")).toBool(false)) {
                    const QString arcPath = normalizeWinPath(src.value(QStringLiteral("path")).toString());
                    ArchiveReader zf(arcPath, check);
                    for (const PlannedPageTuple& p : pages) {
                        callCheck(check);
                        ++pageIndex;
                        const QString pageLabel = QStringLiteral("%1 / %2").arg(arcPath, p.srcName);
                        if (mma::diag::isDetailed()) {
                            mma::diag::debug(QStringLiteral("Копирование страницы | page=%1 file=%2")
                                                 .arg(pageIndex)
                                                 .arg(mma::diag::reference(pageLabel)));
                        }
                        copyArchiveMemberChecked(zf, p.srcName, winJoinPath(newDir, p.outName),
                                                 p.digest, pageLabel, check, created);
                        callProgress(progress, pageIndex, total, QStringLiteral("Копирование"));
                    }
                } else {
                    const QString folder = normalizeWinPath(src.value(QStringLiteral("path")).toString());
                    for (const PlannedPageTuple& p : pages) {
                        callCheck(check);
                        ++pageIndex;
                        const QString srcFile = winJoinPath(folder, p.srcName);
                        if (mma::diag::isDetailed()) {
                            mma::diag::debug(QStringLiteral("Копирование страницы | page=%1 file=%2")
                                                 .arg(pageIndex)
                                                 .arg(mma::diag::reference(srcFile)));
                        }
                        copyChecked(srcFile, winJoinPath(newDir, p.outName), p.digest, check, created);
                        callProgress(progress, pageIndex, total, QStringLiteral("Копирование"));
                    }
                }
            }
        }

        if (plan.value(QStringLiteral("export_comic_info")).toBool(false)) {
            callCheck(check);
            const QString xmlName = QStringLiteral("ComicInfo.xml");
            const QString xmlTarget = winJoinPath(newDir, xmlName);
            const QString expectedXmlHash = plan.value(QStringLiteral("comic_info_hash")).toString();
            if (expectedXmlHash.isEmpty()) {
                throw mma::diag::AppError("Повреждён контрольный хеш ComicInfo.xml", "ValueError");
            }
            if (restoreFromArchive) {
                copyArchiveMemberChecked(*restoreZip, xmlName, xmlTarget, expectedXmlHash, xmlName, check, created);
            } else if (!restorePath.isEmpty()) {
                copyChecked(winJoinPath(restorePath, xmlName), xmlTarget, expectedXmlHash, check, created);
            } else {
                const QByteArray xmlBytes =
                    plan.value(QStringLiteral("comic_info_xml")).toString().toUtf8();
                const QString actualBytesHash = QString::fromLatin1(
                    QCryptographicHash::hash(xmlBytes, QCryptographicHash::Sha256).toHex());
                if (actualBytesHash != expectedXmlHash || !readXmlBytes(xmlBytes).info.valid) {
                    throw mma::diag::AppError("Повреждены данные ComicInfo.xml в плане", "ValueError");
                }
                {
                    ExclusiveWinFile writer(xmlTarget);
                    created.push_back(CreatedEntry{xmlTarget, fileId(xmlTarget), false});
                    writer.writeAll(xmlBytes.constData(), xmlBytes.size());
                    writer.close();
                }
                if (hashFile(xmlTarget, check) != expectedXmlHash) {
                    const QString msg =
                        QStringLiteral("Не удалось подтвердить копию • %1").arg(xmlTarget);
                    throw mma::diag::AppError(msg.toStdString(), "ValueError");
                }
            }
        }

        StagedCopyResult res;
        res.stageDir = stage;
        res.newDir = newDir;
        res.folderId = folderId;
        if (ownsCleanup) {
            res.created = std::move(localCreated);
        }
        return res;
    } catch (...) {
        if (ownsCleanup) {
            discardTemporary(localCreated);
        }
        throw;
    }
}

void writeArchive(JsonObject& plan,
                  const QString& destDirRaw,
                  const ProgressCallback& progress,
                  const CancelCheck& check,
                  std::vector<CreatedEntry>& created) {
    const QString ext = plan.value(QStringLiteral("archive")).toString();
    if (ext.isEmpty()) {
        return;
    }
    if (!isSupportedArchiveExt(ext)) {
        throw mma::diag::AppError("Недопустимый формат архива", "ValueError");
    }

    const QString destDir = normalizeWinPath(destDirRaw);
    const QString arc = archivePath(destDir, ext);
    const QString extLabel = ext.mid(1).toUpper();
    const int total = countPlanPages(plan);

    mma::diag::info(QStringLiteral("Начата упаковка | archive=%1").arg(ext));

    std::vector<PlannedPageTuple> allPages;
    allPages.reserve(static_cast<std::size_t>(total));
    if (const JsonValue* inputsVal = plan.find(QStringLiteral("inputs"));
        inputsVal != nullptr && inputsVal->isArray()) {
        for (const JsonValue& srcVal : inputsVal->asArray()) {
            if (!srcVal.isObject()) {
                continue;
            }
            auto srcPages = extractSrcPages(srcVal.asObject());
            for (auto& pt : srcPages) {
                allPages.push_back(std::move(pt));
            }
        }
    }

    const bool includeComicInfo = plan.value(QStringLiteral("export_comic_info")).toBool(false);
    const QString xmlName = QStringLiteral("ComicInfo.xml");
    const QString expectedXmlHash = plan.value(QStringLiteral("comic_info_hash")).toString();

    {
        StoredZipWriter writer(arc);
        created.push_back(CreatedEntry{arc, fileId(arc), false});

        int i = 0;
        for (const PlannedPageTuple& p : allPages) {
            callCheck(check);
            ++i;
            mma::diag::debug(QStringLiteral("Упаковка страницы | page=%1").arg(i));
            writer.addFile(p.outName, winJoinPath(destDir, p.outName), check);
            callProgress(progress, i, total, QStringLiteral("Упаковка ") + extLabel);
        }
        if (includeComicInfo) {
            callCheck(check);
            writer.addFile(xmlName, winJoinPath(destDir, xmlName), check);
        }
        writer.finish();
    }

    mma::diag::info(QStringLiteral("Проверка архива и порядка страниц | pages=%1").arg(total));
    ZipReader zf(arc);
    const std::size_t expectedEntryCount = allPages.size() + (includeComicInfo ? 1U : 0U);
    if (zf.entries().size() != expectedEntryCount) {
        throw mma::diag::AppError("Нарушен порядок страниц архива", "ValueError");
    }
    for (std::size_t idx = 0; idx < allPages.size(); ++idx) {
        if (zf.entries()[idx].name != allPages[idx].outName) {
            throw mma::diag::AppError("Нарушен порядок страниц архива", "ValueError");
        }
    }
    if (includeComicInfo && zf.entries()[allPages.size()].name != xmlName) {
        throw mma::diag::AppError("Нарушен порядок страниц архива", "ValueError");
    }
    for (const PlannedPageTuple& p : allPages) {
        callCheck(check);
        if (zf.hashEntrySha256(p.outName, check) != p.digest) {
            const QString msg = QStringLiteral("Ошибка проверки архива • %1").arg(p.outName);
            throw mma::diag::AppError(msg.toStdString(), "ValueError");
        }
    }
    if (includeComicInfo) {
        callCheck(check);
        if (expectedXmlHash.isEmpty() || zf.hashEntrySha256(xmlName, check) != expectedXmlHash) {
            const QString msg = QStringLiteral("Ошибка проверки архива • %1").arg(xmlName);
            throw mma::diag::AppError(msg.toStdString(), "ValueError");
        }
    }

    plan.insert(QStringLiteral("archive_id"), JsonValue(fileId(arc).toJson()));
    plan.insert(QStringLiteral("archive_hash"), JsonValue(hashFile(arc, check)));
}

namespace {

void callHook(const PublishHook& hook, const QString& point) {
    if (hook) {
        hook(point);
    }
}

void execBuilderQuery(QSqlQuery& q) {
    if (!q.exec()) {
        const QString errText = q.lastError().text();
        const QString nativeCode = q.lastError().nativeErrorCode();
        const bool isIntegrity =
            errText.contains(QStringLiteral("UNIQUE constraint"), Qt::CaseInsensitive) ||
            errText.contains(QStringLiteral("CONSTRAINT"), Qt::CaseInsensitive) ||
            nativeCode == QLatin1String("19") || nativeCode == QLatin1String("2067") ||
            nativeCode == QLatin1String("1555");
        throw mma::diag::AppError(errText.toStdString(),
                                  isIntegrity ? "IntegrityError" : "OperationalError");
    }
}

void recordJob(Store& store, const JsonObject& job, const QString& state, const QString& event) {
    store.inTransaction([&] {
        QSqlDatabase db = store.database();
        QSqlQuery upd(db);
        upd.prepare(QStringLiteral(
            "UPDATE jobs SET state=?, details=?, updated=CURRENT_TIMESTAMP WHERE id=?"));
        upd.addBindValue(state);
        upd.addBindValue(dumpJson(JsonValue(job)));
        upd.addBindValue(job.value(QStringLiteral("id")).toString());
        execBuilderQuery(upd);

        QSqlQuery ins(db);
        ins.prepare(QStringLiteral("INSERT INTO events(job,action) VALUES(?,?)"));
        ins.addBindValue(job.value(QStringLiteral("id")).toString());
        ins.addBindValue(event);
        execBuilderQuery(ins);
    });
}

qint64 dirSizeBytes(const QString& dirPath) {
    qint64 total = 0;
    try {
        for (const WinDirEntry& entry : enumerateDirectory(dirPath)) {
            if (entry.isLink()) {
                continue;
            }
            if (entry.isDir()) {
                total += dirSizeBytes(entry.fullPath);
            } else if (entry.isRegularFile()) {
                total += entry.size;
            }
        }
    } catch (const std::exception&) {
    }
    return total;
}

bool removeTreeSafe(const QString& dirPath) {
    try {
        for (const WinDirEntry& entry : enumerateDirectory(dirPath)) {
            if (entry.isLink()) {
                // Never traverse into symlinks/junctions
                const std::wstring w = toWinLongPath(entry.fullPath).toStdWString();
                if (entry.isDir()) {
                    RemoveDirectoryW(w.c_str());
                } else {
                    DeleteFileW(w.c_str());
                }
                continue;
            }
            if (entry.isDir()) {
                if (!removeTreeSafe(entry.fullPath)) {
                    return false;
                }
            } else {
                const std::wstring w = toWinLongPath(entry.fullPath).toStdWString();
                if (!DeleteFileW(w.c_str())) {
                    return false;
                }
            }
        }
        const std::wstring wDir = toWinLongPath(dirPath).toStdWString();
        return RemoveDirectoryW(wDir.c_str()) != 0;
    } catch (const std::exception&) {
        return false;
    }
}

}  // namespace

void moveObject(const QString& srcRaw, const QString& dstRaw, const FileIdentity& expected) {
    const QString src = normalizeWinPath(srcRaw);
    const QString dst = normalizeWinPath(dstRaw);
    const QString srcParent = winParentPath(src);
    const QString dstParent = winParentPath(dst);

    try {
        if (!winPathsEqual(realDir(srcParent), srcParent) ||
            !winPathsEqual(realDir(dstParent), dstParent)) {
            throw mma::diag::AppError("Путь публикации изменился", "ValueError");
        }
    } catch (const mma::diag::AppError&) {
        throw mma::diag::AppError("Путь публикации изменился", "ValueError");
    }

    if (fileId(src) != expected || pathExistsNoFollow(dst)) {
        const QString msg = QStringLiteral("Конфликт при переключении • %1 → %2").arg(src, dst);
        throw mma::diag::AppError(msg.toStdString(), "ValueError");
    }

#ifdef Q_OS_WIN
    const std::wstring wSrc = toWinLongPath(src).toStdWString();
    const std::wstring wDst = toWinLongPath(dst).toStdWString();
    if (!MoveFileExW(wSrc.c_str(), wDst.c_str(), 0)) {
        const DWORD err = GetLastError();
        throw mma::diag::AppError(winErrorText(err).toStdString(), "OSError");
    }
#else
    throw mma::diag::AppError("Unsupported platform", "OSError");
#endif
}

void revertJob(Store& store, JsonObject& job) {
    const QString jobId = job.value(QStringLiteral("id")).toString();
    JsonArray moves;
    if (const JsonValue* mVal = job.find(QStringLiteral("moves")); mVal != nullptr && mVal->isArray()) {
        moves = mVal->asArray();
    }

    mma::diag::info(QStringLiteral("Начат возврат исходного состояния | job=%1 moves=%2")
                        .arg(jobId.left(12))
                        .arg(moves.size()));

    for (auto it = moves.crbegin(); it != moves.crend(); ++it) {
        if (!it->isArray() || it->asArray().size() < 3) {
            throw mma::diag::AppError("Повреждена запись переименований задачи", "ValueError");
        }
        const JsonArray& row = it->asArray();
        const QString src = normalizeWinPath(row[0].toString());
        const QString dst = normalizeWinPath(row[1].toString());
        const std::optional<FileIdentity> owner = FileIdentity::fromJson(row[2]);
        if (!owner.has_value()) {
            const QString msg = QStringLiteral("Восстановление заблокировано • %1").arg(src);
            throw mma::diag::AppError(msg.toStdString(), "ValueError");
        }
        if (pathExistsNoFollow(src)) {
            if (fileId(src) != *owner) {
                const QString msg = QStringLiteral("Восстановление заблокировано • %1").arg(src);
                throw mma::diag::AppError(msg.toStdString(), "ValueError");
            }
        } else {
            mma::diag::info(QStringLiteral("Возврат объекта | from=%1 to=%2")
                                .arg(mma::diag::reference(dst), mma::diag::reference(src)));
            moveObject(dst, src, *owner);
        }
    }

    if (const JsonValue* oldVal = job.find(QStringLiteral("old"));
        oldVal != nullptr && oldVal->isObject() && !moves.empty()) {
        const JsonObject& oldObj = oldVal->asObject();
        checkOutput(oldObj, oldObj.value(QStringLiteral("dest")).toString());
    }

    recordJob(store, job, QStringLiteral("reverted"), QStringLiteral("rollback"));
    mma::diag::info(QStringLiteral("Исходное состояние восстановлено | job=%1").arg(jobId.left(12)));
}

QStringList recoverJobs(Store& store) {
    QStringList messages;
    std::vector<QString> rawRows;
    {
        QSqlQuery q(store.database());
        q.prepare(QStringLiteral("SELECT details FROM jobs WHERE state NOT IN ('done','reverted')"));
        execBuilderQuery(q);
        while (q.next()) {
            rawRows.push_back(q.value(0).toString());
        }
    }

    mma::diag::info(QStringLiteral("Проверка незавершённых операций | count=%1").arg(rawRows.size()));
    for (const QString& raw : rawRows) {
        const auto parsed = parseJson(raw);
        if (!parsed.has_value() || !parsed->isObject()) {
            messages.append(QStringLiteral("Нужна ручная проверка • повреждена запись незавершённой задачи"));
            continue;
        }
        JsonObject job = parsed->asObject();
        const QString jobId = job.value(QStringLiteral("id")).toString();
        const QString stage = job.value(QStringLiteral("stage")).toString();

        mma::diag::OperationScope op(jobId.left(12));
        try {
            mma::diag::warning(QStringLiteral("Восстановление незавершённой операции"));
            revertJob(store, job);
            messages.append(QStringLiteral("Незавершённая публикация отменена. Рабочие файлы • %1").arg(stage));
        } catch (const std::exception& exc) {
            mma::diag::fault(QStringLiteral("Восстановление заблокировано"), exc);
            messages.append(QStringLiteral("Нужна ручная проверка • %1\n%2")
                                .arg(stage, QString::fromUtf8(exc.what())));
        }
    }
    return messages;
}

JsonObject rollbackPlan(const Store& store, const JsonObject& current) {
    const QString baseId = current.value(QStringLiteral("base")).toString();
    if (baseId.isEmpty()) {
        throw mma::diag::AppError("Нет предыдущей версии", "ValueError");
    }

    QSqlQuery q(store.database());
    q.prepare(QStringLiteral("SELECT plan FROM versions WHERE id=?"));
    q.addBindValue(baseId);
    execBuilderQuery(q);
    if (!q.next()) {
        throw mma::diag::AppError("Предыдущая версия не найдена в реестре", "ValueError");
    }

    const std::optional<JsonValue> parsed = parseJson(q.value(0).toString());
    if (!parsed.has_value() || !parsed->isObject()) {
        throw mma::diag::AppError("Повреждена запись предыдущей версии", "ValueError");
    }

    JsonObject previous = parsed->asObject();
    previous.insert(QStringLiteral("id"), QUuid::createUuid().toString(QUuid::Id128));
    previous.insert(QStringLiteral("base"), current.value(QStringLiteral("id")));
    previous.insert(QStringLiteral("restore"), current.value(QStringLiteral("backup")));
    return sealPlan(std::move(previous));
}

JsonObject publish(Store& store,
                   const JsonObject& snapshot,
                   const PublishOptions& options) {
    const QString snapId = snapshot.value(QStringLiteral("id")).toString();
    const bool hasBase = !snapshot.value(QStringLiteral("base")).toString().isEmpty();
    const bool isRestore = !snapshot.value(QStringLiteral("restore")).toString().isEmpty();
    const qsizetype chapters =
        (snapshot.find(QStringLiteral("inputs")) != nullptr &&
         snapshot.value(QStringLiteral("inputs")).isArray())
            ? static_cast<qsizetype>(snapshot.value(QStringLiteral("inputs")).asArray().size())
            : 0;
    const QString arcLabel = snapshot.value(QStringLiteral("archive")).toString().isEmpty()
                                 ? QStringLiteral("none")
                                 : snapshot.value(QStringLiteral("archive")).toString();

    mma::diag::info(QStringLiteral(
                        "Проверка плана | job=%1 update=%2 restore=%3 chapters=%4 bytes=%5 archive=%6")
                        .arg(snapId.left(12))
                        .arg(hasBase ? QStringLiteral("true") : QStringLiteral("false"))
                        .arg(isRestore ? QStringLiteral("true") : QStringLiteral("false"))
                        .arg(chapters)
                        .arg(snapshot.value(QStringLiteral("size")).toInt64(0))
                        .arg(arcLabel));

    const QByteArray canonical = dumpJsonUtf8(JsonValue(snapshot));
    const std::optional<JsonValue> parsed = parseJson(canonical);
    if (!parsed.has_value() || !parsed->isObject()) {
        throw mma::diag::AppError("План повреждён • подтвердите заново", "ValueError");
    }
    JsonObject plan = parsed->asObject();
    verifyPlanSeal(plan);

    const QMap<QString, JsonObject> activeMap = store.active();
    const QString sid = plan.value(QStringLiteral("series")).toString();
    const std::optional<JsonObject> old =
        activeMap.contains(sid) ? std::optional<JsonObject>(activeMap.value(sid)) : std::nullopt;
    const QString oldId = old.has_value() ? old->value(QStringLiteral("id")).toString() : QString();
    if (oldId != plan.value(QStringLiteral("base")).toString()) {
        throw mma::diag::AppError("Устаревший план • обновите список", "ValueError");
    }

    const QString dest = normalizeWinPath(plan.value(QStringLiteral("dest")).toString());
    checkDestination(plan, old, options.freeSpace);

    const QString planId = plan.value(QStringLiteral("id")).toString();
    const QString stage = winJoinPath(winParentPath(dest), QStringLiteral(".mma-") + planId);
    const QString newDir = winJoinPath(stage, QStringLiteral("new"));
    const QString backupDir = winJoinPath(stage, QStringLiteral("previous"));
    const QString restorePath = plan.value(QStringLiteral("restore")).toString();
    const QString targetRoot = plan.value(QStringLiteral("target_root")).toString().isEmpty()
                                   ? winParentPath(dest)
                                   : plan.value(QStringLiteral("target_root")).toString();
    if (restorePath.isEmpty()) {
        (void)validateDirs(toStringList(plan.value(QStringLiteral("roots"))),
                           targetRoot, winParentPath(store.path()));
    }

    const QString key = winPathKey(dest);
    JsonObject job;
    job.insert(QStringLiteral("id"), planId);
    job.insert(QStringLiteral("stage"), stage);
    job.insert(QStringLiteral("old"), old.has_value() ? JsonValue(*old) : JsonValue(nullptr));
    job.insert(QStringLiteral("plan"), JsonValue(plan));
    job.insert(QStringLiteral("moves"), JsonArray{});

    std::vector<CreatedEntry> created;
    store.inTransaction([&] {
        QSqlQuery ins(store.database());
        ins.prepare(QStringLiteral(
            "INSERT INTO jobs(id,destination,details,state) VALUES(?,?,?,'pending')"));
        ins.addBindValue(planId);
        ins.addBindValue(key);
        ins.addBindValue(dumpJson(JsonValue(job)));
        execBuilderQuery(ins);
    });
    mma::diag::info(QStringLiteral("Публикация зарегистрирована в SQLite"));

    try {
        if (old.has_value()) {
            callProgress(options.progress, 0, 0, QStringLiteral("Проверка предыдущей версии"));
            checkOutput(*old, dest, options.check);
            if (restorePath.isEmpty()) {
                if (const JsonValue* oldInputs = old->find(QStringLiteral("inputs"));
                    oldInputs != nullptr && oldInputs->isArray()) {
                    for (const JsonValue& srcVal : oldInputs->asArray()) {
                        if (!srcVal.isObject()) {
                            continue;
                        }
                        const JsonObject& src = srcVal.asObject();
                        const QString srcPath = src.value(QStringLiteral("path")).toString();
                        if (src.value(QStringLiteral("is_archive")).toBool(false)) {
                            (void)regularFile(srcPath);
                        } else {
                            (void)realDir(srcPath);
                        }
                    }
                }
            }
        }

        if (!restorePath.isEmpty()) {
            checkOutput(plan, restorePath, options.check);
        } else {
            checkSources(plan, options.progress, options.check, /*decode=*/true);
        }
        callCheck(options.check);

        (void)stagePlanPages(plan, options.progress, options.check, &created);

        if (!plan.value(QStringLiteral("archive")).toString().isEmpty()) {
            writeArchive(plan, newDir, options.progress, options.check, created);
        }

        callProgress(options.progress, 0, 0, QStringLiteral("Сверка перед публикацией"));
        mma::diag::info(QStringLiteral("Сверка перед публикацией"));
        checkOutput(plan, newDir, options.check);
        if (restorePath.isEmpty()) {
            checkSources(plan, options.progress, options.check, /*decode=*/false);
        }
        if (old.has_value()) {
            checkOutput(*old, dest, options.check);
            plan.insert(QStringLiteral("backup"), backupDir);
        }
        callCheck(options.check);
        callProgress(options.progress, 0, 0, QStringLiteral("Публикация • дождитесь завершения"));

        const bool newArchiveOnly = isPlanArchiveOnly(plan);
        const bool oldArchiveOnly = old.has_value() && isPlanArchiveOnly(*old);

        struct PlannedMove {
            QString src;
            QString dst;
            FileIdentity owner;
        };
        std::vector<PlannedMove> moves;
        if (old.has_value()) {
            if (!oldArchiveOnly) {
                const auto oldFolderId = FileIdentity::fromJson(old->value(QStringLiteral("folder_id")));
                if (!oldFolderId.has_value()) {
                    throw mma::diag::AppError("Повреждён идентификатор предыдущей папки", "ValueError");
                }
                moves.push_back({dest, backupDir, *oldFolderId});
            }
            const QString oldExt = old->value(QStringLiteral("archive")).toString();
            if (!oldExt.isEmpty()) {
                const auto oldArcId = FileIdentity::fromJson(old->value(QStringLiteral("archive_id")));
                if (!oldArcId.has_value()) {
                    throw mma::diag::AppError("Повреждён идентификатор предыдущего архива", "ValueError");
                }
                moves.push_back({archivePath(dest, oldExt), archivePath(backupDir, oldExt), *oldArcId});
            }
        }
        const auto newFolderId = FileIdentity::fromJson(plan.value(QStringLiteral("folder_id")));
        if (!newFolderId.has_value()) {
            throw mma::diag::AppError("Повреждён идентификатор новой папки", "ValueError");
        }
        if (!newArchiveOnly) {
            moves.push_back({newDir, dest, *newFolderId});
        }
        const QString newExt = plan.value(QStringLiteral("archive")).toString();
        if (!newExt.isEmpty()) {
            const auto newArcId = FileIdentity::fromJson(plan.value(QStringLiteral("archive_id")));
            if (!newArcId.has_value()) {
                throw mma::diag::AppError("Повреждён идентификатор нового архива", "ValueError");
            }
            moves.push_back({archivePath(newDir, newExt), archivePath(dest, newExt), *newArcId});
        }

        plan = sealPlan(std::move(plan));
        job.insert(QStringLiteral("plan"), JsonValue(plan));

        JsonArray recordedMoves;
        for (std::size_t i = 0; i < moves.size(); ++i) {
            const PlannedMove& mv = moves[i];
            const QString step = winPathsEqual(winParentPath(mv.dst), stage)
                                     ? QStringLiteral("Сохранение предыдущей версии")
                                     : QStringLiteral("Публикация новой версии");
            const QString what = (winPathsEqual(mv.src, dest) || winPathsEqual(mv.src, newDir))
                                     ? QStringLiteral("папка")
                                     : QStringLiteral("архив");

            JsonArray moveTuple;
            moveTuple.emplace_back(mv.src);
            moveTuple.emplace_back(mv.dst);
            moveTuple.emplace_back(mv.owner.toJson());
            recordedMoves.emplace_back(std::move(moveTuple));
            job.insert(QStringLiteral("moves"), JsonValue(recordedMoves));

            const QString beforeEvt = QStringLiteral("before %1").arg(i);
            const QString afterEvt = QStringLiteral("after %1").arg(i);
            recordJob(store, job, QStringLiteral("moving"), beforeEvt);
            mma::diag::info(QStringLiteral("%1 | step=%2 object=%3 state=before")
                                .arg(step)
                                .arg(i + 1)
                                .arg(what));
            callHook(options.hook, beforeEvt);
            moveObject(mv.src, mv.dst, mv.owner);
            callHook(options.hook, afterEvt);
            recordJob(store, job, QStringLiteral("moving"), afterEvt);
            mma::diag::info(QStringLiteral("%1 | step=%2 object=%3 state=after")
                                .arg(step)
                                .arg(i + 1)
                                .arg(what));
        }

        checkOutput(plan, dest);
        callHook(options.hook, QStringLiteral("before commit"));
        mma::diag::info(QStringLiteral("Запись версии в реестр"));
        store.inTransaction([&] {
            QSqlDatabase db = store.database();

            QSqlQuery insVer(db);
            insVer.prepare(QStringLiteral("INSERT INTO versions(id,series,plan) VALUES(?,?,?)"));
            insVer.addBindValue(planId);
            insVer.addBindValue(sid);
            insVer.addBindValue(dumpJson(JsonValue(plan)));
            execBuilderQuery(insVer);

            QSqlQuery insAct(db);
            insAct.prepare(QStringLiteral(
                "INSERT INTO active VALUES(?,?,?) ON CONFLICT(series) "
                "DO UPDATE SET destination=excluded.destination, version=excluded.version"));
            insAct.addBindValue(sid);
            insAct.addBindValue(key);
            insAct.addBindValue(planId);
            execBuilderQuery(insAct);

            QSqlQuery updJob(db);
            updJob.prepare(QStringLiteral("UPDATE jobs SET state='done' WHERE id=?"));
            updJob.addBindValue(planId);
            execBuilderQuery(updJob);

            QSqlQuery insEvt(db);
            insEvt.prepare(QStringLiteral("INSERT INTO events(job,action) VALUES(?,?)"));
            insEvt.addBindValue(planId);
            insEvt.addBindValue(QStringLiteral("commit"));
            execBuilderQuery(insEvt);
        });
    } catch (const std::exception& error) {
        if (dynamic_cast<const mma::diag::CancelledError*>(&error) != nullptr) {
            mma::diag::info(QStringLiteral("Публикация прервана по запросу пользователя"));
        } else {
            mma::diag::fault(QStringLiteral("Сбой публикации до фиксации"), error);
        }
        try {
            revertJob(store, job);
        } catch (const std::exception& exc) {
            mma::diag::fault(QStringLiteral("Сбой возврата предыдущей версии"), exc);
            const QString msg = QStringLiteral("Не удалось вернуть предыдущую версию • %1\n%2")
                                    .arg(stage, QString::fromUtf8(exc.what()));
            throw mma::diag::AppError(msg.toStdString(), "RuntimeError", error.what());
        }
        discardTemporary(created);
        throw;
    }

    mma::diag::info(QStringLiteral("Версия зафиксирована | job=%1").arg(planId.left(12)));
    callHook(options.hook, QStringLiteral("after commit"));
    if (isPlanArchiveOnly(plan) && pathExistsNoFollow(newDir)) {
        const auto expectedNewId = FileIdentity::fromJson(plan.value(QStringLiteral("folder_id")));
        try {
            if (expectedNewId.has_value() && fileId(newDir) == *expectedNewId) {
                (void)removeTreeSafe(newDir);
            }
        } catch (const std::exception& exc) {
            mma::diag::fault(QStringLiteral("Не удалось убрать временную папку страниц"), exc, true);
        }
    }
    if (!old.has_value()) {
        const std::wstring wStage = toWinLongPath(stage).toStdWString();
        if (!RemoveDirectoryW(wStage.c_str())) {
            const DWORD err = GetLastError();
            const mma::diag::AppError exc(winErrorText(err).toStdString(), "OSError");
            mma::diag::fault(QStringLiteral("Не удалось убрать рабочую папку"), exc, true);
        }
    }
    return plan;
}

std::vector<BackupEntry> listBackups(const QString& targetRaw, const Store* store) {
    std::vector<BackupEntry> found;
    if (targetRaw.isEmpty()) {
        return found;
    }
    const QString root = normalizeWinPath(targetRaw);
    const auto rootStat = tryLstatWin(root);
    if (!rootStat.has_value() || !rootStat->isDir() || rootStat->isLink()) {
        return found;
    }

    QSet<QString> activeStages;
    if (store != nullptr && !store->isClosed()) {
        try {
            QSqlQuery q(store->database());
            if (q.exec(QStringLiteral("SELECT details FROM jobs WHERE state NOT IN ('done','reverted')"))) {
                while (q.next()) {
                    const auto parsed = parseJson(q.value(0).toString());
                    if (parsed.has_value() && parsed->isObject()) {
                        const QString st = parsed->asObject().value(QStringLiteral("stage")).toString();
                        if (!st.isEmpty()) {
                            activeStages.insert(winPathKey(st));
                        }
                    }
                }
            }
        } catch (const std::exception&) {
        }
    }

    QStringList scanDirs;
    scanDirs.append(root);
    try {
        for (const WinDirEntry& entry : enumerateDirectory(root)) {
            if (entry.isDir() && !entry.name.startsWith(QStringLiteral(".mma-")) && !entry.isLink()) {
                scanDirs.append(entry.fullPath);
            }
        }
    } catch (const std::exception&) {
    }

    for (const QString& parent : scanDirs) {
        try {
            for (const WinDirEntry& entry : enumerateDirectory(parent)) {
                if (entry.name.startsWith(QStringLiteral(".mma-")) && entry.isDir() && !entry.isLink()) {
                    if (!activeStages.contains(winPathKey(entry.fullPath))) {
                        found.push_back(BackupEntry{entry.fullPath, dirSizeBytes(entry.fullPath)});
                    }
                }
            }
        } catch (const std::exception&) {
        }
    }
    return found;
}

BackupCleanupResult cleanupBackups(const QString& target, const Store* store) {
    BackupCleanupResult res;
    for (const BackupEntry& entry : listBackups(target, store)) {
        if (removeTreeSafe(entry.path)) {
            res.removedCount += 1;
            res.freedBytes += entry.bytes;
        } else {
            const mma::diag::AppError exc("Не удалось удалить каталог резерва", "OSError");
            mma::diag::fault(QStringLiteral("Не удалось очистить резервную копию"), exc, true);
        }
    }
    mma::diag::info(QStringLiteral("Очистка резервов завершена | removed=%1 bytes=%2")
                        .arg(res.removedCount)
                        .arg(res.freedBytes));
    return res;
}

namespace {

QString compactNumberSequence(const QStringList& tokens) {
    QStringList dedup;
    for (const QString& raw : tokens) {
        const QString t = raw.trimmed();
        if (t.isEmpty()) continue;
        if (dedup.isEmpty() || dedup.last() != t) {
            dedup.append(t);
        }
    }
    auto parsePositiveInt = [](const QString& s, qint64& out) -> bool {
        if (s.isEmpty()) return false;
        for (const QChar c : s) {
            if (!c.isDigit()) return false;
        }
        bool ok = false;
        out = s.toLongLong(&ok);
        return ok && out >= 0;
    };

    if (dedup.size() <= 1) {
        if (dedup.isEmpty()) return {};
        qint64 single = 0;
        return parsePositiveInt(dedup.first(), single) ? QString::number(single) : dedup.first();
    }

    QStringList parts;
    int i = 0;
    while (i < dedup.size()) {
        qint64 startNum = 0;
        if (parsePositiveInt(dedup[i], startNum)) {
            int j = i;
            qint64 prev = startNum;
            while (j + 1 < dedup.size()) {
                qint64 nextNum = 0;
                if (parsePositiveInt(dedup[j + 1], nextNum) && nextNum == prev + 1) {
                    prev = nextNum;
                    ++j;
                } else {
                    break;
                }
            }
            if (j > i) {
                parts.append(QStringLiteral("%1-%2").arg(startNum).arg(prev));
            } else {
                parts.append(QString::number(startNum));
            }
            i = j + 1;
        } else {
            parts.append(dedup[i]);
            ++i;
        }
    }
    return parts.join(QStringLiteral(", "));
}

}  // namespace

ComicInfo buildSeriesComicInfo(const Series& series, int actualPageCount) {
    ComicInfo ci;
    ci.valid = true;

    const QString title = series.title.trimmed();
    ci.series = title;
    ci.title = title;

    QStringList authors;
    auto addUnique = [](QStringList& list, const QString& raw, bool caseInsensitive = true) {
        const QString t = raw.trimmed();
        if (t.isEmpty()) return;
        for (const QString& ex : list) {
            if (caseInsensitive ? (ex.compare(t, Qt::CaseInsensitive) == 0) : (ex == t)) {
                return;
            }
        }
        list.append(t);
    };

    if (!series.author.trimmed().isEmpty()) {
        addUnique(authors, series.author);
    }

    QStringList translators;
    QStringList languages;
    QStringList numbers;
    QStringList volumes;
    QStringList altSeries;
    QStringList urls;
    int selectedCount = 0;

    for (const Slot& sl : series.slotList) {
        if (sl.excluded || !sl.selected.has_value()) {
            continue;
        }
        ++selectedCount;
        const Item& it = *sl.selected;

        if (series.author.trimmed().isEmpty()) {
            addUnique(authors, it.author);
        }
        addUnique(translators, it.translator);

        const ComicInfo itemXml = it.comicInfo();

        QString lang = it.lang.trimmed().toLower();
        if (lang.isEmpty() && itemXml.valid) {
            lang = itemXml.languageIso.trimmed().toLower();
        }
        addUnique(languages, lang);

        const QString num = !it.number.trimmed().isEmpty() ? it.number.trimmed() : it.marker.trimmed();
        if (!num.isEmpty()) {
            numbers.append(num);
        }
        addUnique(volumes, it.volume);

        if (itemXml.valid) {
            for (const QString& u : itemXml.urls) {
                addUnique(urls, u, false);
            }
            const QString alt = itemXml.alternateSeries.trimmed();
            if (!alt.isEmpty() && alt.compare(title, Qt::CaseInsensitive) != 0) {
                addUnique(altSeries, alt);
            }
            // Respect B03 separation: gallery fandom goes into AlternateSeries, never overwrites Title/Series
            if (classifyXmlMetadata(itemXml) == XmlMetadataKind::Gallery &&
                !itemXml.series.isEmpty() && !isGenericXmlSeries(itemXml.series) &&
                itemXml.series.compare(title, Qt::CaseInsensitive) != 0) {
                addUnique(altSeries, itemXml.series);
            }
        }
    }

    ci.writer = authors.join(QStringLiteral(", "));
    ci.translator = translators.join(QStringLiteral(", "));
    ci.languageIso = languages.join(QStringLiteral(", "));
    ci.number = compactNumberSequence(numbers);
    ci.volume = compactNumberSequence(volumes);
    if (series.total > 0) {
        ci.count = QString::number(series.total);
    } else if (selectedCount > 0) {
        ci.count = QString::number(selectedCount);
    }
    ci.pageCount = QString::number(std::max(0, actualPageCount));
    ci.urls = urls;
    ci.alternateSeries = altSeries.join(QStringLiteral(", "));
    ci.notes = QStringLiteral("Exported by Manga Manager AI");
    return ci;
}

JsonObject makePlan(Series& series,
                    const QStringList& sources,
                    const QString& target,
                    const QString& name,
                    const PlanOptions& options) {
    if (!series.errors.isEmpty()) {
        throw mma::diag::AppError(series.errors.first().toStdString(), "ValueError");
    }
    if (name.isEmpty() || safeName(name) != name || name.startsWith(QStringLiteral(".mma-")) ||
        !isSupportedArchiveExt(options.archive)) {
        throw mma::diag::AppError("Недопустимое имя результата или формат архива", "ValueError");
    }
    if (options.archiveOnly && options.archive != QStringLiteral(".cbz")) {
        throw mma::diag::AppError("Режим «Только CBZ» требует формат архива .cbz", "ValueError");
    }
    if (!options.authorFolder.isEmpty() &&
        (safeName(options.authorFolder) != options.authorFolder ||
         options.authorFolder.startsWith(QStringLiteral(".mma-")))) {
        throw mma::diag::AppError("Недопустимое имя папки автора", "ValueError");
    }

    const ValidatedDirs validated = validateDirs(sources, target, options.appDir);
    if (validated.output.isEmpty()) {
        throw mma::diag::AppError("Выберите папку для сборников", "ValueError");
    }

    const QString root = validated.output;
    const QString dest = !options.authorFolder.isEmpty()
                             ? winJoinPath(winJoinPath(root, options.authorFolder), name)
                             : winJoinPath(root, name);

    const bool hasOld = series.active.has_value();
    const bool sameDestAsOld =
        hasOld && winPathsEqual(dest, series.active->value(QStringLiteral("dest")).toString());
    if (hasOld && !sameDestAsOld && !options.allowRename) {
        throw mma::diag::AppError(
            "Сначала уберите предыдущую сборку из реестра или верните её путь", "ValueError");
    }

    // Lazily hash any selected items scanned in fast (meta:) mode
    for (Slot& sl : series.slotList) {
        if (sl.selected.has_value() && !sl.excluded) {
            ensureItemHashes(*sl.selected, options.check);
        }
    }

    // Build exact Python-compatible inputs list
    JsonArray inputs;
    QString lastInputPath;
    for (const PlannedPage& pp : pageNames(series, options.minDigits)) {
        const Item& it = *pp.item;
        const Page& page = *pp.page;

        bool insideSomeRoot = false;
        for (const QString& r : validated.roots) {
            if (isRelativeTo(it.path, r)) {
                insideSomeRoot = true;
                break;
            }
        }
        if (!insideSomeRoot || isRelativeTo(root, it.path) || isRelativeTo(it.path, root)) {
            const QString msg = QStringLiteral("Недопустимое пересечение с исходником • %1").arg(it.path);
            throw mma::diag::AppError(msg.toStdString(), "ValueError");
        }

        if (inputs.empty() || lastInputPath != it.path) {
            JsonObject srcObj;
            srcObj.insert(QStringLiteral("path"), it.path);
            srcObj.insert(QStringLiteral("pages"), JsonArray{});
            JsonObject sourceXml = it.xml;
            sourceXml.remove(QStringLiteral("harvester_id"));
            sourceXml.remove(QStringLiteral("harvester_stamp"));
            sourceXml.remove(QStringLiteral("miko_original"));
            sourceXml.remove(QStringLiteral("miko_revision"));
            srcObj.insert(QStringLiteral("xml"), std::move(sourceXml));
            srcObj.insert(QStringLiteral("is_archive"), it.isArchive);
            inputs.emplace_back(std::move(srcObj));
            lastInputPath = it.path;
        }

        JsonObject curSrc = inputs.back().asObject();
        JsonArray pagesArr = curSrc.value(QStringLiteral("pages")).asArray();
        JsonArray pageTuple;
        pageTuple.emplace_back(page.name);
        pageTuple.emplace_back(page.size);
        pageTuple.emplace_back(page.digest);
        pageTuple.emplace_back(pp.outName);
        pagesArr.emplace_back(std::move(pageTuple));
        curSrc.insert(QStringLiteral("pages"), std::move(pagesArr));
        inputs.back() = JsonValue(std::move(curSrc));
    }

    const QString planId =
        options.fixedPlanId.isEmpty() ? QUuid::createUuid().toString(QUuid::Id128) : options.fixedPlanId;
    const QString baseId = sameDestAsOld ? series.active->value(QStringLiteral("id")).toString() : QString();

    JsonObject plan;
    plan.insert(QStringLiteral("id"), planId);
    plan.insert(QStringLiteral("series"), series.sid);
    plan.insert(QStringLiteral("title"), series.title);
    plan.insert(QStringLiteral("author"), series.author);
    plan.insert(QStringLiteral("base"), baseId);
    plan.insert(QStringLiteral("dest"), dest);
    plan.insert(QStringLiteral("target_root"), root);
    plan.insert(QStringLiteral("author_folder"), options.authorFolder);
    plan.insert(QStringLiteral("archive"), options.archive);
    if (options.archiveOnly) {
        plan.insert(QStringLiteral("archive_only"), true);
    }
    plan.insert(QStringLiteral("min_digits"), options.minDigits);
    plan.insert(QStringLiteral("roots"), toJsonArray(validated.roots));
    plan.insert(QStringLiteral("inputs"), std::move(inputs));
    plan.insert(QStringLiteral("size"), series.totalSize());
    plan.insert(QStringLiteral("total"), series.total);
    plan.insert(QStringLiteral("partial"), series.partial);
    plan.insert(QStringLiteral("coverage"), series.coverage);
    plan.insert(QStringLiteral("notes"), toJsonArray(series.notes));
    plan.insert(QStringLiteral("signature"), JsonValue(series.signature()));

    if (options.exportComicInfo) {
        const int actualPages = countPlanPages(plan);
        const ComicInfo ci = buildSeriesComicInfo(series, actualPages);
        const QByteArray xmlBytes = buildComicInfoXml(ci);
        const QString xmlHash = QString::fromLatin1(
            QCryptographicHash::hash(xmlBytes, QCryptographicHash::Sha256).toHex());
        plan.insert(QStringLiteral("export_comic_info"), true);
        plan.insert(QStringLiteral("comic_info_xml"), QString::fromUtf8(xmlBytes));
        plan.insert(QStringLiteral("comic_info_hash"), xmlHash);
        plan.insert(QStringLiteral("comic_info_size"), static_cast<qint64>(xmlBytes.size()));
    }

    checkDestination(plan, baseId.isEmpty() ? std::nullopt : series.active, options.freeSpace);
    return sealPlan(std::move(plan));
}

}  // namespace mma::core
