import json
import os
from pathlib import Path
import tempfile
import time
import unittest
from unittest.mock import patch

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
from PIL import Image
from PySide6.QtCore import Qt, QTimer
from PySide6.QtGui import QFontDatabase
from PySide6.QtWidgets import QApplication, QPushButton

from manga_manager_ai.core import ai_cluster, authors, online
from manga_manager_ai.core.parser import canonical_author_key, clean_author_name, parse
from manga_manager_ai.core.scanner import scan
from manga_manager_ai.ui.ai_identify_dialog import AIIdentifyDialog
from manga_manager_ai.ui.author_dialogs import (DuplicateAuthorsDialog, MergeAuthorsDialog,
                                                PickMergeTargetDialog, UnmergeAuthorDialog)
from manga_manager_ai.ui.style import STYLE
from manga_manager_ai.ui.window import Window
from test_build import Library


class ParserAndAuthorCoreTest(Library):
    def test_unclosed_leading_bracket_parsing_and_generic_root_guard(self):
        # Exact real-world case from screenshot 3
        p = parse("[TWILIGHT DUSK (Aya) Kakeochi Shoujo Netorare ~Soushuu Kanketsuhen~")
        self.assertEqual(p.author, "TWILIGHT DUSK (Aya)")
        self.assertEqual(p.circle, "TWILIGHT DUSK")
        self.assertEqual(p.artist, "Aya")
        self.assertEqual(p.title, "Kakeochi Shoujo Netorare ~Soushuu Kanketsuhen~")

        # Unclosed leading bracket followed later by a closed [English] tag
        p2 = parse("[TWILIGHT DUSK (Aya) Kakeochi Shoujo Netorare [English]")
        self.assertEqual(p2.author, "TWILIGHT DUSK (Aya)")
        self.assertEqual(p2.title, "Kakeochi Shoujo Netorare")
        self.assertEqual(p2.lang, "EN")

        # Event tag + unclosed author bracket
        p3 = parse("(C99) [TWILIGHT DUSK (Aya) Event Story")
        self.assertEqual(p3.author, "TWILIGHT DUSK (Aya)")
        self.assertEqual(p3.title, "Event Story")

        # Unclosed leading bracket WITHOUT parens must NOT wipe title!
        p4 = parse("[MysteryAuthor Forgotten Bracket Story")
        self.assertEqual(p4.title, "MysteryAuthor Forgotten Bracket Story")
        self.assertEqual(p4.author, "")

        # Trailing truncated bracket STILL gets stripped cleanly
        p5 = parse("[Artist] Sea Ch. 2 [English] [")
        self.assertEqual((p5.author, p5.title, p5.number, p5.lang), ("Artist", "Sea", "2", "EN"))

        # Scan inside a generic root named "МАНГА": must never turn title into "МАНГА"
        manga_root = self.tmp_root / "МАНГА" if hasattr(self, "tmp_root") else self.lib.parent / "МАНГА"
        f1 = manga_root / "[TWILIGHT DUSK (Aya) Kakeochi Shoujo Netorare ~Soushuu Kanketsuhen~"
        f2 = manga_root / "[KnownSingle] First Work"
        f3 = manga_root / "[KnownSingle Second Work"
        f4 = manga_root / "[TotallyUnknownName Broken Title"
        for f in (f1, f2, f3, f4):
            f.mkdir(parents=True, exist_ok=True)
            Image.new("RGB", (20, 20), "red").save(f / "01.png")

        items = scan([manga_root]).items
        by_folder = {Path(it.path).name: it for it in items}
        self.assertEqual(by_folder[f1.name].author, "TWILIGHT DUSK (Aya)")
        self.assertEqual(by_folder[f1.name].title, "Kakeochi Shoujo Netorare ~Soushuu Kanketsuhen~")
        # Known library author inferred even without parens when leading '[' was unclosed
        self.assertEqual(by_folder[f3.name].author, "KnownSingle")
        self.assertEqual(by_folder[f3.name].title, "Second Work")
        # Unknown unclosed bracket retains title instead of falling back to "МАНГА"
        self.assertNotEqual(by_folder[f4.name].title, "МАНГА")
        self.assertIn("Broken Title", by_folder[f4.name].title)

    def test_comicinfo_author_deduplication_and_generic_series_guard(self):
        # Folder 1: standard bracket format
        self.add("[Lithium no Kojin Circle (Lithium)] Tanaka-kun ga Bangaihen 5", "red")
        # Folder 2: ComicInfo.xml with "artist, circle" and generic <Series>original</Series>
        d2 = self.add("[Lithium no Kojin Circle (Lithium)] Boku no Kanojo", "blue")
        (d2 / "ComicInfo.xml").write_text(
            "<ComicInfo><Series>original</Series><Writer>lithium, lithium no kojin circle</Writer></ComicInfo>",
            encoding="utf-8",
        )
        # Folder 3: Pipe alias + comma circle format
        d3 = self.add("[Marked-two (Suga Hideo)] Story A", "green")
        d4 = self.add("Story B", "yellow")
        (d4 / "ComicInfo.xml").write_text(
            "<ComicInfo><Writer>suga hideo | maa-kun, marked-two</Writer></ComicInfo>",
            encoding="utf-8",
        )
        # Folder 4: Redundant repeated comma name
        d5 = self.add("Story C", "purple")
        (d5 / "ComicInfo.xml").write_text("<ComicInfo><Writer>armjaw, armjaw</Writer></ComicInfo>", encoding="utf-8")
        # Different artists sharing a circle name must NOT auto-merge blindly
        self.add("[Line Out (Nagumo Naruse)] Work X", "red")
        d6 = self.add("Work Y", "blue")
        (d6 / "ComicInfo.xml").write_text("<ComicInfo><Writer>ebisujima misato, line out</Writer></ComicInfo>", encoding="utf-8")

        items = scan([self.lib]).items
        by_folder = {Path(it.path).name: it for it in items}
        # Generic <Series>original</Series> did NOT overwrite the real title!
        self.assertEqual(by_folder[d2.name].title, "Boku no Kanojo")
        # Redundant "armjaw, armjaw" cleaned to "armjaw"
        self.assertEqual(by_folder[d5.name].author, "armjaw")
        self.assertEqual(clean_author_name("armjaw, armjaw"), "armjaw")

        disp = authors.build_author_display_map(items)
        # Lithium pair unified under clean bracket format
        self.assertEqual(canonical_author_key("Lithium no Kojin Circle (Lithium)"),
                         canonical_author_key("lithium, lithium no kojin circle"))
        self.assertEqual(disp[canonical_author_key("lithium, lithium no kojin circle")],
                         "Lithium no Kojin Circle (Lithium)")
        # Suga Hideo pair unified under clean bracket format
        self.assertEqual(canonical_author_key("Marked-two (Suga Hideo)"),
                         canonical_author_key("suga hideo | maa-kun, marked-two"))
        self.assertEqual(disp[canonical_author_key("suga hideo | maa-kun, marked-two")],
                         "Marked-two (Suga Hideo)")
        # Different artists in Line Out remain distinct
        self.assertNotEqual(canonical_author_key("Line Out (Nagumo Naruse)"),
                            canonical_author_key("ebisujima misato, line out"))

    def test_duplicate_detector_and_chained_merge_unmerge(self):
        self.add("[ANIM] Story 1", "red")
        self.add("[ANIM×ノーリミット] Story 2", "blue")
        self.add("[Haruharudo] Story 3", "green")
        self.add("[Haurharudo] Story 4", "yellow")
        self.add("[WalterWolf] Story 5", "purple")
        d_ww = self.add("Story 6", "orange")
        (d_ww / "ComicInfo.xml").write_text("<ComicInfo><Writer>walter wolf | the orz</Writer></ComicInfo>", encoding="utf-8")
        self.add("[squeezecandyheaven (Ichihaya)] Story 7", "pink")
        self.add("[squeezecandyheaven (いちはや)] Story 8", "cyan")
        self.add("Edited Online Work", "gray")

        items = scan([self.lib]).items
        # Simulate an item whose author came from an 'edit' decision (online lookup)
        edited = next(it for it in items if it.title == "Edited Online Work")
        self.store.decide("edit", edited.uid, {
            "digest": edited.digest,
            "fields": dict(title=edited.title, author="ANIM×ノーリミット", number="", volume="", lang="", translator="", marker=""),
        }, edited.path)

        eff = authors.apply_effective_items(items, self.store.decisions())
        pairs = authors.find_duplicate_author_candidates(eff)
        pair_names = {frozenset((p.name_a, p.name_b)) for p in pairs}
        self.assertIn(frozenset(("ANIM", "ANIM×ノーリミット")), pair_names)
        self.assertIn(frozenset(("Haruharudo", "Haurharudo")), pair_names)
        self.assertIn(frozenset(("WalterWolf", "walter wolf | the orz")), pair_names)
        self.assertIn(frozenset(("squeezecandyheaven (Ichihaya)", "squeezecandyheaven (いちはや)")), pair_names)

        # Merge ANIM×ノーリミット into ANIM (must cover BOTH raw item AND edited item!)
        authors.merge_authors_in_store(
            self.store, items, self.store.decisions(),
            [canonical_author_key("ANIM"), canonical_author_key("ANIM×ノーリミット")],
            "ANIM",
        )
        eff2 = authors.apply_effective_items(items, self.store.decisions())
        anim_items = [it for it in eff2 if canonical_author_key(it.author) == canonical_author_key("ANIM")]
        self.assertEqual(len(anim_items), 3)

        # Chained rename/merge: ANIM -> ANIM Studio (all 3 items must follow!)
        authors.merge_authors_in_store(
            self.store, items, self.store.decisions(),
            [canonical_author_key("ANIM")],
            "ANIM Studio",
        )
        eff3 = authors.apply_effective_items(items, self.store.decisions())
        studio_items = [it for it in eff3 if it.author == "ANIM Studio"]
        self.assertEqual(len(studio_items), 3)

        # Unmerge restores original authors cleanly
        als = authors.aliases_for_author(canonical_author_key("ANIM Studio"), "ANIM Studio", self.store)
        self.assertTrue(als)
        authors.unmerge_author_aliases(self.store, [a["subject"] for a in als])
        eff4 = authors.apply_effective_items(items, self.store.decisions())
        self.assertEqual(sum(1 for it in eff4 if it.author == "ANIM"), 1)
        self.assertEqual(sum(1 for it in eff4 if it.author == "ANIM×ノーリミット"), 2)

    def test_online_identify_snaps_to_existing_author_and_flags_conflict(self):
        self.add("[Lithium no Kojin Circle (Lithium)] Existing Chapter", "red")
        self.add("_The day Tanaka-kun _ Side Story CH 1-4 [English MTL]", "blue")
        self.add("[Wrong Magazine] Real Manga", "green")
        items = scan([self.lib]).items
        existing_map = authors.build_author_display_map(items)

        unassigned = next(it for it in items if not it.author)
        wrong_auth = next(it for it in items if it.author == "Wrong Magazine")
        self.assertIn("Tanaka-kun", online._clean_lookup_query(unassigned))

        def fake_identify(it, **_kwargs):
            if it.uid == unassigned.uid:
                return online.OnlineHit(source="E-Hentai", title="Tanaka-kun", author="Lithium", tags=["school"])
            return online.OnlineHit(source="E-Hentai", title="Real Manga", author="ANIM", tags=["full color"])

        with patch.object(online, "auto_identify_item", side_effect=fake_identify):
            res = online.batch_identify_items(
                [unassigned, wrong_auth], self.store, delay=0, existing_author_map=existing_map,
            )
        self.assertEqual(res["found"], 2)
        # Unassigned snapped to existing library author format!
        self.assertEqual(
            self.store.decisions()[("edit", unassigned.uid)]["fields"]["author"],
            "Lithium no Kojin Circle (Lithium)",
        )
        # Existing author NOT silently overwritten, returned as suggestion for confirmation!
        self.assertNotIn(("edit", wrong_auth.uid), self.store.decisions())
        self.assertEqual(len(res["author_suggestions"]), 1)
        self.assertEqual(res["author_suggestions"][0]["found_author"], "ANIM")

    def test_suggest_authors_from_library_matches_exact_and_series_without_false_positives(self):
        # Existing catalog works
        self.add("[Ryoh-zoh] Konoka Press Ch 02 [English]", "red")
        self.add("[Ryoh-zoh] Konoka Press Ch 3 (COMIC Ananga Ranga Vol 119) [English]", "blue")
        self.add("[Lithium no Kojin Circle (Lithium)] Tanaka-kun ga Bangaihen 5", "green")
        self.add("[Lithium no Kojin Circle (Lithium)] Tanaka-kun ga Boku-tachi no Mae de The day that Tanaka had", "yellow")
        # Author named Tanaka Aji must NOT hijack Tanaka-kun title!
        self.add("[Tanaka Aji] Exposing my Family", "purple")
        # Unassigned items
        self.add("Konoka Press", "red")
        self.add("_The day Tanaka-kun _ Side Story CH 1-4 [English MTL]", "blue")
        self.add("Completely Unrelated Brand New Story", "gray")

        items = scan([self.lib]).items
        suggs = authors.suggest_authors_from_library(items)
        by_folder = {Path(s.item.path).name: s for s in suggs}

        self.assertIn("Konoka Press", by_folder)
        self.assertEqual(by_folder["Konoka Press"].author_name, "Ryoh-zoh")
        self.assertEqual(by_folder["Konoka Press"].confidence, "exact")
        self.assertEqual(by_folder["Konoka Press"].matched_count, 2)

        self.assertIn("_The day Tanaka-kun _ Side Story CH 1-4 [English MTL]", by_folder)
        self.assertEqual(
            by_folder["_The day Tanaka-kun _ Side Story CH 1-4 [English MTL]"].author_name,
            "Lithium no Kojin Circle (Lithium)",
        )
        self.assertEqual(by_folder["_The day Tanaka-kun _ Side Story CH 1-4 [English MTL]"].confidence, "probable")
        # Unrelated work must NOT get a false suggestion
        self.assertNotIn("Completely Unrelated Brand New Story", by_folder)


