"""Chapter relation graph (AniDB-style) & universal External AI JSON exchange."""
from collections import defaultdict, deque
from dataclasses import dataclass, field
import json
from pathlib import Path
from uuid import uuid4

from .ai_cluster import extract_json_object
from .parser import canonical_author_key, natural

EDGE_KINDS = {
    "sequel": "продолжение",
    "extra": "бонус / экстра",
    "alt": "другая версия",
    "related": "связано",
}


@dataclass
class GraphNode:
    id: str
    title: str
    author: str = ""
    pages: int = 0
    lang: str = ""
    badge: str = ""
    date: str = ""
    missing: bool = False
    item: object = None          # scanner.Item if local, else None
    note: str = ""


@dataclass
class GraphEdge:
    src: str
    dst: str
    kind: str = "sequel"         # sequel | extra | alt | related
    note: str = ""
    origin: str = "user"         # auto | user | ai | proposal


@dataclass
class RelationGraph:
    nodes: dict[str, GraphNode] = field(default_factory=dict)
    edges: list[GraphEdge] = field(default_factory=list)


@dataclass
class ExternalProposal:
    source: str
    series_title: str = ""
    summary: str = ""
    edges: list[GraphEdge] = field(default_factory=list)
    missing: list[GraphNode] = field(default_factory=list)
    author_updates: dict[str, str] = field(default_factory=dict)   # uid -> author
    title_updates: dict[str, str] = field(default_factory=dict)    # uid -> title
    meta_updates: dict[str, dict] = field(default_factory=dict)    # uid -> {title_jp, release_date, ...}

    def to_payload(self):
        return {
            "series_title": self.series_title,
            "summary": self.summary,
            "edges": [{"src": e.src, "dst": e.dst, "kind": e.kind, "note": e.note} for e in self.edges],
            "missing": [
                {"id": m.id, "title": m.title, "author": m.author, "date": m.date, "note": m.note}
                for m in self.missing
            ],
            "author_updates": dict(self.author_updates),
            "title_updates": dict(self.title_updates),
            "meta_updates": dict(self.meta_updates),
        }

    @classmethod
    def from_payload(cls, source, payload):
        edges = [
            GraphEdge(e["src"], e["dst"], e.get("kind", "sequel"), e.get("note", ""), origin="proposal")
            for e in payload.get("edges", [])
            if e.get("src") and e.get("dst") and e["src"] != e["dst"]
        ]
        missing = [
            GraphNode(
                id=m["id"], title=m["title"], author=m.get("author", ""),
                date=m.get("date", ""), missing=True, badge="Нет на диске", note=m.get("note", ""),
            )
            for m in payload.get("missing", [])
            if m.get("id") and m.get("title")
        ]
        return cls(
            source=source,
            series_title=str(payload.get("series_title") or "").strip(),
            summary=str(payload.get("summary") or "").strip(),
            edges=edges,
            missing=missing,
            author_updates=dict(payload.get("author_updates") or {}),
            title_updates=dict(payload.get("title_updates") or {}),
            meta_updates=dict(payload.get("meta_updates") or {}),
        )


def _node_from_item(it):
    folder_name = Path(it.path).stem if it.is_archive else Path(it.path).name
    label = it.title if it.title and it.title.casefold() != folder_name.casefold() else folder_name
    if it.number and it.number not in label:
        label = f"{label} · {it.number}"
    badge = f"Глава {it.number}" if it.number else ("Архив" if it.is_archive else "Манга")
    return GraphNode(
        id=it.uid,
        title=label,
        author=it.author,
        pages=len(it.pages),
        lang=it.lang,
        badge=badge,
        missing=False,
        item=it,
    )


