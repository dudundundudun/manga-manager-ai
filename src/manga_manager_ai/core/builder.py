"""Copy-only Windows publisher. Track moves by object identity, not just paths."""
import hashlib
import io
import json
import os
from pathlib import Path, PurePosixPath
import shutil
import stat
from uuid import uuid4
import warnings
import zipfile

from PIL import Image

from ..storage import dump
from .. import diagnostics as diag
from .metadata import LIMIT as XML_LIMIT, read_xml, read_xml_bytes
from .planner import page_names, safe_name
from .scanner import (Cancelled, ensure_item_hashes, hash_file, hash_stream, is_link,
                      page_file, quiet, real_dir, safe_zip_member, validate_dirs)

BLOCK = 1024 * 1024
ARCHIVES = ("", ".cbz", ".zip")


def seal(plan):
    plan["seal"] = hashlib.sha256(dump({k: v for k, v in plan.items() if k != "seal"}).encode()).hexdigest()
    return plan


def make_plan(series, sources, target, name, archive="", app_dir=None, *,
              author_folder="", min_digits=4, allow_rename=False):
    if series.errors:
        raise ValueError(series.errors[0])
    if not name or safe_name(name) != name or name.startswith(".mma-") or archive not in ARCHIVES:
        raise ValueError("Недопустимое имя результата или формат архива")
    if author_folder and (safe_name(author_folder) != author_folder or author_folder.startswith(".mma-")):
        raise ValueError("Недопустимое имя папки автора")
    roots, root = validate_dirs(sources, target, app_dir)
    if root is None:
        raise ValueError("Выберите папку для сборников")
    dest = (root / author_folder / name) if author_folder else (root / name)
    old = series.active
    if old and dest != Path(old["dest"]) and not allow_rename:
        raise ValueError("Сначала уберите предыдущую сборку из реестра или верните её путь")
    for it in series.selected:
        ensure_item_hashes(it)
    inputs = []
    for it, page, out in page_names(series, min_digits=min_digits):
        folder = Path(it.path)
        if not any(folder.is_relative_to(r) for r in roots) or root.is_relative_to(folder) or folder.is_relative_to(root):
            raise ValueError(f"Недопустимое пересечение с исходником • {folder}")
        if not inputs or inputs[-1]["path"] != it.path:
            inputs.append({"path": it.path, "pages": [], "xml": it.xml, "is_archive": bool(it.is_archive)})
        inputs[-1]["pages"].append([page.name, page.size, page.digest, out])
    plan = dict(id=uuid4().hex, series=series.sid, title=series.title, author=series.author,
                base=old["id"] if (old and dest == Path(old["dest"])) else "",
                dest=str(dest), target_root=str(root), author_folder=author_folder,
                archive=archive, min_digits=min_digits,
                roots=list(map(str, roots)), inputs=inputs, size=series.size,
                total=series.total, partial=series.partial, coverage=series.coverage,
                notes=series.notes, signature=series.signature)
    check_destination(plan, old if plan["base"] else None)
    return seal(plan)


def archive_path(dest, ext):
    return dest.with_name(dest.name + ext)


def required_space(plan):
    return plan["size"] * (2 if plan["archive"] else 1) + 4096 * (1 + sum(
        len(src["pages"]) for src in plan["inputs"]))


