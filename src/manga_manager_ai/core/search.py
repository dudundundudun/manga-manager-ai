"""Smart local search, tag extraction, multi-criteria filtering, and sorting for Manga Manager AI."""
from collections import Counter
from dataclasses import dataclass, field
from pathlib import Path
import re

from .parser import canonical_author_key, key, natural, norm

# Auto-detected tags from folder/archive names so tag search works immediately out of the box
_AUTO_TAG_PATTERNS = [
    ("full color", re.compile(r"\b(?:full[\s_-]?colou?r|colou?rized)\b|フルカラー|全彩", re.I)),
    ("uncensored", re.compile(r"\b(?:uncensored|decensored|unmosaic)\b|無修正", re.I)),
    ("digital", re.compile(r"\b(?:digital|dl[\s_-]?ban)\b|DL版|デジタル", re.I)),
    ("cg", re.compile(r"\bcg[\s_-]?(?:set|pack|collection)\b|CG集", re.I)),
    ("3d", re.compile(r"(?:\[|\()3d(?:\]|\))|\b3dcg\b", re.I)),
    ("complete", re.compile(r"\b(?:complete|completed|finished)\b|完結", re.I)),
    ("ongoing", re.compile(r"\b(?:ongoing|wip)\b|連載中", re.I)),
    ("anthology", re.compile(r"\banthology\b|アンソロジー", re.I)),
    ("tankobon", re.compile(r"\btankobon\b|単行本", re.I)),
    ("ai", re.compile(r"(?:\[|\()ai(?:\s+generated)?(?:\]|\))", re.I)),
]
_EVENT_TAG_RE = re.compile(r"\(\s*(C\d{2,3}|COMITIA\d+|SC\d+|Reitaisai\d*|Comic1☆?\d*)\s*\)", re.I)

_TOKEN_RE = re.compile(r'[^\s"\']*"[^"]*"|[^\s"\']*\'[^\']*\'|\S+')
_PAGE_EXPR_RE = re.compile(
    r"^(?:(?:стр|страниц[аы]?|pages?|pg|p)\s*[:=]?\s*)?"
    r"(?:(>=|<=|>|<|=)\s*(\d{1,5})|(\d{1,5})\s*[-–—..]+\s*(\d{1,5})|(\d{1,5})\+)$",
    re.I,
)
_YEAR_EXPR_RE = re.compile(
    r"^(?:год|year|y)\s*(>=|<=|>|<|:|=)\s*(\d{4})(?:[-–—](\d{4}))?$",
    re.I,
)
_PREFIX_RE = re.compile(
    r"^(-?)(тег|теги|tag|tags|автор|author|язык|lang|формат|format|серия|series)\s*:\s*(.+)$",
    re.I,
)


def normalize_tags(raw) -> list[str]:
    """Turn a comma/semicolon string or iterable of tags into a clean deduplicated list."""
    if not raw:
        return []
    parts = []
    if isinstance(raw, str):
        parts = re.split(r"[,;\n]+", raw)
    else:
        for entry in raw:
            if isinstance(entry, str):
                parts.extend(re.split(r"[,;\n]+", entry))
    out = []
    seen = set()
    for p in parts:
        clean = " ".join(norm(p).replace("_", " ").split()).strip("# ")
        if not clean:
            continue
        # Strip technical namespace prefix like "female:elf" -> "elf"
        if ":" in clean:
            ns, val = clean.split(":", 1)
            if ns.casefold() in ("female", "male", "mixed", "other", "misc", "parody",
                                 "character", "genre", "theme", "reclass", "cosplayer"):
                clean = val.strip()
        if not clean:
            continue
        k = clean.casefold()
        if k not in seen:
            seen.add(k)
            out.append(clean)
    return out


def format_tags(raw) -> str:
    return ", ".join(normalize_tags(raw))