def build_graph(items, series_list, saved_edges, missing_nodes, *, author_key=None, proposal=None):
    """Build combined visual graph from auto-detected series + saved user/AI edges + optional preview proposal."""
    filtered_items = []
    for it in items:
        if author_key == "__none__":
            if it.author:
                continue
        elif author_key and author_key != "__all__":
            if not it.author or canonical_author_key(it.author) != author_key:
                continue
        filtered_items.append(it)

    graph = RelationGraph()
    for it in sorted(filtered_items, key=lambda x: natural(x.path)):
        graph.nodes[it.uid] = _node_from_item(it)

    # Add saved missing placeholders relevant to selected author or connected to visible nodes
    saved_edge_pairs = {(e["src"], e["dst"], e["kind"]) for e in saved_edges}
    visible_ids = set(graph.nodes)
    for m in missing_nodes:
        m_ak = canonical_author_key(m.get("author", "")) if m.get("author") else ""
        connected = any(e["src"] == m["id"] or e["dst"] == m["id"] for e in saved_edges
                        if e["src"] in visible_ids or e["dst"] in visible_ids)
        if not author_key or author_key == "__all__" or connected or (m_ak and m_ak == author_key):
            graph.nodes[m["id"]] = GraphNode(
                id=m["id"], title=m["title"], author=m.get("author", ""),
                date=m.get("release_date", ""), missing=True,
                badge="Нет на диске", note=m.get("note", ""),
            )

    if proposal:
        for m in proposal.missing:
            graph.nodes.setdefault(m.id, m)

    # 1) Auto edges from detected multi-chapter series (unless overridden by saved edges)
    seen_edges = set()
    for s in series_list:
        if s.hidden:
            continue
        prev_uid = None
        for slot in s.slots:
            if slot.excluded:
                continue
            main_it = slot.selected or slot.options[0]
            if main_it.uid not in graph.nodes:
                continue
            if prev_uid and prev_uid != main_it.uid:
                key_pair = (prev_uid, main_it.uid, "sequel")
                if key_pair not in saved_edge_pairs and (main_it.uid, prev_uid, "sequel") not in saved_edge_pairs:
                    graph.edges.append(GraphEdge(prev_uid, main_it.uid, "sequel", "Авто", origin="auto"))
                    seen_edges.add(key_pair)
            # Alternative translations / editions of the same slot branch off as "alt"
            for opt in slot.options:
                if opt.uid != main_it.uid and opt.uid in graph.nodes:
                    alt_key = (main_it.uid, opt.uid, "alt")
                    if alt_key not in saved_edge_pairs and alt_key not in seen_edges:
                        graph.edges.append(GraphEdge(main_it.uid, opt.uid, "alt", "Другой перевод", origin="auto"))
                        seen_edges.add(alt_key)
            prev_uid = main_it.uid

    # 2) Saved user / AI edges
    for e in saved_edges:
        if e["src"] in graph.nodes and e["dst"] in graph.nodes and e["src"] != e["dst"]:
            k = (e["src"], e["dst"], e["kind"])
            if k not in seen_edges:
                graph.edges.append(GraphEdge(e["src"], e["dst"], e["kind"], e.get("note", ""), e.get("origin", "user")))
                seen_edges.add(k)

    # 3) Preview edges from an unapplied External AI proposal
    if proposal:
        for e in proposal.edges:
            if e.src in graph.nodes and e.dst in graph.nodes and e.src != e.dst:
                k = (e.src, e.dst, e.kind)
                if k not in seen_edges:
                    graph.edges.append(GraphEdge(e.src, e.dst, e.kind, e.note or f"ИИ ({proposal.source})", origin="proposal"))
                    seen_edges.add(k)

    return graph


def filter_connected_component(graph: RelationGraph, seed_node_id: str) -> RelationGraph:
    """Return the AniDB-style subgraph containing only nodes connected to seed_node_id."""
    if not seed_node_id or seed_node_id not in graph.nodes:
        return RelationGraph()
    undir = defaultdict(set)
    for e in graph.edges:
        if e.src in graph.nodes and e.dst in graph.nodes:
            undir[e.src].add(e.dst)
            undir[e.dst].add(e.src)
    visited = set()
    q = deque([seed_node_id])
    while q:
        cur = q.popleft()
        if cur in visited:
            continue
        visited.add(cur)
        for nb in undir[cur]:
            if nb not in visited:
                q.append(nb)
    return RelationGraph(
        nodes={nid: graph.nodes[nid] for nid in visited},
        edges=[e for e in graph.edges if e.src in visited and e.dst in visited],
    )


def has_sequel_cycle(edges, new_src, new_dst):
    """Return True if adding sequel edge new_src -> new_dst creates a cycle."""
    if new_src == new_dst:
        return True
    adj = defaultdict(list)
    for e in edges:
        if e.kind == "sequel":
            adj[e.src].append(e.dst)
    # Check if new_src is reachable from new_dst
    q = deque([new_dst])
    visited = {new_dst}
    while q:
        cur = q.popleft()
        if cur == new_src:
            return True
        for nxt in adj[cur]:
            if nxt not in visited:
                visited.add(nxt)
                q.append(nxt)
    return False


