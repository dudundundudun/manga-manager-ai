#include "core/duplicate_cleanup.hpp"

#include "core/diagnostics.hpp"
#include "core/parser.hpp"
#include "core/scanner.hpp"
#include "core/win_paths.hpp"
#include "core/zip_reader.hpp"

#include <QFile>
#include <QMap>
#include <QSet>

#include <algorithm>
#include <set>
#include <tuple>

namespace mma::core {

namespace {

constexpr quint64 kMaxVerifiedFileBytes = 256ULL * 1024 * 1024;

QString posixBase(const QString& member) {
    QString s = member;
    while (s.endsWith(QLatin1Char('/'))) {
        s.chop(1);
    }
    const qsizetype slash = s.lastIndexOf(QLatin1Char('/'));
    return slash >= 0 ? s.mid(slash + 1) : s;
}

QByteArray readDiskFileAll(const QString& path) {
    QFile f(toWinLongPath(normalizeWinPath(path)));
    if (!f.open(QIODevice::ReadOnly)) {
        throw mma::diag::AppError(f.errorString().toStdString(), "OSError");
    }
    return f.readAll();
}

struct LiveCopySnapshot {
    QString path;
    bool isArchive = false;
    quint64 rootDev = 0;
    quint64 rootIno = 0;
    qint64 totalBytes = 0;
    bool hasNestedSubdirs = false;
    bool hasLinks = false;

    std::vector<QString> pageNames;
    std::vector<qint64> pageSizes;
    std::set<std::tuple<quint64, quint64>> physicalIds;

