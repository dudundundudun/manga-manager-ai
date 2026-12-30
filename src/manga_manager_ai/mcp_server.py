"""Built-in Model Context Protocol (MCP) stdio server for Antigravity, Codex, Claude, Cursor.

Launch via:
  Manga Manager AI.exe --mcp
  python -m manga_manager_ai --mcp

Reads the local SQLite index and lets external AI agents inspect works/authors,
read the active Builder queue & site-order conflicts, and submit reviewable
relation graphs or verified chapter orders directly into the app.
Never deletes or modifies any manga files on disk.
"""
from collections import Counter
import json
import os
from pathlib import Path
import sys
from uuid import uuid4

from . import VERSION
from .core.authors import apply_effective_items, build_author_display_map
from .core.mcp_clients import build_json_mcp_snippet
from .core.parser import canonical_author_key, key
from .core.relations import ExternalProposal, GraphEdge, GraphNode, has_sequel_cycle, EDGE_KINDS
from .storage import Store

PROTOCOL_VERSION = "2024-11-05"

TOOLS = [
    {
        "name": "list_authors",
        "description": (
            "List all authors/circles in the user's scanned Manga Manager AI library "
            "with folder counts (includes '__none__' for manga folders without an author)."
        ),
        "inputSchema": {"type": "object", "properties": {}, "additionalProperties": False},
    },
    {
        "name": "list_works",
        "description": (
            "List scanned manga folders and archives in the library. "
            "Filter by author name, search query, or only_unassigned=true for folders missing an author."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "author": {"type": "string", "description": "Optional author name or '__none__'"},
                "query": {"type": "string", "description": "Optional smart search query (title, author, #tag, pages, etc.)"},
                "tag": {"type": "string", "description": "Optional tag filter substring"},
                "min_pages": {"type": "integer", "description": "Optional minimum page count"},
                "max_pages": {"type": "integer", "description": "Optional maximum page count"},
                "only_unassigned": {"type": "boolean", "description": "Return only works with no author"},
                "limit": {"type": "integer", "description": "Maximum items to return (default 80, max 200)"},
            },
            "additionalProperties": False,
        },
    },
    {
        "name": "get_relations",
        "description": "Return currently saved chapter relation edges and missing-chapter placeholders.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "author": {"type": "string", "description": "Optional author filter"},
            },
            "additionalProperties": False,
        },
    },
    {
        "name": "propose_relations",
        "description": (
            "Save a proposed AniDB-style relation graph (sequels, extras, alt versions, missing chapters, "
            "and missing author/title fixes) into Manga Manager AI for visual user review. "
            "Does not touch any files on disk until the user clicks Apply in the app."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "source": {"type": "string", "description": "Name of the AI assistant (e.g. 'Antigravity', 'Codex')"},
                "series_title": {"type": "string", "description": "Clean unified series name"},
                "summary": {"type": "string", "description": "Short Russian explanation of where the reading order came from"},
                "author_updates": {
                    "type": "object",
                    "description": "Map of work uid -> discovered author/circle name",
                    "additionalProperties": {"type": "string"},
                },
                "title_updates": {
                    "type": "object",
                    "description": "Map of work uid -> cleaned title",
                    "additionalProperties": {"type": "string"},
                },
                "meta_updates": {
                    "type": "object",
                    "description": "Map of work uid -> {title_jp, series, release_date, rj_code, source_url, note, tags}",
                    "additionalProperties": {"type": "object"},
                },
                "missing": {
                    "type": "array",
                    "description": "Missing chapters not found on disk",
                    "items": {
                        "type": "object",
                        "properties": {
                            "id": {"type": "string"},
                            "title": {"type": "string"},
                            "author": {"type": "string"},
                            "date": {"type": "string"},
                            "note": {"type": "string"},
                        },
                        "required": ["id", "title"],
                    },
                },
                "edges": {
                    "type": "array",
                    "description": "Directed links between works (or missing ids)",
                    "items": {
                        "type": "object",
                        "properties": {
                            "from": {"type": "string", "description": "Source work uid or missing id"},
                            "to": {"type": "string", "description": "Target work uid or missing id"},
                            "kind": {"type": "string", "enum": ["sequel", "extra", "alt", "related"]},
                            "note": {"type": "string"},
                        },
                        "required": ["from", "to", "kind"],
                    },
                },
            },
            "required": ["edges"],
            "additionalProperties": False,
        },
    },
    {
        "name": "get_builder_queue",
        "description": (
            "Return the chapters currently queued in the user's 'Сборка' (Collection Builder) tab "
            "along with any automatic multi-site order findings and detected cross-site conflicts."
        ),
        "inputSchema": {"type": "object", "properties": {}, "additionalProperties": False},
    },
    {
        "name": "propose_builder_order",
        "description": (
            "Submit a verified reading order (single series or separated groups if mixed stories were queued) "
            "directly into the user's 'Сборка' tab with conflict explanations and warnings."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "source": {"type": "string", "description": "Name of the AI assistant (e.g. 'Antigravity', 'Codex')"},
                "summary": {"type": "string", "description": "Short Russian summary explaining the verified reading order"},
                "warnings": {
                    "type": "array",
                    "description": "Plain-Russian warnings about site discrepancies, compilations, or mixed series",
                    "items": {"type": "string"},
                },
                "groups": {
                    "type": "array",
                    "description": "Ordered series groups (1 group for a single series, or multiple if queue had distinct stories)",
                    "items": {
                        "type": "object",
                        "properties": {
                            "title": {"type": "string"},
                            "author": {"type": "string"},
                            "uids": {"type": "array", "items": {"type": "string"}},
                            "note": {"type": "string"},
                        },
                        "required": ["title", "uids"],
                    },
                },
            },
            "required": ["groups"],
            "additionalProperties": False,
        },
    },
]


