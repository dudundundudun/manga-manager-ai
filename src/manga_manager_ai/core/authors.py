"""Author normalization, alias chaining, safe merging/unmerging, and duplicate detection."""
from collections import Counter, defaultdict
from dataclasses import dataclass, replace
from difflib import SequenceMatcher
import re

from .parser import canonical_author_key, canonical_title, clean_author_name, key, natural, norm, similar_titles

_COLLAB_SEPS = ("×", "x", "&", "+", "/", "・", "×", "✕", "✖")
_NON_WORD_RE = re.compile(r"[\W_]+", re.UNICODE)
_HAS_LATIN_OR_CYR = re.compile(r"[a-zа-яё]", re.I)


def _alnum_key(value: str) -> str:
    return _NON_WORD_RE.sub("", key(value))


def _circle_part(author: str) -> str:
    text = norm(author)
    m = re.fullmatch(r"(.+?)\s*\(([^()]+)\)", text)
    return m.group(1).strip() if m else ""


def _author_tokens(author: str) -> set[str]:
    """Split an author label into meaningful normalized parts (circle, artist, aliases)."""
    text = norm(author)
    if not text:
        return set()
    parts = re.split(r"[(),|×/]+", text)
    out = set()
    for p in parts:
        k = key(p)
        if len(k) >= 3:
            out.add(k)
        ak = _alnum_key(p)
        if len(ak) >= 4:
            out.add(ak)
    return out


def preferred_author_display(variants) -> str:
    """Pick the cleanest human-readable display name among variants sharing one canonical key."""
    cleaned = [clean_author_name(v) for v in variants if v and clean_author_name(v)]
    if not cleaned:
        return ""
    counts = Counter(cleaned)

    def rank(name: str):
        has_parens = "(" in name and ")" in name
        no_comma_pipe = "," not in name and "|" not in name
        has_caps = any(ch.isupper() for ch in name)
        return (has_parens, no_comma_pipe, has_caps, counts[name], len(name))

    return max(counts, key=rank)


def build_author_display_map(items) -> dict[str, str]:
    """Map canonical_author_key -> preferred display name for a list of items."""
    buckets = defaultdict(list)
    for it in items:
        if it.author:
            ak = canonical_author_key(it.author)
            if ak:
                buckets[ak].append(it.author)
    return {ak: preferred_author_display(names) for ak, names in buckets.items()}


def resolve_author_alias(author: str, decisions: dict) -> str:
    """Follow saved ('alias', ...) decisions safely across raw keys, canonical keys, and chains."""
    current = clean_author_name(author or "")
    if not current or not decisions:
        return current
    visited = set()
    for _ in range(12):
        raw_k = key(current)
        can_k = canonical_author_key(current)
        if raw_k in visited:
            break
        visited.add(raw_k)
        nxt = decisions.get(("alias", raw_k))
        if nxt is None and can_k and can_k != raw_k:
            nxt = decisions.get(("alias", can_k))
        if not nxt:
            break
        nxt_clean = clean_author_name(str(nxt))
        if not nxt_clean or key(nxt_clean) == raw_k:
            break
        current = nxt_clean
    return current


def apply_effective_items(items, decisions: dict):
    """Apply user manual edits & chained author aliases to scanned items for display."""
    result = []
    for it in items:
        edit = decisions.get(("edit", it.uid))
        if edit and edit.get("digest") == it.digest:
            it = replace(it, **edit["fields"], conflicts=[])
        if it.author:
            resolved = resolve_author_alias(it.author, decisions)
            if resolved != it.author:
                it = replace(it, author=resolved)
        result.append(it)
    return result


def match_existing_author(candidate: str, existing_display_map: dict[str, str]) -> str:
    """Match a newly found online/AI author to an existing library author format if equivalent."""
    clean = clean_author_name(candidate or "")
    if not clean or not existing_display_map:
        return clean
    can_k = canonical_author_key(clean)
    if can_k and can_k in existing_display_map:
        return existing_display_map[can_k]
    cand_alnum = _alnum_key(can_k or clean)
    if len(cand_alnum) >= 4:
        for ak, disp in existing_display_map.items():
            if _alnum_key(ak) == cand_alnum or _alnum_key(disp) == cand_alnum:
                return disp
    return clean


