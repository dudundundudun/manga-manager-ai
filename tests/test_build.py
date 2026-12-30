from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
from zipfile import ZipFile, ZIP_STORED

from PIL import Image

from manga_manager_ai.core.builder import make_plan, publish, recover, rollback_plan, check_output
from manga_manager_ai.core.planner import group, page_names
from manga_manager_ai.core.scanner import scan, hash_file, Cancelled
from manga_manager_ai.storage import Store


def snapshot(path):
    return {f.relative_to(path): (f.stat().st_mtime_ns, hash_file(f) if f.is_file() else "")
            for f in path.rglob("*")}


class Crash(BaseException):
    pass


class Library(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        base = Path(tmp.name)
        self.lib = base / "library"
        self.lib.mkdir()
        self.out = base / "output"
        self.out.mkdir()
        self.path = base / "data" / "test.db"
        self.store = Store(self.path)
        self.addCleanup(lambda: self.store.close())

    def add(self, name, color="red", files=("1.png",)):
        folder = self.lib / name
        folder.mkdir(parents=True, exist_ok=True)
        for file in files:
            Image.new("RGB", (20, 10), color).save(folder / file)
        return folder

    def read(self):
        result = scan([self.lib], self.out, self.store.items())
        self.store.save_scan(result)
        return group(result.items, self.store.decisions(), self.store.active())[0]

    def reopen(self):
        self.store.close()
        self.store = Store(self.path)

    def plan(self, ext=".cbz"):
        return make_plan(self.read(), [self.lib], self.out, "Test", ext)


class Build(Library):
    def setUp(self):
        super().setUp()
        self.first = self.add("Sea/01", "red", ["10.JPG", "2.png"])
        self.third = self.add("Sea/03", "blue")

    def test_build_update_and_restore(self):
        self.store.decide("total", self.read().sid, 4)
        for i, ext in enumerate((".cbz", ".zip", "")):
            before = snapshot(self.lib)
            s = self.read()
            self.assertEqual(s.coverage, f"{2+i} из 4 вышедших")
            self.assertEqual(s.partial, i != 2)
            plan = self.plan(ext)
            done = publish(self.store, plan)
            check_output(done, Path(done["dest"]))
            self.assertEqual(before, snapshot(self.lib))
            self.assertFalse(self.read().changed)
            names = [name for _, _, name in page_names(s)]
            self.assertEqual(names[:2], ["0001.png", "0002.JPG"])
            if ext:
                with ZipFile(self.out / ("Test" + ext)) as z:
                    self.assertEqual(z.namelist(), names)
                    self.assertIsNone(z.testzip())
                    self.assertTrue(all(x.compress_type == ZIP_STORED for x in z.infolist()))
            self.assertFalse((self.first / "2.png").samefile(self.out / "Test" / names[0]))
            if i < 2:
                self.add(f"Sea/0{2+i*2}", ["green", "white"][i])
                self.assertTrue(self.read().changed)
        self.assertFalse((self.out / "Test.zip").exists())
        restored = publish(self.store, rollback_plan(self.store, done))
        self.assertEqual(restored["coverage"], "3 из 4 вышедших")
        check_output(restored, self.out / "Test")
        self.assertTrue((self.out / "Test.zip").is_file())
        self.store.forget(s.sid)
        self.assertFalse(self.store.active())
        self.assertTrue((self.out / "Test.zip").is_file())

    def test_guardrails(self):
        for name in ["..", "x/y", "NUL", "a.", "x ", "LPT1.jpg", "a:b", ""]:
            with self.assertRaises(ValueError):
                make_plan(self.read(), [self.lib], self.out, name, "")
        plan = self.plan()
        with patch("manga_manager_ai.core.builder.shutil.disk_usage") as disk:
            disk.return_value.free = 0
            with self.assertRaises(ValueError):
                publish(self.store, plan)
        (self.out / "Test.cbz").write_text("mine")
        with self.assertRaises(ValueError):
            publish(self.store, plan)
        (self.first / "4.png").write_text("not a page")
        with self.assertRaises(ValueError):
            publish(self.store, self.plan(""))
        self.assertFalse((self.out / "Test").exists())

    def test_inputs_and_ownership(self):
        initial = publish(self.store, self.plan())
        plan = self.plan()
        (self.third / "1.png").write_bytes(b"corrupt")
        with self.assertRaises(ValueError):
            publish(self.store, plan)
        check_output(initial, self.out / "Test")
        spoiler = self.out / "Test" / "mine.txt"
        spoiler.write_text("test")
        with self.assertRaises(ValueError):
            publish(self.store, self.plan())
        self.assertEqual(spoiler.read_text(), "test")

    def test_cancel(self):
        old = publish(self.store, self.plan())
        def progress(i, n, msg):
            if msg == "Копирование":
                raise Cancelled()
        with self.assertRaises(Cancelled):
            publish(self.store, self.plan(), progress)
        check_output(old, self.out / "Test")
        self.assertEqual(len(list(self.out.iterdir())), 2)

    def test_locked_and_stale_plan(self):
        import sqlite3
        pending = self.plan()
        other = self.plan()
        def lock(point):
            if point == "before 0":
                with self.assertRaises(sqlite3.IntegrityError):
                    publish(self.store, other)
        current = publish(self.store, pending, hook=lock)
        with self.assertRaises(ValueError):
            publish(self.store, other)
        check_output(current, self.out / "Test")

    def test_initial_crash_and_conflict(self):
        def stop(point):
            if point == "after 0":
                raise Crash()
        with self.assertRaises(Crash):
            publish(self.store, self.plan(), hook=stop)
        self.reopen()
        recover(self.store)
        self.assertFalse((self.out / "Test").exists())
        self.assertFalse(self.store.active())
        plan = self.plan()
        def occupy(point):
            if point == "before 1":
                (self.out / "Test.cbz").write_text("foreign")
        with self.assertRaises(ValueError):
            publish(self.store, plan, hook=occupy)
        self.assertEqual((self.out / "Test.cbz").read_text(), "foreign")
        self.assertFalse((self.out / "Test").exists())

    def test_crash_recovery(self):
        old = publish(self.store, self.plan())
        self.add("Sea/02", "green")
        def stop(point):
            if point == phase:
                raise Crash()
        for phase in [f"{when} {i}" for i in range(4) for when in ("before", "after")] + [
                "before commit", "after commit"]:
            with self.subTest(phase):
                plan = self.plan(".zip")
                with self.assertRaises(Crash):
                    publish(self.store, plan, hook=stop)
                self.reopen()
                recover(self.store)
                self.assertEqual(recover(self.store), [])
                current = self.store.active()[plan["series"]]
                self.assertEqual(current["id"], (plan if phase == "after commit" else old)["id"])
                check_output(current, self.out / "Test")
