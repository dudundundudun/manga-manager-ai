"""Propose local editions for a numbered catalog. No filesystem writes or implicit decisions."""
from contextlib import ExitStack
from dataclasses import dataclass, field, replace
from pathlib import Path
import random
import re

from . import local_ai
from .catalog import Catalog, names
from .authors import resolve_author_alias
from .chronology import canonical
from .models import resolve
from .parser import key, parse, norm
from .planner import identifier
from .scanner import Item, quiet
from .. import diagnostics as diag


@dataclass
class Candidate:
    item: Item
    title: str
    author: str
    reason: str = ""


@dataclass
class Research:
    catalog: Catalog
    rows: list[list[Candidate]]
    model_name: str = ""
    engine: str = ""
    considered: int = 0
    requests: int = 0
    cached: int = 0
    failure: str = ""
    unmatched: int = 0
    unanswered: int = 0
    rejected: int = 0
    proposed: dict = field(default_factory=dict)

    @property
    def found(self):
        return sum(bool(row) for row in self.rows)

    def story(self, choices):
        if len(choices) != len(self.rows):
            raise ValueError("Изменилась длина оглавления.")
        entries, positions, reasons = [], [], []
        for num, (row, choice) in enumerate(zip(self.rows, choices), 1):
            if choice is None:
                continue
            if not any(choice is c for c in row) or choice.item.offline or choice.item.conflicts:
                raise ValueError("Проверьте состав изданий.")
            if any(uid == choice.item.uid or digest == choice.item.digest for uid, digest in entries):
                raise ValueError("Одно издание или его копия выбраны дважды.")
            entries.append([choice.item.uid, choice.item.digest])
            positions.append(num)
            reasons.append(choice.reason)
        if len(entries) < 2:
            raise ValueError("Для сборника нужны как минимум две позиции.")
        cat = self.catalog
        return dict(title=cat.title, author=next(iter(cat.authors), ""), entries=entries,
                    positions=positions, evidence=dict(source=cat.source, checked=cat.checked,
                    unit=cat.unit, count=len(cat.titles), reasons=reasons,
                    model=self.model_name, engine=self.engine))


def available(items, series, decisions, sid):
    # Never use heuristic numbers, titles or authors assigned by the old planner.
    allowed = {it.uid for s in series if not s.hidden and
               (s.sid == sid or ("story", s.sid) not in decisions)
               for sl in s.slots if not sl.excluded and not sl.stale
               for it in sl.options if not it.conflicts and not it.offline}
    result = []
    for item in items:
        if item.uid not in allowed or decisions.get(("split", item.uid)):
            continue
        edit = decisions.get(("edit", item.uid))
        if edit:
            if edit["digest"] != item.digest:
                continue
            item = replace(item, **edit["fields"], conflicts=[])
        author = resolve_author_alias(item.author, decisions)
        if author != item.author:
            item = replace(item, author=author)
        result.append(item)
    return result


def describe(item):
    # Strip convention and translation tags. Keep subtitle numbers even if a
    # neighboring folder made the scanner infer a chapter number.
    p = item.parsed
    clean = re.sub(r"^\((?:C\d+|COMITIA\s*\d+|同人誌)\)\s*", "", p.raw, flags=re.I)
    if clean != p.raw:
        p = parse(clean)
    title = item.title
    if not item.xml.get("Series") and ("Номер предположен по соседним папкам" in item.warnings
                                      or p is not item.parsed):
        title = p.title or title
    title = re.sub(r"\{[^{}]*\}", "", title)
    title = " ".join(norm(title).split())
    return Candidate(item, title, item.author or p.author)


def safe_title(title):
    return (0 < len(title) <= 400 and bool(canonical(title))
            and not re.search(r"\\|(?:^|\s)(?:[a-z]:)?/|://|www\.|[\x00-\x1f]", title, re.I))


def compatible(items, catalog):
    for item in items:
        if item.conflicts or item.offline:
            continue
        if (not item.parsed.title and not item.xml.get("Series")
                and item.title in (Path(item.root).name, Path(item.path).name)):
            # A bare page folder number is not a title. Its inferred parent
            # could even be the library root.
            continue
        c = describe(item)
        if c.author and catalog.authors and not catalog.recognizes(c.author):
            continue
        if canonical(c.title):
            yield c


def batches(catalog):
    # The model sees opaque IDs, never volume numbers, local paths or pages.
    numbers = list(range(1, len(catalog.titles) + 1))
    random.Random(631).shuffle(numbers)
    group, length = {}, 0
    for n in numbers:
        value = catalog.titles[n - 1]
        if len(group) == 24 or length + len(value.encode()) > 2600:
            yield group
            group, length = {}, 0
        group[chr(65 + len(group))] = n
        length += len(value.encode())
    if group:
        yield group


def suffix_position(titles, proposed, query, local):
    """Disambiguate e.g. 'Sea' vs 'Sea 2' only with a corroborated title pair."""
    def split(title):
        m = re.fullmatch(r"(.+?)([0-9]+)?", canonical(title))
        return m.groups() if m else ("", None)
    base, digit = split(query)
    root, _ = split(titles[proposed - 1])
    family = [(n, split(t)[1]) for n, t in enumerate(titles, 1) if split(t)[0] == root]
    if len(family) < 2:
        return proposed
    siblings = {split(t)[1] for t in local if split(t)[0] == base}
    if len(siblings) < 2 or not siblings.issubset({d for _, d in family}):
        return proposed
    matches = [n for n, d in family if d == digit]
    return matches[0] if len(matches) == 1 else proposed


