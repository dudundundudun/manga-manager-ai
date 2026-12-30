#include "core/harvester.hpp"
#include "core/harvester_events.hpp"
#include "core/diagnostics.hpp"
#include "core/scanner.hpp"
#include "core/zip_reader.hpp"

#include <QRegularExpression>
#include <QSet>
#include <QUrl>
#include <algorithm>

namespace mma::core {
namespace {
using Check = std::function<void()>;
constexpr quint64 maxFile = 256ULL << 20;
constexpr quint64 maxTotal = 4ULL << 30;

void requireDownload(bool ok, const QString& message) {
    if (!ok) throw diag::AppError(message.toStdString());
}

QString snapshot(const QString& path, bool archive) {
    const auto stat = lstatWin(path);
    requireDownload(!stat.isLink() && (archive ? stat.isRegularFile() : stat.isDir()),
                    QStringLiteral("Объект изменился или является ссылкой"));
    JsonArray stamp{stat.dev, stat.ino, stat.size, stat.mtimeNs};
    if (!archive) {
        QMap<QString, JsonArray> files;
        for (const auto& f : enumerateDirectory(path)) {
            if (!f.isDir()) files.insert(f.name, {f.name, f.size, f.mtimeNs, quint64(f.attributes)});
        }
        for (const auto& file : files) stamp.push_back(file);
    }
    return identifier(stamp);
}

QString partialReason(const QString& name) {
    static const QRegularExpression re(
        QStringLiteral("(?:^|[ ._-])(?:partial|part[ ._-]*\\d+|p\\d+[-–]\\d+|vol(?:ume)?[ ._-]*\\d+)(?=$|[ ._-])"),
        QRegularExpression::CaseInsensitiveOption);
    const auto marker = re.match(name).captured().trimmed();
    if (marker.isEmpty()) return {};
    if (marker.contains("partial", Qt::CaseInsensitive)) return QStringLiteral("Неполная загрузка");
    if (marker.contains("part", Qt::CaseInsensitive)) return QStringLiteral("Отдельная часть");
    if (marker.contains("vol", Qt::CaseInsensitive)) return QStringLiteral("Отдельный том");
    return QStringLiteral("Диапазон страниц");
}

// Keep the extension inside the existing per-edition metadata. The Python
// dataclass has a closed set of top-level fields and no chapter-id field.
void identifyPublication(Item& item) {
    const auto xml = item.comicInfo();
    static const QRegularExpression notes(
        QStringLiteral("\\b(gid|mangadex|md):\\s*(?:md:)?([a-z0-9-]+)\\b"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression legacyDir(QStringLiteral("^([1-9]\\d{4,9})_(.+)$"));
    static const QRegularExpression gallery(QStringLiteral("^/g/([1-9]\\d*)(?:/|$)"));
    static const QRegularExpression chapter(QStringLiteral("^/chapter/([a-zA-Z0-9-]+)(?:/|$)"));
    QSet<QString> ids;
    auto remember = [&](bool md, const QString& id) {
        if (id.isEmpty()) return;
        static const QRegularExpression digits(QStringLiteral("^[1-9]\\d{0,18}$"));
        requireDownload(md || digits.match(id).hasMatch(), QStringLiteral("Неверный номер галереи"));
        ids.insert((md ? "md:" : "gid:") + id.toLower());
    };
    auto matches = notes.globalMatch(xml.notes);
    while (matches.hasNext()) {
        const auto match = matches.next();
        remember(match.captured(1).toLower() != "gid", match.captured(2));
    }
    for (const QString& web : xml.urls) {
        const QUrl url(web);
        const auto host = url.host().toLower();
        if (host == "mangadex.org" || host == "www.mangadex.org")
            remember(true, chapter.match(url.path()).captured(1));
        if (host == "e-hentai.org" || host == "exhentai.org")
            remember(false, gallery.match(url.path()).captured(1));
    }
    if (!xml.valid && !item.isArchive) {
        const auto old = legacyDir.match(winFileName(item.path));
        if (old.hasMatch()) {
            item.title = old.captured(2);
            item.parsed.gid = old.captured(1);
        }
    }
    remember(false, item.parsed.gid);
    requireDownload(ids.size() <= 1, QStringLiteral("Разные ID публикации в описании и имени"));
    const auto id = ids.isEmpty() ? QString() : *ids.cbegin();
    if (id.startsWith("gid:")) item.parsed.gid = id.mid(4);
    item.xml.insert(QStringLiteral("harvester_id"), id);
    if (classifyXmlMetadata(xml) == XmlMetadataKind::Gallery && !xml.title.isEmpty())
        item.title = xml.title;
    if (item.translator.isEmpty())
        item.translator = extractTranslatorFromScanInfo(xml.scanInformation, XmlMetadataKind::SeriesChapter);
}

Item inspectDownload(const QString& root, const QString& path, bool archive, const Check& check,
                     const DownloadEvent& signal) {
    for (const auto& part : relativePathParts(path, root) + QStringList{winFileName(path)}) {
        const auto reason = partialReason(part);
        requireDownload(reason.isEmpty(), reason);
    }
    realDir(archive ? winParentPath(path) : path);
    std::vector<Page> pages;
    XmlReadResult xml;
    bool complete = archive || signal.pages > 0;
    int expected = signal.pages;
    quint64 remaining = maxTotal;
    auto countBytes = [&](quint64 bytes) {
        requireDownload(bytes <= maxFile && bytes <= remaining, QStringLiteral("Превышен лимит размера главы"));
        remaining -= bytes;
    };
    if (archive) {
        const auto st = lstatWin(path);
        ZipReader zip(path);
        QSet<QString> names;
        requireDownload(zip.entries().size() <= 20000, QStringLiteral("Слишком много файлов"));
        for (const auto& entry : zip.entries()) {
            if (check) check();
            const auto name = entry.isDirectory() ? entry.name.chopped(1) : entry.name;
            const auto key = name.toCaseFolded();
            requireDownload(safeZipMember(name) && !name.contains(':') && !name.contains(QChar::Null)
                            && !names.contains(key) && !entry.isEncrypted(), QStringLiteral("Недопустимая запись ZIP"));
            names.insert(key);
            countBytes(entry.uncompressedSize);
            if (entry.isDirectory()) {
                requireDownload(!entry.uncompressedSize, QStringLiteral("Повреждённый каталог ZIP"));
            } else if (isPageFile(name)) {
                requireDownload(entry.uncompressedSize > 0, QStringLiteral("Пустая страница"));
                pages.push_back({name, qint64(entry.uncompressedSize), st.mtimeNs, st.dev, st.ino,
                                 zip.hashEntrySha256(name, check)});
            } else if (key.section('/', -1) == "comicinfo.xml") {
                requireDownload(!xml.info.valid, QStringLiteral("Несколько ComicInfo.xml"));
                xml = readXmlBytes(zip.readEntryBytes(name, kXmlLimitBytes, check), path);
                requireDownload(xml.info.valid, QStringLiteral("Ошибка ComicInfo.xml"));
            } else {
                zip.extractEntry(name, [](QByteArrayView) {}, check, maxFile);
            }
        }
    } else {
        for (const auto& file : enumerateDirectory(path)) {
            if (check) check();
            const QString key = file.name.toCaseFolded();
            requireDownload(!file.isLink() && !key.endsWith(".part") && !key.endsWith(".tmp")
                            && !key.endsWith(".crdownload"), QStringLiteral("Ссылка или незаконченная запись"));
            if (!file.isRegularFile()) continue;
            if (isPageFile(file.name)) {
                const auto st = lstatWin(file.fullPath);
                countBytes(quint64(st.size));
                requireDownload(st.size > 0 && !st.isLink(), QStringLiteral("Пустая страница или ссылка"));
                pages.push_back({file.name, st.size, st.mtimeNs, st.dev, st.ino, hashFile(file.fullPath, check)});
            } else if (key == "comicinfo.xml") {
                xml = readXmlFile(file.fullPath);
                requireDownload(xml.info.valid, QStringLiteral("Ошибка ComicInfo.xml"));
            } else if (key == ".complete") {
                QFile marker(file.fullPath);
                requireDownload(file.size <= 16 && marker.open(QIODevice::ReadOnly), QStringLiteral("Ошибка отметки готовности"));
                const auto value = marker.read(17).trimmed();
                if (!value.isEmpty()) {
                    expected = value.toInt();
                    requireDownload(expected > 0, QStringLiteral("Ошибка числа страниц"));
                }
                complete = true;
            }
        }
    }
    requireDownload(complete && !pages.empty(), QStringLiteral("Нет подтверждения завершения или страниц"));
    const auto xmlCount = xml.info.pageCount;
    if (!xmlCount.isEmpty())
        requireDownload(xmlCount.toInt() == int(pages.size()), QStringLiteral("Число страниц расходится с ComicInfo.xml"));
    if (expected)
        requireDownload(expected == int(pages.size()), QStringLiteral("Не все ожидаемые страницы получены"));
    static const QRegularExpression legacy(QStringLiteral("^\\[[1-9]\\d{4,9}\\]\\s*\\S"));
    requireDownload(expected || !xmlCount.isEmpty() || (archive && !xml.info.valid && legacy.match(winFileName(path)).hasMatch()),
                    QStringLiteral("Неизвестно ожидаемое число страниц"));
    std::stable_sort(pages.begin(), pages.end(), [](const Page& a, const Page& b) {
        return pageSortLess(a.name, b.name);
    });
    auto item = describeItem(root, path, std::move(pages), xml, false, false, archive);
    identifyPublication(item);
    if (signal.pages) {
        const auto id = item.xml.value(u"harvester_id").toString();
        requireDownload((id.isEmpty() || id == signal.publication) && int(item.pages.size()) == signal.pages,
                        QStringLiteral("Сигнал не соответствует ID или числу страниц"));
        item.xml.insert("harvester_id", signal.publication);
    }
    return item;
}

}  // namespace

DownloadReport pollDownloads(DownloadMonitor& state, Store& store, const QStringList& roots, const Check& check) {
    DownloadReport result;
    DownloadMonitor next;
    const auto inbox = DownloadInbox::read(store, roots, result, check);
    QSet<QString> available;
    QMap<QString, Item> known;
    if (!roots.isEmpty()) {
        auto query = store.exec(QStringLiteral("SELECT snapshot FROM copies WHERE json_type(snapshot,'$.xml.harvester_id') IS NOT NULL"));
        while (query.next()) {
            if (check) check();
            auto item = itemFromJsonBytes(query.value(0).toByteArray());
            if (item) known.insert(winPathKey(item->path), *item);
        }
    }
    auto inspect = [&](const QString& root, const QString& path, bool archive) {
        const auto key = winPathKey(path);
        if (next.snapshots.contains(key)) return;
        try {
            auto& current = next.snapshots[key];
            current.signature = snapshot(path, archive);
            const auto previous = state.snapshots.value(key);
            if (previous.signature != current.signature) {
                result.pending = true;
                return;
            }
            const auto old = known.constFind(key);
            auto event = inbox.completed.value(key);
            const bool hasEvent = event.pages > 0;
            if (hasEvent) {
                const auto saved = store.getOr("harvester.v1." + event.id, JsonObject{}).asObject();
                requireDownload(saved.empty() || saved.value(u"signature").toString() == current.signature,
                                QStringLiteral("Для изменённой загрузки нужен новый сигнал"));
            } else if (old != known.cend() && old->xml.value(u"harvester_stamp").toString() == current.signature) {
                event.pages = int(old->pages.size());
                event.publication = old->xml.value(u"harvester_id").toString();
            }
            QString id = old == known.cend() ? QString() : old->xml.value(u"harvester_id").toString();
            if (!previous.verified || old == known.cend() || old->offline ||
                (hasEvent && (event.publication != id || int(old->pages.size()) != event.pages ||
                              !old->xml.contains(u"harvester_stamp")))) {
                auto item = inspectDownload(root, path, archive, check, event);
                if (event.pages) item.xml.insert("harvester_stamp", current.signature);
                id = item.xml.value(u"harvester_id").toString();
                requireDownload(current.signature == snapshot(path, archive), QStringLiteral("Файлы изменились во время проверки"));
                if (old != known.cend()) item.uid = old->uid;
                if (check) check();
                if (old == known.cend() || itemToJson(item) != itemToJson(*old)) {
                    store.updateItemSnapshot(item);
                    result.changed = true;
                }
            }
            current.verified = true;
            result.ready.append(path);
            if (!id.isEmpty()) available.insert(id);
            if (hasEvent) inbox.reply(store, event, true, current.signature);
        } catch (const diag::AppError& e) {
            result.review.append(path + " — " + QString::fromUtf8(e.what()));
        }
    };
    QSet<QString> visited;
    for (const auto& root : roots) {
        std::function<void(const QString&, int)> walk = [&](const QString& path, int depth) {
            if (check) check();
            const auto key = winPathKey(path);
            if (visited.contains(key)) return;
            visited.insert(key);
            try {
                const auto dir = realDir(path);
                bool candidate = false;
                for (const auto& f : enumerateDirectory(dir)) {
                    if (check) check();
                    if (f.isLink()) continue;
                    if (f.isDir()) {
                        if (depth < kMaxScanDepth) walk(f.fullPath, depth + 1);
                    } else if (isArchiveFile(f.name)) {
                        inspect(root, f.fullPath, true);
                    } else if (isPageFile(f.name) || f.name.compare("ComicInfo.xml", Qt::CaseInsensitive) == 0) {
                        candidate = true;
                    }
                }
                if (candidate) inspect(root, dir, false);
            } catch (const diag::AppError& e) {
                result.review.append(path + " — " + QString::fromUtf8(e.what()));
            }
        };
        walk(root, 0);
    }
    for (auto& item : known) {
        const auto key = winPathKey(item.path);
        if (item.offline || next.snapshots.value(key).verified ||
            (next.snapshots.contains(key) && !state.snapshots.contains(key))) continue;
        if (std::any_of(roots.cbegin(), roots.cend(), [&](const QString& root) {
                return isRelativeTo(item.path, root);
            })) {
            if (check) check();
            item.offline = true;
            store.updateItemSnapshot(item);
            result.changed = true;
        }
    }
    if (!result.pending) {
        for (const auto& event : inbox.queries) {
            if (check) check();
            try {
                inbox.reply(store, event, available.contains(event.publication));
            } catch (const diag::AppError& e) {
                result.review.append(event.id + " — " + QString::fromUtf8(e.what()));
            }
        }
    }
    state = std::move(next);
    return result;
}

}  // namespace mma::core