def extract_reading_chain(graph: RelationGraph, seed_node_id=None, *, include_extras=True):
    """Extract chronological list of local Items following 'sequel' edges (+ trailing 'extra')."""
    sequel_out = defaultdict(list)
    sequel_in = defaultdict(list)
    extras_of = defaultdict(list)
    for e in graph.edges:
        if e.kind == "sequel":
            sequel_out[e.src].append(e.dst)
            sequel_in[e.dst].append(e.src)
        elif e.kind == "extra":
            extras_of[e.src].append(e.dst)

    # If a seed node was selected, restrict to its connected sequel+extra component
    if seed_node_id and seed_node_id in graph.nodes:
        undir = defaultdict(set)
        for e in graph.edges:
            if e.kind in ("sequel", "extra"):
                undir[e.src].add(e.dst)
                undir[e.dst].add(e.src)
        comp = set()
        q = deque([seed_node_id])
        while q:
            cur = q.popleft()
            if cur in comp:
                continue
            comp.add(cur)
            for nb in undir[cur]:
                if nb not in comp:
                    q.append(nb)
        scope = comp
    else:
        # Pick the largest connected sequel component (or all nodes with sequel links)
        connected = {e.src for e in graph.edges if e.kind == "sequel"} | {
            e.dst for e in graph.edges if e.kind == "sequel"
        }
        scope = connected or set(graph.nodes)

    # Topological sort on sequel edges inside scope
    indeg = {nid: 0 for nid in scope}
    for u in scope:
        for v in sequel_out[u]:
            if v in scope:
                indeg[v] += 1

    # Exclude pure extra-only nodes from main sequel spine, attach them after their parent
    extra_targets = {dst for src in scope for dst in extras_of[src] if dst in scope and indeg[dst] == 0 and not sequel_out[dst]}
    spine_nodes = [nid for nid in scope if nid not in extra_targets]

    ready = sorted([nid for nid in spine_nodes if indeg[nid] == 0],
                   key=lambda nid: natural(graph.nodes[nid].title))
    ordered_ids = []
    seen = set()
    while ready:
        u = ready.pop(0)
        if u in seen:
            continue
        seen.add(u)
        ordered_ids.append(u)
        for v in sequel_out[u]:
            if v in scope and v not in extra_targets:
                indeg[v] -= 1
                if indeg[v] <= 0 and v not in seen:
                    ready.append(v)
                    ready.sort(key=lambda nid: natural(graph.nodes[nid].title))
    for u in spine_nodes:
        if u not in seen:
            ordered_ids.append(u)
            seen.add(u)

    if include_extras:
        for u in list(ordered_ids):
            for ex in extras_of[u]:
                if ex in scope and ex not in seen:
                    ordered_ids.append(ex)
                    seen.add(ex)

    return [graph.nodes[nid].item for nid in ordered_ids
            if nid in graph.nodes and graph.nodes[nid].item is not None and not graph.nodes[nid].missing]


def build_external_ai_prompt(items, existing_edges=(), author_label=""):
    """Build a crisp, copy-pasteable prompt + compact JSON for Antigravity, Codex, ChatGPT, Claude, etc."""
    short_map = {}
    works = []
    for idx, it in enumerate(items, 1):
        code = f"W{idx}"
        short_map[code] = it.uid
        works.append({
            "id": code,
            "folder": Path(it.path).name,
            "author": it.author or "",
            "pages": len(it.pages),
            "lang": it.lang or "",
        })
    uid_to_short = {uid: code for code, uid in short_map.items()}
    known = [
        {"from": uid_to_short[e.src], "to": uid_to_short[e.dst], "kind": e.kind}
        for e in existing_edges
        if e.src in uid_to_short and e.dst in uid_to_short and e.origin != "auto"
    ]
    payload = {"works": works}
    if author_label:
        payload["author_hint"] = author_label
    if known:
        payload["existing_links"] = known

    prompt = (
        "Помоги разобрать связи и правильный порядок чтения для моей коллекции манги / додзинси.\n"
        "Ниже список папок (у каждого элемента есть короткий id вида W1, W2...).\n"
        "Если можешь, проверь по японским каталогам (DLsite, Rakuten Kobo JP, E-Hentai, DoujinLabo, MangaUpdates), "
        "какие работы относятся к одной истории, кто автор (если не указан), какая часть идёт за какой "
        "и нет ли пропущенных глав.\n\n"
        "Верни ТОЛЬКО JSON вот такого формата:\n"
        "```json\n"
        "{\n"
        '  "series_title": "Название серии (если одна главная серия)",\n'
        '  "summary": "Короткое пояснение на русском, откуда взят порядок",\n'
        '  "author_updates": {"W4": "Имя Автора"},\n'
        '  "missing": [{"id": "M1", "title": "Пропущенная глава 2", "date": "2024-05"}],\n'
        '  "edges": [\n'
        '    {"from": "W1", "to": "W2", "kind": "sequel", "note": "Том 1 -> Том 2"},\n'
        '    {"from": "W2", "to": "W3", "kind": "extra", "note": "Бонус"},\n'
        '    {"from": "W2", "to": "W5", "kind": "alt", "note": "Другой перевод"}\n'
        "  ]\n"
        "}\n"
        "```\n"
        "Допустимые kind: \"sequel\" (продолжение), \"extra\" (бонус/экстра), \"alt\" (другой перевод/версия), \"related\" (связано).\n\n"
        "Данные библиотеки:\n"
        + json.dumps(payload, ensure_ascii=False, indent=2)
    )
    return prompt, short_map