def default_db_path():
    base = Path(os.environ.get("LOCALAPPDATA") or Path.home()) / "Manga Manager AI"
    return base / "manga_manager_ai.db"


def _effective_items(store):
    return apply_effective_items(store.items(), store.decisions())


def handle_tool_call(db_path, name, args):
    args = args or {}
    store = Store(db_path)
    try:
        items = _effective_items(store)
        if name == "list_authors":
            counts = Counter()
            no_author = 0
            for it in items:
                if it.author:
                    counts[canonical_author_key(it.author)] += 1
                else:
                    no_author += 1
            display_map = build_author_display_map(items)
            authors = []
            if no_author:
                authors.append({"author": "__none__", "label": "Без автора", "count": no_author})
            for ak in sorted(counts):
                authors.append({"author": display_map[ak], "count": counts[ak]})
            return {"total_works": len(items), "authors": authors}

        if name == "list_works":
            from .core.search import SearchFilter, filter_and_sort, item_tags
            author_filter = str(args.get("author") or "").strip()
            query_raw = str(args.get("query") or "").strip()
            tag_filter = str(args.get("tag") or "").strip()
            only_unassigned = bool(args.get("only_unassigned", False))
            min_pages = int(args["min_pages"]) if args.get("min_pages") is not None else None
            max_pages = int(args["max_pages"]) if args.get("max_pages") is not None else None
            limit = max(1, min(int(args.get("limit") or 80), 200))
            if only_unassigned or author_filter == "__none__":
                ak_filter = "__none__"
            elif author_filter:
                ak_filter = canonical_author_key(author_filter)
            else:
                ak_filter = "__all__"
            meta_map = store.all_work_meta()
            flt = SearchFilter(
                query=query_raw,
                author_key=ak_filter,
                min_pages=min_pages,
                max_pages=max_pages,
                include_tags=[tag_filter] if tag_filter else [],
            )
            matched = filter_and_sort(items, flt, meta_map=meta_map)
            out = []
            for it in matched[:limit]:
                meta = meta_map.get(it.uid, {})
                entry = {
                    "uid": it.uid,
                    "folder": Path(it.path).name,
                    "title": it.title,
                    "author": it.author,
                    "number": it.number,
                    "pages": len(it.pages),
                    "lang": it.lang,
                    "is_archive": it.is_archive,
                    "codes": list(it.parsed.codes),
                }
                tags = item_tags(it, meta)
                if tags:
                    entry["tags"] = tags
                for mk in ("title_jp", "series", "release_date", "rj_code", "source_url", "note"):
                    if meta.get(mk):
                        entry[mk] = meta[mk]
                out.append(entry)
            return {"count": len(out), "works": out}

        if name == "get_relations":
            author_filter = str(args.get("author") or "").strip()
            ak_filter = canonical_author_key(author_filter) if author_filter else ""
            valid_uids = {
                it.uid for it in items
                if not ak_filter or (it.author and canonical_author_key(it.author) == ak_filter)
            }
            edges = [
                e for e in store.list_edges()
                if not ak_filter or e["src"] in valid_uids or e["dst"] in valid_uids
            ]
            missing = store.list_missing_nodes()
            return {"edges": edges, "missing": missing}

        if name == "propose_relations":
            by_uid = {it.uid: it for it in items}
            source = str(args.get("source") or "MCP ИИ").strip()[:80]
            missing_map = {}
            missing_nodes = []
            for m in args.get("missing") or []:
                raw_id = str(m.get("id") or f"M{len(missing_nodes) + 1}").strip()
                nid = raw_id if raw_id.startswith("missing:") else f"missing:{uuid4().hex[:8]}"
                missing_map[raw_id] = nid
                missing_nodes.append(GraphNode(
                    id=nid, title=str(m["title"]).strip()[:180],
                    author=str(m.get("author") or "").strip()[:120],
                    date=str(m.get("date") or "").strip()[:32],
                    missing=True, note=str(m.get("note") or "").strip()[:240],
                ))

            def resolve(tok):
                t = str(tok or "").strip()
                if t in by_uid:
                    return t
                return missing_map.get(t)

            edges = []
            seen = set()
            for e in args.get("edges") or []:
                src = resolve(e.get("from"))
                dst = resolve(e.get("to"))
                kind = str(e.get("kind") or "sequel").casefold()
                if kind not in EDGE_KINDS:
                    kind = "related"
                if not src or not dst or src == dst:
                    continue
                if kind == "sequel" and has_sequel_cycle(edges, src, dst):
                    continue
                if (src, dst, kind) not in seen:
                    seen.add((src, dst, kind))
                    edges.append(GraphEdge(src, dst, kind, str(e.get("note") or "").strip()[:180], origin="proposal"))

            author_updates = {
                uid: str(val).strip()[:160]
                for uid, val in (args.get("author_updates") or {}).items()
                if uid in by_uid and str(val).strip()
            }
            title_updates = {
                uid: str(val).strip()[:200]
                for uid, val in (args.get("title_updates") or {}).items()
                if uid in by_uid and str(val).strip()
            }
            meta_updates = {
                uid: dict(val)
                for uid, val in (args.get("meta_updates") or {}).items()
                if uid in by_uid and isinstance(val, dict)
            }
            proposal = ExternalProposal(
                source=source,
                series_title=str(args.get("series_title") or "").strip()[:180],
                summary=str(args.get("summary") or "").strip()[:500],
                edges=edges,
                missing=missing_nodes,
                author_updates=author_updates,
                title_updates=title_updates,
                meta_updates=meta_updates,
            )
            pid = uuid4().hex[:12]
            store.save_proposal(pid, source, proposal.summary or proposal.series_title, proposal.to_payload())
            return {
                "saved": True,
                "proposal_id": pid,
                "edges_count": len(edges),
                "missing_count": len(missing_nodes),
                "author_updates_count": len(author_updates),
                "message": "Предложение сохранено! Откройте вкладку «Связи» в Manga Manager AI, чтобы проверить и применить граф.",
            }

        if name == "get_builder_queue":
            queue_data = store.get("builder_queue") or {}
            queued_uids = list(queue_data.get("uids") or [])
            by_uid = {it.uid: it for it in items}
            meta_map = store.all_work_meta()
            chapters = []
            for idx, uid in enumerate(queued_uids, 1):
                it = by_uid.get(uid)
                if not it:
                    continue
                meta = meta_map.get(uid, {})
                chapters.append({
                    "pos": idx,
                    "uid": it.uid,
                    "folder": Path(it.path).name,
                    "title": it.title,
                    "author": it.author,
                    "pages": len(it.pages),
                    "lang": it.lang,
                    "title_jp": meta.get("title_jp", ""),
                    "series": meta.get("series", ""),
                    "release_date": meta.get("release_date", ""),
                    "rj_code": meta.get("rj_code", ""),
                })
            return {
                "title": queue_data.get("title", ""),
                "author": queue_data.get("author", ""),
                "count": len(chapters),
                "chapters": chapters,
                "latest_site_audit": store.get("builder_order_audit") or None,
            }

        if name == "propose_builder_order":
            by_uid = {it.uid: it for it in items}
            source = str(args.get("source") or "MCP ИИ").strip()[:80]
            summary = str(args.get("summary") or "").strip()[:600]
            warnings = [str(w).strip()[:400] for w in (args.get("warnings") or []) if str(w).strip()][:12]
            groups_out = []
            for grp in args.get("groups") or []:
                if not isinstance(grp, dict):
                    continue
                uids = []
                seen = set()
                for u in grp.get("uids") or []:
                    u_str = str(u).strip()
                    if u_str in by_uid and u_str not in seen:
                        seen.add(u_str)
                        uids.append(u_str)
                if uids:
                    groups_out.append({
                        "title": str(grp.get("title") or by_uid[uids[0]].title).strip()[:180],
                        "author": str(grp.get("author") or by_uid[uids[0]].author or "").strip()[:160],
                        "uids": uids,
                        "note": str(grp.get("note") or "").strip()[:300],
                    })
            if not groups_out:
                raise ValueError("Не найдено ни одного существующего uid из библиотеки в groups.")
            pid = uuid4().hex[:12]
            existing = list(store.get("builder_proposals") or [])
            existing.insert(0, {
                "id": pid,
                "source": source,
                "summary": summary,
                "warnings": warnings,
                "groups": groups_out,
            })
            store.set("builder_proposals", existing[:10])
            return {
                "saved": True,
                "proposal_id": pid,
                "groups_count": len(groups_out),
                "chapters_count": sum(len(g["uids"]) for g in groups_out),
                "message": "Порядок сохранён! В Manga Manager AI на вкладке «Сборка» появится кнопка применения.",
            }

        raise ValueError(f"Unknown tool: {name}")
    finally:
        store.close()


