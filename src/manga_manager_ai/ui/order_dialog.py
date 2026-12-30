"""Automatic Multi-Site Series Order Verification Dialog for the Collection Builder.

When opened from 'Сборка' -> 'Найти порядок на сайтах', it immediately searches multiple
online catalogs (DLsite, E-Hentai, ExHentai, Chaika, AniList + Comiket/COMITIA dates &
title numbering) for ALL queued chapters, cross-checks every site's ordering, warns in
plain Russian about discrepancies or mixed series, and offers 1-click AI conflict resolution.
"""
from pathlib import Path

from PySide6.QtCore import Qt, QThread, QTimer, QUrl, Signal
from PySide6.QtGui import QBrush, QColor, QDesktopServices
from PySide6.QtWidgets import (QAbstractItemView, QComboBox, QDialog, QHeaderView, QLineEdit,
                               QListWidget, QListWidgetItem, QPlainTextEdit, QProgressBar,
                               QScrollArea, QTabWidget, QTableWidget, QTableWidgetItem,
                               QVBoxLayout, QWidget)

from . import dialogs
from .style import GOLD, MINT, MUTED, TEXT, button, label, panel, row
from ..core.agent_cli import detect_cli_agents
from ..core.ai_cluster import detect_unsloth_local
from ..core.online import (OnlineError, build_site_url, fetch_series_from_url, get_sites,
                           match_toc_to_items, parse_flexible_toc)
from ..core.order_verify import OrderReport, analyze_order_evidence, verify_queue_order
from ..storage import Store


class _VerifyWorker(QThread):
    progress = Signal(int, int, str)
    done = Signal(object, str)

    def __init__(self, db_path, items, exhentai_cookies=None):
        super().__init__()
        self.db_path = db_path
        self.items = list(items)
        self.exhentai_cookies = exhentai_cookies

    def check(self):
        if self.isInterruptionRequested():
            raise OnlineError("Поиск остановлен пользователем.")

    def run(self):
        store = Store(self.db_path) if self.db_path else None
        try:
            rep = verify_queue_order(
                self.items,
                store=store,
                progress=self.progress.emit,
                check=self.check,
                exhentai_cookies=self.exhentai_cookies,
            )
            self.done.emit(rep, "")
        except OnlineError as exc:
            self.done.emit(None, str(exc))
        except Exception as exc:
            self.done.emit(None, f"Ошибка автопоиска: {exc}")
        finally:
            if store:
                store.close()


class _UrlWorker(QThread):
    done = Signal(object, str)

    def __init__(self, url):
        super().__init__()
        self.url = url

    def check(self):
        if self.isInterruptionRequested():
            raise OnlineError("Загрузка отменена.")

    def run(self):
        try:
            self.done.emit(fetch_series_from_url(self.url, check=self.check), "")
        except OnlineError as exc:
            self.done.emit(None, str(exc))
        except Exception as exc:
            self.done.emit(None, f"Ошибка загрузки: {exc}")


