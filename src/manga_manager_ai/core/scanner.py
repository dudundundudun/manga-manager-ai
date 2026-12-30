from collections import Counter, defaultdict
from dataclasses import dataclass, field
import hashlib
import os
from pathlib import Path, PurePosixPath
import re
import stat
from uuid import uuid4
import zipfile

from .metadata import LIMIT as XML_LIMIT, read_xml, read_xml_bytes
from .. import diagnostics as diag
from .parser import (RJ, Parsed, clean_author_name, clean_number, key, natural,
                     norm, number_key, page_sort_key, parse)

FORMATS = {".jpg", ".jpeg", ".png", ".webp", ".bmp", ".gif"}
ARCHIVE_FORMATS = {".zip", ".cbz"}
SPECIAL = {"covers", "cover", "extras", "scans", "обложки", "обложка", "сканы"}
GENERIC_CONTAINERS = {"18+", "adult", "hentai", "doujinshi", "doujin", "manga", "mangas",
                      "манга", "хентай", "додзинси", "загрузки", "downloads", "unsorted",
                      "new", "новое", "разное", "raw", "translated", "переводы"}
_GENERIC_XML_SERIES = {"original", "doujinshi", "manga", "non-h", "misc", "other", "none", "n/a", "unknown"}
MAX_DEPTH = 16


class Cancelled(Exception):
    pass


def quiet(*args):
    pass


def is_link(st):
    return stat.S_ISLNK(st.st_mode) or bool(getattr(st, "st_file_attributes", 0) & 0x400)


def real_dir(path):
    path = Path(path)
    if not path.is_absolute():
        raise ValueError(f"Нужен абсолютный путь к папке • {path}")
    for parent in (*reversed(path.parents), path):
        st = parent.lstat()
        if is_link(st) or not stat.S_ISDIR(st.st_mode):
            raise ValueError(f"Нужна обычная папка без ссылок • {parent}")
    return path.resolve(strict=True)


def validate_dirs(sources, target=None, app_dir=None):
    roots = []
    output = real_dir(target) if target else None
    private = Path(app_dir).resolve() if app_dir else None
    if output and private and (private.is_relative_to(output) or output.is_relative_to(private)):
        raise ValueError("Выберите отдельную папку вне данных программы")
    for folder in sorted(set(map(Path, sources)), key=lambda p: len(p.parts)):
        try:
            path = real_dir(folder)
        except OSError:
            # Offline roots still take part in path checks, but never mask a live child.
            path = folder.absolute()
        if private and (private.is_relative_to(path) or path.is_relative_to(private)):
            raise ValueError("Папка источника пересекается с данными программы")
        if output and path.is_relative_to(output):
            raise ValueError("Источник совпадает с целью или находится внутри неё")
        if not any(path.is_relative_to(r) and r.is_dir() for r in roots):
            roots.append(path)
    if output and any(output.is_relative_to(r) for r in roots):
        for entry in output.iterdir():
            if entry.suffix.lower() in FORMATS or entry.name.casefold() == "comicinfo.xml":
                raise ValueError("Папка с исходными страницами не может быть целью")
    return roots, output


@dataclass
class Page:
    name: str
    size: int
    mtime: int
    dev: int
    ino: int
    digest: str = ""

    @classmethod
    def from_stat(cls, name, st):
        return cls(name, st.st_size, st.st_mtime_ns, st.st_dev, st.st_ino)

    def stamp(self):
        return self.size, self.mtime, self.dev, self.ino


@dataclass
class Item:
    uid: str
    root: str
    path: str
    parsed: Parsed
    xml: dict
    pages: list[Page]
    title: str
    author: str
    number: str
    volume: str
    lang: str
    marker: str
    digest: str
    warnings: list[str] = field(default_factory=list)
    conflicts: list[str] = field(default_factory=list)
    offline: bool = False
    translator: str = ""
    release_source: str = ""
    is_archive: bool = False

    @property
    def size(self):
        return sum(p.size for p in self.pages)

    @property
    def hashed(self):
        return bool(self.pages) and all(bool(p.digest) for p in self.pages)

    @classmethod
    def load(cls, data):
        data = dict(data)
        data["parsed"] = Parsed(**data["parsed"])
        data["pages"] = [Page(**p) for p in data["pages"]]
        data.setdefault("is_archive", False)
        return cls(**data)