def merge_authors_in_store(store, raw_items, decisions: dict, source_keys, target_name: str) -> dict:
    """Persistently merge/rename one or more author groups (by canonical key) into target_name.

    Handles raw scanned authors, manually edited items ('edit' decisions), and previously
    merged aliases so chains never break and no items are left behind.
    """
    target = clean_author_name(target_name)
    if not target:
        raise ValueError("Имя автора не может быть пустым.")
    src_set = {k for k in source_keys if k and k not in ("__all__", "__none__")}
    if not src_set:
        return {"affected_items": 0, "aliases_written": 0}

    target_raw_k = key(target)
    target_can_k = canonical_author_key(target)

    # Gather every author string (raw, edited, and resolved) that currently lands in src_set
    raw_variants = {}  # subject_key -> human label
    affected_items = 0
    for it in raw_items:
        edit = decisions.get(("edit", it.uid))
        base_author = (
            edit["fields"].get("author", "")
            if (edit and edit.get("digest") == it.digest)
            else it.author
        )
        if not base_author:
            continue
        effective = resolve_author_alias(base_author, decisions)
        eff_k = canonical_author_key(effective)
        if eff_k in src_set:
            affected_items += 1
            for cand in (base_author, effective):
                rk = key(cand)
                if rk:
                    raw_variants.setdefault(rk, cand)

    # Re-point any existing alias entries that currently resolve into src_set
    for (kind, subj), val in list(decisions.items()):
        if kind != "alias" or not subj or not val:
            continue
        resolved_val = resolve_author_alias(str(val), decisions)
        if canonical_author_key(resolved_val) in src_set or subj in src_set:
            raw_variants.setdefault(subj, str(val))

    # Also include canonical keys themselves if they differ from target
    for sk in src_set:
        raw_variants.setdefault(sk, sk)

    # Clear any old alias on the target itself so we never create a cycle
    if ("alias", target_raw_k) in decisions:
        store.decide("alias", target_raw_k, None)
    if target_can_k and target_can_k != target_raw_k and ("alias", target_can_k) in decisions:
        # Only clear if target_can_k is being merged as the destination itself
        if target_can_k in src_set or key(str(decisions.get(("alias", target_can_k), ""))) != target_raw_k:
            store.decide("alias", target_can_k, None)

    written = 0
    for subj_k, label in raw_variants.items():
        if subj_k == target_raw_k:
            continue
        # Avoid redundant alias from target's own canonical key to target when target is already canonical
        if subj_k == target_can_k and key(target) == target_can_k:
            continue
        store.decide("alias", subj_k, target, label)
        written += 1

    return {"affected_items": affected_items, "aliases_written": written}


def aliases_for_author(author_key: str, display_name: str, store) -> list[dict]:
    """Return saved alias entries that currently point to this author group (for viewing/unmerging)."""
    if not store or not author_key or author_key in ("__all__", "__none__"):
        return []
    decisions = store.decisions()
    rows = store.db.execute(
        "SELECT subject, label, value FROM decisions WHERE kind='alias' ORDER BY subject"
    ).fetchall()
    out = []
    for r in rows:
        subj = r["subject"]
        val = resolve_author_alias(str(decisions.get(("alias", subj), "")), decisions)
        if canonical_author_key(val) == author_key:
            label_txt = (r["label"] or subj).strip()
            # Hide self-equivalent canonical alias if identical to display name
            if key(label_txt) == key(display_name):
                continue
            out.append({
                "subject": subj,
                "label": label_txt,
                "target": val,
            })
    return out


def unmerge_author_aliases(store, subjects) -> int:
    """Remove selected ('alias', subject) entries so merged authors split back cleanly."""
    removed = 0
    for subj in subjects:
        if subj:
            store.decide("alias", subj, None)
            removed += 1
    return removed


@dataclass(frozen=True)
class DuplicateAuthorPair:
    key_a: str
    name_a: str
    count_a: int
    key_b: str
    name_b: str
    count_b: int
    suggested_name: str
    reason: str
    confidence: str  # "high" | "medium"


def _pick_pair_winner(name_a: str, count_a: int, name_b: str, count_b: int) -> str:
    """Choose the best default surviving name when merging two author entries."""
    def score(name: str, count: int):
        has_parens = "(" in name and ")" in name
        no_collab = not any(sep in name for sep in ("×", "✕", "✖"))
        no_comma_pipe = "," not in name and "|" not in name
        has_caps = any(ch.isupper() for ch in name)
        return (has_parens and no_collab, count, no_collab, no_comma_pipe, has_caps, -len(name))

    return name_a if score(name_a, count_a) >= score(name_b, count_b) else name_b


