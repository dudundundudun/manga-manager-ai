from unittest.mock import patch

from manga_manager_ai import diagnostics as diag
from manga_manager_ai.core.builder import publish
from manga_manager_ai.core.scanner import Cancelled
from test_build import Library


class Diagnostics(Library):
    def setUp(self):
        super().setUp()
        self.home = self.path.parent
        self.log = self.home / "logs" / diag.FILENAME

    def test_detail_and_privacy(self):
        self.add("Private Work/01")
        second = self.add("Private Work/02", "green")
        (second / "ComicInfo.xml").write_text("<ComicInfo><Web>https://private.test/?token=xyz</Web></ComicInfo>")
        with diag.session(self.home, "test", "test"):
            self.assertTrue(diag.available())
            self.read()
            self.assertNotIn("[DEBUG]", self.log.read_text(encoding="utf-8"))
            diag.detailed(True)
            plan = self.plan()
            with diag.operation("test-build"):
                publish(self.store, plan)
        data = self.log.read_text(encoding="utf-8")
        for value in ("session=", "op=test-build", "Копирование страницы", "Проверка архива",
                      "state=before", "state=after", "Версия зафиксирована", "event=session.end"):
            self.assertIn(value, data)
        for value in (str(self.lib), "Private Work", "token=xyz", "private.test", "[ERROR]"):
            self.assertNotIn(value, data)
        self.assertFalse(diag.is_detailed())

    def test_corrupt_image_chain(self):
        self.add("Private Work/01")
        second = self.add("Private Work/02", "green")
        (second / "1.png").write_bytes(b"not an image")
        with diag.session(self.home, "test", "test"), diag.operation("corrupt"):
            diag.detailed(True)
            with self.assertRaises(ValueError):
                publish(self.store, self.plan())
        data = self.log.read_text(encoding="utf-8")
        self.assertIn("Проверка страницы | page=2", data)
        self.assertIn("Страница повреждена", data)
        self.assertIn("UnidentifiedImageError", data)
        self.assertIn("builder.check_image:", data)
        self.assertIn("op=corrupt", data)
        self.assertLess(data.index("[ERROR]"), data.index("Исходное состояние восстановлено"))
        self.assertNotIn("Private Work", data)

    def test_cancel_not_error(self):
        self.add("Source/01")
        self.add("Source/02", "blue")
        def stop():
            raise Cancelled()
        with diag.session(self.home, "test", "test"):
            with self.assertRaises(Cancelled):
                publish(self.store, self.plan(), check=stop)
        data = self.log.read_text(encoding="utf-8")
        self.assertNotIn("[ERROR]", data)
        self.assertIn("прервана", data)

    def test_rotation_and_restart(self):
        with patch.object(diag, "MAX_BYTES", 800), diag.session(self.home, "test", "test"):
            for i in range(100):
                diag.log.info("Проверка ротации %d", i)
        files = list(self.log.parent.glob("manager.log*"))
        self.assertEqual(len(files), 1 + diag.BACKUPS)
        self.assertIn("Проверка ротации 99", self.log.read_text(encoding="utf-8"))
        with diag.session(self.home, "test", "test"):
            self.assertNotIn("без записи о штатном", self.log.read_text(encoding="utf-8"))
        with self.log.open("a", encoding="utf-8") as file:
            file.write("Interrupted\n")
        with diag.session(self.home, "test", "test"):
            self.assertIn("без записи о штатном", self.log.read_text(encoding="utf-8"))

    def test_unavailable_sink(self):
        self.log.parent.write_text("not a folder")
        with diag.session(self.home, "test", "test"):
            self.assertFalse(diag.available())
            diag.log.info("Приложение продолжает работать")
            self.add("Folder/01")
            self.assertEqual(len(self.read().slots), 1)

    def test_unhandled_exception(self):
        with self.assertRaises(RuntimeError), diag.session(self.home, "test", "test"):
            raise RuntimeError("https://private.test/?token=xyz")
        data = self.log.read_text(encoding="utf-8")
        self.assertIn("RuntimeError", data)
        self.assertIn("test_unhandled_exception:", data)
        self.assertNotIn("token", data)
