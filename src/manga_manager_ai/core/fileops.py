"""Safe local file and folder operations (Windows Recycle Bin, rename, Explorer reveal).

Every destructive action moves files/folders to the Windows Recycle Bin (Корзина)
instead of permanent deletion, and refuses to operate outside configured library roots.
"""
import ctypes
from ctypes import wintypes
import os
from pathlib import Path
import re
import subprocess

from .. import diagnostics as diag

_BAD_NAME_CHARS = re.compile(r'[<>:"/\\|?*\x00-\x1f]')
_WINDOWS_RESERVED = {
    "con", "prn", "aux", "nul",
    *(f"com{i}" for i in range(1, 10)),
    *(f"lpt{i}" for i in range(1, 10)),
}


class FileOpError(Exception):
    """Plain-Russian error raised when a disk operation is unsafe or rejected by the OS."""


def _resolve_roots(allowed_roots) -> list[Path]:
    out = []
    for r in allowed_roots or ():
        if not r:
            continue
        try:
            out.append(Path(r).resolve())
        except OSError:
            continue
    return out


def validate_managed_path(path, allowed_roots) -> Path:
    """Ensure path exists, is not a root/drive, and sits strictly inside configured library/catalog roots."""
    if not path:
        raise FileOpError("Не указан путь к папке или файлу.")
    try:
        p = Path(path).resolve()
    except OSError as exc:
        raise FileOpError(f"Не удалось прочитать путь: {path}") from exc
    if not p.exists():
        raise FileOpError(f"Папка или файл уже не существует на диске:\n{p}")
    if p == p.parent:
        raise FileOpError("Нельзя выполнять это действие с корневым диском.")
    roots = _resolve_roots(allowed_roots)
    if not roots:
        raise FileOpError("Не заданы рабочие папки библиотеки.")
    for r in roots:
        if p == r:
            raise FileOpError("Нельзя удалить или переименовать саму корневую папку библиотеки.")
        if p.is_relative_to(r):
            return p
    raise FileOpError("Операция разрешена только для папок внутри вашей библиотеки или каталога.")


def _windows_recycle(paths: list[Path]):
    """Move paths to the Windows Recycle Bin via native SHFileOperationW (FOF_ALLOWUNDO)."""
    class SHFILEOPSTRUCTW(ctypes.Structure):
        _fields_ = [
            ("hwnd", wintypes.HWND),
            ("wFunc", wintypes.UINT),
            ("pFrom", wintypes.LPCWSTR),
            ("pTo", wintypes.LPCWSTR),
            ("fFlags", ctypes.c_uint16),
            ("fAnyOperationsAborted", wintypes.BOOL),
            ("hNameMappings", wintypes.LPVOID),
            ("lpszProgressTitle", wintypes.LPCWSTR),
        ]

    FO_DELETE = 0x0003
    FOF_SILENT = 0x0004
    FOF_NOCONFIRMATION = 0x0010
    FOF_ALLOWUNDO = 0x0040
    FOF_NOERRORUI = 0x0400

    joined = "\0".join(str(p) for p in paths) + "\0\0"
    op = SHFILEOPSTRUCTW()
    op.hwnd = None
    op.wFunc = FO_DELETE
    op.pFrom = joined
    op.pTo = None
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI
    op.fAnyOperationsAborted = False
    op.hNameMappings = None
    op.lpszProgressTitle = None

    rc = ctypes.windll.shell32.SHFileOperationW(ctypes.byref(op))
    if rc != 0 or op.fAnyOperationsAborted:
        raise FileOpError(
            "Не удалось переместить в Корзину Windows (возможно, файл открыт в другой программе)."
            + (f" Код: {rc}" if rc else "")
        )


def move_to_trash(paths, allowed_roots) -> list[Path]:
    """Safely move one or more folders/archives inside allowed_roots to the Windows Recycle Bin."""
    raw_list = [paths] if isinstance(paths, (str, Path)) else list(paths)
    if not raw_list:
        return []
    validated = []
    seen = set()
    for p in raw_list:
        vp = validate_managed_path(p, allowed_roots)
        if vp not in seen:
            seen.add(vp)
            validated.append(vp)

    if os.name == "nt":
        _windows_recycle(validated)
    else:
        raise FileOpError("Удаление в Корзину поддерживается в этой сборке только на Windows.")

    for vp in validated:
        diag.log.info("Перемещено в Корзину | path=%s", diag.reference(vp))
    return validated


def validate_new_filename(new_name: str) -> str:
    clean = (new_name or "").strip()
    if not clean or clean in (".", ".."):
        raise FileOpError("Введите новое имя папки или файла.")
    if _BAD_NAME_CHARS.search(clean):
        raise FileOpError('Имя не может содержать символы: \\ / : * ? " < > |')
    if clean.endswith((".", " ")):
        raise FileOpError("Имя в Windows не может заканчиваться точкой или пробелом.")
    stem = Path(clean).stem.casefold()
    if stem in _WINDOWS_RESERVED:
        raise FileOpError("Это имя зарезервировано системой Windows — выберите другое.")
    return clean


def rename_path_on_disk(path, new_name: str, allowed_roots, *, keep_ext: bool = False) -> Path:
    """Safely rename a folder or archive on disk inside allowed_roots."""
    src = validate_managed_path(path, allowed_roots)
    clean = validate_new_filename(new_name)
    if keep_ext and src.is_file() and src.suffix:
        if not clean.casefold().endswith(src.suffix.casefold()):
            clean = clean + src.suffix
    dst = src.with_name(clean)
    if dst == src and dst.name == src.name:
        return src
    # On case-insensitive Windows NTFS, allow case-only renames while blocking genuine collisions
    if dst.exists() and dst.name.casefold() != src.name.casefold():
        raise FileOpError(f"Папка или файл с именем «{clean}» уже существует в этом месте.")
    try:
        src.rename(dst)
    except OSError as exc:
        raise FileOpError(
            f"Не удалось переименовать (возможно, файл открыт в другой программе):\n{exc}"
        ) from exc
    diag.log.info("Переименовано на диске | old=%s new=%s", diag.reference(src), diag.reference(dst))
    return dst


def reveal_in_explorer(path) -> bool:
    """Highlight a folder or archive file in Windows Explorer."""
    p = Path(path)
    if not p.exists():
        return False
    if os.name == "nt":
        subprocess.Popen(["explorer", "/select,", str(p.resolve())])
        return True
    return False
