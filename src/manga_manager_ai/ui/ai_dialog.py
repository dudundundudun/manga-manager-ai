"""Unified AI Assistant dialog: 1-Click External CLI Agents (OpenAI Codex / Google Antigravity),
Unsloth (Unsloth Studio 127.0.0.1:8888 & direct local GGUF via llama-server),
MCP & Chat Bridge, External Cloud APIs (Gemini / OpenAI / OpenRouter / DeepSeek),
and Other Local Servers (LM Studio / Ollama).

Accepts an optional multi-site OrderReport to resolve site discrepancies and separate mixed series!
"""
from collections import Counter
from pathlib import Path

from PySide6.QtCore import Qt, QThread, QTimer, Signal
from PySide6.QtWidgets import (QAbstractItemView, QApplication, QCheckBox, QComboBox, QDialog,
                               QFileDialog, QLineEdit, QListWidget, QListWidgetItem,
                               QPlainTextEdit, QProgressBar, QSizePolicy, QStackedWidget,
                               QVBoxLayout, QWidget)

from . import dialogs
from .style import button, label, panel, row
from ..core.agent_cli import detect_cli_agents, launch_agy_cli_installer, launch_desktop_app
from ..core.ai_cluster import (AIEndpoint, AIOrderResolution, CLOUD_API_PRESETS, DEFAULT_ENDPOINTS,
                               ProposedGroup, UNSLOTH_DEFAULT_URL, build_order_audit_external_prompt,
                               cluster_author_works_with_ai, detect_unsloth_local, discover_all_gguf,
                               order_chapters_with_ai, parse_order_audit_reply,
                               probe_cloud_api, probe_local_server_detailed, resolve_order_with_ai)
from ..core.mcp_clients import connect_mcp_client, detect_mcp_clients
from ..core.models import ModelError, weight_files
from ..core.parser import canonical_author_key, natural
from ..storage import Store

CLI_PROVIDER_IDS = ("codex_cli", "agy_cli", "claude_cli", "gemini_cli")


class _AIWorker(QThread):
    progress = Signal(int, int, str)
    done = Signal(object, str)

    def __init__(self, db_path, fn):
        super().__init__()
        self.db_path = db_path
        self.fn = fn

    def check(self):
        if self.isInterruptionRequested():
            raise ModelError("Операция отменена.")

    def run(self):
        store = Store(self.db_path)
        try:
            res = self.fn(store, self.progress.emit, self.check)
            self.done.emit(res, "")
        except ModelError as exc:
            self.done.emit(None, str(exc))
        except Exception as exc:
            self.done.emit(None, f"Ошибка ИИ: {exc}")
        finally:
            store.close()


class _CloudProbeWorker(QThread):
    done = Signal(bool, str, list)

    def __init__(self, base_url, api_key):
        super().__init__()
        self.base_url = base_url
        self.api_key = api_key

    def run(self):
        ok, msg, models = probe_cloud_api(self.base_url, self.api_key)
        self.done.emit(ok, msg, models)


class _LocalProbeWorker(QThread):
    done = Signal(bool, str, list, bool)

    def __init__(self, url, api_key=""):
        super().__init__()
        self.url = url
        self.api_key = api_key

    def run(self):
        ok, msg, models, auth_req = probe_local_server_detailed(self.url, api_key=self.api_key)
        self.done.emit(ok, msg, models, auth_req)


