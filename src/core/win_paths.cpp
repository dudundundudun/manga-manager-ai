#include "core/win_paths.hpp"

#include "core/diagnostics.hpp"

#include <QDir>

#include <algorithm>
#include <string>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace mma::core {

namespace {

constexpr quint32 kAttrDir = 0x10;
constexpr quint32 kAttrReparsePoint = 0x400;

qint64 fileTimeToUnixNs(quint32 high, quint32 low) noexcept {
    const quint64 raw100ns = (static_cast<quint64>(high) << 32) | static_cast<quint64>(low);
    static constexpr quint64 kEpochDiff100ns = 116444736000000000ULL;
    return static_cast<qint64>(raw100ns - kEpochDiff100ns) * 100LL;
}

#ifdef Q_OS_WIN
QString winErrorMessage(DWORD code) {
    wchar_t* buf = nullptr;
    const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                        FORMAT_MESSAGE_IGNORE_INSERTS;
    const DWORD len = FormatMessageW(flags, nullptr, code, 0, reinterpret_cast<LPWSTR>(&buf), 0, nullptr);
    QString msg;
    if (len > 0 && buf != nullptr) {
        msg = QString::fromWCharArray(buf, static_cast<qsizetype>(len)).trimmed();
        LocalFree(buf);
    } else {
        msg = QStringLiteral("Win32 error %1").arg(static_cast<qulonglong>(code));
    }
    return msg;
}
#endif

QString drivePrefixOf(const QString& native) {
    if (native.size() >= 3 && native[0].isLetter() && native[1] == QLatin1Char(':') &&
        native[2] == QLatin1Char('\\')) {
        return native.left(3);
    }
    if (native.startsWith(QStringLiteral("\\\\"))) {
        const qsizetype slash1 = native.indexOf(QLatin1Char('\\'), 2);
        if (slash1 > 2) {
            const qsizetype slash2 = native.indexOf(QLatin1Char('\\'), slash1 + 1);
            if (slash2 > slash1 + 1) {
                return native.left(slash2);
            }
            return native;
        }
    }
    return {};
}

}  // namespace

bool WinFileStat::isDir() const noexcept {
    return (attributes & kAttrDir) != 0;
}

bool WinFileStat::isRegularFile() const noexcept {
    return !isDir() && !isLink();
}

bool WinFileStat::isLink() const noexcept {
    return (attributes & kAttrReparsePoint) != 0;
}

bool WinDirEntry::isDir() const noexcept {
    return (attributes & kAttrDir) != 0;
}

bool WinDirEntry::isRegularFile() const noexcept {
    return !isDir() && !isLink();
}

bool WinDirEntry::isLink() const noexcept {
    return (attributes & kAttrReparsePoint) != 0;
}

bool isAbsoluteWinPath(const QString& path) {
    if (path.size() >= 3 && path[0].isLetter() && path[1] == QLatin1Char(':') &&
        (path[2] == QLatin1Char('\\') || path[2] == QLatin1Char('/'))) {
        return true;
    }
    if (path.size() >= 2 &&
        ((path[0] == QLatin1Char('\\') && path[1] == QLatin1Char('\\')) ||
         (path[0] == QLatin1Char('/') && path[1] == QLatin1Char('/')))) {
        return true;
    }
    return false;
}

QString stripWinExtendedPrefix(const QString& path) {
    if (path.startsWith(QStringLiteral("\\\\?\\UNC\\"), Qt::CaseInsensitive)) {
        return QStringLiteral("\\\\") + path.mid(8);
    }
    if (path.startsWith(QStringLiteral("\\\\?\\"))) {
        return path.mid(4);
    }
    return path;
}

