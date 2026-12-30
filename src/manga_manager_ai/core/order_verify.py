"""Automatic multi-site series order verification & cross-source conflict detection.

Queries multiple independent manga/doujinshi catalogs (DLsite official series & release
dates, E-Hentai, optional ExHentai, Chaika Archive, BookWalker JP, AniList, MangaUpdates)
combined with Japanese doujin event dates (Comiket C60..C110, COMITIA, Comic1) and sequel
title markers. Compares every source's ordering, flags discrepancies and mixed series in
plain Russian, and exports structured evidence for local or external AI resolution.
"""
from collections import defaultdict
from dataclasses import dataclass, field
from datetime import datetime
from pathlib import Path
import re
import time

from . import online
from .parser import RJ, canonical_author_key, canonical_title, key, norm, similar_titles
from .scanner import quiet

_HAS_JP = re.compile(r"[\u3040-\u30ff\u4e00-\u9fff]")

# Comiket / COMITIA / Comic1 / explicit year markers in folder or gallery names
_COMIKET_RE = re.compile(r"(?:^|[\s(\[【（])C(\d{2,3})(?=[\s)\]】）]|$)", re.I)
_COMITIA_RE = re.compile(r"\bCOMITIA\s*(\d{2,3})\b", re.I)
_COMIC1_RE = re.compile(r"\bCOMIC1\s*[☆★]?\s*(\d{1,2})\b", re.I)
_DATE_RE = re.compile(r"\b(20\d{2})[-./](\d{1,2})(?:[-./](\d{1,2}))?\b")
_YEAR_TAG_RE = re.compile(r"[\[(（](20\d{2}|199\d)[\])）]")

# Sequel / part / compilation markers
_COMPILATION_RE = re.compile(
    r"(?:soushuuhen|soshuhen|総集編|compilation|omnibus|complete\s+collection|all[\s-]*in[\s-]*one)",
    re.I,
)
_EXTRA_RE = re.compile(
    r"(?:\bomake\b|\bextra\b|\bbangai\b|\bgaiden\b|\bspin[\s-]*off\b|番外編|おまけ|外伝)",
    re.I,
)
_ZENPEN_RE = re.compile(r"(?:\bzenpen\b|前編|\bpart\s*1\b|\bvol\.?\s*1\b)", re.I)
_CHUHEN_RE = re.compile(r"(?:\bchu+hen\b|中編|\bpart\s*2\b|\bvol\.?\s*2\b)", re.I)
_KOUHEN_RE = re.compile(r"(?:\bkouhen\b|\bkohen\b|後編|\bpart\s*3\b|\bvol\.?\s*3\b)", re.I)
_TRAILING_NUM_RE = re.compile(r"(?:^|[\s#~:-])(\d{1,3}(?:\.\d)?)(?:\s|$)")

# Known COMITIA anchor dates (event number -> (year, month))
_COMITIA_ANCHORS = [
    (90, 2009, 11), (95, 2011, 2), (100, 2012, 5), (104, 2013, 5),
    (108, 2014, 5), (112, 2015, 5), (116, 2016, 5), (120, 2017, 5),
    (124, 2018, 5), (128, 2019, 5), (131, 2020, 2), (134, 2020, 11),
    (138, 2021, 11), (142, 2022, 11), (146, 2023, 11), (150, 2024, 11),
    (154, 2025, 11), (158, 2026, 11),
]

SOURCE_META = {
    "dlsite_series": ("DLsite (официальная серия)", 100, True),
    "dlsite": ("DLsite (даты выхода)", 90, True),
    "events_titles": ("События и номера (Comiket / части)", 82, True),
    "anilist": ("AniList (даты и связи)", 76, True),
    "mangaupdates": ("MangaUpdates", 74, True),
    "bookwalker": ("BookWalker JP", 70, True),
    "ehentai": ("E-Hentai (дата загрузки)", 44, False),
    "exhentai": ("ExHentai (дата загрузки)", 46, False),
    "chaika": ("Chaika Archive (дата загрузки)", 44, False),
}


@dataclass
class SourceFinding:
    source_id: str          # dlsite_series | dlsite | events_titles | anilist | mangaupdates | bookwalker | ehentai | exhentai | chaika
    source_label: str
    date: str = ""          # YYYY-MM-DD or YYYY-MM or YYYY
    position: int = 0       # 1-based position inside an official series list (0 = none)
    series: str = ""
    title: str = ""
    title_jp: str = ""
    author: str = ""
    rj_code: str = ""
    url: str = ""
    note: str = ""
    relations: list[str] = field(default_factory=list)


@dataclass
class ItemEvidence:
    uid: str
    folder_name: str
    title: str
    author: str
    lang: str = ""
    pages: int = 0
    title_jp: str = ""
    series_name: str = ""
    rj_code: str = ""
    event_label: str = ""
    event_date: str = ""
    is_compilation: bool = False
    is_extra: bool = False
    family_key: str = ""
    part_rank: float | None = None
    findings: dict[str, SourceFinding] = field(default_factory=dict)

    def best_official_date(self) -> tuple[str, str]:
        for sid in ("dlsite_series", "dlsite", "events_titles", "anilist", "mangaupdates", "bookwalker"):
            f = self.findings.get(sid)
            if f and f.date:
                return f.date, f.source_label
        return "", ""

    def best_any_date(self) -> tuple[str, str]:
        d, s = self.best_official_date()
        if d:
            return d, s
        for sid in ("exhentai", "ehentai", "chaika"):
            f = self.findings.get(sid)
            if f and f.date:
                return f.date, f.source_label
        return "", ""


@dataclass
class SourceOrder:
    source_id: str
    label: str
    weight: int
    official: bool
    ordered_uids: list[str]          # subset of queue items ordered by this source
    notes: dict[str, str] = field(default_factory=dict)   # uid -> short reason/date/pos


@dataclass
class OrderWarning:
    severity: str                    # "conflict" | "warning" | "info"
    kind: str                        # "source_conflict" | "date_mismatch" | "mixed_series" | "duplicate_or_alt" | "missing_coverage"
    title: str
    detail: str
    uids: list[str] = field(default_factory=list)