@dataclass
class Scan:
    items: list[Item] = field(default_factory=list)
    errors: list[str] = field(default_factory=list)
    skipped: int = 0
    visited: int = 0
    cached: int = 0
    status: dict = field(default_factory=dict)


def hash_file(path, check=quiet):
    result = hashlib.sha256()
    with path.open("rb") as stream:
        while chunk := stream.read(1024 * 1024):
            check()
            result.update(chunk)
    return result.hexdigest()


def hash_stream(stream, check=quiet):
    result = hashlib.sha256()
    while chunk := stream.read(1024 * 1024):
        check()
        result.update(chunk)
    return result.hexdigest()


def safe_zip_member(name):
    if not name or name.endswith("/") or "\\" in name:
        return False
    p = PurePosixPath(name)
    if p.is_absolute() or any(part in ("..", "") or part.startswith(".") for part in p.parts):
        return False
    if any(part.casefold() == "__macosx" for part in p.parts):
        return False
    return True


def read_page_bytes(item_path, page_name, is_archive=False):
    path = Path(item_path)
    if is_archive:
        with zipfile.ZipFile(path) as zf:
            return zf.read(page_name)
    return (path / page_name).read_bytes()


def ensure_item_hashes(item, check=quiet):
    """Compute real SHA-256 hashes for any pages scanned in fast mode."""
    if item.hashed or item.offline:
        return item
    path = Path(item.path)
    if item.is_archive:
        with zipfile.ZipFile(path) as zf:
            for page in item.pages:
                check()
                if not page.digest:
                    with zf.open(page.name) as stream:
                        page.digest = hash_stream(stream, check)
    else:
        for page in item.pages:
            check()
            if not page.digest:
                page.digest = hash_file(path / page.name, check)
    item.digest = hashlib.sha256("".join(p.digest for p in item.pages).encode()).hexdigest()
    return item


def archive_file(name):
    return (not name.startswith((".", "~")) and Path(name).suffix.lower() in ARCHIVE_FORMATS
            and not re.search(r"\.(?:tmp|partial|part|crdownload)\.", name, re.I))


def page_file(name):
    base = PurePosixPath(name.replace("\\", "/")).name
    return (not base.startswith((".", "~")) and Path(base).suffix.lower() in FORMATS
            and not re.search(r"\.(?:tmp|partial|part|crdownload)\.", base, re.I))


def page_warnings(pages):
    warnings = []
    nums = [int(x[1]) for p in pages if (x := re.fullmatch(r"(\d+)", Path(p.name).stem))]
    if len(set(nums)) < len(nums):
        warnings.append("Повторяются номера страниц")
    if any(b - a > 1 for a, b in zip(nums, nums[1:])):
        warnings.append("Есть пропуски в номерах страниц")
    if pages and all(p.digest for p in pages) and len(set(p.digest for p in pages)) < len(pages):
        warnings.append("Внутри главы есть одинаковые страницы")
    if any(not p.size for p in pages):
        warnings.append("Пустые файлы страниц")
    return warnings


def _compute_item_digest(pages):
    if pages and all(p.digest for p in pages):
        return hashlib.sha256("".join(p.digest for p in pages).encode()).hexdigest()
    fingerprint = "|".join(f"{p.name}:{p.size}:{p.mtime}" for p in pages)
    return "meta:" + hashlib.sha256(fingerprint.encode("utf-8", "surrogatepass")).hexdigest()