def check_destination(plan, old):
    dest = Path(plan["dest"])
    author_folder = plan.get("author_folder", "")
    if safe_name(dest.name) != dest.name:
        raise ValueError("Путь к результату изменился")
    if author_folder:
        if safe_name(author_folder) != author_folder or dest.parent.name != author_folder:
            raise ValueError("Путь к результату изменился")
        base_root = dest.parent.parent
        if real_dir(base_root) != base_root:
            raise ValueError("Путь к результату изменился")
        if os.path.lexists(dest.parent):
            if real_dir(dest.parent) != dest.parent:
                raise ValueError("Путь к результату изменился")
            if any(page_file(p.name) for p in dest.parent.iterdir()):
                raise ValueError("Нельзя создавать серию внутри папки с картинками")
        space_probe = dest.parent if dest.parent.exists() else base_root
    else:
        if real_dir(dest.parent) != dest.parent:
            raise ValueError("Путь к результату изменился")
        space_probe = dest.parent
    if old and (old["dest"] != str(dest) or old["id"] != plan["base"]):
        raise ValueError("Активная версия изменилась")
    if not old and os.path.lexists(dest):
        raise ValueError(f"Папка уже существует • {dest}")
    ext = plan["archive"]
    if ext and (not old or ext != old["archive"]) and os.path.lexists(archive_path(dest, ext)):
        raise ValueError("Такой архив уже существует • выберите другое имя")
    if shutil.disk_usage(space_probe).free < required_space(plan):
        raise ValueError("Недостаточно места для временной копии")


def check_image(source, label=None):
    try:
        with warnings.catch_warnings():
            warnings.simplefilter("error", Image.DecompressionBombWarning)
            if isinstance(source, (bytes, bytearray)):
                with Image.open(io.BytesIO(source), formats=("JPEG", "PNG", "BMP", "WEBP", "GIF")) as im:
                    im.verify()
                with Image.open(io.BytesIO(source), formats=("JPEG", "PNG", "BMP", "WEBP", "GIF")) as im:
                    im.load()
            else:
                with Image.open(source, formats=("JPEG", "PNG", "BMP", "WEBP", "GIF")) as im:
                    im.verify()
                with Image.open(source, formats=("JPEG", "PNG", "BMP", "WEBP", "GIF")) as im:
                    im.load()
    except Exception as exc:
        raise ValueError(f"Страница повреждена или не читается • {label or source}") from exc


def file_id(path):
    st = path.lstat()
    if is_link(st) or not st.st_ino:
        raise ValueError(f"Нельзя проверить владельца • {path}")
    return [st.st_dev, st.st_ino]


def regular(path):
    st = path.lstat()
    if is_link(st) or not stat.S_ISREG(st.st_mode):
        raise ValueError(f"Нужен обычный файл • {path}")
    return st


def pages(plan):
    for src in plan["inputs"]:
        for name, size, digest, out in src["pages"]:
            yield Path(src["path"], name), size, digest, out


def check_sources(plan, progress=quiet, check=quiet, decode=False):
    diag.log.info("Проверка состава и контрольных сумм | decode=%s", decode)
    seen = set()
    count = sum(len(src["pages"]) for src in plan["inputs"])
    n = 0
    for src in plan["inputs"]:
        diag.log.debug("Проверка главы | folder=%s", diag.reference(src["path"]))
        if src.get("is_archive"):
            arc_path = Path(src["path"])
            real_dir(arc_path.parent)
            st = regular(arc_path)
            with zipfile.ZipFile(arc_path) as zf:
                files = set()
                xml_member = None
                for info in zf.infolist():
                    check()
                    if info.is_dir() or not safe_zip_member(info.filename):
                        continue
                    base = PurePosixPath(info.filename).name
                    if page_file(base):
                        files.add(info.filename)
                    elif base.casefold() == "comicinfo.xml" and xml_member is None:
                        xml_member = info
                xml_info = {}
                if xml_member is not None:
                    with zf.open(xml_member) as stream:
                        xml_info = read_xml_bytes(stream.read(XML_LIMIT + 1), arc_path)[0]
                if files != {p[0] for p in src["pages"]} or xml_info != src["xml"]:
                    raise ValueError(f"Состав архива изменился • повторите сканирование\n{arc_path}")
                for name, size, digest, _ in src["pages"]:
                    check()
                    physical = (st.st_dev, st.st_ino, name) if st.st_ino else (arc_path, name)
                    if physical in seen:
                        raise ValueError(f"Повторный файл • {arc_path} / {name}")
                    seen.add(physical)
                    info = zf.getinfo(name)
                    if info.file_size != size:
                        raise ValueError(f"Страница изменилась • повторите сканирование\n{arc_path}")
                    data = zf.read(name)
                    if hashlib.sha256(data).hexdigest() != digest:
                        raise ValueError(f"Страница изменилась • повторите сканирование\n{arc_path}")
                    if decode:
                        check_image(data, f"{arc_path} / {name}")
                    n += 1
                    progress(n, count, "Проверка страниц")
            continue
        folder = real_dir(src["path"])
        files = set()
        xml = None
        for path in folder.iterdir():
            check()
            if path.name.casefold() == "comicinfo.xml":
                regular(path)
                xml = path
            if page_file(path.name):
                regular(path)
                files.add(path.name)
        if files != {p[0] for p in src["pages"]} or read_xml(xml)[0] != src["xml"]:
            raise ValueError(f"Состав изменился • повторите сканирование\n{folder}")
        for name, size, digest, _ in src["pages"]:
            check()
            path = folder / name
            if diag.is_detailed():
                diag.log.debug("Проверка страницы | page=%d file=%s", n + 1, diag.reference(path))
            st = regular(path)
            physical = (st.st_dev, st.st_ino) if st.st_ino else path
            if physical in seen:
                raise ValueError(f"Повторный файл • {path}")
            seen.add(physical)
            if st.st_size != size or hash_file(path, check) != digest:
                raise ValueError(f"Страница изменилась • повторите сканирование\n{path}")
            if decode:
                check_image(path)
            n += 1
            progress(n, count, "Проверка страниц")


