#include "core/storage.hpp"

#include "core/diagnostics.hpp"
#include "core/parser.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QSqlError>
#include <QVariant>

#include <atomic>

namespace mma::core {

namespace {

std::atomic<quint64> gConnCounter{1};

QString nextConnectionName() {
    const quint64 id = gConnCounter.fetch_add(1, std::memory_order_relaxed);
    return QStringLiteral("mma_store_%1").arg(id);
}

[[noreturn]] void throwSqlError(const QString& context, const QSqlError& err) {
    const QString msg = QStringLiteral("%1: %2").arg(context, err.text());
    throw mma::diag::AppError(msg.toStdString(), "OperationalError");
}

void execOrThrow(QSqlDatabase& db, const QString& sql) {
    QSqlQuery q(db);
    if (!q.exec(sql)) {
        throwSqlError(QStringLiteral("SQLite error"), q.lastError());
    }
}

void execPreparedOrThrow(QSqlQuery& q) {
    if (!q.exec()) {
        throwSqlError(QStringLiteral("SQLite error"), q.lastError());
    }
}

int queryIntPragma(QSqlDatabase& db, const QString& pragmaSql) {
    QSqlQuery q(db);
    if (!q.exec(pragmaSql) || !q.next()) {
        throwSqlError(QStringLiteral("PRAGMA failed"), q.lastError());
    }
    return q.value(0).toInt();
}

const QSet<QString>& strippedTagNamespaces() {
    static const QSet<QString> set = {
        QStringLiteral("female"),
        QStringLiteral("male"),
        QStringLiteral("mixed"),
        QStringLiteral("other"),
        QStringLiteral("misc"),
        QStringLiteral("parody"),
        QStringLiteral("character"),
        QStringLiteral("genre"),
        QStringLiteral("theme"),
        QStringLiteral("reclass"),
        QStringLiteral("cosplayer"),
    };
    return set;
}

}  // namespace

QStringList normalizeTags(const QStringList& rawEntries) {
    static const QRegularExpression reSplit(QStringLiteral(R"([,;\n]+)"));
    static const QRegularExpression reSpace(QStringLiteral(R"(\s+)"));

    QStringList parts;
    for (const QString& entry : rawEntries) {
        parts.append(entry.split(reSplit, Qt::SkipEmptyParts));
    }

    QStringList out;
    QSet<QString> seen;
    for (const QString& p : parts) {
        QString cleaned = norm(p);
        cleaned.replace(QLatin1Char('_'), QLatin1Char(' '));
        cleaned.replace(reSpace, QStringLiteral(" "));
        cleaned = stripChars(cleaned, QStringView(u"# "));
        if (cleaned.isEmpty()) {
            continue;
        }
        const qsizetype colon = cleaned.indexOf(QLatin1Char(':'));
        if (colon >= 0) {
            const QString ns = casefold(cleaned.left(colon));
            if (strippedTagNamespaces().contains(ns)) {
                cleaned = cleaned.mid(colon + 1).trimmed();
            }
        }
        if (cleaned.isEmpty()) {
            continue;
        }
        const QString k = casefold(cleaned);
        if (!seen.contains(k)) {
            seen.insert(k);
            out.append(cleaned);
        }
    }
    return out;
}

QStringList normalizeTags(const QString& raw) {
    if (raw.isEmpty()) {
        return {};
    }
    return normalizeTags(QStringList{raw});
}

QString formatTags(const QStringList& rawEntries) {
    return normalizeTags(rawEntries).join(QStringLiteral(", "));
}

QString formatTags(const QString& raw) {
    return normalizeTags(raw).join(QStringLiteral(", "));
}

Store::Store(const QString& dbPath) : path_(dbPath), connName_(nextConnectionName()) {
    const QFileInfo fi(path_);
    if (!fi.exists()) {
        if (!QDir().mkpath(fi.absolutePath())) {
            throw mma::diag::AppError("Cannot create directory for SQLite database", "OSError");
        }
    }

    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connName_);
        db.setDatabaseName(path_);
        db.setConnectOptions(QStringLiteral("QSQLITE_BUSY_TIMEOUT=%1").arg(kDefaultBusyTimeoutMs));
        if (!db.open()) {
            const QSqlError err = db.lastError();
            db = QSqlDatabase();
            QSqlDatabase::removeDatabase(connName_);
            throwSqlError(QStringLiteral("Cannot open SQLite database"), err);
        }
        closed_ = false;
    }

    try {
        QSqlDatabase db = database();
        execOrThrow(db, QStringLiteral("PRAGMA foreign_keys=ON"));
        execOrThrow(db, QStringLiteral("PRAGMA busy_timeout=%1").arg(kDefaultBusyTimeoutMs));

        // Check schema version BEFORE PRAGMA journal_mode=WAL so a newer DB file is never modified!
        const int version = queryIntPragma(db, QStringLiteral("PRAGMA user_version"));
        mma::diag::info(QStringLiteral("Открыта SQLite | schema=%1").arg(version));
        if (version > kCurrentSchemaVersion) {
            close();
            throw mma::diag::AppError("База создана более новой версией программы", "ValueError");
        }

        {
            QSqlQuery walQuery(db);
            walQuery.exec(QStringLiteral("PRAGMA journal_mode=WAL"));
        }

        initializeSchema();
    } catch (...) {
        close();
        throw;
    }
}