QString normalizeWinPath(const QString& path) {
    if (path.isEmpty()) {
        return {};
    }
    QString s = stripWinExtendedPrefix(path);
    s.replace(QLatin1Char('/'), QLatin1Char('\\'));

    const bool isUnc = s.startsWith(QStringLiteral("\\\\"));
    QString prefix;
    QString rest;

    if (isUnc) {
        const QString body = s.mid(2);
        const QStringList segs = body.split(QLatin1Char('\\'), Qt::SkipEmptyParts);
        if (segs.size() >= 2) {
            prefix = QStringLiteral("\\\\") + segs[0] + QLatin1Char('\\') + segs[1];
            QStringList tail;
            for (qsizetype i = 2; i < segs.size(); ++i) {
                if (segs[i] == QLatin1String(".")) {
                    continue;
                }
                if (segs[i] == QLatin1String("..")) {
                    if (!tail.isEmpty()) {
                        tail.removeLast();
                    }
                    continue;
                }
                tail.append(segs[i]);
            }
            return tail.isEmpty() ? prefix : (prefix + QLatin1Char('\\') + tail.join(QLatin1Char('\\')));
        }
        return s;
    }

    if (s.size() >= 2 && s[0].isLetter() && s[1] == QLatin1Char(':')) {
        prefix = QString(s[0].toUpper()) + QStringLiteral(":\\");
        rest = s.mid(2);
    } else {
        rest = s;
    }

    QStringList stack;
    for (const QString& seg : rest.split(QLatin1Char('\\'), Qt::SkipEmptyParts)) {
        if (seg == QLatin1String(".")) {
            continue;
        }
        if (seg == QLatin1String("..")) {
            if (!stack.isEmpty() && stack.last() != QLatin1String("..")) {
                stack.removeLast();
            } else if (prefix.isEmpty()) {
                stack.append(seg);
            }
            continue;
        }
        stack.append(seg);
    }

    if (!prefix.isEmpty()) {
        return stack.isEmpty() ? prefix : (prefix + stack.join(QLatin1Char('\\')));
    }
    return stack.join(QLatin1Char('\\'));
}

QString winPathKey(const QString& path) {
    return normalizeWinPath(path).toLower();
}

bool winPathsEqual(const QString& a, const QString& b) {
    return winPathKey(a) == winPathKey(b);
}

QStringList winPathParts(const QString& path) {
    const QString normPath = normalizeWinPath(path);
    if (normPath.isEmpty()) {
        return {};
    }
    QStringList parts;
    const QString prefix = drivePrefixOf(normPath);
    if (!prefix.isEmpty()) {
        parts.append(prefix);
        const QString tail = normPath.mid(prefix.size());
        for (const QString& seg : tail.split(QLatin1Char('\\'), Qt::SkipEmptyParts)) {
            parts.append(seg);
        }
        return parts;
    }
    return normPath.split(QLatin1Char('\\'), Qt::SkipEmptyParts);
}

bool isRelativeTo(const QString& child, const QString& parent) {
    const QStringList cp = winPathParts(child);
    const QStringList pp = winPathParts(parent);
    if (pp.isEmpty() || cp.size() < pp.size()) {
        return false;
    }
    for (qsizetype i = 0; i < pp.size(); ++i) {
        if (cp[i].compare(pp[i], Qt::CaseInsensitive) != 0) {
            return false;
        }
    }
    return true;
}

QStringList relativePathParts(const QString& path, const QString& root) {
    const QStringList cp = winPathParts(path);
    const QStringList rp = winPathParts(root);
    if (rp.isEmpty() || cp.size() < rp.size()) {
        return {};
    }
    for (qsizetype i = 0; i < rp.size(); ++i) {
        if (cp[i].compare(rp[i], Qt::CaseInsensitive) != 0) {
            return {};
        }
    }
    return cp.mid(rp.size());
}

QString winParentPath(const QString& path) {
    const QString normPath = normalizeWinPath(path);
    const QString prefix = drivePrefixOf(normPath);
    if (normPath.isEmpty() || (!prefix.isEmpty() && normPath.compare(prefix, Qt::CaseInsensitive) == 0)) {
        return {};
    }
    const qsizetype slash = normPath.lastIndexOf(QLatin1Char('\\'));
    if (slash < 0) {
        return {};
    }
    if (!prefix.isEmpty() && slash < prefix.size()) {
        return prefix;
    }
    return normPath.left(slash);
}

