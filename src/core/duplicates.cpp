#include "core/duplicates.hpp"

#include "core/diagnostics.hpp"
#include "core/json_codec.hpp"
#include "core/parser.hpp"
#include "core/scanner.hpp"
#include "core/win_paths.hpp"
#include "core/zip_reader.hpp"

#include <QCryptographicHash>
#include <QFile>
#include <QMap>
#include <QSet>

#include <algorithm>
#include <map>
#include <set>
#include <tuple>

namespace mma::core {

namespace {

constexpr const char* kCacheSettingKey = "exact_copy_hash_cache_v1";

QString sha256Hex(QByteArrayView data) {
    return QString::fromLatin1(
        QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

QString posixBaseName(const QString& name) {
    QString s = name;
    s.replace(QLatin1Char('\\'), QLatin1Char('/'));
    const qsizetype slash = s.lastIndexOf(QLatin1Char('/'));
    return slash >= 0 ? s.mid(slash + 1) : s;
}

struct PhysicalBlob {
    quint64 dev = 0;
    quint64 ino = 0;
    qint64 size = 0;
    QString fallbackKey;
};

struct CandidateInspection {
    const Item* item = nullptr;
    QString pagesDigest;
    bool hasXml = false;
    QString xmlSha256;
    QMap<QString, QString> attachmentHashes;  ///< lowercase relName -> sha256
    QStringList attachmentNames;
    qint64 totalBytes = 0;
    std::vector<PhysicalBlob> blobs;
};

bool inspectCandidate(const Item& item,
                      ExactCopyHashCache& cache,
                      int& hashedPages,
                      int& cacheHits,
                      const std::function<void()>& check,
                      CandidateInspection& out,
                      QString& errorOut) {
    out = CandidateInspection{};
    out.item = &item;

    QByteArray joinedPageDigests;
    joinedPageDigests.reserve(static_cast<qsizetype>(item.pages.size() * 64));

    try {
        if (item.isArchive) {
            const WinFileStat arcStat = lstatWin(item.path);
            out.totalBytes = arcStat.size;
            out.blobs.push_back({arcStat.dev, arcStat.ino, arcStat.size, winPathKey(item.path)});

            std::unique_ptr<ZipReader> reader;
            auto ensureReader = [&]() -> ZipReader& {
                if (!reader) {
                    reader = std::make_unique<ZipReader>(item.path);
                }
                return *reader;
            };

            for (const Page& page : item.pages) {
                if (check) check();
                QString digest = page.digest;
                if (digest.isEmpty()) {
                    digest = cache.lookup(item.path, page);
                    if (!digest.isEmpty()) {
                        ++cacheHits;
                    }
                } else {
                    ++cacheHits;
                }
                if (digest.isEmpty()) {
                    digest = ensureReader().hashEntrySha256(page.name, check);
                    cache.store(item.path, page, digest);
                    ++hashedPages;
                }
                joinedPageDigests.append(digest.toUtf8());
            }

            // Inspect ComicInfo.xml & extra non-page entries inside the archive
            QSet<QString> pageNameSet;
            for (const Page& p : item.pages) {
                pageNameSet.insert(p.name);
            }
            ZipReader& zr = ensureReader();
            for (const ZipEntryInfo& ze : zr.entries()) {
                if (check) check();
                if (ze.isDirectory() || !safeZipMember(ze.name) || pageNameSet.contains(ze.name)) {
                    continue;
                }
                const QString base = posixBaseName(ze.name);
                if (casefold(base) == QLatin1String("comicinfo.xml") && !out.hasXml) {
                    out.hasXml = true;
                    out.xmlSha256 = zr.hashEntrySha256(ze.name, check);
                } else {
                    const QString attHash = zr.hashEntrySha256(ze.name, check);
                    out.attachmentHashes.insert(casefold(ze.name), attHash);
                    out.attachmentNames.append(ze.name);
                }
            }
            out.attachmentNames.sort(Qt::CaseInsensitive);
        } else {
            // Folder item: hash pages via separate cache
            for (const Page& page : item.pages) {
                if (check) check();
                QString digest = page.digest;
                if (digest.isEmpty()) {
                    digest = cache.lookup(item.path, page);
                    if (!digest.isEmpty()) {
                        ++cacheHits;
                    }
                } else {
                    ++cacheHits;
                }
                const QString fullPagePath = winJoinPath(item.path, page.name);
                if (digest.isEmpty()) {
                    digest = hashFile(fullPagePath, check);
                    cache.store(item.path, page, digest);
                    ++hashedPages;
                }
                joinedPageDigests.append(digest.toUtf8());
            }

            // Enumerate all files directly inside folder to capture physical blobs, ComicInfo.xml, and attachments
            for (const WinDirEntry& entry : enumerateDirectory(item.path)) {
                if (check) check();
                if (entry.name.startsWith(QStringLiteral(".mma-")) || entry.isLink() || entry.isDir()) {
                    continue;
                }
                if (!entry.isRegularFile()) {
                    continue;
                }
                const WinFileStat st = lstatWin(entry.fullPath);
                out.totalBytes += st.size;
                out.blobs.push_back({st.dev, st.ino, st.size, winPathKey(entry.fullPath)});

                if (isPageFile(entry.name)) {
                    continue;
                }
                if (casefold(entry.name) == QLatin1String("comicinfo.xml")) {
                    out.hasXml = true;
                    out.xmlSha256 = hashFile(entry.fullPath, check);
                } else {
                    out.attachmentHashes.insert(casefold(entry.name), hashFile(entry.fullPath, check));
                    out.attachmentNames.append(entry.name);
                }
            }
            out.attachmentNames.sort(Qt::CaseInsensitive);
        }

        out.pagesDigest = sha256Hex(joinedPageDigests);
        return true;
    } catch (const mma::diag::CancelledError&) {
        throw;
    } catch (const std::exception& exc) {
        errorOut = QStringLiteral("Ошибка проверки копии • %1\n%2")
                       .arg(item.path, QString::fromUtf8(exc.what()));
        return false;
    }
}

int chooseKeeperIndex(const std::vector<CandidateInspection>& members) {
    auto rank = [](const CandidateInspection& c) {
        const Item& it = *c.item;
        const bool hasXml = c.hasXml;
        const bool noWarnings = it.warnings.isEmpty();
        const bool hasAuthor = !it.author.isEmpty();
        const bool hasLang = !it.lang.isEmpty();
        const bool hasAttachments = !c.attachmentHashes.isEmpty();
        const bool isFolder = !it.isArchive;
        return std::tuple{hasXml, noWarnings, hasAuthor, hasLang, hasAttachments, isFolder};
    };

    int bestIdx = 0;
    auto bestRank = rank(members[0]);
    for (int i = 1; i < static_cast<int>(members.size()); ++i) {
        const auto curRank = rank(members[static_cast<std::size_t>(i)]);
        if (curRank > bestRank ||
            (curRank == bestRank &&
             natural(members[static_cast<std::size_t>(i)].item->path) <
                 natural(members[static_cast<std::size_t>(bestIdx)].item->path))) {
            bestIdx = i;
            bestRank = curRank;
        }
    }
    return bestIdx;
}

}  // namespace

QString exactCopyKindLabel(ExactCopyKind kind) {
    switch (kind) {
        case ExactCopyKind::PagesOnlyMatch:
            return QStringLiteral("Совпадают страницы");
        case ExactCopyKind::FullContentMatch:
            return QStringLiteral("Полностью совпадает содержимое");
        case ExactCopyKind::DifferentEdition:
            return QStringLiteral("Другое издание");
    }
    return {};
}

QString ExactCopyHashCache::makeKey(const QString& itemPath, const Page& page) {
    return QStringLiteral("%1|%2|%3|%4|%5|%6")
        .arg(winPathKey(itemPath), page.name)
        .arg(page.size)
        .arg(page.mtime)
        .arg(page.dev)
        .arg(page.ino);
}

QString ExactCopyHashCache::lookup(const QString& itemPath, const Page& page) const {
    return cache_.value(makeKey(itemPath, page));
}

void ExactCopyHashCache::store(const QString& itemPath, const Page& page, const QString& sha256) {
    if (!sha256.isEmpty()) {
        cache_.insert(makeKey(itemPath, page), sha256);
    }
}

void ExactCopyHashCache::loadFromStore(const Store& store) {
    const auto val = store.get(QString::fromUtf8(kCacheSettingKey));
    if (!val || !val->isObject()) {
        return;
    }
    for (const auto& [k, v] : val->asObject().entries()) {
        if (v.isString()) {
            cache_.insert(k, v.toString());
        }
    }
}

void ExactCopyHashCache::saveToStore(Store& store) const {
    JsonObject obj;
    for (auto it = cache_.constBegin(); it != cache_.constEnd(); ++it) {
        obj.insert(it.key(), it.value());
    }
    store.set(QString::fromUtf8(kCacheSettingKey), JsonValue(std::move(obj)));
}

ExactCopyReport findExactCopies(const std::vector<Item>& items, const ExactCopyOptions& options) {
    auto checkCancel = [&]() {
        if (options.check) options.check();
    };
    auto reportProgress = [&](int done, int total, const QString& msg) {
        if (options.progress) options.progress(done, total, msg);
    };

    ExactCopyHashCache localCache;
    ExactCopyHashCache& cache = (options.cache != nullptr) ? *options.cache : localCache;

    // Stage 1: prefilter across ALL roots by (pageCount, ordered page sizes)
    using SizeSignature = std::vector<qint64>;
    std::map<SizeSignature, std::vector<const Item*>> sizeBuckets;
    for (const Item& it : items) {
        checkCancel();
        if (it.offline || it.pages.empty()) {
            continue;
        }
        SizeSignature sig;
        sig.reserve(it.pages.size());
        for (const Page& p : it.pages) {
            sig.push_back(p.size);
        }
        sizeBuckets[std::move(sig)].push_back(&it);
    }

    int totalCandidates = 0;
    for (const auto& [sig, bucket] : sizeBuckets) {
        if (bucket.size() >= 2) {
            totalCandidates += static_cast<int>(bucket.size());
        }
    }

    ExactCopyReport report;
    report.candidateItemsChecked = totalCandidates;
    int processed = 0;

    // Stage 2: SHA-256 verification of EVERY page for every multi-item size bucket
    for (const auto& [sig, bucket] : sizeBuckets) {
        if (bucket.size() < 2) {
            continue;
        }

        std::vector<CandidateInspection> inspected;
        inspected.reserve(bucket.size());
        for (const Item* itemPtr : bucket) {
            checkCancel();
            reportProgress(processed, totalCandidates, itemPtr->title);
            CandidateInspection ci;
            QString err;
            if (inspectCandidate(*itemPtr, cache, report.hashedPages, report.cacheHits,
                                 options.check, ci, err)) {
                inspected.push_back(std::move(ci));
            } else {
                report.errors.append(err);
            }
            ++processed;
        }

        QMap<QString, std::vector<CandidateInspection>> byPagesDigest;
        for (CandidateInspection& ci : inspected) {
            byPagesDigest[ci.pagesDigest].push_back(std::move(ci));
        }

        // Sub-buckets with 1 item had identical (count, sizes) to another item in this bucket
        // yet different page bytes -> explicitly classified as "Другое издание"
        if (byPagesDigest.size() > 1) {
            QStringList diffPaths;
            for (auto it = byPagesDigest.constBegin(); it != byPagesDigest.constEnd(); ++it) {
                if (it.value().size() == 1) {
                    diffPaths.append(it.value().front().item->path);
                }
            }
            if (!diffPaths.isEmpty()) {
                std::sort(diffPaths.begin(), diffPaths.end(), [](const QString& a, const QString& b) {
                    return natural(a) < natural(b);
                });
                DifferentEditionNote note;
                note.paths = std::move(diffPaths);
                note.pageCount = static_cast<int>(sig.size());
                note.kind = ExactCopyKind::DifferentEdition;
                note.reason = QStringLiteral(
                    "Совпали число и размеры страниц, но содержимое страниц отличается (SHA-256)");
                report.differentEditions.push_back(std::move(note));
            }
        }

        // Stage 3: classify verified duplicate groups and compute honest reclaimable bytes
        for (auto it = byPagesDigest.begin(); it != byPagesDigest.end(); ++it) {
            auto& members = it.value();
            if (members.size() < 2) {
                continue;
            }

            std::sort(members.begin(), members.end(),
                      [](const CandidateInspection& a, const CandidateInspection& b) {
                          return natural(a.item->path) < natural(b.item->path);
                      });

            const int keeperIdx = chooseKeeperIndex(members);
            const CandidateInspection& keeper = members[static_cast<std::size_t>(keeperIdx)];

            using PhysId = std::tuple<bool, quint64, quint64, QString>;
            auto blobPhysId = [](const PhysicalBlob& b) -> PhysId {
                if (b.ino != 0) {
                    return PhysId{true, b.dev, b.ino, QString()};
                }
                return PhysId{false, 0, 0, b.fallbackKey};
            };

            // Claim all physical files belonging to the kept copy first (they are NEVER freed)
            std::set<PhysId> claimedBlobs;
            for (const PhysicalBlob& b : keeper.blobs) {
                claimedBlobs.insert(blobPhysId(b));
            }

            ExactCopyGroup group;
            group.pagesDigest = it.key();
            group.keeperIndex = keeperIdx;
            group.entries.reserve(members.size());

            for (int idx = 0; idx < static_cast<int>(members.size()); ++idx) {
                const CandidateInspection& m = members[static_cast<std::size_t>(idx)];
                const Item& item = *m.item;

                ExactCopyEntry entry;
                entry.uid = item.uid;
                entry.root = item.root;
                entry.path = item.path;
                entry.title = item.title;
                entry.author = item.author;
                entry.lang = item.lang;
                entry.isArchive = item.isArchive;
                entry.pageCount = static_cast<int>(item.pages.size());
                entry.totalBytes = m.totalBytes;
                entry.isKeeper = (idx == keeperIdx);
                entry.hasXml = m.hasXml;
                entry.xmlSha256 = m.xmlSha256;
                entry.attachmentNames = m.attachmentNames;
                entry.warnings = item.warnings;

                if (!entry.isKeeper) {
                    if (m.hasXml != keeper.hasXml || m.xmlSha256 != keeper.xmlSha256) {
                        group.xmlDiffers = true;
                        entry.differencesFromKeeper.append(QStringLiteral("Отличается ComicInfo.xml"));
                    }
                    if (m.attachmentHashes != keeper.attachmentHashes) {
                        group.attachmentsDiffer = true;
                        entry.differencesFromKeeper.append(QStringLiteral("Отличаются вложения"));
                    }
                    if (item.isArchive != keeper.item->isArchive) {
                        group.formatDiffers = true;
                        entry.differencesFromKeeper.append(
                            item.isArchive ? QStringLiteral("Архив vs папка")
                                           : QStringLiteral("Папка vs архив"));
                    }

                    qint64 reclaimable = 0;
                    for (const PhysicalBlob& b : m.blobs) {
                        const PhysId pid = blobPhysId(b);
                        if (claimedBlobs.contains(pid)) {
                            entry.sharesHardlink = true;
                        } else {
                            claimedBlobs.insert(pid);
                            reclaimable += b.size;
                        }
                    }
                    entry.reclaimableBytes = reclaimable;
                    group.reclaimableBytes += reclaimable;
                }

                group.entries.push_back(std::move(entry));
            }

            group.kind = (!group.xmlDiffers && !group.attachmentsDiffer && !group.formatDiffers)
                             ? ExactCopyKind::FullContentMatch
                             : ExactCopyKind::PagesOnlyMatch;

            report.totalReclaimableBytes += group.reclaimableBytes;
            report.groups.push_back(std::move(group));
        }
    }

    std::sort(report.groups.begin(), report.groups.end(),
              [](const ExactCopyGroup& a, const ExactCopyGroup& b) {
                  if (a.reclaimableBytes != b.reclaimableBytes) {
                      return a.reclaimableBytes > b.reclaimableBytes;
                  }
                  return natural(a.entries.front().path) < natural(b.entries.front().path);
              });

    reportProgress(totalCandidates, totalCandidates, QStringLiteral("Поиск точных копий завершён"));
    return report;
}

}  // namespace mma::core
