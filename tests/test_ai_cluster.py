from contextlib import contextmanager
import json
import os
from pathlib import Path
from unittest.mock import patch

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
from PySide6.QtWidgets import QApplication

from manga_manager_ai.core import ai_cluster
from manga_manager_ai.core.models import ModelError
from manga_manager_ai.core.scanner import scan
from manga_manager_ai.ui.ai_dialog import AIDialog
from manga_manager_ai.ui.style import STYLE
from test_build import Library


class AIClusterTest(Library):
    def test_extract_json_strips_think_and_fences(self):
        raw = '<think>reasoning...</think>\n```json\n{"order": [2, 1], "title": "My Story", "reason": "ok"}\n```'
        obj = ai_cluster.extract_json_object(raw)
        self.assertEqual(obj["order"], [2, 1])
        self.assertEqual(obj["title"], "My Story")

    def test_only_loopback_servers_allowed(self):
        with self.assertRaises(ModelError):
            ai_cluster._parse_local_url("https://api.openai.com/v1")
        host, port = ai_cluster._parse_local_url("http://127.0.0.1:1234")
        self.assertEqual((host, port), ("127.0.0.1", 1234))

    def test_order_chapters_and_caching(self):
        self.add("[Mika] Story Kouhen", "red")
        self.add("[Mika] Story Zenpen", "blue")
        self.add("[Mika] Story Omake", "green")
        items = scan([self.lib]).items
        calls = []

        @contextmanager
        def fake_session(endpoint, check=None):
            def chat(messages):
                calls.append(messages)
                return json.dumps({
                    "title": "Story",
                    "order": [3, 1, 2],
                    "reason": "Zenpen идёт первым, затем Kouhen, затем Omake",
                }, ensure_ascii=False)
            yield chat

        ep = ai_cluster.AIEndpoint("server", "http://127.0.0.1:1234", "qwen-27b")
        with patch.object(ai_cluster, "open_chat_session", fake_session):
            res1 = ai_cluster.order_chapters_with_ai(items, ep, self.store)
            # Second run should hit SQLite cache with 0 new model calls!
            res2 = ai_cluster.order_chapters_with_ai(items, ep, self.store)

        self.assertEqual(len(calls), 1)
        self.assertEqual(res1.title, "Story")
        self.assertEqual([Path(it.path).name for it in res1.items],
                         [Path(items[2].path).name, Path(items[0].path).name, Path(items[1].path).name])
        self.assertEqual([it.uid for it in res1.items], [it.uid for it in res2.items])

    def test_cluster_author_works_without_toc(self):
        self.add("[Mika] Summer Trip", "red")
        self.add("[Mika] Summer Trip 2", "blue")
        self.add("[Mika] Winter Cafe", "green")
        items = scan([self.lib]).items

        @contextmanager
        def fake_session(endpoint, check=None):
            def chat(messages):
                return json.dumps({
                    "groups": [
                        {"title": "Summer Trip", "ids": [1, 2], "note": "Две части летней истории"},
                        {"title": "Winter Cafe", "ids": [3], "note": "Отдельная история"},
                    ]
                }, ensure_ascii=False)
            yield chat

        ep = ai_cluster.AIEndpoint("server", "http://127.0.0.1:1234", "qwen-27b")
        with patch.object(ai_cluster, "open_chat_session", fake_session):
            groups = ai_cluster.cluster_author_works_with_ai(items, ep, self.store)

        self.assertEqual(len(groups), 2)
        self.assertEqual(groups[0].title, "Summer Trip")
        self.assertEqual(len(groups[0].items), 2)
        self.assertEqual(groups[1].title, "Winter Cafe")

    def test_ai_dialog_renders_and_applies(self):
        app = QApplication.instance() or QApplication([])
        app.setStyle("Fusion")
        app.setStyleSheet(STYLE)
        self.add("[Mika] Alpha", "red")
        self.add("[Mika] Beta", "blue")
        items = scan([self.lib]).items
        dlg = AIDialog(None, self.store, items, items, current_author="Mika")
        dlg.show()
        app.processEvents()
        if os.environ.get("MMA_SHOTS"):
            out = Path("build/ui_preview")
            out.mkdir(parents=True, exist_ok=True)
            dlg.grab().save(str(out / "09_ai_dialog.png"))
        dlg._on_ai_done([ai_cluster.ProposedGroup("Mika Arc", list(reversed(items)), "Готово")], "")
        dlg._apply()
        self.assertIsNotNone(dlg.outcome)
        self.assertEqual(dlg.outcome["title"], "Mika Arc")
        self.assertEqual([it.uid for it in dlg.outcome["items"]], [items[1].uid, items[0].uid])
        dlg.close()
