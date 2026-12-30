import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
from urllib.error import HTTPError, URLError

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
from PySide6.QtWidgets import QApplication

from manga_manager_ai.core import online
from manga_manager_ai.core.scanner import scan
from manga_manager_ai.ui.online_dialog import OnlineDialog
from manga_manager_ai.ui.style import STYLE
from test_build import Library


class OnlineCoreTest(Library):
    def test_site_directory_and_urls(self):
        sites = online.get_sites({})
        self.assertGreaterEqual(len(sites), 8)
        dlsite = next(s for s in sites if s["id"] == "dlsite")
        eh = next(s for s in sites if s["id"] == "ehentai")
        self.assertIn("H%20na%20Fuushuu", online.build_site_url(dlsite["url"], "H na Fuushuu"))
        self.assertIn("f_search=My+Manga", online.build_site_url(eh["url"], "My Manga"))

    def test_vpn_error_messages(self):
        with patch("manga_manager_ai.core.online.urlopen", side_effect=URLError("timed out")):
            with self.assertRaises(online.OnlineError) as ctx:
                online.search_ehentai("Test Manga")
            self.assertIn("VPN", str(ctx.exception))

        http403 = HTTPError("https://e-hentai.org", 403, "Forbidden", {}, None)
        try:
            with patch("manga_manager_ai.core.online.urlopen", side_effect=http403):
                with self.assertRaises(online.OnlineError) as ctx:
                    online.search_ehentai("Test Manga")
                self.assertIn("VPN", str(ctx.exception))
        finally:
            http403.close()

    def test_ehentai_search_and_author_extraction(self):
        search_html = '<a href="https://e-hentai.org/g/123456/abcdef1234/">Hit</a>'
        api_json = json.dumps({
            "gmetadata": [{
                "gid": 123456,
                "token": "abcdef1234",
                "title": "[Circle X (Artist Y)] Sample Story [English]",
                "title_jpn": "[サークルX (作者Y)] サンプル物語",
                "posted": "1735689600",
                "filecount": "34",
                "tags": ["group:circle x", "artist:artist y", "language:english"],
            }]
        })
        with patch("manga_manager_ai.core.online._http_fetch", side_effect=[search_html, api_json]):
            hits = online.search_ehentai("Sample Story")
        self.assertEqual(len(hits), 1)
        self.assertEqual(hits[0].author, "Circle X (Artist Y)")
        self.assertEqual(hits[0].title_jp, "[サークルX (作者Y)] サンプル物語")
        self.assertEqual(hits[0].pages, 34)
        self.assertEqual(hits[0].date, "2025-01-01")

    def test_dlsite_work_and_series_chronology(self):
        work1 = json.dumps([{
            "work_name": "First Chapter JP",
            "maker_name": "TestCircle",
            "creaters": {"illust": [{"name": "TestArtist"}]},
            "series_id": "SRI0000123",
            "series_name": "Great Series",
            "regist_date": "2024-03-10 00:00:00",
            "page_count": 28,
        }])
        work2 = json.dumps([{
            "work_name": "Second Chapter JP",
            "maker_name": "TestCircle",
            "creaters": {"illust": [{"name": "TestArtist"}]},
            "series_id": "SRI0000123",
            "series_name": "Great Series",
            "regist_date": "2025-01-15 00:00:00",
            "page_count": 40,
        }])
        series_html = "<div>RJ01000002</div><div>RJ01000001</div>"
        with patch("manga_manager_ai.core.online._http_fetch", side_effect=[series_html, work2, work1]):
            res = online.fetch_dlsite_series("https://www.dlsite.com/maniax/works/series/=/series_id/SRI0000123")
        self.assertEqual(res.title, "Great Series")
        self.assertEqual(res.author, "TestCircle (TestArtist)")
        self.assertEqual(res.titles, ["First Chapter JP", "Second Chapter JP"])
        self.assertEqual(res.dates, ["2024-03-10", "2025-01-15"])

    def test_mangaupdates_search_and_details(self):
        search_json = json.dumps({
            "results": [{"record": {"series_id": 42, "title": "Night Story", "year": "2024"}}]
        })
        detail_json = json.dumps({
            "title": "Night Story",
            "authors": [{"name": "Mika"}],
            "associated": [{"title": "夜の物語"}],
            "related_series": [{"relation_type": "Sequel", "related_series_name": "Night Story 2"}],
            "year": "2024",
            "url": "https://www.mangaupdates.com/series/42",
        })
        with patch("manga_manager_ai.core.online._http_fetch", side_effect=[search_json, detail_json]):
            hits = online.search_mangaupdates("Night Story")
            self.assertEqual(len(hits), 1)
            detail = online.fetch_mangaupdates_series(42)
        self.assertEqual(detail.author, "Mika")
        self.assertEqual(detail.title_jp, "夜の物語")
        self.assertIn("Sequel: Night Story 2", detail.extra)

    def test_flexible_toc_and_local_matching(self):
        raw = """
        0. Prologue
        1. First Encounter!
        1.5 Extra Interlude
        Second Morning
        """
        titles = online.parse_flexible_toc(raw)
        self.assertEqual(titles, ["Prologue", "First Encounter!", "Extra Interlude", "Second Morning"])

        self.add("[Mika] First Encounter", "red")
        self.add("Second Morning", "blue")
        items = scan([self.lib]).items
        rows = online.match_toc_to_items(titles, items, author_hint="Mika")
        self.assertEqual([len(r) for r in rows], [0, 1, 0, 1])

    def test_online_dialog_renders_and_applies_local_order(self):
        app = QApplication.instance() or QApplication([])
        app.setStyle("Fusion")
        app.setStyleSheet(STYLE)
        self.add("[Mika] Part One", "red")
        self.add("[Mika] Part Two", "blue")
        items = scan([self.lib]).items

        dlg = OnlineDialog(None, {}, items, seed_item=items[0], initial_tab=1)
        dlg.show()
        app.processEvents()
        if os.environ.get("MMA_SHOTS"):
            out = Path("build/ui_preview")
            out.mkdir(parents=True, exist_ok=True)
            dlg.grab().save(str(out / "08_online_sites.png"))
        dlg.tabs.setCurrentIndex(2)
        dlg.series_title_edit.setText("Mika Story")
        dlg.series_author_edit.setText("Mika")
        dlg.toc_edit.setPlainText("Part Two\nPart One")
        dlg._apply_local_match()
        self.assertIsNotNone(dlg.outcome)
        self.assertEqual(dlg.outcome["action"], "load_builder")
        self.assertEqual([it.title for it in dlg.outcome["items"]], ["Part Two", "Part One"])
        dlg.close()

    def test_batch_identify_saves_author_and_meta(self):
        self.add("Unknown Title One", "red")
        self.add("1", "blue")   # bare number should be skipped safely
        items = scan([self.lib]).items
        fake_hit = online.OnlineHit(
            source="E-Hentai",
            title="Unknown Title One",
            title_jp="未知のタイトル",
            author="Found Circle (Found Artist)",
            date="2025-11-01",
            url="https://e-hentai.org/g/1/abc/",
        )
        with patch.object(online, "search_ehentai", return_value=[fake_hit]), \
             patch.object(online, "search_by_cover_hash", return_value=[]):
            res = online.batch_identify_items(items, self.store, delay=0)
        self.assertEqual(res["found"], 1)
        self.assertEqual(res["skipped"], 1)
        first = next(it for it in items if it.title == "Unknown Title One")
        self.assertEqual(self.store.get_work_meta(first.uid)["title_jp"], "未知のタイトル")
        self.assertEqual(self.store.decisions()[("edit", first.uid)]["fields"]["author"],
                         "Found Circle (Found Artist)")

    def test_chaika_bookwalker_mangadex_anilist_and_cover_hash(self):
        # 1. MangaDex
        md_json = json.dumps({
            "data": [{
                "id": "abc-123",
                "attributes": {
                    "title": {"en": "Sample Web Manga"},
                    "altTitles": [{"ja": "サンプル漫画"}],
                    "year": 2025,
                },
                "relationships": [{"type": "author", "attributes": {"name": "Mika Author"}}],
            }]
        })
        with patch("manga_manager_ai.core.online._http_fetch", return_value=md_json):
            hits = online.search_mangadex("Sample Web Manga")
        self.assertEqual(len(hits), 1)
        self.assertEqual((hits[0].author, hits[0].title_jp, hits[0].source),
                         ("Mika Author", "サンプル漫画", "MangaDex"))

        # 2. AniList (with prequel/sequel relation + genres + non-spoiler high-rank tags)
        al_json = json.dumps({
            "data": {"Page": {"media": [{
                "id": 99,
                "siteUrl": "https://anilist.co/manga/99",
                "genres": ["Adventure", "Fantasy"],
                "tags": [
                    {"name": "Elf", "rank": 92, "isMediaSpoiler": False},
                    {"name": "Secret Ending", "rank": 88, "isMediaSpoiler": True},
                    {"name": "Minor Tag", "rank": 35, "isMediaSpoiler": False},
                ],
                "title": {"romaji": "Sousou no Frieren", "english": "Frieren", "native": "葬送のフリーレン"},
                "startDate": {"year": 2020, "month": 4, "day": 28},
                "staff": {"edges": [{"role": "Story", "node": {"name": {"full": "Kanehito Yamada"}}}]},
                "relations": {"edges": [{"relationType": "SIDE_STORY", "node": {"type": "MANGA", "title": {"romaji": "Frieren Anthology"}}}]},
            }]}}
        })
        with patch("manga_manager_ai.core.online._http_fetch", return_value=al_json):
            hits = online.search_anilist("Frieren")
        self.assertEqual(len(hits), 1)
        self.assertEqual(hits[0].author, "Kanehito Yamada")
        self.assertIn("SIDE_STORY: Frieren Anthology", hits[0].extra)
        self.assertIn("Elf", hits[0].tags)
        self.assertIn("Fantasy", hits[0].tags)
        self.assertNotIn("Secret Ending", hits[0].tags)
        self.assertNotIn("Minor Tag", hits[0].tags)

        # 3. Chaika Archive (expunged / FAKKU / E-Hentai JSON archive)
        ch_json = json.dumps({
            "count": 1,
            "galleries": [{
                "id": 73094,
                "title": "[Circle Name (Artist Name)] Sample Archive",
                "title_jpn": "[サークル] サンプル作品",
                "posted": 1735689600,
                "filecount": 32,
                "tags": ["group:circle_name", "artist:artist_name"],
                "url": "https://panda.chaika.moe/gallery/73094/",
            }],
        })
        with patch("manga_manager_ai.core.online._http_fetch", return_value=ch_json):
            hits = online.search_chaika("Sample Archive")
        self.assertEqual(len(hits), 1)
        self.assertEqual((hits[0].author, hits[0].date, hits[0].pages),
                         ("Circle Name (Artist Name)", "2025-01-01", 32))

        # 4. BookWalker JP
        bw_html = (
            '<h3 class="t-o-heading-book-title --heading3">'
            '<a href="https://bookwalker.jp/de1234/">葬送のフリーレン</a></h3>'
            '<p class="t-c-tile-card__info --author">著：山田鐘人 他</p>'
            '<p class="t-c-tile-card__info --label">少年サンデーコミックス</p>'
        )
        with patch("manga_manager_ai.core.online._http_fetch", return_value=bw_html):
            hits = online.search_bookwalker_jp("葬送のフリーレン")
        self.assertEqual(len(hits), 1)
        self.assertEqual((hits[0].author, hits[0].series), ("山田鐘人", "少年サンデーコミックス"))

        # 5. Cover SHA-1 hash lookup (never uploads image)
        self.add("1", "purple")
        it = scan([self.lib]).items[0]
        eh_html = '<a href="https://e-hentai.org/g/777/deadbeef00/">Cover Match</a>'
        eh_api = json.dumps({
            "gmetadata": [{
                "gid": 777, "token": "deadbeef00", "title": "Matched By Cover",
                "title_jpn": "表紙一致", "posted": "1735689600", "filecount": "26",
                "tags": ["artist:cover artist"],
            }]
        })
        with patch("manga_manager_ai.core.online._http_fetch", side_effect=[eh_html, eh_api]) as fetch_mock:
            hits = online.search_by_cover_hash(it)
        self.assertEqual(len(hits), 1)
        self.assertEqual(hits[0].author, "Cover Artist")
        self.assertIn("f_shash=", fetch_mock.call_args_list[0].args[0])

    def test_exhentai_cookies_mu_categories_and_batch_fetch_tags(self):
        # 1. ExHentai cookies: sends Cookie header, extracts tags, rejects non-HTML sad-panda response
        cookies = {"ipb_member_id": "12345", "ipb_pass_hash": "abcde", "igneous": "99999"}
        self.assertTrue(online.has_exhentai_cookies(cookies))
        ex_html = '<!DOCTYPE html><html><a href="https://exhentai.org/g/888/1122334455/">Ex Hit</a></html>'
        ex_api = json.dumps({
            "gmetadata": [{
                "gid": 888, "token": "1122334455",
                "title": "[Circle Z (Author Z)] Hidden Gem",
                "title_jpn": "隠れた名作",
                "posted": "1735689600", "filecount": "44",
                "tags": ["group:circle z", "artist:author z", "parody:original", "female:elf", "other:full color"],
            }]
        })
        with patch("manga_manager_ai.core.online._http_fetch", side_effect=[ex_html, ex_api]) as mf:
            hits = online.search_exhentai("Hidden Gem", cookies)
        self.assertEqual(len(hits), 1)
        self.assertEqual(hits[0].source, "ExHentai")
        self.assertIn("exhentai.org/g/888/", hits[0].url)
        self.assertIn("elf", hits[0].tags)
        self.assertIn("full color", hits[0].tags)
        self.assertIn("ipb_member_id=12345", mf.call_args_list[0].kwargs["headers"]["Cookie"])

        with patch("manga_manager_ai.core.online._http_fetch", return_value="GIF89a...sadpanda"):
            with self.assertRaises(online.OnlineError):
                online.search_exhentai("Hidden Gem", cookies)

        # 2. MangaUpdates categories sorted by votes
        mu_detail = json.dumps({
            "title": "Sample Series",
            "authors": [{"name": "Aki"}],
            "genres": [{"genre": "Fantasy"}],
            "categories": [
                {"category": "Time Travel", "votes": 40},
                {"category": "Magic", "votes": 120},
            ],
            "year": "2024",
            "url": "https://www.mangaupdates.com/series/1",
        })
        with patch("manga_manager_ai.core.online._http_fetch", return_value=mu_detail):
            mu_hit = online.fetch_mangaupdates_series(1)
        self.assertEqual(mu_hit.tags[:3], ["Fantasy", "Magic", "Time Travel"])

        # 3. batch_fetch_tags merges new tags with existing user tags and preserves existing author
        self.add("[Original Author] My Manga", "blue")
        it = scan([self.lib]).items[0]
        self.store.save_work_meta(it.uid, tags="моя метка")
        fake_hit = online.OnlineHit(
            source="ExHentai",
            title="My Manga",
            title_jp="私の漫画",
            author="Different Online Author",
            date="2025-04-01",
            url="https://exhentai.org/g/888/1122334455/",
            tags=["elf", "full color"],
        )
        with patch.object(online, "auto_identify_item", return_value=fake_hit):
            res = online.batch_fetch_tags([it], self.store, delay=0, exhentai_cookies=cookies)
        self.assertEqual(res["found"], 1)
        meta = self.store.get_work_meta(it.uid)
        self.assertEqual(meta["tags"], "моя метка, elf, full color")
        self.assertEqual(meta["title_jp"], "私の漫画")
        # Existing author was NOT overwritten!
        self.assertNotIn(("edit", it.uid), self.store.decisions())

        # 4. Cookie-Editor 1-click import parses JSON, Header String, and Netscape formats
        json_export = json.dumps([
            {"name": "igneous", "value": "ig999", "domain": ".exhentai.org"},
            {"name": "ipb_member_id", "value": "555111", "domain": ".exhentai.org"},
            {"name": "ipb_pass_hash", "value": "hashxyz", "domain": ".exhentai.org"},
            {"name": "sk", "value": "ignored"},
        ])
        self.assertEqual(
            online.parse_exhentai_cookies(json_export),
            {"igneous": "ig999", "ipb_member_id": "555111", "ipb_pass_hash": "hashxyz"},
        )
        header_export = "igneous=ig999; ipb_member_id=555111; ipb_pass_hash=hashxyz; sk=abc"
        self.assertEqual(
            online.parse_exhentai_cookies(header_export),
            {"igneous": "ig999", "ipb_member_id": "555111", "ipb_pass_hash": "hashxyz"},
        )
        netscape_export = (
            "# Netscape HTTP Cookie File\n"
            ".exhentai.org\tTRUE\t/\tTRUE\t1893456000\tigneous\tig999\n"
            ".exhentai.org\tTRUE\t/\tTRUE\t1893456000\tipb_member_id\t555111\n"
            ".exhentai.org\tTRUE\t/\tTRUE\t1893456000\tipb_pass_hash\thashxyz\n"
        )
        self.assertEqual(
            online.parse_exhentai_cookies(netscape_export),
            {"igneous": "ig999", "ipb_member_id": "555111", "ipb_pass_hash": "hashxyz"},
        )
