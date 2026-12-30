import os
from pathlib import Path
import tempfile
import time
import unittest
from unittest.mock import patch

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
from PIL import Image
from PySide6.QtCore import QEvent, Qt, QTimer
from PySide6.QtGui import QFontDatabase, QKeyEvent
from PySide6.QtWidgets import QApplication, QLineEdit, QPushButton

from manga_manager_ai import diagnostics as diag
from manga_manager_ai.ui.style import STYLE
from manga_manager_ai.ui.viewer import PageViewer, SeamViewer
from manga_manager_ai.ui.window import Window
from test_build import snapshot


class Interface(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.app = QApplication.instance() or QApplication([])
        if "Segoe UI" not in QFontDatabase.families():
            for name in ("segoeui", "seguisb", "segoeuib"):
                QFontDatabase.addApplicationFont(f"C:/Windows/Fonts/{name}.ttf")
        cls.app.setStyle("Fusion")
        cls.app.setStyleSheet(STYLE)

    def wait(self, w):
        deadline = time.monotonic() + 15
        while w.worker and time.monotonic() < deadline:
            self.app.processEvents()
            time.sleep(0.005)
        self.app.processEvents()
        self.assertIsNone(w.worker)

    def capture(self, w, name):
        self.app.processEvents()
        if os.environ.get("MMA_SHOTS"):
            out = Path("build/ui_preview")
            out.mkdir(parents=True, exist_ok=True)
            w.grab().save(str(out / f"{name}.png"))

    @patch("manga_manager_ai.ui.dialogs.message", return_value=False)
    @patch("manga_manager_ai.ui.dialogs.confirm", return_value=True)
    def test_end_to_end_library_builder_ready(self, confirm, message):
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp)
            w = Window(home)
            w.show()
            self.capture(w, "01_welcome")

            w.switch_demo()
            self.wait(w)
            before = snapshot(home / "demo/library")

            # Library tab: authors list & cover card grid populated
            self.assertEqual(w.active_tab, 0)
            self.assertGreaterEqual(w.library_view.grid.count(), 10)
            self.assertGreaterEqual(w.library_view.authors.count(), 3)
            self.capture(w, "02_library")

            # Filter to "Без автора"
            no_author_row = next(
                i for i in range(w.library_view.authors.count())
                if w.library_view.authors.item(i).data(0x0100) == "__none__"
            )
            w.library_view.authors.setCurrentRow(no_author_row)
            self.app.processEvents()
            self.assertGreater(w.library_view.grid.count(), 0)

            # Back to all works, select 3 chapters of "После дождя" [RU] and send to Builder
            w.library_view.authors.setCurrentRow(0)
            self.app.processEvents()
            chosen = [it for it in w.items if it.title == "После дождя" and it.lang == "RU"]
            self.assertEqual(len(chosen), 3)
            w._on_send_to_builder(chosen)
            self.app.processEvents()

            self.assertEqual(w.active_tab, 2)
            self.assertEqual(w.builder_view.chapters.count(), 3)
            self.assertEqual(w.builder_view.title_edit.text(), "После дождя")
            self.assertEqual(w.builder_view.author_edit.text(), "Аки Мори")
            self.assertTrue(w.builder_view.build_btn.isEnabled())
            self.capture(w, "03_builder")

            # Reorder first two chapters via button, then restore
            w.builder_view.chapters.setCurrentRow(0)
            w.builder_view._shift(1)
            w.builder_view._shift(-1)

            # Build into default Variant A (Каталог \ Автор \ Название \ 001.png...)
            w.builder_view.build_btn.click()
            self.wait(w)
            confirm.assert_called_once()
            self.assertEqual(w.active_tab, 3)

            dest = home / "demo/result/Аки Мори/После дождя"
            self.assertTrue(dest.is_dir())
            self.assertEqual(sorted(p.name for p in dest.iterdir()),
                             [f"{i:03d}.png" for i in range(1, 10)])
            self.assertEqual(snapshot(home / "demo/library"), before)
            self.assertEqual(w.ready_view.grid.count(), 1)
            self.capture(w, "04_ready")

            # Edit ready collection reloads it into Builder
            w.ready_view.btn_edit.click()
            self.app.processEvents()
            self.assertEqual(w.active_tab, 2)
            self.assertEqual(w.builder_view.chapters.count(), 3)
            w.close()

    def test_viewer_and_seam_viewer(self):
        with tempfile.TemporaryDirectory() as tmp:
            w = Window(Path(tmp))
            w.show()
            w.switch_demo()
            self.wait(w)
            item = next(it for it in w.items if len(it.pages) >= 3)
            pv = PageViewer(w, item)
            pv.show()
            self.capture(pv, "05_viewer")

            # Verify duplicated Page Down / Page Up navigation
            pv.keyPressEvent(QKeyEvent(QEvent.KeyPress, Qt.Key_PageDown, Qt.NoModifier))
            self.assertEqual(pv.index, 1)
            pv.keyPressEvent(QKeyEvent(QEvent.KeyPress, Qt.Key_PageDown, Qt.NoModifier))
            self.assertEqual(pv.index, 2)
            pv.keyPressEvent(QKeyEvent(QEvent.KeyPress, Qt.Key_PageUp, Qt.NoModifier))
            self.assertEqual(pv.index, 1)

            # Verify slideshow presets (1..15..60s) + custom delay (>15s) + persistence
            pv.set_slideshow_delay(1)
            self.assertEqual(pv.slideshow_delay_seconds(), 1)
            self.assertFalse(pv.delay_spin.isVisible())
            pv.set_slideshow_delay(15)
            self.assertEqual(pv.slideshow_delay_seconds(), 15)
            pv.set_slideshow_delay(25)
            self.assertEqual(pv.slideshow_delay_seconds(), 25)
            self.assertTrue(pv.delay_spin.isVisible())

            # Verify slideshow progression, stop on last page, and loop mode
            pv.go(0)
            pv.loop_check.setChecked(False)
            pv.start_slideshow()
            self.assertTrue(pv._slideshow_active)
            self.assertEqual(pv._slide_timer.interval(), 25000)
            self.capture(pv, "05b_viewer_slideshow")
            pv._on_slideshow_tick()
            self.assertEqual(pv.index, 1)
            pv._on_slideshow_tick()
            self.assertEqual(pv.index, 2)
            pv._on_slideshow_tick()  # last page with loop=False stops slideshow cleanly
            self.assertFalse(pv._slideshow_active)

            pv.loop_check.setChecked(True)
            pv.start_slideshow()
            pv._on_slideshow_tick()  # wraps to page 0 when loop=True
            self.assertEqual(pv.index, 0)
            self.assertTrue(pv._slideshow_active)
            pv.stop_slideshow()

            # Verify fullscreen toggle & Esc exits fullscreen without closing dialog
            pv.toggle_fullscreen()
            self.app.processEvents()
            self.assertTrue(pv.isFullScreen())
            pv.keyPressEvent(QKeyEvent(QEvent.KeyPress, Qt.Key_Escape, Qt.NoModifier))
            self.app.processEvents()
            self.assertFalse(pv.isFullScreen())
            self.assertTrue(pv.isVisible())

            # Verify hide/show chrome panels + Esc restores panels
            pv.toggle_chrome()
            self.assertFalse(pv.top_bar.isVisible())
            self.assertFalse(pv.bottom_bar.isVisible())
            pv.keyPressEvent(QKeyEvent(QEvent.KeyPress, Qt.Key_Escape, Qt.NoModifier))
            self.assertTrue(pv.top_bar.isVisible())
            self.assertTrue(pv.bottom_bar.isVisible())
            pv.close()

            # Verify saved slideshow preferences reload on next PageViewer open
            pv2 = PageViewer(w, item)
            self.assertEqual(pv2.slideshow_delay_seconds(), 25)
            self.assertTrue(pv2.loop_check.isChecked())
            pv2.close()

            sv = SeamViewer(w, w.items[0], w.items[1])
            sv.show()
            self.capture(sv, "06_seam")
            sv.close()
            w.close()

    def test_settings_dialog_and_edit(self):
        with tempfile.TemporaryDirectory() as tmp:
            w = Window(Path(tmp))
            w.show()
            w.switch_demo()
            self.wait(w)

            def close_settings():
                box = self.app.activeModalWidget()
                self.capture(box, "07_settings")
                next(b for b in box.findChildren(QPushButton) if b.text() == "Отмена").click()

            QTimer.singleShot(40, close_settings)
            w.open_settings_dialog()

            # Test simple metadata edit on an item
            target_item = w.items[0]

            def save_edit():
                box = self.app.activeModalWidget()
                edits = box.findChildren(QLineEdit)
                edits[1].setText("Новый Автор")
                edits[2].setText("日本語タイトル")
                next(b for b in box.findChildren(QPushButton) if b.text() == "Сохранить").click()

            QTimer.singleShot(40, save_edit)
            w._on_edit_item(target_item)
            self.assertTrue(any(it.author == "Новый Автор" for it in w._effective_items()))
            self.assertEqual(w.store.get_work_meta(target_item.uid).get("title_jp"), "日本語タイトル")
            w.close()

    def test_external_explorer_drop(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            dropped = root / "drop_folder" / "[DropAuthor] Dropped Story Ch. 1"
            dropped.mkdir(parents=True)
            Image.new("RGB", (30, 40), "purple").save(dropped / "cover.png")
            Image.new("RGB", (30, 40), "blue").save(dropped / "01.png")

            w = Window(root / "profile")
            w.show()
            w._on_external_drop([str(dropped)])
            self.wait(w)
            self.assertEqual(w.active_tab, 2)
            self.assertEqual(w.builder_view.chapters.count(), 1)
            self.assertEqual(w.builder_view.author_edit.text(), "DropAuthor")
            w.close()

    @patch("manga_manager_ai.ui.dialogs.message", return_value=False)
    @patch("manga_manager_ai.ui.dialogs.confirm", return_value=True)
    def test_worker_error_logged_cleanly(self, confirm, message):
        with tempfile.TemporaryDirectory() as tmp, diag.session(tmp, "test", "test"):
            home = Path(tmp)
            w = Window(home)
            w.show()
            w.switch_demo()
            self.wait(w)
            chosen = [it for it in w.items if it.title == "После дождя" and it.lang == "RU"]
            w._on_send_to_builder(chosen)
            # Corrupt a source image right before publish (after hashing)
            Path(chosen[0].path, chosen[0].pages[0].name).write_bytes(b"corrupt")
            w.builder_view.build_btn.click()
            self.wait(w)
            w.close()
            message.assert_called_once()
            records = (home / "logs" / diag.FILENAME).read_text(encoding="utf-8")
            self.assertIn("Страница изменилась", records)

    @patch("manga_manager_ai.ui.dialogs.message", return_value=False)
    def test_confirm_dialog_handles_new_author_subfolder_and_remembers_target(self, message):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "library" / "[AMAM (Ame Arare)] Test Ch. 1"
            src.mkdir(parents=True)
            Image.new("RGB", (30, 40), "green").save(src / "01.png")
            catalog = root / "manga_catalogue"
            catalog.mkdir()

            w = Window(root / "profile")
            w.show()
            w.config["sources"] = [str(root / "library")]
            w.store.set("config", w.config)
            w.start_scan()
            self.wait(w)

            # Default browse dir for target points to parent of source, never cwd/dist
            self.assertEqual(Path(w._default_browse_dir(for_target=True)).resolve(), root.resolve())

            w._on_send_to_builder(w.items)
            self.app.processEvents()

            def click_confirm():
                box = self.app.activeModalWidget()
                self.assertIsNotNone(box)
                next(b for b in box.findChildren(QPushButton) if b.text() == "Подтвердить").click()

            # First build: target unset -> prompts once, then real dialogs.confirm succeeds even though
            # catalog / "AMAM (Ame Arare)" does NOT exist yet!
            with patch("manga_manager_ai.ui.window.QFileDialog.getExistingDirectory", return_value=str(catalog)) as picker:
                QTimer.singleShot(40, click_confirm)
                w.builder_view.build_btn.click()
                self.wait(w)
                picker.assert_called_once()

            built = catalog / "AMAM (Ame Arare)" / w.items[0].title / "001.png"
            self.assertTrue(built.is_file())
            self.assertEqual(Path(w.config["target"]).resolve(), catalog.resolve())

            # Second build (new title): target already saved -> picker must NOT open again
            w._on_send_to_builder(w.items)
            w.builder_view.title_edit.setText("Second Build")
            with patch("manga_manager_ai.ui.window.QFileDialog.getExistingDirectory") as picker:
                QTimer.singleShot(40, click_confirm)
                w.builder_view.build_btn.click()
                self.wait(w)
                picker.assert_not_called()

            self.assertTrue((catalog / "AMAM (Ame Arare)" / "Second Build" / "001.png").is_file())
            w.close()

    def test_change_event_after_close_does_not_touch_closed_db(self):
        with tempfile.TemporaryDirectory() as tmp:
            w = Window(Path(tmp))
            w.show()
            store = w.store
            self.assertFalse(store.closed)
            w.close()
            self.assertTrue(store.closed)
            self.assertIsNone(w.store)
            # Simulate late Windows ActivationChange firing after closeEvent
            with patch.object(w, "isActiveWindow", return_value=True):
                w.changeEvent(QEvent(QEvent.ActivationChange))
                w._sync_mcp_badges()
                w._on_queue_changed(0)