Store::~Store() {
    close();
}

void Store::close() {
    if (!closed_) {
        closed_ = true;
        {
            QSqlDatabase db = QSqlDatabase::database(connName_, false);
            if (db.isOpen()) {
                db.close();
            }
        }
        QSqlDatabase::removeDatabase(connName_);
    }
}

void Store::ensureNotClosed() const {
    if (closed_) {
        throw mma::diag::AppError("SQLite database is closed", "ProgrammingError");
    }
}

QSqlDatabase Store::database() const {
    ensureNotClosed();
    return QSqlDatabase::database(connName_, false);
}

QSqlQuery Store::exec(const QString& sql) const {
    QSqlDatabase db = database();
    QSqlQuery q(db);
    if (!q.exec(sql)) {
        throwSqlError(QStringLiteral("SQLite query failed"), q.lastError());
    }
    return q;
}

void Store::inTransaction(const std::function<void()>& fn) {
    QSqlDatabase db = database();
    if (!db.transaction()) {
        throwSqlError(QStringLiteral("Cannot begin SQLite transaction"), db.lastError());
    }
    try {
        fn();
    } catch (...) {
        db.rollback();
        throw;
    }
    if (!db.commit()) {
        const QSqlError err = db.lastError();
        db.rollback();
        throwSqlError(QStringLiteral("Cannot commit SQLite transaction"), err);
    }
}

void Store::initializeSchema() {
    QSqlDatabase db = database();
    const int version = queryIntPragma(db, QStringLiteral("PRAGMA user_version"));

    if (version == 0) {
        inTransaction([&]() {
            static const QStringList coreDdl = {
                QStringLiteral("CREATE TABLE settings(name TEXT PRIMARY KEY, value TEXT NOT NULL)"),
                QStringLiteral("CREATE TABLE roots(path TEXT PRIMARY KEY, online INTEGER, last_success TEXT)"),
                QStringLiteral("CREATE TABLE copies(uid TEXT PRIMARY KEY, snapshot TEXT NOT NULL)"),
                QStringLiteral("CREATE TABLE decisions(kind TEXT, subject TEXT, label TEXT, value TEXT, "
                               "updated TEXT DEFAULT CURRENT_TIMESTAMP, PRIMARY KEY(kind, subject))"),
                QStringLiteral("CREATE TABLE versions(id TEXT PRIMARY KEY, series TEXT, plan TEXT, "
                               "created TEXT DEFAULT CURRENT_TIMESTAMP)"),
                QStringLiteral("CREATE TABLE active(series TEXT PRIMARY KEY, destination TEXT UNIQUE, "
                               "version TEXT REFERENCES versions(id))"),
                QStringLiteral("CREATE TABLE jobs(id TEXT PRIMARY KEY, destination TEXT, details TEXT, "
                               "state TEXT, updated TEXT DEFAULT CURRENT_TIMESTAMP)"),
                QStringLiteral("CREATE UNIQUE INDEX running ON jobs(destination) "
                               "WHERE state NOT IN ('done','reverted')"),
                QStringLiteral("CREATE TABLE events(job TEXT REFERENCES jobs(id), action TEXT, "
                               "created TEXT DEFAULT CURRENT_TIMESTAMP)"),
                QStringLiteral("PRAGMA user_version=1"),
            };
            for (const QString& stmt : coreDdl) {
                execOrThrow(db, stmt);
            }
        });
    }

    inTransaction([&]() {
        static const QStringList auxDdl = {
            QStringLiteral("CREATE TABLE IF NOT EXISTS relation_edges("
                           "src TEXT NOT NULL, "
                           "dst TEXT NOT NULL, "
                           "kind TEXT NOT NULL, "
                           "note TEXT DEFAULT '', "
                           "origin TEXT DEFAULT 'user', "
                           "updated TEXT DEFAULT CURRENT_TIMESTAMP, "
                           "PRIMARY KEY(src, dst, kind))"),
            QStringLiteral("CREATE TABLE IF NOT EXISTS missing_nodes("
                           "id TEXT PRIMARY KEY, "
                           "title TEXT NOT NULL, "
                           "author TEXT DEFAULT '', "
                           "release_date TEXT DEFAULT '', "
                           "note TEXT DEFAULT '', "
                           "updated TEXT DEFAULT CURRENT_TIMESTAMP)"),
            QStringLiteral("CREATE TABLE IF NOT EXISTS ai_proposals("
                           "id TEXT PRIMARY KEY, "
                           "source TEXT NOT NULL, "
                           "summary TEXT DEFAULT '', "
                           "payload TEXT NOT NULL, "
                           "created TEXT DEFAULT CURRENT_TIMESTAMP)"),
            QStringLiteral("CREATE TABLE IF NOT EXISTS work_meta("
                           "uid TEXT PRIMARY KEY, "
                           "title_jp TEXT DEFAULT '', "
                           "series TEXT DEFAULT '', "
                           "release_date TEXT DEFAULT '', "
                           "rj_code TEXT DEFAULT '', "
                           "source_url TEXT DEFAULT '', "
                           "note TEXT DEFAULT '', "
                           "tags TEXT DEFAULT '', "
                           "updated TEXT DEFAULT CURRENT_TIMESTAMP)"),
        };
        for (const QString& stmt : auxDdl) {
            execOrThrow(db, stmt);
        }
    });

    const QStringList cols = columnNames(QStringLiteral("work_meta"));
    if (!cols.contains(QStringLiteral("tags"))) {
        inTransaction([&]() {
            execOrThrow(db, QStringLiteral("ALTER TABLE work_meta ADD COLUMN tags TEXT DEFAULT ''"));
        });
    }
}