class OrderVerifyDialog(QDialog):
    """Auto-searches multiple sites for queued chapters, flags conflicts, and hands off to AI."""

    def __init__(self, parent, store, config, queued_items, library_items, *,
                 series_title="", author="", auto_start=True):
        super().__init__(parent)
        self.store = store
        self.config = dict(config or {})
        self.queued_items = [it for it in queued_items if not it.offline]
        self.library_items = list(library_items)
        self.initial_title = series_title or (self.queued_items[0].title if self.queued_items else "")
        self.initial_author = author or next((it.author for it in self.queued_items if it.author), "")
        self.worker = None
        self.url_worker = None
        self.report: OrderReport | None = None
        # Outcome dict on accept:
        # {"action": "apply_order", "items": [...], "title": ..., "author": ...}
        # {"action": "ai_verify", "report": OrderReport}
        # {"action": "load_builder", "title": ..., "author": ..., "items": [...]}
        # {"action": "ai_match", "title": ..., "author": ..., "titles": [...], "source": ...}
        self.outcome = None

        self.setWindowTitle("Автопоиск и сверка порядка на сайтах")
        self.resize(1040, 730)
        self.setMinimumSize(820, 580)

        root = QVBoxLayout(self)
        root.setContentsMargins(20, 16, 20, 16)
        root.setSpacing(12)

        root.addWidget(label(f"Поиск порядка на сайтах ({len(self.queued_items)} гл.)", "headline"))

        self.error_banner = label("", "warning", True)
        self.error_banner.hide()
        root.addWidget(self.error_banner)

        self.tabs = QTabWidget()
        root.addWidget(self.tabs, 1)

        self._build_auto_tab()
        self._build_sites_tab()
        self._build_manual_tab()

        if auto_start and self.queued_items:
            QTimer.singleShot(80, self.start_auto_search)
        elif self.queued_items:
            # Show immediate local event/title preview before any network run
            self._populate_report(analyze_order_evidence(self.queued_items, {}))

    # --- Tab 1: Automatic Multi-Site Search & Conflict Checker ---
    def _build_auto_tab(self):
        tab = QWidget()
        tl = QVBoxLayout(tab)
        tl.setContentsMargins(14, 14, 14, 12)
        tl.setSpacing(10)

        self.summary_label = label(
            "Программа автоматически проверит все главы из «Сборки» сразу на нескольких каталогах "
            "(DLsite, E-Hentai, Chaika, AniList + даты фестивалей Comiket/COMITIA), сравнит их порядок "
            "и предупредит, если сайты расходятся.",
            "muted", True,
        )
        tl.addWidget(self.summary_label)

        # Progress bar (visible during online verification)
        self.busy_row, bl = panel("card", 10, 10, horizontal=True)
        self.busy_label = label("Подготовка к проверке…", "tiny")
        self.busy_bar = QProgressBar()
        self.busy_bar.setRange(0, max(1, len(self.queued_items)))
        self.busy_bar.setFixedWidth(210)
        self.busy_stop = button("Остановить", self._stop_verify, "close", "mini")
        bl.addWidget(self.busy_label, 1)
        bl.addWidget(self.busy_bar)
        bl.addWidget(self.busy_stop)
        self.busy_row.hide()
        tl.addWidget(self.busy_row)

        # Warnings card (hidden when there are no warnings)
        self.warn_card, wl = panel("card", 6, 10)
        self.warn_heading = label("Обнаружены расхождения между сайтами", "section")
        self.warn_list = QListWidget()
        self.warn_list.setSelectionMode(QAbstractItemView.SingleSelection)
        self.warn_list.setWordWrap(True)
        self.warn_list.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        self.warn_list.setSpacing(3)
        self.warn_list.setMaximumHeight(140)
        self.warn_list.currentRowChanged.connect(self._highlight_warning_rows)
        wl.addWidget(self.warn_heading)
        wl.addWidget(self.warn_list)
        self.warn_card.hide()
        tl.addWidget(self.warn_card)

        # Source selector toolbar
        self.source_combo = QComboBox()
        self.source_combo.setMinimumWidth(290)
        self.source_combo.addItem("Итоговый порядок (сверка всех сайтов)", "consensus")
        self.source_combo.currentIndexChanged.connect(self._refresh_table)

        self.btn_recheck = button("Перепроверить сайты", self.start_auto_search, "scan", "flat")
        tl.addLayout(row(
            label("Порядок по источнику:", "muted"),
            self.source_combo,
            None,
            self.btn_recheck,
        ))

        # Cross-source comparison table
        self.table = QTableWidget(0, 6)
        self.table.setHorizontalHeaderLabels([
            "№", "Глава (папка)", "Серия / Яп. название",
            "Официальная дата", "Другие сайты", "Статус",
        ])
        self.table.verticalHeader().hide()
        self.table.setEditTriggers(QAbstractItemView.NoEditTriggers)
        self.table.setSelectionBehavior(QAbstractItemView.SelectRows)
        self.table.setShowGrid(False)
        self.table.setAlternatingRowColors(True)
        hdr = self.table.horizontalHeader()
        hdr.setSectionResizeMode(1, QHeaderView.Stretch)
        hdr.setSectionResizeMode(2, QHeaderView.Interactive)
        hdr.setSectionResizeMode(4, QHeaderView.Interactive)
        self.table.setColumnWidth(0, 38)
        self.table.setColumnWidth(2, 165)
        self.table.setColumnWidth(3, 185)
        self.table.setColumnWidth(4, 145)
        self.table.setColumnWidth(5, 130)
        tl.addWidget(self.table, 1)

        # 1-Click AI Conflict Resolution strip (Antigravity / Codex / Unsloth / Local & Cloud API)
        ai_bar, abl = panel("card", 8, 10, horizontal=True)
        agents = detect_cli_agents()
        saved_ai = self.store.get("ai_assistant", {}) if self.store else {}
        unsloth_info = detect_unsloth_local(saved_ai)
        codex_ok = agents["codex_cli"].available
        agy_ok = agents["agy_cli"].available
        self.btn_ai_agy = button(
            "Antigravity",
            lambda: self._handoff_to_ai("agy_cli", auto_run=True),
            "sparkle",
            tip=(
                "Автоматически отправить расхождения в Google Antigravity CLI (agy) в 1 клик"
                if agy_ok else
                "Скопировать расхождения и открыть Google Antigravity в 1 клик (или установить agy CLI для авто-ответа)"
            ),
        )
        self.btn_ai_codex = button(
            "Codex",
            lambda: self._handoff_to_ai("codex_cli", auto_run=True),
            "sparkle",
            tip=(
                "Автоматически отправить расхождения в OpenAI Codex (с веб-поиском, без API-ключа) в 1 клик"
                if codex_ok else
                "Отправить расхождения в OpenAI Codex"
            ),
        )
        if unsloth_info.studio_api_key:
            unsloth_tip = "Отправить расхождения в запущенный Unsloth Studio (127.0.0.1:8888) в 1 клик"
        elif unsloth_info.gguf_ready:
            unsloth_tip = f"Проверить расхождения локально через Unsloth ({unsloth_info.default_gguf_label}) в 1 клик"
        else:
            unsloth_tip = "Отправить расхождения в Unsloth Studio (127.0.0.1:8888) или локальную модель .gguf"
        self.btn_ai_unsloth = button(
            "Unsloth",
            lambda: self._handoff_to_ai("unsloth", auto_run=True),
            "sparkle",
            tip=unsloth_tip,
        )
        self.btn_ai_local = button(
            "Другой ИИ / API…",
            lambda: self._handoff_to_ai(None, auto_run=False),
            "sparkle",
            "flat",
            tip="Открыть выбор локальной нейросети (Unsloth Studio / LM Studio / Ollama / GGUF) или облачного API",
        )
        abl.addWidget(label("Сверить расхождения в 1 клик:", "section"))
        abl.addWidget(self.btn_ai_agy)
        abl.addWidget(self.btn_ai_codex)
        abl.addWidget(self.btn_ai_unsloth)
        abl.addWidget(self.btn_ai_local)
        abl.addStretch(1)
        tl.addWidget(ai_bar)

        # Bottom action buttons
        self.btn_apply = button("Применить порядок в Сборку", self._apply_current_order, "check", "primary")
        self.btn_apply.setEnabled(False)
        tl.addLayout(row(
            None,
            button("Закрыть", self.reject),
            self.btn_apply,
        ))
        self.tabs.addTab(tab, f"Автопоиск порядка ({len(self.queued_items)})")

    # --- Tab 2: 1-Click Site Links ---
    def _build_sites_tab(self):
        tab = QWidget()
        tl = QVBoxLayout(tab)
        tl.setContentsMargins(14, 14, 14, 12)
        tl.setSpacing(10)

        self.site_query = QLineEdit(self.initial_author or self.initial_title)
        self.site_query.setPlaceholderText("Что открыть на сайтах (автор, название или японское название)…")
        self.btn_fill_author = button("Автор", lambda: self.site_query.setText(self.initial_author), role="flat")
        self.btn_fill_title = button("Название", lambda: self.site_query.setText(self.initial_title), role="flat")
        tl.addLayout(row(self.site_query, self.btn_fill_author, self.btn_fill_title))

        scroll = QScrollArea()
        scroll.setWidgetResizable(True)
        scroll.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        content, cl = panel(spacing=8)
        scroll.setWidget(content)
        tl.addWidget(scroll, 1)

        for site in get_sites(self.config):
            card, rl = panel("card", 10, 10, horizontal=True)
            info = QVBoxLayout()
            info.setSpacing(2)
            info.addWidget(label(site["name"], "section"))
            if site.get("note"):
                info.addWidget(label(site["note"], "tiny", True))
            rl.addLayout(info, 1)
            rl.addWidget(button(
                "Открыть",
                lambda tpl=site["url"]: QDesktopServices.openUrl(QUrl(build_site_url(tpl, self.site_query.text()))),
                "open",
            ))
            cl.addWidget(card)
        cl.addStretch()
        self.tabs.addTab(tab, "Сайты в 1 клик")

    # --- Tab 3: Manual URL / Paste List Fallback ---
    def _build_manual_tab(self):
        tab = QWidget()
        tl = QVBoxLayout(tab)
        tl.setContentsMargins(14, 14, 14, 12)
        tl.setSpacing(10)

        tl.addWidget(label(
            "Если нужно загрузить готовый порядок по конкретной ссылке (DLsite, Rakuten Kobo JP, Wikipedia) "
            "или вставить свой список вручную:",
            "muted", True,
        ))
        self.url_edit = QLineEdit()
        self.url_edit.setPlaceholderText("https://www.dlsite.com/maniax/works/series/=/series_id/SRI…")
        self.btn_fetch_url = button("Загрузить список", self._fetch_url, "globe")
        tl.addLayout(row(self.url_edit, self.btn_fetch_url))

        self.manual_title = QLineEdit(self.initial_title)
        self.manual_title.setPlaceholderText("Название сборника")
        self.manual_author = QLineEdit(self.initial_author)
        self.manual_author.setPlaceholderText("Автор")
        tl.addLayout(row(self.manual_title, self.manual_author))

        self.toc_edit = QPlainTextEdit()
        self.toc_edit.setPlaceholderText("Вставьте названия частей по порядку — по одному в строке…")
        tl.addWidget(self.toc_edit, 1)

        self.manual_status = label("", "muted", True)
        tl.addWidget(self.manual_status)
        tl.addLayout(row(
            None,
            button("Сопоставить с ИИ", self._manual_ai_match, "sparkle"),
            button("Найти в библиотеке", self._manual_local_match, "search", "primary"),
        ))
        self.tabs.addTab(tab, "Вручную / по ссылке")

    # --- Auto Verification Execution ---
    def start_auto_search(self):
        if self.worker or not self.queued_items:
            return
        self.error_banner.hide()
        self.busy_label.setText(f"Автоматический поиск по каталогам (0/{len(self.queued_items)})…")
        self.busy_bar.setRange(0, len(self.queued_items) + 1)
        self.busy_bar.setValue(0)
        self.busy_stop.setEnabled(True)
        self.busy_row.show()
        self.btn_recheck.setEnabled(False)
        self.btn_apply.setEnabled(False)
        for b in (self.btn_ai_agy, self.btn_ai_codex, self.btn_ai_unsloth, self.btn_ai_local):
            b.setEnabled(False)

        db_path = self.store.path if self.store else None
        self.worker = _VerifyWorker(db_path, self.queued_items, self.config.get("exhentai_cookies"))
        self.worker.progress.connect(self._on_verify_progress)
        self.worker.done.connect(self._on_verify_done)
        self.worker.start()

    def _on_verify_progress(self, n, total, msg):
        self.busy_bar.setRange(0, max(1, total))
        self.busy_bar.setValue(n)
        self.busy_label.setText(msg)

    def _stop_verify(self):
        if self.worker:
            self.worker.requestInterruption()
            self.busy_stop.setEnabled(False)
            self.busy_label.setText("Остановка поиска…")

    def _on_verify_done(self, report, err):
        w, self.worker = self.worker, None
        if w:
            w.deleteLater()
        self.busy_row.hide()
        self.btn_recheck.setEnabled(True)
        for b in (self.btn_ai_agy, self.btn_ai_codex, self.btn_ai_unsloth, self.btn_ai_local):
            b.setEnabled(True)
        if err:
            self.error_banner.setText(err)
            self.error_banner.show()
            if self.report is None:
                self._populate_report(analyze_order_evidence(self.queued_items, {}))
            else:
                self.btn_apply.setEnabled(True)
            return
        self._populate_report(report)

    def _populate_report(self, report: OrderReport):
        self.report = report
        self.summary_label.setText(report.summary)
        self.btn_apply.setEnabled(bool(report.recommended_uids))

        # Populate source switcher
        self.source_combo.blockSignals(True)
        self.source_combo.clear()
        self.source_combo.addItem("Итоговый порядок (сверка всех сайтов)", "consensus")
        for so in report.source_orders:
            tag = "официальный" if so.official else "даты загрузки"
            self.source_combo.addItem(
                f"{so.label} — {len(so.ordered_uids)} из {len(report.items)} ({tag})",
                so.source_id,
            )
        self.source_combo.blockSignals(False)

        # Populate warnings
        self.warn_list.clear()
        if report.warnings:
            n_conf = sum(1 for w in report.warnings if w.severity == "conflict")
            if n_conf:
                self.warn_heading.setText(f"Внимание: найдено расхождений между сайтами ({n_conf}) и заметок ({len(report.warnings)})")
            else:
                self.warn_heading.setText(f"Предупреждения и заметки ({len(report.warnings)})")
            for w in report.warnings:
                prefix = "[КОНФЛИКТ] " if w.severity == "conflict" else ("[Внимание] " if w.severity == "warning" else "[Инфо] ")
                cell = QListWidgetItem(f"{prefix}{w.title}\n{w.detail}")
                cell.setData(Qt.UserRole, list(w.uids))
                if w.severity == "conflict":
                    cell.setForeground(QBrush(QColor("#ff9b85")))
                elif w.severity == "warning":
                    cell.setForeground(QBrush(QColor(GOLD)))
                else:
                    cell.setForeground(QBrush(QColor(MUTED)))
                self.warn_list.addItem(cell)
            self.warn_card.show()
        else:
            self.warn_card.hide()

        self._refresh_table()

    def _refresh_table(self, *_):
        if not self.report:
            return
        src_id = self.source_combo.currentData() or "consensus"
        ordered = self.report.ordered_items(src_id)
        conflict_uids = self.report.conflict_uids()
        self.table.setRowCount(len(ordered))
        for r, it in enumerate(ordered):
            ev = self.report.evidence.get(it.uid)
            num_cell = QTableWidgetItem(f"{r + 1:02d}")
            num_cell.setTextAlignment(Qt.AlignCenter)
            num_cell.setData(Qt.UserRole, it.uid)
            self.table.setItem(r, 0, num_cell)

            folder_cell = QTableWidgetItem(Path(it.path).name)
            folder_cell.setToolTip(it.path)
            self.table.setItem(r, 1, folder_cell)

            if ev:
                ser_txt = " · ".join(p for p in (ev.series_name, ev.title_jp) if p)
                ser_cell = QTableWidgetItem(ser_txt or "—")
                ser_cell.setToolTip(ser_txt)
                self.table.setItem(r, 2, ser_cell)

                off_parts = []
                if "dlsite_series" in ev.findings:
                    f = ev.findings["dlsite_series"]
                    off_parts.append(f"DL #{f.position} · {f.date}" if f.date else f"DL #{f.position}")
                elif "dlsite" in ev.findings:
                    f = ev.findings["dlsite"]
                    off_parts.append(f"DL {f.date or f.rj_code}")
                if ev.event_label:
                    off_parts.append(ev.event_label if off_parts else (f"{ev.event_label} ({ev.event_date})" if ev.event_date else ev.event_label))
                for sid in ("anilist", "mangaupdates", "bookwalker"):
                    if sid in ev.findings and ev.findings[sid].date:
                        off_parts.append(f"{ev.findings[sid].source_label.split(' ')[0]} {ev.findings[sid].date}")
                off_txt = " · ".join(off_parts) or "—"
                off_cell = QTableWidgetItem(off_txt)
                off_cell.setToolTip(off_txt)
                self.table.setItem(r, 3, off_cell)

                other_parts = []
                for sid, short_name in (("exhentai", "ExH"), ("ehentai", "EH"), ("chaika", "Chaika")):
                    if sid in ev.findings and ev.findings[sid].date:
                        other_parts.append(f"{short_name} {ev.findings[sid].date}")
                self.table.setItem(r, 4, QTableWidgetItem(" · ".join(other_parts) or "—"))

                if it.uid in conflict_uids:
                    st_cell = QTableWidgetItem("! Расхождение")
                    st_cell.setForeground(QBrush(QColor("#ff9b85")))
                elif ev.best_official_date()[0]:
                    st_cell = QTableWidgetItem("Официально")
                    st_cell.setForeground(QBrush(QColor(MINT)))
                elif ev.best_any_date()[0]:
                    st_cell = QTableWidgetItem("По загрузке")
                    st_cell.setForeground(QBrush(QColor(GOLD)))
                else:
                    st_cell = QTableWidgetItem("Не найдено")
                    st_cell.setForeground(QBrush(QColor(MUTED)))
                self.table.setItem(r, 5, st_cell)

                if it.uid in conflict_uids:
                    tint = QBrush(QColor("#2c2020"))
                    for c in range(6):
                        cell = self.table.item(r, c)
                        if cell:
                            cell.setBackground(tint)

    def _highlight_warning_rows(self, row_idx):
        if row_idx < 0:
            return
        uids = set(self.warn_list.item(row_idx).data(Qt.UserRole) or [])
        if not uids:
            return
        self.table.clearSelection()
        first_row = -1
        for r in range(self.table.rowCount()):
            cell = self.table.item(r, 0)
            if cell and cell.data(Qt.UserRole) in uids:
                self.table.selectRow(r)
                if first_row < 0:
                    first_row = r
        if first_row >= 0:
            self.table.scrollToItem(self.table.item(first_row, 0))

    def _apply_current_order(self):
        if not self.report:
            return
        src_id = self.source_combo.currentData() or "consensus"
        ordered = self.report.ordered_items(src_id)
        self.outcome = {
            "action": "apply_order",
            "items": ordered,
            "title": self.report.series_title or self.initial_title,
            "author": self.report.author or self.initial_author,
        }
        self.accept()

    def _handoff_to_ai(self, provider=None, *, auto_run=False):
        self.outcome = {
            "action": "ai_verify",
            "report": self.report,
            "provider": provider,
            "auto_run": auto_run,
        }
        self.accept()

    # --- Tab 3 manual URL / paste actions ---
    def _fetch_url(self):
        url = self.url_edit.text().strip()
        if not url or self.url_worker:
            return
        self.btn_fetch_url.setEnabled(False)
        self.manual_status.setText("Загрузка списка серии…")
        self.url_worker = _UrlWorker(url)
        self.url_worker.done.connect(self._on_url_done)
        self.url_worker.start()

    def _on_url_done(self, res, err):
        w, self.url_worker = self.url_worker, None
        if w:
            w.deleteLater()
        self.btn_fetch_url.setEnabled(True)
        if err:
            self.manual_status.setText(err)
            return
        if res.title and not self.manual_title.text().strip():
            self.manual_title.setText(res.title)
        if res.author and not self.manual_author.text().strip():
            self.manual_author.setText(res.author)
        self.toc_edit.setPlainText("\n".join(f"{i}. {t}" for i, t in enumerate(res.titles, 1)))
        self.manual_status.setText(f"Загружено позиций: {len(res.titles)} ({res.source}).")

    def _manual_local_match(self):
        titles = parse_flexible_toc(self.toc_edit.toPlainText())
        if not titles:
            dialogs.message(self, "Список пуст", "Вставьте хотя бы одно название части.")
            return
        author = self.manual_author.text().strip()
        rows = match_toc_to_items(titles, self.library_items, author_hint=author)
        matched, seen = [], set()
        for candidates in rows:
            for it in candidates:
                if it.uid not in seen:
                    seen.add(it.uid)
                    matched.append(it)
                    break
        if not matched:
            self.manual_status.setText(
                "Совпадений по точному названию не нашлось — нажмите «Сопоставить с ИИ»."
            )
            return
        self.outcome = {
            "action": "load_builder",
            "title": self.manual_title.text().strip() or titles[0],
            "author": author,
            "items": matched,
        }
        self.accept()

    def _manual_ai_match(self):
        titles = parse_flexible_toc(self.toc_edit.toPlainText())
        if len(titles) < 2:
            dialogs.message(self, "Нужен список частей", "Вставьте хотя бы два названия для сверки с ИИ.")
            return
        self.outcome = {
            "action": "ai_match",
            "title": self.manual_title.text().strip() or titles[0],
            "author": self.manual_author.text().strip(),
            "titles": titles,
            "source": self.url_edit.text().strip() or "Вставленный список",
        }
        self.accept()

    def closeEvent(self, event):
        for w in (self.worker, self.url_worker):
            if w:
                w.requestInterruption()
                w.wait(1500)
        super().closeEvent(event)
