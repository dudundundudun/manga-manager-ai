#pragma once

#include "core/json_codec.hpp"
#include "core/models.hpp"

#include <QMap>
#include <QPair>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>
#include <vector>

namespace mma::core {

inline constexpr int kCurrentSchemaVersion = 1;
inline constexpr int kDefaultBusyTimeoutMs = 5000;

struct RootStatus {
    QString path;
    bool online = false;
    QString lastSuccess;

    bool operator==(const RootStatus& other) const = default;
};

struct RelationEdge {
    QString src;
    QString dst;
    QString kind;
    QString note;
    QString origin;
    QString updated;

    bool operator==(const RelationEdge& other) const = default;
};

struct MissingNode {
    QString id;
    QString title;
    QString author;
    QString releaseDate;
    QString note;

    bool operator==(const MissingNode& other) const = default;
};

struct AiProposal {
    QString id;
    QString source;
    QString summary;
    JsonValue payload;
    QString created;
};

struct WorkMeta {
    QString uid;
    QString titleJp;
    QString series;
    QString releaseDate;
    QString rjCode;
    QString sourceUrl;
    QString note;
    QString tags;

    bool operator==(const WorkMeta& other) const = default;
};

struct WorkMetaPatch {
    std::optional<QString> titleJp;
    std::optional<QString> series;
    std::optional<QString> releaseDate;
    std::optional<QString> rjCode;
    std::optional<QString> sourceUrl;
    std::optional<QString> note;
    std::optional<QString> tags;
    std::optional<QStringList> tagsList;
};

/// Normalize and format tags identically to Python core.search.normalize_tags / format_tags.
QStringList normalizeTags(const QStringList& rawEntries);
QStringList normalizeTags(const QString& raw);
QString formatTags(const QStringList& rawEntries);
QString formatTags(const QString& raw);

/// Short-transaction SQLite store. Each worker thread opens its own Store instance
/// backed by a unique Qt SQL connection name.
class Store {
public:
    explicit Store(const QString& dbPath);
    ~Store();

    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;

    void close();
    bool isClosed() const noexcept { return closed_; }
    QString path() const { return path_; }
    QString connectionName() const { return connName_; }

    /// Return the underlying QSqlDatabase handle (only valid while Store is open).
    QSqlDatabase database() const;

    /// Execute a single SQL statement; throws mma::diag::AppError on failure.
    QSqlQuery exec(const QString& sql) const;

    /// Execute a functor inside an atomic SQLite transaction (rolls back on any exception).
    void inTransaction(const std::function<void()>& fn);

    /// Schema & connection diagnostics helpers.
    int schemaVersion() const;
    QString journalMode() const;
    bool foreignKeysEnabled() const;
    int busyTimeoutMs() const;
    QStringList tableNames() const;
    QStringList indexNames() const;
    QStringList columnNames(const QString& table) const;

    // --- Settings ---
    std::optional<JsonValue> get(const QString& name) const;
    JsonValue getOr(const QString& name, const JsonValue& defaultValue) const;
    void set(const QString& name, const JsonValue& value);

    // --- Library snapshots & roots ---
    std::vector<Item> items() const;
    std::vector<RootStatus> roots() const;
    void saveScan(const ScanReport& result, const std::function<void()>& check = {});
    void updateItemSnapshot(const Item& item);
    void removeItems(const QStringList& uids);

    /// Upgrade saved decision references (edit/choice/story) when an unchanged item transitions
    /// from a fast `meta:` digest to a real SHA-256 digest. Returns count of updated decision rows.
    int upgradeMetaDigestDecisions(const QString& uid,
                                   const QString& oldMetaDigest,
                                   const QString& newDigest);

    /// Atomically persist an item's newly computed SHA-256 snapshot and upgrade its `meta:` decisions.
    void persistLazyHashUpgrade(const Item& item, const QString& oldMetaDigest);

    // --- User decisions ---
    void decide(const QString& kind,
                const QString& subject,
                const std::optional<JsonValue>& value,
                const QString& label = {});
    QMap<QPair<QString, QString>, JsonValue> decisions() const;

    // --- Active builds ---
    QMap<QString, JsonObject> active() const;
    void forget(const QString& series);

    // --- Relation graph & external AI proposals ---
    std::vector<RelationEdge> listEdges() const;
    void saveEdge(const QString& src,
                  const QString& dst,
                  const QString& kind = QStringLiteral("sequel"),
                  const QString& note = {},
                  const QString& origin = QStringLiteral("user"));
    void deleteEdge(const QString& src, const QString& dst, const QString& kind = {});

    std::vector<MissingNode> listMissingNodes() const;
    void saveMissingNode(const QString& nodeId,
                         const QString& title,
                         const QString& author = {},
                         const QString& releaseDate = {},
                         const QString& note = {});
    void deleteMissingNode(const QString& nodeId);

    std::vector<AiProposal> listProposals() const;
    void saveProposal(const QString& proposalId,
                      const QString& source,
                      const QString& summary,
                      const JsonValue& payload);
    void deleteProposal(const QString& proposalId);

    // --- Per-work rich metadata ---
    std::optional<WorkMeta> getWorkMeta(const QString& uid) const;
    QMap<QString, WorkMeta> allWorkMeta() const;
    void saveWorkMeta(const QString& uid, const WorkMetaPatch& patch);

    // --- Consistent online backup ---
    void exportBackup(const QString& destPath) const;

private:
    void ensureNotClosed() const;
    void initializeSchema();

    QString path_;
    QString connName_;
    bool closed_ = true;
};

}  // namespace mma::core