def item_tags(item, meta=None) -> list[str]:
    """Return all tags for a work: saved DB tags + ComicInfo.xml tags + smart filename auto-tags."""
    collected = []
    if meta and meta.get("tags"):
        collected.extend(normalize_tags(meta["tags"]))
    xml = getattr(item, "xml", None) or {}
    for field_name in ("Tags", "Genre", "Characters"):
        if xml.get(field_name):
            collected.extend(normalize_tags(xml[field_name]))

    # Auto-detect helpful tags from folder/archive name
    raw_name = f"{Path(item.path).name} {item.title}"
    for tag_name, pattern in _AUTO_TAG_PATTERNS:
        if pattern.search(raw_name):
            collected.append(tag_name)
    m_ev = _EVENT_TAG_RE.search(Path(item.path).name)
    if m_ev:
        collected.append(m_ev.group(1).upper())

    return normalize_tags(collected)


@dataclass
class SmartQuery:
    terms: list[str] = field(default_factory=list)
    exclude_terms: list[str] = field(default_factory=list)
    include_tags: list[str] = field(default_factory=list)
    exclude_tags: list[str] = field(default_factory=list)
    author: str = ""
    lang: str = ""
    fmt: str = ""            # "" | "folder" | "archive"
    min_pages: int | None = None
    max_pages: int | None = None
    min_year: int | None = None
    max_year: int | None = None


@dataclass
class SearchFilter:
    query: str = ""
    author_key: str = "__all__"   # "__all__" | "__none__" | canonical_author_key
    author_keys: list[str] = field(default_factory=list)  # multi-selected real author keys
    status: str = "all"           # all | unsorted | ready | tagged | untagged
    lang: str = "all"             # all | __none__ | RU | EN | JP | ...
    fmt: str = "all"              # all | folder | archive
    min_pages: int | None = None
    max_pages: int | None = None
    include_tags: list[str] = field(default_factory=list)
    exclude_tags: list[str] = field(default_factory=list)
    sort_by: str = "author"       # author | pages_desc | pages_asc | size_desc | date_desc | title


def _strip_quotes(val: str) -> str:
    if len(val) >= 2 and val[0] == val[-1] and val[0] in ('"', "'"):
        return val[1:-1]
    return val


def _apply_min(cur, val):
    return val if cur is None else max(cur, val)


def _apply_max(cur, val):
    return val if cur is None else min(cur, val)