int Store::schemaVersion() const {
    QSqlDatabase db = database();
    return queryIntPragma(db, QStringLiteral("PRAGMA user_version"));
}

QString Store::journalMode() const {
    QSqlQuery q = exec(QStringLiteral("PRAGMA journal_mode"));
    return q.next() ? q.value(0).toString().toLower() : QString();
}

bool Store::foreignKeysEnabled() const {
    QSqlDatabase db = database();
    return queryIntPragma(db, QStringLiteral("PRAGMA foreign_keys")) == 1;
}

int Store::busyTimeoutMs() const {
    QSqlDatabase db = database();
    return queryIntPragma(db, QStringLiteral("PRAGMA busy_timeout"));
}

QStringList Store::tableNames() const {
    QSqlQuery q = exec(QStringLiteral(
        "SELECT name FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%' ORDER BY name"));
    QStringList out;
    while (q.next()) {
        out.append(q.value(0).toString());
    }
    return out;
}

QStringList Store::indexNames() const {
    QSqlQuery q = exec(QStringLiteral(
        "SELECT name FROM sqlite_master WHERE type='index' AND name NOT LIKE 'sqlite_%' ORDER BY name"));
    QStringList out;
    while (q.next()) {
        out.append(q.value(0).toString());
    }
    return out;
}

QStringList Store::columnNames(const QString& table) const {
    QSqlQuery q = exec(QStringLiteral("PRAGMA table_info(%1)").arg(table));
    QStringList out;
    while (q.next()) {
        out.append(q.value(1).toString());
    }
    return out;
}

// --- Settings ---

std::optional<JsonValue> Store::get(const QString& name) const {
    QSqlDatabase db = database();
    QSqlQuery q(db);
    q.prepare(QStringLiteral("SELECT value FROM settings WHERE name=?"));
    q.addBindValue(name);
    execPreparedOrThrow(q);
    if (!q.next()) {
        return std::nullopt;
    }
    QString err;
    auto parsed = parseJson(q.value(0).toString(), &err);
    if (!parsed) {
        throw mma::diag::AppError(("Invalid JSON in settings: " + err).toStdString(), "ValueError");
    }
    return parsed;
}

JsonValue Store::getOr(const QString& name, const JsonValue& defaultValue) const {
    if (auto val = get(name)) {
        return *val;
    }
    return defaultValue;
}

void Store::set(const QString& name, const JsonValue& value) {
    const QString serialized = dumpJson(value);
    inTransaction([&]() {
        QSqlDatabase db = database();
        QSqlQuery q(db);
        q.prepare(QStringLiteral("INSERT OR REPLACE INTO settings(name, value) VALUES(?, ?)"));
        q.addBindValue(name);
        q.addBindValue(serialized);
        execPreparedOrThrow(q);
    });
    mma::diag::info(QStringLiteral("Настройки сохранены"));
}

// --- Snapshots & Roots ---

std::vector<Item> Store::items() const {
    QSqlQuery q = exec(QStringLiteral("SELECT snapshot FROM copies"));
    std::vector<Item> out;
    while (q.next()) {
        QString err;
        auto item = itemFromJsonBytes(q.value(0).toString().toUtf8(), &err);
        if (!item) {
            throw mma::diag::AppError(("Invalid Item JSON in copies: " + err).toStdString(), "ValueError");
        }
        out.push_back(std::move(*item));
    }
    return out;
}

