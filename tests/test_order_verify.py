"""Tests for v1.7.0: automatic multi-site order verification, cross-site conflict warnings,
external Cloud API & AI conflict resolution, 1-click MCP client connector, and Builder MCP tools."""
from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler, HTTPServer
import json
import os
from pathlib import Path
import tempfile
import threading
import unittest
from unittest.mock import patch

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
from PySide6.QtGui import QFontDatabase
from PySide6.QtWidgets import QApplication, QTabWidget

from manga_manager_ai import mcp_server
from manga_manager_ai.core import agent_cli, ai_cluster, mcp_clients, models, online, order_verify, relations
from manga_manager_ai.core.scanner import scan
from manga_manager_ai.ui.ai_dialog import AIDialog
from manga_manager_ai.ui.external_ai_dialog import ExternalAIDialog
from manga_manager_ai.ui.order_dialog import OrderVerifyDialog
from manga_manager_ai.ui.settings_dialog import open_settings
from manga_manager_ai.ui.style import STYLE
from manga_manager_ai.ui.window import Window
from test_build import Library


class OrderVerifyAndExternalAITest(Library):
    @classmethod
    def setUpClass(cls):
        cls.app = QApplication.instance() or QApplication([])
        if "Segoe UI" not in QFontDatabase.families():
            for name in ("segoeui", "seguisb", "segoeuib"):
                QFontDatabase.addApplicationFont(f"C:/Windows/Fonts/{name}.ttf")
        cls.app.setStyle("Fusion")
        cls.app.setStyleSheet(STYLE)

    def test_event_date_and_jp_title_cleaning(self):
        self.assertEqual(order_verify.extract_event_date("(C86) [AquaDrop] Oyasumi Sex am2_00"), ("2014-08", "C86"))
        self.assertEqual(order_verify.extract_event_date("(COMITIA108) [AquaDrop] Oyasumi Sex"), ("2014-05", "COMITIA108"))
        self.assertEqual(order_verify.extract_event_date("(C104) [Circle] Title"), ("2024-08", "C104"))
        self.assertEqual(order_verify.extract_event_date("(C98) [Circle] Title"), ("2020-05", "C98"))
        self.assertEqual(
            order_verify.extract_clean_jp_title("(C86) [アクアドロップ (みかみミカ)] おやすみセックス am2_00 [中国翻訳]"),
            "おやすみセックス am2_00",
        )

    def test_multisite_verify_detects_conflicts_and_prefers_official_order(self):
        # Deliberately create the exact real-world scenario from the user's screenshot:
        # 1) Oyasumi Sex am2_00 (C86 = 2014-08) came AFTER Oyasumi Sex (COMITIA108 = 2014-05),
        #    yet E-Hentai upload dates are REVERSED!
        # 2) Imouto to AV Miru 2 came alphabetically before Imouto to AV Miru!
        # 3) A Soushuuhen compilation in Chinese is mixed in!
        self.add("(C86) [AquaDrop (Mikami Mika)] Oyasumi Sex am2_00 [English]", "red")
        self.add("(COMITIA108) [AquaDrop (Mikami Mika)] Oyasumi Sex [English]", "blue")
        self.add("[AquaDrop (Mikami Mika)] Imouto to AV Miru 2 LoveHo Date Hen [English]", "green")
        self.add("[AquaDrop (Mikami Mika)] Imouto to AV Miru [English]", "purple")
        self.add("[AquaDrop (Mikami Mika)] Odekake Sex Soushuuhen [Chinese]", "gold")
        items = scan([self.lib]).items
        by_name = {Path(it.path).name: it for it in items}

        def fake_eh(query, check=None, limit=4):
            q = query.casefold()
            if "am2_00" in q:
                # Reversed upload date on E-Hentai (uploaded BEFORE COMITIA108 chapter!)
                return [online.OnlineHit(
                    source="E-Hentai", title="Oyasumi Sex am2_00",
                    title_jp="(C86) [アクアドロップ] おやすみセックス am2_00",
                    author="AquaDrop (Mikami Mika)", date="2018-01-10",
                )]
            if "oyasumi" in q:
                return [online.OnlineHit(
                    source="E-Hentai", title="Oyasumi Sex",
                    title_jp="(COMITIA108) [アクアドロップ] おやすみセックス",
                    author="AquaDrop (Mikami Mika)", date="2019-06-20",
                )]
            return []

        def fake_dlsite(query, check=None, limit=4):
            if "am2_00" in query:
                return [online.OnlineHit(
                    source="DLsite", title="おやすみセックス am2_00", title_jp="おやすみセックス am2_00",
                    author="アクアドロップ", series="おやすみセックス",
                    series_url="https://www.dlsite.com/maniax/works/series/=/series_id/SRI0001",
                    date="2014-08-20", rj_code="RJ140002",
                )]
            if "おやすみセックス" in query:
                return [online.OnlineHit(
                    source="DLsite", title="おやすみセックス", title_jp="おやすみセックス",
                    author="アクアドロップ", series="おやすみセックス",
                    series_url="https://www.dlsite.com/maniax/works/series/=/series_id/SRI0001",
                    date="2014-05-10", rj_code="RJ140001",
                )]
            return []

        fake_series = online.SeriesListResult(
            source="DLsite", title="おやすみセックス", author="アクアドロップ",
            url="https://www.dlsite.com/maniax/works/series/=/series_id/SRI0001",
            titles=["おやすみセックス", "おやすみセックス am2_00"],
            dates=["2014-05-10", "2014-08-20"],
        )

        with patch.object(online, "search_ehentai", side_effect=fake_eh), \
             patch.object(online, "search_chaika", return_value=[]), \
             patch.object(online, "search_dlsite", side_effect=fake_dlsite), \
             patch.object(online, "fetch_dlsite_series", return_value=fake_series), \
             patch.object(online, "search_anilist", return_value=[]):
            report = order_verify.verify_queue_order(items, store=self.store, delay=0)

        # Must put COMITIA108 (2014-05) BEFORE C86 am2_00 (2014-08) despite E-Hentai's reversed upload date!
        pos = {uid: i for i, uid in enumerate(report.recommended_uids)}
        u_comitia = by_name["(COMITIA108) [AquaDrop (Mikami Mika)] Oyasumi Sex [English]"].uid
        u_c86 = by_name["(C86) [AquaDrop (Mikami Mika)] Oyasumi Sex am2_00 [English]"].uid
        u_av1 = by_name["[AquaDrop (Mikami Mika)] Imouto to AV Miru [English]"].uid
        u_av2 = by_name["[AquaDrop (Mikami Mika)] Imouto to AV Miru 2 LoveHo Date Hen [English]"].uid
        self.assertLess(pos[u_comitia], pos[u_c86])
        self.assertLess(pos[u_av1], pos[u_av2])

        # Must warn about cross-site order conflict (DLsite vs E-Hentai), compilation, and mixed languages!
        kinds = {w.kind for w in report.warnings}
        self.assertIn("source_conflict", kinds)
        self.assertIn("duplicate_or_alt", kinds)
        self.assertTrue(report.conflict_uids())

        # Must also save the audit payload into SQLite for MCP
        saved_audit = self.store.get("builder_order_audit")
        self.assertIsNotNone(saved_audit)
        self.assertGreaterEqual(len(saved_audit["warnings"]), 2)

        # Test OrderVerifyDialog rendering and applying order
        dlg = OrderVerifyDialog(None, self.store, {}, items, items, auto_start=False)
        dlg._populate_report(report)
        dlg.show()
        self.app.processEvents()
        self.assertTrue(dlg.warn_card.isVisible())
        self.assertEqual(dlg.table.rowCount(), len(items))
        if os.environ.get("MMA_SHOTS"):
            out = Path("build/ui_preview")
            out.mkdir(parents=True, exist_ok=True)
            dlg.grab().save(str(out / "15_order_verify_dialog.png"))
        # Verify 1-click Codex & Antigravity dispatch buttons
        dlg.btn_ai_codex.click()
        self.assertEqual(dlg.outcome["action"], "ai_verify")
        self.assertEqual(dlg.outcome["provider"], "codex_cli")
        self.assertTrue(dlg.outcome["auto_run"])

        dlg2 = OrderVerifyDialog(None, self.store, {}, items, items, auto_start=False)
        dlg2._populate_report(report)
        dlg2.btn_ai_agy.click()
        self.assertEqual(dlg2.outcome["action"], "ai_verify")
        self.assertEqual(dlg2.outcome["provider"], "agy_cli")
        self.assertTrue(dlg2.outcome["auto_run"])
        dlg2.close()

        dlg_u = OrderVerifyDialog(None, self.store, {}, items, items, auto_start=False)
        dlg_u._populate_report(report)
        dlg_u.btn_ai_unsloth.click()
        self.assertEqual(dlg_u.outcome["action"], "ai_verify")
        self.assertEqual(dlg_u.outcome["provider"], "unsloth")
        self.assertTrue(dlg_u.outcome["auto_run"])
        dlg_u.close()

        dlg3 = OrderVerifyDialog(None, self.store, {}, items, items, auto_start=False)
        dlg3._populate_report(report)
        dlg3._apply_current_order()
        self.assertEqual(dlg3.outcome["action"], "apply_order")
        self.assertEqual(dlg3.outcome["items"][0].uid, report.recommended_uids[0])
        dlg3.close()
        dlg.close()

    def test_cli_agent_codex_and_antigravity_runners(self):
        self.add("(C86) [Mika] Story Part 2", "red")
        self.add("(COMITIA108) [Mika] Story Part 1", "blue")
        items = scan([self.lib]).items
        by_name = {Path(it.path).name: it for it in items}
        p1 = by_name["(COMITIA108) [Mika] Story Part 1"]
        p2 = by_name["(C86) [Mika] Story Part 2"]

        fake_agents = {
            "codex_cli": agent_cli.CLIAgentInfo("codex_cli", "OpenAI Codex", "C:/fake/codex.exe", available=True),
            "agy_cli": agent_cli.CLIAgentInfo("agy_cli", "Google Antigravity", "C:/fake/agy.exe", available=True),
            "claude_cli": agent_cli.CLIAgentInfo("claude_cli", "Claude Code CLI", "", available=False),
            "gemini_cli": agent_cli.CLIAgentInfo("gemini_cli", "Gemini CLI", "", available=False),
        }
        seen_cmds = []

        def fake_subproc(args, *, stdin_text, cwd, timeout=240, check=None):
            seen_cmds.append(list(args))
            reply = json.dumps({
                "summary": "Проверено внешним CLI-агентом",
                "warnings": ["На E-Hentai порядок отличался от официального"],
                "groups": [{"title": "Story", "ids": [p1.uid, p2.uid], "note": "COMITIA108 -> C86"}],
            }, ensure_ascii=False)
            if "-o" in args:
                out_path = Path(args[args.index("-o") + 1])
                out_path.write_text(reply, encoding="utf-8")
                return 0, "", ""
            return 0, reply, ""

        with patch.object(agent_cli, "detect_cli_agents", return_value=fake_agents), \
             patch.object(agent_cli, "_run_subprocess_cancellable", side_effect=fake_subproc):
            res_codex = ai_cluster.resolve_order_with_ai(
                items, None, ai_cluster.AIEndpoint("cli_agent", "codex_cli", web_search=True), self.store
            )
            res_agy = ai_cluster.resolve_order_with_ai(
                items, None, ai_cluster.AIEndpoint("cli_agent", "agy_cli"), self.store
            )

        self.assertEqual([it.uid for it in res_codex.groups[0].items], [p1.uid, p2.uid])
        self.assertEqual([it.uid for it in res_agy.groups[0].items], [p1.uid, p2.uid])
        self.assertIn("--sandbox", seen_cmds[0])
        self.assertIn("read-only", seen_cmds[0])
        self.assertIn("--web-search", seen_cmds[0])
        self.assertIn("-p", seen_cmds[1])

    def test_cloud_api_and_conflict_resolution_with_ai(self):
        self.add("(C86) [Mika] Story Part 2", "red")
        self.add("(COMITIA108) [Mika] Story Part 1", "blue")
        items = scan([self.lib]).items
        by_name = {Path(it.path).name: it for it in items}
        p1 = by_name["(COMITIA108) [Mika] Story Part 1"]
        p2 = by_name["(C86) [Mika] Story Part 2"]

        # Verify HTTPS enforcement for cloud API
        with self.assertRaises(ai_cluster.ModelError):
            ai_cluster._normalize_cloud_base_url("http://insecure.example.com/v1")
        self.assertEqual(
            ai_cluster._normalize_cloud_base_url("https://api.openai.com/v1/chat/completions"),
            "https://api.openai.com/v1",
        )

        # Test resolve_order_with_ai with mocked cloud session
        @contextmanager
        def fake_cloud_session(endpoint, check=None):
            self.assertEqual(endpoint.mode, "cloud_api")
            def chat(messages):
                return json.dumps({
                    "summary": "Официально COMITIA108 вышел раньше C86.",
                    "warnings": ["На E-Hentai даты загрузки перепутаны."],
                    "groups": [{"title": "Story", "ids": [p1.uid, p2.uid], "note": "COMITIA108 -> C86"}],
                }, ensure_ascii=False)
            yield chat

        ep = ai_cluster.AIEndpoint("cloud_api", "https://api.openai.com/v1", "gpt-4.1-mini", "sk-test")
        with patch.object(ai_cluster, "open_chat_session", fake_cloud_session):
            res = ai_cluster.resolve_order_with_ai(items, None, ep, self.store)
        self.assertEqual(len(res.groups), 1)
        self.assertEqual([it.uid for it in res.groups[0].items], [p1.uid, p2.uid])
        self.assertEqual(len(res.warnings), 1)

        # Test copy/paste external AI prompt + parser
        prompt, short_map = ai_cluster.build_order_audit_external_prompt(items)
        self.assertIn("propose_builder_order", prompt)
        parsed = ai_cluster.parse_order_audit_reply(
            json.dumps({"summary": "OK", "warnings": ["Внимание"], "groups": [{"title": "Story", "ids": ["W2", "W1"]}]}),
            items, short_map,
        )
        self.assertEqual(len(parsed.groups[0].items), 2)

    def test_mcp_clients_1click_connect_json_and_codex_toml(self):
        with tempfile.TemporaryDirectory() as tmp:
            fake_home = Path(tmp) / "home"
            fake_appdata = Path(tmp) / "appdata"
            (fake_home / ".gemini" / "config").mkdir(parents=True)
            (fake_home / ".codex").mkdir(parents=True)
            # Pre-existing configs must NOT be clobbered!
            agy_cfg = fake_home / ".gemini" / "config" / "mcp_config.json"
            agy_cfg.write_text(json.dumps({"mcpServers": {"other-tool": {"command": "foo"}}}), encoding="utf-8")
            codex_cfg = fake_home / ".codex" / "config.toml"
            codex_cfg.write_text('model = "o4-mini"\n', encoding="utf-8")

            before = {c.id: c for c in mcp_clients.detect_mcp_clients(fake_home, fake_appdata)}
            self.assertTrue(before["antigravity"].installed)
            self.assertFalse(before["antigravity"].connected)
            self.assertTrue(before["codex"].installed)
            self.assertFalse(before["codex"].connected)

            mcp_clients.connect_mcp_client("antigravity", fake_home, fake_appdata)
            mcp_clients.connect_mcp_client("codex", fake_home, fake_appdata)

            after = {c.id: c for c in mcp_clients.detect_mcp_clients(fake_home, fake_appdata)}
            self.assertTrue(after["antigravity"].connected)
            self.assertTrue(after["codex"].connected)

            agy_data = json.loads(agy_cfg.read_text(encoding="utf-8"))
            self.assertIn("other-tool", agy_data["mcpServers"])
            self.assertIn("manga-manager-ai", agy_data["mcpServers"])

            toml_txt = codex_cfg.read_text(encoding="utf-8")
            self.assertIn('model = "o4-mini"', toml_txt)
            self.assertIn('[mcp_servers."manga-manager-ai"]', toml_txt)

            # Re-connecting Codex updates in place without duplicating sections
            mcp_clients.connect_mcp_client("codex", fake_home, fake_appdata)
            self.assertEqual(codex_cfg.read_text(encoding="utf-8").count('[mcp_servers."manga-manager-ai"]'), 1)

    def test_mcp_builder_queue_and_propose_builder_order_roundtrip(self):
        self.add("[Mika] Chapter 2", "red")
        self.add("[Mika] Chapter 1", "blue")
        res = scan([self.lib])
        self.store.save_scan(res)
        items = res.items
        ch1 = next(it for it in items if "Chapter 1" in it.path)
        ch2 = next(it for it in items if "Chapter 2" in it.path)

        # Save Builder queue in SQLite (as Window does when user queues items)
        self.store.set("builder_queue", {"title": "Mika Story", "author": "Mika", "uids": [ch2.uid, ch1.uid]})

        q_resp = mcp_server.handle_rpc(self.path, {
            "jsonrpc": "2.0", "id": 10, "method": "tools/call",
            "params": {"name": "get_builder_queue", "arguments": {}},
        })
        q_data = json.loads(q_resp["result"]["content"][0]["text"])
        self.assertEqual(q_data["count"], 2)
        self.assertEqual([c["uid"] for c in q_data["chapters"]], [ch2.uid, ch1.uid])

        p_resp = mcp_server.handle_rpc(self.path, {
            "jsonrpc": "2.0", "id": 11, "method": "tools/call",
            "params": {
                "name": "propose_builder_order",
                "arguments": {
                    "source": "Antigravity",
                    "summary": "Исправлен порядок: сначала Chapter 1, потом Chapter 2",
                    "warnings": ["На E-Hentai порядок отличался."],
                    "groups": [{"title": "Mika Story", "author": "Mika", "uids": [ch1.uid, ch2.uid], "note": "По DLsite"}],
                },
            },
        })
        p_data = json.loads(p_resp["result"]["content"][0]["text"])
        self.assertTrue(p_data["saved"])
        self.assertEqual(p_data["chapters_count"], 2)

        # Verify AIDialog picks up the incoming MCP builder proposal and renders cleanly
        dlg = AIDialog(None, self.store, items, items, current_author="Mika")
        idx_agent = dlg.provider_box.findData("agent")
        dlg.provider_box.setCurrentIndex(idx_agent)
        dlg._load_mcp_builder_proposals(silent=False)
        dlg.show()
        self.app.processEvents()
        self.assertTrue(dlg.ai_warn_banner.isVisible())
        self.assertTrue(dlg.apply_btn.isEnabled())
        if os.environ.get("MMA_SHOTS"):
            out = Path("build/ui_preview")
            out.mkdir(parents=True, exist_ok=True)
            dlg.grab().save(str(out / "16_unified_ai_dialog.png"))
        dlg._apply()
        self.assertEqual([it.uid for it in dlg.outcome["items"]], [ch1.uid, ch2.uid])
        dlg.close()

    def test_settings_ai_tab_screenshot(self):
        with tempfile.TemporaryDirectory() as tmp:
            w = Window(Path(tmp))
            w.show()
            w.switch_demo()
            import time
            deadline = time.monotonic() + 15
            while w.worker and time.monotonic() < deadline:
                self.app.processEvents()
                time.sleep(0.005)
            self.app.processEvents()

            from PySide6.QtCore import QTimer
            from PySide6.QtWidgets import QPushButton

            def inspect_ai_tab():
                box = self.app.activeModalWidget()
                tabs = box.findChild(QTabWidget)
                self.assertIsNotNone(tabs)
                ai_idx = next(i for i in range(tabs.count()) if "ИИ" in tabs.tabText(i))
                tabs.setCurrentIndex(ai_idx)
                self.app.processEvents()
                if os.environ.get("MMA_SHOTS"):
                    out = Path("build/ui_preview")
                    out.mkdir(parents=True, exist_ok=True)
                    box.grab().save(str(out / "17_settings_ai_agents.png"))
                next(b for b in box.findChildren(QPushButton) if b.text() == "Отмена").click()

            QTimer.singleShot(50, inspect_ai_tab)
            w.open_settings_dialog()
            w.close()

    def test_unsloth_studio_http_api_auth_loaded_model_and_relations(self):
        self.add("(C86) [Mika] Story Part 2", "red")
        self.add("(COMITIA108) [Mika] Story Part 1", "blue")
        self.add("Unknown Bonus Omake", "green")
        items = scan([self.lib]).items
        by_name = {Path(it.path).name: it for it in items}
        p1 = by_name["(COMITIA108) [Mika] Story Part 1"]
        p2 = by_name["(C86) [Mika] Story Part 2"]
        bonus = by_name["Unknown Bonus Omake"]

        secret_key = "sk-unsloth-test-secret"
        chat_calls = []

        class FakeUnslothHandler(BaseHTTPRequestHandler):
            def log_message(self, fmt, *args):
                pass

            def _check_auth(self):
                if self.headers.get("Authorization") != f"Bearer {secret_key}":
                    self.send_response(401)
                    self.send_header("Content-Type", "application/json")
                    self.end_headers()
                    self.wfile.write(b'{"detail":"Invalid API key"}')
                    return False
                return True

            def do_GET(self):
                if self.path == "/api/health":
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.end_headers()
                    self.wfile.write(b'{"status":"ok"}')
                    return
                if self.path == "/v1/models":
                    if not self._check_auth():
                        return
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.end_headers()
                    payload = {
                        "object": "list",
                        "data": [
                            {"id": "unsloth/unloaded-7b", "loaded": False},
                            {"id": "unsloth/qwen-27b-active", "loaded": True},
                        ],
                    }
                    self.wfile.write(json.dumps(payload).encode("utf-8"))
                    return
                self.send_response(404)
                self.end_headers()

            def do_POST(self):
                if self.path == "/v1/chat/completions":
                    if not self._check_auth():
                        return
                    length = int(self.headers.get("Content-Length", "0"))
                    body = json.loads(self.rfile.read(length).decode("utf-8"))
                    chat_calls.append(body)
                    sys_msg = body["messages"][0]["content"]
                    if "relation graph" in sys_msg:
                        user_obj = json.loads(body["messages"][1]["content"])
                        by_folder = {w["folder"]: w["id"] for w in user_obj["works"]}
                        content = json.dumps({
                            "series_title": "Mika Story",
                            "summary": "Связи построены в Unsloth Studio",
                            "author_updates": {by_folder["Unknown Bonus Omake"]: "Mika"},
                            "edges": [
                                {"from": by_folder["(COMITIA108) [Mika] Story Part 1"],
                                 "to": by_folder["(C86) [Mika] Story Part 2"], "kind": "sequel"},
                                {"from": by_folder["(C86) [Mika] Story Part 2"],
                                 "to": by_folder["Unknown Bonus Omake"], "kind": "extra"},
                            ],
                        }, ensure_ascii=False)
                    else:
                        content = json.dumps({
                            "summary": "Проверено в Unsloth Studio",
                            "warnings": ["Учтена дата COMITIA108 раньше C86."],
                            "groups": [{"title": "Mika Story", "ids": [p1.uid, p2.uid, bonus.uid], "note": "По дате"}],
                        }, ensure_ascii=False)
                    resp = {"choices": [{"message": {"content": content}, "finish_reason": "stop"}]}
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.end_headers()
                    self.wfile.write(json.dumps(resp, ensure_ascii=False).encode("utf-8"))
                    return
                self.send_response(404)
                self.end_headers()

        srv = HTTPServer(("127.0.0.1", 0), FakeUnslothHandler)
        port = srv.server_address[1]
        t = threading.Thread(target=srv.serve_forever, daemon=True)
        t.start()
        try:
            base_url = f"http://127.0.0.1:{port}"
            # 1) Without key -> cleanly detects auth_required
            ok_no_key, msg_no_key, models_no_key, auth_req = ai_cluster.probe_local_server_detailed(base_url)
            self.assertFalse(ok_no_key)
            self.assertTrue(auth_req)
            self.assertIn("API", msg_no_key)
            self.assertEqual(models_no_key, [])

            # 2) With valid key -> returns models with loaded=True FIRST!
            ok, msg, model_ids, auth_req2 = ai_cluster.probe_local_server_detailed(base_url, api_key=secret_key)
            self.assertTrue(ok)
            self.assertFalse(auth_req2)
            self.assertEqual(model_ids[0], "unsloth/qwen-27b-active")

            # 3) Order resolution auto-picks the loaded model
            ep = ai_cluster.AIEndpoint("unsloth_studio", base_url, api_key=secret_key)
            order_res = ai_cluster.resolve_order_with_ai(items, None, ep, self.store)
            self.assertEqual([it.uid for it in order_res.groups[0].items], [p1.uid, p2.uid, bonus.uid])
            self.assertEqual(chat_calls[0]["model"], "unsloth/qwen-27b-active")

            # 4) Relation graph direct proposal via Unsloth Studio + caching on 2nd run
            prop1 = ai_cluster.propose_relations_with_ai(items, [], ep, author_label="Mika", store=self.store)
            prop2 = ai_cluster.propose_relations_with_ai(items, [], ep, author_label="Mika", store=self.store)
            self.assertEqual(len(chat_calls), 2)  # 1 order + 1 relations (2nd relations hit cache!)
            self.assertEqual(prop1.source, "Unsloth Studio")
            self.assertEqual(len(prop1.edges), 2)
            self.assertEqual(prop1.author_updates.get(bonus.uid), "Mika")
            self.assertEqual(len(prop2.edges), 2)
        finally:
            srv.shutdown()
            srv.server_close()

    def test_unsloth_dialogs_and_non_chat_gguf_filtering(self):
        # Verify non-LLM GGUFs (ASR / whisper / embed) are excluded from model_files()
        with tempfile.TemporaryDirectory() as tmp:
            fake_home = Path(tmp)
            snap = fake_home / ".cache/huggingface/hub/models--test/snapshots/rev"
            snap.mkdir(parents=True)
            for fname in ("Qwen3-ASR-0.6B-Q8_0.gguf", "whisper-large.gguf", "bge-embed.gguf", "Qwen3-14B-Q4.gguf"):
                (snap / fname).write_bytes(b"GGUF test")
            with patch.object(Path, "home", return_value=fake_home):
                found = [p.name for p in models.model_files()]
            self.assertEqual(found, ["Qwen3-14B-Q4.gguf"])

        self.add("[Mika] Chapter 1", "red")
        self.add("[Mika] Chapter 2", "blue")
        items = scan([self.lib]).items

        # AIDialog Unsloth Studio view + endpoint building
        ai_dlg = AIDialog(None, self.store, items, items, current_author="Mika", auto_provider="unsloth_studio")
        ai_dlg.show()
        self.app.processEvents()
        self.assertEqual(ai_dlg.provider_box.currentData(), "unsloth_studio")
        self.assertEqual(ai_dlg._build_endpoint().mode, "unsloth_studio")
        if os.environ.get("MMA_SHOTS"):
            out = Path("build/ui_preview")
            out.mkdir(parents=True, exist_ok=True)
            ai_dlg.grab().save(str(out / "18_ai_dialog_unsloth.png"))
        ai_dlg.close()

        # ExternalAIDialog Unsloth tab + MCP tab
        ext_dlg = ExternalAIDialog(None, self.store, items, items, [], "Mika")
        idx_us = ext_dlg.direct_provider.findData("unsloth_studio")
        ext_dlg.direct_provider.setCurrentIndex(idx_us)
        ext_dlg.show()
        self.app.processEvents()
        self.assertEqual(ext_dlg._build_direct_endpoint().mode, "unsloth_studio")
        if os.environ.get("MMA_SHOTS"):
            out = Path("build/ui_preview")
            out.mkdir(parents=True, exist_ok=True)
            ext_dlg.grab().save(str(out / "19_external_ai_unsloth.png"))
            ext_dlg.tabs.setCurrentIndex(1)
            self.app.processEvents()
            ext_dlg.grab().save(str(out / "20_external_ai_mcp_unsloth.png"))
        prop = relations.ExternalProposal(
            source="Unsloth Studio",
            series_title="Mika",
            edges=[relations.GraphEdge(items[0].uid, items[1].uid, "sequel", origin="proposal")],
        )
        ext_dlg._on_direct_ai_done(prop, "")
        self.assertIsNotNone(ext_dlg.outcome)
        self.assertEqual(ext_dlg.outcome["proposal"].source, "Unsloth Studio")
        ext_dlg.close()


if __name__ == "__main__":
    unittest.main()