def parse_smart_query(text: str) -> SmartQuery:
    """Parse free-form Russian/English search text + optional smart filters."""
    sq = SmartQuery()
    raw = norm(text or "").strip()
    if not raw:
        return sq

    # Pre-parse natural Russian/English multi-word page phrases: "от 50 стр", "до 30 стр", "20-80 стр", "50+ стр"
    def _consume_ot(m):
        sq.min_pages = _apply_min(sq.min_pages, int(m.group(1)))
        return " "

    def _consume_do(m):
        sq.max_pages = _apply_max(sq.max_pages, int(m.group(1)))
        return " "

    def _consume_range_word(m):
        lo, hi = int(m.group(1)), int(m.group(2))
        if lo > hi:
            lo, hi = hi, lo
        sq.min_pages = _apply_min(sq.min_pages, lo)
        sq.max_pages = _apply_max(sq.max_pages, hi)
        return " "

    def _consume_plus_word(m):
        sq.min_pages = _apply_min(sq.min_pages, int(m.group(1)))
        return " "

    raw = re.sub(r"\bот\s+(\d{1,5})\s*(?:стр\.?|страниц[аы]?|pages?|p)\b", _consume_ot, raw, flags=re.I)
    raw = re.sub(r"\bдо\s+(\d{1,5})\s*(?:стр\.?|страниц[аы]?|pages?|p)\b", _consume_do, raw, flags=re.I)
    raw = re.sub(r"\b(\d{1,5})\s*[-–—]\s*(\d{1,5})\s*(?:стр\.?|страниц[аы]?|pages?|p)\b", _consume_range_word, raw, flags=re.I)
    raw = re.sub(r"\b(\d{1,5})\+\s*(?:стр\.?|страниц[аы]?|pages?|p)?\b", _consume_plus_word, raw, flags=re.I)

    tokens = _TOKEN_RE.findall(raw)
    for tok in tokens:
        if tok.startswith(('"', "'")):
            phrase = _strip_quotes(tok).strip()
            if phrase:
                sq.terms.append(phrase)
            continue

        # 1. Hashtag tags: #tag, #"multi word", -#tag, -#"multi word"
        if tok.startswith("-#") and len(tok) > 2:
            sq.exclude_tags.extend(normalize_tags(_strip_quotes(tok[2:])))
            continue
        if tok.startswith("#") and len(tok) > 1:
            sq.include_tags.extend(normalize_tags(_strip_quotes(tok[1:])))
            continue

        # 2. Year expression: год:2025, год>=2023, year:2020-2025
        m_yr = _YEAR_EXPR_RE.match(tok)
        if m_yr:
            op, y1, y2 = m_yr.group(1), int(m_yr.group(2)), m_yr.group(3)
            if y2:
                lo, hi = sorted((y1, int(y2)))
                sq.min_year = _apply_min(sq.min_year, lo)
                sq.max_year = _apply_max(sq.max_year, hi)
            elif op in (":", "="):
                sq.min_year = _apply_min(sq.min_year, y1)
                sq.max_year = _apply_max(sq.max_year, y1)
            elif op == ">=":
                sq.min_year = _apply_min(sq.min_year, y1)
            elif op == ">":
                sq.min_year = _apply_min(sq.min_year, y1 + 1)
            elif op == "<=":
                sq.max_year = _apply_max(sq.max_year, y1)
            elif op == "<":
                sq.max_year = _apply_max(sq.max_year, y1 - 1)
            continue

        # 3. Page expression: >50, <=30, стр:20-80, pages>=100, стр=24
        m_pg = _PAGE_EXPR_RE.match(tok)
        # Only interpret bare "20-80" as page range if preceded by explicit prefix or operator or range with >= 2 digits
        if m_pg:
            op, val, r1, r2, plus_val = m_pg.groups()
            has_prefix = bool(re.match(r"^(?:стр|страниц|page|pg|p)", tok, re.I))
            if op:
                n = int(val)
                if op == ">":
                    sq.min_pages = _apply_min(sq.min_pages, n + 1)
                elif op == ">=":
                    sq.min_pages = _apply_min(sq.min_pages, n)
                elif op == "<":
                    sq.max_pages = _apply_max(sq.max_pages, max(0, n - 1))
                elif op == "<=":
                    sq.max_pages = _apply_max(sq.max_pages, n)
                elif op == "=" and has_prefix:
                    sq.min_pages = _apply_min(sq.min_pages, n)
                    sq.max_pages = _apply_max(sq.max_pages, n)
                else:
                    sq.terms.append(tok)
                continue
            if r1 and r2:
                lo, hi = int(r1), int(r2)
                # Avoid misinterpreting years like 2023-2024 as page counts unless prefixed with стр:/pages:
                if not has_prefix and 1980 <= lo <= 2035 and 1980 <= hi <= 2035:
                    sq.terms.append(tok)
                else:
                    if lo > hi:
                        lo, hi = hi, lo
                    sq.min_pages = _apply_min(sq.min_pages, lo)
                    sq.max_pages = _apply_max(sq.max_pages, hi)
                continue
            if plus_val:
                sq.min_pages = _apply_min(sq.min_pages, int(plus_val))
                continue

        # 4. Key:value prefixes (тег:, автор:, язык:, формат:)
        m_pref = _PREFIX_RE.match(tok)
        if m_pref:
            neg, field_raw, val = m_pref.group(1), m_pref.group(2).casefold(), _strip_quotes(m_pref.group(3)).strip()
            if field_raw in ("тег", "теги", "tag", "tags"):
                if neg:
                    sq.exclude_tags.extend(normalize_tags(val))
                else:
                    sq.include_tags.extend(normalize_tags(val))
                continue
            if field_raw in ("автор", "author"):
                sq.author = val
                continue
            if field_raw in ("язык", "lang"):
                v = val.casefold()
                sq.lang = "__none__" if v in ("нет", "none", "без", "-") else val.upper()
                continue
            if field_raw in ("формат", "format"):
                v = val.casefold()
                if v in ("архив", "archive", "zip", "cbz"):
                    sq.fmt = "archive"
                elif v in ("папка", "folder", "dir"):
                    sq.fmt = "folder"
                continue
            if field_raw in ("серия", "series"):
                sq.terms.append(val)
                continue

        # 5. General exclusion: -word
        if tok.startswith("-") and len(tok) > 1:
            ex = _strip_quotes(tok[1:]).strip()
            if ex:
                sq.exclude_terms.append(ex)
            continue

        sq.terms.append(tok)

    return sq