std::vector<RootStatus> Store::roots() const {
    QSqlQuery q = exec(QStringLiteral("SELECT path, online, last_success FROM roots ORDER BY path"));
    std::vector<RootStatus> out;
    while (q.next()) {
        RootStatus r;
        r.path = q.value(0).toString();
        r.online = q.value(1).toInt() != 0;
        r.lastSuccess = q.value(2).toString();
        out.push_back(std::move(r));
    }
    return out;
}

void Store::saveScan(const ScanReport& result, const std::function<void()>& check) {
    mma::diag::info(QStringLiteral("Начата запись индекса | editions=%1").arg(result.items.size()));
    inTransaction([&]() {
        QSqlDatabase db = database();
        // Monitored downloads have their own reconciliation pass. A normal
        // scan may finish while a new download is already being committed.
        execOrThrow(db, QStringLiteral("DELETE FROM copies WHERE CASE WHEN json_valid(snapshot) "
                                       "THEN json_type(snapshot,'$.xml.harvester_id') IS NULL "
                                       "AND json_type(snapshot,'$.xml.miko_original') IS NULL ELSE 1 END"));

        QSqlQuery insCopy(db);
        insCopy.prepare(QStringLiteral("INSERT OR REPLACE INTO copies(uid, snapshot) VALUES (?, ?)"));
        for (const Item& it : result.items) {
            if (check) {
                check();
            }
            insCopy.addBindValue(it.uid);
            insCopy.addBindValue(dumpJson(JsonValue(itemToJson(it))));
            execPreparedOrThrow(insCopy);
        }

        QSqlQuery insRoot(db);
        insRoot.prepare(QStringLiteral(
            "INSERT INTO roots(path, online, last_success) "
            "VALUES(?, ?, CASE WHEN ? THEN CURRENT_TIMESTAMP END) "
            "ON CONFLICT(path) DO UPDATE SET online=excluded.online, "
            "last_success=COALESCE(excluded.last_success, roots.last_success)"));
        for (auto it = result.status.constBegin(); it != result.status.constEnd(); ++it) {
            if (check) {
                check();
            }
            const int okInt = it.value() ? 1 : 0;
            insRoot.addBindValue(it.key());
            insRoot.addBindValue(okInt);
            insRoot.addBindValue(okInt);
            execPreparedOrThrow(insRoot);
        }

        // Atomically upgrade decision digests for unchanged items moving from fast meta: -> SHA-256
        for (const DigestUpgrade& up : result.digestUpgrades) {
            if (!up.oldMetaDigest.startsWith(QStringLiteral("meta:")) ||
                up.newDigest.startsWith(QStringLiteral("meta:")) ||
                up.newDigest.isEmpty()) {
                continue;
            }
            QSqlQuery sel(db);
            sel.prepare(QStringLiteral("SELECT kind, subject, value FROM decisions WHERE kind IN ('edit','choice','story')"));
            execPreparedOrThrow(sel);
            struct PendingUpdate {
                QString kind;
                QString subject;
                QString newValue;
            };
            std::vector<PendingUpdate> updates;
            while (sel.next()) {
                const QString kind = sel.value(0).toString();
                const QString subject = sel.value(1).toString();
                auto parsed = parseJson(sel.value(2).toString());
                if (!parsed) {
                    continue;
                }
                bool changed = false;
                if (kind == QLatin1String("edit") && subject == up.uid && parsed->isObject()) {
                    JsonObject obj = parsed->asObject();
                    if (obj.value(QStringLiteral("digest")).toString() == up.oldMetaDigest) {
                        obj.insert(QStringLiteral("digest"), up.newDigest);
                        *parsed = JsonValue(std::move(obj));
                        changed = true;
                    }
                } else if (kind == QLatin1String("choice") && parsed->isArray()) {
                    JsonArray arr = parsed->asArray();
                    if (arr.size() == 2 && arr[0].toString() == up.uid &&
                        arr[1].toString() == up.oldMetaDigest) {
                        arr[1] = JsonValue(up.newDigest);
                        *parsed = JsonValue(std::move(arr));
                        changed = true;
                    }
                } else if (kind == QLatin1String("story") && parsed->isObject()) {
                    JsonObject obj = parsed->asObject();
                    if (JsonValue* entriesVal = obj.find(QStringLiteral("entries"));
                        entriesVal != nullptr && entriesVal->isArray()) {
                        JsonArray entries = entriesVal->asArray();
                        for (JsonValue& entryVal : entries) {
                            if (entryVal.isArray()) {
                                JsonArray pair = entryVal.asArray();
                                if (pair.size() == 2 && pair[0].toString() == up.uid &&
                                    pair[1].toString() == up.oldMetaDigest) {
                                    pair[1] = JsonValue(up.newDigest);
                                    entryVal = JsonValue(std::move(pair));
                                    changed = true;
                                }
                            }
                        }
                        if (changed) {
                            obj.insert(QStringLiteral("entries"), std::move(entries));
                            *parsed = JsonValue(std::move(obj));
                        }
                    }
                }
                if (changed) {
                    updates.push_back({kind, subject, dumpJson(*parsed)});
                }
            }
            if (!updates.empty()) {
                QSqlQuery upd(db);
                upd.prepare(QStringLiteral(
                    "UPDATE decisions SET value=?, updated=CURRENT_TIMESTAMP WHERE kind=? AND subject=?"));
                for (const PendingUpdate& u : updates) {
                    upd.addBindValue(u.newValue);
                    upd.addBindValue(u.kind);
                    upd.addBindValue(u.subject);
                    execPreparedOrThrow(upd);
                }
            }
        }
    });
    mma::diag::info(QStringLiteral("Индекс сохранён"));
}