def check_output(plan, dest, check=quiet, *, identity=True):
    diag.log.info("Проверка готового комплекта | version=%s dir=%s", plan["id"][:12], diag.reference(dest))
    if real_dir(dest) != dest or (identity and file_id(dest) != plan["folder_id"]):
        raise ValueError(f"Папка была заменена • {dest}")
    listing = {p.name for p in dest.iterdir()}
    for _, size, digest, out in pages(plan):
        check()
        file = dest / out
        if out not in listing or regular(file).st_size != size or hash_file(file, check) != digest:
            raise ValueError(f"Не совпадает с сохранённой версией • {file}")
        listing.remove(out)
    if listing:
        raise ValueError(f"Посторонние файлы • {dest}")
    if plan["archive"]:
        arc = archive_path(dest, plan["archive"])
        regular(arc)
        if (identity and file_id(arc) != plan["archive_id"]) or hash_file(arc, check) != plan["archive_hash"]:
            raise ValueError(f"Архив был изменён • {arc}")


def copy_checked(src, target, digest, check, created):
    regular(src)
    actual = hashlib.sha256()
    with src.open("rb") as reader, target.open("xb") as writer:
        created[target] = file_id(target)
        while chunk := reader.read(BLOCK):
            check()
            actual.update(chunk)
            writer.write(chunk)
    if actual.hexdigest() != digest or hash_file(target, check) != digest:
        raise ValueError(f"Не удалось подтвердить копию • {src}")


def copy_stream_checked(reader, target, digest, label, check, created):
    actual = hashlib.sha256()
    with target.open("xb") as writer:
        created[target] = file_id(target)
        while chunk := reader.read(BLOCK):
            check()
            actual.update(chunk)
            writer.write(chunk)
    if actual.hexdigest() != digest or hash_file(target, check) != digest:
        raise ValueError(f"Не удалось подтвердить копию • {label}")


def write_archive(plan, dest, progress, check, created):
    diag.log.info("Начата упаковка | archive=%s", plan["archive"])
    arc = archive_path(dest, plan["archive"])
    total = sum(len(src["pages"]) for src in plan["inputs"])
    with zipfile.ZipFile(arc, "x", compression=zipfile.ZIP_STORED) as z:
        created[arc] = file_id(arc)
        for i, (_, size, _, out) in enumerate(pages(plan), 1):
            check()
            diag.log.debug("Упаковка страницы | page=%d", i)
            with (dest / out).open("rb") as src, z.open(out, "w", force_zip64=size >= 2**31 - 1) as entry:
                while data := src.read(BLOCK):
                    check()
                    entry.write(data)
            progress(i, total, "Упаковка " + arc.suffix.upper()[1:])
    diag.log.info("Проверка архива и порядка страниц | pages=%d", total)
    with zipfile.ZipFile(arc) as z:
        if z.namelist() != [p[3] for p in pages(plan)]:
            raise ValueError("Нарушен порядок страниц архива")
        for _, _, digest, name in pages(plan):
            check()
            sha = hashlib.sha256()
            with z.open(name) as stream:
                while data := stream.read(BLOCK):
                    check()
                    sha.update(data)
            if sha.hexdigest() != digest:
                raise ValueError(f"Ошибка проверки архива • {name}")
    plan["archive_id"] = file_id(arc)
    plan["archive_hash"] = hash_file(arc, check)


