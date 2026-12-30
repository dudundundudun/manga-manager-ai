import os
import unittest

from manga_manager_ai.core.parser import parse, number_key, natural
from manga_manager_ai.core.planner import group, page_names, CHECK, SINGLE
from manga_manager_ai.core.scanner import scan, validate_dirs
from test_build import Library, snapshot


class Parser(unittest.TestCase):
    def test_examples(self):
        title = "[Gomikasu Tarou (Namaribou Nayonayo)] Boku... Josei You Fuuzoku de Beit Shitemashite.... "
        items = [parse(title + m) for m in ["_ I", "Ch. 2", "Ch. 3", "Saishu", "Bangai"]]
        self.assertEqual(len(set(x.title for x in items)), 1)
        self.assertEqual([x.number or x.marker for x in items], ["1", "2", "3", "saishu", "bangai"])
        self.assertEqual(items[0].artist, "Namaribou Nayonayo")
        self.assertEqual(items[0].circle, "Gomikasu Tarou")
        for a, b in [("Kanojo no Sentaku Zenpen", "Kanojo no Sentaku Kouhen"),
                     ("Kyouju no Tsuma", "Zoku Kyouju no Tsuma"),
                     ("海の声 前編", "海の声後編"),
                     ("Zecchou Yokkyuu [Decensored] [Ongoing] [Digital]",
                      "Zecchou Yokkyuu [English] =Tigoris Translates= =Noraneko=")]:
            self.assertEqual(parse(a).title, parse(b).title)
        it = parse("[真･聖堂☆本舗 (聖☆司)] 日本語の題名 ｜ English Title [英訳] [無修正] [DL版]")
        self.assertEqual(it.variants, ["日本語の題名", "English Title"])
        self.assertEqual(it.artist, "聖☆司")
        self.assertEqual(it.lang, "EN")
        it = parse("[Artist] Sea Ch. 2 [English] [")
        self.assertEqual((it.author, it.title, it.number, it.lang), ("Artist", "Sea", "2", "EN"))
        self.assertEqual(parse("[English] Sea [RJ01234567]").codes, ["RJ01234567"])
        self.assertFalse(parse("[English] 2026").number)
        self.assertFalse(parse("[English] 2026").author)
        self.assertEqual(parse("1LDK+JK_ title Ch. 1-63").number, "1-63")
        self.assertEqual(parse("Sea 第２話").number, "2")
        self.assertEqual(parse("Sea IV").number, "4")
        self.assertEqual(parse("Sea Part 1a").number, "1a")
        self.assertNotEqual(number_key("1.1"), number_key("1.10"))
        self.assertEqual(number_key("01"), number_key("1"))
        self.assertEqual(sorted(["10.jpg", "2.jpg"], key=natural), ["2.jpg", "10.jpg"])