@dataclass
class OrderReport:
    items: list                      # original Item objects
    evidence: dict[str, ItemEvidence]
    source_orders: list[SourceOrder]
    recommended_uids: list[str]
    warnings: list[OrderWarning]
    series_title: str = ""
    author: str = ""
    summary: str = ""
    fetched_sites: list[str] = field(default_factory=list)

    def ordered_items(self, source_id: str = "consensus") -> list:
        by_uid = {it.uid: it for it in self.items}
        if source_id == "consensus":
            return [by_uid[u] for u in self.recommended_uids if u in by_uid]
        so = next((s for s in self.source_orders if s.source_id == source_id), None)
        if not so:
            return [by_uid[u] for u in self.recommended_uids if u in by_uid]
        seen = set()
        out = []
        for u in so.ordered_uids:
            if u in by_uid and u not in seen:
                seen.add(u)
                out.append(by_uid[u])
        for u in self.recommended_uids:
            if u in by_uid and u not in seen:
                seen.add(u)
                out.append(by_uid[u])
        return out

    def conflict_uids(self) -> set[str]:
        bad = set()
        for w in self.warnings:
            if w.severity == "conflict":
                bad.update(w.uids)
        return bad

    def to_ai_payload(self) -> dict:
        """Compact JSON-serializable summary of all multi-site evidence and conflicts for AI."""
        by_uid = {it.uid: it for it in self.items}
        chapters = []
        for idx, uid in enumerate(self.recommended_uids, 1):
            it = by_uid.get(uid)
            ev = self.evidence.get(uid)
            if not it or not ev:
                continue
            site_data = {}
            for sid, f in ev.findings.items():
                entry = {}
                if f.date:
                    entry["date"] = f.date
                if f.position:
                    entry["series_pos"] = f.position
                if f.series:
                    entry["series"] = f.series
                if f.title_jp:
                    entry["title_jp"] = f.title_jp
                if f.rj_code:
                    entry["rj_code"] = f.rj_code
                if f.relations:
                    entry["relations"] = f.relations[:4]
                if f.note:
                    entry["note"] = f.note
                if entry:
                    site_data[f.source_label] = entry
            chapters.append({
                "id": idx,
                "uid": uid,
                "folder": ev.folder_name,
                "title": ev.title,
                "title_jp": ev.title_jp,
                "author": ev.author,
                "lang": ev.lang,
                "pages": ev.pages,
                "event": ev.event_label,
                "is_compilation": ev.is_compilation,
                "is_extra": ev.is_extra,
                "sites": site_data,
            })
        return {
            "series_title_hint": self.series_title,
            "author_hint": self.author,
            "summary": self.summary,
            "warnings": [
                {"severity": w.severity, "kind": w.kind, "title": w.title, "detail": w.detail}
                for w in self.warnings
            ],
            "source_orders": [
                {
                    "source": so.label,
                    "official": so.official,
                    "order_folders": [self.evidence[u].folder_name for u in so.ordered_uids if u in self.evidence],
                }
                for so in self.source_orders
            ],
            "chapters": chapters,
        }


