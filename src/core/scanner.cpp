#include "core/scanner.hpp"

#include "core/diagnostics.hpp"
#include "core/metadata.hpp"
#include "core/parser.hpp"
#include "core/zip_reader.hpp"

#include <QCryptographicHash>
#include <QFile>
#include <QHash>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QUuid>

#include <algorithm>
#include <map>
#include <set>
#include <tuple>

namespace mma::core {

namespace {

constexpr qint64 kHashChunkBytes = 1024 * 1024;

const QSet<QString>& imageExtensions() {
    static const QSet<QString> exts = {
        QStringLiteral(".jpg"),
        QStringLiteral(".jpeg"),
        QStringLiteral(".png"),
        QStringLiteral(".webp"),
        QStringLiteral(".bmp"),
        QStringLiteral(".gif"),
    };
    return exts;
}

const QSet<QString>& archiveExtensions() {
    static const QSet<QString> exts = {
        QStringLiteral(".zip"),
        QStringLiteral(".cbz"),
        QStringLiteral(".rar"),
        QStringLiteral(".cbr"),
        QStringLiteral(".7z"),
        QStringLiteral(".cb7"),
    };
    return exts;
}

const QSet<QString>& videoExtensions() {
    static const QSet<QString> exts = {
        QStringLiteral(".mp4"),
        QStringLiteral(".mkv"),
        QStringLiteral(".webm"),
        QStringLiteral(".avi"),
        QStringLiteral(".mov"),
        QStringLiteral(".wmv"),
        QStringLiteral(".m4v"),
        QStringLiteral(".flv"),
        QStringLiteral(".ts"),
    };
    return exts;
}

const QSet<QString>& specialFolderKeys() {
    static const QSet<QString> set = {
        QStringLiteral("covers"),
        QStringLiteral("cover"),
        QStringLiteral("extras"),
        QStringLiteral("scans"),
        QStringLiteral("обложки"),
        QStringLiteral("обложка"),
        QStringLiteral("сканы"),
    };
    return set;
}

const QSet<QString>& genericContainerKeys() {
    static const QSet<QString> set = {
        QStringLiteral("18+"),
        QStringLiteral("adult"),
        QStringLiteral("hentai"),
        QStringLiteral("doujinshi"),
        QStringLiteral("doujin"),
        QStringLiteral("manga"),
        QStringLiteral("mangas"),
        QStringLiteral("манга"),
        QStringLiteral("хентай"),
        QStringLiteral("додзинси"),
        QStringLiteral("загрузки"),
        QStringLiteral("downloads"),
        QStringLiteral("unsorted"),
        QStringLiteral("new"),
        QStringLiteral("новое"),
        QStringLiteral("разное"),
        QStringLiteral("raw"),
        QStringLiteral("translated"),
        QStringLiteral("переводы"),
    };
    return set;
}

QString fileSuffixLower(const QString& name) {
    const qsizetype dot = name.lastIndexOf(QLatin1Char('.'));
    if (dot <= 0 || dot >= name.size() - 1) {
        return {};
    }
    return name.mid(dot).toLower();
}

bool hasTempDownloadSuffix(const QString& name) {
    static const QRegularExpression reTmp(
        QStringLiteral(R"(\.(?:tmp|partial|part|crdownload)\.)"),
        QRegularExpression::CaseInsensitiveOption);
    return reTmp.match(name).hasMatch();
}

QString newUidHex() {
    return QUuid::createUuid().toString(QUuid::Id128);
}

QString posixBaseName(const QString& path) {
    QString s = path;
    s.replace(QLatin1Char('\\'), QLatin1Char('/'));
    const qsizetype slash = s.lastIndexOf(QLatin1Char('/'));
    return slash >= 0 ? s.mid(slash + 1) : s;
}

Page pageFromWinStat(const QString& name, const WinFileStat& st) {
    Page p;
    p.name = name;
    p.size = st.size;
    p.mtime = st.mtimeNs;
    p.dev = st.dev;
    p.ino = st.ino;
    return p;
}

}  // namespace

bool isPageFile(const QString& name) {
    const QString base = posixBaseName(name);
    if (base.isEmpty() || base.startsWith(QLatin1Char('.')) || base.startsWith(QLatin1Char('~'))) {
        return false;
    }
    return imageExtensions().contains(fileSuffixLower(base)) && !hasTempDownloadSuffix(base);
}

bool isArchiveFile(const QString& name) {
    if (name.isEmpty() || name.startsWith(QLatin1Char('.')) || name.startsWith(QLatin1Char('~'))) {
        return false;
    }
    return archiveExtensions().contains(fileSuffixLower(name)) && !hasTempDownloadSuffix(name);
}

bool isVideoFile(const QString& name) {
    const QString base = posixBaseName(name);
    if (base.isEmpty() || base.startsWith(QLatin1Char('.')) || base.startsWith(QLatin1Char('~'))) {
        return false;
    }
    return videoExtensions().contains(fileSuffixLower(base));
}

bool safeZipMember(const QString& name) {
    if (name.isEmpty() || name.endsWith(QLatin1Char('/')) || name.contains(QLatin1Char('\\'))) {
        return false;
    }
    if (name.startsWith(QLatin1Char('/'))) {
        return false;
    }
    // Reject drive letters like "C:/..." or "C:..."
    if (name.size() >= 2 && name[0].isLetter() && name[1] == QLatin1Char(':')) {
        return false;
    }
    const QStringList parts = name.split(QLatin1Char('/'));
    for (const QString& part : parts) {
        if (part.isEmpty() || part == QLatin1String("..") || part.startsWith(QLatin1Char('.'))) {
            return false;
        }
        if (casefold(part) == QLatin1String("__macosx")) {
            return false;
        }
    }
    return true;
}

QString hashFile(const QString& filePath, const std::function<void()>& check) {
    QFile f(toWinLongPath(filePath));
    if (!f.open(QIODevice::ReadOnly)) {
        throw mma::diag::AppError(f.errorString().toStdString(), "OSError");
    }
    QCryptographicHash hasher(QCryptographicHash::Sha256);
    QByteArray buf;
    buf.resize(static_cast<qsizetype>(kHashChunkBytes));
    while (true) {
        const qint64 n = f.read(buf.data(), buf.size());
        if (n < 0) {
            throw mma::diag::AppError(f.errorString().toStdString(), "OSError");
        }
        if (n == 0) {
            break;
        }
        if (check) {
            check();
        }
        hasher.addData(QByteArrayView(buf.constData(), static_cast<qsizetype>(n)));
    }
    return QString::fromLatin1(hasher.result().toHex());
}

QByteArray readPageBytes(const QString& itemPath, const QString& pageName, bool isArchive) {
    if (isArchive) {
        if (!safeZipMember(pageName)) {
            throw mma::diag::AppError("Unsafe ZIP member name", "ValueError");
        }
        ArchiveReader reader(itemPath);
        return reader.readEntryBytes(pageName);
    }
    QFile f(toWinLongPath(winJoinPath(itemPath, pageName)));
    if (!f.open(QIODevice::ReadOnly)) {
        throw mma::diag::AppError(f.errorString().toStdString(), "OSError");
    }
    return f.readAll();
}

Item& ensureItemHashes(Item& item, const std::function<void()>& check) {
    if (item.hashed() || item.offline) {
        return item;
    }
    if (item.isArchive) {
        ArchiveReader reader(item.path, check);
        for (Page& page : item.pages) {
            if (check) check();
            if (page.digest.isEmpty()) {
                page.digest = reader.hashEntrySha256(page.name, check);
            }
        }
    } else {
        for (Page& page : item.pages) {
            if (check) check();
            if (page.digest.isEmpty()) {
                page.digest = hashFile(winJoinPath(item.path, page.name), check);
            }
        }
    }
    item.digest = computeItemDigest(item.pages);
    return item;
}

QStringList pageWarnings(const std::vector<Page>& pages) {
    QStringList warnings;
    static const QRegularExpression rePureDigits(QStringLiteral(R"(\A(\d+)\z)"));

    std::vector<qint64> nums;
    QSet<qint64> uniqueNums;
    QSet<QString> uniqueDigests;
    bool allHashed = !pages.empty();
    bool hasEmpty = false;

    for (const Page& p : pages) {
        const QString stem = pathStem(posixBaseName(p.name));
        const QRegularExpressionMatch m = rePureDigits.match(stem);
        if (m.hasMatch()) {
            bool ok = false;
            const qint64 v = m.captured(1).toLongLong(&ok);
            if (ok) {
                nums.push_back(v);
                uniqueNums.insert(v);
            }
        }
        if (p.digest.isEmpty()) {
            allHashed = false;
        } else {
            uniqueDigests.insert(p.digest);
        }
        if (p.size == 0) {
            hasEmpty = true;
        }
    }

    if (static_cast<std::size_t>(uniqueNums.size()) < nums.size()) {
        warnings.append(QStringLiteral("Повторяются номера страниц"));
    }
    for (std::size_t i = 1; i < nums.size(); ++i) {
        if (nums[i] - nums[i - 1] > 1) {
            warnings.append(QStringLiteral("Есть пропуски в номерах страниц"));
            break;
        }
    }
    if (allHashed && static_cast<std::size_t>(uniqueDigests.size()) < pages.size()) {
        warnings.append(QStringLiteral("Внутри главы есть одинаковые страницы"));
    }
    if (hasEmpty) {
        warnings.append(QStringLiteral("Пустые файлы страниц"));
    }
    return warnings;
}

ValidatedDirs validateDirs(const QStringList& sources,
                           const QString& target,
                           const QString& appDir) {
    ValidatedDirs result;
    if (!target.isEmpty()) {
        result.output = realDir(target);
    }

    QString privateDir;
    if (!appDir.isEmpty()) {
        try {
            privateDir = realDir(appDir);
        } catch (const mma::diag::AppError&) {
            privateDir = normalizeWinPath(appDir);
        }
    }

    if (!result.output.isEmpty() && !privateDir.isEmpty() &&
        (isRelativeTo(privateDir, result.output) || isRelativeTo(result.output, privateDir))) {
        throw mma::diag::AppError("Выберите отдельную папку вне данных программы", "ValueError");
    }

    // Deduplicate and sort by component depth (shallowest first)
    struct SourceCand {
        QString path;
        qsizetype depth = 0;
    };
    QSet<QString> seenKeys;
    std::vector<SourceCand> ordered;
    for (const QString& src : sources) {
        if (src.trimmed().isEmpty()) {
            continue;
        }
        const QString normSrc = normalizeWinPath(src);
        const QString k = winPathKey(normSrc);
        if (seenKeys.contains(k)) {
            continue;
        }
        seenKeys.insert(k);
        ordered.push_back({normSrc, winPathParts(normSrc).size()});
    }
    std::stable_sort(ordered.begin(), ordered.end(), [](const SourceCand& a, const SourceCand& b) {
        return a.depth < b.depth;
    });

    std::vector<bool> rootIsLive;
    for (const SourceCand& cand : ordered) {
        QString resolved;
        bool live = false;
        try {
            resolved = realDir(cand.path);
            live = true;
        } catch (const mma::diag::AppError& exc) {
            if (exc.typeTag() != "OSError") {
                throw;  // ValueError (relative path, junction, non-dir) MUST propagate!
            }
            // Offline roots participate in overlap checks, never masking a live child
            resolved = cand.path;
            live = false;
        }

        if (!privateDir.isEmpty() &&
            (isRelativeTo(privateDir, resolved) || isRelativeTo(resolved, privateDir))) {
            throw mma::diag::AppError("Папка источника пересекается с данными программы", "ValueError");
        }
        if (!result.output.isEmpty() && isRelativeTo(resolved, result.output)) {
            throw mma::diag::AppError("Источник совпадает с целью или находится внутри неё", "ValueError");
        }

        bool coveredByLiveRoot = false;
        for (qsizetype i = 0; i < result.roots.size(); ++i) {
            if (rootIsLive[static_cast<std::size_t>(i)] && isRelativeTo(resolved, result.roots[i])) {
                coveredByLiveRoot = true;
                break;
            }
        }
        if (!coveredByLiveRoot) {
            result.roots.append(resolved);
            rootIsLive.push_back(live);
        }
    }

    if (!result.output.isEmpty()) {
        bool targetInsideSource = false;
        for (const QString& r : result.roots) {
            if (isRelativeTo(result.output, r)) {
                targetInsideSource = true;
                break;
            }
        }
        if (targetInsideSource) {
            for (const WinDirEntry& entry : enumerateDirectory(result.output)) {
                if (imageExtensions().contains(fileSuffixLower(entry.name)) ||
                    casefold(entry.name) == QLatin1String("comicinfo.xml")) {
                    throw mma::diag::AppError("Папка с исходными страницами не может быть целью",
                                              "ValueError");
                }
            }
        }
    }

    return result;
}

std::vector<DuplicatePhysicalPage> findDuplicatePhysicalPages(const std::vector<Item>& items) {
    struct FirstRef {
        QString itemPath;
        QString pageName;
    };
    using Key = std::tuple<quint64, quint64, QString>;  // (dev, ino, memberName for archives or "")
    std::map<Key, FirstRef> seen;
    std::vector<DuplicatePhysicalPage> dupes;

    for (const Item& it : items) {
        for (const Page& page : it.pages) {
            if (page.ino == 0) {
                continue;
            }
            const Key k = it.isArchive
                              ? Key{page.dev, page.ino, page.name}
                              : Key{page.dev, page.ino, QString()};
            const auto found = seen.find(k);
            if (found != seen.end()) {
                DuplicatePhysicalPage d;
                d.firstItemPath = found->second.itemPath;
                d.firstPageName = found->second.pageName;
                d.secondItemPath = it.path;
                d.secondPageName = page.name;
                d.dev = page.dev;
                d.ino = page.ino;
                dupes.push_back(std::move(d));
            } else {
                seen.emplace(k, FirstRef{it.path, page.name});
            }
        }
    }
    return dupes;
}

Item describeItem(const QString& root,
                  const QString& itemPath,
                  std::vector<Page> pages,
                  const XmlReadResult& xmlResult,
                  bool nested,
                  bool mixed,
                  bool isArchive) {
    const QString fileName = winFileName(itemPath);
    const QString rawName = isArchive ? pathStem(fileName) : fileName;
    Parsed name = parse(rawName, nested);
    const QString parentPath = winParentPath(itemPath);
    const QString parentName = winFileName(parentPath);
    const Parsed parent = parse(parentName);

    QStringList warnings = xmlResult.warnings;
    warnings.append(pageWarnings(pages));
    QStringList conflicts;

    QString title = name.title;
    QString author = name.author;
    QString volume = name.volume;

    if (title.isEmpty() && !winPathsEqual(itemPath, root)) {
        QString titleAncestor = parentPath;
        Parsed pInfo = parent;
        if (pInfo.title.isEmpty() && !pInfo.volume.isEmpty() &&
            !winPathsEqual(titleAncestor, root) &&
            !winPathsEqual(winParentPath(titleAncestor), root)) {
            if (volume.isEmpty()) {
                volume = pInfo.volume;
            }
            titleAncestor = winParentPath(titleAncestor);
            pInfo = parse(winFileName(titleAncestor));
        }
        const QString candTitle = !pInfo.title.isEmpty() ? pInfo.title : winFileName(titleAncestor);
        if (!(winPathsEqual(titleAncestor, root) && genericContainerKeys().contains(key(candTitle)))) {
            title = candTitle;
        }
        if (author.isEmpty()) {
            author = pInfo.author;
        }
        if (volume.isEmpty()) {
            volume = pInfo.volume;
        }
        const QString ancestorParent = winParentPath(titleAncestor);
        if (author.isEmpty() && !winPathsEqual(titleAncestor, root) &&
            !ancestorParent.isEmpty() && !winPathsEqual(ancestorParent, root)) {
            const QString candAuthor = winFileName(ancestorParent);
            if (!genericContainerKeys().contains(key(candAuthor))) {
                const Parsed candParsed = parse(candAuthor);
                author = !candParsed.author.isEmpty() ? candParsed.author : candAuthor;
            }
        }
    } else if (nested) {
        if (author.isEmpty()) {
            if (!parent.author.isEmpty()) {
                author = parent.author;
            } else if (key(title) != key(parent.title) && !genericContainerKeys().contains(key(parentName))) {
                const QString gpPath = winParentPath(parentPath);
                if (parent.title.isEmpty() && !parent.volume.isEmpty() &&
                    !gpPath.isEmpty() && !winPathsEqual(gpPath, root)) {
                    if (volume.isEmpty()) {
                        volume = parent.volume;
                    }
                    const QString gpName = winFileName(gpPath);
                    if (!genericContainerKeys().contains(key(gpName))) {
                        const Parsed gpParsed = parse(gpName);
                        author = !gpParsed.author.isEmpty() ? gpParsed.author : gpName;
                    }
                } else {
                    author = parentName;
                }
            }
        }
    }

    if (nested && !isArchive && name.number.isEmpty() && name.marker.isEmpty() &&
        xmlResult.info.number.isEmpty() && name.title.isEmpty()) {
        conflicts.append(QStringLiteral("Неизвестная подпапка, проверьте назначение"));
    }
    if ((!isArchive && specialFolderKeys().contains(key(fileName))) || mixed) {
        conflicts.append(QStringLiteral("Смешанное содержимое или служебная папка"));
    }

    const QString fallbackTranslator =
        !winPathsEqual(itemPath, root) ? parent.translator : QString();
    const ResolvedMetadata resolved = resolveMetadata(
        name, xmlResult.info, static_cast<qsizetype>(pages.size()),
        title, author, volume, fallbackTranslator, rawName);

    name.codes = resolved.codes;
    warnings.append(resolved.warnings);
    conflicts.append(resolved.conflicts);

    Item item;
    item.uid = newUidHex();
    item.root = root;
    item.path = itemPath;
    item.parsed = std::move(name);
    item.xml = comicInfoToJsonObject(xmlResult.info);
    item.digest = computeItemDigest(pages);
    item.pages = std::move(pages);
    item.title = resolved.title;
    item.author = resolved.author;
    item.number = resolved.number;
    item.volume = resolved.volume;
    item.lang = resolved.lang;
    item.marker = resolved.marker;
    item.warnings = std::move(warnings);
    item.conflicts = std::move(conflicts);
    item.translator = resolved.translator;
    item.isArchive = isArchive;
    return item;
}

void inferUnclosedAuthors(std::vector<Item>& items) {
    QMap<QString, QString> known;
    for (const Item& it : items) {
        if (it.author.isEmpty()) {
            continue;
        }
        for (const QString& cand : {it.author, it.parsed.circle, it.parsed.artist}) {
            const QString c = cleanAuthorName(cand);
            if (c.size() >= 4) {
                const QString k = key(c);
                if (!known.contains(k)) {
                    known.insert(k, it.author);
                }
            }
        }
    }
    if (known.isEmpty()) {
        return;
    }

    std::vector<QPair<QString, QString>> ordered;
    ordered.reserve(static_cast<std::size_t>(known.size()));
    for (auto it = known.constBegin(); it != known.constEnd(); ++it) {
        ordered.emplace_back(it.key(), it.value());
    }
    std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) {
        return a.first.size() > b.first.size();
    });

    for (Item& it : items) {
        if (!it.author.isEmpty() || !it.xml.value(QStringLiteral("Writer")).toString().isEmpty()) {
            continue;
        }
        QString raw = norm(it.parsed.raw);
        raw.replace(QChar(0x3010), QLatin1Char('['));
        raw.replace(QChar(0x3011), QLatin1Char(']'));
        if (!raw.startsWith(QLatin1Char('[')) || raw.contains(QLatin1Char(']'))) {
            continue;
        }
        const QString body = lstripChars(raw.mid(1), QStringView(u" _"));
        const QString bodyCf = casefold(body);
        for (const auto& [kName, displayAuthor] : ordered) {
            if (bodyCf.startsWith(kName) && body.size() > kName.size()) {
                const QChar sep = body[kName.size()];
                if (sep == QLatin1Char(' ') || sep == QLatin1Char('_') || sep == QLatin1Char('-') ||
                    sep == QChar(0x2014) || sep == QChar(0x2013)) {
                    const QString rest = lstripChars(body.mid(kName.size()), QStringView(u" _-\u2014\u2013"));
                    if (!rest.isEmpty()) {
                        const Parsed reparsed = parse(QStringLiteral("[%1] %2").arg(displayAuthor, rest));
                        it.author = displayAuthor;
                        if (!reparsed.title.isEmpty()) {
                            it.title = reparsed.title;
                        }
                        if (it.number.isEmpty()) {
                            it.number = reparsed.number;
                        }
                        if (it.lang.isEmpty()) {
                            it.lang = reparsed.lang;
                        }
                    }
                    break;
                }
            }
        }
    }
}