def find_duplicate_author_candidates(items, display_map: dict[str, str] | None = None) -> list[DuplicateAuthorPair]:
    """Detect likely duplicate author entries (typos, spacing, collab suffixes, same circle)."""
    if display_map is None:
        display_map = build_author_display_map(items)
    counts = Counter()
    for it in items:
        if it.author:
            ak = canonical_author_key(it.author)
            if ak:
                counts[ak] += 1

    entries = []
    for ak, cnt in counts.items():
        disp = display_map.get(ak, ak)
        entries.append((
            ak,
            disp,
            cnt,
            _alnum_key(ak),
            _alnum_key(disp),
            _alnum_key(_circle_part(disp)),
            _author_tokens(disp),
        ))
    entries.sort(key=lambda e: natural(e[1]))

    pairs = []
    seen = set()
    n = len(entries)
    for i in range(n):
        ak_a, name_a, cnt_a, al_a, dal_a, circ_a, tok_a = entries[i]
        for j in range(i + 1, n):
            ak_b, name_b, cnt_b, al_b, dal_b, circ_b, tok_b = entries[j]
            pair_id = (ak_a, ak_b)
            if pair_id in seen:
                continue

            reason = ""
            confidence = "medium"

            # 1. Exact alphanumeric match (only differs by spaces, punctuation, symbols)
            if len(al_a) >= 4 and (al_a == al_b or (len(dal_a) >= 4 and dal_a == dal_b)):
                reason = "Отличаются только пробелами или знаками"
                confidence = "high"

            # 2. Same circle name in 'Circle (Artist)' (e.g. romaji vs kana artist, or co-author)
            elif circ_a and circ_b and len(circ_a) >= 4 and circ_a == circ_b:
                reason = "Один и тот же кружок"
                confidence = "high"

            # 3. Collab / sub-brand suffix like "ANIM" vs "ANIM×ノーリミット"
            else:
                ka, kb = key(name_a), key(name_b)
                short_k, long_k = (ka, kb) if len(ka) <= len(kb) else (kb, ka)
                if len(short_k) >= 3 and long_k.startswith(short_k):
                    rest = long_k[len(short_k):].lstrip()
                    if rest and rest[0] in ("×", "✕", "✖", "/", "+", "&", "・", "("):
                        reason = "Похоже на совместный релиз / вариант имени"
                        confidence = "high"

            # 4. Shared alias / circle token across '|' or ',' (e.g. 'walter wolf | ...' or circle match)
            if not reason:
                shared = tok_a & tok_b
                if any(len(t) >= 5 for t in shared):
                    # Check if both have different explicit artists inside parens — keep medium
                    reason = "Совпадает часть имени или псевдоним"
                    confidence = "medium"

            # 5. Probable typo / minor romanization difference on Latin/Cyrillic names
            if not reason and len(al_a) >= 6 and len(al_b) >= 6:
                if _HAS_LATIN_OR_CYR.search(al_a) and _HAS_LATIN_OR_CYR.search(al_b):
                    if abs(len(al_a) - len(al_b)) <= 2 and al_a[0] == al_b[0]:
                        ratio = SequenceMatcher(None, al_a, al_b).ratio()
                        if ratio >= 0.87:
                            reason = "Очень похожие имена (возможна опечатка)"
                            confidence = "high" if ratio >= 0.90 else "medium"

            if reason:
                seen.add(pair_id)
                winner = _pick_pair_winner(name_a, cnt_a, name_b, cnt_b)
                pairs.append(DuplicateAuthorPair(
                    key_a=ak_a, name_a=name_a, count_a=cnt_a,
                    key_b=ak_b, name_b=name_b, count_b=cnt_b,
                    suggested_name=winner,
                    reason=reason,
                    confidence=confidence,
                ))

    pairs.sort(key=lambda p: (0 if p.confidence == "high" else 1, -(p.count_a + p.count_b), natural(p.name_a)))
    return pairs