def describe(root, path, pages, xml_data, nested, mixed, *, is_archive=False):
    raw_name = path.stem if is_archive else path.name
    name = parse(raw_name, nested=nested)
    parent = parse(path.parent.name)
    if isinstance(xml_data, tuple):
        xml, warnings = xml_data
    else:
        xml, warnings = read_xml(xml_data)
    warnings = list(warnings) + page_warnings(pages)
    conflicts = []
    title, author = name.title, name.author
    volume = name.volume
    rel_parts = path.relative_to(root).parts
    depth = len(rel_parts)
    title_ancestor = path
    if not title and path != root:
        # Walk up if parent is just a volume subfolder like "Vol. 1" or "Том 2"
        title_ancestor = path.parent
        p_info = parent
        if not p_info.title and p_info.volume and title_ancestor != root and title_ancestor.parent != root:
            volume = volume or p_info.volume
            title_ancestor = title_ancestor.parent
            p_info = parse(title_ancestor.name)
        cand_title = p_info.title or title_ancestor.name
        if not (title_ancestor == root and key(cand_title) in GENERIC_CONTAINERS):
            title = cand_title
        author = author or p_info.author
        volume = volume or p_info.volume
        if not author and title_ancestor.parent != root and title_ancestor != root:
            candidate_author = title_ancestor.parent.name
            if key(candidate_author) not in GENERIC_CONTAINERS:
                cand_parsed = parse(candidate_author)
                author = cand_parsed.author or candidate_author
    elif nested:
        if not author:
            if parent.author:
                author = parent.author
            elif key(title) != key(parent.title) and key(path.parent.name) not in GENERIC_CONTAINERS:
                # If parent is only a volume folder (e.g. "Том 1"), check grandparent
                if not parent.title and parent.volume and path.parent.parent != root:
                    volume = volume or parent.volume
                    gp = path.parent.parent.name
                    if key(gp) not in GENERIC_CONTAINERS:
                        author = parse(gp).author or gp
                else:
                    author = path.parent.name
    if nested and not is_archive and not (name.number or name.marker or xml.get("Number") or name.title):
        conflicts.append("Неизвестная подпапка, проверьте назначение")
    if (not is_archive and key(path.name) in SPECIAL) or mixed:
        conflicts.append("Смешанное содержимое или служебная папка")
    num = clean_number(xml.get("Number", ""))
    if xml.get("Number") and not num:
        conflicts.append("Неоднозначный номер XML • " + xml["Number"])
    if num and name.number and number_key(num) != number_key(name.number):
        conflicts.append(f"Папка • {name.number}   /   XML • {num}")
    if xml.get("PageCount") and xml["PageCount"] != str(len(pages)):
        warnings.append(f"XML • {xml['PageCount']} стр., на диске • {len(pages)}")
    if volume and xml.get("Volume") and volume != xml["Volume"]:
        conflicts.append(f"Том в имени • {volume}   /   XML • {xml['Volume']}")
    for v in xml.values():
        for code in RJ.findall(str(v)):
            if code.upper() not in name.codes:
                name.codes.append(code.upper())
    digest = _compute_item_digest(pages)
    xml_series = xml.get("Series", "").strip()
    xml_title = xml.get("Title", "").strip()
    if xml_series and key(xml_series) not in _GENERIC_XML_SERIES:
        final_title = xml_series
    elif title:
        final_title = title
    elif xml_title and key(xml_title) not in _GENERIC_XML_SERIES:
        final_title = xml_title
    else:
        final_title = raw_name
    final_author = clean_author_name(xml.get("Writer") or author)
    return Item(uuid4().hex, str(root), str(path), name, xml, pages,
                final_title,
                final_author, name.number or num,
                volume or xml.get("Volume", ""),
                xml.get("LanguageISO", "").upper() or name.lang,
                name.marker, digest, warnings, conflicts,
                translator=xml.get("Translator") or name.translator or (parent.translator if path != root else ""),
                is_archive=is_archive)


def infer_unclosed_authors(items):
    """If a folder starts with an unclosed '[' (no parens) and matches a known library author, infer it."""
    known = {}
    for it in items:
        if not it.author:
            continue
        for cand in (it.author, it.parsed.circle, it.parsed.artist):
            c = clean_author_name(cand)
            if c and len(c) >= 4:
                known.setdefault(key(c), it.author)
    if not known:
        return
    ordered = sorted(known.items(), key=lambda kv: -len(kv[0]))
    for it in items:
        if it.author or it.xml.get("Writer"):
            continue
        raw = norm(it.parsed.raw).translate(str.maketrans("【】", "[]"))
        if not raw.startswith("[") or "]" in raw:
            continue
        body = raw[1:].lstrip(" _")
        body_cf = body.casefold()
        for k_name, display_author in ordered:
            if (body_cf.startswith(k_name) and len(body) > len(k_name)
                    and body[len(k_name)] in (" ", "_", "-", "—", "–")):
                rest = body[len(k_name):].lstrip(" _-—–")
                if rest:
                    reparsed = parse(f"[{display_author}] {rest}")
                    it.author = display_author
                    if reparsed.title:
                        it.title = reparsed.title
                    it.number = it.number or reparsed.number
                    it.lang = it.lang or reparsed.lang
                break