void inferFlatNumbers(std::vector<Item>& items) {
    static const QRegularExpression reFlat(QStringLiteral(R"(\A(.+?)[\s_-]+(\d{1,3})\z)"));
    struct FlatCand {
        std::size_t index;
        QString title;
        QString number;
    };
    using BucketKey = std::tuple<QString, QString, QString>;
    std::map<BucketKey, std::vector<FlatCand>> candidates;

    for (std::size_t idx = 0; idx < items.size(); ++idx) {
        const Item& it = items[idx];
        if (!it.number.isEmpty() || !it.marker.isEmpty() ||
            !it.xml.value(QStringLiteral("Series")).toString().isEmpty() ||
            !it.conflicts.isEmpty()) {
            continue;
        }
        const QRegularExpressionMatch m = reFlat.match(it.title);
        if (m.hasMatch() && !key(m.captured(1)).isEmpty()) {
            const BucketKey bk{winPathKey(winParentPath(it.path)), key(it.author), key(m.captured(1))};
            candidates[bk].push_back({idx, m.captured(1), m.captured(2)});
        }
    }

    for (const auto& [bk, bucket] : candidates) {
        QSet<int> distinctNums;
        for (const FlatCand& c : bucket) {
            distinctNums.insert(c.number.toInt());
        }
        if (distinctNums.size() > 1) {
            for (const FlatCand& c : bucket) {
                items[c.index].title = c.title;
                items[c.index].number = c.number;
                items[c.index].warnings.append(QStringLiteral("Номер предположен по соседним папкам"));
            }
        }
    }
}

