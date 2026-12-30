import os
from pathlib import Path
import sqlite3
import tempfile
import unittest
from zipfile import ZipFile

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
from PIL import Image
from PySide6.QtWidgets import QApplication

from manga_manager_ai.core.scanner import scan
from manga_manager_ai.core.search import (
    SearchFilter,
    collect_facets,
    filter_and_sort,
    item_tags,
    normalize_tags,
    parse_smart_query,
)
from manga_manager_ai.mcp_server import handle_tool_call
from manga_manager_ai.storage import Store
from manga_manager_ai.ui.library_view import LibraryView
from manga_manager_ai.ui.style import STYLE
from test_build import Library


class SmartSearchCoreTest(Library):
    def _add_pages(self, name, color, n):
        return self.add(name, color, files=tuple(f"{i:03d}.png" for i in range(1, n + 1)))

    def test_query_parser_russian_and_english_tokens(self):
        sq = parse_smart_query('фрирен #full_color -#черновик стр:20-80 язык:ru год>=2024 -спойлер "soft rain"')
        self.assertEqual(sq.terms, ["фрирен", "soft rain"])
        self.assertEqual(sq.exclude_terms, ["спойлер"])
        self.assertEqual(sq.include_tags, ["full color"])
        self.assertEqual(sq.exclude_tags, ["черновик"])
        self.assertEqual((sq.min_pages, sq.max_pages), (20, 80))
        self.assertEqual(sq.lang, "RU")
        self.assertEqual(sq.min_year, 2024)

        sq2 = parse_smart_query("от 50 стр до 120 стр автор:Mika формат:архив")
        self.assertEqual((sq2.min_pages, sq2.max_pages), (50, 120))
        self.assertEqual(sq2.author, "Mika")
        self.assertEqual(sq2.fmt, "archive")

        sq3 = parse_smart_query(">100 тег:фэнтези,романтика -тег:ужасы")
        self.assertEqual(sq3.min_pages, 101)
        self.assertEqual(sq3.include_tags, ["фэнтези", "романтика"])
        self.assertEqual(sq3.exclude_tags, ["ужасы"])

    def test_tag_normalization_and_auto_detection(self):
        self.assertEqual(
            normalize_tags("female:elf, full_color; #Romance, ELF"),
            ["elf", "full color", "Romance"],
        )
        folder = self._add_pages("(C104) [Aki Mori] Summer Tale [Full Color] [Digital]", "red", 4)
        # Also verify ComicInfo.xml Tags & Genre extraction
        (folder / "ComicInfo.xml").write_text(
            "<ComicInfo><Tags>slice of life, summer</Tags><Genre>Romance</Genre></ComicInfo>",
            encoding="utf-8",
        )
        items = scan([self.lib]).items
        tags = item_tags(items[0], {"tags": "favorite, summer"})
        for expected in ("favorite", "summer", "slice of life", "Romance", "full color", "digital", "C104"):
            self.assertIn(expected, tags)

    def test_multi_criteria_filtering_and_sorting(self):
        self._add_pages("[Mika] Short Story [RU]", "red", 10)
        self._add_pages("[Mika] Long Epic [Full Color] [EN]", "blue", 45)
        # Create a CBZ archive with 25 pages
        cbz = self.lib / "[Hana] Archive Bonus [JP].cbz"
        with ZipFile(cbz, "w") as zf:
            for i in range(1, 26):
                img_path = self.lib / f"_tmp_{i}.png"
                Image.new("RGB", (20, 20), "green").save(img_path)
                zf.write(img_path, f"{i:03d}.png")
                img_path.unlink()

        items = scan([self.lib]).items
        by_title = {it.title: it for it in items}
        meta_map = {
            by_title["Short Story"].uid: {"tags": "romance, school", "release_date": "2023-05-01", "title_jp": "短い物語"},
            by_title["Long Epic"].uid: {"tags": "fantasy, elf", "release_date": "2025-02-14", "note": "любимая"},
            by_title["Archive Bonus"].uid: {"tags": "bonus", "release_date": "2024-08-10"},
        }

        # Filter by pages > 20 and sort by pages descending
        res = filter_and_sort(items, SearchFilter(query="стр>20", sort_by="pages_desc"), meta_map=meta_map)
        self.assertEqual([it.title for it in res], ["Long Epic", "Archive Bonus"])

        # Filter by Japanese title + tag + page count
        res_jp = filter_and_sort(items, SearchFilter(query="短い物語 #school стр<=15"), meta_map=meta_map)
        self.assertEqual([it.title for it in res_jp], ["Short Story"])

        # Filter by format=archive
        res_arc = filter_and_sort(items, SearchFilter(fmt="archive"), meta_map=meta_map)
        self.assertEqual([it.title for it in res_arc], ["Archive Bonus"])

        # Filter by exclusion (quoted multi-word tag + plain excluded word)
        res_ex = filter_and_sort(items, SearchFilter(query='-#"full color" -bonus'), meta_map=meta_map)
        self.assertEqual([it.title for it in res_ex], ["Short Story"])
        res_ex2 = filter_and_sort(items, SearchFilter(query="-#full_color -bonus"), meta_map=meta_map)
        self.assertEqual([it.title for it in res_ex2], ["Short Story"])

        # Sort by release date newest first
        res_date = filter_and_sort(items, SearchFilter(sort_by="date_desc"), meta_map=meta_map)
        self.assertEqual([it.title for it in res_date], ["Long Epic", "Archive Bonus", "Short Story"])

        # Facets check
        facets = collect_facets(items, meta_map)
        self.assertIn("RU", facets["languages"])
        self.assertIn("EN", facets["languages"])
        self.assertEqual(facets["max_pages"], 45)

    def test_work_meta_tags_migration_and_mcp_filter(self):
        # Simulate an older SQLite DB whose work_meta lacked the 'tags' column
        with tempfile.TemporaryDirectory() as tmp:
            db_path = Path(tmp) / "legacy.db"
            st = Store(db_path)
            st.db.execute("DROP TABLE work_meta")
            st.db.execute("""
                CREATE TABLE work_meta(
                    uid TEXT PRIMARY KEY, title_jp TEXT DEFAULT '', series TEXT DEFAULT '',
                    release_date TEXT DEFAULT '', rj_code TEXT DEFAULT '',
                    source_url TEXT DEFAULT '', note TEXT DEFAULT '',
                    updated TEXT DEFAULT CURRENT_TIMESTAMP
                )
            """)
            st.db.commit()
            st.close()

            # Reopen -> auto-migrates seamlessly
            st2 = Store(db_path)
            try:
                self._add_pages("[Mika] Tagged Work", "purple", 35)
                self._add_pages("[Mika] Tiny Sketch", "gray", 8)
                res = scan([self.lib])
                st2.save_scan(res)
                big = next(it for it in res.items if it.title == "Tagged Work")
                st2.save_work_meta(big.uid, tags=["fantasy", "full color"])
                self.assertEqual(st2.get_work_meta(big.uid)["tags"], "fantasy, full color")
            finally:
                st2.close()

            # MCP list_works supports tag + min_pages filtering
            mcp_res = handle_tool_call(db_path, "list_works", {"tag": "fantasy", "min_pages": 20})
            self.assertEqual(mcp_res["count"], 1)
            self.assertEqual(mcp_res["works"][0]["title"], "Tagged Work")
            self.assertIn("fantasy", mcp_res["works"][0]["tags"])

    def test_library_view_smart_search_ui(self):
        app = QApplication.instance() or QApplication([])
        app.setStyle("Fusion")
        app.setStyleSheet(STYLE)

        self._add_pages("[Aki Mori] After Rain 1 [RU]", "red", 18)
        self._add_pages("[Aki Mori] After Rain 2 [Full Color] [RU]", "blue", 64)
        self._add_pages("[Ren Sato] Night Train [EN]", "green", 120)
        items = scan([self.lib]).items
        meta = {
            items[0].uid: {"tags": "романтика, драма", "release_date": "2024-03-01"},
            items[1].uid: {"tags": "романтика, фэнтези", "release_date": "2025-01-10"},
            items[2].uid: {"tags": "мистика", "release_date": "2025-06-20"},
        }

        view = LibraryView()
        view.resize(1220, 760)
        view.set_data(items, ready_uids=set(), work_meta=meta)
        view.show()
        app.processEvents()
        self.assertEqual(view.grid.count(), 3)

        if os.environ.get("MMA_SHOTS"):
            out = Path("build/ui_preview")
            out.mkdir(parents=True, exist_ok=True)
            view.grab().save(str(out / "11_smart_search_closed.png"))

        # Open filter panel, apply pages >= 50 and check result
        view._toggle_filter_panel()
        app.processEvents()
        if os.environ.get("MMA_SHOTS"):
            view.grab().save(str(Path("build/ui_preview/12_smart_search_open.png")))
            view.resize(940, 640)
            app.processEvents()
            view.grab().save(str(Path("build/ui_preview/13_smart_search_compact.png")))
            view.resize(1220, 760)

        view.min_pages_spin.setValue(50)
        app.processEvents()
        self.assertEqual(view.grid.count(), 2)
        self.assertIn("1", view.filter_toggle_btn.text())

        # Combine with inline tag query
        view.search.setText("#фэнтези")
        app.processEvents()
        self.assertEqual(view.grid.count(), 1)

        # Reset clears everything cleanly
        view.reset_filters()
        app.processEvents()
        self.assertEqual(view.grid.count(), 3)
        self.assertEqual(view.filter_toggle_btn.text(), "Фильтры")
        view.close()