def infer_flat_numbers(items):
    """Treat a loose suffix as a hint only if siblings corroborate the pattern."""
    candidates = defaultdict(list)
    for it in items:
        if it.number or it.marker or it.xml.get("Series") or it.conflicts:
            continue
        match = re.fullmatch(r"(.+?)[\s_-]+(\d{1,3})", it.title)
        if match and key(match[1]):
            bucket = (Path(it.path).parent, key(it.author), key(match[1]))
            candidates[bucket].append((it, match[1], match[2]))
    for bucket in candidates.values():
        if len({int(number) for _, _, number in bucket}) > 1:
            for it, title, number in bucket:
                it.title = title
                it.number = number
                it.warnings.append("Номер предположен по соседним папкам")


def _scan_archive(root, path, st, depth, old, report, check, fast):
    check()
    if not st.st_ino:
        st = path.lstat()
    prior = old.get(path)
    cache = {p.name: p for p in prior.pages} if (prior and prior.is_archive) else {}
    try:
        with zipfile.ZipFile(path) as zf:
            pages = []
            xml_member = None
            for info in zf.infolist():
                check()
                if info.is_dir() or not safe_zip_member(info.filename):
                    continue
                base = PurePosixPath(info.filename).name
                if page_file(base):
                    pages.append(Page(info.filename, info.file_size, st.st_mtime_ns, st.st_dev, st.st_ino))
                elif base.casefold() == "comicinfo.xml" and xml_member is None:
                    xml_member = info
            if not pages:
                report.skipped += 1
                return
            pages.sort(key=lambda p: page_sort_key(p.name))
            for page in pages:
                check()
                saved = cache.get(page.name)
                if saved and saved.stamp() == page.stamp() and saved.digest:
                    report.cached += 1
                    page.digest = saved.digest
                elif not fast:
                    with zf.open(page.name) as stream:
                        page.digest = hash_stream(stream, check)
            xml_data = ({}, [])
            if xml_member is not None:
                with zf.open(xml_member) as stream:
                    raw = stream.read(XML_LIMIT + 1)
                xml_data = read_xml_bytes(raw, path)
            item = describe(root, path, pages, xml_data, depth >= 2, False, is_archive=True)
            if prior:
                item.uid = prior.uid
            report.items.append(item)
    except (zipfile.BadZipFile, OSError, RuntimeError) as exc:
        diag.fault("Ошибка чтения архива " + diag.reference(path), exc, warning=True)
        report.errors.append(f"Не удалось прочитать архив • {path}\n{exc}")


