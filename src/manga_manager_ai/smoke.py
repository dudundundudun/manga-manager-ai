"""Packaged diagnostics. Never opens the user's database or library."""
from pathlib import Path
from tempfile import TemporaryDirectory
import time

from PySide6.QtCore import qVersion
from . import diagnostics as diag, VERSION, PREVIEW
from .core.builder import check_output, make_plan, publish
from .core.catalog import Catalog
from .core.planner import CATALOG_AUTHOR_FOLDER, catalog_destination, custom_series
from .core.research import investigate
from .ui.window import Window


def test_local_model(legacy=False, split=False):
    """Explicit opt-in for a packaged test with one synthetic title."""
    from .core import local_ai
    from .core.models import DEFAULT, LocalModel, discover_paths
    try:
        key = "qwen35" if split else DEFAULT
        model = local_ai.discover() if legacy else LocalModel(key, discover_paths().get(key, ""))
        with local_ai.session(model, lambda: None) as predict:
            return 0 if predict({"A": "Winter Sea", "B": "Sunrise"}, "Sunrise") == "B" else 11
    except (OSError, local_ai.ModelError):
        return 10


def smoke_test(app, preview=False):
    with TemporaryDirectory(prefix="mma-test-") as directory:
        home = Path(directory)
        with diag.session(home, PREVIEW if preview else VERSION, qVersion()):
            result = test_window(app, home, preview)
        text = (home / "logs" / diag.FILENAME).read_text(encoding="utf-8")
        if "Обход завершён" not in text or "event=session.end" not in text or "[ERROR]" in text:
            return 6
        return result


def test_window(app, home, preview=False):
    window = Window(home, preview)
    try:
        window.show()
        app.processEvents()
        if window.windowIcon().pixmap(32, 32).isNull():
            return 2
        window.switch_demo()
        while window.worker:
            app.processEvents()
            time.sleep(0.01)
        if len(window.items) < 10 or window.library_view.grid.count() < 10:
            return 3
        chosen = [it for it in window.items if it.title == "После дождя" and it.lang == "RU"]
        if len(chosen) != 3:
            return 4
        window._on_send_to_builder(chosen)
        if window.builder_view.chapters.count() != 3:
            return 5
        catalog = Catalog.read("Тест", "", "", "2. Утро\n1. После дождя")
        if not investigate(window.items, catalog, None, window.store).rows[0]:
            return 8
        if not preview:
            s = custom_series("После дождя", "Аки Мори", chosen)
            author_sub, folder_name = catalog_destination(s.title, s.author, CATALOG_AUTHOR_FOLDER)
            plan = make_plan(s, window.config["sources"], window.config["target"],
                             folder_name, "", window.store.path.parent,
                             author_folder=author_sub, min_digits=3)
            result = publish(window.store, plan)
            check_output(result, Path(result["dest"]))
            if not (Path(window.config["target"]) / "Аки Мори" / "После дождя" / "001.png").is_file():
                return 7
        return 0
    finally:
        window.close()