def explicit_number(it, unit):
    if unit == "Том":
        return it.volume
    if "Номер предположен по соседним папкам" not in it.warnings:
        return it.number
    return ""


def investigate(items, catalog, model, store, progress=quiet, check=quiet):
    result = Research(catalog, [[] for _ in catalog.titles])
    if model is not None:
        profile = resolve(model).profile
        result.model_name = profile.name
        result.engine = profile.engine
    by_title = {}
    for candidate in compatible(items, catalog):
        check()
        result.considered += 1
        number = explicit_number(candidate.item, catalog.unit)
        if number and canonical(candidate.title) == canonical(catalog.title):
            if number.isdecimal() and 0 < int(number) <= len(result.rows):
                result.rows[int(number)-1].append(replace(candidate, reason="Серия и номер"))
            else:
                result.unanswered += 1
            continue
        by_title.setdefault(candidate.title, []).append(candidate)
    diag.log.info("Сверка с оглавлением | titles=%d candidates=%d model=%s engine=%s",
                  len(catalog.titles), result.considered, result.model_name or "off", result.engine or "off")
    exact = {}
    for n, t in enumerate(catalog.titles, 1):
        exact.setdefault(canonical(t), []).append(n)
    packs = list(batches(catalog))
    safe_catalog = all(safe_title(t) for t in catalog.titles)
    predict = None
    identity = None
    with ExitStack() as resources:
        def ask(options, query, verify=False):
            nonlocal predict, identity
            check()
            if identity is None:
                identity = local_ai.fingerprint(model)
            prompt = local_ai.VERIFY if verify else local_ai.PROMPT
            token = "ai/" + identifier("titles-v1", prompt, identity, options, query)
            valid = ("YES", "NO", "UNKNOWN") if verify else (*options, "NONE")
            code = store.get(token)
            if code in valid:
                result.cached += 1
                return code
            if predict is None:
                progress(0, 0, f"Подготовка {result.model_name} · {result.engine}")
                predict = resources.enter_context(local_ai.session(model, check))
            check()
            result.requests += 1
            code = predict(options, query, verify)
            if code not in valid:
                raise local_ai.ModelError("Неизвестный код ответа модели.")
            store.set(token, code)
            diag.log.info("Ответ модели | model=%s query=%s verify=%s code=%s",
                          result.model_name, token[3:15], verify, code)
            return code

        for index, (title, copies) in enumerate(by_title.items(), 1):
            check()
            progress(index - 1, len(by_title), "Сверка названий")
            hits = exact.get(canonical(title), [])
            reason = "Совпало название"
            if not hits and model is not None and not result.failure:
                try:
                    if not safe_catalog:
                        raise local_ai.ModelError("В оглавлении есть длинный заголовок, ссылка или путь.")
                    if not safe_title(title):
                        result.unanswered += 1
                        continue
                    reason = result.model_name
                    for pack in packs:
                        options = {code: catalog.titles[n - 1] for code, n in pack.items()}
                        code = ask(options, title)
                        if code != "NONE":
                            hits.append(pack[code])
                    if len(hits) > 1:
                        result.unanswered += 1
                        continue
                    if len(hits) == 1:
                        result.proposed[title] = hits[0]
                        chosen = suffix_position(catalog.titles, hits[0], title, by_title)
                        if chosen != hits[0]:
                            diag.log.info("Различены номера в подзаголовках | previous=%d proposed=%d", hits[0], chosen)
                            hits = [chosen]
                            reason += " + номер"
                        if not any(c.author for c in copies):
                            verdict = ask(catalog.titles[chosen - 1], title, verify=True)
                            if verdict != "YES":
                                result.rejected += 1
                                if verdict == "UNKNOWN":
                                    result.unanswered += 1
                                continue
                except (local_ai.ModelError, OSError) as exc:
                    diag.fault("Локальная модель недоступна", exc, warning=True)
                    result.failure = str(exc) if isinstance(exc, local_ai.ModelError) else (
                        f"Ошибка запуска {result.engine}. Проверьте установку и доступ к файлам.")
                    hits = []
            if hits:
                for candidate in copies:
                    number = explicit_number(candidate.item, catalog.unit)
                    if number:
                        if not number.isdecimal() or int(number) not in hits:
                            result.unanswered += 1
                            continue
                        pos = int(number)
                    elif len(hits) == 1:
                        pos = hits[0]
                    else:
                        result.unanswered += 1
                        continue
                    result.rows[pos - 1].append(replace(candidate, reason=reason))
            elif model is None or result.failure:
                result.unanswered += 1
            else:
                result.unmatched += 1
    check()
    primary = names(catalog.authors[0]) if catalog.authors else set()
    for row in result.rows:
        row.sort(key=lambda c: (not bool(names(c.author) & primary), not c.author,
                                c.reason not in ("Совпало название", "Серия и номер"),
                                not c.item.lang, -len(c.item.pages),
                                c.item.path.casefold()))
    progress(len(by_title), len(by_title), "Сверка завершена")
    diag.log.info("Сверка завершена | found=%d editions=%d requests=%d cached=%d unanswered=%d",
                  result.found, sum(map(len, result.rows)), result.requests, result.cached, result.unanswered)
    return result