ScanReport scanLibrary(const QStringList& sources, const ScanOptions& options) {
    auto checkCancel = [&]() {
        if (options.check) {
            options.check();
        }
    };
    auto reportProgress = [&](int done, int total, const QString& label) {
        if (options.progress) {
            options.progress(done, total, label);
        }
    };
    auto listDir = [&](const QString& dir) -> std::vector<WinDirEntry> {
        if (options.dirEnumerator) {
            return options.dirEnumerator(dir);
        }
        return enumerateDirectory(dir);
    };

    mma::diag::info(QStringLiteral("Проверка папок библиотеки | target=%1 fast=%2")
                        .arg(!options.target.isEmpty())
                        .arg(options.fast));
    const ValidatedDirs validated = validateDirs(sources, options.target, options.appDir);
    ScanReport report;

    QHash<QString, Item> oldByPath;
    for (const Item& prev : options.previous) {
        oldByPath.insert(winPathKey(prev.path), prev);
    }

    QStringList unavailable;
    QSet<QString> seenDirs;
    const QString outputKey = validated.output.isEmpty() ? QString() : winPathKey(validated.output);

    std::function<void(const QString&, const QString&, int, bool)> visit =
        [&](const QString& root, const QString& folder, int depth, bool mixed) {
            checkCancel();
            const QString fk = winPathKey(folder);
            if (seenDirs.contains(fk) || (!outputKey.isEmpty() && fk == outputKey)) {
                return;
            }
            seenDirs.insert(fk);
            report.visited += 1;
            if (mma::diag::isDetailed()) {
                mma::diag::debug(QStringLiteral("Обход папки | folder=%1 depth=%2")
                                     .arg(mma::diag::reference(folder))
                                     .arg(depth));
            }
            if (report.visited % 10 == 1) {
                reportProgress(report.visited, 0, winFileName(folder));
            }

            try {
                QStringList childDirs;
                std::vector<WinDirEntry> pageEntries;
                QStringList archivePaths;
                QString xmlPath;

                const auto entries = listDir(folder);
                for (const WinDirEntry& entry : entries) {
                    checkCancel();
                    if (entry.name.startsWith(QStringLiteral(".mma-"))) {
                        continue;
                    }
                    if (entry.isLink()) {
                        report.skipped += 1;
                    } else if (entry.isDir()) {
                        if (outputKey.isEmpty() || winPathKey(entry.fullPath) != outputKey) {
                            childDirs.append(entry.fullPath);
                        }
                    } else if (entry.isRegularFile()) {
                        if (isPageFile(entry.name)) {
                            pageEntries.push_back(entry);
                        } else if (isArchiveFile(entry.name)) {
                            archivePaths.append(entry.fullPath);
                        } else if (casefold(entry.name) == QLatin1String("comicinfo.xml")) {
                            xmlPath = entry.fullPath;
                        }
                    }
                }

                if (!childDirs.isEmpty() && depth >= kMaxScanDepth) {
                    mma::diag::warning(QStringLiteral("Превышена глубина обхода | folder=%1")
                                           .arg(mma::diag::reference(folder)));
                    report.errors.append(QStringLiteral("Слишком глубокая вложенность папок • %1").arg(folder));
                }

                if (!pageEntries.empty()) {
                    std::stable_sort(pageEntries.begin(), pageEntries.end(),
                                     [](const WinDirEntry& a, const WinDirEntry& b) {
                                         return pageSortLess(a.name, b.name);
                                     });

                    const auto priorIt = oldByPath.constFind(fk);
                    const bool hasPrior = (priorIt != oldByPath.constEnd() && !priorIt->isArchive);
                    QHash<QString, Page> cache;
                    if (hasPrior) {
                        for (const Page& p : priorIt->pages) {
                            cache.insert(p.name, p);
                        }
                    }

                    std::vector<Page> pages;
                    pages.reserve(pageEntries.size());
                    for (std::size_t i = 0; i < pageEntries.size(); ++i) {
                        checkCancel();
                        const WinDirEntry& pe = pageEntries[i];
                        const WinFileStat st = lstatWin(pe.fullPath);
                        Page page = pageFromWinStat(pe.name, st);
                        if (i % 100 == 99) {
                            reportProgress(static_cast<int>(i + 1), static_cast<int>(pageEntries.size()),
                                           winFileName(folder));
                        }
                        const auto savedIt = cache.constFind(page.name);
                        if (savedIt != cache.constEnd() && savedIt->stamp() == page.stamp() &&
                            !savedIt->digest.isEmpty()) {
                            report.cached += 1;
                            page.digest = savedIt->digest;
                        } else if (!options.fast) {
                            page.digest = hashFile(pe.fullPath, checkCancel);
                        }
                        pages.push_back(std::move(page));
                    }

                    const XmlReadResult xmlRes = xmlPath.isEmpty() ? XmlReadResult{} : readXmlFile(xmlPath);
                    Item item = describeItem(root, folder, std::move(pages), xmlRes,
                                             depth >= 2, mixed || !childDirs.isEmpty(), false);
                    if (priorIt != oldByPath.constEnd()) {
                        item.uid = priorIt->uid;
                        if (priorIt->digest.startsWith(QStringLiteral("meta:")) &&
                            !item.digest.startsWith(QStringLiteral("meta:")) &&
                            computeMetaDigest(priorIt->pages) == computeMetaDigest(item.pages)) {
                            report.digestUpgrades.push_back({item.uid, priorIt->digest, item.digest});
                        }
                    }
                    report.items.push_back(std::move(item));
                } else if (childDirs.isEmpty() && archivePaths.isEmpty()) {
                    report.skipped += 1;
                }

                // Enumerate archives in memory without extracting to disk.
                std::sort(archivePaths.begin(), archivePaths.end(),
                          [](const QString& a, const QString& b) {
                              return natural(winFileName(a)) < natural(winFileName(b));
                          });
                for (const QString& arcPath : archivePaths) {
                    checkCancel();
                    const QString ak = winPathKey(arcPath);
                    const auto priorIt = oldByPath.constFind(ak);
                    const bool hasPrior = (priorIt != oldByPath.constEnd() && priorIt->isArchive);
                    QHash<QString, Page> cache;
                    if (hasPrior) {
                        for (const Page& p : priorIt->pages) {
                            cache.insert(p.name, p);
                        }
                    }

                    try {
                        const WinFileStat arcStat = lstatWin(arcPath);
                        ArchiveReader reader(arcPath, checkCancel);
                        std::vector<Page> pages;
                        QString xmlMemberName;

                        for (const ZipEntryInfo& ze : reader.entries()) {
                            checkCancel();
                            if (ze.isDirectory() || !safeZipMember(ze.name)) {
                                continue;
                            }
                            const QString base = posixBaseName(ze.name);
                            if (isPageFile(base)) {
                                Page p;
                                p.name = ze.name;
                                p.size = static_cast<qint64>(ze.uncompressedSize);
                                p.mtime = arcStat.mtimeNs;
                                p.dev = arcStat.dev;
                                p.ino = arcStat.ino;
                                pages.push_back(std::move(p));
                            } else if (casefold(base) == QLatin1String("comicinfo.xml") &&
                                       xmlMemberName.isEmpty()) {
                                xmlMemberName = ze.name;
                            }
                        }

                        if (pages.empty()) {
                            report.skipped += 1;
                            continue;
                        }

                        // Hash in physical order to avoid replaying a solid block for each page.
                        for (Page& page : pages) {
                            checkCancel();
                            const auto savedIt = cache.constFind(page.name);
                            if (savedIt != cache.constEnd() && savedIt->stamp() == page.stamp() &&
                                !savedIt->digest.isEmpty()) {
                                report.cached += 1;
                                page.digest = savedIt->digest;
                            } else if (!options.fast) {
                                page.digest = reader.hashEntrySha256(page.name, checkCancel);
                            }
                        }

                        std::stable_sort(pages.begin(), pages.end(),
                                         [](const Page& a, const Page& b) {
                                             return pageSortLess(a.name, b.name);
                                         });
                        XmlReadResult xmlRes;
                        if (!xmlMemberName.isEmpty()) {
                            const QByteArray rawXml =
                                reader.readEntryPrefix(xmlMemberName,
                                                       static_cast<quint64>(kXmlLimitBytes + 1), checkCancel);
                            xmlRes = readXmlBytes(rawXml, arcPath);
                        }

                        Item item = describeItem(root, arcPath, std::move(pages), xmlRes,
                                                 (depth + 1) >= 2, false, /*isArchive=*/true);
                        if (priorIt != oldByPath.constEnd()) {
                            item.uid = priorIt->uid;
                            if (priorIt->digest.startsWith(QStringLiteral("meta:")) &&
                                !item.digest.startsWith(QStringLiteral("meta:")) &&
                                computeMetaDigest(priorIt->pages) == computeMetaDigest(item.pages)) {
                                report.digestUpgrades.push_back({item.uid, priorIt->digest, item.digest});
                            }
                        }
                        report.items.push_back(std::move(item));
                    } catch (const mma::diag::CancelledError&) {
                        throw;
                    } catch (const mma::diag::AppError& exc) {
                        mma::diag::fault(
                            QStringLiteral("Ошибка чтения архива %1").arg(mma::diag::reference(arcPath)),
                            exc, true);
                        report.errors.append(
                            QStringLiteral("Не удалось прочитать архив • %1\n%2")
                                .arg(arcPath, QString::fromUtf8(exc.what())));
                    }
                }

                if (depth < kMaxScanDepth) {
                    std::sort(childDirs.begin(), childDirs.end(),
                              [](const QString& a, const QString& b) {
                                  return natural(winFileName(a)) < natural(winFileName(b));
                              });
                    const bool childMixed = mixed || (!pageEntries.empty() && depth >= 1) ||
                                            specialFolderKeys().contains(key(winFileName(folder)));
                    for (const QString& child : childDirs) {
                        visit(root, child, depth + 1, childMixed);
                    }
                }
            } catch (const mma::diag::CancelledError&) {
                throw;
            } catch (const mma::diag::AppError& exc) {
                mma::diag::fault(QStringLiteral("Ошибка чтения папки %1").arg(mma::diag::reference(folder)),
                                 exc, true);
                unavailable.append(folder);
                report.errors.append(
                    QStringLiteral("Источник недоступен • %1\n%2").arg(folder, QString::fromUtf8(exc.what())));
            }
        };

    for (const QString& root : validated.roots) {
        checkCancel();
        mma::diag::info(QStringLiteral("Обход источника | root=%1").arg(mma::diag::reference(root)));
        const qsizetype errorsBefore = report.errors.size();
        try {
            const QString resolvedRoot = realDir(root);
            visit(root, resolvedRoot, 0, false);
        } catch (const mma::diag::CancelledError&) {
            throw;
        } catch (const mma::diag::AppError& exc) {
            mma::diag::fault(QStringLiteral("Корень недоступен %1").arg(mma::diag::reference(root)),
                             exc, true);
            unavailable.append(root);
            report.errors.append(
                QStringLiteral("Источник недоступен • %1\n%2").arg(root, QString::fromUtf8(exc.what())));
        }
        report.status.insert(root, report.errors.size() == errorsBefore);
    }

    // Preserve previous items under unavailable branches/roots as offline (never falsely deleted)
    QSet<QString> scannedKeys;
    for (const Item& it : report.items) {
        scannedKeys.insert(winPathKey(it.path));
    }

    struct MovedPrior {
        QString uid;
        QString digest;
        QString metaDigest;
    };
    QMap<QString, std::vector<MovedPrior>> movedByDigest;
    QMap<QString, std::vector<MovedPrior>> movedByMeta;
    for (auto it = oldByPath.constBegin(); it != oldByPath.constEnd(); ++it) {
        if (scannedKeys.contains(it.key())) {
            continue;
        }
        Item prior = it.value();
        bool underUnavailable = false;
        for (const QString& bad : unavailable) {
            if (isRelativeTo(prior.path, bad)) {
                underUnavailable = true;
                break;
            }
        }
        if (underUnavailable) {
            prior.offline = true;
            report.items.push_back(std::move(prior));
        } else {
            for (const QString& r : validated.roots) {
                if (isRelativeTo(prior.path, r)) {
                    MovedPrior mp{prior.uid, prior.digest, computeMetaDigest(prior.pages)};
                    movedByDigest[prior.digest].push_back(mp);
                    movedByMeta[mp.metaDigest].push_back(std::move(mp));
                    break;
                }
            }
        }
    }

    QMap<QString, int> digestCounts;
    QMap<QString, int> metaCounts;
    for (const Item& it : report.items) {
        digestCounts[it.digest] += 1;
        metaCounts[computeMetaDigest(it.pages)] += 1;
    }
    QSet<QString> claimedUids;
    for (Item& it : report.items) {
        if (oldByPath.contains(winPathKey(it.path))) {
            continue;
        }
        // Pass 1: exact digest unambiguous move (matches Python 1.8.0)
        if (digestCounts.value(it.digest) == 1) {
            const auto& movedList = movedByDigest[it.digest];
            if (movedList.size() == 1 && !claimedUids.contains(movedList[0].uid)) {
                it.uid = movedList[0].uid;
                claimedUids.insert(it.uid);
                continue;
            }
        }
        // Pass 2 (B09): unambiguous move across fast meta: <-> full SHA-256 transition
        const QString mk = computeMetaDigest(it.pages);
        if (metaCounts.value(mk) == 1) {
            const auto& movedMetaList = movedByMeta[mk];
            if (movedMetaList.size() == 1 && !claimedUids.contains(movedMetaList[0].uid)) {
                const bool oldIsMeta = movedMetaList[0].digest.startsWith(QStringLiteral("meta:"));
                const bool newIsMeta = it.digest.startsWith(QStringLiteral("meta:"));
                if (oldIsMeta != newIsMeta) {
                    it.uid = movedMetaList[0].uid;
                    claimedUids.insert(it.uid);
                    if (oldIsMeta && !newIsMeta) {
                        report.digestUpgrades.push_back({it.uid, movedMetaList[0].digest, it.digest});
                    }
                }
            }
        }
    }

    inferFlatNumbers(report.items);
    inferUnclosedAuthors(report.items);
    checkCancel();

    int offlineCount = 0;
    for (const Item& it : report.items) {
        if (it.offline) {
            ++offlineCount;
        }
    }
    mma::diag::info(QStringLiteral("Обход завершён | folders=%1 editions=%2 cached=%3 skipped=%4 issues=%5 offline=%6")
                        .arg(report.visited)
                        .arg(report.items.size())
                        .arg(report.cached)
                        .arg(report.skipped)
                        .arg(report.errors.size())
                        .arg(offlineCount));
    return report;
}

}  // namespace mma::core