class AuthorMergeAndAIIdentifyUITest(unittest.TestCase):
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

    def test_window_author_merge_drag_multiselect_dupes_and_ai_identify(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            lib = root / "МАНГА"
            for folder in (
                "[ANIM] First Work",
                "[ANIM×ノーリミット] Collab Work",
                "[Haruharudo] Good Spelling",
                "[Haurharudo] Typo Spelling",
                "[TWILIGHT DUSK (Aya) Kakeochi Shoujo Netorare ~Soushuu Kanketsuhen~",
                "Konoka Press",
            ):
                p = lib / folder
                p.mkdir(parents=True, exist_ok=True)
                Image.new("RGB", (24, 32), "blue").save(p / "01.png")

            w = Window(root / "profile")
            w.show()
            w.config["sources"] = [str(lib)]
            w.store.set("config", w.config)
            w.start_scan()
            self.wait(w)

            # Verify TWILIGHT DUSK was parsed automatically (only Konoka Press stays without author!)
            eff = w._effective_items()
            unassigned = [it for it in eff if not it.author]
            self.assertEqual([it.title for it in unassigned], ["Konoka Press"])
            self.assertTrue(any(it.author == "TWILIGHT DUSK (Aya)" for it in eff))

            # Duplicate badge in sidebar detects ANIM/ANIM× and Haruharudo/Haurharudo
            self.assertGreaterEqual(len(w.library_view.duplicate_pairs), 2)
            self.assertIn("Дубли ·", w.library_view.dupes_btn.text())

            # Multi-select 2 authors -> shows both works in grid + shows merge_sel_btn
            anim_rows = [
                i for i in range(w.library_view.authors.count())
                if w.library_view.authors.item(i).data(Qt.UserRole) in (
                    canonical_author_key("ANIM"), canonical_author_key("ANIM×ノーリミット")
                )
            ]
            self.assertEqual(len(anim_rows), 2)
            w.library_view.authors.clearSelection()
            for r in anim_rows:
                w.library_view.authors.item(r).setSelected(True)
            self.app.processEvents()
            self.assertTrue(w.library_view.merge_sel_btn.isVisible())
            self.assertEqual(w.library_view.grid.count(), 2)

            # Trigger drag-drop merge signal and accept MergeAuthorsDialog
            def click_merge():
                box = self.app.activeModalWidget()
                self.assertIsInstance(box, MergeAuthorsDialog)
                next(b for b in box.findChildren(QPushButton) if b.text() == "Объединить").click()

            QTimer.singleShot(40, click_merge)
            w.library_view.authors.merge_dropped.emit(
                [canonical_author_key("ANIM×ノーリミット")],
                canonical_author_key("ANIM"),
            )
            self.app.processEvents()
            self.assertEqual(
                sum(1 for it in w._effective_items() if it.author == "ANIM"),
                2,
            )

            # Duplicate finder dialog merges Haruharudo <-> Haurharudo in 1 click
            def click_dupes_merge():
                box = self.app.activeModalWidget()
                self.assertIsInstance(box, DuplicateAuthorsDialog)
                next(b for b in box.findChildren(QPushButton) if b.text().startswith("Объединить выбранные")).click()

            QTimer.singleShot(40, click_dupes_merge)
            w._on_find_duplicate_authors()
            self.app.processEvents()
            self.assertEqual(
                len({canonical_author_key(it.author) for it in w._effective_items()
                     if it.title in ("Good Spelling", "Typo Spelling")}),
                1,
            )

            # Unmerge dialog splits ANIM×ノーリミット back out cleanly
            def click_unmerge():
                box = self.app.activeModalWidget()
                self.assertIsInstance(box, UnmergeAuthorDialog)
                next(b for b in box.findChildren(QPushButton) if b.text().startswith("Разъединить")).click()

            QTimer.singleShot(40, click_unmerge)
            w._on_unmerge_author(canonical_author_key("ANIM"), "ANIM")
            self.app.processEvents()
            self.assertEqual(sum(1 for it in w._effective_items() if it.author == "ANIM"), 1)
            self.assertEqual(sum(1 for it in w._effective_items() if it.author == "ANIM×ノーリミット"), 1)

            # AI Identify Dialog (mocked web-capable CLI agent reply) updates Konoka Press
            konoka = next(it for it in w._effective_items() if it.title == "Konoka Press")
            fake_json = json.dumps({
                "items": [{
                    "id": 1,
                    "author": "Konoka Circle (Konoka)",
                    "title_jp": "このかプレス",
                    "release_date": "2024-08-12",
                    "source_url": "https://e-hentai.org/g/123/abc/",
                    "confidence": "high",
                    "reason": "Найдено на E-Hentai",
                }]
            })
            fake_cli = {
                "codex_cli": ai_cluster.AIEndpoint("cli_agent", "codex_cli"),
            }
            from manga_manager_ai.core.agent_cli import CLIAgentInfo
            fake_agents = {
                "codex_cli": CLIAgentInfo("codex_cli", "OpenAI Codex", "C:/fake/codex.exe", available=True, note="ok"),
            }
            with patch("manga_manager_ai.ui.ai_identify_dialog.detect_cli_agents", return_value=fake_agents), \
                 patch("manga_manager_ai.core.ai_cluster.run_cli_agent_prompt", return_value=fake_json):
                dlg = AIIdentifyDialog(w, w.store, [konoka], authors.build_author_display_map(w._effective_items()))
                dlg.show()
                dlg._start_search()
                deadline = time.monotonic() + 10
                while dlg.worker and time.monotonic() < deadline:
                    self.app.processEvents()
                    time.sleep(0.01)
                self.app.processEvents()
                self.assertEqual(len(dlg.results), 1)
                self.assertEqual(dlg.results[0].author, "Konoka Circle (Konoka)")
                dlg._accept_results()
                self.assertEqual(len(dlg.accepted_updates), 1)
                dlg.close()

            # Verify inline "Без автора" library suggestion banner & 1-click attach
            self.add_extra_dir = lib / "[Ryoh-zoh] Konoka Press Ch 02"
            self.add_extra_dir.mkdir(parents=True, exist_ok=True)
            Image.new("RGB", (24, 32), "red").save(self.add_extra_dir / "01.png")
            w.start_scan()
            self.wait(w)
            no_auth_row = next(
                i for i in range(w.library_view.authors.count())
                if w.library_view.authors.item(i).data(Qt.UserRole) == "__none__"
            )
            w.library_view.authors.setCurrentRow(no_auth_row)
            self.app.processEvents()
            self.assertTrue(w.library_view.sugg_wrap.isVisible())
            self.assertEqual(len(w.library_view.library_author_suggestions), 1)
            self.assertEqual(w.library_view.library_author_suggestions[0].author_name, "Ryoh-zoh")
            # Click 1-click attach button on the suggestion banner
            attach_btn = next(
                b for b in w.library_view.sugg_card.findChildren(QPushButton)
                if b.text().startswith("Прикрепить")
            )
            attach_btn.click()
            self.app.processEvents()
            self.assertEqual(sum(1 for it in w._effective_items() if not it.author), 0)
            self.assertEqual(sum(1 for it in w._effective_items() if it.author == "Ryoh-zoh"), 2)

            w.close()


if __name__ == "__main__":
    unittest.main()
