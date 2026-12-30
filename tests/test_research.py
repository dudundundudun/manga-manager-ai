from contextlib import contextmanager
from dataclasses import replace
import json
from unittest.mock import patch

from manga_manager_ai.core.catalog import Catalog, KOBO
from manga_manager_ai.core import local_ai
from manga_manager_ai.core.research import (available, investigate, compatible, suffix_position,
                                            batches, safe_title)
from manga_manager_ai.core.scanner import scan, Cancelled
from manga_manager_ai.core.planner import group
from test_build import Library


def catalog():
    return Catalog.read("Coast", "A (Mika) | Star", "Publisher", "3. Sky 2\n1. Sky\n2. Rain")


class ResearchTest(Library):
    def test_catalog_order(self):
        c = catalog()
        self.assertEqual(c.titles, ("Sky", "Rain", "Sky 2"))
        for alias in ("Mika", "Star", "A (Mika)"):
            self.assertTrue(c.recognizes(alias))
        self.assertFalse(c.recognizes("Miki"))
        self.assertTrue(KOBO.recognizes("Shin Hijiridou Honpo (Hijiri Tsukasa)"))
        self.assertEqual(len(KOBO.titles), 12)
        self.assertEqual(Catalog.read("Test", "", "", KOBO.numbered()).titles, KOBO.titles)
        for text in ("1. Sky", "1. First\n1. Other", "1. Rain\n3. Sun", "Rain\nSun", "0. Heaven\n1. Moon"):
            with self.assertRaises(ValueError):
                Catalog.read("Test", "", "", text)

    def test_exact_partial_and_stale(self):
        self.add("[A] Sky", "red")
        self.add("[Star] Sky 2", "blue")
        self.add("[Other] Rain", "orange")
        items = scan([self.lib]).items
        with patch.object(local_ai, "session", side_effect=AssertionError):
            r = investigate(items, catalog(), None, self.store)
        self.assertEqual([len(v) for v in r.rows], [1, 0, 1])
        value = r.story([row[0] if row else None for row in r.rows])
        self.store.decide("story", "s", value)
        self.reopen()
        def selected():
            return next(s for s in group(items, self.store.decisions()) if s.sid == "s")
        self.assertEqual([slot.label for slot in selected().slots], ["Том 1", "Том 3"])
        self.assertTrue(selected().partial)
        self.assertIn("2 из 3", selected().coverage)
        items[0].digest = "updated"
        self.assertTrue(selected().errors)
        self.store.decide("story", "s", None)
        self.assertNotIn("s", [s.sid for s in group(items, self.store.decisions())])

    def test_exclusions_and_alternate_author(self):
        for i, title in enumerate(["(COMITIA12) [Else] Sky", "(C11) [Star] Rain", "Sky",
                                   "[A] Sky 2", "Cloud", "Far"]):
            self.add(title, (i, 1, 2))
        items = scan([self.lib]).items
        self.assertEqual(len(list(compatible(items, catalog()))), 5)
        sky = next(it for it in items if it.author == "A")
        hide = next(s for s in group(items, {}) if s.title == "Cloud")
        other = next(it for it in items if it.title == "Far")
        decisions = {("split", sky.uid): True, ("hide", hide.sid): True,
                     ("story", "other"): dict(entries=[[other.uid, other.digest]], title="Old", author="")}
        found = available(items, group(items, decisions), decisions, "new")
        self.assertEqual({c.title for c in compatible(found, catalog())}, {"Rain", "Sky"})
        self.assertEqual(len(available(items, group(items, decisions), decisions, "other")), len(found)+1)

    def test_number_guard(self):
        self.add("[A] Sky Ch. 2")
        self.add("[A] Sky Ch. 1", "pink")
        self.add("[A] Sky Ch. 3", "blue")
        c = Catalog.read("Test", "A", "", "1. Sky\n2. Sky\n3. Blue", "Глава")
        r = investigate(scan([self.lib]).items, c, None, self.store)
        self.assertEqual([[v.item.number for v in row] for row in r.rows], [["1"], ["2"], []])
        self.assertEqual(r.unanswered, 1)

    def test_suffix_requires_evidence(self):
        names = ["空。", "雨", "空。2"]
        self.assertEqual(suffix_position(names, 3, "Sky", ["Sky", "Sky 2"]), 1)
        self.assertEqual(suffix_position(names, 1, "Sky 2", ["Sky", "Sky 2"]), 3)
        self.assertEqual(suffix_position(names, 3, "Sky", ["Sky"]), 3)
        self.assertEqual(suffix_position(names, 2, "Sky", ["Sky", "Sky 2"]), 2)

    @patch.object(local_ai, "fingerprint", return_value="model-1")
    def test_cache_failure_and_anonymous_recheck(self, fp):
        self.add("Ame", "yellow")
        self.add("[A] Sora", "pink")
        self.add("Snow", "purple")
        items = scan([self.lib]).items
        calls = []

        @contextmanager
        def fake(model, check):
            def answer(options, title, verify):
                calls.append((title, verify))
                if verify:
                    return "YES" if title == "Ame" else "NO"
                return next(code for code, name in options.items() if name == ("Sky" if title == "Sora" else "Rain"))
            yield answer

        with patch.object(local_ai, "session", fake):
            r = investigate(items, catalog(), "gguf", self.store)
        self.assertEqual((r.found, r.rejected, len(calls)), (2, 1, 5))
        self.assertEqual(r.rows[1][0].title, "Ame")
        with patch.object(local_ai, "session", side_effect=local_ai.ModelError("offline")):
            r = investigate(items, catalog(), "gguf", self.store)
            self.assertEqual((r.found, r.requests, r.cached), (2, 0, 5))
            fp.return_value = "model-2"
            self.add("[A] Sky", "black")
            r = investigate(scan([self.lib]).items, catalog(), "gguf", self.store)
            self.assertEqual((r.found, r.failure), (1, "offline"))
            self.assertEqual(r.unmatched, 0)

    def test_bad_model_and_cancellation(self):
        self.add("[A] Sora", "pink")
        self.add("[Star] Rain", "blue")
        items = scan([self.lib]).items
        r = investigate(items, catalog(), "nonexistent", self.store)
        self.assertEqual(r.found, 1)
        self.assertTrue(r.failure)
        def halt():
            raise Cancelled()
        with self.assertRaises(Cancelled):
            investigate(items, catalog(), None, self.store, check=halt)
        self.assertFalse(self.store.decisions())

    def test_no_duplicate_editions(self):
        self.add("[A] Sky")
        self.add("[A] Rain")
        r = investigate(scan([self.lib]).items, catalog(), None, self.store)
        with self.assertRaises(ValueError):
            r.story([r.rows[0][0], r.rows[1][0], None])

    def test_structured_reply_and_context(self):
        self.assertFalse(safe_title(r"C:\private\book"))
        self.assertFalse(safe_title("https://example.org/"))
        c = replace(catalog(), titles=tuple("月"*80+str(i) for i in range(77)))
        self.assertEqual(sorted(n for pack in batches(c) for n in pack.values()), list(range(1,78)))
        with patch.object(local_ai, "request") as request:
            for text in ('{}', '{"id":"NO"}', '{"id":"A","path":"B"}', 'not JSON', '[]', '{"id":true}'):
                request.return_value = {"done": True, "message": {"content": text}}
                with self.assertRaises(local_ai.ModelError):
                    local_ai.classify(1000, {"A": "Sky"}, "Sora")
            request.return_value = {"done": True, "message": {"content": '{"id":"A"}'}}
            self.assertEqual(local_ai.classify(1000, {"A": "Sky"}, "Sora"), "A")
            body = request.call_args.args[2]
            self.assertEqual(json.loads(body["messages"][1]["content"]), {"catalog": {"A": "Sky"}, "query": "Sora"})
            self.assertNotIn("tools", body)

    def test_exact_series_and_number(self):
        self.add("[A] Coast Ch 1")
        self.add("[A] Coast Ch 3", "yellow")
        self.add("[A] Coast Ch 8", "blue")
        r = investigate(scan([self.lib]).items, replace(catalog(), unit="Глава"), "bad.gguf", self.store)
        self.assertEqual([len(row) for row in r.rows], [1, 0, 1])
        self.assertEqual(r.unanswered, 1)
        self.assertFalse(r.failure)
        self.assertEqual(r.requests, 0)

    def test_wiki_public_route(self):
        from manga_manager_ai.core.wiki import Lookup
        request = Lookup("Blue & Green", "Private")
        self.assertEqual(request.url, "https://en.wikipedia.org/wiki/List_of_Blue_%26_Green_chapters")
        for name in ("", "https://example.org/1", "A#x", "foo?x", "D:\\private", "../a"):
            with self.assertRaises(ValueError):
                _ = Lookup(name).url

    @patch("manga_manager_ai.core.wiki.http.client.HTTPSConnection")
    def test_wiki_order_and_errors(self, connection):
        from manga_manager_ai.core.wiki import fetch, Lookup
        reply = connection.return_value.getresponse.return_value
        reply.status = 200
        reply.headers.get_content_type.return_value = "text/html"
        first = '<ol start="1"><li>"Star"<i lang="ja-Latn">Hoshi</i></li><li>"Moon"</li></ol>'
        last = '<ol start="3"><li>"Sun &amp; Sea"</li></ol>'
        def send(part):
            text = ('<ol start="1"><li>"Outside"</li></ol><table class="wikitable">'+part+
                    '</table><ol class="references"><li>Notes</li></ol>')
            reply.read.side_effect = [text.encode(), b""]
            return fetch(Lookup("Manga", "Author", romanized=True))
        c = send(last+first)
        self.assertEqual(c.titles, ("Hoshi", "Moon", "Sun & Sea"))
        self.assertEqual(c.unit, "Глава")
        connection.return_value.request.assert_called_once()
        self.assertNotIn("Author", repr(connection.return_value.request.call_args))
        for html in ("", first+last.replace('start="3"', 'start="4"'), first+first.replace("Moon","Rain")):
            with self.assertRaises(ValueError):
                send(html)
        for status in (301, 404, 429, 500):
            reply.status = status
            with self.assertRaises(ValueError):
                send(first)
        self.assertEqual(connection.return_value.close.call_count, 8)
