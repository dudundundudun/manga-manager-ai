"""Unified Graph AI Bridge dialog:
1) Direct request to Unsloth (Unsloth Studio 127.0.0.1:8888 or local .gguf via llama-server),
   CLI Agents (Codex / Antigravity agy), Local Server (LM Studio / Ollama), or Cloud API
2) Direct 1-click MCP integration (Antigravity, Codex, Claude Desktop, Cursor + Unsloth Studio MCP JSON + live proposals)
3) Copy/Paste JSON exchange (works with Antigravity, Unsloth Studio, Codex, ChatGPT, Claude — zero setup)."""
from pathlib import Path

from PySide6.QtCore import Qt, QThread, Signal
from PySide6.QtWidgets import (QAbstractItemView, QApplication, QCheckBox, QComboBox, QDialog,
                               QFileDialog, QFrame, QLineEdit, QListWidget, QListWidgetItem,
                               QPlainTextEdit, QProgressBar, QScrollArea, QSizePolicy,
                               QStackedWidget, QTabWidget, QVBoxLayout, QWidget)

from . import dialogs
from .style import button, label, panel, row
from ..core.agent_cli import detect_cli_agents, launch_desktop_app
from ..core.ai_cluster import (AIEndpoint, DEFAULT_ENDPOINTS, UNSLOTH_DEFAULT_URL,
                               detect_unsloth_local, discover_all_gguf,
                               probe_local_server_detailed, propose_relations_with_ai)
from ..core.mcp_clients import (build_codex_toml_snippet, build_json_mcp_snippet,
                                connect_mcp_client, detect_mcp_clients)
from ..core.models import ModelError, weight_files
from ..core.relations import ExternalProposal, build_external_ai_prompt, parse_external_ai_reply
from ..storage import Store

CLI_IDS = ("codex_cli", "agy_cli", "claude_cli", "gemini_cli")


class _RelationsAIWorker(QThread):
    progress = Signal(int, int, str)
    done = Signal(object, str)

    def __init__(self, db_path, items, existing_edges, endpoint, author_label):
        super().__init__()
        self.db_path = db_path
        self.items = list(items)
        self.existing_edges = list(existing_edges)
        self.endpoint = endpoint
        self.author_label = author_label

    def check(self):
        if self.isInterruptionRequested():
            raise ModelError("Операция отменена.")

    def run(self):
        store = Store(self.db_path) if self.db_path else None
        try:
            prop = propose_relations_with_ai(
                self.items,
                self.existing_edges,
                self.endpoint,
                author_label=self.author_label,
                store=store,
                progress=self.progress.emit,
                check=self.check,
            )
            self.done.emit(prop, "")
        except ModelError as exc:
            self.done.emit(None, str(exc))
        except Exception as exc:
            self.done.emit(None, f"Ошибка ИИ: {exc}")
        finally:
            if store:
                store.close()


class _LocalProbeWorker(QThread):
    done = Signal(bool, str, list, bool)

    def __init__(self, url, api_key=""):
        super().__init__()
        self.url = url
        self.api_key = api_key

    def run(self):
        ok, msg, models, auth_req = probe_local_server_detailed(self.url, api_key=self.api_key)
        self.done.emit(ok, msg, models, auth_req)


