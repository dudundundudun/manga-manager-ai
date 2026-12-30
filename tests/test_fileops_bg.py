import os
from pathlib import Path
import tempfile
import threading
import time
import unittest
from unittest.mock import patch

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
from PIL import Image
from PySide6.QtGui import QFontDatabase
from PySide6.QtWidgets import QApplication

from manga_manager_ai.core import fileops
from manga_manager_ai.core.scanner import scan
from manga_manager_ai.ui.style import STYLE
from manga_manager_ai.ui.window import Window
from test_build import Library


class FileOpsAndBackgroundTest(Library):
    @classmethod
    def setUpClass(cls):
        cls.app = QApplication.instance() or QApplication([])
        if "Segoe UI" not in QFontDatabase.families():
            for name in ("segoeui", "seguisb", "segoeuib"):
                QFontDatabase.addApplicationFont(f"C:/Windows/Fonts/{name}.ttf")
        cls.app.setStyle("Fusion")
        cls.app.setStyleSheet(STYLE)

    def test_fileops_guardrails_and_rename(self):
        folder = self.add("[Aki] Old Name", "red")
        sibling = self.add("[Aki] Existing Sibling", "blue")
        archive = self.lib / "Sample.cbz"
        archive.write_bytes(b"PK")

        # Cannot touch library root itself or outside paths
        with self.assertRaises(fileops.FileOpError):
            fileops.validate_managed_path(self.lib, [self.lib])
        with self.assertRaises(fileops.FileOpError):
            fileops.validate_managed_path(self.lib.parent, [self.lib])

        # Reject bad Windows names and collisions
        for bad in ("", "..", "bad:name", "a/b", "CON", "ends."):
            with self.assertRaises(fileops.FileOpError):
                fileops.rename_path_on_disk(folder, bad, [self.lib])
        with self.assertRaises(fileops.FileOpError):
            fileops.rename_path_on_disk(folder, sibling.name, [self.lib])

        # Clean rename works and preserves archive extension when keep_ext=True
        renamed_dir = fileops.rename_path_on_disk(folder, "[Aki] New Name", [self.lib])
        self.assertTrue(renamed_dir.is_dir())
        self.assertFalse(folder.exists())

        renamed_arc = fileops.rename_path_on_disk(archive, "Clean Archive", [self.lib], keep_ext=True)
        self.assertEqual(renamed_arc.name, "Clean Archive.cbz")
        self.assertTrue(renamed_arc.is_file())

    def test_window_non_blocking_background_task_and_delete(self):
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp)
            w = Window(home)
            w.show()
            w.switch_demo()
            deadline = time.monotonic() + 15
            while w.worker and time.monotonic() < deadline:
                self.app.processEvents()
                time.sleep(0.005)
            self.assertIsNone(w.worker)
            initial_count = len(w.items)
            self.assertGreaterEqual(initial_count, 10)

            # 1. Start a non-blocking background task and verify UI stays 100% enabled!
            gate = threading.Event()
            started = threading.Event()

            def bg_action(store, progress, check, on_saved):
                progress(1, 5, "Загрузка тегов (1/5, найдено 1): После дождя")
                started.set()
                # Concurrent SQLite write under WAL mode while main window is open
                store.save_work_meta(w.items[0].uid, tags="романтика, фон")
                on_saved(1, 1, 5)
                gate.wait(timeout=5)
                return {"found": 1, "skipped": 0, "errors": []}

            w.run_background_task("Загрузка тегов…", bg_action, done_label="Загрузка тегов завершена")
            self.assertTrue(started.wait(timeout=5))
            self.app.processEvents()

            # UI MUST remain completely interactive!
            self.assertTrue(w.top.isEnabled())
            self.assertTrue(w.stack.isEnabled())
            self.assertTrue(w.bg_bar_wrap.isVisible())

            if os.environ.get("MMA_SHOTS"):
                out = Path("build/ui_preview")
                out.mkdir(parents=True, exist_ok=True)
                w.grab().save(str(out / "14_bg_nonblocking.png"))

            # User can freely switch tabs and search while background runs
            w.switch_tab(1)
            self.app.processEvents()
            self.assertEqual(w.active_tab, 1)
            w.switch_tab(0)
            w.library_view.search.setText("После дождя")
            self.app.processEvents()
            self.assertGreater(w.library_view.grid.count(), 0)
            w.library_view.search.clear()

            # Let background finish and verify saved tags appear
            gate.set()
            deadline = time.monotonic() + 10
            while w.bg_worker and time.monotonic() < deadline:
                self.app.processEvents()
                time.sleep(0.01)
            self.app.processEvents()
            self.assertIsNone(w.bg_worker)
            self.assertIn("Обновлено в базе: 1", w.bg_label.text())
            self.assertEqual(w.store.get_work_meta(w.items[0].uid)["tags"], "романтика, фон")

            # 2. Safe delete to Recycle Bin (mocked recycle call so OS Trash stays clean)
            target_item = w.items[0]
            w._on_send_to_builder([target_item])
            self.assertEqual(w.builder_view.chapters.count(), 1)
            with patch("manga_manager_ai.ui.window.dialogs.message", return_value=True), \
                 patch("manga_manager_ai.ui.window.move_to_trash", return_value=[Path(target_item.path)]) as mock_trash:
                w._on_delete_items([target_item])
            mock_trash.assert_called_once()
            self.assertEqual(len(w.items), initial_count - 1)
            self.assertEqual(w.builder_view.chapters.count(), 0)
            w.close()