class AIDialog(QDialog):
    """Unified 1-Click CLI Agents + Unsloth + MCP + Cloud API + Local AI assistant."""

    def __init__(self, parent, store, all_items, queued_items, current_author="", *,
                 site_report=None, auto_provider=None, auto_run=False):
        super().__init__(parent)
        self.store = store
        self.all_items = [it for it in all_items if not it.offline]
        self.queued_items = [it for it in queued_items if not it.offline]
        self.current_author = current_author
        self.site_report = site_report
        self.cli_agents = detect_cli_agents()
        saved_ai = store.get("ai_assistant", {}) if store else {}
        self.unsloth_info = detect_unsloth_local(saved_ai)
        self.worker = None
        self.probe_worker = None
        self.local_probe_worker = None
        self.proposals: list[ProposedGroup] = []
        self.ai_warnings: list[str] = []
        self.ai_summary: str = ""
        self._agent_short_map = {}
        self._mcp_builder_proposals = []
        self._applied_mcp_id = None
        # Result on accept: {"title": str, "author": str, "items": list[Item], "mcp_proposal_id": str | None}
        self.outcome = None

        self.setWindowTitle("Помощник ИИ (Antigravity, Codex, Unsloth, Облачные API и Локальные модели)")
        self.resize(920, 750)
        self.setMinimumSize(740, 590)

        root = QVBoxLayout(self)
        root.setContentsMargins(20, 16, 20, 16)
        root.setSpacing(10)

        root.addWidget(label("Порядок и сверка с ИИ", "headline"))

        if self.site_report is not None:
            n_conf = sum(1 for w in self.site_report.warnings if w.severity == "conflict")
            hint_txt = (
                f"Переданы результаты сверки сайтов по {len(self.queued_items)} главам"
                + (f" (расхождений между сайтами: {n_conf}). " if n_conf else ". ")
                + "ИИ увидит даты со всех сайтов, разберёт споры и при необходимости разделит смешанные истории."
            )
            root.addWidget(label(hint_txt, "good", True))
        else:
            root.addWidget(label(
                "Отправьте проверку в OpenAI Codex, Google Antigravity или Unsloth (Unsloth Studio / локальный .gguf) "
                "в 1 клик, либо подключите облачный API (Gemini / OpenAI / OpenRouter) или LM Studio / Ollama.",
                "muted", True,
            ))

        self.error_banner = label("", "warning", True)
        self.error_banner.hide()
        root.addWidget(self.error_banner)

        # --- Card 1: Task + AI Provider Selector ---
        top_card, tl = panel("card", 8, 12)
        self.mode_box = QComboBox()
        if len(self.queued_items) >= 2:
            mode_caption = (
                f"Сверить споры сайтов и расставить главы Сборки ({len(self.queued_items)} шт.)"
                if self.site_report is not None
                else f"Расставить по порядку главы из Сборки ({len(self.queued_items)} шт.)"
            )
            self.mode_box.addItem(mode_caption, "order")
        self.mode_box.addItem("Найти и сгруппировать серии одного автора", "cluster")
        self.mode_box.currentIndexChanged.connect(self._update_mode_ui)

        self.provider_box = QComboBox()
        codex_tag = "готов" if self.cli_agents["codex_cli"].available else "не найден"
        agy_tag = "готов" if self.cli_agents["agy_cli"].available else "приложение / установить CLI"
        gguf_tag = f"готов · {len(self.unsloth_info.gguf_models)} мод." if self.unsloth_info.gguf_ready else "выбрать файл"
        self.provider_box.addItem(f"OpenAI Codex — запуск в 1 клик ({codex_tag})", "codex_cli")
        self.provider_box.addItem(f"Google Antigravity — запуск в 1 клик ({agy_tag})", "agy_cli")
        self.provider_box.addItem("Unsloth Studio — запущенное приложение (127.0.0.1:8888)", "unsloth_studio")
        self.provider_box.addItem(f"Unsloth — локальная модель на ПК (.gguf, {gguf_tag})", "gguf")
        if self.cli_agents["claude_cli"].available:
            self.provider_box.addItem("Claude Code CLI — запуск в 1 клик (готов)", "claude_cli")
        if self.cli_agents["gemini_cli"].available:
            self.provider_box.addItem("Gemini CLI — запуск в 1 клик (готов)", "gemini_cli")
        self.provider_box.addItem("Внешний агент через MCP / копирование в чат", "agent")
        self.provider_box.addItem("Внешняя облачная модель по API (Gemini / OpenAI / OpenRouter / DeepSeek)", "cloud_api")
        self.provider_box.addItem("Другой локальный сервер (LM Studio / Ollama)", "server")

        # Choose initial provider (resolve smart "unsloth" shortcut!)
        resolved_auto = auto_provider
        if auto_provider == "unsloth":
            if saved_ai.get("mode") in ("unsloth_studio", "gguf"):
                resolved_auto = saved_ai["mode"]
            else:
                resolved_auto = self.unsloth_info.preferred_mode

        if resolved_auto and self.provider_box.findData(resolved_auto) >= 0:
            initial_prov = resolved_auto
        else:
            default_prov = "codex_cli" if self.cli_agents["codex_cli"].available else (
                self.unsloth_info.preferred_mode if self.unsloth_info.gguf_ready else "agent"
            )
            initial_prov = saved_ai.get("mode") or default_prov
        idx_prov = self.provider_box.findData(initial_prov)
        self.provider_box.setCurrentIndex(idx_prov if idx_prov >= 0 else 0)
        self.provider_box.currentIndexChanged.connect(self._update_provider_ui)

        tl.addLayout(row(label("Задача", "section"), self.mode_box))
        tl.addLayout(row(label("Какой ИИ", "section"), self.provider_box))

        # Author picker (visible only in "cluster" mode)
        self.author_row_w, al = panel(spacing=8, horizontal=True)
        self.author_box = QComboBox()
        self._populate_authors(current_author)
        self.include_anon = QCheckBox("Также проверять папки «Без автора»")
        self.include_anon.setChecked(True)
        al.addWidget(label("Автор", "muted"))
        al.addWidget(self.author_box, 1)
        al.addWidget(self.include_anon)
        tl.addWidget(self.author_row_w)

        # Provider-specific settings stack:
        # 0=CLI Agent, 1=Unsloth Studio, 2=MCP/Chat, 3=Cloud API, 4=Local Server, 5=Unsloth GGUF
        self.conn_stack = QStackedWidget()
        self._build_cli_agent_page(saved_ai)
        self._build_unsloth_studio_page(saved_ai)
        self._build_agent_page()
        self._build_cloud_page(saved_ai)
        self._build_local_server_page(saved_ai)
        self._build_gguf_page(saved_ai)
        tl.addWidget(self.conn_stack)
        root.addWidget(top_card)

        # --- Results & AI Warnings Area ---
        self.start_btn = button("Запустить анализ ИИ", self._run_ai, "sparkle", "primary")
        root.addLayout(row(label("Результат ИИ", "section"), None, self.start_btn))

        self.ai_warn_banner = label("", "warning", True)
        self.ai_warn_banner.hide()
        root.addWidget(self.ai_warn_banner)

        self.groups_list = QListWidget()
        self.groups_list.setSelectionMode(QAbstractItemView.SingleSelection)
        self.groups_list.currentRowChanged.connect(self._show_group_chapters)
        self.groups_list.setMaximumHeight(110)
        self.groups_list.hide()
        root.addWidget(self.groups_list)

        self.chapters_preview = QListWidget()
        self.chapters_preview.setSelectionMode(QAbstractItemView.NoSelection)
        root.addWidget(self.chapters_preview, 1)

        self.note_label = label("Выберите ИИ выше и нажмите запуск — результат появится здесь.", "muted", True)
        root.addWidget(self.note_label)

        # Progress bar
        self.busy_row, bl = panel(spacing=10, horizontal=True)
        self.busy_label = label("", "tiny")
        self.busy_bar = QProgressBar()
        self.busy_bar.setRange(0, 0)
        self.busy_bar.setFixedWidth(180)
        self.busy_cancel = button("Отменить", self._cancel_worker, "close", "mini")
        bl.addWidget(self.busy_label, 1)
        bl.addWidget(self.busy_bar)
        bl.addWidget(self.busy_cancel)
        self.busy_row.hide()
        root.addWidget(self.busy_row)

        self.apply_btn = button("Применить в Сборку", self._apply, "check", "primary")
        self.apply_btn.setEnabled(False)
        root.addLayout(row(None, button("Закрыть", self.reject), self.apply_btn))

        self._update_mode_ui()
        self._update_provider_ui()

        # Seamless 1-click auto-run when invoked from OrderVerifyDialog ("Codex" / "Antigravity" / "Unsloth")!
        if auto_run and len(self.queued_items) >= 2:
            prov = self.provider_box.currentData()
            info = self.cli_agents.get(prov)
            if prov in CLI_PROVIDER_IDS and info and info.available:
                QTimer.singleShot(80, self._run_ai)
            elif prov == "agy_cli" and info and not info.available:
                QTimer.singleShot(80, self._handoff_agy_desktop)
            elif prov == "gguf" and self.unsloth_info.gguf_ready:
                QTimer.singleShot(80, self._run_ai)
            elif prov == "unsloth_studio":
                QTimer.singleShot(80, lambda: self._probe_unsloth(auto_run_on_ok=True))

    # --- Provider Page 0: Direct 1-Click CLI Agents (Codex / Antigravity agy / Claude / Gemini) ---
    def _build_cli_agent_page(self, saved_ai):
        page, pl = panel(spacing=6)
        self.cli_status_lbl = label("", "good", True)
        pl.addWidget(self.cli_status_lbl)

        self.cli_web_check = QCheckBox("Разрешить Codex искать уточнения на сайтах в интернете (--web-search live)")
        self.cli_web_check.setChecked(bool(saved_ai.get("cli_web_search", True)))
        pl.addWidget(self.cli_web_check)

        # Shown when Antigravity CLI (agy) isn't installed yet — 1-click Desktop handoff + 1-click CLI install!
        self.agy_fallback_w, afl = panel(spacing=6)
        self.agy_handoff_status = label("", "good", True)
        self.agy_handoff_status.hide()
        afl.addLayout(row(
            button("Скопировать задачу и открыть Antigravity", self._handoff_agy_desktop, "open", "primary"),
            button("Установить agy CLI (авто-ответ в 1 клик)", self._install_agy_cli, "add"),
            button("Проверить ответ MCP", self._load_mcp_builder_proposals, "scan", "flat"),
            None,
        ))
        afl.addWidget(self.agy_handoff_status)
        self.agy_reply_edit = QPlainTextEdit()
        self.agy_reply_edit.setPlaceholderText(
            "Если вы вставили задачу в чат Antigravity: можно либо попросить его отправить ответ через MCP "
            "(нажмите «Проверить ответ MCP»), либо вставить его JSON-ответ сюда и нажать «Разобрать ответ»."
        )
        self.agy_reply_edit.setMaximumHeight(68)
        afl.addWidget(self.agy_reply_edit)
        pl.addWidget(self.agy_fallback_w)
        self.conn_stack.addWidget(page)

    # --- Provider Page 1: Unsloth Studio (127.0.0.1:8888 OpenAI-compatible local server) ---
    def _build_unsloth_studio_page(self, saved_ai):
        page, pl = panel(spacing=6)
        self.unsloth_url = QLineEdit(saved_ai.get("unsloth_url") or UNSLOTH_DEFAULT_URL)
        self.unsloth_url.setPlaceholderText("http://127.0.0.1:8888")

        self.unsloth_model = QComboBox()
        self.unsloth_model.setEditable(True)
        self.unsloth_model.setSizeAdjustPolicy(QComboBox.AdjustToMinimumContentsLengthWithIcon)
        self.unsloth_model.setMinimumContentsLength(22)
        self.unsloth_model.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Fixed)
        self.unsloth_model.setMinimumWidth(260)
        if self.unsloth_model.lineEdit():
            self.unsloth_model.lineEdit().setPlaceholderText("Модель (пусто = загруженная в Unsloth Studio)")
        if saved_ai.get("unsloth_model"):
            self.unsloth_model.addItem(saved_ai["unsloth_model"])
            self.unsloth_model.setCurrentText(saved_ai["unsloth_model"])
        pl.addLayout(row(self.unsloth_url, self.unsloth_model))

        self.unsloth_key = QLineEdit(saved_ai.get("unsloth_api_key", ""))
        self.unsloth_key.setEchoMode(QLineEdit.Password)
        self.unsloth_key.setPlaceholderText("API-ключ Unsloth (sk-unsloth-… из Settings → API, если включён)")
        self.unsloth_probe_btn = button("Проверить связь", self._probe_unsloth, "scan", "flat")
        controls = [self.unsloth_key, self.unsloth_probe_btn]
        if self.unsloth_info.studio_installed:
            controls.append(button(
                "Открыть Unsloth Studio",
                lambda: launch_desktop_app(self.unsloth_info.studio_app_path),
                "open",
                "flat",
            ))
        pl.addLayout(row(*controls))

        self.unsloth_status = label(
            "Подключается к открытому приложению Unsloth Studio (127.0.0.1:8888) и его загруженной модели. "
            "Если окно Unsloth Studio закрыто — выберите ниже «Unsloth — локальная модель (.gguf)».",
            "tiny", True,
        )
        pl.addWidget(self.unsloth_status)
        self.conn_stack.addWidget(page)

    # --- Provider Page 2: Antigravity / Codex / Unsloth MCP + Copy/Paste ---
    def _build_agent_page(self):
        page, pl = panel(spacing=6)
        self.mcp_status_lbl = label("", "tiny", True)
        self.btn_conn_agy = button("Подключить Antigravity", lambda: self._quick_connect_mcp("antigravity"), "check", "flat")
        self.btn_conn_codex = button("Подключить Codex", lambda: self._quick_connect_mcp("codex"), "check", "flat")
        self.btn_refresh_mcp = button("Проверить ответ MCP", self._load_mcp_builder_proposals, "scan", "flat")
        pl.addLayout(row(self.mcp_status_lbl, None, self.btn_conn_agy, self.btn_conn_codex, self.btn_refresh_mcp))

        self.agent_copy_status = label("", "good")
        pl.addLayout(row(
            button("Скопировать задачу для чата (Antigravity / Codex / ChatGPT)", self._copy_agent_prompt, "check"),
            self.agent_copy_status,
            None,
        ))
        self.agent_reply_edit = QPlainTextEdit()
        self.agent_reply_edit.setPlaceholderText(
            "Вариант А (через MCP): подключите Antigravity, Codex или Unsloth Studio и напишите «Проверь порядок глав в Сборке» — "
            "затем нажмите «Проверить ответ MCP» выше.\n"
            "Вариант Б (через любой чат): нажмите «Скопировать задачу», отправьте в ИИ и вставьте его JSON-ответ сюда."
        )
        self.agent_reply_edit.setMaximumHeight(82)
        pl.addWidget(self.agent_reply_edit)
        self.conn_stack.addWidget(page)
        self._refresh_mcp_status()

    # --- Provider Page 2: External Cloud API ---
    def _build_cloud_page(self, saved_ai):
        page, pl = panel(spacing=6)
        self.cloud_preset = QComboBox()
        for p in CLOUD_API_PRESETS:
            self.cloud_preset.addItem(p["name"], p["id"])
        saved_preset = saved_ai.get("cloud_preset", "gemini")
        idx = self.cloud_preset.findData(saved_preset)
        self.cloud_preset.setCurrentIndex(idx if idx >= 0 else 0)
        self.cloud_preset.currentIndexChanged.connect(self._on_cloud_preset_changed)

        self.cloud_model = QLineEdit(saved_ai.get("cloud_model") or CLOUD_API_PRESETS[0]["default_model"])
        self.cloud_model.setPlaceholderText("Модель (напр. gemini-2.5-flash, gpt-4.1-mini)")
        pl.addLayout(row(self.cloud_preset, self.cloud_model))

        self.cloud_url = QLineEdit(saved_ai.get("cloud_url") or CLOUD_API_PRESETS[0]["base_url"])
        self.cloud_url.setPlaceholderText("HTTPS-адрес OpenAI-совместимого API")
        self.cloud_key = QLineEdit(saved_ai.get("cloud_api_key", ""))
        self.cloud_key.setEchoMode(QLineEdit.Password)
        self.cloud_key.setPlaceholderText("API-ключ (хранится только локально на вашем ПК)")
        self.cloud_probe_btn = button("Проверить связь", self._probe_cloud, "globe", "flat")
        pl.addLayout(row(self.cloud_url, self.cloud_key, self.cloud_probe_btn))

        self.cloud_status = label(
            "Поддерживаются Google Gemini API, OpenAI, OpenRouter, DeepSeek и любой HTTPS OpenAI-совместимый API.",
            "tiny", True,
        )
        pl.addWidget(self.cloud_status)
        self.conn_stack.addWidget(page)

    # --- Provider Page 3: Local LM Studio / Ollama ---
    def _build_local_server_page(self, saved_ai):
        page, pl = panel(spacing=6)
        self.server_url = QComboBox()
        self.server_url.setEditable(True)
        for _caption, url in DEFAULT_ENDPOINTS:
            self.server_url.addItem(url)
        if saved_ai.get("server_url"):
            self.server_url.setCurrentText(saved_ai["server_url"])
        self.probe_btn = button("Проверить связь", self._probe_server, "scan", "flat")
        self.server_status = label("Только локально (127.0.0.1)", "tiny")
        pl.addLayout(row(self.server_url, self.probe_btn, self.server_status))
        self.conn_stack.addWidget(page)

    # --- Provider Page 5: Unsloth Direct Local GGUF ---
    def _build_gguf_page(self, saved_ai):
        page, pl = panel(spacing=6)
        self.gguf_combo = QComboBox()
        self.gguf_combo.setEditable(True)
        self.gguf_combo.setSizeAdjustPolicy(QComboBox.AdjustToMinimumContentsLengthWithIcon)
        self.gguf_combo.setMinimumContentsLength(28)
        self.gguf_combo.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Fixed)
        self._gguf_paths = discover_all_gguf()
        for caption, path in self._gguf_paths:
            self.gguf_combo.addItem(f"{caption}   —   {Path(path).name}", path)
        if saved_ai.get("gguf_path"):
            idx = self.gguf_combo.findData(saved_ai["gguf_path"])
            if idx >= 0:
                self.gguf_combo.setCurrentIndex(idx)
            else:
                self.gguf_combo.setCurrentText(saved_ai["gguf_path"])
        pl.addLayout(row(self.gguf_combo, button("Выбрать .gguf…", self._browse_gguf, "folder")))
        if self.unsloth_info.llama_server_path:
            gguf_hint = (
                "Запускает выбранную локальную модель напрямую через движок Unsloth (llama-server.exe) "
                "без запуска окна Unsloth Studio и без отправки данных в интернет."
            )
            gguf_kind = "good"
        else:
            gguf_hint = "Движок Unsloth (llama-server.exe) не найден — используйте Unsloth Studio (127.0.0.1:8888) или LM Studio / Ollama."
            gguf_kind = "warning"
        pl.addWidget(label(gguf_hint, gguf_kind, True))
        self.conn_stack.addWidget(page)

    def _populate_authors(self, current_author):
        buckets = {}
        for it in self.all_items:
            if it.author:
                ak = canonical_author_key(it.author)
                buckets.setdefault(ak, []).append(it.author)
        display = {
            ak: max(Counter(names), key=lambda n: ("(" in n and ")" in n, names.count(n), len(n)))
            for ak, names in buckets.items()
        }
        cur_ak = canonical_author_key(current_author) if current_author else ""
        select_idx = 0
        for idx, ak in enumerate(sorted(display, key=lambda k: natural(display[k]))):
            self.author_box.addItem(f"{display[ak]} ({len(buckets[ak])})", ak)
            if ak == cur_ak:
                select_idx = idx
        if self.author_box.count() == 0:
            self.author_box.addItem("Все папки библиотеки", "__all__")
        else:
            self.author_box.setCurrentIndex(select_idx)

    def _update_mode_ui(self):
        self.author_row_w.setVisible(self.mode_box.currentData() == "cluster")

    def _update_provider_ui(self):
        prov = self.provider_box.currentData()
        if prov in CLI_PROVIDER_IDS:
            self.conn_stack.setCurrentIndex(0)
            info = self.cli_agents.get(prov)
            self.cli_web_check.setVisible(prov == "codex_cli")
            is_agy_fallback = (prov == "agy_cli" and (not info or not info.available))
            self.agy_fallback_w.setVisible(is_agy_fallback)
            if info and info.available:
                self.cli_status_lbl.setObjectName("good")
                self.cli_status_lbl.setText(f"{info.name}: {info.note}")
                self.start_btn.setText(f"Отправить в {info.name} (1 клик)")
            elif is_agy_fallback:
                self.cli_status_lbl.setObjectName("muted")
                self.cli_status_lbl.setText(
                    "Приложение Antigravity установлено, а консольный модуль agy CLI ещё не установлен. "
                    "Можно либо отправить задачу в окно Antigravity сейчас, либо установить agy CLI 1 кнопкой для полностью автоматического ответа!"
                )
                self.start_btn.setText("Разобрать вставленный ответ Antigravity")
                self._load_mcp_builder_proposals(silent=True)
            else:
                self.cli_status_lbl.setObjectName("warning")
                self.cli_status_lbl.setText(info.note if info else "Агент не найден.")
                self.start_btn.setText("Запустить анализ ИИ")
            self.cli_status_lbl.style().unpolish(self.cli_status_lbl)
            self.cli_status_lbl.style().polish(self.cli_status_lbl)
            return

        idx_map = {"unsloth_studio": 1, "agent": 2, "cloud_api": 3, "server": 4, "gguf": 5}
        self.conn_stack.setCurrentIndex(idx_map.get(prov, 2))
        if prov == "agent":
            self.start_btn.setText("Разобрать вставленный ответ ИИ")
            self._load_mcp_builder_proposals(silent=True)
        elif prov == "unsloth_studio":
            self.start_btn.setText("Отправить в Unsloth Studio")
        elif prov == "gguf":
            self.start_btn.setText("Запустить Unsloth (.gguf)")
        else:
            self.start_btn.setText("Запустить анализ ИИ")

    def _handoff_agy_desktop(self):
        items = self._active_scope_items()
        if items:
            rep = self.site_report if self.mode_box.currentData() == "order" else None
            prompt, short_map = build_order_audit_external_prompt(items, rep, author_hint=self.current_author)
            self._agent_short_map = short_map
            QApplication.clipboard().setText(prompt)
        info = self.cli_agents.get("agy_cli")
        opened = launch_desktop_app(info.desktop_app) if (info and info.desktop_app) else False
        self.agy_handoff_status.setText(
            "Задача с расхождениями скопирована в буфер и Antigravity открыт! "
            "Просто нажмите Ctrl+V и Enter в чате (или напишите «Проверь порядок в Сборке»)."
            if opened else
            "Задача с расхождениями скопирована в буфер — вставьте её (Ctrl+V) в чат Antigravity!"
        )
        self.agy_handoff_status.show()

    def _install_agy_cli(self):
        if launch_agy_cli_installer():
            dialogs.message(
                self,
                "Открыто окно установки agy CLI",
                "В открывшемся окне PowerShell скачается официальный Google Antigravity CLI (agy).\n\n"
                "После завершения напишите там `agy` один раз, чтобы войти в аккаунт Google — "
                "и после перезапуска программы кнопка «Antigravity» начнёт проверять расхождения полностью автоматически без переключения окон!",
            )
        else:
            dialogs.message(self, "Установка agy CLI", "Запустите в PowerShell:\nirm https://antigravity.google/cli/install.ps1 | iex")

    def _refresh_mcp_status(self):
        clients = {c.id: c for c in detect_mcp_clients()}
        agy = clients.get("antigravity")
        cdx = clients.get("codex")
        parts = []
        if agy:
            parts.append("Antigravity: подключён" if agy.connected else "Antigravity: не подключён")
            self.btn_conn_agy.setText("Antigravity подключён" if agy.connected else "Подключить Antigravity")
        if cdx:
            parts.append("Codex: подключён" if cdx.connected else "Codex: не подключён")
            self.btn_conn_codex.setText("Codex подключён" if cdx.connected else "Подключить Codex")
        self.mcp_status_lbl.setText("MCP: " + "  ·  ".join(parts))

    def _quick_connect_mcp(self, client_id):
        try:
            st = connect_mcp_client(client_id)
        except Exception as exc:
            dialogs.message(self, "Не удалось подключить MCP", str(exc))
            return
        self._refresh_mcp_status()
        dialogs.message(
            self,
            f"{st.name} подключён!",
            f"Сервер manga-manager-ai записан в:\n{st.config_path}\n\n"
            f"Если {st.name} уже был открыт, перезапустите его один раз — и он сразу увидит вашу библиотеку и «Сборку».",
        )

    def _active_scope_items(self):
        if self.mode_box.currentData() == "order" and self.queued_items:
            return list(self.queued_items)
        ak = self.author_box.currentData()
        inc_anon = self.include_anon.isChecked()
        if ak == "__all__":
            return list(self.all_items[:60])
        return [
            it for it in self.all_items
            if (it.author and canonical_author_key(it.author) == ak) or (inc_anon and not it.author)
        ][:60]

    def _copy_agent_prompt(self):
        items = self._active_scope_items()
        if not items:
            return
        rep = self.site_report if self.mode_box.currentData() == "order" else None
        prompt, short_map = build_order_audit_external_prompt(items, rep, author_hint=self.current_author)
        self._agent_short_map = short_map
        QApplication.clipboard().setText(prompt)
        self.agent_copy_status.setText("Скопировано! Вставьте в чат с Antigravity / Codex / ChatGPT.")

    def _load_mcp_builder_proposals(self, silent=False):
        if not self.store:
            return
        raw_list = list(self.store.get("builder_proposals") or [])
        self._mcp_builder_proposals = raw_list
        if not raw_list:
            if not silent:
                self.note_label.setText(
                    "Входящих ответов от Antigravity / Codex (MCP) пока нет. "
                    "Попросите агента проверить порядок глав в Сборке или воспользуйтесь кнопкой запуска выше."
                )
            return
        latest = raw_list[0]
        by_uid = {it.uid: it for it in self.all_items}
        groups = []
        for grp in latest.get("groups") or []:
            members = [by_uid[u] for u in grp.get("uids", []) if u in by_uid]
            if members:
                groups.append(ProposedGroup(grp.get("title") or members[0].title, members, grp.get("note", "")))
        if groups:
            self._applied_mcp_id = latest.get("id")
            res = AIOrderResolution(
                groups=groups,
                summary=f"Ответ от {latest.get('source', 'MCP ИИ')}: {latest.get('summary', '')}".strip(": "),
                warnings=list(latest.get("warnings") or []),
            )
            self._show_resolution(res)

    def _on_cloud_preset_changed(self, _idx):
        pid = self.cloud_preset.currentData()
        preset = next((p for p in CLOUD_API_PRESETS if p["id"] == pid), None)
        if not preset:
            return
        if preset["base_url"]:
            self.cloud_url.setText(preset["base_url"])
        if preset["default_model"]:
            self.cloud_model.setText(preset["default_model"])
        self.cloud_status.setText(preset["note"])

    def _probe_cloud(self):
        if self.probe_worker:
            return
        self.cloud_probe_btn.setEnabled(False)
        self.cloud_status.setText("Проверяю подключение к внешнему API…")
        w = _CloudProbeWorker(self.cloud_url.text().strip(), self.cloud_key.text().strip())
        self.probe_worker = w

        def finish(ok, msg, models):
            self.probe_worker = None
            w.deleteLater()
            self.cloud_probe_btn.setEnabled(True)
            self.cloud_status.setText(msg)
            if ok and models and not self.cloud_model.text().strip():
                self.cloud_model.setText(models[0])

        w.done.connect(finish)
        w.start()

    def _probe_unsloth(self, auto_run_on_ok=False):
        if self.local_probe_worker:
            return
        url = self.unsloth_url.text().strip() or UNSLOTH_DEFAULT_URL
        key_str = self.unsloth_key.text().strip()
        self.unsloth_probe_btn.setEnabled(False)
        self.unsloth_status.setObjectName("tiny")
        self.unsloth_status.setText("Проверяю подключение к Unsloth Studio…")
        self.unsloth_status.style().unpolish(self.unsloth_status)
        self.unsloth_status.style().polish(self.unsloth_status)

        w = _LocalProbeWorker(url, key_str)
        self.local_probe_worker = w

        def finish(ok, msg, models, _auth_req):
            self.local_probe_worker = None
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
                if auto_run_on_ok and not self.worker:
                    self._run_ai()

        w.done.connect(finish)
        w.start()

    def _probe_server(self):
        if self.local_probe_worker:
            return
        url = self.server_url.currentText().strip()
        self.probe_btn.setEnabled(False)
        self.server_status.setText("Проверяю…")
        w = _LocalProbeWorker(url)
        self.local_probe_worker = w

        def finish(ok, msg, models, _auth_req):
            self.local_probe_worker = None
            w.deleteLater()
            self.probe_btn.setEnabled(True)
            if ok and models:
                self.server_status.setText(f"Подключено: {models[0][:32]}")
            else:
                self.server_status.setText(msg[:72])

        w.done.connect(finish)
        w.start()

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

    def _selected_gguf_path(self):
        idx = self.gguf_combo.currentIndex()
        data = self.gguf_combo.itemData(idx) if idx >= 0 else None
        text = self.gguf_combo.currentText().strip()
        if data and text == self.gguf_combo.itemText(idx):
            return data
        return text

    def _save_ai_prefs(self):
        if not self.store:
            return
        merged = dict(self.store.get("ai_assistant", {}) or {})
        merged.update({
            "mode": self.provider_box.currentData(),
            "unsloth_url": self.unsloth_url.text().strip() or UNSLOTH_DEFAULT_URL,
            "unsloth_api_key": self.unsloth_key.text().strip(),
            "unsloth_model": self.unsloth_model.currentText().strip(),
            "server_url": self.server_url.currentText().strip(),
            "gguf_path": self._selected_gguf_path(),
            "cloud_preset": self.cloud_preset.currentData(),
            "cloud_url": self.cloud_url.text().strip(),
            "cloud_model": self.cloud_model.text().strip(),
            "cloud_api_key": self.cloud_key.text().strip(),
            "cli_web_search": self.cli_web_check.isChecked(),
        })
        self.store.set("ai_assistant", merged)

    def _build_endpoint(self):
        prov = self.provider_box.currentData()
        if prov in CLI_PROVIDER_IDS:
            return AIEndpoint("cli_agent", prov, web_search=self.cli_web_check.isChecked())
        if prov == "unsloth_studio":
            return AIEndpoint(
                "unsloth_studio",
                self.unsloth_url.text().strip() or UNSLOTH_DEFAULT_URL,
                model_name=self.unsloth_model.currentText().strip(),
                api_key=self.unsloth_key.text().strip(),
            )
        if prov == "cloud_api":
            return AIEndpoint(
                "cloud_api",
                self.cloud_url.text().strip(),
                model_name=self.cloud_model.text().strip(),
                api_key=self.cloud_key.text().strip(),
            )
        if prov == "server":
            return AIEndpoint("server", self.server_url.currentText().strip())
        return AIEndpoint("gguf", self._selected_gguf_path())

    def _run_ai(self):
        if self.worker:
            return
        self._save_ai_prefs()
        prov = self.provider_box.currentData()

        # Handle paste/MCP mode OR Antigravity Desktop fallback when agy CLI isn't installed yet
        if prov == "agent" or (prov == "agy_cli" and not self.cli_agents["agy_cli"].available):
            edit = self.agy_reply_edit if prov == "agy_cli" else self.agent_reply_edit
            raw = edit.toPlainText().strip()
            if not raw:
                self._load_mcp_builder_proposals(silent=False)
                return
            items = self._active_scope_items()
            try:
                res = parse_order_audit_reply(raw, items, self._agent_short_map)
            except Exception as exc:
                self.error_banner.setText(f"Не удалось разобрать JSON-ответ ИИ: {exc}")
                self.error_banner.show()
                return
            self.error_banner.hide()
            self._applied_mcp_id = None
            self._show_resolution(res)
            return

        endpoint = self._build_endpoint()
        mode = self.mode_box.currentData()
        if mode == "order":
            items = list(self.queued_items)
            if self.site_report is not None or endpoint.mode == "cli_agent":
                rep = self.site_report
                fn = lambda store, prog, chk: resolve_order_with_ai(items, rep, endpoint, store, prog, chk)
            else:
                fn = lambda store, prog, chk: [order_chapters_with_ai(items, endpoint, store, prog, chk)]
        else:
            items = self._active_scope_items()
            if len(items) < 2:
                self.error_banner.setText("У выбранного автора меньше двух папок — группировать нечего.")
                self.error_banner.show()
                return
            fn = lambda store, prog, chk: cluster_author_works_with_ai(items, endpoint, store, prog, chk)

        self.error_banner.hide()
        self.busy_label.setText("Подключение к ИИ…")
        self.busy_row.show()
        self.start_btn.setEnabled(False)
        self.apply_btn.setEnabled(False)
        self.worker = _AIWorker(self.store.path, fn)
        self.worker.progress.connect(lambda _n, _t, msg: self.busy_label.setText(msg))
        self.worker.done.connect(self._on_ai_done)
        self.worker.start()

    def _on_ai_done(self, result, err):
        w, self.worker = self.worker, None
        if w:
            w.deleteLater()
        self.busy_row.hide()
        self.start_btn.setEnabled(True)
        if err:
            self.error_banner.setText(err)
            self.error_banner.show()
            return
        self._applied_mcp_id = None
        if isinstance(result, AIOrderResolution):
            self._show_resolution(result)
        else:
            self._show_resolution(AIOrderResolution(list(result or [])))

    def _show_resolution(self, res: AIOrderResolution):
        self.proposals = list(res.groups or [])
        self.ai_warnings = list(res.warnings or [])
        self.ai_summary = res.summary or ""
        self.groups_list.clear()
        self.chapters_preview.clear()

        if self.ai_warnings:
            self.ai_warn_banner.setText("Предупреждения ИИ:\n• " + "\n• ".join(self.ai_warnings[:5]))
            self.ai_warn_banner.show()
        else:
            self.ai_warn_banner.hide()

        if not self.proposals:
            self.note_label.setText("ИИ не нашёл связанных историй среди этих папок.")
            self.apply_btn.setEnabled(False)
            return
        self.groups_list.setVisible(len(self.proposals) > 1)
        for g in self.proposals:
            self.groups_list.addItem(QListWidgetItem(f"{g.title}   ·   {len(g.items)} гл."))
        self.groups_list.setCurrentRow(0)
        self._show_group_chapters(0)
        self.apply_btn.setEnabled(True)

    def _show_group_chapters(self, idx):
        self.chapters_preview.clear()
        if not 0 <= idx < len(self.proposals):
            return
        g = self.proposals[idx]
        for n, it in enumerate(g.items, 1):
            self.chapters_preview.addItem(QListWidgetItem(
                f"{n:02d}.   {Path(it.path).name}   ·   {len(it.pages)} стр."
            ))
        parts = [p for p in (g.note, self.ai_summary) if p]
        self.note_label.setText("  ·  ".join(parts) if parts else f"История «{g.title}» — {len(g.items)} глав.")

    def _apply(self):
        idx = self.groups_list.currentRow() if len(self.proposals) > 1 else 0
        if not 0 <= idx < len(self.proposals):
            return
        g = self.proposals[idx]
        author = next((it.author for it in g.items if it.author), "")
        self.outcome = {
            "title": g.title,
            "author": author,
            "items": list(g.items),
            "mcp_proposal_id": self._applied_mcp_id,
        }
        self.accept()

    def _cancel_worker(self):
        if self.worker:
            self.worker.requestInterruption()

    def closeEvent(self, event):
        for w in (self.worker, self.probe_worker, self.local_probe_worker):
            if w:
                w.requestInterruption()
                w.wait(1500)
        super().closeEvent(event)