def record(store, job, state, event):
    with store.db:
        store.db.execute("UPDATE jobs SET state=?, details=?, updated=CURRENT_TIMESTAMP WHERE id=?",
                         (state, dump(job), job["id"]))
        store.db.execute("INSERT INTO events(job,action) VALUES(?,?)", (job["id"], event))


def move(src, dst, expected):
    # On Windows os.rename refuses an existing destination, including an empty folder.
    if real_dir(src.parent) != src.parent or real_dir(dst.parent) != dst.parent:
        raise ValueError("Путь публикации изменился")
    if file_id(src) != expected or os.path.lexists(dst):
        raise ValueError(f"Конфликт при переключении • {src} → {dst}")
    os.rename(src, dst)


def revert(store, job):
    diag.log.info("Начат возврат исходного состояния | job=%s moves=%d", job["id"][:12], len(job["moves"]))
    for source, target, owner in reversed(job["moves"]):
        src, dst = Path(source), Path(target)
        if os.path.lexists(src):
            if file_id(src) != owner:
                raise ValueError(f"Восстановление заблокировано • {src}")
        else:
            diag.log.info("Возврат объекта | from=%s to=%s", diag.reference(dst), diag.reference(src))
            move(dst, src, owner)
    if job["old"] and job["moves"]:
        check_output(job["old"], Path(job["old"]["dest"]))
    record(store, job, "reverted", "rollback")
    diag.log.info("Исходное состояние восстановлено | job=%s", job["id"][:12])


def recover(store):
    messages = []
    rows = store.db.execute("SELECT details FROM jobs WHERE state NOT IN ('done','reverted')").fetchall()
    diag.log.info("Проверка незавершённых операций | count=%d", len(rows))
    for row in rows:
        job = json.loads(row[0])
        with diag.operation(job["id"][:12]):
            try:
                diag.log.warning("Восстановление незавершённой операции")
                revert(store, job)
                messages.append(f"Незавершённая публикация отменена. Рабочие файлы • {job['stage']}")
            except (ValueError, OSError) as exc:
                diag.fault("Восстановление заблокировано", exc)
                messages.append(f"Нужна ручная проверка • {job['stage']}\n{exc}")
    return messages


def rollback_plan(store, current):
    if not current.get("base"):
        raise ValueError("Нет предыдущей версии")
    row = store.db.execute("SELECT plan FROM versions WHERE id=?", (current["base"],)).fetchone()
    previous = json.loads(row[0])
    return seal(dict(previous, id=uuid4().hex, base=current["id"], restore=current["backup"]))


def discard_temporary(created):
    """Only remove entries created by this invocation, in reverse order.

    After a crash ownership may be uncertain. Startup recovery deliberately
    leaves its work directory available for inspection.
    """
    for path, owner in reversed(created.items()):
        try:
            if real_dir(path.parent) != path.parent or file_id(path) != owner:
                continue
            if path.is_dir():
                path.rmdir()
            else:
                path.unlink()
        except (ValueError, OSError) as exc:
            diag.fault("Не удалось убрать временный объект", exc, warning=True)
            continue