    bool hasXml = false;
    QByteArray xmlBytes;
    QMap<QString, QByteArray> attachments;  ///< lowercase name -> raw bytes
};

LiveCopySnapshot inspectLiveOnDisk(const QString& validatedPath, const std::function<void()>& check) {
    LiveCopySnapshot snap;
    snap.path = validatedPath;
    const WinFileStat st = lstatWin(validatedPath);
    if (st.isLink()) {
        snap.hasLinks = true;
        return snap;
    }
    snap.rootDev = st.dev;
    snap.rootIno = st.ino;

    if (st.isRegularFile()) {
        if (!isArchiveFile(winFileName(validatedPath))) {
            throw mma::diag::AppError("Неподдерживаемый архив. Ожидается ZIP/CBZ, RAR/CBR или 7z/CB7", "ValueError");
        }
        snap.isArchive = true;
        snap.totalBytes = st.size;
        if (st.ino != 0) {
            snap.physicalIds.insert({st.dev, st.ino});
        }

        ZipReader zr(validatedPath);
        std::vector<QString> pageMembers;
        for (const ZipEntryInfo& e : zr.entries()) {
            if (check) check();
            if (e.isDirectory() || !safeZipMember(e.name)) {
                continue;
            }
            const QString base = posixBase(e.name);
            if (isPageFile(base)) {
                pageMembers.push_back(e.name);
            } else if (casefold(base) == QLatin1String("comicinfo.xml") && !snap.hasXml) {
                snap.hasXml = true;
                snap.xmlBytes = zr.readEntryBytes(e.name, static_cast<quint64>(kXmlLimitBytes) + 1ULL, check);
            } else {
                const QString attKey = casefold(e.name);
                snap.attachments.insert(attKey, zr.readEntryBytes(e.name, kMaxVerifiedFileBytes, check));
            }
        }
        std::stable_sort(pageMembers.begin(), pageMembers.end(),
                         [](const QString& a, const QString& b) { return pageSortLess(a, b); });
        snap.pageNames = std::move(pageMembers);
        snap.pageSizes.reserve(snap.pageNames.size());
        for (const QString& m : snap.pageNames) {
            const ZipEntryInfo* ei = zr.findEntry(m);
            snap.pageSizes.push_back(ei != nullptr ? static_cast<qint64>(ei->uncompressedSize) : -1);
        }
        return snap;
    }

    if (!st.isDir()) {
        throw mma::diag::AppError("Неизвестный тип объекта на диске", "ValueError");
    }

    snap.isArchive = false;
    std::vector<WinDirEntry> pageEntries;
    for (const WinDirEntry& entry : enumerateDirectory(validatedPath)) {
        if (check) check();
        if (entry.isLink()) {
            snap.hasLinks = true;
            return snap;
        }
        if (entry.isDir()) {
            snap.hasNestedSubdirs = true;
            continue;
        }
        if (!entry.isRegularFile()) {
            continue;
        }
        const WinFileStat fst = lstatWin(entry.fullPath);
        if (fst.isLink()) {
            snap.hasLinks = true;
            return snap;
        }
        snap.totalBytes += fst.size;
        if (fst.ino != 0) {
            snap.physicalIds.insert({fst.dev, fst.ino});
        }
        if (isPageFile(entry.name)) {
            pageEntries.push_back(entry);
        } else if (casefold(entry.name) == QLatin1String("comicinfo.xml")) {
            snap.hasXml = true;
            snap.xmlBytes = readDiskFileAll(entry.fullPath);
        } else {
            snap.attachments.insert(casefold(entry.name), readDiskFileAll(entry.fullPath));
        }
    }

    std::stable_sort(pageEntries.begin(), pageEntries.end(),
                     [](const WinDirEntry& a, const WinDirEntry& b) { return pageSortLess(a.name, b.name); });
    snap.pageNames.reserve(pageEntries.size());
    snap.pageSizes.reserve(pageEntries.size());
    for (const WinDirEntry& pe : pageEntries) {
        snap.pageNames.push_back(pe.name);
        snap.pageSizes.push_back(pe.size);
    }
    return snap;
}

bool compareAllPageBytesExact(const LiveCopySnapshot& keeper,
                              const LiveCopySnapshot& target,
                              const std::function<void()>& check) {
    if (keeper.pageNames.size() != target.pageNames.size() || keeper.pageNames.empty()) {
        return false;
    }
    if (keeper.pageSizes != target.pageSizes) {
        return false;
    }

    std::unique_ptr<ZipReader> keeperZip =
        keeper.isArchive ? std::make_unique<ZipReader>(keeper.path) : nullptr;
    std::unique_ptr<ZipReader> targetZip =
        target.isArchive ? std::make_unique<ZipReader>(target.path) : nullptr;

    for (std::size_t i = 0; i < keeper.pageNames.size(); ++i) {
        if (check) check();
        const QByteArray kb =
            keeper.isArchive
                ? keeperZip->readEntryBytes(keeper.pageNames[i], kMaxVerifiedFileBytes, check)
                : readDiskFileAll(winJoinPath(keeper.path, keeper.pageNames[i]));
        const QByteArray tb =
            target.isArchive
                ? targetZip->readEntryBytes(target.pageNames[i], kMaxVerifiedFileBytes, check)
                : readDiskFileAll(winJoinPath(target.path, target.pageNames[i]));
        if (kb != tb) {
            return false;
        }
    }
    return true;
}

}  // namespace

std::optional<DuplicateCleanupRequest> buildCleanupRequestFromGroup(const ExactCopyGroup& group) {
    if (group.entries.size() < 2 || group.keeperIndex < 0 ||
        static_cast<std::size_t>(group.keeperIndex) >= group.entries.size()) {
        return std::nullopt;
    }
    DuplicateCleanupRequest req;
    const ExactCopyEntry& keeper = group.entries[static_cast<std::size_t>(group.keeperIndex)];
    req.keeperUid = keeper.uid;
    req.keeperPath = keeper.path;
    for (std::size_t i = 0; i < group.entries.size(); ++i) {
        if (static_cast<int>(i) == group.keeperIndex) {
            continue;
        }
        const ExactCopyEntry& e = group.entries[i];
        req.targetUids.append(e.uid);
        req.targetPaths.append(e.path);
    }
    if (req.targetPaths.isEmpty()) {
        return std::nullopt;
    }
    return req;
}

DuplicateCleanupVerification verifyDuplicateCleanupBeforeTrash(
    const DuplicateCleanupRequest& request,
    const QStringList& allowedRoots,
    const std::function<void()>& check) {
    DuplicateCleanupVerification result;

    if (request.keeperPath.trimmed().isEmpty()) {
        result.blockedReasons.append(QStringLiteral("Не указан сохраняемый экземпляр (последняя копия защищена)."));
        return result;
    }
    if (request.targetPaths.isEmpty()) {
        result.blockedReasons.append(QStringLiteral("Не выбраны копии для перемещения в Корзину."));
        return result;
    }

    QString validatedKeeper;
    try {
        validatedKeeper = validateManagedPath(request.keeperPath, allowedRoots);
    } catch (const std::exception& exc) {
        result.blockedReasons.append(
            QStringLiteral("Сохраняемый экземпляр недоступен — удаление отменено: %1")
                .arg(QString::fromUtf8(exc.what())));
        return result;
    }
    result.keeperPath = validatedKeeper;

    LiveCopySnapshot keeperSnap;
    try {
        keeperSnap = inspectLiveOnDisk(validatedKeeper, check);
    } catch (const std::exception& exc) {
        result.blockedReasons.append(
            QStringLiteral("Не удалось прочитать сохраняемый экземпляр: %1")
                .arg(QString::fromUtf8(exc.what())));
        return result;
    }

    if (keeperSnap.hasLinks) {
        result.blockedReasons.append(
            QStringLiteral("Сохраняемый экземпляр содержит символические ссылки/junction — удаление заблокировано."));
        return result;
    }
    if (keeperSnap.pageNames.empty()) {
        result.blockedReasons.append(
            QStringLiteral("В сохраняемом экземпляре нет читаемых страниц — удаление заблокировано."));
        return result;
    }

    const QString keeperKey = winPathKey(validatedKeeper);
    QSet<QString> seenTargetKeys;

    for (qsizetype i = 0; i < request.targetPaths.size(); ++i) {
        if (check) check();
        const QString rawTarget = request.targetPaths[i];
        const QString uid = (i < request.targetUids.size()) ? request.targetUids[i] : QString();

        QString validatedTarget;
        try {
            validatedTarget = validateManagedPath(rawTarget, allowedRoots);
        } catch (const std::exception& exc) {
            result.blockedReasons.append(
                QStringLiteral("%1 • %2").arg(rawTarget, QString::fromUtf8(exc.what())));
            continue;
        }

        const QString targetKey = winPathKey(validatedTarget);
        if (targetKey == keeperKey) {
            result.blockedReasons.append(
                QStringLiteral("%1 • Нельзя удалить сохраняемый (последний) экземпляр.").arg(validatedTarget));
            continue;
        }
        if (seenTargetKeys.contains(targetKey)) {
            continue;
        }
        seenTargetKeys.insert(targetKey);

        LiveCopySnapshot targetSnap;
        try {
            targetSnap = inspectLiveOnDisk(validatedTarget, check);
        } catch (const std::exception& exc) {
            result.blockedReasons.append(
                QStringLiteral("%1 • Ошибка чтения перед удалением: %2")
                    .arg(validatedTarget, QString::fromUtf8(exc.what())));
            continue;
        }

        if (targetSnap.hasLinks) {
            result.blockedReasons.append(
                QStringLiteral("%1 • Защищено: обнаружена символическая ссылка или точка соединения.")
                    .arg(validatedTarget));
            continue;
        }

        // Physical NTFS hardlink / same-object guard against keeper
        bool sharesPhysicalObject =
            (keeperSnap.rootIno != 0 && targetSnap.rootIno != 0 &&
             keeperSnap.rootDev == targetSnap.rootDev && keeperSnap.rootIno == targetSnap.rootIno);
        if (!sharesPhysicalObject) {
            for (const auto& pid : targetSnap.physicalIds) {
                if (keeperSnap.physicalIds.contains(pid)) {
                    sharesPhysicalObject = true;
                    break;
                }
            }
        }
        if (sharesPhysicalObject) {
            result.blockedReasons.append(
                QStringLiteral("%1 • Защищено: жёсткая ссылка на сохраняемый экземпляр.")
                    .arg(validatedTarget));
            continue;
        }

        // Protect nested folders / extra attachments / differing ComicInfo.xml
        if (targetSnap.hasNestedSubdirs) {
            result.blockedReasons.append(
                QStringLiteral("%1 • Защищено: содержит вложенные папки или дополнительные вложения.")
                    .arg(validatedTarget));
            continue;
        }
        if (targetSnap.attachments != keeperSnap.attachments) {
            result.blockedReasons.append(
                QStringLiteral("%1 • Защищено: отличаются дополнительные вложения или файлы.")
                    .arg(validatedTarget));
            continue;
        }
        if (targetSnap.hasXml != keeperSnap.hasXml || targetSnap.xmlBytes != keeperSnap.xmlBytes) {
            result.blockedReasons.append(
                QStringLiteral("%1 • Защищено: отличается ComicInfo.xml от сохраняемой копии.")
                    .arg(validatedTarget));
            continue;
        }

        // Protect different editions: exact page count, exact sizes, AND exact byte-for-byte comparison!
        bool exactBytes = false;
        try {
            exactBytes = compareAllPageBytesExact(keeperSnap, targetSnap, check);
        } catch (const std::exception& exc) {
            result.blockedReasons.append(
                QStringLiteral("%1 • Ошибка побайтовой проверки: %2")
                    .arg(validatedTarget, QString::fromUtf8(exc.what())));
            continue;
        }
        if (!exactBytes) {
            result.blockedReasons.append(
                QStringLiteral("%1 • Защищено: разное издание (состав или байты страниц отличаются).")
                    .arg(validatedTarget));
            continue;
        }

        result.verifiedTargetPaths.append(validatedTarget);
        if (!uid.isEmpty()) {
            result.verifiedTargetUids.append(uid);
        }
        result.verifiedReclaimableBytes += targetSnap.totalBytes;
    }

    result.ok = !result.verifiedTargetPaths.isEmpty();
    return result;
}

DuplicateCleanupOutcome executeDuplicateCleanupToTrash(
    Store& store,
    const DuplicateCleanupRequest& request,
    const QStringList& allowedRoots,
    const RecycleBackend& recycleBackend,
    const std::function<void()>& check) {
    // Live byte-by-byte verification immediately before touching the Recycle Bin
    const DuplicateCleanupVerification ver =
        verifyDuplicateCleanupBeforeTrash(request, allowedRoots, check);

    DuplicateCleanupOutcome out;
    out.keeperPath = ver.keeperPath;
    out.blockedReasons = ver.blockedReasons;

    if (!ver.ok || ver.verifiedTargetPaths.isEmpty()) {
        const QString reason = ver.blockedReasons.isEmpty()
                                   ? QStringLiteral("Нет подтверждённых точных копий для очистки.")
                                   : ver.blockedReasons.join(QLatin1Char('\n'));
        throw mma::diag::AppError(reason.toStdString(), "FileOpError");
    }

    // Move strictly to Windows Recycle Bin (never permanent deletion!)
    out.trashedPaths = moveToTrash(ver.verifiedTargetPaths, allowedRoots, recycleBackend);
    out.trashedUids = ver.verifiedTargetUids;
    out.freedBytes = ver.verifiedReclaimableBytes;
    out.executed = !out.trashedPaths.isEmpty();

    if (!out.trashedUids.isEmpty()) {
        store.removeItems(out.trashedUids);
    }

    mma::diag::info(QStringLiteral("Очистка подтверждённых копий завершена | keeper=%1 trashed=%2 bytes=%3")
                        .arg(mma::diag::reference(out.keeperPath))
                        .arg(out.trashedPaths.size())
                        .arg(out.freedBytes));
    return out;
}

}  // namespace mma::core