_TITLE_STOP_WORDS = {
    "the", "and", "for", "with", "from", "that", "this", "into", "your", "his", "her",
    "our", "was", "were", "are", "not", "but", "all", "one", "two", "part", "vol", "volume",
    "ch", "chap", "chapter", "chapters", "side", "story", "stories", "extra", "omake",
    "bangai", "bangaihen", "special", "bonus", "compilation", "soushuuhen", "kanketsuhen",
    "final", "epilogue", "prologue", "digital", "english", "russian", "japanese", "mtl",
    "raw", "decensored", "uncensored", "censored", "full", "color", "comic", "anthology",
    "doujinshi", "manga", "original", "zenpen", "chuhen", "kouhen", "zoku", "hen", "edition",
    "no", "ga", "wa", "wo", "ni", "de", "to", "mo", "kara", "made", "shita", "suru", "iru",
    "aru", "naru", "koto", "mono", "hito", "boku", "ore", "watashi", "kimi", "kanojo",
    "tsuma", "haha", "mama", "ane", "imouto", "sensei", "shoujo", "otoko", "onna", "sex",
    "hentai", "netorare", "ntr", "love", "girl", "girls", "boy", "boys", "wife", "mother",
    "sister", "brother", "school", "class", "summer", "winter", "night", "morning",
    "эпилог", "пролог", "глава", "том", "часть", "бонус", "экстра", "история", "манга",
}

_SERIES_NOISE_RE = re.compile(
    r"\s*(?:\([^()]*\)|~[^~]*~|～[^～]*～|\b(?:side\s+story|extra|omake|bangaihen|soushuu(?:hen)?|"
    r"kanketsuhen|compilation|vol(?:ume)?\.?\s*\d+|ch(?:ap(?:ter)?)?\.?\s*\d+(?:\s*[-–—]\s*\d+)?|"
    r"part\.?\s*\d+)\b)\s*",
    re.I,
)
_GENERIC_UNASSIGNED_TITLES = {
    "original", "extra", "omake", "bonus", "untitled", "manga", "doujinshi", "anthology",
    "манга", "разное", "новое", "без названия", "сборник",
}


def base_series_title(title: str) -> str:
    """Strip magazine tags, chapter/volume numbers, and side-story markers to get core series title."""
    s = norm(title or "")
    if not s:
        return ""
    s = re.sub(r"\[[^\]]*\]", " ", s)
    s = _SERIES_NOISE_RE.sub(" ", s)
    s = re.sub(r"(?:^|\s)_+|_+(?:\s|$)", " ", s)
    s = re.sub(r"[\s_-]+\d{1,3}\s*$", "", s)
    return " ".join(s.split()).strip(" ._-~|")


def _title_tokens(title: str) -> set[str]:
    """Extract distinctive lowercase word & hyphenated-compound tokens from a manga title."""
    s = norm(title or "").casefold()
    if not s:
        return set()
    out = set()
    # Keep hyphenated compounds like "tanaka-kun" as high-signal tokens
    for comp in re.findall(r"[a-zа-яё]{3,}-[a-zа-яё]{2,}", s):
        if comp not in _TITLE_STOP_WORDS:
            out.add(comp)
    for word in re.findall(r"[a-zа-яё]{3,}|[\u3040-\u30ff\u4e00-\u9fff]{3,}", s):
        if word not in _TITLE_STOP_WORDS and not word.isdigit():
            out.add(word)
    return out


@dataclass(frozen=True)
class TitleAuthorSuggestion:
    item: object
    author_key: str
    author_name: str
    confidence: str     # "exact" | "probable"
    matched_title: str
    matched_count: int
    reason: str


