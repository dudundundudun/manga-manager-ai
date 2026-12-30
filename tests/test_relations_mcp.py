import json
import os
from pathlib import Path
import tempfile
import time

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
from PySide6.QtGui import QFontDatabase
from PySide6.QtWidgets import QApplication

from manga_manager_ai.core import relations
from manga_manager_ai.core.planner import group
from manga_manager_ai.core.scanner import scan
from manga_manager_ai import mcp_server
from manga_manager_ai.ui.external_ai_dialog import ExternalAIDialog
from manga_manager_ai.ui.style import STYLE
from manga_manager_ai.ui.window import Window
from test_build import Library


class RelationsAndMCPTest(Library):
    @classmethod
    def setUpClass(cls):
        cls.app = QApplication.instance() or QApplication([])
        if "Segoe UI" not in QFontDatabase.families():
            for name in ("segoeui", "seguisb", "segoeuib"):
                QFontDatabase.addApplicationFont(f"C:/Windows/Fonts/{name}.ttf")
        cls.app.setStyle("Fusion")
        cls.app.setStyleSheet(STYLE)

    def test_graph_edges_cycles_and_chain_extraction(self):
        self.add("[Mika] Part One", "red")
        self.add("[Mika] Part Three", "blue")
        self.add("[Mika] Bonus Omake", "green")
        items = scan([self.lib]).items
        by_title = {it.title: it for it in items}
        p1, p3, bonus = by_title["Part One"], by_title["Part Three"], by_title["Bonus"]

        self.store.save_missing_node("missing:ch2", "Part Two (нет на диске)", "Mika", "2025-05")
        self.store.save_edge(p1.uid, "missing:ch2", "sequel", "Том 1 -> Том 2")
        self.store.save_edge("missing:ch2", p3.uid, "sequel", "Том 2 -> Том 3")
        self.store.save_edge(p3.uid, bonus.uid, "extra", "Бонус")

        graph = relations.build_graph(
            items, group(items, {}), self.store.list_edges(), self.store.list_missing_nodes(),
        )
        self.assertIn("missing:ch2", graph.nodes)
        self.assertTrue(relations.has_sequel_cycle(graph.edges, p3.uid, p1.uid))
        self.assertFalse(relations.has_sequel_cycle(graph.edges, bonus.uid, p1.uid))

        chain = relations.extract_reading_chain(graph, p1.uid)
        self.assertEqual([it.uid for it in chain], [p1.uid, p3.uid, bonus.uid])

    def test_external_ai_prompt_parse_and_apply(self):
        self.add("[Mika] Beginning", "red")
        self.add("Middle Chapter", "blue")     # no author!
        self.add("[Mika] Ending", "green")
        result = scan([self.lib])
        self.store.save_scan(result)
        items = result.items

        prompt, short_map = relations.build_external_ai_prompt(items, author_label="Mika")
        self.assertIn("W1", prompt)
        self.assertIn("Middle Chapter", prompt)

        code_of = {it.title: code for code, uid in short_map.items() for it in items if it.uid == uid}
        fake_ai_reply = f"""Вот разбор связей:
```json
{{
  "series_title": "Трилогия Мики",
  "summary": "Сверено по DLsite",
  "author_updates": {{"{code_of['Middle Chapter']}": "Mika"}},
  "missing": [{{"id": "M1", "title": "Пролог", "date": "2024-01"}}],
  "edges": [
    {{"from": "M1", "to": "{code_of['Beginning']}", "kind": "sequel"}},
    {{"from": "{code_of['Beginning']}", "to": "{code_of['Middle Chapter']}", "kind": "sequel"}},
    {{"from": "{code_of['Middle Chapter']}", "to": "{code_of['Ending']}", "kind": "sequel"}}
  ]
}}
```
"""
        prop = relations.parse_external_ai_reply(fake_ai_reply, items, short_map, source="Antigravity")
        self.assertEqual(prop.series_title, "Трилогия Мики")
        self.assertEqual(len(prop.edges), 3)
        self.assertEqual(len(prop.missing), 1)
        self.assertEqual(len(prop.author_updates), 1)

        relations.apply_proposal(self.store, items, prop)
        self.assertEqual(len(self.store.list_edges()), 3)
        self.assertEqual(len(self.store.list_missing_nodes()), 1)
        self.assertTrue(any(k[0] == "edit" for k in self.store.decisions()))

    def test_mcp_server_protocol_roundtrip(self):
        self.add("[Hijiri] First Arc", "red")
        self.add("Unknown Author Sequel", "blue")
        result = scan([self.lib])
        self.store.save_scan(result)
        items = result.items
        first = next(it for it in items if it.author)
        second = next(it for it in items if not it.author)

        init_resp = mcp_server.handle_rpc(self.path, {"jsonrpc": "2.0", "id": 1, "method": "initialize"})
        self.assertEqual(init_resp["result"]["serverInfo"]["name"], "manga-manager-ai")

        tools_resp = mcp_server.handle_rpc(self.path, {"jsonrpc": "2.0", "id": 2, "method": "tools/list"})
        tool_names = {t["name"] for t in tools_resp["result"]["tools"]}
        self.assertEqual(tool_names, {
            "list_authors", "list_works", "get_relations", "propose_relations",
            "get_builder_queue", "propose_builder_order",
        })

        authors_resp = mcp_server.handle_rpc(self.path, {
            "jsonrpc": "2.0", "id": 3, "method": "tools/call",
            "params": {"name": "list_authors", "arguments": {}},
        })
        authors_data = json.loads(authors_resp["result"]["content"][0]["text"])
        self.assertEqual(authors_data["total_works"], 2)

        works_resp = mcp_server.handle_rpc(self.path, {
            "jsonrpc": "2.0", "id": 4, "method": "tools/call",
            "params": {"name": "list_works", "arguments": {"only_unassigned": True}},
        })
        works_data = json.loads(works_resp["result"]["content"][0]["text"])
        self.assertEqual(works_data["count"], 1)
        self.assertEqual(works_data["works"][0]["uid"], second.uid)

        prop_resp = mcp_server.handle_rpc(self.path, {
            "jsonrpc": "2.0", "id": 5, "method": "tools/call",
            "params": {
                "name": "propose_relations",
                "arguments": {
                    "source": "Antigravity",
                    "series_title": "Hijiri Full Arc",
                    "summary": "Найдено по Kobo JP",
                    "author_updates": {second.uid: "Hijiri"},
                    "meta_updates": {second.uid: {"title_jp": "続・物語", "release_date": "2025-07-01"}},
                    "edges": [{"from": first.uid, "to": second.uid, "kind": "sequel", "note": "Том 1 -> Том 2"}],
                },
            },
        })
        prop_data = json.loads(prop_resp["result"]["content"][0]["text"])
        self.assertTrue(prop_data["saved"])
        self.assertEqual(prop_data["edges_count"], 1)
        proposals = self.store.list_proposals()
        self.assertEqual(len(proposals), 1)
        prop = relations.ExternalProposal.from_payload(proposals[0]["source"], proposals[0]["payload"])
        relations.apply_proposal(self.store, items, prop)
        self.assertEqual(self.store.get_work_meta(second.uid)["title_jp"], "続・物語")

        # Verify safe online SQLite backup export
        backup_file = self.out / "backup.db"
        self.store.export_backup(backup_file)
        self.assertTrue(backup_file.is_file())
        self.assertGreater(backup_file.stat().st_size, 0)

    def test_visual_graph_and_external_ai_dialog(self):
        with tempfile.TemporaryDirectory() as tmp:
            w = Window(Path(tmp))
            w.show()
            w.switch_demo()
            deadline = time.monotonic() + 15
            while w.worker and time.monotonic() < deadline:
                self.app.processEvents()
                time.sleep(0.005)
            self.app.processEvents()

            # Switch to Graph tab ("Связи") and add a missing chapter node so the AniDB style is visible
            w.switch_tab(1)
            self.app.processEvents()
            rain_chapters = [it for it in w.items if it.title == "После дождя" and it.lang == "RU"]
            w.store.save_missing_node("missing:ch4", "Глава 4 (ещё не скачана)", "Аки Мори", "2026-12")
            w.store.save_edge(rain_chapters[-1].uid, "missing:ch4", "sequel", "Ожидается")
            w.refresh()
            # Filter graph to "Аки Мори"
            aki_idx = next(
                i for i in range(w.graph_view.author_combo.count())
                if "Аки Мори" in w.graph_view.author_combo.itemText(i)
            )
            w.graph_view.author_combo.setCurrentIndex(aki_idx)
            self.app.processEvents()

            if os.environ.get("MMA_SHOTS"):
                out = Path("build/ui_preview")
                out.mkdir(parents=True, exist_ok=True)
                w.grab().save(str(out / "10_graph.png"))

            # Test focusing a specific manga (as triggered by right-click -> "Связи" in Library/Builder/Ready)
            rain_ch2 = next(it for it in rain_chapters if it.number == "2")
            w.switch_tab(0)
            w._on_open_item_graph(rain_ch2)
            self.app.processEvents()
            self.assertEqual(w.active_tab, 1)
            self.assertTrue(w.graph_view.focus_banner.isVisible())
            self.assertTrue(w.graph_view.focus_only_branch)
            self.assertIn(rain_ch2.uid, w.graph_view.graph.nodes)
            self.assertTrue(w.graph_view.node_graphics[rain_ch2.uid].isSelected())
            # Unrelated series of the same author ("Сад комет") must be hidden in focused branch mode!
            self.assertFalse(any("Сад комет" in n.title for n in w.graph_view.graph.nodes.values()))
            if os.environ.get("MMA_SHOTS"):
                w.grab().save(str(Path("build/ui_preview") / "21_focused_item_graph.png"))

            # Toggle back to all works of the author while keeping focus
            w.graph_view._toggle_focus_scope()
            self.app.processEvents()
            self.assertFalse(w.graph_view.focus_only_branch)
            self.assertTrue(any("Сад комет" in n.title for n in w.graph_view.graph.nodes.values()))
            w.graph_view.clear_item_focus()

            # Test sending graph chain straight to Builder
            w.graph_view._send_chain()
            self.app.processEvents()
            self.assertEqual(w.active_tab, 2)
            self.assertGreaterEqual(w.builder_view.chapters.count(), 2)

            # Test External AI Dialog rendering
            dlg = ExternalAIDialog(w, w.store, rain_chapters, w.items, w.graph_view.graph.edges, "Аки Мори")
            dlg.show()
            self.app.processEvents()
            if os.environ.get("MMA_SHOTS"):
                dlg.grab().save(str(Path("build/ui_preview") / "11_external_ai.png"))
            dlg.close()
            w.close()
