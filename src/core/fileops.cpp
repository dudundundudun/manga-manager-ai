#include "core/fileops.hpp"

#include "core/diagnostics.hpp"
#include "core/metadata.hpp"
#include "core/parser.hpp"
#include "core/scanner.hpp"
#include "core/win_paths.hpp"

#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#endif

namespace mma::core {

namespace {

const QSet<QString>& windowsReservedNames() {
    static const QSet<QString> set = {
        QStringLiteral("con"),  QStringLiteral("prn"),  QStringLiteral("aux"),  QStringLiteral("nul"),
        QStringLiteral("com1"), QStringLiteral("com2"), QStringLiteral("com3"), QStringLiteral("com4"),
        QStringLiteral("com5"), QStringLiteral("com6"), QStringLiteral("com7"), QStringLiteral("com8"),
        QStringLiteral("com9"), QStringLiteral("lpt1"), QStringLiteral("lpt2"), QStringLiteral("lpt3"),
        QStringLiteral("lpt4"), QStringLiteral("lpt5"), QStringLiteral("lpt6"), QStringLiteral("lpt7"),
        QStringLiteral("lpt8"), QStringLiteral("lpt9"),
    };
    return set;
}

QStringList resolveAllowedRoots(const QStringList& allowedRoots) {
    QStringList out;
    for (const QString& raw : allowedRoots) {
        if (raw.trimmed().isEmpty()) {
            continue;
        }
        try {
            out.append(realDir(raw));
        } catch (const std::exception&) {
            const QString norm = normalizeWinPath(raw);
            if (!norm.isEmpty()) {
                out.append(norm);
            }
        }
    }
    return out;
}

#ifdef Q_OS_WIN
QString winErrFileOp(DWORD code) {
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

void nativeWindowsRecycle(const QStringList& validatedPaths) {
    std::wstring joined;
    for (const QString& p : validatedPaths) {
        joined += normalizeWinPath(p).toStdWString();
        joined.push_back(L'\0');
    }
    joined.push_back(L'\0');

    SHFILEOPSTRUCTW op{};
    op.hwnd = nullptr;
    op.wFunc = FO_DELETE;
    op.pFrom = joined.c_str();
    op.pTo = nullptr;
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
    op.fAnyOperationsAborted = FALSE;

    const int rc = SHFileOperationW(&op);
    if (rc != 0 || op.fAnyOperationsAborted) {
        const QString msg =
            QStringLiteral("Не удалось переместить в Корзину Windows (возможно, файл открыт в другой программе).") +
            (rc != 0 ? QStringLiteral(" Код: %1").arg(rc) : QString());
        throw mma::diag::AppError(msg.toStdString(), "FileOpError");
    }
}
#endif

}  // namespace

QString validateManagedPath(const QString& pathRaw, const QStringList& allowedRoots) {
    if (pathRaw.trimmed().isEmpty()) {
        throw mma::diag::AppError("Не указан путь к папке или файлу.", "FileOpError");
    }
    const QString norm = normalizeWinPath(pathRaw);
    const auto stOpt = tryLstatWin(norm);
    if (!stOpt.has_value()) {
        const QString msg = QStringLiteral("Папка или файл уже не существует на диске:\n%1").arg(norm);
        throw mma::diag::AppError(msg.toStdString(), "FileOpError");
    }
    if (stOpt->isLink()) {
        throw mma::diag::AppError("Операция запрещена для символических ссылок и точек соединения.", "FileOpError");
    }

    QString resolved;
    try {
        if (stOpt->isDir()) {
            resolved = realDir(norm);
        } else {
            const QString parent = winParentPath(norm);
            if (parent.isEmpty()) {
                throw mma::diag::AppError("Нельзя выполнять это действие с корневым диском.", "FileOpError");
            }
            resolved = winJoinPath(realDir(parent), winFileName(norm));
        }
    } catch (const mma::diag::AppError& exc) {
        if (exc.typeTag() == "FileOpError") {
            throw;
        }
        const QString msg = QStringLiteral("Не удалось прочитать путь: %1").arg(norm);
        throw mma::diag::AppError(msg.toStdString(), "FileOpError", exc.what());
    }

    if (winParentPath(resolved).isEmpty()) {
        throw mma::diag::AppError("Нельзя выполнять это действие с корневым диском.", "FileOpError");
    }

    const QStringList roots = resolveAllowedRoots(allowedRoots);
    if (roots.isEmpty()) {
        throw mma::diag::AppError("Не заданы рабочие папки библиотеки.", "FileOpError");
    }
    for (const QString& r : roots) {
        if (winPathsEqual(resolved, r)) {
            throw mma::diag::AppError("Нельзя удалить или переименовать саму корневую папку библиотеки.", "FileOpError");
        }
        if (isRelativeTo(resolved, r)) {
            return resolved;
        }
    }
    throw mma::diag::AppError(
        "Операция разрешена только для папок внутри вашей библиотеки или каталога.", "FileOpError");
}

QString validateNewFilename(const QString& newName) {
    const QString clean = newName.trimmed();
    if (clean.isEmpty() || clean == QLatin1String(".") || clean == QLatin1String("..")) {
        throw mma::diag::AppError("Введите новое имя папки или файла.", "FileOpError");
    }
    static const QRegularExpression reBad(QStringLiteral(R"([<>:"/\\|?*\x00-\x1f])"));
    if (reBad.match(clean).hasMatch()) {
        throw mma::diag::AppError(R"(Имя не может содержать символы: \ / : * ? " < > |)", "FileOpError");
    }
    if (clean.endsWith(QLatin1Char('.')) || clean.endsWith(QLatin1Char(' '))) {
        throw mma::diag::AppError("Имя в Windows не может заканчиваться точкой или пробелом.", "FileOpError");
    }
    const qsizetype dot = clean.lastIndexOf(QLatin1Char('.'));
    const QString stem = casefold((dot > 0) ? clean.left(dot) : clean);
    if (windowsReservedNames().contains(stem)) {
        throw mma::diag::AppError("Это имя зарезервировано системой Windows — выберите другое.", "FileOpError");
    }
    return clean;
}

QStringList moveToTrash(const QStringList& paths,
                        const QStringList& allowedRoots,
                        const RecycleBackend& backend) {
    if (paths.isEmpty()) {
        return {};
    }
    QStringList validated;
    QSet<QString> seen;
    for (const QString& p : paths) {
        const QString vp = validateManagedPath(p, allowedRoots);
        const QString k = winPathKey(vp);
        if (!seen.contains(k)) {
            seen.insert(k);
            validated.append(vp);
        }
    }

    if (backend) {
        backend(validated);
    } else {
#ifdef Q_OS_WIN
        nativeWindowsRecycle(validated);
#else
        throw mma::diag::AppError("Удаление в Корзину поддерживается в этой сборке только на Windows.", "FileOpError");
#endif
    }

    for (const QString& vp : validated) {
        mma::diag::info(QStringLiteral("Перемещено в Корзину | path=%1").arg(mma::diag::reference(vp)));
    }
    return validated;
}

QString renamePathOnDisk(const QString& path,
                         const QString& newName,
                         const QStringList& allowedRoots,
                         bool keepExt) {
    const QString src = validateManagedPath(path, allowedRoots);
    const WinFileStat st = lstatWin(src);
    QString clean = validateNewFilename(newName);

    if (keepExt && st.isRegularFile()) {
        const QString srcName = winFileName(src);
        const qsizetype dot = srcName.lastIndexOf(QLatin1Char('.'));
        if (dot > 0 && dot < srcName.size() - 1) {
            const QString ext = srcName.mid(dot);
            if (!clean.endsWith(ext, Qt::CaseInsensitive)) {
                clean += ext;
            }
        }
    }

    const QString srcName = winFileName(src);
    const QString dst = winJoinPath(winParentPath(src), clean);
    if (dst == src && clean == srcName) {
        return src;
    }

    // Block genuine collisions while allowing case-only rename on NTFS
    if (tryLstatWin(dst).has_value() && casefold(clean) != casefold(srcName)) {
        const QString msg =
            QStringLiteral("Папка или файл с именем «%1» уже существует в этом месте.").arg(clean);
        throw mma::diag::AppError(msg.toStdString(), "FileOpError");
    }

#ifdef Q_OS_WIN
    const std::wstring wSrc = toWinLongPath(src).toStdWString();
    const std::wstring wDst = toWinLongPath(dst).toStdWString();
    if (!MoveFileExW(wSrc.c_str(), wDst.c_str(), 0)) {
        const DWORD err = GetLastError();
        const QString msg =
            QStringLiteral("Не удалось переименовать (возможно, файл открыт в другой программе):\n%1")
                .arg(winErrFileOp(err));
        throw mma::diag::AppError(msg.toStdString(), "FileOpError");
    }
#else
    throw mma::diag::AppError("Unsupported platform", "FileOpError");
#endif

    mma::diag::info(QStringLiteral("Переименовано на диске | old=%1 new=%2")
                        .arg(mma::diag::reference(src), mma::diag::reference(dst)));
    return dst;
}

Item renameItemInStore(Store& store,
                       const Item& item,
                       const QString& newName,
                       const QStringList& allowedRoots) {
    const QString newPath = renamePathOnDisk(item.path, newName, allowedRoots, /*keepExt=*/item.isArchive);

    // Re-describe with B02 parser + B03 gallery/series separation (never lets gallery fandom Series overwrite Title!)
    XmlReadResult xmlRes;
    xmlRes.info = item.comicInfo();
    const QStringList relParts = relativePathParts(newPath, item.root);
    const bool nested = relParts.size() >= 2;

    Item updated = describeItem(
        item.root, newPath, item.pages, xmlRes, nested, /*mixed=*/false, item.isArchive);
    updated.uid = item.uid;
    updated.digest = item.digest;
    updated.offline = false;

    // Preserve any existing manual user edit in decisions["edit"] (B03 manual priority)
    const auto decs = store.decisions();
    const auto editIt = decs.constFind({QStringLiteral("edit"), item.uid});
    if (editIt != decs.constEnd() && editIt.value().isObject()) {
        JsonObject editObj = editIt.value().asObject();
        if (editObj.value(QStringLiteral("digest")).toString() != updated.digest) {
            editObj.insert(QStringLiteral("digest"), updated.digest);
            store.decide(QStringLiteral("edit"), item.uid, JsonValue(editObj), newPath);
        }
    }

    store.updateItemSnapshot(updated);
    return updated;
}

bool revealInExplorer(const QString& path, const ExplorerBackend& backend) {
    const QString norm = normalizeWinPath(path);
    if (norm.isEmpty() || !tryLstatWin(norm).has_value()) {
        return false;
    }
    if (backend) {
        return backend(norm);
    }
#ifdef Q_OS_WIN
    return QProcess::startDetached(QStringLiteral("explorer.exe"),
                                   {QStringLiteral("/select,") + norm});
#else
    return false;
#endif
}

}  // namespace mma::core