def suggest_authors_from_library(
    items,
    display_map: dict[str, str] | None = None,
) -> list[TitleAuthorSuggestion]:
    """Match unassigned items against titles of already-assigned works in the same library.

    Never inspects author names during keyword matching (titles only) so an author's name
    cannot accidentally hijack an unrelated title.
    """
    if display_map is None:
        display_map = build_author_display_map(items)

    assigned = [it for it in items if it.author]
    unassigned = [it for it in items if not it.author and not it.offline]
    if not assigned or not unassigned:
        return []

    # Index assigned works by author (titles only!)
    author_works: dict[str, list[tuple[object, str, str, set[str]]]] = defaultdict(list)
    exact_index: dict[str, dict[str, list[str]]] = defaultdict(lambda: defaultdict(list))
    author_token_works: dict[str, dict[str, list[str]]] = defaultdict(lambda: defaultdict(list))
    token_author_df: Counter = Counter()

    for it in assigned:
        ak = canonical_author_key(it.author)
        if not ak:
            continue
        base = base_series_title(it.title) or it.title
        c_base = canonical_title(base)
        c_full = canonical_title(it.title)
        toks = _title_tokens(base) | _title_tokens(it.title)
        author_works[ak].append((it, base, c_base, toks))
        if len(c_base) >= 4:
            exact_index[c_base][ak].append(base)
        if len(c_full) >= 4 and c_full != c_base:
            exact_index[c_full][ak].append(it.title)
        for tok in toks:
            author_token_works[ak][tok].append(it.title)

    for ak, tok_map in author_token_works.items():
        for tok in tok_map:
            token_author_df[tok] += 1

    suggestions: list[TitleAuthorSuggestion] = []
    for u in unassigned:
        u_base = base_series_title(u.title) or u.title
        c_u_base = canonical_title(u_base)
        c_u_full = canonical_title(u.title)
        if not c_u_base or len(c_u_base) < 4 or key(u_base) in _GENERIC_UNASSIGNED_TITLES:
            continue

        # --- Tier 1: Exact or similar title match in existing library ---
        exact_by_author: dict[str, list[str]] = defaultdict(list)
        seen_ck = set()
        for ck in (c_u_base, c_u_full):
            if ck and ck not in seen_ck and ck in exact_index:
                seen_ck.add(ck)
                for ak, titles in exact_index[ck].items():
                    exact_by_author[ak].extend(titles)

        if not exact_by_author:
            for ak, works in author_works.items():
                for other, o_base, _c_o, _toks in works:
                    if similar_titles(u_base, o_base) or similar_titles(u.title, other.title):
                        exact_by_author[ak].append(o_base or other.title)

        if exact_by_author:
            ranked_exact = sorted(exact_by_author.items(), key=lambda kv: -len(kv[1]))
            best_ak, best_titles = ranked_exact[0]
            # Require unique author OR overwhelming majority (>= 3x)
            if len(ranked_exact) == 1 or len(best_titles) >= 3 * len(ranked_exact[1][1]):
                sample = best_titles[0]
                disp = display_map.get(best_ak, best_ak)
                cnt = len(best_titles)
                suggestions.append(TitleAuthorSuggestion(
                    item=u,
                    author_key=best_ak,
                    author_name=disp,
                    confidence="exact",
                    matched_title=sample,
                    matched_count=cnt,
                    reason=f"Точное совпадение названия в библиотеке: «{sample}» ({cnt} раб.)",
                ))
                continue

        # --- Tier 2: Distinctive series keyword / prefix match ---
        u_toks = _title_tokens(u_base) | _title_tokens(u.title)
        if not u_toks:
            continue

        scored = []
        for ak, tok_map in author_token_works.items():
            shared = u_toks & tok_map.keys()
            rare = [t for t in shared if token_author_df[t] <= 4]
            if not rare:
                continue
            score = 0.0
            has_unique_long = False
            matched_titles_set = []
            for t in rare:
                df = token_author_df[t]
                weight = 1.0 / df
                if "-" in t and len(t) >= 6:
                    weight += 1.8
                    if df == 1:
                        has_unique_long = True
                elif len(t) >= 7:
                    weight += 1.0
                    if df == 1:
                        has_unique_long = True
                score += weight
                for mt in tok_map[t]:
                    if mt not in matched_titles_set:
                        matched_titles_set.append(mt)

            # Bonus if core normalized title is contained in an author's title (len >= 6)
            sub_hit = False
            if len(c_u_base) >= 6:
                for _other, o_base, c_o, _t in author_works[ak]:
                    if c_o and (c_u_base in c_o or (len(c_o) >= 6 and c_o in c_u_base)):
                        score += 1.5
                        sub_hit = True
                        if o_base not in matched_titles_set:
                            matched_titles_set.insert(0, o_base)
                        break

            # Strong-evidence guardrail: prevent weak 1-common-word false positives
            if has_unique_long or sub_hit or (len(rare) >= 2 and any(len(t) >= 5 for t in rare)):
                scored.append((score, ak, matched_titles_set))

        if scored:
            scored.sort(key=lambda x: (-x[0], -len(x[2])))
            best_score, best_ak, m_titles = scored[0]
            second_score = scored[1][0] if len(scored) > 1 else 0.0
            if best_score >= 1.5 and (second_score == 0.0 or best_score >= 1.45 * second_score):
                disp = display_map.get(best_ak, best_ak)
                sample = m_titles[0] if m_titles else u_base
                cnt = len(m_titles)
                suggestions.append(TitleAuthorSuggestion(
                    item=u,
                    author_key=best_ak,
                    author_name=disp,
                    confidence="probable",
                    matched_title=sample,
                    matched_count=cnt,
                    reason=f"Похожее название уже есть у автора: «{sample[:48]}» ({cnt} раб.)",
                ))

    suggestions.sort(key=lambda s: (0 if s.confidence == "exact" else 1, -s.matched_count, natural(s.item.title)))
    return suggestions