void Store::updateItemSnapshot(const Item& item) {
    const QString serialized = dumpJson(JsonValue(itemToJson(item)));
    inTransaction([&]() {
        QSqlDatabase db = database();
        QSqlQuery q(db);
        q.prepare(QStringLiteral("INSERT OR REPLACE INTO copies(uid, snapshot) VALUES (?, ?)"));
        q.addBindValue(item.uid);
        q.addBindValue(serialized);
        execPreparedOrThrow(q);
    });
}

void Store::removeItems(const QStringList& uids) {
    QStringList filtered;
    for (const QString& u : uids) {
        if (!u.isEmpty()) {
            filtered.append(u);
        }
    }
    if (filtered.isEmpty()) {
        return;
    }
    inTransaction([&]() {
        QSqlDatabase db = database();
        QSqlQuery delCopy(db);
        delCopy.prepare(QStringLiteral("DELETE FROM copies WHERE uid=?"));
        QSqlQuery delEdges(db);
        delEdges.prepare(QStringLiteral("DELETE FROM relation_edges WHERE src=? OR dst=?"));
        for (const QString& u : filtered) {
            delCopy.addBindValue(u);
            execPreparedOrThrow(delCopy);
            delEdges.addBindValue(u);
            delEdges.addBindValue(u);
            execPreparedOrThrow(delEdges);
        }
    });
}

int Store::upgradeMetaDigestDecisions(const QString& uid,
                                      const QString& oldMetaDigest,
                                      const QString& newDigest) {
    if (uid.isEmpty() || !oldMetaDigest.startsWith(QStringLiteral("meta:")) ||
        newDigest.isEmpty() || newDigest.startsWith(QStringLiteral("meta:"))) {
        return 0;
    }
    int updatedCount = 0;
    inTransaction([&]() {
        QSqlDatabase db = database();
        QSqlQuery sel(db);
        sel.prepare(QStringLiteral("SELECT kind, subject, value FROM decisions WHERE kind IN ('edit','choice','story')"));
        execPreparedOrThrow(sel);
        struct PendingUpdate {
            QString kind;
            QString subject;
            QString newValue;
        };
        std::vector<PendingUpdate> updates;
        while (sel.next()) {
            const QString kind = sel.value(0).toString();
            const QString subject = sel.value(1).toString();
            auto parsed = parseJson(sel.value(2).toString());
            if (!parsed) {
                continue;
            }
            bool changed = false;
            if (kind == QLatin1String("edit") && subject == uid && parsed->isObject()) {
                JsonObject obj = parsed->asObject();
                if (obj.value(QStringLiteral("digest")).toString() == oldMetaDigest) {
                    obj.insert(QStringLiteral("digest"), newDigest);
                    *parsed = JsonValue(std::move(obj));
                    changed = true;
                }
            } else if (kind == QLatin1String("choice") && parsed->isArray()) {
                JsonArray arr = parsed->asArray();
                if (arr.size() == 2 && arr[0].toString() == uid && arr[1].toString() == oldMetaDigest) {
                    arr[1] = JsonValue(newDigest);
                    *parsed = JsonValue(std::move(arr));
                    changed = true;
                }
            } else if (kind == QLatin1String("story") && parsed->isObject()) {
                JsonObject obj = parsed->asObject();
                if (JsonValue* entriesVal = obj.find(QStringLiteral("entries"));
                    entriesVal != nullptr && entriesVal->isArray()) {
                    JsonArray entries = entriesVal->asArray();
                    for (JsonValue& entryVal : entries) {
                        if (entryVal.isArray()) {
                            JsonArray pair = entryVal.asArray();
                            if (pair.size() == 2 && pair[0].toString() == uid &&
                                pair[1].toString() == oldMetaDigest) {
                                pair[1] = JsonValue(newDigest);
                                entryVal = JsonValue(std::move(pair));
                                changed = true;
                            }
                        }
                    }
                    if (changed) {
                        obj.insert(QStringLiteral("entries"), std::move(entries));
                        *parsed = JsonValue(std::move(obj));
                    }
                }
            }
            if (changed) {
                updates.push_back({kind, subject, dumpJson(*parsed)});
            }
        }
        if (!updates.empty()) {
            QSqlQuery upd(db);
            upd.prepare(QStringLiteral(
                "UPDATE decisions SET value=?, updated=CURRENT_TIMESTAMP WHERE kind=? AND subject=?"));
            for (const PendingUpdate& u : updates) {
                upd.addBindValue(u.newValue);
                upd.addBindValue(u.kind);
                upd.addBindValue(u.subject);
                execPreparedOrThrow(upd);
                ++updatedCount;
            }
        }
    });
    return updatedCount;
}

