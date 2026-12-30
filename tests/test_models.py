import json
from pathlib import Path
from unittest.mock import patch
from types import SimpleNamespace

from PySide6.QtCore import QTimer
from PySide6.QtWidgets import QApplication, QComboBox, QLineEdit, QPushButton
from manga_manager_ai.core import local_ai, models, research
from manga_manager_ai.core.catalog import KOBO, Catalog
from manga_manager_ai.core.scanner import scan, Cancelled
from manga_manager_ai.ui import research as dialogs
from manga_manager_ai.ui.window import Window
from test_build import Library


class Models(Library):
    def setUp(self):
        super().setUp()
        self.home = self.lib.parent
        mock_home = patch.object(Path, "home", return_value=self.home)
        mock_home.start()
        self.addCleanup(mock_home.stop)
        self.files = {
            ".lmstudio/models/Qwen-27B-Q4.gguf": "qwen35 27b",
            ".lmstudio/models/Qwen4/Qwen4-35B-A3B-Heretic-v3-UD-Q4_K_XL-00001-of-00002.gguf": "qwen4exp 35b",
            ".lmstudio/models/Qwen4/Qwen4-35B-A3B-Heretic-v3-UD-Q4_K_XL-00002-of-00002.gguf": "split",
            ".lmstudio/models/Qwen4/Qwen4-35B-A3B-AD-Q4_K_M-00001-of-00002.gguf": "qwen4exp 35b",
            ".lmstudio/models/Qwen4/Qwen4-35B-A3B-AD-Q4_K_M-00002-of-00002.gguf": "split",
            ".cache/huggingface/hub/models--test/snapshots/rev/mmproj-Gemma4-26B.gguf": "gemma4 26b",
            ".cache/huggingface/hub/models--test/snapshots/rev/Gemma4-26B.gguf": "gemma4 26b",
            ".ollama/models/.studio_links/rev/qwen2.5-7b.gguf": "qwen2.5 7b",
            ".unsloth/llama.cpp/build/bin/Release/llama-server.exe": "placeholder",
        }
        for name, marker in self.files.items():
            p = self.home / name
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(b"GGUF " + marker.encode())
        self.paths = models.discover_paths()

    def test_profiles_and_separate_fingerprints(self):
        self.assertEqual(models.DEFAULT, "qwen27")
        self.assertEqual(self.paths.keys(), models.PROFILES.keys())
        self.assertFalse(Path(self.paths["gemma26"]).name.startswith("mmproj"))
        keys = {models.LocalModel(k, path).identity() for k, path in self.paths.items()}
        self.assertEqual(len(keys), 5)
        self.assertIn(local_ai.fingerprint(self.paths["ollama7"]), keys)
        qwen = models.LocalModel("qwen27", self.paths["qwen27"])
        old = qwen.identity()
        Path(qwen.path).write_bytes(b"GGUF Qwen 27B new file")
        self.assertNotEqual(old, qwen.identity())
        with self.assertRaises(models.ModelError):
            models.LocalModel("qwen7", qwen.path).identity()

    def test_both_shards_required_and_in_cache_key(self):
        path = Path(self.paths["qwen35"])
        self.assertIn("Heretic-v3-UD-Q4_K_XL-00001", path.name)
        first, second = models.weight_files(path)
        model = models.LocalModel("qwen35", str(second))
        self.assertEqual(model.first_file, str(first))
        self.assertEqual(model.identity(), models.LocalModel("qwen35", str(first)).identity())
        old = model.identity()
        second.write_bytes(b"GGUF replaced")
        self.assertNotEqual(old, model.identity())
        second.write_bytes(b"GGUFsplit.no\x02\x00\x00\x00\x00\x00")
        with self.assertRaises(models.ModelError):
            model.identity()
        second.unlink()
        self.assertNotIn("qwen35", models.discover_paths())
        with self.assertRaisesRegex(models.ModelError, "2 из 2"):
            model.identity()
        for name in ("a-00000-of-00002.gguf", "a-00002-of-00001.gguf", "a-00001-of-99999.gguf"):
            with self.assertRaises(models.ModelError):
                models.weight_files(Path(name))

    @patch.object(local_ai, "unsloth_session")
    def test_split_session_uses_first_file(self, session):
        first, second = models.weight_files(Path(self.paths["qwen35"]))
        with local_ai.session(models.LocalModel("qwen35", str(second)), lambda: None):
            self.assertEqual(session.call_args.args[0], str(first))

    def test_cache_is_model_specific(self):
        self.add("[A] Sora")
        items = scan([self.lib]).items
        c = Catalog.read("Test", "A", "", "1. Sky\n2. Rain")
        def decide(options, query, verify):
            return next(k for k, v in options.items() if v == "Sky")
        with patch.object(local_ai, "session") as session:
            session.return_value.__enter__.return_value = decide
            for key in ("qwen27", "qwen7", "ollama7", "gemma26", "qwen35", "qwen27"):
                model = models.LocalModel(key, self.paths[key])
                report = research.investigate(items, c, model, self.store)
                self.assertEqual(report.rows[0][0].reason, model.name)
                self.assertEqual(report.engine, model.profile.engine)
            self.assertEqual(session.call_count, 5)
            self.assertEqual((report.requests, report.cached), (0, 1))

    @patch.object(local_ai, "request")
    @patch.object(local_ai.subprocess, "Popen")
    def test_server_loopback_and_cleanup(self, popen, send):
        popen.return_value.poll.return_value = None
        send.side_effect = [{"status": "ok"}, {"choices": [{"message": {"content": '{"id":"B"}'},
                                                           "finish_reason": "stop"}]}]
        model = models.LocalModel("qwen27", self.paths["qwen27"])
        with local_ai.session(model, lambda: None) as predict:
            args = popen.call_args.args[0]
            self.assertIn("--offline", args)
            self.assertIn("--no-webui", args)
            self.assertEqual(args[args.index("--host")+1], "127.0.0.1")
            keyfile = Path(args[args.index("--api-key-file")+1])
            self.assertTrue(keyfile.is_file())
            self.assertEqual(predict({"A": "Sun", "B": "Snow"}, "Yuki"), "B")
            request = send.call_args
            self.assertEqual(request.args[1], "v1/chat/completions")
            self.assertEqual(request.kwargs["secret"], keyfile.read_text().strip())
            self.assertNotIn(model.path, json.dumps(request.args[2]))
        self.assertFalse(keyfile.exists())
        popen.return_value.terminate.assert_called_once()

    @patch.object(local_ai.subprocess, "Popen")
    def test_cancel_startup_terminates_private_server(self, popen):
        popen.return_value.poll.return_value = None
        def check():
            raise Cancelled()
        with self.assertRaises(Cancelled):
            with local_ai.unsloth_session(self.paths["qwen7"], 1234, check):
                self.fail("cancelled")
        popen.return_value.terminate.assert_called_once()

    def test_picker_default_and_restart(self):
        app = QApplication.instance() or QApplication([])
        config = self.home / "ui"
        seed = SimpleNamespace(title=KOBO.title, author=KOBO.authors[0])
        seen = []
        def select(key):
            box = app.activeModalWidget()
            picker = box.findChild(QComboBox, "modelPicker")
            path = box.findChildren(QLineEdit)[-1]
            seen.append((picker.currentData(), path.text()))
            picker.setCurrentIndex(picker.findData(key))
            next(b for b in box.findChildren(QPushButton) if b.text().startswith("Начать с")).click()

        for target in ("gemma26", "qwen7", "qwen35", "qwen27"):
            w = Window(config)
            QTimer.singleShot(20, lambda: select(target))
            cat, model = dialogs.choose(w, seed)
            self.assertEqual(cat, KOBO)
            self.assertEqual(model, models.LocalModel(target, self.paths[target]))
            w.close()
        self.assertEqual(seen, [(k, self.paths[k]) for k in ("qwen27", "gemma26", "qwen7", "qwen35")])
