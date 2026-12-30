from collections import defaultdict, Counter
from dataclasses import dataclass, field, replace
import hashlib
import json
from pathlib import Path
import re

from .authors import preferred_author_display, resolve_author_alias
from .parser import (MARKS, canonical_author_key, canonical_title, key, natural,
                     number_key, component, similar_titles)
from .scanner import Item
from .chronology import suggest

NEW = "Новые сборники"
CHECK = "Спорные и дубли"
READY = "Готовые сборники"
UPDATE = "Обновления"
SINGLE = "Одиночные"
HIDDEN = "Скрытые"

CATALOG_AUTHOR_FOLDER = "author_folder"
CATALOG_BRACKET_FLAT = "bracket_flat"
CATALOG_TITLE_FLAT = "title_flat"


def catalog_destination(title, author="", layout=CATALOG_AUTHOR_FOLDER):
    """Return (author_subfolder, folder_name) according to the chosen catalog layout."""
    clean_title = safe_name(title or "Без названия")
    clean_author = safe_name(author.strip()) if author and author.strip() else ""
    if layout == CATALOG_AUTHOR_FOLDER:
        return (clean_author or "Без автора"), clean_title
    if layout == CATALOG_BRACKET_FLAT:
        combined = f"[{author.strip()}] {title}" if author and author.strip() else (title or "Без названия")
        return "", safe_name(combined)
    return "", clean_title


def identifier(*parts):
    return hashlib.sha256(json.dumps(parts).encode()).hexdigest()


def safe_name(title):
    name = re.sub(r'[<>:"/\\|?*\x00-\x1f]', "_", title).strip()[:100].rstrip(" .")
    if not name or re.match(r"^(?:con|nul|prn|aux|conin\$|conout\$|(?:com|lpt)[0-9¹²³])\s*(?:\.|$)", name, re.I):
        name = "_" + name
    return name


def human_size(n):
    for unit in ("Б", "КБ", "МБ", "ГБ", "ТБ"):
        if n < 1024:
            return f"{n:.0f} {unit}" if unit == "Б" else f"{n:.1f} {unit}"
        n /= 1024
    return f"{n:.1f} ПБ"


@dataclass
class Slot:
    sid: str
    label: str
    options: list[Item]
    selected: Item | None = None
    excluded: bool = False
    stale: bool = False
    notes: list[str] = field(default_factory=list)
    basis: str = ""

    @property
    def sample(self):
        return self.selected or self.options[0]

    @property
    def status(self):
        if self.excluded:
            return "Исключена"
        if self.stale:
            return "Перепроверить"
        if self.sample.offline:
            return "Недоступна"
        if not self.selected:
            return "Выбрать версию"
        if self.selected.conflicts:
            return "Уточнить"
        if len(self.options) > 1:
            return "Выбрано"
        return "Проверить" if self.notes else "В плане"