QString winFileName(const QString& path) {
    const QString normPath = normalizeWinPath(path);
    const QString prefix = drivePrefixOf(normPath);
    if (normPath.isEmpty() || (!prefix.isEmpty() && normPath.compare(prefix, Qt::CaseInsensitive) == 0)) {
        return {};
    }
    const qsizetype slash = normPath.lastIndexOf(QLatin1Char('\\'));
    return slash >= 0 ? normPath.mid(slash + 1) : normPath;
}

QString winJoinPath(const QString& dir, const QString& child) {
    if (dir.isEmpty()) {
        return child;
    }
    if (dir.endsWith(QLatin1Char('\\')) || dir.endsWith(QLatin1Char('/'))) {
        return dir + child;
    }
    return dir + QLatin1Char('\\') + child;
}

QString toWinLongPath(const QString& nativePath) {
    if (nativePath.startsWith(QStringLiteral("\\\\?\\"))) {
        return nativePath;
    }
    const QString normPath = normalizeWinPath(nativePath);
    if (normPath.size() < 240) {
        return normPath;
    }
    if (normPath.startsWith(QStringLiteral("\\\\"))) {
        return QStringLiteral("\\\\?\\UNC\\") + normPath.mid(2);
    }
    if (normPath.size() >= 3 && normPath[1] == QLatin1Char(':')) {
        return QStringLiteral("\\\\?\\") + normPath;
    }
    return normPath;
}

std::optional<WinFileStat> tryLstatWin(const QString& path, QString* errorOut) {
#ifdef Q_OS_WIN
    const QString widePath = toWinLongPath(path);
    const std::wstring w = widePath.toStdWString();

    HANDLE h = CreateFileW(
        w.c_str(),
        FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD err1 = GetLastError();
        if (err1 == ERROR_ACCESS_DENIED || err1 == ERROR_SHARING_VIOLATION) {
            h = CreateFileW(
                w.c_str(),
                0,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                nullptr,
                OPEN_EXISTING,
                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
                nullptr);
        }
        if (h == INVALID_HANDLE_VALUE) {
            if (errorOut) {
                *errorOut = winErrorMessage(GetLastError());
            }
            return std::nullopt;
        }
    }

    BY_HANDLE_FILE_INFORMATION info{};
    const BOOL ok = GetFileInformationByHandle(h, &info);
    const DWORD lastErr = ok ? ERROR_SUCCESS : GetLastError();

    // Match CPython 3.12+ on Windows: prefer full 64-bit VolumeSerialNumber from FileIdInfo
    // so st.dev matches Python os.lstat().st_dev identically for SQLite cache and builder file_id().
    FILE_ID_INFO idInfo{};
    const BOOL hasFileIdInfo =
        ok && GetFileInformationByHandleEx(h, FileIdInfo, &idInfo, sizeof(idInfo));
    CloseHandle(h);

    if (!ok) {
        if (errorOut) {
            *errorOut = winErrorMessage(lastErr);
        }
        return std::nullopt;
    }

    WinFileStat st;
    st.dev = hasFileIdInfo ? static_cast<quint64>(idInfo.VolumeSerialNumber)
                           : static_cast<quint64>(info.dwVolumeSerialNumber);
    st.ino = (static_cast<quint64>(info.nFileIndexHigh) << 32) | static_cast<quint64>(info.nFileIndexLow);
    st.size = (static_cast<qint64>(info.nFileSizeHigh) << 32) | static_cast<qint64>(info.nFileSizeLow);
    st.mtimeNs = fileTimeToUnixNs(info.ftLastWriteTime.dwHighDateTime, info.ftLastWriteTime.dwLowDateTime);
    st.attributes = static_cast<quint32>(info.dwFileAttributes);
    st.linkCount = static_cast<quint32>(info.nNumberOfLinks);
    return st;
#else
    if (errorOut) {
        *errorOut = QStringLiteral("Unsupported platform");
    }
    return std::nullopt;
#endif
}

WinFileStat lstatWin(const QString& path) {
    QString err;
    auto st = tryLstatWin(path, &err);
    if (!st) {
        throw mma::diag::AppError(err.toStdString(), "OSError");
    }
    return *st;
}

