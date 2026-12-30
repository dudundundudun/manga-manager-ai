#include "core/miko_copy.hpp"

#include "core/builder.hpp"
#include "core/diagnostics.hpp"
#include "core/scanner.hpp"
#include "core/zip_reader.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QSet>
#include <QTemporaryDir>
#include <memory>

namespace mma::core {
namespace {
using Check = std::function<void()>;
constexpr quint64 maxPage = 256ULL << 20;
constexpr quint64 maxChapter = 4ULL << 30;
constexpr qsizetype maxMap = 16 << 20;

void ensure(bool ok, const QString& why) {
    if (!ok) throw diag::AppError(why.toStdString());
}
const auto changed = QStringLiteral("Глава или рабочая копия изменилась. Сверьте файлы и обновите библиотеку. Работа сохранена.");

QString editionName(const Item& item) { return identifier({"miko-v1", item.uid}); }

bool supported(const QString& extension) {
    return extension == "png" || extension == "jpg" || extension == "jpeg" || extension == "bmp" || extension == "webp";
}

// Never extract a member using the archive's own path. The source list is
// checked against the live filesystem, including pages added since the scan.
MikoCopy process(const Item& item, const QString& parent, bool create, const Check& check) {
    ensure(!item.uid.isEmpty() && !item.offline && !item.pages.empty() && item.pages.size() <= 9999,
           QStringLiteral("Для Miko нужна доступная глава от 1 до 9999 страниц"));
    const auto folder = winJoinPath(parent, "pages");
    const auto manifest = winJoinPath(parent, "map.json");
    realDir(parent);
    if (create) ensure(QDir().mkdir(folder), QStringLiteral("Не удалось создать папку страниц"));
    realDir(folder);
    MikoCopy copy{item.uid, item.path, folder, {}, {}};
    std::unique_ptr<ArchiveReader> archive;
    QSet<QString> sourceNames;
    quint64 budget = maxChapter;
    auto count = [&](quint64 bytes) {
        ensure(bytes <= maxPage && bytes <= budget, QStringLiteral("Превышен лимит размера страницы или главы Miko"));
        budget -= bytes;
    };
    if (item.isArchive) {
        realDir(winParentPath(item.path));
        const auto st = lstatWin(item.path);
        ensure(st.isRegularFile() && !st.isLink(), changed);
        archive = std::make_unique<ArchiveReader>(item.path, check);
        QSet<QString> unique;
        ensure(archive->entries().size() <= 20000, QStringLiteral("Слишком много записей в архиве"));
        for (const auto& entry : archive->entries()) {
            if (check) check();
            const auto name = entry.isDirectory() ? entry.name.chopped(1) : entry.name;
            const auto key = name.toCaseFolded();
            ensure(safeZipMember(name) && !name.contains(':') && !name.contains(QChar::Null)
                   && !entry.isEncrypted() && !unique.contains(key), QStringLiteral("Недопустимый путь или повтор в архиве"));
            unique.insert(key);
            count(entry.uncompressedSize);
            if (!entry.isDirectory() && isPageFile(name)) sourceNames.insert(name);
        }
    } else {
        realDir(item.path);
        for (const auto& entry : enumerateDirectory(item.path)) {
            if (!isPageFile(entry.name) || entry.isDir()) continue;
            ensure(!entry.isLink() && entry.isRegularFile(), changed);
            count(quint64(entry.size));
            sourceNames.insert(entry.name);
        }
    }
    ensure(sourceNames.size() == qsizetype(item.pages.size()), changed);
    QSet<QString> actual;
    if (!create) {
        for (const auto& entry : enumerateDirectory(folder)) {
            ensure(!entry.isLink() && entry.isRegularFile(), changed);
            actual.insert(entry.name);
        }
    }
    JsonArray mapping;
    for (const auto& page : item.pages) {
        if (check) check();
        ensure(sourceNames.remove(page.name) && page.size > 0 && quint64(page.size) <= maxPage, changed);
        const auto ext = page.name.section('.', -1).toLower();
        ensure(supported(ext), QStringLiteral("Miko не поддерживает формат страницы %1").arg(page.name));
        const auto flat = QStringLiteral("%1.%2").arg(mapping.size() + 1, 4, 10, QLatin1Char('0')).arg(ext);
        const auto dest = winJoinPath(folder, flat);
        copy.filenames.append(flat);
        const auto src = archive ? item.path : winJoinPath(item.path, page.name);
        const auto before = lstatWin(src);
        ensure(before.isRegularFile() && !before.isLink() && before.mtimeNs == page.mtime &&
               before.dev == page.dev && before.ino == page.ino &&
               (archive ? archive->findEntry(page.name)->uncompressedSize == quint64(page.size) : before.size == page.size), changed);
        QFile output(dest);
        if (create) ensure(output.open(QIODevice::WriteOnly | QIODevice::NewOnly), QStringLiteral("Ошибка создания страницы"));
        QCryptographicHash hasher(QCryptographicHash::Sha256);
        qint64 copied = 0;
        auto sink = [&](QByteArrayView chunk) {
            if (check) check();
            copied += chunk.size();
            ensure(copied <= page.size, changed);
            hasher.addData(chunk);
            if (create) ensure(output.write(chunk.data(), chunk.size()) == chunk.size(), QStringLiteral("Ошибка записи страницы"));
        };
        if (archive) {
            archive->extractEntry(page.name, sink, check, quint64(page.size));
        } else {
            QFile source(src);
            ensure(source.open(QIODevice::ReadOnly), changed);
            while (!source.atEnd()) {
                const auto part = source.read(1 << 20);
                ensure(!part.isEmpty(), changed);
                sink(part);
            }
        }
        const auto after = lstatWin(src);
        const auto hash = QString::fromLatin1(hasher.result().toHex());
        ensure(after.mtimeNs == before.mtimeNs && after.ino == before.ino && after.size == before.size &&
               copied == page.size && (page.digest.isEmpty() || hash == page.digest), changed);
        if (create) {
            ensure(output.flush(), QStringLiteral("Ошибка записи страницы"));
            output.close();
            checkImageFile(dest, flat);
        } else {
            const auto st = lstatWin(dest);
            ensure(actual.remove(flat) && st.isRegularFile() && !st.isLink() && st.linkCount == 1 &&
                   st.size == copied && hashFile(dest, check) == hash, changed);
        }
        mapping.emplace_back(JsonObject{{"original", page.name}, {"name", flat}, {"sha256", hash},
                                        {"mtime_ns", page.mtime}, {"size", copied}});
    }
    ensure(actual.isEmpty(), changed);
    copy.revision = identifier({item.uid, item.path, mapping});
    const auto bytes = dumpJsonUtf8(JsonObject{{"version", 1}, {"uid", item.uid}, {"source", item.path},
                                              {"revision", copy.revision}, {"pages", std::move(mapping)}});
    ensure(bytes.size() <= maxMap, QStringLiteral("Слишком большая карта страниц"));
    QFile map(manifest);
    if (create) {
        ensure(map.open(QIODevice::NewOnly | QIODevice::WriteOnly) && map.write(bytes) == bytes.size() && map.flush(),
               QStringLiteral("Не удалось записать карту страниц"));
    } else {
        const auto st = lstatWin(manifest);
        ensure(st.isRegularFile() && !st.isLink() && st.linkCount == 1 && st.size == bytes.size() &&
               map.open(QIODevice::ReadOnly) && map.read(maxMap + 1) == bytes, changed);
    }
    return copy;
}
}  // namespace

MikoCopy prepareMikoCopy(const Item& item, const QString& workspace, const QStringList& libraryRoots, const Check& check) {
    const auto root = realDir(workspace);
    for (const auto& source : libraryRoots + QStringList{item.root, item.path}) {
        ensure(source.isEmpty() || (!isRelativeTo(root, source) && !isRelativeTo(source, root)),
               QStringLiteral("Выберите отдельную рабочую папку Miko вне библиотеки"));
    }
    const auto parent = winJoinPath(root, editionName(item));
    if (tryLstatWin(parent)) return process(item, parent, false, check);
    QTemporaryDir stage(QDir(root).filePath(".miko-XXXXXX"));
    ensure(stage.isValid(), QStringLiteral("Не удалось начать подготовку главы"));
    const auto staging = realDir(stage.path());
    auto copy = process(item, staging, true, check);
    if (check) check();
    moveObject(staging, parent, fileId(staging));
    stage.setAutoRemove(false);
    copy.folder = winJoinPath(parent, "pages");
    return copy;
}

void verifyMikoCopy(const Item& item, const MikoCopy& copy, const Check& check) {
    const auto parent = winParentPath(copy.folder);
    ensure(item.uid == copy.uid && winPathsEqual(item.path, copy.source) &&
           winFileName(parent) == editionName(item) && winFileName(copy.folder) == "pages", changed);
    const auto current = process(item, parent, false, check);
    ensure(current.revision == copy.revision && current.filenames == copy.filenames, changed);
}
}  // namespace mma::core
