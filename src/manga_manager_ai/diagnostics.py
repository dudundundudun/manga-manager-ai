"""Local diagnostics. Events contain counters, stable references and fixed labels only.

The publication journal in SQLite is the source of truth for recovery. Losing a
diagnostic file must never interrupt a write or change a recovery decision.
"""
from contextlib import contextmanager
from contextvars import ContextVar
from datetime import datetime
import hashlib
import logging
from logging.handlers import RotatingFileHandler
import os
from pathlib import Path
import platform
import threading
import traceback
from uuid import uuid4

MAX_BYTES = 2 * 1024 * 1024
BACKUPS = 4
FILENAME = "manager.log"
log = logging.getLogger("manga_manager_ai")
log.propagate = False
log.addHandler(logging.NullHandler())
log.setLevel(logging.INFO)
_operation = ContextVar("operation", default="-")
_sink = None


def reference(value):
    """Correlate the same local resource without logging its name."""
    return hashlib.sha256(str(value).encode("utf-8", "surrogatepass")).hexdigest()[:12]


def new_id():
    return uuid4().hex[:12]


@contextmanager
def operation(token):
    previous = _operation.set(token)
    try:
        yield
    finally:
        _operation.reset(previous)


class LocalFile(RotatingFileHandler):
    failed = False

    def handleError(self, record):
        # A full disk or a temporarily locked log file must not break the app.
        self.failed = True


class Formatter(logging.Formatter):
    def __init__(self, session_id):
        super().__init__()
        self.session_id = session_id

    def format(self, record):
        stamp = datetime.fromtimestamp(record.created).astimezone().isoformat(timespec="milliseconds")
        msg = record.getMessage().replace("\r", r"\r").replace("\n", r"\n")
        return (f"{stamp} [{record.levelname}] session={self.session_id} "
                f"op={_operation.get()} thread={record.thread} | {msg}")


def available():
    return _sink is not None and not _sink.failed


def is_detailed():
    return log.isEnabledFor(logging.DEBUG)


def detailed(enabled):
    log.setLevel(logging.DEBUG if enabled else logging.INFO)
    log.info("Подробная запись %s", "включена" if enabled else "выключена")


def _describe(exc):
    frames = []
    module = ""
    for frame, line in traceback.walk_tb(exc.__traceback__):
        module = frame.f_globals.get("__name__", "")
        frames.append(f"{module}.{frame.f_code.co_name}:{line}")
    parts = [type(exc).__name__]
    if isinstance(exc, OSError):
        if exc.errno is not None:
            parts.append(f"errno={exc.errno} ({os.strerror(exc.errno)})")
        if getattr(exc, "winerror", None) is not None:
            parts.append(f"winerror={exc.winerror}")
        if exc.filename:
            parts.append(f"file={reference(exc.filename)}")
    elif hasattr(exc, "sqlite_errorname"):
        parts.append(exc.sqlite_errorname)
    elif module.startswith("manga_manager_ai.") and type(exc) in (ValueError, RuntimeError):
        # The app puts paths and XML values after the separator. Never append
        # arbitrary messages from third-party parsers or traceback locals.
        reason = str(exc).split("•", 1)[0].split("\n", 1)[0].strip()
        if reason and not any(c in reason for c in ("/", "\\", ":", "=", "@")):
            parts.append(reason[:160])
        target = str(exc).rsplit("•", 1)[-1].split("\n")[-1].strip()
        if Path(target).is_absolute():
            parts.append(f"file={reference(target)}")
    elif isinstance(exc, ZeroDivisionError):
        parts.append("Деление на ноль")
    if frames:
        parts.append(" → ".join(frames[-24:]))
    return " | ".join(parts)


def fault(label, exc, *, warning=False):
    """Include nested causes and call sites without dumping inputs or locals."""
    try:
        seen = set()
        chain = []
        while exc is not None and id(exc) not in seen and len(chain) < 6:
            chain.append(_describe(exc))
            seen.add(id(exc))
            exc = exc.__cause__ or (None if exc.__suppress_context__ else exc.__context__)
        log.log(logging.WARNING if warning else logging.ERROR, "%s | %s", label, " ← ".join(chain))
    except Exception:
        log.error("%s | Не удалось разобрать исключение", label)


def _unfinished(path):
    if not path.is_file():
        return False
    with path.open("rb") as f:
        f.seek(max(0, path.stat().st_size - 4096))
        tail = f.read().rstrip().splitlines()
    return bool(tail and b"event=session.end" not in tail[-1])


@contextmanager
def session(home, version, qt):
    global _sink
    path = Path(home) / "logs" / FILENAME
    try:
        path.parent.mkdir(parents=True, exist_ok=True)
        unfinished = _unfinished(path)
        handler = LocalFile(path, maxBytes=MAX_BYTES, backupCount=BACKUPS,
                            encoding="utf-8", errors="backslashreplace")
    except OSError:
        yield
        return
    handler.setFormatter(Formatter(new_id()))
    _sink = handler
    log.addHandler(handler)
    previous_hook = threading.excepthook

    def thread_error(args):
        fault("Необработанная ошибка потока", args.exc_value)
        previous_hook(args)

    threading.excepthook = thread_error
    try:
        log.info("Запуск | version=%s os=%s-%s python=%s qt=%s pid=%d",
                 version, platform.system(), platform.release(), platform.python_version(), qt, os.getpid())
        if unfinished:
            log.warning("Предыдущий сеанс без записи о штатном завершении")
        yield
    except Exception as exc:
        fault("Сбой приложения", exc)
        raise
    else:
        log.info("Приложение закрыто | event=session.end")
    finally:
        threading.excepthook = previous_hook
        log.removeHandler(handler)
        _sink = None
        log.setLevel(logging.INFO)
        try:
            handler.close()
        except OSError:
            pass