class ExternalAIDialog(QDialog):
    """Connect Unsloth, Antigravity, Codex, Claude or ChatGPT to map chapter relations on the Graph."""

    def __init__(self, parent, store, visible_items, all_items, existing_edges=(), author_label=""):
        super().__init__(parent)
        self.store = store
        self.visible_items = list(visible_items)
        self.all_items = list(all_items)
        self.existing_edges = list(existing_edges)
        self.author_label = author_label
        self.scope_items = self.visible_items or self.all_items[:60]
        self.prompt_text, self.short_map = build_external_ai_prompt(
            self.scope_items, existing_edges, author_label
        )
        self.saved_ai = (store.get("ai_assistant", {}) if store else {}) or {}
        self.cli_agents = detect_cli_agents()
        self.unsloth_info = detect_unsloth_local(self.saved_ai)
        self.worker = None
        self.probe_worker = None
        self.outcome = None
        self.proposals = []
        self._client_rows = {}

        self.setWindowTitle("Помощь ИИ для графа связей (Unsloth / Antigravity / Codex / MCP)")
        self.resize(880, 720)
        self.setMinimumSize(700, 560)

        root = QVBoxLayout(self)
        root.setContentsMargins(20, 16, 20, 16)
        root.setSpacing(12)
        root.addWidget(label("Помощь ИИ для графа «Связи»", "headline"))
        root.addWidget(label(
            "Отправляйте запрос напрямую в Unsloth (Unsloth Studio или локальный .gguf), "
            "подключайте Antigravity / Codex / Unsloth Studio через MCP или копируйте задачу в любой чат. "
            "Вы всегда проверите предложенные связи на графе перед применением.",
            "muted", True,
        ))

        self.tabs = QTabWidget()
        root.addWidget(self.tabs, 1)

        self._build_direct_ai_tab()
        self._build_mcp_tab()
        self._build_copy_paste_tab()

        if self.proposals:
            self.tabs.setCurrentIndex(1)

        root.addLayout(row(None, button("Закрыть", self.reject)))

    # --- Tab 1: Direct Request to Unsloth / Local AI / CLI Agent / Cloud API ---
    def _build_direct_ai_tab(self):
        tab = QWidget()
        tl = QVBoxLayout(tab)
        tl.setContentsMargins(14, 14, 14, 12)
        tl.setSpacing(10)

        self.direct_error = label("", "warning", True)
        self.direct_error.hide()
        tl.addWidget(self.direct_error)

        card, cl = panel("card", 8, 12)
        scope_title = f" ({self.author_label})" if self.author_label else ""
        cl.addWidget(label(
            f"Будет проанализировано папок на графе: {len(self.scope_items)}{scope_title}",
            "muted", True,
        ))

        self.direct_provider = QComboBox()
        gguf_tag = f"готов · {len(self.unsloth_info.gguf_models)} мод." if self.unsloth_info.gguf_ready else "выбрать файл"
        self.direct_provider.addItem("Unsloth Studio — запущенное приложение (127.0.0.1:8888)", "unsloth_studio")
        self.direct_provider.addItem(f"Unsloth — локальная модель на ПК (.gguf, {gguf_tag})", "gguf")
        if self.cli_agents["codex_cli"].available:
            self.direct_provider.addItem("OpenAI Codex — 1 клик (CLI)", "codex_cli")
        if self.cli_agents["agy_cli"].available:
            self.direct_provider.addItem("Google Antigravity — 1 клик (agy CLI)", "agy_cli")
        self.direct_provider.addItem("Другой локальный сервер (LM Studio / Ollama)", "server")
        self.direct_provider.addItem("Облачный API (из Настроек → ИИ и агенты)", "cloud_api")

        saved_mode = self.saved_ai.get("mode", "")
        if saved_mode in ("unsloth_studio", "gguf") and self.direct_provider.findData(saved_mode) >= 0:
            default_direct = saved_mode
        else:
            default_direct = self.unsloth_info.preferred_mode
        idx = self.direct_provider.findData(default_direct)
        self.direct_provider.setCurrentIndex(idx if idx >= 0 else 0)
        self.direct_provider.currentIndexChanged.connect(self._update_direct_ui)
        cl.addLayout(row(label("Куда отправить", "section"), self.direct_provider))

        # Stacked provider config: 0=Unsloth Studio, 1=Unsloth GGUF, 2=CLI, 3=Other Server, 4=Cloud API
        self.direct_stack = QStackedWidget()

        # Page 0: Unsloth Studio
        p_studio, sl = panel(spacing=6)
        self.unsloth_url = QLineEdit(self.saved_ai.get("unsloth_url") or UNSLOTH_DEFAULT_URL)
        self.unsloth_url.setPlaceholderText("http://127.0.0.1:8888")
        self.unsloth_model = QComboBox()
        self.unsloth_model.setEditable(True)
        self.unsloth_model.setSizeAdjustPolicy(QComboBox.AdjustToMinimumContentsLengthWithIcon)
        self.unsloth_model.setMinimumContentsLength(22)
        self.unsloth_model.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Fixed)
        self.unsloth_model.setMinimumWidth(240)
        if self.unsloth_model.lineEdit():
            self.unsloth_model.lineEdit().setPlaceholderText("Модель (пусто = загруженная в Unsloth Studio)")
        if self.saved_ai.get("unsloth_model"):
            self.unsloth_model.addItem(self.saved_ai["unsloth_model"])
            self.unsloth_model.setCurrentText(self.saved_ai["unsloth_model"])
        sl.addLayout(row(self.unsloth_url, self.unsloth_model))

        self.unsloth_key = QLineEdit(self.saved_ai.get("unsloth_api_key", ""))
        self.unsloth_key.setEchoMode(QLineEdit.Password)
        self.unsloth_key.setPlaceholderText("API-ключ Unsloth (sk-unsloth-… из Settings → API, если включён)")
        self.unsloth_probe_btn = button("Проверить связь", self._probe_unsloth, "scan", "flat")
        row_items = [self.unsloth_key, self.unsloth_probe_btn]
        if self.unsloth_info.studio_installed:
            row_items.append(button(
                "Открыть Unsloth Studio",
                lambda: launch_desktop_app(self.unsloth_info.studio_app_path),
                "open",
                "flat",
            ))
        sl.addLayout(row(*row_items))
        self.unsloth_status = label(
            "Отправляет запрос в открытое приложение Unsloth Studio (127.0.0.1:8888). "
            "Не нужно ничего копировать вручную — связи сразу появятся на графе.",
            "tiny", True,
        )
        sl.addWidget(self.unsloth_status)
        self.direct_stack.addWidget(p_studio)

        # Page 1: Unsloth Direct GGUF
        p_gguf, gl = panel(spacing=6)
        self.gguf_combo = QComboBox()
        self.gguf_combo.setEditable(True)
        self.gguf_combo.setSizeAdjustPolicy(QComboBox.AdjustToMinimumContentsLengthWithIcon)
        self.gguf_combo.setMinimumContentsLength(28)
        self.gguf_combo.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Fixed)
        self._gguf_paths = discover_all_gguf()
        for caption, path in self._gguf_paths:
            self.gguf_combo.addItem(f"{caption}   —   {Path(path).name}", path)
        if self.saved_ai.get("gguf_path"):
            gidx = self.gguf_combo.findData(self.saved_ai["gguf_path"])
            if gidx >= 0:
                self.gguf_combo.setCurrentIndex(gidx)
            else:
                self.gguf_combo.setCurrentText(self.saved_ai["gguf_path"])
        gl.addLayout(row(self.gguf_combo, button("Выбрать .gguf…", self._browse_gguf, "folder")))
        if self.unsloth_info.llama_server_path:
            gl.addWidget(label(
                "Движок Unsloth (llama-server.exe) найден — запустит выбранную модель локально на видеокарте "
                "без открытия окна Unsloth Studio и без отправки данных в сеть.",
                "good", True,
            ))
        else:
            gl.addWidget(label(
                "Движок Unsloth (llama-server.exe) не найден. Выберите «Unsloth Studio (127.0.0.1:8888)» или другой сервер.",
                "warning", True,
            ))
        self.direct_stack.addWidget(p_gguf)

        # Page 2: CLI Agent (Codex / Antigravity)
        p_cli, cil = panel(spacing=6)
        self.cli_note = label("Запуск в 1 клик без отдельного API-ключа.", "good", True)
        self.cli_web_check = QCheckBox("Разрешить Codex проверять порядок на сайтах (--web-search live)")
        self.cli_web_check.setChecked(bool(self.saved_ai.get("cli_web_search", True)))
        cil.addWidget(self.cli_note)
        cil.addWidget(self.cli_web_check)
        self.direct_stack.addWidget(p_cli)

        # Page 3: Other Local Server (LM Studio / Ollama)
        p_srv, svl = panel(spacing=6)
        self.server_url = QComboBox()
        self.server_url.setEditable(True)
        for _cap, u in DEFAULT_ENDPOINTS:
            self.server_url.addItem(u)
        if self.saved_ai.get("server_url"):
            self.server_url.setCurrentText(self.saved_ai["server_url"])
        self.srv_probe_btn = button("Проверить связь", self._probe_other_server, "scan", "flat")
        self.srv_status = label("Только локально (127.0.0.1)", "tiny")
        svl.addLayout(row(self.server_url, self.srv_probe_btn, self.srv_status))
        self.direct_stack.addWidget(p_srv)

        # Page 4: Cloud API from Settings
        p_cloud, cdl = panel(spacing=6)
        c_model = self.saved_ai.get("cloud_model") or "не задана"
        c_url = self.saved_ai.get("cloud_url") or "не задан"
        has_key = bool((self.saved_ai.get("cloud_api_key") or "").strip())
        cdl.addWidget(label(
            f"Используется облачный API из Настроек → ИИ и агенты: модель {c_model} ({c_url})."
            if has_key else
            "API-ключ для облачной модели ещё не задан. Укажите его в Настройках → ИИ и агенты.",
            "good" if has_key else "warning", True,
        ))
        self.direct_stack.addWidget(p_cloud)

        cl.addWidget(self.direct_stack)
        tl.addWidget(card)

        # Progress & Action strip
        self.busy_row, bl = panel("card", 8, 10, horizontal=True)
        self.busy_label = label("Отправка запроса…", "tiny")
        self.busy_bar = QProgressBar()
        self.busy_bar.setRange(0, 0)
        self.busy_bar.setFixedWidth(180)
        self.busy_cancel = button("Отменить", self._cancel_direct_ai, "close", "mini")
        bl.addWidget(self.busy_label, 1)
        bl.addWidget(self.busy_bar)
        bl.addWidget(self.busy_cancel)
        self.busy_row.hide()
        tl.addWidget(self.busy_row)

        self.direct_run_btn = button("Построить связи через Unsloth", self._run_direct_ai, "sparkle", "primary")
        self.direct_run_btn.setEnabled(len(self.scope_items) >= 2)
        tl.addLayout(row(
            label(
                "Модель получит только названия папок и число страниц (без путей диска) и вернёт черновик связей для проверки.",
                "tiny", True,
            ),
            None,
            self.direct_run_btn,
        ))
        tl.addStretch(1)

        self._update_direct_ui()
        self.tabs.addTab(tab, "Unsloth / Прямой ИИ")

    # --- Tab 2: Direct 1-Click MCP Server for Antigravity / Codex / Unsloth Studio / Claude / Cursor ---
    def _build_mcp_tab(self):
        scroll = QScrollArea()
        scroll.setWidgetResizable(True)
        scroll.setFrameShape(QFrame.NoFrame)
        scroll.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        tab = QWidget()
        tl = QVBoxLayout(tab)
        tl.setContentsMargins(14, 14, 14, 12)
        tl.setSpacing(12)
        scroll.setWidget(tab)

        tl.addWidget(label("Входящие предложения от Antigravity / Codex / Unsloth Studio (через MCP)", "section"))
        self.prop_list = QListWidget()
        self.prop_list.setSelectionMode(QAbstractItemView.SingleSelection)
        self.prop_list.setMinimumHeight(82)
        self.prop_list.setMaximumHeight(110)
        tl.addWidget(self.prop_list)

        self.btn_preview_mcp = button("Показать на графе", self._preview_selected_proposal, "eye", "primary")
        self.btn_del_mcp = button("Удалить", self._delete_selected_proposal, "trash", "flat")
        tl.addLayout(row(
            self.btn_preview_mcp,
            self.btn_del_mcp,
            button("Проверить новые", self._refresh_proposals, "scan", "flat"),
            None,
        ))

        # 1-Click Auto-Connect card
        auto_card, al = panel("card", 8, 12)
        al.addWidget(label("Подключить в 1 клик (автоматическая запись конфига MCP)", "section"))
        for st in detect_mcp_clients():
            status_lbl = label("", "good" if st.connected else "tiny")
            btn = button("", lambda cid=st.id: self._connect_client(cid), "check")
            self._client_rows[st.id] = (status_lbl, btn)
            al.addLayout(row(label(st.name, "section"), status_lbl, None, btn))

        # Unsloth Studio MCP quick row (Unsloth Studio imports standard mcpServers JSON directly in UI)
        us_status = label("Найден на ПК" if self.unsloth_info.studio_installed else "Импорт JSON в настройках", "tiny")
        us_row_widgets = [
            label("Unsloth Studio", "section"),
            us_status,
            None,
            button("Скопировать JSON", self._copy_unsloth_mcp, "check"),
        ]
        if self.unsloth_info.studio_installed:
            us_row_widgets.append(button(
                "Открыть",
                lambda: launch_desktop_app(self.unsloth_info.studio_app_path),
                "open",
                "flat",
            ))
        al.addLayout(row(*us_row_widgets))
        self.unsloth_mcp_msg = label(
            "В Unsloth Studio: откройте MCP Servers → Import / Paste JSON и вставьте скопированный конфиг — "
            "модель внутри Unsloth Studio сама увидит библиотеку и граф связей.",
            "tiny", True,
        )
        al.addWidget(self.unsloth_mcp_msg)
        self._refresh_client_statuses()
        tl.addWidget(auto_card)

        # Manual snippet card (JSON or Codex TOML)
        cfg_card, cl = panel("card", 8, 12)
        self.snippet_fmt = QComboBox()
        self.snippet_fmt.setSizeAdjustPolicy(QComboBox.AdjustToMinimumContentsLengthWithIcon)
        self.snippet_fmt.setMinimumContentsLength(32)
        self.snippet_fmt.addItem("JSON (Antigravity / Unsloth Studio / Claude / Cursor)", "json")
        self.snippet_fmt.addItem("TOML (OpenAI Codex — ~/.codex/config.toml)", "toml")
        self.snippet_fmt.currentIndexChanged.connect(self._update_snippet)
        cl.addLayout(row(label("Ручная вставка конфига", "section"), None, self.snippet_fmt))

        self.mcp_snippet = QPlainTextEdit()
        self.mcp_snippet.setReadOnly(True)
        self.mcp_snippet.setMinimumHeight(92)
        self.mcp_snippet.setMaximumHeight(112)
        self.mcp_snippet.setStyleSheet('font-family: Consolas; font-size: 12px;')
        cl.addWidget(self.mcp_snippet)
        self.mcp_copy_status = label("", "good")
        cl.addLayout(row(
            button("Скопировать конфиг", self._copy_mcp_config, "check"),
            self.mcp_copy_status,
            None,
        ))
        tl.addWidget(cfg_card)
        tl.addStretch(1)

        self._update_snippet()
        self.tabs.addTab(scroll, "Прямое подключение (MCP)")
        self._refresh_proposals()

    # --- Tab 3: 1-click Copy / Paste for ANY AI ---
    def _build_copy_paste_tab(self):
        tab = QWidget()
        tl = QVBoxLayout(tab)
        tl.setContentsMargins(14, 14, 14, 12)
        tl.setSpacing(10)

        step1, s1 = panel("card", 8, 12)
        count = len(self.scope_items)
        s1.addWidget(label(f"Шаг 1. Скопируйте список папок ({count} шт.) и отправьте в любой ИИ", "section"))
        s1.addWidget(label(
            "В буфер скопируется готовая инструкция и список названий без личных путей диска. "
            "Просто вставьте его в Antigravity, Unsloth Studio, Codex, ChatGPT или Claude.",
            "tiny", True,
        ))
        self.copy_status = label("", "good")
        s1.addLayout(row(
            button("Скопировать задачу для ИИ", self._copy_prompt, "check", "primary"),
            button("Сохранить в файл .txt", self._save_prompt_file, "folder", "flat"),
            self.copy_status,
            None,
        ))
        tl.addWidget(step1)

        tl.addWidget(label("Шаг 2. Вставьте JSON-ответ от ИИ сюда", "section"))
        self.reply_edit = QPlainTextEdit()
        self.reply_edit.setPlaceholderText(
            'Вставьте ответ ИИ целиком (программа сама найдёт JSON внутри), например:\n'
            '{"series_title": "...", "edges": [{"from": "W1", "to": "W2", "kind": "sequel"}]}'
        )
        tl.addWidget(self.reply_edit, 1)

        tl.addLayout(row(
            button("Загрузить из файла .json", self._load_json_file, "folder", "flat"),
            None,
            button("Показать связи на графе", self._parse_pasted_reply, "sparkle", "primary"),
        ))
        self.tabs.addTab(tab, "Скопировать / Вставить")

    # --- Direct AI Tab Handlers ---
    def _update_direct_ui(self):
        prov = self.direct_provider.currentData()
        if prov == "unsloth_studio":
            self.direct_stack.setCurrentIndex(0)
            self.direct_run_btn.setText("Построить связи через Unsloth Studio")
        elif prov == "gguf":
            self.direct_stack.setCurrentIndex(1)
            self.direct_run_btn.setText("Построить связи через Unsloth (.gguf)")
        elif prov in CLI_IDS:
            self.direct_stack.setCurrentIndex(2)
            info = self.cli_agents.get(prov)
            self.cli_web_check.setVisible(prov == "codex_cli")
            self.cli_note.setText(f"{info.name}: {info.note}" if info else "")
            self.direct_run_btn.setText(f"Отправить в {info.name}" if info else "Отправить в ИИ")
        elif prov == "server":
            self.direct_stack.setCurrentIndex(3)
            self.direct_run_btn.setText("Построить связи через локальный сервер")
        else:
            self.direct_stack.setCurrentIndex(4)
            self.direct_run_btn.setText("Построить связи через облачный API")

    def _selected_gguf_path(self):
        idx = self.gguf_combo.currentIndex()
        data = self.gguf_combo.itemData(idx) if idx >= 0 else None
        text = self.gguf_combo.currentText().strip()
        if data and text == self.gguf_combo.itemText(idx):
            return data
        return text

    def _browse_gguf(self):
        cur = self._selected_gguf_path()
        picked = QFileDialog.getOpenFileName(self, "Выберите файл модели GGUF", cur, "GGUF (*.gguf)")[0]
        if picked:
            try:
                first = str(weight_files(Path(picked))[0])
            except ModelError as exc:
                dialogs.message(self, "Проверьте файл модели", str(exc))
                return
            self.gguf_combo.setCurrentText(first)

    def _probe_unsloth(self):
        if self.probe_worker:
            return
        url = self.unsloth_url.text().strip() or UNSLOTH_DEFAULT_URL
        key_str = self.unsloth_key.text().strip()
        self.unsloth_probe_btn.setEnabled(False)
        self.unsloth_status.setObjectName("tiny")
        self.unsloth_status.setText("Проверяю подключение к Unsloth Studio…")
        self.unsloth_status.style().unpolish(self.unsloth_status)
        self.unsloth_status.style().polish(self.unsloth_status)

        w = _LocalProbeWorker(url, key_str)
        self.probe_worker = w

        def finish(ok, msg, models, _auth_req):
            self.probe_worker = None
            w.deleteLater()
            self.unsloth_probe_btn.setEnabled(True)
            self.unsloth_status.setObjectName("good" if (ok and models) else "warning")
            self.unsloth_status.style().unpolish(self.unsloth_status)
            self.unsloth_status.style().polish(self.unsloth_status)
            self.unsloth_status.setText(msg)
            if models:
                cur = self.unsloth_model.currentText().strip()
                self.unsloth_model.clear()
                for m in models:
                    self.unsloth_model.addItem(m)
                if cur and cur in models:
                    self.unsloth_model.setCurrentText(cur)
                else:
                    self.unsloth_model.setCurrentIndex(0)

        w.done.connect(finish)
        w.start()

    def _probe_other_server(self):
        if self.probe_worker:
            return
        url = self.server_url.currentText().strip()
        self.srv_probe_btn.setEnabled(False)
        self.srv_status.setText("Проверяю…")
        w = _LocalProbeWorker(url)
        self.probe_worker = w

        def finish(ok, msg, models, _auth_req):
            self.probe_worker = None
            w.deleteLater()
            self.srv_probe_btn.setEnabled(True)
            self.srv_status.setText(f"Подключено: {models[0][:30]}" if (ok and models) else msg[:60])

        w.done.connect(finish)
        w.start()

    def _save_direct_prefs(self):
        if not self.store:
            return
        merged = dict(self.store.get("ai_assistant", {}) or {})
        merged.update({
            "unsloth_url": self.unsloth_url.text().strip() or UNSLOTH_DEFAULT_URL,
            "unsloth_api_key": self.unsloth_key.text().strip(),
            "unsloth_model": self.unsloth_model.currentText().strip(),
            "gguf_path": self._selected_gguf_path(),
            "server_url": self.server_url.currentText().strip(),
            "cli_web_search": self.cli_web_check.isChecked(),
        })
        self.store.set("ai_assistant", merged)
        self.saved_ai = merged

    def _build_direct_endpoint(self) -> AIEndpoint:
        prov = self.direct_provider.currentData()
        if prov == "unsloth_studio":
            return AIEndpoint(
                "unsloth_studio",
                self.unsloth_url.text().strip() or UNSLOTH_DEFAULT_URL,
                model_name=self.unsloth_model.currentText().strip(),
                api_key=self.unsloth_key.text().strip(),
            )
        if prov == "gguf":
            return AIEndpoint("gguf", self._selected_gguf_path())
        if prov in CLI_IDS:
            return AIEndpoint("cli_agent", prov, web_search=self.cli_web_check.isChecked())
        if prov == "server":
            return AIEndpoint("server", self.server_url.currentText().strip())
        return AIEndpoint(
            "cloud_api",
            self.saved_ai.get("cloud_url", ""),
            model_name=self.saved_ai.get("cloud_model", ""),
            api_key=self.saved_ai.get("cloud_api_key", ""),
        )

    def _run_direct_ai(self):
        if self.worker:
            return
        self._save_direct_prefs()
        endpoint = self._build_direct_endpoint()
        self.direct_error.hide()
        self.busy_label.setText("Отправка запроса в ИИ…")
        self.busy_row.show()
        self.direct_run_btn.setEnabled(False)
        db_path = self.store.path if self.store else None
        self.worker = _RelationsAIWorker(
            db_path, self.scope_items, self.existing_edges, endpoint, self.author_label
        )
        self.worker.progress.connect(lambda _n, _t, msg: self.busy_label.setText(msg))
        self.worker.done.connect(self._on_direct_ai_done)
        self.worker.start()

    def _on_direct_ai_done(self, proposal, err):
        w, self.worker = self.worker, None
        if w:
            w.deleteLater()
        self.busy_row.hide()
        self.direct_run_btn.setEnabled(len(self.scope_items) >= 2)
        if err:
            self.direct_error.setText(err)
            self.direct_error.show()
            return
        if proposal is None:
            return
        self.outcome = {"proposal": proposal, "proposal_id": None}
        self.accept()

    def _cancel_direct_ai(self):
        if self.worker:
            self.worker.requestInterruption()

    # --- MCP Tab Handlers ---
    def _refresh_client_statuses(self):
        for st in detect_mcp_clients():
            if st.id not in self._client_rows:
                continue
            lbl, btn = self._client_rows[st.id]
            if st.connected:
                lbl.setObjectName("good")
                lbl.setText("Подключён")
                btn.setText("Обновить путь")
            elif st.installed:
                lbl.setObjectName("tiny")
                lbl.setText("Найден на ПК")
                btn.setText("Подключить")
            else:
                lbl.setObjectName("tiny")
                lbl.setText("Не найден")
                btn.setText("Создать конфиг")
            lbl.style().unpolish(lbl)
            lbl.style().polish(lbl)

    def _connect_client(self, client_id):
        try:
            st = connect_mcp_client(client_id)
        except Exception as exc:
            dialogs.message(self, "Не удалось подключить", str(exc))
            return
        self._refresh_client_statuses()
        dialogs.message(
            self,
            f"{st.name} подключён!",
            f"Настройка MCP сохранена в:\n{st.config_path}\n\n"
            f"Перезапустите {st.name} один раз (если он уже был открыт), чтобы подхватить инструменты Manga Manager AI.",
        )

    def _copy_unsloth_mcp(self):
        QApplication.clipboard().setText(build_json_mcp_snippet())
        self.unsloth_mcp_msg.setObjectName("good")
        self.unsloth_mcp_msg.style().unpolish(self.unsloth_mcp_msg)
        self.unsloth_mcp_msg.style().polish(self.unsloth_mcp_msg)
        self.unsloth_mcp_msg.setText("JSON скопирован! Вставьте его в Unsloth Studio → MCP Servers → Import / Paste JSON.")

    def _update_snippet(self):
        if self.snippet_fmt.currentData() == "toml":
            self.mcp_snippet.setPlainText(build_codex_toml_snippet())
        else:
            self.mcp_snippet.setPlainText(build_json_mcp_snippet())

    def _copy_prompt(self):
        QApplication.clipboard().setText(self.prompt_text)
        self.copy_status.setText("Скопировано! Вставьте в чат с ИИ.")

    def _save_prompt_file(self):
        dest = QFileDialog.getSaveFileName(self, "Сохранить задачу для ИИ", "manga_relations_prompt.txt", "Text (*.txt)")[0]
        if dest:
            Path(dest).write_text(self.prompt_text, encoding="utf-8")
            self.copy_status.setText("Сохранено в файл.")

    def _load_json_file(self):
        src = QFileDialog.getOpenFileName(self, "Открыть JSON со связями", "", "JSON (*.json *.txt)")[0]
        if src:
            self.reply_edit.setPlainText(Path(src).read_text(encoding="utf-8", errors="replace"))

    def _parse_pasted_reply(self):
        raw = self.reply_edit.toPlainText().strip()
        if not raw:
            dialogs.message(self, "Поле пустое", "Вставьте JSON-ответ от внешнего ИИ.")
            return
        try:
            prop = parse_external_ai_reply(
                raw,
                self.visible_items or self.all_items,
                self.short_map,
                source="Внешний ИИ",
            )
        except Exception as exc:
            dialogs.message(self, "Не удалось разобрать ответ ИИ", str(exc))
            return
        self.outcome = {"proposal": prop, "proposal_id": None}
        self.accept()

    def _refresh_proposals(self):
        self.proposals = self.store.list_proposals()
        self.prop_list.clear()
        if not self.proposals:
            item = QListWidgetItem("Пока нет входящих предложений от MCP-ассистентов.")
            item.setFlags(Qt.NoItemFlags)
            self.prop_list.addItem(item)
            self.btn_preview_mcp.setEnabled(False)
            self.btn_del_mcp.setEnabled(False)
            return
        for p in self.proposals:
            payload = p["payload"]
            n_edges = len(payload.get("edges", []))
            n_auth = len(payload.get("author_updates", {}))
            caption = (f"{p['created'][:16]}  ·  {p['source']}  ·  "
                       f"{p['summary'] or payload.get('series_title') or 'Граф связей'} "
                       f"(связей: {n_edges}, авторов: {n_auth})")
            self.prop_list.addItem(QListWidgetItem(caption))
        self.prop_list.setCurrentRow(0)
        self.btn_preview_mcp.setEnabled(True)
        self.btn_del_mcp.setEnabled(True)

    def _preview_selected_proposal(self):
        idx = self.prop_list.currentRow()
        if not 0 <= idx < len(self.proposals):
            return
        rec = self.proposals[idx]
        prop = ExternalProposal.from_payload(rec["source"], rec["payload"])
        self.outcome = {"proposal": prop, "proposal_id": rec["id"]}
        self.accept()

    def _delete_selected_proposal(self):
        idx = self.prop_list.currentRow()
        if not 0 <= idx < len(self.proposals):
            return
        self.store.delete_proposal(self.proposals[idx]["id"])
        self._refresh_proposals()

    def _copy_mcp_config(self):
        QApplication.clipboard().setText(self.mcp_snippet.toPlainText())
        self.mcp_copy_status.setText("Конфиг скопирован!")

    def closeEvent(self, event):
        for w in (self.worker, self.probe_worker):
            if w:
                w.requestInterruption()
                w.wait(1500)
        super().closeEvent(event)
