"""Copy each edition independently, preserving its page names and boundaries."""
from dataclasses import dataclass
from pathlib import Path
import os
import shutil
from uuid import uuid4

from .. import diagnostics as diag
from .builder import check_sources, copy_checked, discard_temporary, file_id, move
from .planner import safe_name, chapter_label
from .scanner import Item, real_dir, validate_dirs, quiet, page_file


@dataclass(frozen=True)
class Entry:
    item: Item
    owner: str

    def relative(self):
        if not self.owner.strip():
            raise ValueError("Укажите имя папки")
        edition = Path(self.item.path).name
        if edition.casefold() == self.item.title.casefold():
            edition = chapter_label(self.item) if self.item.number or self.item.marker else "Без номера"
        parts = (self.owner.strip(), self.item.title, edition)
        if any(part in (".", "..") or part.casefold().startswith(".mma-") for part in parts):
            raise ValueError("Недопустимое имя папки")
        return Path(*(safe_name(part) for part in parts))

    def source(self):
        pages = [[p.name, p.size, p.digest, p.name] for p in self.item.pages]
        return {"path": self.item.path, "pages": pages, "xml": self.item.xml}


def blocked(item):
    if item.offline:
        return "Источник недоступен"
    if item.conflicts:
        return "Сначала исправьте данные"
    if not item.pages or any(not p.size for p in item.pages):
        return "Нет страниц или пустой файл"
    return ""


def validate_parent(parent):
    if real_dir(parent) != parent:
        raise ValueError(f"Путь назначения изменился • {parent}")
    if any(page_file(p.name) for p in parent.iterdir()):
        raise ValueError(f"Нельзя вкладывать папки в готовый сборник • {parent}")


def organize(entries, sources, target, private, progress=quiet, check=quiet):
    roots, root = validate_dirs(sources, target, private)
    if not root or any(root.is_relative_to(r) for r in roots):
        raise ValueError("Для раскладки выберите папку вне источников")
    planned = {}
    seen = set()
    for entry in entries:
        check()
        item = entry.item
        if blocked(item):
            raise ValueError(blocked(item))
        if not any(Path(item.path).is_relative_to(r) for r in roots) or item.uid in seen:
            raise ValueError("Повторный или неизвестный источник")
        seen.add(item.uid)
        dest = root / entry.relative()
        if dest in planned:
            raise ValueError(f"Совпали два пути • {dest}")
        planned[dest] = entry
    diag.log.info("Раскладка по папкам | editions=%d", len(planned))
    copied, skipped = [], []
    for index, (dest, entry) in enumerate(planned.items(), 1):
        check()
        progress(index - 1, len(planned), "Раскладка по папкам")
        created = {}
        try:
            for parent in (dest.parent.parent, dest.parent):
                if os.path.lexists(parent):
                    validate_parent(parent)
            if os.path.lexists(dest):
                skipped.append(f"Папка уже существует • {dest.relative_to(root)}")
                continue
            if shutil.disk_usage(root).free < entry.item.size:
                raise ValueError("Недостаточно места")
            source = {"inputs": [entry.source()]}
            check_sources(source, check=check, decode=True)
            stage = root / (".mma-" + uuid4().hex)
            real_dir(root)
            stage.mkdir()
            created[stage] = file_id(stage)
            for i, page in enumerate(entry.item.pages, 1):
                check()
                src = Path(entry.item.path, page.name)
                diag.log.debug("Раскладка | edition=%d page=%d", index, i)
                copy_checked(src, stage / page.name, page.digest, check, created)
            check_sources(source, check=check)
            check()
            for parent in (dest.parent.parent, dest.parent):
                if not os.path.lexists(parent):
                    parent.mkdir()
                    created[parent] = file_id(parent)
                validate_parent(parent)
            move(stage, dest, created[stage])
            created.clear()
            copied.append(str(dest.relative_to(root)))
            diag.log.info("Папка опубликована | edition=%d dir=%s", index, diag.reference(dest))
        except (ValueError, OSError) as exc:
            diag.fault("Пропуск издания при раскладке", exc, warning=True)
            skipped.append(f"{dest.relative_to(root)} • {exc}")
        finally:
            discard_temporary(created)
    diag.log.info("Раскладка завершена | copied=%d skipped=%d", len(copied), len(skipped))
    return copied, skipped
