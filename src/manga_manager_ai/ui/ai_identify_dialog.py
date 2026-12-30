"""Focused dialog for identifying missing/wrong manga authors via AI (with web search)."""
from pathlib import Path

from PySide6.QtCore import Qt, QThread, QUrl, Signal
from PySide6.QtGui import QDesktopServices
from PySide6.QtWidgets import (QCheckBox, QComboBox, QDialog, QHBoxLayout, QLineEdit,
                               QProgressBar, QScrollArea, QVBoxLayout, QWidget)

from . import dialogs
from .style import button, label, panel, row
from ..core.agent_cli import detect_cli_agents
from ..core.ai_cluster import (AIEndpoint, CLOUD_API_PRESETS, UNSLOTH_DEFAULT_URL,
                               detect_unsloth_local, identify_authors_with_ai)
from ..core.models import ModelError

_WEB_CAPABLE_CLI = ("codex_cli", "agy_cli", "gemini_cli", "claude_cli")


class _AIIdentifyWorker(QThread):
    progress = Signal(int, int, str)
    done = Signal(object, str)

    def __init__(self, items, existing_author_map, endpoint):
        super().__init__()
        self.items = list(items)
        self.existing_author_map = dict(existing_author_map)
        self.endpoint = endpoint

    def check(self):
        if self.isInterruptionRequested():
            raise ModelError("Операция отменена.")

    def run(self):
        try:
            res = identify_authors_with_ai(
                self.items,
                self.existing_author_map,
                self.endpoint,
                progress=self.progress.emit,
                check=self.check,
            )
            self.done.emit(res, "")
        except ModelError as exc:
            self.done.emit(None, str(exc))
        except Exception as exc:
            self.done.emit(None, f"Ошибка ИИ: {exc}")


