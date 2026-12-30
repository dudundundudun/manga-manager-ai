#pragma once

#include "core/json_codec.hpp"
#include "core/metadata.hpp"
#include "core/parser.hpp"

#include <QMap>
#include <QString>
#include <QStringList>

#include <optional>
#include <tuple>
#include <vector>

namespace mma::core {

struct Page {
    QString name;
    qint64 size = 0;
    qint64 mtime = 0;  ///< st_mtime_ns (nanoseconds since epoch)
    quint64 dev = 0;
    quint64 ino = 0;
    QString digest;

    auto stamp() const noexcept { return std::tuple{size, mtime, dev, ino}; }
    bool operator==(const Page& other) const = default;
};

struct Item {
    QString uid;
    QString root;
    QString path;
    Parsed parsed;
    JsonObject xml;
    std::vector<Page> pages;
    QString title;
    QString author;
    QString number;
    QString volume;
    QString lang;
    QString marker;
    QString digest;
    QStringList warnings;
    QStringList conflicts;
    bool offline = false;
    QString translator;
    QString releaseSource;
    bool isArchive = false;

    qint64 totalSize() const noexcept;
    bool hashed() const noexcept;

    ComicInfo comicInfo() const;
    void setComicInfo(const ComicInfo& info);

    bool operator==(const Item& other) const = default;
};

struct DigestUpgrade {
    QString uid;
    QString oldMetaDigest;
    QString newDigest;

    bool operator==(const DigestUpgrade& other) const = default;
};

struct ScanReport {
    std::vector<Item> items;
    QStringList errors;
    int skipped = 0;
    int visited = 0;
    int cached = 0;
    QMap<QString, bool> status;
    std::vector<DigestUpgrade> digestUpgrades;
};

/// Convert between core structs and exact Python 1.8.0 JSON schema (bidirectional compatibility).
JsonObject parsedToJson(const Parsed& p);
Parsed parsedFromJson(const JsonObject& obj);

JsonObject pageToJson(const Page& p);
Page pageFromJson(const JsonObject& obj);

JsonObject comicInfoToJsonObject(const ComicInfo& info);
ComicInfo comicInfoFromJsonObject(const JsonObject& obj);

JsonObject itemToJson(const Item& it);
/// Loads legacy Python Items cleanly (e.g., missing `is_archive` defaults to false).
std::optional<Item> itemFromJson(const JsonObject& obj);
std::optional<Item> itemFromJsonBytes(QByteArrayView utf8, QString* errorOut = nullptr);

/// Compute fast metadata fingerprint ("meta:" + SHA-256 of "name:size:mtime|...").
QString computeMetaDigest(const std::vector<Page>& pages);

/// Compute item digest matching scanner._compute_item_digest:
/// - SHA-256 of concatenated page digests if all pages are hashed
/// - computeMetaDigest(pages) otherwise
QString computeItemDigest(const std::vector<Page>& pages);

/// Cryptographic identifier matching planner.identifier(*parts):
/// SHA-256 of Python default json.dumps(parts) (ensure_ascii=True, ", ", ": ").
QString identifier(const JsonArray& parts);

/// Compute and attach plan["seal"] matching builder.seal(plan):
/// SHA-256 of storage.dump(plan without "seal") (ensure_ascii=False, ",", ":", sort_keys=True).
QString computeSeal(const JsonObject& plan);
JsonObject sealPlan(JsonObject plan);

}  // namespace mma::core