@dataclass
class Series:
    sid: str
    title: str
    author: str
    slots: list[Slot]
    total: int = 0
    active: dict | None = None
    category: str = NEW
    errors: list[str] = field(default_factory=list)
    notes: list[str] = field(default_factory=list)
    coverage: str = ""
    partial: bool = False
    hidden: bool = False
    duplicate: bool = False

    @property
    def selected(self):
        return [s.selected for s in self.slots if s.selected and not s.excluded]

    @property
    def page_count(self):
        return sum(len(x.pages) for x in self.selected)

    @property
    def size(self):
        return sum(x.size for x in self.selected)

    @property
    def signature(self):
        return [[it.uid, it.digest, it.volume, it.number, it.marker, it.lang,
                 identifier([p.name for p in it.pages])] for it in self.selected]

    @property
    def changed(self):
        return bool(self.active and (self.signature != self.active["signature"]
                    or self.total != self.active["total"]))

    def assess(self):
        ranges = defaultdict(list)
        identities = set()
        languages = set()
        offline = False
        for slot in self.slots:
            if slot.excluded:
                continue
            it = slot.selected
            if it is None:
                issue = "Файлы изменились, повторите выбор" if slot.stale else "Выберите издание"
                self.errors.append(f"{issue} • {slot.label}")
                continue
            if it.offline:
                offline = True
                self.errors.append(f"Источник недоступен • {slot.label}")
            if it.conflicts:
                self.errors.append(f"{slot.label} • {it.conflicts[0]}")
            if any(not p.size for p in it.pages):
                self.errors.append(f"Пустой файл • {slot.label}")
            if it.lang:
                languages.add(it.lang)
            for page in it.pages:
                if it.is_archive:
                    physical = (page.dev, page.ino, page.name) if page.ino else (Path(it.path), page.name)
                else:
                    physical = (page.dev, page.ino) if page.ino else Path(it.path, page.name)
                if physical in identities:
                    self.errors.append(f"Повторный файл • {slot.label} / {page.name}")
                    break
                identities.add(physical)
            if it.number and not it.marker:
                bounds = number_key(it.number)
                ranges[it.volume].append((bounds[0], bounds[-1], it.number))
            self.notes.extend(f"{slot.label} • {w}" for w in slot.notes)
        if len(languages) > 1:
            self.notes.append("В плане есть разные языки")
        if not self.selected:
            self.errors.append("Нет выбранных глав")
        if any(s.excluded for s in self.slots):
            self.notes.append("Есть на диске, исключены из сборника • " +
                              ", ".join(s.label for s in self.slots if s.excluded))
            self.partial = True

        covered = 0
        missing = []
        for volume, entries in ranges.items():
            previous = None
            for a, b, text in sorted(entries):
                if previous and a <= previous[1]:
                    self.errors.append(f"Пересечение {previous[2]} и {text} • исключите одну позицию")
                if previous and b <= previous[1]:
                    continue
                previous = (a, b, text)
        if len(ranges) <= 1:
            end = 0
            for a, b, text in sorted(next(iter(ranges.values()), [])):
                if a[2:] != ("", "") or a[0] < 1:
                    continue
                if end + 1 < a[0] and (end or self.total):
                    missing.append(interval(end + 1, a[0] - 1))
                covered += max(0, b[0] - max(end, a[0] - 1))
                end = max(end, b[0])
            if self.total and end < self.total:
                missing.append(interval(end + 1, self.total))
            if self.total and (end > self.total or not covered):
                self.errors.append("Проверьте указанное число вышедших глав и номера")
        elif self.total:
            self.errors.append("Для нескольких томов сбросьте общее число глав")
        unresolved = any(not sl.excluded and not sl.selected for sl in self.slots)
        if missing and not unresolved and not offline:
            self.partial = True
            self.notes.insert(0, ("Нет в плане • " if self.total else "Возможный пропуск • ") + ", ".join(missing))
        self.coverage = (f"{covered} из {self.total} вышедших" if self.total
                         else f"В плане • {len(self.selected)} поз.   /   Всего неизвестно")
        if unresolved:
            self.coverage = "Нужно выбрать издание"
        if offline:
            self.coverage = "Источник недоступен"
            self.notes = [w for w in self.notes if not w.startswith(("Нет в плане", "Возможный пропуск"))]
        single = len(self.slots) == 1 and not self.total and not self.active
        if single:
            self.errors.append("Одна позиция • подтвердите число вышедших глав или привяжите другую главу")
        if self.hidden:
            self.category = HIDDEN
            self.errors.append("Серия скрыта")
        elif single and len(self.slots[0].options) == 1 and not self.slots[0].sample.conflicts:
            self.category = SINGLE
        elif self.errors:
            self.category = CHECK
        elif self.active:
            self.category = UPDATE if self.changed else READY
        elif self.duplicate:
            self.category = CHECK


def interval(a, b):
    return str(a) if a == b else f"{a}–{b}"