class AIIdentifyDialog(QDialog):
    """Identify author & metadata via web-capable CLI agents, Cloud API, or local AI."""

    def __init__(self, parent, store, items, existing_author_map: dict[str, str]):
        super().__init__(parent)
        self.store = store
        self.items = list(items)[:20]
        self.existing_author_map = dict(existing_author_map)
        self.saved_ai = (store.get("ai_assistant", {}) if store else {}) or {}
        self.cli_agents = detect_cli_agents()
        self.unsloth_info = detect_unsloth_local(self.saved_ai)
        self.worker = None
        self.results = []
        self.row_widgets = []   # (chk, res, author_edit, title_jp_edit)
        self.accepted_updates = []  # list[dict]

        self.setWindowTitle("Определить автора через ИИ с интернетом")
        self.resize(780, 620)
        self.setMinimumSize(620, 480)

        lay = QVBoxLayout(self)
        lay.setContentsMargins(20, 16, 20, 16)
        lay.setSpacing(11)

        title_txt = (
            f"Определить автора через ИИ ({len(self.items)} папок)"
            if len(self.items) > 1
            else "Определить автора через ИИ с интернетом"
        )
        lay.addWidget(label(title_txt, "headline"))
        lay.addWidget(label(
            "ИИ-агент поищет название манги в интернете (E-Hentai, DLsite, MangaUpdates и др.), "
            "сверит со списком ваших существующих авторов и покажет найденный источник.",
            "muted", True,
        ))

        # Provider selector (prefers web-search capable CLI agents first!)
        self.provider_box = QComboBox()
        self._populate_providers()
        self.provider_box.currentIndexChanged.connect(self._update_provider_note)

        self.run_btn = button("Искать через ИИ", self._start_search, "sparkle", "primary")
        lay.addLayout(row(label("ИИ-агент:", "tiny"), self.provider_box, self.run_btn))

        self.provider_note = label("", "tiny", True)
        lay.addWidget(self.provider_note)

        self.auto_apply_chk = QCheckBox("Сразу вписать автора, если ИИ уверен (высокая точность)")
        self.auto_apply_chk.setChecked(bool(self.saved_ai.get("identify_auto_apply", False)))
        lay.addWidget(self.auto_apply_chk)

        self.error_banner = label("", "warning", True)
        self.error_banner.hide()
        lay.addWidget(self.error_banner)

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
        lay.addWidget(self.busy_row)

        # Target list / Results area
        self.scroll = QScrollArea()
        self.scroll.setWidgetResizable(True)
        self.scroll.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        self.content, self.content_l = panel(spacing=8)
        self.scroll.setWidget(self.content)
        lay.addWidget(self.scroll, 1)

        self._render_initial_items()

        self.apply_btn = button("Применить выбранные", self._accept_results, "check", "primary")
        self.apply_btn.setEnabled(False)
        lay.addLayout(row(None, button("Закрыть", self.reject), self.apply_btn))
        self._update_provider_note()

    def _populate_providers(self):
        self.provider_box.clear()
        added_default = -1

        for cid in _WEB_CAPABLE_CLI:
            info = self.cli_agents.get(cid)
            if not info:
                continue
            status = "с веб-поиском · готов" if info.available else "не установлен"
            idx = self.provider_box.count()
            self.provider_box.addItem(f"{info.name} ({status})", ("cli_agent", cid))
            if info.available and added_default < 0:
                added_default = idx

        # Cloud API if configured in settings/AI dialog
        cloud_key = str(self.saved_ai.get("cloud_api_key") or "").strip()
        cloud_url = str(self.saved_ai.get("cloud_base_url") or "").strip()
        cloud_preset = str(self.saved_ai.get("cloud_preset") or "gemini")
        if cloud_key:
            preset_name = next((p["name"] for p in CLOUD_API_PRESETS if p["id"] == cloud_preset), "Облачный API")
            idx = self.provider_box.count()
            self.provider_box.addItem(f"{preset_name} (облачный API)", ("cloud_api", cloud_url or cloud_preset))
            if added_default < 0:
                added_default = idx

        # Local Unsloth Studio / GGUF fallback
        if self.unsloth_info.studio_installed or self.unsloth_info.studio_api_key:
            idx = self.provider_box.count()
            self.provider_box.addItem("Unsloth Studio (локальный, без интернета)", ("unsloth_studio", self.unsloth_info.studio_url))
            if added_default < 0:
                added_default = idx
        elif self.unsloth_info.gguf_ready:
            idx = self.provider_box.count()
            self.provider_box.addItem(f"Unsloth GGUF: {self.unsloth_info.default_gguf_label} (без интернета)",
                                      ("gguf", self.unsloth_info.default_gguf_path))
            if added_default < 0:
                added_default = idx

        saved_choice = self.saved_ai.get("identify_provider")
        if isinstance(saved_choice, list) and len(saved_choice) == 2:
            saved_tuple = (saved_choice[0], saved_choice[1])
            for i in range(self.provider_box.count()):
                if self.provider_box.itemData(i) == saved_tuple:
                    # Only prefer saved CLI agent if it's actually installed
                    if saved_tuple[0] == "cli_agent" and not (self.cli_agents.get(saved_tuple[1]) and self.cli_agents[saved_tuple[1]].available):
                        break
                    added_default = i
                    break
        if added_default >= 0:
            self.provider_box.setCurrentIndex(added_default)

    def _update_provider_note(self):
        data = self.provider_box.currentData()
        if not data:
            self.provider_note.setText("Не найдено настроенных ИИ-агентов.")
            self.run_btn.setEnabled(False)
            return
        mode, target = data
        if mode == "cli_agent":
            info = self.cli_agents.get(target)
            if info and info.available:
                self.provider_note.setObjectName("good")
                self.provider_note.setText(f"✓ {info.name} умеет искать названия манги в интернете в реальном времени.")
                self.run_btn.setEnabled(True)
            else:
                self.provider_note.setObjectName("tiny")
                self.provider_note.setText(
                    f"{info.note if info else 'Агент не найден'}. Выберите готового агента (например, Codex или agy) "
                    "или настройте облачный API во вкладке «Сборка» → «ИИ»."
                )
                self.run_btn.setEnabled(False)
        elif mode == "cloud_api":
            self.provider_note.setObjectName("tiny")
            self.provider_note.setText("Облачная модель определит автора по своим знаниям о манге и додзинси.")
            self.run_btn.setEnabled(True)
        else:
            self.provider_note.setObjectName("tiny")
            self.provider_note.setText("Локальная модель работает офлайн (без выхода в интернет), но знает популярные тайтлы.")
            self.run_btn.setEnabled(True)
        self.provider_note.style().unpolish(self.provider_note)
        self.provider_note.style().polish(self.provider_note)

    def _build_endpoint(self) -> AIEndpoint:
        mode, target = self.provider_box.currentData()
        if mode == "cli_agent":
            return AIEndpoint(mode="cli_agent", target=target, web_search=True)
        if mode == "cloud_api":
            preset_id = str(self.saved_ai.get("cloud_preset") or "gemini")
            preset = next((p for p in CLOUD_API_PRESETS if p["id"] == preset_id), CLOUD_API_PRESETS[0])
            base_url = str(self.saved_ai.get("cloud_base_url") or preset["base_url"]).strip()
            model_name = str(self.saved_ai.get("cloud_model") or preset["default_model"]).strip()
            api_key = str(self.saved_ai.get("cloud_api_key") or "").strip()
            return AIEndpoint(mode="cloud_api", target=base_url, model_name=model_name, api_key=api_key)
        if mode == "unsloth_studio":
            return AIEndpoint(
                mode="unsloth_studio",
                target=self.unsloth_info.studio_url or UNSLOTH_DEFAULT_URL,
                model_name=self.unsloth_info.studio_model,
                api_key=self.unsloth_info.studio_api_key,
            )
        return AIEndpoint(mode="gguf", target=target)

    def _clear_content(self):
        while self.content_l.count():
            child = self.content_l.takeAt(0)
            if child.widget():
                child.widget().deleteLater()
        self.row_widgets.clear()

    def _render_initial_items(self):
        self._clear_content()
        for it in self.items:
            card, cl = panel("card", 4, 10)
            cl.addWidget(label(Path(it.path).name, "section", True))
            sub = f"Текущий автор: {it.author or 'Без автора'}   ·   {len(it.pages)} стр."
            cl.addWidget(label(sub, "tiny"))
            self.content_l.addWidget(card)
        self.content_l.addStretch()

    def _start_search(self):
        if self.worker or not self.provider_box.currentData():
            return
        self.error_banner.hide()
        data = self.provider_box.currentData()
        if self.store:
            prefs = dict(self.store.get("ai_assistant", {}) or {})
            prefs["identify_provider"] = [data[0], data[1]]
            prefs["identify_auto_apply"] = self.auto_apply_chk.isChecked()
            self.store.set("ai_assistant", prefs)

        endpoint = self._build_endpoint()
        self.busy_label.setText("Запуск ИИ-поиска…")
        self.busy_row.show()
        self.run_btn.setEnabled(False)
        self.provider_box.setEnabled(False)
        self.apply_btn.setEnabled(False)

        self.worker = _AIIdentifyWorker(self.items, self.existing_author_map, endpoint)
        self.worker.progress.connect(lambda _n, _t, msg: self.busy_label.setText(msg))
        self.worker.done.connect(self._on_done)
        self.worker.start()

    def _cancel_worker(self):
        if self.worker:
            self.worker.requestInterruption()
            self.busy_label.setText("Отмена…")

    def _on_done(self, results, err):
        w, self.worker = self.worker, None
        if w:
            w.deleteLater()
        self.busy_row.hide()
        self.run_btn.setEnabled(True)
        self.provider_box.setEnabled(True)
        if err:
            self.error_banner.setText(err)
            self.error_banner.show()
            return
        self.results = list(results or [])
        self._render_results()
        if (
            self.auto_apply_chk.isChecked()
            and self.results
            and all(r.author and r.confidence == "high" for r in self.results)
        ):
            self._accept_results()

    def _render_results(self):
        self._clear_content()
        if not self.results:
            self.content_l.addWidget(label("ИИ не вернул результатов.", "muted"))
            self.content_l.addStretch()
            self._update_apply_btn()
            return
        conf_labels = {"high": "Высокая уверенность", "medium": "Средняя уверенность", "low": "Не найдено / низкая"}
        for res in self.results:
            card, cl = panel("card", 6, 12)
            chk = QCheckBox(Path(res.item.path).name)
            chk.setChecked(bool(res.author) and res.confidence != "low")
            chk.toggled.connect(self._update_apply_btn)
            cl.addWidget(chk)

            author_edit = QLineEdit(res.author)
            author_edit.setPlaceholderText("Автор не найден (можно вписать вручную)")
            author_edit.textChanged.connect(self._update_apply_btn)

            badge_text = conf_labels.get(res.confidence, res.confidence)
            if res.matched_library:
                badge_text += "  ·  совпал с автором в библиотеке"
            badge_style = "good" if (res.author and res.confidence == "high") else "tiny"
            cl.addLayout(row(label("Автор:", "tiny"), author_edit))
            cl.addWidget(label(badge_text, badge_style, True))

            if res.title_jp:
                cl.addWidget(label(f"Яп. название: {res.title_jp}", "tiny", True))
            if res.reason or res.source_url:
                info_row = QHBoxLayout()
                info_row.setSpacing(8)
                if res.reason:
                    info_row.addWidget(label(res.reason, "muted", True), 1)
                else:
                    info_row.addStretch(1)
                if res.source_url:
                    info_row.addWidget(button(
                        "Открыть источник",
                        lambda u=res.source_url: QDesktopServices.openUrl(QUrl(u)),
                        "open",
                        "flat",
                        res.source_url,
                    ))
                cl.addLayout(info_row)
            self.content_l.addWidget(card)
            self.row_widgets.append((chk, res, author_edit))
        self.content_l.addStretch()
        self._update_apply_btn()

    def _update_apply_btn(self):
        n = sum(1 for chk, _res, ed in self.row_widgets if chk.isChecked() and ed.text().strip())
        self.apply_btn.setEnabled(n > 0)
        self.apply_btn.setText(f"Применить ({n})" if n else "Применить")

    def _accept_results(self):
        updates = []
        for chk, res, ed in self.row_widgets:
            if not chk.isChecked():
                continue
            author = ed.text().strip()
            if not author:
                continue
            updates.append({
                "item": res.item,
                "author": author,
                "title": res.title,
                "title_jp": res.title_jp,
                "release_date": res.release_date,
                "source_url": res.source_url,
            })
        if not updates:
            return
        self.accepted_updates = updates
        self.accept()

    def closeEvent(self, event):
        if self.worker:
            self.worker.requestInterruption()
            self.worker.wait(1500)
        super().closeEvent(event)