void Store::persistLazyHashUpgrade(const Item& item, const QString& oldMetaDigest) {
    const QString serialized = dumpJson(JsonValue(itemToJson(item)));
    inTransaction([&]() {
        QSqlDatabase db = database();
        QSqlQuery q(db);
        q.prepare(QStringLiteral("INSERT OR REPLACE INTO copies(uid, snapshot) VALUES (?, ?)"));
        q.addBindValue(item.uid);
        q.addBindValue(serialized);
        execPreparedOrThrow(q);
    });
    upgradeMetaDigestDecisions(item.uid, oldMetaDigest, item.digest);
}

// --- Decisions ---

void Store::decide(const QString& kind,
                   const QString& subject,
                   const std::optional<JsonValue>& value,
                   const QString& label) {
    const bool deleting = !value.has_value() || value->isNull();
    inTransaction([&]() {
        QSqlDatabase db = database();
        QSqlQuery q(db);
        if (deleting) {
            q.prepare(QStringLiteral("DELETE FROM decisions WHERE kind=? AND subject=?"));
            q.addBindValue(kind);
            q.addBindValue(subject);
        } else {
            q.prepare(QStringLiteral(
                "INSERT OR REPLACE INTO decisions(kind, subject, value, label) VALUES(?, ?, ?, ?)"));
            q.addBindValue(kind);
            q.addBindValue(subject);
            q.addBindValue(dumpJson(*value));
            q.addBindValue(label);
        }
        execPreparedOrThrow(q);
    });

    const QString token =
        (kind == QLatin1String("alias")) ? mma::diag::reference(subject) : subject.left(12);
    QString action = deleting ? QStringLiteral("отмена") : QStringLiteral("изменение");
    if (kind == QLatin1String("choice") && !deleting) {
        if (value->isString() && value->toString() == QLatin1String("skip")) {
            action = QStringLiteral("исключение");
        } else if (value->isArray() && !value->asArray().empty()) {
            action = QStringLiteral("издание ") + value->asArray().front().toString().left(12);
        }
    }
    mma::diag::info(QStringLiteral("Решение сохранено | kind=%1 id=%2 action=%3").arg(kind, token, action));
}

QMap<QPair<QString, QString>, JsonValue> Store::decisions() const {
    QSqlQuery q = exec(QStringLiteral("SELECT kind, subject, value FROM decisions"));
    QMap<QPair<QString, QString>, JsonValue> out;
    while (q.next()) {
        QString err;
        auto val = parseJson(q.value(2).toString(), &err);
        if (!val) {
            throw mma::diag::AppError(("Invalid JSON in decisions: " + err).toStdString(), "ValueError");
        }
        out.insert({q.value(0).toString(), q.value(1).toString()}, std::move(*val));
    }
    return out;
}

// --- Active builds ---

QMap<QString, JsonObject> Store::active() const {
    QSqlQuery q = exec(QStringLiteral(
        "SELECT v.series, v.plan FROM versions v JOIN active a ON a.version=v.id"));
    QMap<QString, JsonObject> out;
    while (q.next()) {
        QString err;
        auto val = parseJson(q.value(1).toString(), &err);
        if (!val || !val->isObject()) {
            throw mma::diag::AppError(("Invalid JSON in versions.plan: " + err).toStdString(), "ValueError");
        }
        out.insert(q.value(0).toString(), std::move(*val).asObject());
    }
    return out;
}

void Store::forget(const QString& series) {
    inTransaction([&]() {
        QSqlDatabase db = database();
        QSqlQuery q(db);
        q.prepare(QStringLiteral("DELETE FROM active WHERE series=?"));
        q.addBindValue(series);
        execPreparedOrThrow(q);
    });
    mma::diag::info(QStringLiteral("Сборник убран из реестра | series=%1").arg(series.left(12)));
}

// --- Relation graph & proposals ---