def order(item):
    return (natural(item.volume), MARKS.get(item.marker, (0, ""))[0],
            number_key(item.number), natural(item.path))


def chapter_label(it):
    if it.release_source:
        return "Выпуск " + it.number
    part = MARKS.get(it.marker, (0, ""))[1]
    if it.number:
        part = (part or ("Главы" if "-" in it.number else "Глава")) + " " + it.number
    return (f"Том {it.volume}  ·  " if it.volume else "") + (part or "Основная часть")


def _resolve_author_names(records):
    """Unify '[Circle (Artist)]' and '[Artist]' under one canonical display name."""
    by_artist = defaultdict(list)
    for it, author, separate in records:
        if not separate and author:
            ak = canonical_author_key(author)
            if ak:
                by_artist[ak].append(author)
    preferred = {}
    for ak, variants in by_artist.items():
        preferred[ak] = preferred_author_display(variants)
    return preferred


def _resolve_title_clusters(records):
    """Cluster punctuation-variant and fuzzy-matching titles within the same author."""
    by_author = defaultdict(list)
    for it, author, separate in records:
        if not separate:
            by_author[key(author)].append(it.title)
    mapping = {}
    for ak, titles in by_author.items():
        unique = list(dict.fromkeys(titles))
        clusters = []
        for title in unique:
            placed = False
            for cluster in clusters:
                # For anonymous items, only unify exact punctuation variants (never fuzzy)
                if ak:
                    matched = any(similar_titles(title, member) for member in cluster)
                else:
                    matched = canonical_title(title) and canonical_title(title) == canonical_title(cluster[0])
                if matched:
                    cluster.append(title)
                    placed = True
                    break
            if not placed:
                clusters.append([title])
        for cluster in clusters:
            # Prefer clean title with normal punctuation (shortest non-truncated or most frequent)
            counts = Counter(t for t in titles if t in cluster)
            rep = max(cluster, key=lambda t: (counts[t], -len(t) if len(t) > 120 else len(t)))
            for member in cluster:
                mapping[(ak, member)] = rep
    return mapping


