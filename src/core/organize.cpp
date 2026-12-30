#include "core/organize.hpp"

#include "core/diagnostics.hpp"
#include "core/parser.hpp"
#include "core/planner.hpp"
#include "core/scanner.hpp"
#include "core/win_paths.hpp"
#include "core/zip_reader.hpp"

#include <QCryptographicHash>
#include <QSet>
#include <QUuid>

#include <map>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace mma::core {

namespace {

bool pathExistsLocal(const QString& path) {
    return tryLstatWin(path).has_value();
}

#ifdef Q_OS_WIN
QString winErrOrg(DWORD code) {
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

FileIdentity createDirTracked(const QString& dirPath, std::vector<CreatedEntry>& created) {
    const QString norm = normalizeWinPath(dirPath);
    const std::wstring wide = toWinLongPath(norm).toStdWString();
    if (!CreateDirectoryW(wide.c_str(), nullptr)) {
        const DWORD err = GetLastError();
        throw mma::diag::AppError(winErrOrg(err).toStdString(), "OSError");
    }
    const FileIdentity owner = fileId(norm);
    created.push_back(CreatedEntry{norm, owner, true});
    return owner;
}

void copyArchivePageToStage(ZipReader& reader,
                            const QString& memberName,
                            const QString& targetPath,
                            const QString& expectedDigest,
                            const QString& label,
                            const CancelCheck& check,
                            std::vector<CreatedEntry>& created) {
    const QString normTarget = normalizeWinPath(targetPath);
    const std::wstring wide = toWinLongPath(normTarget).toStdWString();
    HANDLE h = CreateFileW(
        wide.c_str(),
        GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_DELETE,
        nullptr,
        CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        throw mma::diag::AppError(winErrOrg(GetLastError()).toStdString(), "OSError");
    }

    QCryptographicHash actual(QCryptographicHash::Sha256);
    try {
        created.push_back(CreatedEntry{normTarget, fileId(normTarget), false});
        reader.extractEntry(
            memberName,
            [&](QByteArrayView chunk) {
                if (check) check();
                actual.addData(chunk);
                qsizetype off = 0;
                while (off < chunk.size()) {
                    const DWORD n = static_cast<DWORD>(std::min<qsizetype>(chunk.size() - off, 16 * 1024 * 1024));
                    DWORD written = 0;
                    if (!WriteFile(h, chunk.data() + off, n, &written, nullptr) || written == 0) {
                        throw mma::diag::AppError(winErrOrg(GetLastError()).toStdString(), "OSError");
                    }
                    off += static_cast<qsizetype>(written);
                }
            },
            check);
        CloseHandle(h);
        h = INVALID_HANDLE_VALUE;
    } catch (...) {
        if (h != INVALID_HANDLE_VALUE) {
            CloseHandle(h);
        }
        throw;
    }

    const QString streamHex = QString::fromLatin1(actual.result().toHex());
    if (streamHex != expectedDigest || hashFile(normTarget, check) != expectedDigest) {
        const QString msg = QStringLiteral("Не удалось подтвердить копию • %1").arg(label);
        throw mma::diag::AppError(msg.toStdString(), "ValueError");
    }
}
#endif

}  // namespace

QString OrganizeEntry::relativePath() const {
    const QString trimmedOwner = owner.trimmed();
    if (trimmedOwner.isEmpty()) {
        throw mma::diag::AppError("Укажите имя папки", "ValueError");
    }

    QString edition = winFileName(item.path);
    if (item.isArchive) {
        const qsizetype dot = edition.lastIndexOf(QLatin1Char('.'));
        if (dot > 0) {
            edition = edition.left(dot);
        }
    }
    if (casefold(edition) == casefold(item.title)) {
        edition = (!item.number.isEmpty() || !item.marker.isEmpty())
                      ? chapterLabel(item)
                      : QStringLiteral("Без номера");
    }

    const QStringList parts = {trimmedOwner, item.title, edition};
    QStringList safeParts;
    safeParts.reserve(3);
    for (const QString& part : parts) {
        const QString cf = casefold(part);
        if (part == QLatin1String(".") || part == QLatin1String("..") ||
            cf.startsWith(QStringLiteral(".mma-"))) {
            throw mma::diag::AppError("Недопустимое имя папки", "ValueError");
        }
        const QString s = safeName(part);
        if (s.isEmpty() || s == QLatin1String(".") || s == QLatin1String("..") ||
            casefold(s).startsWith(QStringLiteral(".mma-"))) {
            throw mma::diag::AppError("Недопустимое имя папки", "ValueError");
        }
        safeParts.append(s);
    }

    return winJoinPath(winJoinPath(safeParts[0], safeParts[1]), safeParts[2]);
}

JsonObject OrganizeEntry::sourcePlan() const {
    JsonObject src;
    src.insert(QStringLiteral("path"), item.path);
    src.insert(QStringLiteral("xml"), item.xml);
    src.insert(QStringLiteral("is_archive"), item.isArchive);
    JsonArray pagesArr;
    for (const Page& p : item.pages) {
        JsonArray row;
        row.emplace_back(p.name);
        row.emplace_back(p.size);
        row.emplace_back(p.digest);
        row.emplace_back(p.name);
        pagesArr.emplace_back(std::move(row));
    }
    src.insert(QStringLiteral("pages"), std::move(pagesArr));

    JsonObject wrapper;
    JsonArray inputs;
    inputs.emplace_back(std::move(src));
    wrapper.insert(QStringLiteral("inputs"), std::move(inputs));
    return wrapper;
}

QString organizeBlockedReason(const Item& item) {
    if (item.offline) {
        return QStringLiteral("Источник недоступен");
    }
    if (!item.conflicts.isEmpty()) {
        return QStringLiteral("Сначала исправьте данные");
    }
    if (item.pages.empty()) {
        return QStringLiteral("Нет страниц или пустой файл");
    }
    for (const Page& p : item.pages) {
        if (p.size <= 0) {
            return QStringLiteral("Нет страниц или пустой файл");
        }
    }
    return {};
}

void validateOrganizeParent(const QString& parentRaw) {
    const QString parent = normalizeWinPath(parentRaw);
    try {
        if (!winPathsEqual(realDir(parent), parent)) {
            const QString msg = QStringLiteral("Путь назначения изменился • %1").arg(parent);
            throw mma::diag::AppError(msg.toStdString(), "ValueError");
        }
    } catch (const mma::diag::AppError&) {
        const QString msg = QStringLiteral("Путь назначения изменился • %1").arg(parent);
        throw mma::diag::AppError(msg.toStdString(), "ValueError");
    }
    for (const WinDirEntry& entry : enumerateDirectory(parent)) {
        if (isPageFile(entry.name)) {
            const QString msg =
                QStringLiteral("Нельзя вкладывать папки в готовый сборник • %1").arg(parent);
            throw mma::diag::AppError(msg.toStdString(), "ValueError");
        }
    }
}

OrganizeResult organizeEditions(const std::vector<OrganizeEntry>& entries,
                                const QStringList& sources,
                                const QString& target,
                                const QString& appDir,
                                const OrganizeOptions& options) {
    const ValidatedDirs validated = validateDirs(sources, target, appDir);
    const QString root = validated.output;
    if (root.isEmpty()) {
        throw mma::diag::AppError("Для раскладки выберите папку вне источников", "ValueError");
    }
    for (const QString& r : validated.roots) {
        if (isRelativeTo(root, r) || isRelativeTo(r, root)) {
            throw mma::diag::AppError("Для раскладки выберите папку вне источников", "ValueError");
        }
    }

    struct PlannedTarget {
        QString dest;
        QString rel;
        OrganizeEntry entry;
    };
    std::vector<PlannedTarget> planned;
    planned.reserve(entries.size());
    QSet<QString> seenUids;
    QSet<QString> seenDestKeys;

    for (const OrganizeEntry& rawEntry : entries) {
        if (options.check) {
            options.check();
        }
        const QString reason = organizeBlockedReason(rawEntry.item);
        if (!reason.isEmpty()) {
            throw mma::diag::AppError(reason.toStdString(), "ValueError");
        }
        bool insideRoot = false;
        for (const QString& r : validated.roots) {
            if (isRelativeTo(rawEntry.item.path, r)) {
                insideRoot = true;
                break;
            }
        }
        if (!insideRoot || seenUids.contains(rawEntry.item.uid)) {
            throw mma::diag::AppError("Повторный или неизвестный источник", "ValueError");
        }
        seenUids.insert(rawEntry.item.uid);

        OrganizeEntry entry = rawEntry;
        ensureItemHashes(entry.item, options.check);
        const QString rel = entry.relativePath();
        const QString dest = winJoinPath(root, rel);
        const QString destKey = winPathKey(dest);
        if (!isRelativeTo(dest, root) || seenDestKeys.contains(destKey)) {
            const QString msg = QStringLiteral("Совпали два пути • %1").arg(dest);
            throw mma::diag::AppError(msg.toStdString(), "ValueError");
        }
        seenDestKeys.insert(destKey);
        planned.push_back(PlannedTarget{dest, rel, std::move(entry)});
    }

    mma::diag::info(QStringLiteral("Раскладка по папкам | editions=%1").arg(planned.size()));
    OrganizeResult result;

    const int total = static_cast<int>(planned.size());
    for (int index = 0; index < total; ++index) {
        const PlannedTarget& targetItem = planned[static_cast<std::size_t>(index)];
        if (options.check) {
            options.check();
        }
        if (options.progress) {
            options.progress(index, total, QStringLiteral("Раскладка по папкам"));
        }

        const QString dest = targetItem.dest;
        const QString parentSeries = winParentPath(dest);
        const QString parentOwner = winParentPath(parentSeries);

        std::vector<CreatedEntry> created;
        try {
            for (const QString& parent : {parentOwner, parentSeries}) {
                if (pathExistsLocal(parent)) {
                    validateOrganizeParent(parent);
                }
            }
            if (pathExistsLocal(dest)) {
                result.skipped.append(QStringLiteral("Папка уже существует • %1").arg(targetItem.rel));
                continue;
            }

            const qint64 freeBytes =
                options.freeSpace ? options.freeSpace(root) : freeDiskSpaceBytes(root);
            if (freeBytes < targetItem.entry.item.totalSize()) {
                throw mma::diag::AppError("Недостаточно места", "ValueError");
            }

            const JsonObject sourcePlan = targetItem.entry.sourcePlan();
            checkSources(sourcePlan, {}, options.check, /*decode=*/true);

            (void)realDir(root);
            const QString stage =
                winJoinPath(root, QStringLiteral(".mma-") + QUuid::createUuid().toString(QUuid::Id128));
            const FileIdentity stageOwner = createDirTracked(stage, created);

            if (targetItem.entry.item.isArchive) {
                ZipReader zr(targetItem.entry.item.path);
                int pgIdx = 0;
                for (const Page& page : targetItem.entry.item.pages) {
                    if (options.check) options.check();
                    ++pgIdx;
                    mma::diag::debug(
                        QStringLiteral("Раскладка | edition=%1 page=%2").arg(index + 1).arg(pgIdx));
                    const QString outFileName = safeName(winFileName(page.name));
                    copyArchivePageToStage(
                        zr, page.name, winJoinPath(stage, outFileName), page.digest,
                        QStringLiteral("%1 / %2").arg(targetItem.entry.item.path, page.name),
                        options.check, created);
                }
            } else {
                int pgIdx = 0;
                for (const Page& page : targetItem.entry.item.pages) {
                    if (options.check) options.check();
                    ++pgIdx;
                    mma::diag::debug(
                        QStringLiteral("Раскладка | edition=%1 page=%2").arg(index + 1).arg(pgIdx));
                    const QString srcFile = winJoinPath(targetItem.entry.item.path, page.name);
                    copyChecked(srcFile, winJoinPath(stage, page.name), page.digest, options.check, created);
                }
            }

            checkSources(sourcePlan, {}, options.check, /*decode=*/false);
            if (options.check) {
                options.check();
            }

            for (const QString& parent : {parentOwner, parentSeries}) {
                if (!pathExistsLocal(parent)) {
                    (void)createDirTracked(parent, created);
                }
                validateOrganizeParent(parent);
            }

            moveObject(stage, dest, stageOwner);
            created.clear();
            result.copied.append(targetItem.rel);
            mma::diag::info(QStringLiteral("Папка опубликована | edition=%1 dir=%2")
                                .arg(index + 1)
                                .arg(mma::diag::reference(dest)));
        } catch (const mma::diag::CancelledError&) {
            discardTemporary(created);
            throw;
        } catch (const std::exception& exc) {
            mma::diag::fault(QStringLiteral("Пропуск издания при раскладке"), exc, true);
            result.skipped.append(
                QStringLiteral("%1 • %2").arg(targetItem.rel, QString::fromUtf8(exc.what())));
            discardTemporary(created);
        }
    }

    mma::diag::info(QStringLiteral("Раскладка завершена | copied=%1 skipped=%2")
                        .arg(result.copied.size())
                        .arg(result.skipped.size()));
    return result;
}

}  // namespace mma::core