std::vector<RelationEdge> Store::listEdges() const {
    QSqlQuery q = exec(QStringLiteral(
        "SELECT src, dst, kind, note, origin, updated FROM relation_edges ORDER BY rowid"));
    std::vector<RelationEdge> out;
    while (q.next()) {
        RelationEdge e;
        e.src = q.value(0).toString();
        e.dst = q.value(1).toString();
        e.kind = q.value(2).toString();
        e.note = q.value(3).toString();
        e.origin = q.value(4).toString();
        e.updated = q.value(5).toString();
        out.push_back(std::move(e));
    }
    return out;
}

void Store::saveEdge(const QString& src,
                     const QString& dst,
                     const QString& kind,
                     const QString& note,
                     const QString& origin) {
    inTransaction([&]() {
        QSqlDatabase db = database();
        QSqlQuery q(db);
        q.prepare(QStringLiteral(
            "INSERT OR REPLACE INTO relation_edges(src, dst, kind, note, origin, updated) "
            "VALUES(?, ?, ?, ?, ?, CURRENT_TIMESTAMP)"));
        q.addBindValue(src);
        q.addBindValue(dst);
        q.addBindValue(kind);
        q.addBindValue(note);
        q.addBindValue(origin);
        execPreparedOrThrow(q);
    });
}

void Store::deleteEdge(const QString& src, const QString& dst, const QString& kind) {
    inTransaction([&]() {
        QSqlDatabase db = database();
        QSqlQuery q(db);
        if (!kind.isEmpty()) {
            q.prepare(QStringLiteral("DELETE FROM relation_edges WHERE src=? AND dst=? AND kind=?"));
            q.addBindValue(src);
            q.addBindValue(dst);
            q.addBindValue(kind);
        } else {
            q.prepare(QStringLiteral("DELETE FROM relation_edges WHERE src=? AND dst=?"));
            q.addBindValue(src);
            q.addBindValue(dst);
        }
        execPreparedOrThrow(q);
    });
}

std::vector<MissingNode> Store::listMissingNodes() const {
    QSqlQuery q = exec(QStringLiteral(
        "SELECT id, title, author, release_date, note FROM missing_nodes ORDER BY rowid"));
    std::vector<MissingNode> out;
    while (q.next()) {
        MissingNode m;
        m.id = q.value(0).toString();
        m.title = q.value(1).toString();
        m.author = q.value(2).toString();
        m.releaseDate = q.value(3).toString();
        m.note = q.value(4).toString();
        out.push_back(std::move(m));
    }
    return out;
}

void Store::saveMissingNode(const QString& nodeId,
                            const QString& title,
                            const QString& author,
                            const QString& releaseDate,
                            const QString& note) {
    inTransaction([&]() {
        QSqlDatabase db = database();
        QSqlQuery q(db);
        q.prepare(QStringLiteral(
            "INSERT OR REPLACE INTO missing_nodes(id, title, author, release_date, note, updated) "
            "VALUES(?, ?, ?, ?, ?, CURRENT_TIMESTAMP)"));
        q.addBindValue(nodeId);
        q.addBindValue(title);
        q.addBindValue(author);
        q.addBindValue(releaseDate);
        q.addBindValue(note);
        execPreparedOrThrow(q);
    });
}

void Store::deleteMissingNode(const QString& nodeId) {
    inTransaction([&]() {
        QSqlDatabase db = database();
        QSqlQuery q1(db);
        q1.prepare(QStringLiteral("DELETE FROM missing_nodes WHERE id=?"));
        q1.addBindValue(nodeId);
        execPreparedOrThrow(q1);

        QSqlQuery q2(db);
        q2.prepare(QStringLiteral("DELETE FROM relation_edges WHERE src=? OR dst=?"));
        q2.addBindValue(nodeId);
        q2.addBindValue(nodeId);
        execPreparedOrThrow(q2);
    });
}

std::vector<AiProposal> Store::listProposals() const {
    QSqlQuery q = exec(QStringLiteral(
        "SELECT id, source, summary, payload, created FROM ai_proposals ORDER BY created DESC"));
    std::vector<AiProposal> out;
    while (q.next()) {
        QString err;
        auto payload = parseJson(q.value(3).toString(), &err);
        if (!payload) {
            throw mma::diag::AppError(("Invalid JSON in ai_proposals: " + err).toStdString(), "ValueError");
        }
        AiProposal p;
        p.id = q.value(0).toString();
        p.source = q.value(1).toString();
        p.summary = q.value(2).toString();
        p.payload = std::move(*payload);
        p.created = q.value(4).toString();
        out.push_back(std::move(p));
    }
    return out;
}

void Store::saveProposal(const QString& proposalId,
                         const QString& source,
                         const QString& summary,
                         const JsonValue& payload) {
    const QString serialized = dumpJson(payload);
    inTransaction([&]() {
        QSqlDatabase db = database();
        QSqlQuery q(db);
        q.prepare(QStringLiteral(
            "INSERT OR REPLACE INTO ai_proposals(id, source, summary, payload, created) "
            "VALUES(?, ?, ?, ?, CURRENT_TIMESTAMP)"));
        q.addBindValue(proposalId);
        q.addBindValue(source);
        q.addBindValue(summary);
        q.addBindValue(serialized);
        execPreparedOrThrow(q);
    });
}