def handle_rpc(db_path, request):
    req_id = request.get("id")
    method = request.get("method", "")
    params = request.get("params") or {}

    if method == "initialize":
        return {
            "jsonrpc": "2.0",
            "id": req_id,
            "result": {
                "protocolVersion": PROTOCOL_VERSION,
                "capabilities": {"tools": {}},
                "serverInfo": {"name": "manga-manager-ai", "version": VERSION},
            },
        }
    if method in ("notifications/initialized", "notifications/cancelled"):
        return None
    if method == "ping":
        return {"jsonrpc": "2.0", "id": req_id, "result": {}}
    if method == "tools/list":
        return {"jsonrpc": "2.0", "id": req_id, "result": {"tools": TOOLS}}
    if method == "tools/call":
        tool_name = params.get("name", "")
        tool_args = params.get("arguments") or {}
        try:
            data = handle_tool_call(db_path, tool_name, tool_args)
            return {
                "jsonrpc": "2.0",
                "id": req_id,
                "result": {
                    "content": [{"type": "text", "text": json.dumps(data, ensure_ascii=False, indent=2)}],
                    "isError": False,
                },
            }
        except Exception as exc:
            return {
                "jsonrpc": "2.0",
                "id": req_id,
                "result": {
                    "content": [{"type": "text", "text": f"Error: {exc}"}],
                    "isError": True,
                },
            }
    if req_id is None:
        return None
    return {"jsonrpc": "2.0", "id": req_id, "error": {"code": -32601, "message": f"Method not found: {method}"}}


def serve_stdio(db_path=None):
    """Run MCP JSON-RPC 2.0 server over stdin/stdout (newline-delimited JSON, UTF-8)."""
    if hasattr(sys.stdin, "reconfigure"):
        sys.stdin.reconfigure(encoding="utf-8", errors="replace")
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    target_db = Path(db_path) if db_path else default_db_path()
    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        try:
            req = json.loads(line)
        except ValueError:
            resp = {"jsonrpc": "2.0", "id": None, "error": {"code": -32700, "message": "Parse error"}}
        else:
            resp = handle_rpc(target_db, req)
        if resp is not None:
            sys.stdout.write(json.dumps(resp, ensure_ascii=False) + "\n")
            sys.stdout.flush()
    return 0


def build_mcp_config_snippet():
    """Return ready-to-paste MCP server JSON snippet for Antigravity / Claude / Cursor."""
    return build_json_mcp_snippet()


if __name__ == "__main__":
    sys.exit(serve_stdio())