def scan(sources, target=None, previous=(), progress=quiet, check=quiet, app_dir=None, *, fast=False):
    diag.log.info("Проверка папок библиотеки | target=%s fast=%s", bool(target), fast)
    roots, output = validate_dirs(sources, target, app_dir)
    report = Scan()
    old = {Path(it.path): it for it in previous}
    unavailable = set()
    seen = set()

    def visit(root, folder, depth, mixed=False):
        check()
        if folder in seen or folder == output:
            return
        seen.add(folder)
        report.visited += 1
        if diag.is_detailed():
            diag.log.debug("Обход папки | folder=%s depth=%d", diag.reference(folder), depth)
        if report.visited % 10 == 1:
            progress(report.visited, 0, folder.name)
        try:
            dirs, files, archives, xml_path = [], [], [], None
            with os.scandir(folder) as entries:
                for entry in entries:
                    check()
                    if entry.name.startswith(".mma-"):
                        continue
                    st = entry.stat(follow_symlinks=False)
                    if is_link(st):
                        report.skipped += 1
                    elif stat.S_ISDIR(st.st_mode):
                        if Path(entry.path) != output:
                            dirs.append(Path(entry.path))
                    elif stat.S_ISREG(st.st_mode):
                        if page_file(entry.name):
                            files.append(Page.from_stat(entry.name, st))
                        elif archive_file(entry.name):
                            archives.append((Path(entry.path), st))
                        elif entry.name.casefold() == "comicinfo.xml":
                            xml_path = Path(entry.path)
            if dirs and depth >= MAX_DEPTH:
                diag.log.warning("Превышена глубина обхода | folder=%s", diag.reference(folder))
                report.errors.append(f"Слишком глубокая вложенность папок • {folder}")
            if files:
                files.sort(key=lambda p: page_sort_key(p.name))
                prior = old.get(folder)
                cache = {p.name: p for p in prior.pages} if (prior and not prior.is_archive) else {}
                for i, page in enumerate(files):
                    check()
                    if diag.is_detailed():
                        diag.log.debug("Индексирование страницы | folder=%s page=%d file=%s",
                                       diag.reference(folder), i + 1, diag.reference(folder / page.name))
                    if not page.ino:
                        page = files[i] = Page.from_stat(page.name, (folder / page.name).lstat())
                    if i % 100 == 99:
                        progress(i + 1, len(files), folder.name)
                    saved = cache.get(page.name)
                    if saved and saved.stamp() == page.stamp() and saved.digest:
                        report.cached += 1
                        page.digest = saved.digest
                    elif not fast:
                        page.digest = hash_file(folder / page.name, check)
                item = describe(root, folder, files, xml_path, depth >= 2, mixed or bool(dirs))
                if prior:
                    item.uid = prior.uid
                if item.conflicts:
                    diag.log.warning("Нужна проверка папки | folder=%s conflicts=%d",
                                     diag.reference(folder), len(item.conflicts))
                if diag.is_detailed():
                    diag.log.debug("Издание прочитано | folder=%s pages=%d warnings=%d",
                                   diag.reference(folder), len(files), len(item.warnings))
                report.items.append(item)
            elif not dirs and not archives:
                report.skipped += 1
            for arc_path, arc_st in sorted(archives, key=lambda x: natural(x[0].name)):
                _scan_archive(root, arc_path, arc_st, depth + 1, old, report, check, fast)
            if depth < MAX_DEPTH:
                for child in sorted(dirs, key=lambda x: natural(x.name)):
                    visit(root, child, depth + 1, mixed or (bool(files) and depth >= 1)
                          or key(folder.name) in SPECIAL)
        except OSError as exc:
            diag.fault("Ошибка чтения папки " + diag.reference(folder), exc, warning=True)
            unavailable.add(folder)
            report.errors.append(f"Источник недоступен • {folder}\n{exc}")

    for root in roots:
        check()
        diag.log.info("Обход источника | root=%s", diag.reference(root))
        count = len(report.errors)
        try:
            visit(root, real_dir(root), 0)
        except OSError as exc:
            diag.fault("Корень недоступен " + diag.reference(root), exc, warning=True)
            unavailable.add(root)
            report.errors.append(f"Источник недоступен • {root}\n{exc}")
        report.status[str(root)] = count == len(report.errors)

    # Reuse an identity only for an unambiguous move. An inaccessible old path is
    # not proof of a move, so keep its last known snapshot separately.
    remaining = set(old).difference(Path(it.path) for it in report.items)
    moved = defaultdict(list)
    for folder in remaining:
        prior = old[folder]
        if any(folder.is_relative_to(p) for p in unavailable):
            prior.offline = True
            report.items.append(prior)
        elif any(folder.is_relative_to(r) for r in roots):
            moved[prior.digest].append(prior.uid)
    counts = Counter(it.digest for it in report.items)
    for item in report.items:
        if (Path(item.path) not in old and counts[item.digest] == 1
                and len(moved[item.digest]) == 1):
            item.uid = moved[item.digest][0]
    infer_flat_numbers(report.items)
    infer_unclosed_authors(report.items)
    check()
    diag.log.info("Обход завершён | folders=%d editions=%d cached=%d skipped=%d issues=%d offline=%d",
                  report.visited, len(report.items), report.cached, report.skipped,
                  len(report.errors), sum(i.offline for i in report.items))
    return report