# --- Event, Date & Title Parsers ---
def extract_event_date(text: str) -> tuple[str, str]:
    """Return (YYYY-MM or YYYY-MM-DD, event_label) parsed from Comiket/COMITIA/Comic1/year tags."""
    raw = norm(text or "")
    if not raw:
        return "", ""

    m_c = _COMIKET_RE.search(raw)
    if m_c:
        n = int(m_c.group(1))
        if 50 <= n <= 115:
            if n == 98:
                return "2020-05", f"C{n}"
            if n <= 97:
                year = 1971 + (n // 2)
            else:
                year = 1972 + (n // 2)
            month = 8 if n % 2 == 0 else 12
            return f"{year:04d}-{month:02d}", f"C{n}"

    m_ct = _COMITIA_RE.search(raw)
    if m_ct:
        n = int(m_ct.group(1))
        if 60 <= n <= 180:
            # Interpolate cleanly against known COMITIA anchor dates
            total_months = None
            for i in range(len(_COMITIA_ANCHORS) - 1):
                n1, y1, m1 = _COMITIA_ANCHORS[i]
                n2, y2, m2 = _COMITIA_ANCHORS[i + 1]
                if n1 <= n <= n2:
                    t1 = y1 * 12 + (m1 - 1)
                    t2 = y2 * 12 + (m2 - 1)
                    frac = (n - n1) / max(1, n2 - n1)
                    total_months = round(t1 + frac * (t2 - t1))
                    break
            if total_months is None:
                ref_n, ref_y, ref_m = _COMITIA_ANCHORS[0] if n < _COMITIA_ANCHORS[0][0] else _COMITIA_ANCHORS[-1]
                total_months = (ref_y * 12 + (ref_m - 1)) + (n - ref_n) * 3
            year, month = divmod(total_months, 12)
            return f"{year:04d}-{month + 1:02d}", f"COMITIA{n}"

    m_c1 = _COMIC1_RE.search(raw)
    if m_c1:
        n = int(m_c1.group(1))
        if 1 <= n <= 30:
            # Comic1☆1 (2007-04) .. Comic1☆15 (2019-04) yearly, then biannual
            if n <= 15:
                year = 2006 + n
                month = 4
            else:
                offset = n - 15
                year = 2019 + (offset // 2)
                month = 10 if offset % 2 == 1 else 4
            return f"{year:04d}-{month:02d}", f"COMIC1☆{n}"

    m_dt = _DATE_RE.search(raw)
    if m_dt:
        y, mo, d = int(m_dt.group(1)), int(m_dt.group(2)), m_dt.group(3)
        if 1 <= mo <= 12:
            if d and 1 <= int(d) <= 31:
                return f"{y:04d}-{mo:02d}-{int(d):02d}", f"{y:04d}-{mo:02d}-{int(d):02d}"
            return f"{y:04d}-{mo:02d}", f"{y:04d}-{mo:02d}"

    m_yr = _YEAR_TAG_RE.search(raw)
    if m_yr:
        return m_yr.group(1), m_yr.group(1)

    return "", ""


def extract_clean_jp_title(raw_jp: str) -> str:
    """Strip leading event/circle brackets and trailing scanlation tags from a Japanese title."""
    s = norm(raw_jp or "").strip()
    if not s:
        return ""
    # Strip repeated leading (...), [...], 【...】, （...）
    while True:
        nxt = re.sub(r"^\s*(?:\([^)]{1,45}\)|\[[^\]]{1,80}\]|【[^】]{1,80}】|（[^）]{1,45}）)\s*", "", s)
        if nxt == s:
            break
        s = nxt
    # Strip repeated trailing [...], {...}, (DL版), etc.
    while True:
        nxt = re.sub(r"\s*(?:\[[^\]]{1,60}\]|\{[^}]{1,40}\}|【[^】]{1,60}】|\((?:DL版|中国翻訳|英訳|無修正|デジタル版|デジタル修正版)\))\s*$", "", s, flags=re.I)
        if nxt == s:
            break
        s = nxt
    return " ".join(s.split())[:90]


def _title_family_and_rank(item) -> tuple[str, float | None, bool, bool]:
    """Infer story family key, within-family part rank, compilation flag, and extra flag."""
    raw_name = Path(item.path).stem if item.is_archive else Path(item.path).name
    title = item.title or raw_name
    is_comp = bool(_COMPILATION_RE.search(raw_name) or _COMPILATION_RE.search(title))
    is_extra = bool(_EXTRA_RE.search(raw_name) or _EXTRA_RE.search(title))

    rank = None
    if item.number:
        try:
            rank = float(item.number)
        except ValueError:
            pass
    if rank is None:
        if _ZENPEN_RE.search(title):
            rank = 1.0
        elif _CHUHEN_RE.search(title):
            rank = 2.0
        elif _KOUHEN_RE.search(title):
            rank = 3.0
        else:
            # Look for a standalone small part number inside the title (e.g. "Imouto to AV Miru 2 ...")
            nums = [float(m.group(1)) for m in _TRAILING_NUM_RE.finditer(title)
                    if 1.0 <= float(m.group(1)) <= 40.0]
            if nums:
                rank = nums[0]

    # Build normalized family root (split before ~ / : / - subtitles & strip part/compilation suffixes)
    base = re.split(r"\s*[~〜～:\-—–|]\s*", title, maxsplit=1)[0]
    base = _COMPILATION_RE.sub("", base)
    base = _EXTRA_RE.sub("", base)
    base = _ZENPEN_RE.sub("", base)
    base = _CHUHEN_RE.sub("", base)
    base = _KOUHEN_RE.sub("", base)
    # Remove trailing numbers or "am2_00" style suffixes so "Oyasumi Sex am2_00" pairs with "Oyasumi Sex"
    base = re.sub(r"\b(?:am|pm)\s*\d+[_:]\d+\b", "", base, flags=re.I)
    base = re.sub(r"\b(?:loveho|date|hen|after|another|final|dx|sp|ex)\b.*$", "", base, flags=re.I)
    base = re.sub(r"\b\d+(?:\.\d+)?\b.*$", "", base)
    fam = canonical_title(base) or canonical_title(title)

    # If title has no explicit number/part marker and isn't compilation/extra, treat as rank 1.0 within family
    if rank is None and not is_comp and not is_extra:
        # Sub-variant like "Oyasumi Sex am2_00" is slightly after plain "Oyasumi Sex" if no dates exist
        if canonical_title(title) != fam and len(canonical_title(title)) > len(fam) + 2:
            rank = 1.5
        else:
            rank = 1.0
    if is_comp:
        rank = 900.0
    elif is_extra and (rank is None or rank <= 1.5):
        rank = 500.0

    return fam, rank, is_comp, is_extra


def _parse_date_tuple(d: str) -> tuple[int, int, int] | None:
    if not d:
        return None
    m = re.match(r"^(\d{4})(?:-(\d{1,2})(?:-(\d{1,2}))?)?", d.strip())
    if not m:
        return None
    y = int(m.group(1))
    mo = int(m.group(2)) if m.group(2) else 6
    dy = int(m.group(3)) if m.group(3) else 15
    return (y, mo, dy)


def _date_diff_days(d1: str, d2: str) -> int | None:
    t1, t2 = _parse_date_tuple(d1), _parse_date_tuple(d2)
    if not t1 or not t2:
        return None
    try:
        dt1 = datetime(*t1)
        dt2 = datetime(*t2)
        return abs((dt1 - dt2).days)
    except ValueError:
        return None


def _token_overlap(a: str, b: str) -> float:
    ta = {w for w in key(a).split() if len(w) >= 2}
    tb = {w for w in key(b).split() if len(w) >= 2}
    if not ta or not tb:
        return 0.0
    return len(ta & tb) / max(1, min(len(ta), len(tb)))


def _is_relevant_hit(item, hit: online.OnlineHit, jp_hint: str = "") -> bool:
    """Guard against attaching unrelated search results from online catalogs."""
    if not hit:
        return False
    # Exact RJ code match is always valid
    if hit.rj_code and any(c.upper() == hit.rj_code.upper() for c in item.parsed.codes):
        return True
    item_author = canonical_author_key(item.author) if item.author else ""
    hit_author = canonical_author_key(hit.author) if hit.author else ""
    author_ok = bool(item_author and hit_author and (item_author in hit_author or hit_author in item_author))

    local_names = [n for n in (item.title, jp_hint, *item.parsed.variants) if n]
    hit_names = [n for n in (hit.title, hit.title_jp, extract_clean_jp_title(hit.title_jp), hit.series) if n]
    for ln in local_names:
        cln = canonical_title(ln)
        for hn in hit_names:
            chn = canonical_title(hn)
            if not cln or not chn:
                continue
            if cln == chn or similar_titles(ln, hn):
                return True
            if _HAS_JP.search(ln) and _HAS_JP.search(hn):
                if (len(cln) >= 3 and cln in chn) or (len(chn) >= 3 and chn in cln):
                    return True
            ov = _token_overlap(ln, hn)
            if ov >= 0.55 or (author_ok and ov >= 0.30):
                return True
    return False


def _pick_relevant_hit(hits, item, jp_hint: str = ""):
    valid = [h for h in (hits or []) if _is_relevant_hit(item, h, jp_hint=jp_hint)]
    if not valid:
        return None
    item_author = canonical_author_key(item.author) if item.author else ""

    def score(h):
        ha = canonical_author_key(h.author) if h.author else ""
        a_match = 1 if (item_author and ha and (item_author in ha or ha in item_author)) else 0
        ov = max((_token_overlap(item.title, n) for n in (h.title, h.title_jp) if n), default=0.0)
        return (a_match, bool(h.series_url), bool(h.date), round(ov, 2), bool(h.title_jp))

    return max(valid, key=score)


def _match_series_position(item, ev: ItemEvidence, series_res: online.SeriesListResult) -> int:
    """Find 1-based position of item inside a DLsite/Kobo series titles list (0 if not matched)."""
    candidates = [n for n in (ev.title_jp, extract_clean_jp_title(ev.title_jp), item.title, *item.parsed.variants) if n]
    best_pos, best_score = 0, 0.0
    for idx, stitle in enumerate(series_res.titles, 1):
        cst = canonical_title(stitle)
        if not cst:
            continue
        for c in candidates:
            cc = canonical_title(c)
            if not cc:
                continue
            if cc == cst:
                return idx
            if similar_titles(c, stitle):
                sc = 0.9
            elif _HAS_JP.search(c) and _HAS_JP.search(stitle) and (len(cc) >= 4 and (cc in cst or cst in cc)):
                sc = 0.8
            else:
                sc = _token_overlap(c, stitle)
            if sc > best_score and sc >= 0.60:
                best_score = sc
                best_pos = idx
    return best_pos


def _build_local_evidence(it, meta=None) -> ItemEvidence:
    meta = meta or {}
    folder_name = Path(it.path).name
    ev_date, ev_label = extract_event_date(f"{folder_name} {it.title}")
    fam, part_rank, is_comp, is_extra = _title_family_and_rank(it)
    ev = ItemEvidence(
        uid=it.uid,
        folder_name=folder_name,
        title=it.title or Path(it.path).stem,
        author=it.author or "",
        lang=it.lang or "",
        pages=len(it.pages),
        title_jp=meta.get("title_jp", ""),
        series_name=meta.get("series", ""),
        rj_code=(meta.get("rj_code") or (it.parsed.codes[0] if it.parsed.codes else "")),
        event_label=ev_label,
        event_date=ev_date,
        is_compilation=is_comp,
        is_extra=is_extra,
        family_key=fam,
        part_rank=part_rank,
    )
    if ev_date or part_rank is not None:
        note_bits = [b for b in (ev_label, f"ч.{it.number}" if it.number else "", "сборник" if is_comp else "") if b]
        ev.findings["events_titles"] = SourceFinding(
            source_id="events_titles",
            source_label=SOURCE_META["events_titles"][0],
            date=ev_date,
            title=ev.title,
            note=" · ".join(note_bits),
        )
    return ev


# --- Pure Analysis & Cross-Source Conflict Engine ---
def analyze_order_evidence(items, evidence_map: dict[str, ItemEvidence], *, fetched_sites=()) -> OrderReport:
    """Build per-source orderings, consensus ranking, and Russian conflict warnings."""
    if not items:
        return OrderReport([], {}, [], [], [], summary="В сборке нет глав.")

    evidence_map = dict(evidence_map or {})
    for it in items:
        if it.uid not in evidence_map:
            evidence_map[it.uid] = _build_local_evidence(it)

    orig_pos = {it.uid: idx for idx, it in enumerate(items)}
    source_orders: list[SourceOrder] = []

    # 1. Build per-source orderings for every source that has sortable info for >= 2 items
    all_source_ids = set()
    for ev in evidence_map.values():
        all_source_ids.update(ev.findings.keys())

    # Special ordering for events_titles (uses event date first, then family/part rank)
    def _sort_key_for_source(uid: str, sid: str):
        ev = evidence_map[uid]
        f = ev.findings[sid]
        if sid == "dlsite_series" and f.position > 0:
            return (0, f.series or "", f.position, f.date or "9999-99-99", orig_pos[uid])
        dt = _parse_date_tuple(f.date)
        if dt:
            return (0, dt[0], dt[1], dt[2], ev.part_rank if ev.part_rank is not None else 50.0, orig_pos[uid])
        if sid == "events_titles" and ev.part_rank is not None:
            return (1, ev.family_key, ev.part_rank, orig_pos[uid])
        return (2, orig_pos[uid])

    for sid in ("dlsite_series", "dlsite", "events_titles", "anilist", "mangaupdates",
                "bookwalker", "exhentai", "ehentai", "chaika"):
        if sid not in all_source_ids:
            continue
        label_name, weight, official = SOURCE_META.get(sid, (sid, 50, False))
        covered = []
        notes = {}
        for it in items:
            ev = evidence_map[it.uid]
            f = ev.findings.get(sid)
            if not f:
                continue
            has_order_signal = bool(f.position > 0 or _parse_date_tuple(f.date))
            if sid == "events_titles" and not has_order_signal and ev.part_rank is not None:
                # Only count pure part_rank if another item shares the same family!
                if sum(1 for other in evidence_map.values() if other.family_key == ev.family_key) >= 2:
                    has_order_signal = True
            if has_order_signal:
                covered.append(it.uid)
                bits = []
                if f.position > 0:
                    bits.append(f"№{f.position} в серии")
                if f.date:
                    bits.append(f.date)
                if f.note and f.note not in bits:
                    bits.append(f.note)
                notes[it.uid] = " · ".join(bits)
        if len(covered) >= 2:
            ordered = sorted(covered, key=lambda u: _sort_key_for_source(u, sid))
            source_orders.append(SourceOrder(sid, label_name, weight, official, ordered, notes))

    # 2. Compute pairwise weighted votes & cross-source conflicts
    # Only cast a strict A < B vote if the source genuinely separates A and B (different date/pos/rank)
    def _strictly_before(sid: str, u: str, v: str) -> int:
        """Return -1 if source puts u before v, +1 if v before u, 0 if tied/incomparable."""
        eu, ev = evidence_map[u], evidence_map[v]
        fu, fv = eu.findings.get(sid), ev.findings.get(sid)
        if not fu or not fv:
            return 0
        if sid == "dlsite_series":
            if fu.series and fv.series and fu.series == fv.series and fu.position and fv.position:
                return -1 if fu.position < fv.position else (1 if fu.position > fv.position else 0)
        if sid == "events_titles":
            # Same-family explicit sequel numbers or compilation/extra ordering are strong signals!
            if eu.family_key and eu.family_key == ev.family_key:
                if eu.is_compilation != ev.is_compilation:
                    return 1 if eu.is_compilation else -1
                if eu.part_rank is not None and ev.part_rank is not None and eu.part_rank != ev.part_rank:
                    # Check if event dates exist and agree; if no event dates, use part_rank directly
                    du_t, dv_t = _parse_date_tuple(fu.date), _parse_date_tuple(fv.date)
                    if not du_t or not dv_t or du_t == dv_t:
                        return -1 if eu.part_rank < ev.part_rank else 1
        du, dv = _parse_date_tuple(fu.date), _parse_date_tuple(fv.date)
        if du and dv and du != dv:
            return -1 if du < dv else 1
        return 0

    uids = [it.uid for it in items]
    pair_votes = defaultdict(lambda: [0, 0])   # (u, v) with u < v -> [weight_u_before_v, weight_v_before_u]
    pair_evidence = defaultdict(list)          # (u, v) -> [(sid, label, dir, u_note, v_note)]

    for so in source_orders:
        sid = so.source_id
        for i in range(len(uids)):
            for j in range(i + 1, len(uids)):
                u, v = uids[i], uids[j]
                rel = _strictly_before(sid, u, v)
                if rel < 0:
                    pair_votes[(u, v)][0] += so.weight
                    pair_evidence[(u, v)].append((sid, so.label, -1, so.notes.get(u, ""), so.notes.get(v, "")))
                elif rel > 0:
                    pair_votes[(u, v)][1] += so.weight
                    pair_evidence[(u, v)].append((sid, so.label, 1, so.notes.get(u, ""), so.notes.get(v, "")))

    # Also apply explicit AniList PREQUEL/SEQUEL text links if both match items in queue
    for u in uids:
        f = evidence_map[u].findings.get("anilist")
        if not f or not f.relations:
            continue
        for rel_txt in f.relations:
            if ":" not in rel_txt:
                continue
            rtype, rtitle = rel_txt.split(":", 1)
            rtype = rtype.strip().upper()
            rtitle = rtitle.strip()
            for v in uids:
                if v == u:
                    continue
                ev_v = evidence_map[v]
                if any(similar_titles(rtitle, nm) for nm in (ev_v.title, ev_v.title_jp) if nm):
                    a, b = (u, v) if orig_pos[u] < orig_pos[v] else (v, u)
                    if rtype == "SEQUEL":
                        pair_votes[(a, b)][0 if a == u else 1] += 85
                    elif rtype == "PREQUEL":
                        pair_votes[(a, b)][1 if a == u else 0] += 85

    # Build consensus order via weighted Copeland/Borda score + deterministic topological refinement
    win_score = {u: 0.0 for u in uids}
    for (u, v), (w_uv, w_vu) in pair_votes.items():
        if w_uv > w_vu:
            win_score[u] -= (w_uv - w_vu)
            win_score[v] += (w_uv - w_vu)
        elif w_vu > w_uv:
            win_score[v] -= (w_vu - w_uv)
            win_score[u] += (w_vu - w_uv)

    # Secondary sort key: best official date -> best any date -> original index
    def _consensus_sort_key(u: str):
        ev = evidence_map[u]
        off_d, _ = ev.best_official_date()
        any_d, _ = ev.best_any_date()
        off_t = _parse_date_tuple(off_d) or (9999, 12, 31)
        any_t = _parse_date_tuple(any_d) or (9999, 12, 31)
        has_any = 0 if (any_d or ev.part_rank is not None) else 1
        return (has_any, win_score[u], off_t, any_t, orig_pos[u])

    recommended_uids = sorted(uids, key=_consensus_sort_key)

    # Local pairwise swap pass so direct strong pairwise majorities (e.g. Part 1 < Part 2) are respected
    for _ in range(len(recommended_uids)):
        swapped = False
        for k in range(len(recommended_uids) - 1):
            a, b = recommended_uids[k], recommended_uids[k + 1]
            key_ab = (a, b) if (a, b) in pair_votes else (b, a)
            if key_ab not in pair_votes:
                continue
            w0, w1 = pair_votes[key_ab]
            # Does majority strictly say b before a?
            b_before_a = (w1 > w0) if key_ab == (a, b) else (w0 > w1)
            if b_before_a:
                recommended_uids[k], recommended_uids[k + 1] = b, a
                swapped = True
        if not swapped:
            break

    # 3. Detect warnings & cross-site discrepancies!
    warnings: list[OrderWarning] = []

    # 3a) Cross-source order conflicts (source X puts A < B while source Y puts B < A)
    conflict_pairs_reported = 0
    for (u, v), entries in pair_evidence.items():
        neg = [e for e in entries if e[2] < 0]   # say u before v
        pos = [e for e in entries if e[2] > 0]   # say v before u
        if neg and pos:
            best_neg = max(neg, key=lambda e: SOURCE_META.get(e[0], ("", 0, False))[1])
            best_pos = max(pos, key=lambda e: SOURCE_META.get(e[0], ("", 0, False))[1])
            name_u = evidence_map[u].title or evidence_map[u].folder_name
            name_v = evidence_map[v].title or evidence_map[v].folder_name
            only_upload_disagree = (
                SOURCE_META.get(best_neg[0], ("", 0, False))[2]
                != SOURCE_META.get(best_pos[0], ("", 0, False))[2]
            )
            hint = (
                " (На E-Hentai / Chaika даты отражают загрузку перевода, а не официальный выход в Японии — "
                "проверьте с ИИ или оставьте официальный порядок.)"
                if only_upload_disagree else
                " (Оба источника авторитетны — рекомендуем сверить порядок с ИИ или проверить стык глав.)"
            )
            warnings.append(OrderWarning(
                severity="conflict",
                kind="source_conflict",
                title=f"Разный порядок на сайтах: {best_neg[1]} vs {best_pos[1]}",
                detail=(
                    f"{best_neg[1]} ставит «{name_u}» ({best_neg[3] or 'раньше'}) перед «{name_v}» ({best_neg[4] or 'позже'}), "
                    f"а {best_pos[1]} — наоборот ({best_pos[3] or '?'} и {best_pos[4] or '?'}).{hint}"
                ),
                uids=[u, v],
            ))
            conflict_pairs_reported += 1
            if conflict_pairs_reported >= 6:
                break

    # 3b) Large date mismatch across sites for the SAME chapter (> 180 days apart)
    for u in recommended_uids:
        ev = evidence_map[u]
        dated = [(sid, f.source_label, f.date) for sid, f in ev.findings.items() if _parse_date_tuple(f.date)]
        if len(dated) >= 2:
            # Compare official sources against each other (ignoring expected upload lag on E-Hentai if already noted)
            off_dated = [d for d in dated if SOURCE_META.get(d[0], ("", 0, False))[2]]
            if len(off_dated) >= 2:
                d_a, d_b = off_dated[0], off_dated[-1]
                diff = _date_diff_days(d_a[2], d_b[2])
                if diff and diff >= 180:
                    warnings.append(OrderWarning(
                        severity="warning",
                        kind="date_mismatch",
                        title=f"Разные даты выхода для «{ev.title[:40]}»",
                        detail=(
                            f"{d_a[1]} указывает {d_a[2]}, а {d_b[1]} — {d_b[2]}. "
                            "Часто печатный выпуск на Comiket выходит раньше цифровой версии на DLsite."
                        ),
                        uids=[u],
                    ))

    # 3c) Mixed series / unrelated stories inside one Builder queue
    dl_series = {}
    for u in recommended_uids:
        ev = evidence_map[u]
        if ev.series_name:
            dl_series.setdefault(ev.series_name, []).append(u)
    families = {}
    for u in recommended_uids:
        ev = evidence_map[u]
        if ev.family_key:
            families.setdefault(ev.family_key, []).append(u)

    if len(dl_series) >= 2:
        names = ", ".join(f"«{k}» ({len(v)} гл.)" for k, v in list(dl_series.items())[:5])
        warnings.append(OrderWarning(
            severity="warning",
            kind="mixed_series",
            title=f"В очереди смешано несколько разных серий ({len(dl_series)})",
            detail=(
                f"По каталогам найдены разные серии: {names}. "
                "Если вы не хотите склеивать всё в один общий сборник автора, нажмите «Помощь ИИ» — "
                "он разделит их на отдельные истории."
            ),
            uids=[u for grp in dl_series.values() for u in grp],
        ))
    elif len(items) >= 4 and len(families) >= 3:
        sample_fams = []
        for fk, grp in list(families.items())[:4]:
            sample_fams.append(f"«{evidence_map[grp[0]].title[:28]}»")
        warnings.append(OrderWarning(
            severity="warning",
            kind="mixed_series",
            title=f"Похоже, в списке разные истории одного автора ({len(families)} групп)",
            detail=(
                f"Названия сильно отличаются ({', '.join(sample_fams)}…). "
                "Проверьте, точно ли это одна серия, или попросите ИИ разложить их по отдельным историям."
            ),
            uids=list(recommended_uids),
        ))

    # 3d) Compilations (Soushuuhen) or multiple languages of the same story mixed in one queue
    comp_uids = [u for u in recommended_uids if evidence_map[u].is_compilation]
    if comp_uids and len(items) >= 2:
        names = ", ".join(f"«{evidence_map[u].title[:34]}»" for u in comp_uids[:3])
        warnings.append(OrderWarning(
            severity="warning",
            kind="duplicate_or_alt",
            title="В списке есть сборник (Soushuuhen / Compilation)",
            detail=(
                f"Обнаружен сборник: {names}. Он может дублировать отдельные главы из этой же очереди — "
                "проверьте перед сборкой, чтобы страницы не повторились."
            ),
            uids=comp_uids,
        ))
    langs = {evidence_map[u].lang for u in recommended_uids if evidence_map[u].lang}
    if len(langs) >= 2:
        warnings.append(OrderWarning(
            severity="info",
            kind="duplicate_or_alt",
            title=f"Смешаны разные языки: {', '.join(sorted(langs))}",
            detail="В очереди есть главы на разных языках. Убедитесь, что среди них нет дублей одной и той же главы.",
            uids=list(recommended_uids),
        ))

    # 3e) Missing online coverage
    no_date_uids = [u for u in recommended_uids if not evidence_map[u].best_any_date()[0]]
    if no_date_uids:
        warnings.append(OrderWarning(
            severity="warning" if len(no_date_uids) >= len(items) / 2 else "info",
            kind="missing_coverage",
            title=f"Для {len(no_date_uids)} из {len(items)} глав на сайтах не нашлось даты",
            detail=(
                "Они поставлены в конец или по подсказкам в названии. "
                "Нажмите «Помощь ИИ», чтобы нейросеть или Antigravity/Codex проверили их порядок."
            ),
            uids=no_date_uids,
        ))

    # Pick clean series title & author
    series_title = next((evidence_map[u].series_name for u in recommended_uids if evidence_map[u].series_name), "")
    if not series_title and items:
        series_title = items[0].title or Path(items[0].path).stem
    author = next((evidence_map[u].author for u in recommended_uids if evidence_map[u].author), "")

    n_found = len(items) - len(no_date_uids)
    n_conflicts = sum(1 for w in warnings if w.severity == "conflict")
    if n_conflicts:
        summary = (
            f"Проверено глав: {len(items)} (данные найдены для {n_found}). "
            f"Найдены расхождения между сайтами ({n_conflicts}) — проверьте предупреждения ниже или подключите ИИ."
        )
    elif n_found:
        summary = (
            f"Проверено глав: {len(items)} (данные найдены для {n_found} по {len(source_orders) or 1} источникам). "
            "Существенных противоречий между сайтами не обнаружено."
        )
    else:
        summary = (
            f"Проверено глав: {len(items)}, но на сайтах не удалось найти точных дат. "
            "Попробуйте проверить VPN или нажмите «Помощь ИИ»."
        )

    return OrderReport(
        items=list(items),
        evidence=evidence_map,
        source_orders=source_orders,
        recommended_uids=recommended_uids,
        warnings=warnings,
        series_title=series_title,
        author=author,
        summary=summary,
        fetched_sites=list(fetched_sites),
    )


# --- Live Multi-Site Orchestrator ---
def verify_queue_order(items, store=None, progress=quiet, check=quiet, *,
                       exhentai_cookies=None, delay=0.25) -> OrderReport:
    """Automatically search multiple online catalogs for all queued items and cross-check order."""
    if not items:
        return analyze_order_evidence([], {})

    meta_map = store.all_work_meta() if store else {}
    evidence_map: dict[str, ItemEvidence] = {}
    discovered_dlsite_series: dict[str, online.SeriesListResult] = {}
    discovered_series_urls: list[str] = []
    sites_touched: list[str] = []
    use_ex = online.has_exhentai_cookies(exhentai_cookies)

    def _mark_site(name: str):
        if name not in sites_touched:
            sites_touched.append(name)

    total = len(items)
    stopped_early = False
    for idx, it in enumerate(items, 1):
        try:
            check()
        except online.OnlineError:
            stopped_early = True
            break
        folder_name = Path(it.path).name
        meta = meta_map.get(it.uid, {})
        ev_date, ev_label = extract_event_date(f"{folder_name} {it.title}")
        fam, part_rank, is_comp, is_extra = _title_family_and_rank(it)

        ev = ItemEvidence(
            uid=it.uid,
            folder_name=folder_name,
            title=it.title or Path(it.path).stem,
            author=it.author or "",
            lang=it.lang or "",
            pages=len(it.pages),
            title_jp=meta.get("title_jp", ""),
            series_name=meta.get("series", ""),
            rj_code=(meta.get("rj_code") or (it.parsed.codes[0] if it.parsed.codes else "")),
            event_label=ev_label,
            event_date=ev_date,
            is_compilation=is_comp,
            is_extra=is_extra,
            family_key=fam,
            part_rank=part_rank,
        )
        if ev_date or part_rank is not None:
            note_bits = [b for b in (ev_label, f"ч.{it.number}" if it.number else "", "сборник" if is_comp else "") if b]
            ev.findings["events_titles"] = SourceFinding(
                source_id="events_titles",
                source_label=SOURCE_META["events_titles"][0],
                date=ev_date,
                title=ev.title,
                note=" · ".join(note_bits),
            )
            _mark_site("События и номера")

        progress(idx - 1, total + 1, f"Проверка сайтов ({idx}/{total}): {ev.title[:38]}")

        # Build clean search query
        q_base = online._clean_lookup_query(it)
        q_with_author = f"{it.author} {q_base}".strip() if (it.author and len(q_base) < 10 and not _HAS_JP.search(q_base)) else q_base
        new_tags = []
        new_source_url = ""

        try:
            # 1) E-Hentai (gives Japanese title + upload date + tags)
            if q_with_author and not RJ.fullmatch(q_with_author):
                try:
                    eh_hits = online.search_ehentai(q_with_author, check=check, limit=4)
                    _mark_site("E-Hentai")
                    best_eh = _pick_relevant_hit(eh_hits, it, jp_hint=ev.title_jp)
                    if best_eh:
                        ev.findings["ehentai"] = SourceFinding(
                            source_id="ehentai",
                            source_label=SOURCE_META["ehentai"][0],
                            date=best_eh.date,
                            title=best_eh.title,
                            title_jp=best_eh.title_jp,
                            author=best_eh.author,
                            url=best_eh.url,
                        )
                        if best_eh.title_jp and not ev.title_jp:
                            ev.title_jp = best_eh.title_jp
                        if best_eh.author and not ev.author:
                            ev.author = best_eh.author
                        new_tags.extend(best_eh.tags)
                        new_source_url = new_source_url or best_eh.url
                except online.OnlineError as exc:
                    if "остановлен" in str(exc).casefold():
                        raise

            # 2) ExHentai (if user configured cookies — catches expunged/extra galleries)
            if use_ex and q_with_author and not RJ.fullmatch(q_with_author):
                try:
                    ex_hits = online.search_exhentai(q_with_author, exhentai_cookies, check=check, limit=4)
                    _mark_site("ExHentai")
                    best_ex = _pick_relevant_hit(ex_hits, it, jp_hint=ev.title_jp)
                    if best_ex:
                        ev.findings["exhentai"] = SourceFinding(
                            source_id="exhentai",
                            source_label=SOURCE_META["exhentai"][0],
                            date=best_ex.date,
                            title=best_ex.title,
                            title_jp=best_ex.title_jp,
                            author=best_ex.author,
                            url=best_ex.url,
                        )
                        if best_ex.title_jp and not ev.title_jp:
                            ev.title_jp = best_ex.title_jp
                        if best_ex.author and not ev.author:
                            ev.author = best_ex.author
                        new_tags.extend(best_ex.tags)
                        new_source_url = new_source_url or best_ex.url
                except online.OnlineError as exc:
                    if "остановлен" in str(exc).casefold():
                        raise

            # 3) Chaika Archive (independent JSON archive — fast cross-check!)
            if q_base and not RJ.fullmatch(q_base):
                try:
                    ch_hits = online.search_chaika(q_base, check=check, limit=4)
                    _mark_site("Chaika")
                    best_ch = _pick_relevant_hit(ch_hits, it, jp_hint=ev.title_jp)
                    if best_ch:
                        ev.findings["chaika"] = SourceFinding(
                            source_id="chaika",
                            source_label=SOURCE_META["chaika"][0],
                            date=best_ch.date,
                            title=best_ch.title,
                            title_jp=best_ch.title_jp,
                            author=best_ch.author,
                            url=best_ch.url,
                        )
                        if best_ch.title_jp and not ev.title_jp:
                            ev.title_jp = best_ch.title_jp
                        new_tags.extend(best_ch.tags)
                        new_source_url = new_source_url or best_ch.url
                except online.OnlineError as exc:
                    if "остановлен" in str(exc).casefold():
                        raise

            # 4) DLsite (official Japanese release date & SRI series ID — query by RJ code OR clean JP title!)
            dl_hit = None
            if ev.rj_code:
                try:
                    dl_hit = online.fetch_dlsite_work(ev.rj_code, check=check)
                    _mark_site("DLsite")
                except online.OnlineError as exc:
                    if "остановлен" in str(exc).casefold():
                        raise
            if dl_hit is None:
                jp_q = extract_clean_jp_title(ev.title_jp) if ev.title_jp else (q_base if _HAS_JP.search(q_base) else "")
                if jp_q and len(jp_q) >= 2:
                    try:
                        dl_hits = online.search_dlsite(jp_q, check=check, limit=4)
                        _mark_site("DLsite")
                        dl_hit = _pick_relevant_hit(dl_hits, it, jp_hint=jp_q)
                    except online.OnlineError as exc:
                        if "остановлен" in str(exc).casefold():
                            raise
            if dl_hit:
                ev.findings["dlsite"] = SourceFinding(
                    source_id="dlsite",
                    source_label=SOURCE_META["dlsite"][0],
                    date=dl_hit.date,
                    series=dl_hit.series,
                    title=dl_hit.title,
                    title_jp=dl_hit.title_jp,
                    author=dl_hit.author,
                    rj_code=dl_hit.rj_code,
                    url=dl_hit.url,
                    note=dl_hit.rj_code,
                )
                if dl_hit.rj_code:
                    ev.rj_code = dl_hit.rj_code
                if dl_hit.series:
                    ev.series_name = dl_hit.series
                if dl_hit.title_jp and not ev.title_jp:
                    ev.title_jp = dl_hit.title_jp
                if dl_hit.series_url and dl_hit.series_url not in discovered_series_urls:
                    discovered_series_urls.append(dl_hit.series_url)
                new_tags.extend(dl_hit.tags)
                new_source_url = dl_hit.url or new_source_url

            # 5) AniList fallback when DLsite didn't match (great for tankobon & commercial manga)
            if dl_hit is None and q_base and not ev_label:
                try:
                    al_hits = online.search_anilist(q_base, check=check, limit=3)
                    _mark_site("AniList")
                    best_al = _pick_relevant_hit(al_hits, it, jp_hint=ev.title_jp)
                    if best_al:
                        ev.findings["anilist"] = SourceFinding(
                            source_id="anilist",
                            source_label=SOURCE_META["anilist"][0],
                            date=best_al.date,
                            title=best_al.title,
                            title_jp=best_al.title_jp,
                            author=best_al.author,
                            url=best_al.url,
                            relations=list(best_al.extra),
                        )
                        if best_al.title_jp and not ev.title_jp:
                            ev.title_jp = best_al.title_jp
                        new_tags.extend(best_al.tags)
                except online.OnlineError as exc:
                    if "остановлен" in str(exc).casefold():
                        raise
        except online.OnlineError:
            evidence_map[it.uid] = ev
            stopped_early = True
            break

        # Persist newly discovered metadata to SQLite immediately
        if store and (ev.title_jp or ev.rj_code or ev.series_name or new_tags or ev.best_official_date()[0]):
            from .search import normalize_tags
            merged_tags = normalize_tags([meta.get("tags", ""), *new_tags])
            off_d, _ = ev.best_official_date()
            store.save_work_meta(
                it.uid,
                title_jp=(meta.get("title_jp") or ev.title_jp) or None,
                series=(meta.get("series") or ev.series_name) or None,
                release_date=(meta.get("release_date") or off_d) or None,
                rj_code=(meta.get("rj_code") or ev.rj_code) or None,
                source_url=(meta.get("source_url") or new_source_url) or None,
                tags=merged_tags or None,
            )

        evidence_map[it.uid] = ev
        if idx < total and delay > 0:
            end_t = time.monotonic() + delay
            while time.monotonic() < end_t:
                try:
                    check()
                except online.OnlineError:
                    stopped_early = True
                    break
                time.sleep(0.05)
            if stopped_early:
                break

    # Fill basic local evidence for any unchecked items if user stopped early
    for it in items:
        if it.uid in evidence_map:
            continue
        folder_name = Path(it.path).name
        meta = meta_map.get(it.uid, {})
        ev_date, ev_label = extract_event_date(f"{folder_name} {it.title}")
        fam, part_rank, is_comp, is_extra = _title_family_and_rank(it)
        ev = ItemEvidence(
            uid=it.uid, folder_name=folder_name, title=it.title or Path(it.path).stem,
            author=it.author or "", lang=it.lang or "", pages=len(it.pages),
            title_jp=meta.get("title_jp", ""), series_name=meta.get("series", ""),
            rj_code=(meta.get("rj_code") or (it.parsed.codes[0] if it.parsed.codes else "")),
            event_label=ev_label, event_date=ev_date, is_compilation=is_comp,
            is_extra=is_extra, family_key=fam, part_rank=part_rank,
        )
        if ev_date or part_rank is not None:
            ev.findings["events_titles"] = SourceFinding(
                source_id="events_titles", source_label=SOURCE_META["events_titles"][0],
                date=ev_date, title=ev.title, note=ev_label,
            )
        evidence_map[it.uid] = ev

    # 6) Official DLsite Series Expansion (fetch SRI series order once per discovered series!)
    if discovered_series_urls and not stopped_early:
        progress(total, total + 1, f"Загрузка официального порядка серий DLsite ({len(discovered_series_urls)})…")
        for s_url in discovered_series_urls[:4]:
            try:
                check()
                s_res = online.fetch_dlsite_series(s_url, check=check)
                discovered_dlsite_series[s_url] = s_res
                _mark_site("DLsite (серии)")
            except online.OnlineError:
                continue

        for s_res in discovered_dlsite_series.values():
            for it in items:
                ev = evidence_map[it.uid]
                pos = _match_series_position(it, ev, s_res)
                if pos > 0:
                    dt = s_res.dates[pos - 1] if pos - 1 < len(s_res.dates) else ""
                    ev.findings["dlsite_series"] = SourceFinding(
                        source_id="dlsite_series",
                        source_label=SOURCE_META["dlsite_series"][0],
                        date=dt,
                        position=pos,
                        series=s_res.title,
                        title=s_res.titles[pos - 1],
                        author=s_res.author,
                        url=s_res.url,
                        note=f"#{pos} из {len(s_res.titles)} ({s_res.title})",
                    )
                    if s_res.title and not ev.series_name:
                        ev.series_name = s_res.title

    progress(total + 1, total + 1, "Сверка расхождений между сайтами…")
    report = analyze_order_evidence(items, evidence_map, fetched_sites=sites_touched)
    if stopped_early:
        report.summary = "Поиск остановлен вручную — показаны уже собранные данные. " + report.summary

    # Persist latest order audit into SQLite so Antigravity / Codex MCP can inspect it!
    if store:
        store.set("builder_order_audit", report.to_ai_payload())

    return report