def group(items, decisions, active=None):
    active = active or {}
    groups = defaultdict(list)
    copies = Counter(i.digest for i in items if i.digest and not i.digest.startswith("meta:"))
    stories = {uid: (sid, story, story["positions"][n - 1] if "positions" in story else n, digest)
               for (kind, sid), story in decisions.items() if kind == "story"
               for n, (uid, digest) in enumerate(story["entries"], 1)}
    prepared = []
    for it in items:
        edit = decisions.get(("edit", it.uid))
        if edit:
            if edit["digest"] == it.digest:
                it = replace(it, **edit["fields"], conflicts=[], warnings=it.warnings + ["Ручная правка"])
            else:
                it = replace(it, conflicts=it.conflicts + ["Файлы изменились после правки"])
        if it.uid in stories:
            sid, story, n, digest = stories[it.uid]
            conflicts = list(it.conflicts)
            if it.digest != digest:
                conflicts.append("Состав изменился • перепроверьте ручной сборник")
            groups[sid].append(replace(it, title=story["title"], author=story["author"],
                                       number=str(n), marker="", volume="", conflicts=conflicts))
            continue
        if not edit and not decisions.get(("split", it.uid)):
            it = suggest(it)
        author = resolve_author_alias(it.author, decisions)
        separate = bool(decisions.get(("split", it.uid)))
        prepared.append((it, author, separate))

    author_map = _resolve_author_names(prepared)
    unified = []
    for it, author, separate in prepared:
        if not separate and author:
            author = author_map.get(canonical_author_key(author), author)
        unified.append((it, author, separate))
    title_map = _resolve_title_clusters(unified)

    for it, author, separate in unified:
        group_title = it.title if separate else title_map.get((key(author), it.title), it.title)
        sid = identifier(key(group_title), key(author), it.uid if separate else "")
        groups[sid].append(replace(it, author=author, title=group_title))

    result = []
    for sid, members in groups.items():
        story = decisions.get(("story", sid))
        evidence = story.get("evidence") if story else None
        positions = defaultdict(list)
        for it in sorted(members, key=order):
            slot_key = identifier(sid, key(it.volume), number_key(it.number), MARKS.get(it.marker, (0,))[0])
            positions[slot_key].append(it)
        slots = []
        duplicate = False
        for token, options in positions.items():
            slot = Slot(token, chapter_label(options[0]), options)
            if evidence:
                slot.label = f"{evidence['unit']} {options[0].number}"
                position = story["positions"].index(int(options[0].number))
                slot.basis = "Оглавление · " + evidence["reasons"][position]
            choice = decisions.get(("choice", token))
            if choice == "skip":
                slot.excluded = True
            elif choice:
                slot.selected = next((o for o in options if [o.uid, o.digest] == choice), None)
                slot.stale = not slot.selected
            elif len(options) == 1:
                slot.selected = options[0]
            if any(copies[o.digest] > 1 for o in options):
                duplicate = True
                slot.notes.append("Есть точные копии страниц всей главы")
            if slot.selected:
                slot.notes.extend(slot.selected.warnings)
            slots.append(slot)
        sequence = decisions.get(("order", sid), [])
        if sequence:
            priorities = {token: i for i, token in enumerate(sequence)}
            slots.sort(key=lambda slot: priorities.get(slot.sid, len(sequence)))
        s = Series(sid, members[0].title, members[0].author, slots,
                   decisions.get(("total", sid), 0), active.get(sid),
                   hidden=bool(decisions.get(("hide", sid))), duplicate=duplicate)
        s.assess()
        if story:
            if evidence:
                s.notes.insert(0, f"Оглавление от {evidence['checked']}  •  {evidence['source']}")
                count = evidence["count"]
                present = {int(it.number) for it in s.selected}
                if not s.total and not s.errors:
                    s.coverage = f"В плане • {len(present)} из {count} позиций оглавления"
                missing = sorted(set(range(1, count + 1)) - present)
                if missing:
                    s.partial = True
                    s.notes.insert(0, "Вне плана по оглавлению • " + ", ".join(map(str, missing)))
            else:
                s.notes.insert(0, "Ручной сборник • порядок задан пользователем")
            if len(members) != len(story["entries"]):
                s.errors.append("Доступны не все папки ручного сборника • проверьте состав")
        source = next((m.release_source for m in members if m.release_source), None)
        if source:
            s.notes.insert(0, "Предложен порядок цифровых выпусков. Номера условные • " + source)
        result.append(s)
    return sorted(result, key=lambda s: natural(s.title))


def custom_series(title, author, items, sid=None, active=None):
    """Build a ready-to-publish Series directly from an ordered list of 1+ items."""
    sid = sid or identifier("custom", key(title), key(author), *[it.uid for it in items])
    slots = []
    for i, it in enumerate(items, 1):
        slot_id = identifier(sid, i, it.uid)
        ordered = replace(it, number=str(i), volume="", marker="")
        slots.append(Slot(slot_id, f"Часть {i}", [ordered], selected=ordered))
    s = Series(sid, title.strip(), author.strip(), slots, total=0, active=active)
    s.assess()
    s.errors = [e for e in s.errors if not e.startswith("Одна позиция")]
    s.coverage = f"Глав в сборке • {len(items)}" if not s.errors else s.coverage
    if not s.errors and s.active:
        s.category = UPDATE if s.changed else READY
    elif not s.errors:
        s.category = NEW
    return s


def page_names(series, min_digits=4):
    width = max(min_digits, len(str(series.page_count)))
    n = 0
    for it in series.selected:
        for page in it.pages:
            n += 1
            yield it, page, f"{n:0{width}d}{Path(page.name).suffix}"