def publish(store, snapshot, progress=quiet, check=quiet, hook=quiet):
    diag.log.info("Проверка плана | job=%s update=%s restore=%s chapters=%d bytes=%d archive=%s",
                  snapshot["id"][:12], bool(snapshot["base"]), bool(snapshot.get("restore")),
                  len(snapshot["inputs"]), snapshot["size"], snapshot["archive"] or "none")
    plan = json.loads(dump(snapshot))
    if snapshot["seal"] != seal(plan)["seal"]:
        raise ValueError("План изменён • подтвердите заново")
    old = store.active().get(plan["series"])
    if (old["id"] if old else "") != plan["base"]:
        raise ValueError("Устаревший план • обновите список")
    dest = Path(plan["dest"])
    check_destination(plan, old)
    stage = dest.parent / (".mma-" + plan["id"])
    new, backup = stage / "new", stage / "previous"
    restore = Path(plan["restore"]) if plan.get("restore") else None
    target_root = Path(plan["target_root"]) if plan.get("target_root") else dest.parent
    if not restore:
        validate_dirs(plan["roots"], target_root, store.path.parent)
    key = os.path.normcase(str(dest))
    job = dict(id=plan["id"], stage=str(stage), old=old, plan=plan, moves=[])
    created = {}
    with store.db:
        store.db.execute("INSERT INTO jobs(id,destination,details,state) VALUES(?,?,?,'pending')",
                         (plan["id"], key, dump(job)))
    diag.log.info("Публикация зарегистрирована в SQLite")
    try:
        if old:
            progress(0, 0, "Проверка предыдущей версии")
            check_output(old, dest, check)
            if not restore:
                for source in old["inputs"]:
                    if source.get("is_archive"):
                        regular(Path(source["path"]))
                    else:
                        real_dir(source["path"])
        if restore:
            check_output(plan, restore, check)
        else:
            check_sources(plan, progress, check, decode=True)
        check()
        if plan.get("author_folder") and not os.path.lexists(dest.parent):
            dest.parent.mkdir()
            created[dest.parent] = file_id(dest.parent)
        stage.mkdir()
        created[stage] = file_id(stage)
        new.mkdir()
        plan["folder_id"] = file_id(new)
        created[new] = plan["folder_id"]
        total = sum(len(src["pages"]) for src in plan["inputs"])
        diag.log.info("Копирование во временную папку | pages=%d", total)
        page_index = 0
        for src in plan["inputs"]:
            if restore:
                for _, _, digest, out in src["pages"]:
                    check()
                    page_index += 1
                    copy_checked(restore / out, new / out, digest, check, created)
                    progress(page_index, total, "Копирование")
            elif src.get("is_archive"):
                arc_path = Path(src["path"])
                with zipfile.ZipFile(arc_path) as zf:
                    for name, _, digest, out in src["pages"]:
                        check()
                        page_index += 1
                        if diag.is_detailed():
                            diag.log.debug("Копирование страницы | page=%d file=%s",
                                           page_index, diag.reference(arc_path / name))
                        with zf.open(name) as stream:
                            copy_stream_checked(stream, new / out, digest, f"{arc_path} / {name}", check, created)
                        progress(page_index, total, "Копирование")
            else:
                folder = Path(src["path"])
                for name, _, digest, out in src["pages"]:
                    check()
                    page_index += 1
                    src_file = folder / name
                    if diag.is_detailed():
                        diag.log.debug("Копирование страницы | page=%d file=%s",
                                       page_index, diag.reference(src_file))
                    copy_checked(src_file, new / out, digest, check, created)
                    progress(page_index, total, "Копирование")
        if plan["archive"]:
            write_archive(plan, new, progress, check, created)
        progress(0, 0, "Сверка перед публикацией")
        diag.log.info("Сверка перед публикацией")
        check_output(plan, new, check)
        if not restore:
            check_sources(plan, progress, check)
        if old:
            check_output(old, dest, check)
            plan["backup"] = str(backup)
        check()
        progress(0, 0, "Публикация • дождитесь завершения")
        moves = []
        if old:
            moves.append((dest, backup, old["folder_id"]))
            if ext := old["archive"]:
                moves.append((archive_path(dest, ext), archive_path(backup, ext), old["archive_id"]))
        moves.append((new, dest, plan["folder_id"]))
        if ext := plan["archive"]:
            moves.append((archive_path(new, ext), archive_path(dest, ext), plan["archive_id"]))
        seal(plan)
        for i, (src, dst, owner) in enumerate(moves):
            step = ("Сохранение предыдущей версии" if dst.parent == stage else "Публикация новой версии")
            what = "папка" if src in (dest, new) else "архив"
            job["moves"].append([str(src), str(dst), owner])
            record(store, job, "moving", f"before {i}")
            diag.log.info("%s | step=%d object=%s state=before", step, i + 1, what)
            hook(f"before {i}")
            move(src, dst, owner)
            hook(f"after {i}")
            record(store, job, "moving", f"after {i}")
            diag.log.info("%s | step=%d object=%s state=after", step, i + 1, what)
        check_output(plan, dest)
        hook("before commit")
        diag.log.info("Запись версии в реестр")
        with store.db:
            store.db.execute("INSERT INTO versions(id,series,plan) VALUES(?,?,?)",
                             (plan["id"], plan["series"], dump(plan)))
            store.db.execute("""INSERT INTO active VALUES(?,?,?) ON CONFLICT(series)
                                DO UPDATE SET version=excluded.version""", (plan["series"], key, plan["id"]))
            store.db.execute("UPDATE jobs SET state='done' WHERE id=?", (job["id"],))
            store.db.execute("INSERT INTO events(job,action) VALUES(?,?)", (job["id"], "commit"))
    except Exception as error:
        if isinstance(error, Cancelled):
            diag.log.info("Публикация прервана по запросу пользователя")
        else:
            diag.fault("Сбой публикации до фиксации", error)
        try:
            revert(store, job)
        except Exception as exc:
            diag.fault("Сбой возврата предыдущей версии", exc)
            raise RuntimeError(f"Не удалось вернуть предыдущую версию • {stage}\n{exc}") from error
        discard_temporary(created)
        raise
    diag.log.info("Версия зафиксирована | job=%s", plan["id"][:12])
    hook("after commit")
    if not old:
        try:
            stage.rmdir()
        except OSError as exc:
            diag.fault("Не удалось убрать рабочую папку", exc, warning=True)
    return plan