def _extract_year(meta) -> int | None:
    if not meta:
        return None
    m = re.search(r"\b(19\d{2}|20\d{2})\b", str(meta.get("release_date") or ""))
    return int(m.group(1)) if m else None


def filter_and_sort(items, flt: SearchFilter, *, meta_map=None, ready_uids=(), author_display_map=None):
    """Apply visual filters + smart inline query and sort results cleanly."""
    meta_map = meta_map or {}
    ready_set = set(ready_uids)
    author_display_map = author_display_map or {}
    sq = parse_smart_query(flt.query)

    # Merge explicit UI controls with inline smart tokens
    min_pages = flt.min_pages
    if sq.min_pages is not None:
        min_pages = _apply_min(min_pages, sq.min_pages)
    max_pages = flt.max_pages
    if sq.max_pages is not None:
        max_pages = _apply_max(max_pages, sq.max_pages)

    req_tags = normalize_tags([*flt.include_tags, *sq.include_tags])
    ban_tags = normalize_tags([*flt.exclude_tags, *sq.exclude_tags])
    req_tags_cf = [t.casefold() for t in req_tags]
    ban_tags_cf = [t.casefold() for t in ban_tags]

    eff_lang = flt.lang if flt.lang and flt.lang != "all" else (sq.lang or "all")
    eff_fmt = flt.fmt if flt.fmt and flt.fmt != "all" else (sq.fmt or "all")
    author_sub = key(sq.author) if sq.author else ""
    req_terms = [key(t) for t in sq.terms if key(t)]
    ban_terms = [key(t) for t in sq.exclude_terms if key(t)]

    out = []
    for it in items:
        # 1. Author sidebar filter
        if flt.author_keys:
            allowed_ak = set(flt.author_keys)
            if not it.author or canonical_author_key(it.author) not in allowed_ak:
                continue
        elif flt.author_key == "__none__":
            if it.author:
                continue
        elif flt.author_key and flt.author_key != "__all__":
            if not it.author or canonical_author_key(it.author) != flt.author_key:
                continue

        # 2. Format filter
        if eff_fmt == "archive" and not it.is_archive:
            continue
        if eff_fmt == "folder" and it.is_archive:
            continue

        # 3. Language filter
        if eff_lang == "__none__":
            if it.lang:
                continue
        elif eff_lang != "all":
            if (it.lang or "").upper() != eff_lang.upper():
                continue

        # 4. Page count filter
        pages = len(it.pages)
        if min_pages is not None and pages < min_pages:
            continue
        if max_pages is not None and pages > max_pages:
            continue

        meta = meta_map.get(it.uid) or {}
        tags = item_tags(it, meta)
        tags_cf = [t.casefold() for t in tags]

        # 5. Status filter
        if flt.status == "unsorted" and it.uid in ready_set:
            continue
        if flt.status == "ready" and it.uid not in ready_set:
            continue
        if flt.status == "tagged" and not tags:
            continue
        if flt.status == "untagged" and tags:
            continue

        # 6. Year filter
        if sq.min_year is not None or sq.max_year is not None:
            yr = _extract_year(meta)
            if yr is None:
                continue
            if sq.min_year is not None and yr < sq.min_year:
                continue
            if sq.max_year is not None and yr > sq.max_year:
                continue

        # 7. Author substring filter (from inline автор:...)
        disp_author = (
            author_display_map.get(canonical_author_key(it.author), it.author)
            if it.author else ""
        )
        if author_sub:
            if author_sub not in key(f"{it.author} {disp_author}"):
                continue

        # 8. Tag filters (substring match within normalized tags so #color matches "full color")
        if req_tags_cf:
            if not all(any(rt in t for t in tags_cf) for rt in req_tags_cf):
                continue
        if ban_tags_cf:
            if any(any(bt in t for t in tags_cf) for bt in ban_tags_cf):
                continue

        # 9. Multi-word full-text search across ALL metadata fields
        if req_terms or ban_terms:
            hay = key(" ".join(filter(None, [
                it.title,
                it.author,
                disp_author,
                Path(it.path).name,
                it.translator,
                it.lang,
                " ".join(it.parsed.codes),
                meta.get("title_jp", ""),
                meta.get("series", ""),
                meta.get("rj_code", ""),
                meta.get("release_date", ""),
                meta.get("note", ""),
                " ".join(tags),
                (it.xml or {}).get("Summary", ""),
            ])))
            if req_terms and not all(term in hay for term in req_terms):
                continue
            if ban_terms and any(term in hay for term in ban_terms):
                continue

        out.append(it)

    # Sort
    def _disp_author(it):
        return author_display_map.get(canonical_author_key(it.author), it.author) if it.author else ""

    if flt.sort_by == "pages_desc":
        out.sort(key=lambda it: (-len(it.pages), natural(it.title), natural(it.path)))
    elif flt.sort_by == "pages_asc":
        out.sort(key=lambda it: (len(it.pages), natural(it.title), natural(it.path)))
    elif flt.sort_by == "size_desc":
        out.sort(key=lambda it: (-it.size, natural(it.title), natural(it.path)))
    elif flt.sort_by == "date_desc":
        out.sort(key=lambda it: (
            -(int(re.sub(r"\D", "", str((meta_map.get(it.uid) or {}).get("release_date") or "")[:10]).ljust(8, "0"))
              if re.search(r"\d{4}", str((meta_map.get(it.uid) or {}).get("release_date") or "")) else 0),
            natural(it.title),
        ))
    elif flt.sort_by == "title":
        out.sort(key=lambda it: (natural(it.title or Path(it.path).name), natural(it.path)))
    else:
        out.sort(key=lambda it: (natural(_disp_author(it) or "\uffff"),
                                 natural(it.title), natural(it.path)))
    return out


def collect_facets(items, meta_map=None, *, max_tags=18) -> dict:
    """Summarize popular tags, languages, and page range across the library for quick filter chips."""
    meta_map = meta_map or {}
    tag_counts = Counter()
    tag_display = {}
    langs = Counter()
    max_pages = 0
    for it in items:
        pages = len(it.pages)
        if pages > max_pages:
            max_pages = pages
        if it.lang:
            langs[it.lang.upper()] += 1
        for t in item_tags(it, meta_map.get(it.uid)):
            k = t.casefold()
            tag_counts[k] += 1
            tag_display.setdefault(k, t)
    top_tags = [(tag_display[k], c) for k, c in tag_counts.most_common(max_tags)]
    return {
        "tags": top_tags,
        "languages": [lang for lang, _ in langs.most_common()],
        "max_pages": max_pages,
    }
