from pathlib import Path
from zipfile import ZipFile, ZIP_STORED

from PIL import Image

from manga_manager_ai.core.builder import (check_output, cleanup_backups, list_backups,
                                           make_plan, publish)
from manga_manager_ai.core.parser import canonical_author_key, page_sort_key, similar_titles
from manga_manager_ai.core.planner import (CATALOG_AUTHOR_FOLDER, CATALOG_BRACKET_FLAT,
                                           catalog_destination, custom_series, group, page_names)
from manga_manager_ai.core.scanner import read_page_bytes, scan
from test_build import Library, snapshot


class Stage1Core(Library):
    def add_zip(self, rel_path, color="blue", files=("01.png", "02.png"), xml=None):
        arc = self.lib / rel_path
        arc.parent.mkdir(parents=True, exist_ok=True)
        with ZipFile(arc, "w", compression=ZIP_STORED) as zf:
            for name in files:
                img_path = self.lib / "_tmp_img.png"
                Image.new("RGB", (24, 32), color).save(img_path)
                zf.write(img_path, arcname=name)
                img_path.unlink()
            if xml is not None:
                zf.writestr("ComicInfo.xml", xml)
        return arc

    def test_smart_page_order_cover_first_credits_last(self):
        names = ["10.jpg", "credits.png", "2.jpg", "cover.jpg", "backcover.jpg", "01.jpg", "front.png"]
        ordered = sorted(names, key=page_sort_key)
        self.assertEqual(ordered[:2], ["cover.jpg", "front.png"])
        self.assertEqual(ordered[2:5], ["01.jpg", "2.jpg", "10.jpg"])
        self.assertEqual(ordered[5:], ["backcover.jpg", "credits.png"])

        folder = self.add("Book/01", "red", ["10.png", "credits.png", "2.png", "cover.png"])
        items = scan([self.lib]).items
        self.assertEqual([p.name for p in items[0].pages], ["cover.png", "2.png", "10.png", "credits.png"])
        self.assertTrue(folder.is_dir())

    def test_deep_nesting_without_3_level_limit(self):
        self.add("18+/Hijiri Tsukasa/My Series/Том 1/Глава 1", "red")
        self.add("18+/Hijiri Tsukasa/My Series/Том 1/Глава 2", "blue")
        report = scan([self.lib])
        self.assertEqual(report.errors, [])
        self.assertEqual(len(report.items), 2)
        self.assertEqual({it.title for it in report.items}, {"My Series"})
        self.assertEqual({it.author for it in report.items}, {"Hijiri Tsukasa"})
        self.assertEqual({it.volume for it in report.items}, {"1"})
        series = group(report.items, {})
        self.assertEqual(len(series), 1)
        self.assertEqual(len(series[0].slots), 2)

    def test_input_archives_and_mixed_build(self):
        self.add("[Mika] Ocean Ch. 1", "red", ["cover.png", "01.png"])
        self.add_zip("[Mika] Ocean Ch. 2.cbz", "green", ["02.png", "cover.png", "credits.png"],
                     xml="<ComicInfo><LanguageISO>RU</LanguageISO></ComicInfo>")
        before = snapshot(self.lib)
        report = scan([self.lib], self.out)
        self.assertEqual(report.errors, [])
        self.assertEqual(len(report.items), 2)
        arc_item = next(it for it in report.items if it.is_archive)
        self.assertEqual(arc_item.lang, "RU")
        self.assertEqual([p.name for p in arc_item.pages], ["cover.png", "02.png", "credits.png"])
        self.assertTrue(read_page_bytes(arc_item.path, arc_item.pages[0].name, is_archive=True))

        series = group(report.items, {})
        self.assertEqual(len(series), 1)
        s = series[0]
        self.assertEqual(s.page_count, 5)
        author_sub, folder_name = catalog_destination(s.title, s.author, CATALOG_AUTHOR_FOLDER)
        self.assertEqual((author_sub, folder_name), ("Mika", "Ocean"))

        plan = make_plan(s, [self.lib], self.out, folder_name, "",
                         author_folder=author_sub, min_digits=3)
        done = publish(self.store, plan)
        dest = self.out / "Mika" / "Ocean"
        self.assertEqual(Path(done["dest"]), dest)
        check_output(done, dest)
        self.assertEqual(sorted(p.name for p in dest.iterdir()),
                         ["001.png", "002.png", "003.png", "004.png", "005.png"])
        self.assertEqual(before, snapshot(self.lib))

    def test_fast_scan_and_lazy_hash_on_build(self):
        self.add("[Artist] Story Ch. 1", "red", ["1.png", "2.png"])
        self.add("[Artist] Story Ch. 2", "blue", ["1.png"])
        report = scan([self.lib], self.out, fast=True)
        self.assertEqual(len(report.items), 2)
        self.assertTrue(all(not it.hashed for it in report.items))
        self.assertTrue(all(not it.warnings for it in report.items))
        s = group(report.items, {})[0]
        plan = make_plan(s, [self.lib], self.out, "Story", "", author_folder="Artist", min_digits=3)
        self.assertTrue(all(it.hashed for it in s.selected))
        done = publish(self.store, plan)
        check_output(done, self.out / "Artist" / "Story")
        self.assertEqual(sorted(p.name for p in (self.out / "Artist" / "Story").iterdir()),
                         ["001.png", "002.png", "003.png"])

    def test_author_unification_and_fuzzy_titles(self):
        self.assertEqual(canonical_author_key("Circle A (Hijiri Tsukasa)"),
                         canonical_author_key("Hijiri Tsukasa"))
        self.assertTrue(similar_titles("My Long Manga Story!", "My Long Manga Story"))
        self.assertTrue(similar_titles("H na Fuushuu ga Aru Inaka de Itoko to Ofuro ni Hairu",
                                       "H na Fuushuu ga Aru Inaka de Itoko"))
        self.assertFalse(similar_titles("Inaka no Shinseki Hanashi", "Inaka no Shinseki Hanashi 2"))

        self.add("[Circle A (Mika)] Summer Night! Ch. 1", "red")
        self.add("[Mika] Summer Night Ch. 2", "blue")
        items = scan([self.lib]).items
        series = group(items, {})
        self.assertEqual(len(series), 1)
        self.assertEqual(series[0].author, "Circle A (Mika)")
        self.assertEqual(len(series[0].slots), 2)

    def test_single_custom_series_and_backup_cleanup(self):
        self.add("OneShot Book", "red", ["1.png", "2.png"])
        items = scan([self.lib], self.out).items
        s = custom_series("OneShot Book", "", items)
        self.assertFalse(s.errors)
        author_sub, folder_name = catalog_destination(s.title, s.author, CATALOG_AUTHOR_FOLDER)
        self.assertEqual((author_sub, folder_name), ("Без автора", "OneShot Book"))
        self.assertEqual(catalog_destination("Book", "Mika", CATALOG_BRACKET_FLAT), ("", "[Mika] Book"))
        self.assertEqual([n for _, _, n in page_names(s, min_digits=3)], ["001.png", "002.png"])

        plan1 = make_plan(s, [self.lib], self.out, folder_name, "",
                          author_folder=author_sub, min_digits=3)
        done1 = publish(self.store, plan1)
        # Update with an extra page to create a .mma-* backup folder inside author folder
        self.add("OneShot Book 2", "green", ["3.png"])
        items2 = scan([self.lib], self.out).items
        s2 = custom_series("OneShot Book", "", items2, sid=s.sid, active=done1)
        plan2 = make_plan(s2, [self.lib], self.out, folder_name, "",
                          author_folder=author_sub, min_digits=3)
        publish(self.store, plan2)
        backups = list_backups(self.out, self.store)
        self.assertEqual(len(backups), 1)
        removed, freed = cleanup_backups(self.out, self.store)
        self.assertEqual(removed, 1)
        self.assertGreater(freed, 0)
        self.assertEqual(list_backups(self.out, self.store), [])

    def test_event_prefix_author_parsing(self):
        from manga_manager_ai.core.parser import parse
        cases = [
            ("(C84) [Takumi na Muchi] Tabegoro Mikan", "Takumi na Muchi"),
            ("(COMITIA108) [AquaDrop (Mikami Mika)] Oyasumi Sex", "AquaDrop (Mikami Mika)"),
            ("(SC51)_[Studio★ParM_(Kotobuki_Utage)]_PM_28", "Studio★ParM (Kotobuki Utage)"),
            ("(同人誌) [桂あいり] カラミざかり", "桂あいり"),
        ]
        for raw, expected_author in cases:
            self.assertEqual(parse(raw).author, expected_author, raw)