def _dir_size(path):
    total = 0
    for root, _, files in os.walk(path):
        for name in files:
            try:
                total += (Path(root) / name).lstat().st_size
            except OSError:
                pass
    return total


def list_backups(target, store=None):
    """Find old .mma-* backup directories inside target (and author subfolders)."""
    if not target or not Path(target).is_dir():
        return []
    active_stages = set()
    if store is not None:
        rows = store.db.execute("SELECT details FROM jobs WHERE state NOT IN ('done','reverted')").fetchall()
        for row in rows:
            try:
                active_stages.add(os.path.normcase(json.loads(row[0]).get("stage", "")))
            except ValueError:
                pass
    root = Path(target)
    found = []
    scan_dirs = [root]
    try:
        for entry in root.iterdir():
            if entry.is_dir() and not entry.name.startswith(".mma-") and not is_link(entry.lstat()):
                scan_dirs.append(entry)
    except OSError:
        pass
    for parent in scan_dirs:
        try:
            for entry in parent.iterdir():
                if entry.name.startswith(".mma-") and entry.is_dir() and not is_link(entry.lstat()):
                    if os.path.normcase(str(entry)) not in active_stages:
                        found.append((entry, _dir_size(entry)))
        except OSError:
            pass
    return found


def cleanup_backups(target, store=None):
    """Safely delete completed/old .mma-* backup folders. Returns (count, freed_bytes)."""
    removed = 0
    freed = 0
    for path, size in list_backups(target, store):
        try:
            shutil.rmtree(path)
            removed += 1
            freed += size
        except OSError as exc:
            diag.fault("Не удалось очистить резервную копию", exc, warning=True)
    diag.log.info("Очистка резервов завершена | removed=%d bytes=%d", removed, freed)
    return removed, freed