void Store::deleteProposal(const QString& proposalId) {
    inTransaction([&]() {
        QSqlDatabase db = database();
        QSqlQuery q(db);
        q.prepare(QStringLiteral("DELETE FROM ai_proposals WHERE id=?"));
        q.addBindValue(proposalId);
        execPreparedOrThrow(q);
    });
}

// --- Work metadata ---

std::optional<WorkMeta> Store::getWorkMeta(const QString& uid) const {
    QSqlDatabase db = database();
    QSqlQuery q(db);
    q.prepare(QStringLiteral(
        "SELECT uid, title_jp, series, release_date, rj_code, source_url, note, tags "
        "FROM work_meta WHERE uid=?"));
    q.addBindValue(uid);
    execPreparedOrThrow(q);
    if (!q.next()) {
        return std::nullopt;
    }
    WorkMeta m;
    m.uid = q.value(0).toString();
    m.titleJp = q.value(1).toString();
    m.series = q.value(2).toString();
    m.releaseDate = q.value(3).toString();
    m.rjCode = q.value(4).toString();
    m.sourceUrl = q.value(5).toString();
    m.note = q.value(6).toString();
    m.tags = q.value(7).toString();
    return m;
}

QMap<QString, WorkMeta> Store::allWorkMeta() const {
    QSqlQuery q = exec(QStringLiteral(
        "SELECT uid, title_jp, series, release_date, rj_code, source_url, note, tags FROM work_meta"));
    QMap<QString, WorkMeta> out;
    while (q.next()) {
        WorkMeta m;
        m.uid = q.value(0).toString();
        m.titleJp = q.value(1).toString();
        m.series = q.value(2).toString();
        m.releaseDate = q.value(3).toString();
        m.rjCode = q.value(4).toString();
        m.sourceUrl = q.value(5).toString();
        m.note = q.value(6).toString();
        m.tags = q.value(7).toString();
        out.insert(m.uid, std::move(m));
    }
    return out;
}

void Store::saveWorkMeta(const QString& uid, const WorkMetaPatch& patch) {
    WorkMeta merged = getWorkMeta(uid).value_or(WorkMeta{});
    merged.uid = uid;
    if (patch.titleJp) merged.titleJp = patch.titleJp->trimmed().left(500);
    if (patch.series) merged.series = patch.series->trimmed().left(500);
    if (patch.releaseDate) merged.releaseDate = patch.releaseDate->trimmed().left(500);
    if (patch.rjCode) merged.rjCode = patch.rjCode->trimmed().left(500);
    if (patch.sourceUrl) merged.sourceUrl = patch.sourceUrl->trimmed().left(500);
    if (patch.note) merged.note = patch.note->trimmed().left(500);
    if (patch.tagsList) {
        merged.tags = formatTags(*patch.tagsList).left(1000);
    } else if (patch.tags) {
        merged.tags = formatTags(*patch.tags).left(1000);
    }

    inTransaction([&]() {
        QSqlDatabase db = database();
        QSqlQuery q(db);
        q.prepare(QStringLiteral(
            "INSERT OR REPLACE INTO work_meta "
            "(uid, title_jp, series, release_date, rj_code, source_url, note, tags, updated) "
            "VALUES (?, ?, ?, ?, ?, ?, ?, ?, CURRENT_TIMESTAMP)"));
        q.addBindValue(uid);
        q.addBindValue(merged.titleJp);
        q.addBindValue(merged.series);
        q.addBindValue(merged.releaseDate);
        q.addBindValue(merged.rjCode);
        q.addBindValue(merged.sourceUrl);
        q.addBindValue(merged.note);
        q.addBindValue(merged.tags);
        execPreparedOrThrow(q);
    });
}

void Store::exportBackup(const QString& destPath) const {
    const QFileInfo fi(destPath);
    if (!QDir().mkpath(fi.absolutePath())) {
        throw mma::diag::AppError("Cannot create backup target directory", "OSError");
    }
    if (QFile::exists(destPath)) {
        if (!QFile::remove(destPath)) {
            throw mma::diag::AppError("Cannot replace existing backup target", "OSError");
        }
    }
    QSqlDatabase db = database();
    QSqlQuery q(db);
    q.prepare(QStringLiteral("VACUUM INTO ?"));
    q.addBindValue(QDir::toNativeSeparators(fi.absoluteFilePath()));
    execPreparedOrThrow(q);
    mma::diag::info(QStringLiteral("Создана резервная копия базы данных"));
}

}  // namespace mma::core