QString realDir(const QString& path) {
    if (!isAbsoluteWinPath(path)) {
        const QString msg = QStringLiteral("Нужен абсолютный путь к папке • %1").arg(path);
        throw mma::diag::AppError(msg.toStdString(), "ValueError");
    }

    const QString normPath = normalizeWinPath(path);
    const QStringList parts = winPathParts(normPath);
    if (parts.isEmpty()) {
        const QString msg = QStringLiteral("Нужен абсолютный путь к папке • %1").arg(path);
        throw mma::diag::AppError(msg.toStdString(), "ValueError");
    }

    // Check every ancestor from drive root down to target WITHOUT following links
    QString cur = parts.first();
    for (qsizetype i = 0; i < parts.size(); ++i) {
        if (i > 0) {
            cur = winJoinPath(cur, parts[i]);
        }
        const WinFileStat st = lstatWin(cur);  // throws OSError if missing/inaccessible
        if (st.isLink() || !st.isDir()) {
            const QString msg = QStringLiteral("Нужна обычная папка без ссылок • %1").arg(cur);
            throw mma::diag::AppError(msg.toStdString(), "ValueError");
        }
    }

#ifdef Q_OS_WIN
    const std::wstring w = toWinLongPath(normPath).toStdWString();
    HANDLE h = CreateFileW(
        w.c_str(),
        FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        throw mma::diag::AppError(winErrorMessage(GetLastError()).toStdString(), "OSError");
    }

    std::wstring buf(512, L'\0');
    DWORD n = GetFinalPathNameByHandleW(h, buf.data(), static_cast<DWORD>(buf.size()),
                                        FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (n >= buf.size()) {
        buf.resize(static_cast<std::size_t>(n) + 1);
        n = GetFinalPathNameByHandleW(h, buf.data(), static_cast<DWORD>(buf.size()),
                                      FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    }
    const DWORD lastErr = (n == 0) ? GetLastError() : ERROR_SUCCESS;
    CloseHandle(h);

    if (n == 0) {
        throw mma::diag::AppError(winErrorMessage(lastErr).toStdString(), "OSError");
    }

    const QString resolved = stripWinExtendedPrefix(QString::fromWCharArray(buf.c_str(), static_cast<qsizetype>(n)));
    return normalizeWinPath(resolved);
#else
    return normPath;
#endif
}

std::vector<WinDirEntry> enumerateDirectory(const QString& dirPath) {
    std::vector<WinDirEntry> out;
#ifdef Q_OS_WIN
    const QString normDir = normalizeWinPath(dirPath);
    const QString pattern = toWinLongPath(winJoinPath(normDir, QStringLiteral("*")));
    const std::wstring wPattern = pattern.toStdWString();

    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(
        wPattern.c_str(),
        FindExInfoBasic,
        &fd,
        FindExSearchNameMatch,
        nullptr,
        FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND) {
            return out;
        }
        throw mma::diag::AppError(winErrorMessage(err).toStdString(), "OSError");
    }

    do {
        const QString name = QString::fromWCharArray(fd.cFileName);
        if (name == QLatin1String(".") || name == QLatin1String("..")) {
            continue;
        }
        WinDirEntry e;
        e.name = name;
        e.fullPath = winJoinPath(normDir, name);
        e.attributes = static_cast<quint32>(fd.dwFileAttributes);
        e.size = (static_cast<qint64>(fd.nFileSizeHigh) << 32) | static_cast<qint64>(fd.nFileSizeLow);
        e.mtimeNs = fileTimeToUnixNs(fd.ftLastWriteTime.dwHighDateTime, fd.ftLastWriteTime.dwLowDateTime);
        out.push_back(std::move(e));
    } while (FindNextFileW(h, &fd));

    const DWORD err = GetLastError();
    FindClose(h);
    if (err != ERROR_NO_MORE_FILES) {
        throw mma::diag::AppError(winErrorMessage(err).toStdString(), "OSError");
    }
#endif
    return out;
}

}  // namespace mma::core