class Catalog(Library):
    def test_xml_and_conflict(self):
        for i, contents in enumerate(["", "<broken", "<!DOCTYPE a><ComicInfo/>",
            "<ComicInfo><Number>2</Number><PageCount>4</PageCount>"
            "<Web>https://one.test/a https://two.test/RJ00123456</Web></ComicInfo>"]):
            (self.add(f"Sea Ch. {i}") / "ComicInfo.xml").write_text(contents)
        report = scan([self.lib])
        self.assertEqual(len(report.items), 4)
        self.assertTrue(all(i.warnings for i in report.items))
        it = report.items[-1]
        self.assertEqual(it.number, "3")
        self.assertEqual(len(it.xml["urls"]), 2)
        self.assertEqual(it.parsed.codes, ["RJ00123456"])
        self.assertIn("XML • 2", it.conflicts[0])

    def test_cache_nested_target_and_offline(self):
        self.add("Sea/01")
        self.add("Sea/02")
        target = self.lib / "Collected"
        self.add("Collected/Book")
        sources = [self.lib, self.lib / "Sea", self.lib]
        report = scan(sources, target)
        self.assertEqual(len(report.items), 2)
        report = scan(sources, target, report.items)
        self.assertEqual(report.cached, 2)
        with self.assertRaises(ValueError):
            validate_dirs([self.lib], self.lib)
        with self.assertRaises(ValueError):
            validate_dirs([self.lib / "Sea"], self.lib)
        with self.assertRaises(ValueError):
            validate_dirs([self.lib], self.lib / "Sea" / "01")
        self.lib.rename(self.lib.with_name("disabled"))
        offline = scan([self.lib], self.out, report.items)
        self.assertEqual(len(offline.items), 2)
        self.assertTrue(all(it.offline for it in offline.items))
        self.assertEqual(group(offline.items, {})[0].coverage, "Источник недоступен")

    def test_order_and_versions(self):
        self.add("Sea/1")
        self.add("Sea/2 EN", "pink")
        chosen = self.add("Sea/2 RU", "green")
        self.add("Sea/3", "blue")
        before = snapshot(self.lib)
        s = self.read()
        self.assertEqual(len(s.slots), 3)
        self.assertIsNone(s.slots[1].selected)
        self.assertTrue(s.errors)
        self.assertFalse(s.partial)
        self.assertEqual(s.category, CHECK)
        slot = s.slots[1]
        ru = slot.options[1]
        self.store.decide("choice", slot.sid, [ru.uid, ru.digest])
        self.reopen()
        self.assertFalse(self.read().errors)
        self.assertEqual(snapshot(self.lib), before)
        self.assertEqual(snapshot(self.out), {})
        chosen.rename(chosen.with_name("02 [RU]"))
        self.assertEqual(self.read().selected[1].lang, "RU")
        self.add("Sea/02 [RU]", "black")
        self.assertTrue(self.read().slots[1].stale)
        self.store.decide("choice", slot.sid, None)
        self.assertIsNone(self.read().slots[1].selected)

    def test_manual(self):
        self.add("[ABC] Sea Ch. 2")
        self.add("[XYZ] Sea Ch. 3", "pink")
        self.store.decide("alias", "xyz", "ABC")
        s = self.read()
        self.assertEqual(len(s.slots), 2)
        self.store.decide("order", s.sid, [x.sid for x in reversed(s.slots)])
        self.store.decide("hide", s.sid, True)
        self.reopen()
        s = self.read()
        self.assertTrue(s.hidden)
        self.assertEqual(s.selected[0].number, "3")
        uid = s.selected[0].uid
        self.store.decide("split", uid, True)
        self.reopen()
        self.assertEqual(len(group(self.store.items(), self.store.decisions())), 2)
        self.store.decide("split", uid, None)
        self.assertEqual(len(group(self.store.items(), self.store.decisions())), 1)

    def test_pack(self):
        self.add("Sea Ch. 1-63")
        self.assertEqual(self.read().category, SINGLE)
        self.add("Sea Ch. 64", "green")
        self.assertFalse(self.read().errors)
        self.add("Sea Ch. 12", "yellow")
        s = self.read()
        self.assertIn("Пересечение", s.errors[0])
        self.store.decide("choice", s.slots[1].sid, "skip")
        self.assertEqual(self.read().page_count, 2)
        self.add("Sea Ch. 63-65", "blue")
        self.assertIn("Пересечение", self.read().errors[0])

    def test_mixed(self):
        self.add("Sea")
        self.add("Sea/Covers")
        self.add("Sea/01")
        self.assertTrue(all(it.conflicts for it in scan([self.lib]).items))

    def test_duplicate(self):
        self.add("Sea/01", "red", ["1.png","2.png"])
        self.add("Sea/02", "red", ["3.png"])
        self.add("Sea/02", "green", ["4.png"])
        self.assertFalse(self.read().duplicate)
        self.add("Sea/03", "red", ["10.png","11.png"])
        self.assertTrue(self.read().duplicate)

    def test_hardlink(self):
        a = self.add("Sea/01")
        b = self.add("Sea/02")
        try:
            os.link(a / "1.png", b / "2.png")
        except PermissionError:
            self.skipTest("Hard links not permitted in this environment")
        self.assertTrue(any("Повторный файл" in e for e in self.read().errors))

    def test_flat(self):
        for i, name in enumerate(("Sea 01", "Sea 2 RU", "Sea 2 EN", "Sea 03")):
            self.add(name, (i, 0, 0))
        s = self.read()
        self.assertEqual(len(s.slots), 3)
        self.assertEqual(len(s.slots[1].options), 2)

    @unittest.skipUnless(os.name == "nt", "Windows junctions only")
    def test_junction_loop(self):
        import _winapi
        self.add("Sea/01")
        link = self.lib / "Sea" / "Loop"
        try:
            _winapi.CreateJunction(str(self.lib), str(link))
        except PermissionError:
            self.skipTest("Junction creation is not permitted")
        report = scan([self.lib])
        self.assertEqual(len(report.items), 1)
        self.assertEqual(report.skipped, 1)
        with self.assertRaises(ValueError):
            validate_dirs([link])

    def test_number_width(self):
        self.add("Sea/01")
        self.add("Sea/02")
        s = self.read()
        s.selected[0].pages *= 9998
        self.assertEqual(next(page_names(s))[2], "0001.png")
        s.selected[0].pages.append(s.selected[0].pages[0])
        self.assertEqual(next(page_names(s))[2], "00001.png")
