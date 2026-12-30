"""Short SQLite transactions. Each worker opens its own Store."""
import json
from pathlib import Path
import sqlite3

from .core.scanner import Item
from . import diagnostics as diag


def dump(obj):
    return json.dumps(obj, ensure_ascii=False, default=vars, separators=(",", ":"), sort_keys=True)


class Store:
    def __init__(self, path):
        self.path = Path(path)
        self.closed = False
        self.path.parent.mkdir(parents=True, exist_ok=True)
        self.db = sqlite3.connect(path, timeout=10.0)
        self.db.row_factory = sqlite3.Row
        self.db.execute("PRAGMA foreign_keys=ON")
        self.db.execute("PRAGMA busy_timeout=5000")
        try:
            self.db.execute("PRAGMA journal_mode=WAL")
        except sqlite3.OperationalError:
            pass
        version = self.db.execute("PRAGMA user_version").fetchone()[0]
        diag.log.info("Открыта SQLite | schema=%d", version)
        if version > 1:
            self.db.close()
            raise ValueError("База создана более новой версией программы")
        if version == 0:
            self.db.executescript("""
                BEGIN;
                CREATE TABLE settings(name TEXT PRIMARY KEY, value TEXT NOT NULL);
                CREATE TABLE roots(path TEXT PRIMARY KEY, online INTEGER, last_success TEXT);
                CREATE TABLE copies(uid TEXT PRIMARY KEY, snapshot TEXT NOT NULL);
                CREATE TABLE decisions(kind TEXT, subject TEXT, label TEXT, value TEXT,
                    updated TEXT DEFAULT CURRENT_TIMESTAMP, PRIMARY KEY(kind, subject));
                CREATE TABLE versions(id TEXT PRIMARY KEY, series TEXT, plan TEXT,
                    created TEXT DEFAULT CURRENT_TIMESTAMP);
                CREATE TABLE active(series TEXT PRIMARY KEY, destination TEXT UNIQUE,
                    version TEXT REFERENCES versions(id));
                CREATE TABLE jobs(id TEXT PRIMARY KEY, destination TEXT, details TEXT,
                    state TEXT, updated TEXT DEFAULT CURRENT_TIMESTAMP);
                CREATE UNIQUE INDEX running ON jobs(destination)
                    WHERE state NOT IN ('done','reverted');
                CREATE TABLE events(job TEXT REFERENCES jobs(id), action TEXT,
                    created TEXT DEFAULT CURRENT_TIMESTAMP);
                PRAGMA user_version=1;
                COMMIT;
            """)
        self.db.executescript("""
            CREATE TABLE IF NOT EXISTS relation_edges(
                src TEXT NOT NULL,
                dst TEXT NOT NULL,
                kind TEXT NOT NULL,
                note TEXT DEFAULT '',
                origin TEXT DEFAULT 'user',
                updated TEXT DEFAULT CURRENT_TIMESTAMP,
                PRIMARY KEY(src, dst, kind)
            );
            CREATE TABLE IF NOT EXISTS missing_nodes(
                id TEXT PRIMARY KEY,
                title TEXT NOT NULL,
                author TEXT DEFAULT '',
                release_date TEXT DEFAULT '',
                note TEXT DEFAULT '',
                updated TEXT DEFAULT CURRENT_TIMESTAMP
            );
            CREATE TABLE IF NOT EXISTS ai_proposals(
                id TEXT PRIMARY KEY,
                source TEXT NOT NULL,
                summary TEXT DEFAULT '',
                payload TEXT NOT NULL,
                created TEXT DEFAULT CURRENT_TIMESTAMP
            );
            CREATE TABLE IF NOT EXISTS work_meta(
                uid TEXT PRIMARY KEY,
                title_jp TEXT DEFAULT '',
                series TEXT DEFAULT '',
                release_date TEXT DEFAULT '',
                rj_code TEXT DEFAULT '',
                source_url TEXT DEFAULT '',
                note TEXT DEFAULT '',
                tags TEXT DEFAULT '',
                updated TEXT DEFAULT CURRENT_TIMESTAMP
            );
        """)
        cols = {r[1] for r in self.db.execute("PRAGMA table_info(work_meta)")}
        if "tags" not in cols:
            with self.db:
                self.db.execute("ALTER TABLE work_meta ADD COLUMN tags TEXT DEFAULT ''")

    def close(self):
        if not self.closed:
            self.closed = True
            self.db.close()

    def get(self, name, default=None):
        row = self.db.execute("SELECT value FROM settings WHERE name=?", (name,)).fetchone()
        return json.loads(row[0]) if row else default

    def set(self, name, value):
        with self.db:
            self.db.execute("INSERT OR REPLACE INTO settings VALUES(?,?)", (name, dump(value)))
        diag.log.info("Настройки сохранены")

    def items(self):
        return [Item.load(json.loads(row[0])) for row in self.db.execute("SELECT snapshot FROM copies")]

    def save_scan(self, result, check=lambda: None):
        diag.log.info("Начата запись индекса | editions=%d", len(result.items))
        with self.db:
            self.db.execute("DELETE FROM copies")
            for it in result.items:
                check()
                self.db.execute("INSERT INTO copies VALUES (?,?)", (it.uid, dump(it)))
            for path, ok in result.status.items():
                self.db.execute("""INSERT INTO roots VALUES(?,?,CASE WHEN ? THEN CURRENT_TIMESTAMP END)
                    ON CONFLICT(path) DO UPDATE SET online=excluded.online,
                    last_success=COALESCE(excluded.last_success,roots.last_success)""", (path, ok, ok))

        diag.log.info("Индекс сохранён")

    def update_item_snapshot(self, item):
        with self.db:
            self.db.execute("INSERT OR REPLACE INTO copies VALUES (?,?)", (item.uid, dump(item)))

    def remove_items(self, uids):
        uid_list = [u for u in uids if u]
        if not uid_list:
            return
        with self.db:
            for u in uid_list:
                self.db.execute("DELETE FROM copies WHERE uid=?", (u,))
                self.db.execute("DELETE FROM relation_edges WHERE src=? OR dst=?", (u, u))

    def decide(self, kind, subject, value, label=""):
        with self.db:
            if value is None:
                self.db.execute("DELETE FROM decisions WHERE kind=? AND subject=?", (kind, subject))
            else:
                self.db.execute("""INSERT OR REPLACE INTO decisions(kind,subject,value,label)
                    VALUES(?,?,?,?)""", (kind, subject, dump(value), label))

        token = diag.reference(subject) if kind == "alias" else subject[:12]
        action = "отмена" if value is None else "изменение"
        if kind == "choice" and value is not None:
            action = "исключение" if value == "skip" else "издание " + value[0][:12]
        diag.log.info("Решение сохранено | kind=%s id=%s action=%s", kind, token, action)

    def decisions(self):
        return {(r["kind"], r["subject"]): json.loads(r["value"])
                for r in self.db.execute("SELECT * FROM decisions")}

    def active(self):
        return {r["series"]: json.loads(r["plan"]) for r in self.db.execute(
            "SELECT v.* FROM versions v JOIN active a ON a.version=v.id")}

    def forget(self, series):
        with self.db:
            self.db.execute("DELETE FROM active WHERE series=?", (series,))
        diag.log.info("Сборник убран из реестра | series=%s", series[:12])

    # --- Relation Graph & External AI Proposals ---
    def list_edges(self):
        return [dict(r) for r in self.db.execute(
            "SELECT src, dst, kind, note, origin, updated FROM relation_edges ORDER BY rowid")]

    def save_edge(self, src, dst, kind="sequel", note="", origin="user"):
        with self.db:
            self.db.execute(
                """INSERT OR REPLACE INTO relation_edges(src, dst, kind, note, origin, updated)
                   VALUES(?, ?, ?, ?, ?, CURRENT_TIMESTAMP)""",
                (src, dst, kind, note, origin),
            )

    def delete_edge(self, src, dst, kind=None):
        with self.db:
            if kind:
                self.db.execute("DELETE FROM relation_edges WHERE src=? AND dst=? AND kind=?", (src, dst, kind))
            else:
                self.db.execute("DELETE FROM relation_edges WHERE src=? AND dst=?", (src, dst))

    def list_missing_nodes(self):
        return [dict(r) for r in self.db.execute(
            "SELECT id, title, author, release_date, note FROM missing_nodes ORDER BY rowid")]

    def save_missing_node(self, node_id, title, author="", release_date="", note=""):
        with self.db:
            self.db.execute(
                """INSERT OR REPLACE INTO missing_nodes(id, title, author, release_date, note, updated)
                   VALUES(?, ?, ?, ?, ?, CURRENT_TIMESTAMP)""",
                (node_id, title, author, release_date, note),
            )

    def delete_missing_node(self, node_id):
        with self.db:
            self.db.execute("DELETE FROM missing_nodes WHERE id=?", (node_id,))
            self.db.execute("DELETE FROM relation_edges WHERE src=? OR dst=?", (node_id, node_id))

    def list_proposals(self):
        rows = self.db.execute("SELECT id, source, summary, payload, created FROM ai_proposals ORDER BY created DESC").fetchall()
        out = []
        for r in rows:
            item = dict(r)
            item["payload"] = json.loads(item["payload"])
            out.append(item)
        return out

    def save_proposal(self, proposal_id, source, summary, payload):
        with self.db:
            self.db.execute(
                """INSERT OR REPLACE INTO ai_proposals(id, source, summary, payload, created)
                   VALUES(?, ?, ?, ?, CURRENT_TIMESTAMP)""",
                (proposal_id, source, summary, dump(payload)),
            )

    def delete_proposal(self, proposal_id):
        with self.db:
            self.db.execute("DELETE FROM ai_proposals WHERE id=?", (proposal_id,))

    # --- Per-work rich metadata (Japanese title, release date, RJ code, source URL, notes, tags) ---
    def get_work_meta(self, uid):
        row = self.db.execute(
            "SELECT uid, title_jp, series, release_date, rj_code, source_url, note, tags FROM work_meta WHERE uid=?",
            (uid,),
        ).fetchone()
        return dict(row) if row else {}

    def all_work_meta(self):
        return {
            r["uid"]: dict(r)
            for r in self.db.execute(
                "SELECT uid, title_jp, series, release_date, rj_code, source_url, note, tags FROM work_meta"
            )
        }

    def save_work_meta(self, uid, **fields):
        from .core.search import format_tags
        current = self.get_work_meta(uid)
        merged = {
            "title_jp": current.get("title_jp", ""),
            "series": current.get("series", ""),
            "release_date": current.get("release_date", ""),
            "rj_code": current.get("rj_code", ""),
            "source_url": current.get("source_url", ""),
            "note": current.get("note", ""),
            "tags": current.get("tags", ""),
        }
        for k in merged:
            if k in fields and fields[k] is not None:
                if k == "tags":
                    merged[k] = format_tags(fields[k])[:1000]
                else:
                    merged[k] = str(fields[k]).strip()[:500]
        with self.db:
            self.db.execute(
                """INSERT OR REPLACE INTO work_meta
                   (uid, title_jp, series, release_date, rj_code, source_url, note, tags, updated)
                   VALUES (?, ?, ?, ?, ?, ?, ?, ?, CURRENT_TIMESTAMP)""",
                (uid, merged["title_jp"], merged["series"], merged["release_date"],
                 merged["rj_code"], merged["source_url"], merged["note"], merged["tags"]),
            )

    def export_backup(self, dest_path):
        """Safely copy the live SQLite database using SQLite's online backup API."""
        target = Path(dest_path)
        target.parent.mkdir(parents=True, exist_ok=True)
        dst = sqlite3.connect(str(target))
        try:
            self.db.backup(dst)
        finally:
            dst.close()
        diag.log.info("Создана резервная копия базы данных")