def parse_external_ai_reply(raw_text, items, short_map=None, source="Внешний ИИ"):
    """Parse JSON returned by Antigravity / Codex / ChatGPT / Claude into a verified ExternalProposal."""
    data = extract_json_object(raw_text)
    by_uid = {it.uid: it for it in items}
    lookup = dict(short_map or {})
    # Also accept direct W1..Wn based on item order, exact uids, or folder names!
    for idx, it in enumerate(items, 1):
        lookup.setdefault(f"W{idx}", it.uid)
        lookup[it.uid] = it.uid
        lookup[Path(it.path).name] = it.uid

    missing_nodes = []
    missing_map = {}
    for entry in data.get("missing") or []:
        if not isinstance(entry, dict) or not str(entry.get("title", "")).strip():
            continue
        raw_id = str(entry.get("id") or f"M{len(missing_nodes) + 1}").strip()
        node_id = raw_id if raw_id.startswith("missing:") else f"missing:{uuid4().hex[:8]}"
        missing_map[raw_id] = node_id
        missing_nodes.append(GraphNode(
            id=node_id,
            title=str(entry["title"]).strip()[:180],
            author=str(entry.get("author") or "").strip()[:120],
            date=str(entry.get("date") or "").strip()[:32],
            missing=True,
            badge="Нет на диске",
            note=str(entry.get("note") or "").strip()[:240],
        ))

    def resolve_id(token):
        tok = str(token or "").strip()
        if tok in lookup:
            return lookup[tok]
        if tok in missing_map:
            return missing_map[tok]
        return None

    edges = []
    seen = set()
    for entry in data.get("edges") or []:
        if not isinstance(entry, dict):
            continue
        src = resolve_id(entry.get("from") or entry.get("src"))
        dst = resolve_id(entry.get("to") or entry.get("dst"))
        kind = str(entry.get("kind") or "sequel").strip().casefold()
        if kind == "prequel":
            src, dst, kind = dst, src, "sequel"
        if kind not in EDGE_KINDS:
            kind = "related"
        if not src or not dst or src == dst:
            continue
        if kind == "sequel" and has_sequel_cycle(edges, src, dst):
            continue
        if (src, dst, kind) not in seen:
            seen.add((src, dst, kind))
            edges.append(GraphEdge(src, dst, kind, str(entry.get("note") or "").strip()[:180], origin="proposal"))

    author_updates = {}
    for raw_id, author in (data.get("author_updates") or {}).items():
        uid = resolve_id(raw_id)
        if uid in by_uid and str(author).strip():
            author_updates[uid] = str(author).strip()[:160]

    title_updates = {}
    for raw_id, title in (data.get("title_updates") or {}).items():
        uid = resolve_id(raw_id)
        if uid in by_uid and str(title).strip():
            title_updates[uid] = str(title).strip()[:200]

    if not edges and not author_updates and not title_updates and not missing_nodes:
        raise ValueError("В ответе ИИ не нашлось подходящих связей или правок для текущих папок.")

    return ExternalProposal(
        source=source,
        series_title=str(data.get("series_title") or "").strip()[:180],
        summary=str(data.get("summary") or "").strip()[:500],
        edges=edges,
        missing=missing_nodes,
        author_updates=author_updates,
        title_updates=title_updates,
    )


def apply_proposal(store, items, proposal: ExternalProposal):
    """Persist an accepted External AI proposal into SQLite (edges, missing nodes, author/title fixes)."""
    by_uid = {it.uid: it for it in items}
    for m in proposal.missing:
        store.save_missing_node(m.id, m.title, m.author, m.date, m.note)
    for e in proposal.edges:
        store.save_edge(e.src, e.dst, e.kind, e.note, origin="ai")
    for uid, new_author in proposal.author_updates.items():
        it = by_uid.get(uid)
        if it:
            new_title = proposal.title_updates.get(uid, it.title)
            fields = dict(
                title=new_title, author=new_author, number=it.number, volume=it.volume,
                lang=it.lang, translator=it.translator, marker=it.marker,
            )
            store.decide("edit", it.uid, {"digest": it.digest, "fields": fields}, it.path)
    for uid, new_title in proposal.title_updates.items():
        if uid in proposal.author_updates:
            continue
        it = by_uid.get(uid)
        if it:
            fields = dict(
                title=new_title, author=it.author, number=it.number, volume=it.volume,
                lang=it.lang, translator=it.translator, marker=it.marker,
            )
            store.decide("edit", it.uid, {"digest": it.digest, "fields": fields}, it.path)
    for uid, meta in proposal.meta_updates.items():
        if uid in by_uid and isinstance(meta, dict):
            store.save_work_meta(uid, **meta)
