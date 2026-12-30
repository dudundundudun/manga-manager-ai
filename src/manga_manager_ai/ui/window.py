"""Minimalist 3-tab Main Window for Manga Manager AI."""
from collections import Counter
from dataclasses import replace
from pathlib import Path
import time
import traceback

from PySide6.QtCore import QEvent, QSize, QStandardPaths, Qt, QThread, QTimer, Signal
from PySide6.QtWidgets import (QDialog, QFileDialog, QFormLayout, QHBoxLayout, QLineEdit,
                               QMainWindow, QProgressBar, QSizePolicy, QStackedWidget, QVBoxLayout)

from .. import VERSION, PREVIEW, diagnostics as diag
from ..core.authors import (aliases_for_author, apply_effective_items, build_author_display_map,
                            find_duplicate_author_candidates, merge_authors_in_store,
                            resolve_author_alias, unmerge_author_aliases)
from ..core.builder import archive_path, make_plan, publish, recover, rollback_plan
from ..core.fileops import FileOpError, move_to_trash, rename_path_on_disk, reveal_in_explorer
from ..core.parser import canonical_author_key, clean_number, key, parse
from ..core.planner import (CATALOG_AUTHOR_FOLDER, catalog_destination, custom_series,
                            group, human_size, safe_name)
from ..core.relations import apply_proposal
from ..core.research import available, investigate
from ..core.scanner import Cancelled, scan, validate_dirs
from ..core import wiki
from ..demo import create_demo
from ..storage import Store
from . import dialogs, research
from .ai_dialog import AIDialog
from .ai_identify_dialog import AIIdentifyDialog
from .author_dialogs import (DuplicateAuthorsDialog, LibraryAuthorSuggestionsDialog,
                             MergeAuthorsDialog, PickMergeTargetDialog, UnmergeAuthorDialog)
from .builder_view import BuilderView
from .external_ai_dialog import ExternalAIDialog
from .graph_view import GraphView
from .library_view import LibraryView
from .online_dialog import OnlineDialog
from .order_dialog import OrderVerifyDialog
from .ready_view import ReadyView
from .settings_dialog import open_settings
from .style import button, icon, label, panel, row

DEFAULT_CONFIG = {
    "sources": [],
    "target": "",
    "archive": "",
    "catalog_layout": CATALOG_AUTHOR_FOLDER,
    "page_digits": 3,
}


class Task(QThread):
    status = Signal(int, int, str)
    tick = Signal()

    def __init__(self, path, operation, token, title):
        super().__init__()
        self.token = token
        self.title = title
        self.path = path
        self.operation = operation
        self.error = self.result = None
        self.last = 0
        self.last_tick = 0

    def check(self):
        if self.isInterruptionRequested():
            raise Cancelled()

    def progress(self, n, total, msg):
        now = time.monotonic()
        if now - self.last > 0.08 or n == total:
            self.status.emit(n, total, msg)
            self.last = now

    def notify_saved(self, *_):
        now = time.monotonic()
        if now - self.last_tick > 2.5:
            self.last_tick = now
            self.tick.emit()

    def run(self):
        with diag.operation(self.token):
            start = time.monotonic()
            diag.log.info("Начало задачи | %s", self.title)
            try:
                store = Store(self.path)
                try:
                    self.result = self.operation(store, self.progress, self.check)
                finally:
                    store.close()
            except Cancelled:
                self.error = ("Операция отменена", "")
                diag.log.info("Задача отменена")
            except Exception as exc:
                diag.fault("Ошибка фоновой задачи", exc)
                self.error = (str(exc), traceback.format_exc())
            finally:
                diag.log.info("Конец задачи | ok=%s duration_ms=%d", not self.error,
                              (time.monotonic() - start) * 1000)


def _simple_edit_dialog(parent, item):
    """Minimal, plain-Russian metadata editor for a single folder/archive."""
    d = QDialog(parent)
    d.setWindowTitle("Изменить данные")
    d.setMinimumWidth(480)
    layout = QVBoxLayout(d)
    layout.setContentsMargins(20, 18, 20, 18)
    layout.setSpacing(12)
    layout.addWidget(label("Изменить данные", "headline"))
    path_lbl = label(Path(item.path).name, "muted", True)
    path_lbl.setToolTip(item.path)
    layout.addWidget(path_lbl)

    meta = parent.store.get_work_meta(item.uid) if getattr(parent, "store", None) else {}
    form = QFormLayout()
    form.setSpacing(10)
    title = QLineEdit(item.title)
    author = QLineEdit(item.author)
    title_jp = QLineEdit(meta.get("title_jp", ""))
    title_jp.setPlaceholderText("Оригинальное японское название (необязательно)")
    number = QLineEdit(item.number)
    lang = QLineEdit(item.lang)
    tags_edit = QLineEdit(meta.get("tags", ""))
    tags_edit.setPlaceholderText("Через запятую, например: full color, романтика, фэнтези")
    release_date = QLineEdit(meta.get("release_date", ""))
    release_date.setPlaceholderText("Например: 2025-06-30")
    source_url = QLineEdit(meta.get("source_url", ""))
    source_url.setPlaceholderText("Ссылка на DLsite / E-Hentai / Kobo")
    note = QLineEdit(meta.get("note", ""))
    note.setPlaceholderText("Ваша заметка по этой манге")
    form.addRow("Название", title)
    form.addRow("Автор", author)
    form.addRow("Японское название", title_jp)
    form.addRow("Номер главы", number)
    form.addRow("Язык (RU, EN, JP)", lang)
    form.addRow("Теги", tags_edit)
    form.addRow("Дата выхода", release_date)
    form.addRow("Источник (ссылка)", source_url)
    form.addRow("Заметка", note)
    layout.addLayout(form)

    def save():
        num = clean_number(number.text())
        if not key(title.text()) or (number.text().strip() and not num):
            dialogs.message(d, "Проверьте поля", "Укажите название (и корректный номер, например 1 или 2.5).")
            return
        fields = dict(
            title=title.text().strip(),
            author=author.text().strip(),
            number=num,
            volume=item.volume,
            lang=lang.text().strip().upper(),
            translator=item.translator,
            marker="" if num else item.marker,
        )
        parent.store.decide("edit", item.uid, {"digest": item.digest, "fields": fields}, item.path)
        parent.store.save_work_meta(
            item.uid,
            title_jp=title_jp.text(),
            release_date=release_date.text(),
            source_url=source_url.text(),
            note=note.text(),
            tags=tags_edit.text(),
        )
        d.accept()

    layout.addLayout(row(None, button("Отмена", d.reject), button("Сохранить", save, "check", "primary")))
    return d.exec() == QDialog.Accepted


class Window(QMainWindow):
    def __init__(self, home, preview=False):
        super().__init__()
        self.home = Path(home)
        self.preview = preview
        self.demo = False
        self._closing = False
        self.store = self.worker = self.bg_worker = None
        self._bg_hide_timer = QTimer(self)
        self._bg_hide_timer.setSingleShot(True)
        self._bg_hide_timer.timeout.connect(lambda: self.bg_bar_wrap.hide())
        self.config = dict(DEFAULT_CONFIG)
        self.items = []
        self.series = []
        self.decisions = {}
        self.issues = []

        self.setWindowTitle("Manga Manager AI")
        self.setWindowIcon(icon("logo"))
        self.resize(1220, 820)
        self.setMinimumSize(940, 640)

        root, layout = panel("base", spacing=0)
        self.setCentralWidget(root)

        # --- Minimalist Top Bar ---
        self.top, bar = panel("top", 12, 0, True)
        bar.setContentsMargins(20, 11, 20, 11)
        logo = label()
        logo.setPixmap(icon("logo").pixmap(QSize(32, 32)))
        bar.addWidget(logo)
        bar.addWidget(label("Manga Manager AI", "brand"))
        self.demo_badge = label("Демо", "tag")
        self.demo_badge.hide()
        bar.addWidget(self.demo_badge)
        bar.addStretch(1)

        # Center 4-tab segmented switcher (Библиотека | Связи | Сборка | Готовые)
        nav_box, nav_l = panel("pillbar", 4, 3, horizontal=True)
        self.nav_library = button("Библиотека", lambda: self.switch_tab(0), role="nav")
        self.nav_graph = button("Связи", lambda: self.switch_tab(1), role="nav")
        self.nav_builder = button("Сборка", lambda: self.switch_tab(2), role="nav")
        self.nav_ready = button("Готовые", lambda: self.switch_tab(3), role="nav")
        self.nav_buttons = [self.nav_library, self.nav_graph, self.nav_builder, self.nav_ready]
        for b in self.nav_buttons:
            nav_l.addWidget(b)
        self.nav_box = nav_box
        bar.addWidget(nav_box)
        bar.addStretch(1)

        self.scan_btn = button("Обновить", self.start_scan, "scan", "flat", "Просканировать папки заново")
        self.settings_btn = button("Настройки", self.open_settings_dialog, "settings", "flat")
        bar.addWidget(self.scan_btn)
        bar.addWidget(self.settings_btn)
        layout.addWidget(self.top)

        # --- Main Content Stack (0=Welcome, 1=Library, 2=Graph, 3=Builder, 4=Ready) ---
        self.stack = QStackedWidget()
        layout.addWidget(self.stack, 1)

        self.welcome_page = self._build_welcome()
        self.library_view = LibraryView(self)
        self.graph_view = GraphView(self)
        self.builder_view = BuilderView(self)
        self.ready_view = ReadyView(self)
        self._active_proposal_id = None

        self.stack.addWidget(self.welcome_page)   # index 0
        self.stack.addWidget(self.library_view)   # index 1 -> tab 0
        self.stack.addWidget(self.graph_view)     # index 2 -> tab 1
        self.stack.addWidget(self.builder_view)   # index 3 -> tab 2
        self.stack.addWidget(self.ready_view)     # index 4 -> tab 3

        # Connect signals
        self.library_view.send_to_builder.connect(self._on_send_to_builder)
        self.library_view.request_edit.connect(self._on_edit_item)
        self.library_view.request_online_lookup.connect(self._on_online_lookup)
        self.library_view.request_auto_identify_items.connect(self._on_auto_identify_items)
        self.library_view.request_ai_identify_items.connect(self._on_ai_identify_items)
        self.library_view.request_batch_identify.connect(self._on_batch_identify)
        self.library_view.request_batch_tags.connect(self._on_batch_tags)
        self.library_view.request_rename_item.connect(self._on_rename_item)
        self.library_view.request_delete_items.connect(self._on_delete_items)
        self.library_view.request_reveal_item.connect(self._on_reveal_item)
        self.library_view.request_rename_author.connect(self._on_rename_author)
        self.library_view.request_merge_authors.connect(self._on_merge_authors)
        self.library_view.request_pick_merge_target.connect(self._on_pick_merge_target)
        self.library_view.request_find_duplicate_authors.connect(self._on_find_duplicate_authors)
        self.library_view.request_unmerge_author.connect(self._on_unmerge_author)
        self.library_view.request_assign_library_authors.connect(self._on_assign_library_authors)
        self.library_view.request_open_library_suggestions.connect(self._on_open_library_suggestions)
        self.library_view.request_open_author_graph.connect(self._on_open_author_graph)
        self.library_view.request_open_item_graph.connect(self._on_open_item_graph)

        self.graph_view.send_chain_to_builder.connect(self._on_graph_to_builder)
        self.graph_view.open_external_ai.connect(self._on_open_external_ai)
        self.graph_view.edge_added.connect(self._on_edge_added)
        self.graph_view.edge_deleted.connect(self._on_edge_deleted)
        self.graph_view.missing_added.connect(self._on_missing_added)
        self.graph_view.missing_deleted.connect(self._on_missing_deleted)
        self.graph_view.proposal_accepted.connect(self._on_proposal_accepted)
        self.graph_view.proposal_rejected.connect(self._on_proposal_rejected)
        self.graph_view.request_edit_item.connect(self._on_edit_item)
        self.graph_view.request_online_lookup.connect(self._on_online_lookup)
        self.graph_view.request_rename_item.connect(self._on_rename_item)
        self.graph_view.request_delete_items.connect(self._on_delete_items)
        self.graph_view.request_reveal_item.connect(self._on_reveal_item)

        self.builder_view.build_requested.connect(self._on_build_requested)
        self.builder_view.queue_changed.connect(self._on_queue_changed)
        self.builder_view.online_requested.connect(self._on_builder_online)
        self.builder_view.ai_requested.connect(self._on_builder_ai)
        self.builder_view.external_drop.connect(self._on_external_drop)
        self.builder_view.choose_target_requested.connect(self._choose_target_dir)
        self.builder_view.reveal_item_requested.connect(self._on_reveal_item)
        self.builder_view.open_relations_requested.connect(self._on_open_item_graph)
        self.builder_view.mcp_proposal_open.connect(self._on_open_builder_mcp_proposal)
        self.builder_view.mcp_proposal_dismiss.connect(self._on_dismiss_builder_mcp_proposal)

        self.ready_view.edit_plan_requested.connect(self._on_edit_ready_plan)
        self.ready_view.rollback_requested.connect(self._on_rollback_plan)
        self.ready_view.forget_requested.connect(self._on_forget_plan)
        self.ready_view.delete_plan_requested.connect(self._on_delete_ready_plan)
        self.ready_view.reveal_plan_requested.connect(self._on_reveal_plan)
        self.ready_view.open_relations_requested.connect(self._on_open_plan_graph)

        # --- Non-blocking Background Online Lookup Bar (UI stays 100% interactive!) ---
        self.bg_bar_wrap, bgl = panel("bar", 10, horizontal=True)
        bgl.setContentsMargins(20, 7, 20, 7)
        self.bg_label = label("", "tiny")
        self.bg_label.setMinimumWidth(80)
        self.bg_label.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Preferred)
        self.bg_progress = QProgressBar()
        self.bg_progress.setTextVisible(False)
        self.bg_progress.setFixedWidth(180)
        self.bg_stop_btn = button("Остановить", self.cancel_background_task, "close", "mini")
        bgl.addWidget(self.bg_label, 1)
        bgl.addWidget(self.bg_progress)
        bgl.addWidget(self.bg_stop_btn)
        self.bg_bar_wrap.hide()
        layout.addWidget(self.bg_bar_wrap)

        # --- Auto-hiding Slim Progress Bar (for scan & disk build) ---
        self.progress_bar_wrap, pl = panel("bar", 10, horizontal=True)
        pl.setContentsMargins(20, 7, 20, 7)
        self.status_label = label("", "tiny")
        self.status_label.setMinimumWidth(80)
        self.status_label.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Preferred)
        self.progress = QProgressBar()
        self.progress.setTextVisible(False)
        self.progress.setFixedWidth(220)
        self.cancel_btn = button("Отменить", self.cancel_task, "close", "mini")
        pl.addWidget(self.status_label, 1)
        pl.addWidget(self.progress)
        pl.addWidget(self.cancel_btn)
        self.progress_bar_wrap.hide()
        layout.addWidget(self.progress_bar_wrap)

        self.active_tab = 0
        self.open_profile(False)

    def _build_welcome(self):
        page, layout = panel(margin=24)
        card, cl = panel("card", 16, 36)
        card.setMaximumWidth(520)
        logo = label()
        logo.setPixmap(icon("logo").pixmap(QSize(56, 56)))
        cl.addWidget(logo)
        cl.addWidget(label("Соберите мангу в общий каталог", "headline"))
        cl.addWidget(label(
            "Укажите папку, где лежат ваши разрозненные главы или архивы. "
            "Программа покажет их с обложками, поможет сложить истории по порядку "
            "и аккуратно пронумерует страницы 001… до конца. Оригиналы останутся на месте.",
            "muted", True,
        ))
        cl.addSpacing(6)
        cl.addLayout(row(
            button("Выбрать папку с мангой", self.first_source, "folder", "primary"),
            button("Попробовать демо", self.switch_demo, "book", "flat"),
            None,
        ))
        layout.addWidget(card, 0, Qt.AlignCenter)
        return page

    def switch_tab(self, tab_index):
        self.active_tab = tab_index
        if not self.config.get("sources") and not self.demo:
            self.stack.setCurrentIndex(0)
        else:
            self.stack.setCurrentIndex(tab_index + 1)
        for i, btn in enumerate(self.nav_buttons):
            btn.setProperty("active", i == tab_index)
            btn.style().unpolish(btn)
            btn.style().polish(btn)

    def open_profile(self, demo):
        diag.log.info("Открытие профиля | demo=%s", demo)
        if self.bg_worker:
            self.bg_worker.requestInterruption()
            self.bg_worker.wait(2500)
            self.bg_worker = None
            self.bg_bar_wrap.hide()
        if self.store:
            store, self.store = self.store, None
            store.close()
        self.demo = demo
        db_dir = self.home / "demo" / "config" if demo else self.home
        self.store = Store(db_dir / "manga_manager_ai.db")
        saved_cfg = self.store.get("config", {})
        self.config = dict(DEFAULT_CONFIG, **saved_cfg)
        self.demo_badge.setVisible(demo)
        self.items = []
        self.series = []
        self.issues = []
        self.builder_view.clear_queue()
        if not self.preview:
            notes = recover(self.store)
            if notes:
                dialogs.message(self, "Восстановление незавершённой сборки", "\n".join(notes))
        self.refresh()
        if self.config.get("sources") or demo:
            self.start_scan()

    def switch_demo(self):
        self.open_profile(not self.demo)

    def _default_browse_dir(self, *, for_target=False):
        if for_target:
            target = self.config.get("target", "")
            if target and Path(target).is_dir():
                return target
            for src in self.config.get("sources", []):
                parent = Path(src).parent
                if parent.is_dir():
                    return str(parent)
        else:
            for src in reversed(self.config.get("sources", [])):
                parent = Path(src).parent
                if parent.is_dir():
                    return str(parent)
        docs = QStandardPaths.writableLocation(QStandardPaths.DocumentsLocation)
        if docs and Path(docs).is_dir():
            return docs
        return str(Path.home())

    def first_source(self):
        if self.demo:
            self.open_profile(False)
            if self.worker:
                return
        path = QFileDialog.getExistingDirectory(
            self, "Выберите папку с мангой", self._default_browse_dir(for_target=False)
        )
        if path:
            roots, _ = validate_dirs([path], app_dir=self.home)
            self.config["sources"] = list(map(str, roots))
            self.store.set("config", self.config)
            self.start_scan()

    def open_settings_dialog(self):
        res = open_settings(self, self.config, self.home)
        if not res:
            return
        if res.get("__toggle_demo__"):
            self.switch_demo()
            return
        sources_changed = res.get("sources") != self.config.get("sources")
        self.config.update(res)
        self.store.set("config", self.config)
        self.refresh()
        if sources_changed:
            self.start_scan()

    def _choose_target_dir(self):
        path = QFileDialog.getExistingDirectory(
            self,
            "Выберите папку для общего каталога (один раз)",
            self._default_browse_dir(for_target=True),
        )
        if not path:
            return None
        try:
            _, target = validate_dirs(self.config.get("sources", []), path, self.store.path.parent)
        except (ValueError, OSError) as exc:
            dialogs.message(self, "Проверьте папку", str(exc))
            return None
        self.config["target"] = str(target)
        self.store.set("config", self.config)
        self.refresh()
        return target

    # --- Background worker execution ---
    def run_task(self, title, action, callback, token=None):
        if self.worker:
            return
        self.top.setEnabled(False)
        self.stack.setEnabled(False)
        self.status_label.setText(title)
        self.progress.setRange(0, 0)
        self.cancel_btn.setEnabled(True)
        self.progress_bar_wrap.show()
        self.worker = Task(self.store.path, action, token or diag.new_id(), title)
        self.worker.status.connect(self._on_progress)
        self.worker.finished.connect(lambda: self._on_finish(callback))
        self.worker.start()

    def _on_progress(self, n, total, msg):
        self.progress.setRange(0, total)
        self.progress.setValue(n)
        self.status_label.setText(f"{msg}  ·  {n} / {total}" if total else msg)
        if msg.startswith("Публикация"):
            self.cancel_btn.setEnabled(False)

    def _on_finish(self, callback):
        worker, self.worker = self.worker, None
        worker.deleteLater()
        if self._closing or not self.store or self.store.closed:
            return
        self.top.setEnabled(True)
        self.stack.setEnabled(True)
        self.progress_bar_wrap.hide()
        if worker.error:
            if worker.error[1]:
                dialogs.message(self, "Не удалось завершить действие",
                                worker.error[0], details=worker.error[1])
            return
        callback(worker.result)

    def cancel_task(self):
        if self.worker:
            self.worker.requestInterruption()
            self.cancel_btn.setEnabled(False)
            self.status_label.setText("Отмена…")

    # --- Non-blocking Background Online Worker (never freezes UI!) ---
    def run_background_task(self, title, action, done_label="Фоновый поиск завершён"):
        if self.bg_worker:
            dialogs.message(
                self,
                "Фоновый поиск уже запущен",
                "Дождитесь завершения текущего поиска или нажмите «Остановить» на нижней полосе.",
            )
            return
        self._bg_hide_timer.stop()
        self.bg_label.setObjectName("tiny")
        self.bg_label.style().unpolish(self.bg_label)
        self.bg_label.style().polish(self.bg_label)
        self.bg_label.setText(title)
        self.bg_progress.setRange(0, 0)
        self.bg_progress.show()
        self.bg_stop_btn.setText("Остановить")
        self.bg_stop_btn.setEnabled(True)
        self.bg_bar_wrap.show()

        worker = Task(self.store.path, lambda store, progress, check: action(store, progress, check, worker.notify_saved),
                      diag.new_id(), title)
        self.bg_worker = worker
        worker.status.connect(self._on_bg_progress)
        worker.tick.connect(self._soft_refresh_metadata)
        worker.finished.connect(lambda: self._on_bg_finish(done_label))
        worker.start()

    def _on_bg_progress(self, n, total, msg):
        self.bg_progress.setRange(0, total)
        self.bg_progress.setValue(n)
        self.bg_label.setText(f"В фоне: {msg}" if msg else f"В фоне: {n} / {total}")

    def _soft_refresh_metadata(self):
        if self._closing or not self.store or self.store.closed:
            return
        self.decisions = self.store.decisions()
        active = self.store.active()
        effective = self._effective_items()
        ready_paths = {src["path"] for plan in active.values() for src in plan.get("inputs", [])}
        ready_uids = {it.uid for it in effective if it.path in ready_paths}
        work_meta = self.store.all_work_meta()
        self.library_view.set_data(effective, ready_uids, work_meta, alias_counts=self._alias_counts())

    def _on_bg_finish(self, done_label):
        worker, self.bg_worker = self.bg_worker, None
        if worker:
            worker.deleteLater()
        if self._closing or not self.store or self.store.closed:
            return
        self.refresh()
        self.bg_progress.hide()
        self.bg_stop_btn.setText("Скрыть")
        self.bg_stop_btn.setEnabled(True)
        suggestions = []
        if worker and worker.error:
            err_msg, details = worker.error
            if details:
                self.bg_label.setObjectName("warning")
                self.bg_label.setText(f"{done_label} прерван: {err_msg.splitlines()[0]}")
            else:
                self.bg_label.setObjectName("tiny")
                self.bg_label.setText("Фоновый поиск остановлен — всё найденное до остановки сохранено в базе.")
        else:
            res = (worker.result if worker else None) or {}
            found = res.get("found", 0)
            skipped = res.get("skipped", 0)
            suggestions = list(res.get("author_suggestions") or [])
            self.bg_label.setObjectName("good")
            self.bg_label.setText(f"{done_label} · Обновлено в базе: {found}  ·  Не нашлось: {skipped}")
            self._bg_hide_timer.start(9000)
        self.bg_label.style().unpolish(self.bg_label)
        self.bg_label.style().polish(self.bg_label)
        self.bg_bar_wrap.show()
        if suggestions:
            self._offer_author_replacements(suggestions)

    def _offer_author_replacements(self, suggestions):
        by_uid = {it.uid: it for it in self._effective_items()}
        valid = [s for s in suggestions if s.get("uid") in by_uid]
        if not valid:
            return
        if len(valid) == 1:
            s = valid[0]
            heading = f"Заменить автора для «{s['title'][:48]}»?"
            body = (
                f"Сейчас указан: {s['current_author']}\n"
                f"Найдено в сети ({s.get('source') or 'каталог'}): {s['found_author']}\n\n"
                "Заменить автора на найденного? (Теги и японское название уже сохранены.)"
            )
        else:
            lines = [
                f"• {s['title'][:36]}: {s['current_author']} → {s['found_author']}"
                for s in valid[:6]
            ]
            if len(valid) > 6:
                lines.append(f"… и ещё {len(valid) - 6}")
            heading = f"Найдены другие авторы в сети ({len(valid)})"
            body = "\n".join(lines) + "\n\nЗаменить текущих авторов на найденных?"
        if not dialogs.message(self, heading, body, ask=True):
            return
        raw_by_uid = {it.uid: it for it in self.items}
        for s in valid:
            eff = by_uid[s["uid"]]
            raw = raw_by_uid.get(s["uid"], eff)
            fields = dict(
                title=eff.title,
                author=s["found_author"],
                number=eff.number,
                volume=eff.volume,
                lang=eff.lang,
                translator=eff.translator,
                marker=eff.marker,
            )
            self.store.decide("edit", eff.uid, {"digest": raw.digest, "fields": fields}, raw.path)
        self.refresh()

    def cancel_background_task(self):
        if self.bg_worker:
            self.bg_worker.requestInterruption()
            self.bg_stop_btn.setEnabled(False)
            self.bg_label.setText("Остановка фонового поиска…")
        else:
            self._bg_hide_timer.stop()
            self.bg_bar_wrap.hide()

    # --- Scanning (Fast by default!) ---
    def start_scan(self):
        if self.worker:
            return
        if not self.config.get("sources") and not self.demo:
            self.first_source()
            return
        cfg = dict(self.config)
        demo = self.demo
        home = self.home

        def perform(store, progress, check):
            if demo:
                demo_cfg = create_demo(home / "demo")
                merged = {**DEFAULT_CONFIG, **demo_cfg, "archive": ""}
                store.set("config", merged)
                use_cfg = merged
            else:
                use_cfg = cfg
            result = scan(use_cfg["sources"], use_cfg.get("target") or None,
                          store.items(), progress, check, store.path.parent, fast=True)
            store.save_scan(result, check)
            return result, use_cfg

        self.run_task("Сканирование библиотеки…", perform, self._on_scanned)

    def _on_scanned(self, value):
        result, self.config = value
        self.items = result.items
        self.issues = result.errors
        self.refresh()
        if self.active_tab == 0:
            self.switch_tab(0)

    def _effective_items(self):
        """Apply user manual edits & chained author aliases to scanned items for display."""
        return apply_effective_items(self.items, self.decisions)

    def _alias_counts(self) -> dict[str, int]:
        counts = Counter()
        for (kind, subj), val in self.decisions.items():
            if kind != "alias" or not val:
                continue
            resolved = resolve_author_alias(str(val), self.decisions)
            ak = canonical_author_key(resolved)
            if ak and subj != key(resolved):
                counts[ak] += 1
        return dict(counts)

    def refresh(self):
        self.decisions = self.store.decisions()
        active = self.store.active()
        self.series = group(self.items, self.decisions, active)
        effective = self._effective_items()

        ready_paths = {src["path"] for plan in active.values() for src in plan.get("inputs", [])}
        ready_uids = {it.uid for it in effective if it.path in ready_paths}

        has_sources = bool(self.config.get("sources")) or self.demo
        self.nav_box.setVisible(has_sources)
        self.scan_btn.setVisible(has_sources)

        edges = self.store.list_edges()
        missing_nodes = self.store.list_missing_nodes()
        proposals = self.store.list_proposals()
        work_meta = self.store.all_work_meta()

        self.library_view.set_data(effective, ready_uids, work_meta, alias_counts=self._alias_counts())
        self.graph_view.set_data(effective, self.series, edges, missing_nodes, pending_proposals=len(proposals))
        self.builder_view.set_context(effective, self.series, self.config)
        self._sync_mcp_badges()
        self.ready_view.set_plans(list(active.values()))

        self.nav_ready.setText(f"Готовые · {len(active)}" if active else "Готовые")
        self.switch_tab(self.active_tab)

    def _sync_mcp_badges(self):
        if self._closing or not self.store or self.store.closed:
            return
        proposals = self.store.list_proposals()
        self.nav_graph.setText(f"Связи · {len(proposals)}" if proposals else "Связи")
        b_props = list(self.store.get("builder_proposals") or [])
        self.builder_view.set_mcp_proposal(b_props[0] if b_props else None)

    def changeEvent(self, event):
        super().changeEvent(event)
        if (
            not self._closing
            and event.type() == QEvent.ActivationChange
            and self.isActiveWindow()
            and self.store
            and not self.store.closed
            and not self.worker
        ):
            self._sync_mcp_badges()

    # --- Handlers for Library / Graph / Builder / Ready ---
    def _on_send_to_builder(self, items):
        self.builder_view.load_items(items)
        self.switch_tab(2)

    def _on_graph_to_builder(self, items, title, author):
        self.builder_view.load_items(items, title=title, author=author, replace_queue=True)
        self.switch_tab(2)

    def _on_edge_added(self, src, dst, kind, note):
        self.store.save_edge(src, dst, kind, note, origin="user")
        self.refresh()

    def _on_edge_deleted(self, src, dst, kind):
        self.store.delete_edge(src, dst, kind)
        self.refresh()

    def _on_missing_added(self, node_id, title, author, date, note):
        self.store.save_missing_node(node_id, title, author, date, note)
        self.refresh()

    def _on_missing_deleted(self, node_id):
        self.store.delete_missing_node(node_id)
        self.refresh()

    def _on_open_external_ai(self, visible_items, edges, author_label):
        dlg = ExternalAIDialog(self, self.store, visible_items, self._effective_items(), edges, author_label)
        if dlg.exec() == QDialog.Accepted and dlg.outcome:
            self._active_proposal_id = dlg.outcome.get("proposal_id")
            self.graph_view.show_proposal_preview(dlg.outcome["proposal"])
            self.switch_tab(1)
        else:
            self.refresh()

    def _on_proposal_accepted(self, proposal):
        apply_proposal(self.store, self.items, proposal)
        if self._active_proposal_id:
            self.store.delete_proposal(self._active_proposal_id)
            self._active_proposal_id = None
        self.refresh()

    def _on_proposal_rejected(self):
        self._active_proposal_id = None

    def _on_queue_changed(self, count):
        self.nav_builder.setText(f"Сборка · {count}" if count else "Сборка")
        if not self._closing and self.store and not self.store.closed:
            queued = self.builder_view.queued_items()
            self.store.set("builder_queue", {
                "title": self.builder_view.title_edit.text().strip(),
                "author": self.builder_view.author_edit.text().strip(),
                "uids": [it.uid for it in queued],
            })

    def _on_edit_item(self, item):
        if _simple_edit_dialog(self, item):
            self.refresh()

    def _on_batch_identify(self, items):
        if not items:
            return
        from ..core.online import batch_identify_items, has_exhentai_cookies
        ex_cookies = self.config.get("exhentai_cookies")
        ex_note = ", ExHentai (по вашим cookie)" if has_exhentai_cookies(ex_cookies) else ""
        if not dialogs.message(
            self,
            f"Найти авторов и теги в фоне ({len(items)} папок)?",
            f"Программа проверит каталоги (E-Hentai{ex_note}, Chaika, DLsite, BookWalker JP, "
            "MangaUpdates, MangaDex, AniList + поиск по хэшу обложки) без траты токенов ИИ "
            "и сохранит всё найденное прямо в базу данных.\n\n"
            "Поиск пойдёт в фоне — вы сможете свободно пользоваться программой во время работы.",
            ask=True,
        ):
            return

        existing_map = build_author_display_map(self._effective_items())
        self.run_background_task(
            "Автопоиск авторов и тегов…",
            lambda store, progress, check, on_saved: batch_identify_items(
                items, store, progress, check,
                exhentai_cookies=ex_cookies, on_saved=on_saved,
                existing_author_map=existing_map,
            ),
            done_label="Автопоиск завершён",
        )

    def _on_auto_identify_items(self, items):
        live = [it for it in (items or []) if not it.offline]
        if not live:
            return
        if len(live) > 1:
            self._on_batch_identify(live)
            return
        from ..core.online import batch_identify_items
        ex_cookies = self.config.get("exhentai_cookies")
        existing_map = build_author_display_map(self._effective_items())
        target = live[0]
        self.run_background_task(
            f"Поиск автора в сети: {target.title[:36]}…",
            lambda store, progress, check, on_saved: batch_identify_items(
                [target], store, progress, check,
                delay=0, exhentai_cookies=ex_cookies, on_saved=on_saved,
                existing_author_map=existing_map,
            ),
            done_label="Поиск автора завершён",
        )

    def _on_ai_identify_items(self, items):
        if self.worker:
            return
        live = [it for it in (items or []) if not it.offline]
        if not live:
            return
        effective = self._effective_items()
        existing_map = build_author_display_map(effective)
        dlg = AIIdentifyDialog(self, self.store, live, existing_map)
        if dlg.exec() != QDialog.Accepted or not dlg.accepted_updates:
            return
        raw_by_uid = {it.uid: it for it in self.items}
        for upd in dlg.accepted_updates:
            it = upd["item"]
            raw = raw_by_uid.get(it.uid, it)
            new_title = upd.get("title") or it.title
            fields = dict(
                title=new_title,
                author=upd["author"],
                number=it.number,
                volume=it.volume,
                lang=it.lang,
                translator=it.translator,
                marker=it.marker,
            )
            self.store.decide("edit", it.uid, {"digest": raw.digest, "fields": fields}, raw.path)
            existing_meta = self.store.get_work_meta(it.uid)
            self.store.save_work_meta(
                it.uid,
                title_jp=(existing_meta.get("title_jp") or upd.get("title_jp")) or None,
                release_date=(existing_meta.get("release_date") or upd.get("release_date")) or None,
                source_url=(existing_meta.get("source_url") or upd.get("source_url")) or None,
            )
        self.refresh()

    def _on_batch_tags(self, items, scope_label=""):
        if not items:
            return
        from ..core.online import batch_fetch_tags, has_exhentai_cookies
        ex_cookies = self.config.get("exhentai_cookies")
        ex_note = ", ExHentai (по вашим cookie)" if has_exhentai_cookies(ex_cookies) else ""
        if not dialogs.message(
            self,
            f"Подтянуть теги в фоне ({len(items)} папок)?",
            f"Программа пройдётся по папкам ({scope_label}) и соберёт теги, жанры, "
            f"японские названия и даты с E-Hentai{ex_note}, Chaika, DLsite, AniList, MangaDex и MangaUpdates "
            "без траты токенов ИИ.\n\n"
            "Поиск пойдёт в фоне — окном можно свободно пользоваться, а найденные теги будут появляться автоматически.",
            ask=True,
        ):
            return

        self.run_background_task(
            "Загрузка тегов из сети…",
            lambda store, progress, check, on_saved: batch_fetch_tags(
                items, store, progress, check, exhentai_cookies=ex_cookies, on_saved=on_saved
            ),
            done_label="Загрузка тегов завершена",
        )

    # --- Safe Disk & Context Menu Actions ---
    def _allowed_file_roots(self):
        roots = list(self.config.get("sources", []))
        if self.config.get("target"):
            roots.append(self.config["target"])
        for it in self.items:
            if it.root and it.root not in roots:
                roots.append(it.root)
        return roots

    def _on_reveal_item(self, item):
        if item and not reveal_in_explorer(item.path):
            dialogs.message(self, "Файл не найден", f"Не удалось найти на диске:\n{item.path}")

    def _on_reveal_plan(self, plan):
        if plan and not reveal_in_explorer(plan["dest"]):
            dialogs.message(self, "Папка не найдена", f"Не удалось найти на диске:\n{plan['dest']}")

    def _on_open_author_graph(self, author_key):
        self.graph_view.clear_item_focus()
        self.graph_view.select_author_key(author_key)
        self.switch_tab(1)

    def _on_open_item_graph(self, item):
        if item is None:
            return
        self.graph_view.focus_item(item)
        self.switch_tab(1)

    def _on_open_plan_graph(self, plan):
        if not plan:
            return
        by_path = {it.path: it for it in self._effective_items()}
        for src in plan.get("inputs", []):
            it = by_path.get(src.get("path"))
            if it is not None:
                self._on_open_item_graph(it)
                return
        author = plan.get("author", "")
        if author:
            self._on_open_author_graph(canonical_author_key(author))
        else:
            self.switch_tab(1)

    def _on_rename_item(self, item):
        if self.worker or not item or item.offline:
            return
        cur_path = Path(item.path)
        current_name = cur_path.stem if item.is_archive else cur_path.name
        d = QDialog(self)
        d.setWindowTitle("Переименовать на диске")
        d.setMinimumWidth(480)
        lay = QVBoxLayout(d)
        lay.setContentsMargins(20, 18, 20, 18)
        lay.setSpacing(12)
        lay.addWidget(label("Переименовать на диске", "headline"))
        kind_txt = f"Архив ({cur_path.suffix}) — расширение сохранится автоматически." if item.is_archive else "Папка с мангой на диске."
        lay.addWidget(label(kind_txt, "muted", True))
        name_edit = QLineEdit(current_name)
        name_edit.selectAll()
        lay.addWidget(name_edit)
        lay.addWidget(label("Все сохранённые теги, японское название и связи на графе сохранятся.", "tiny", True))

        def do_rename():
            try:
                new_path = rename_path_on_disk(
                    item.path, name_edit.text(), self._allowed_file_roots(), keep_ext=item.is_archive
                )
            except FileOpError as exc:
                dialogs.message(d, "Не удалось переименовать", str(exc))
                return
            if str(new_path) != item.path:
                new_parsed = parse(new_path.stem if item.is_archive else new_path.name)
                updated = replace(
                    item,
                    path=str(new_path),
                    parsed=new_parsed,
                    title=item.xml.get("Series") or new_parsed.title or new_path.stem,
                    author=item.xml.get("Writer") or new_parsed.author or item.author,
                )
                for idx, orig in enumerate(self.items):
                    if orig.uid == item.uid:
                        self.items[idx] = updated
                        break
                self.store.update_item_snapshot(updated)
            d.accept()

        name_edit.returnPressed.connect(do_rename)
        lay.addLayout(row(None, button("Отмена", d.reject), button("Переименовать", do_rename, "check", "primary")))
        if d.exec() == QDialog.Accepted:
            self.refresh()

    def _on_delete_items(self, items):
        if self.worker or not items:
            return
        live = [it for it in items if not it.offline]
        if not live:
            return
        total_pages = sum(len(it.pages) for it in live)
        total_size = human_size(sum(it.size for it in live))
        if len(live) == 1:
            heading = f"Удалить «{Path(live[0].path).name}» в Корзину?"
            body = (
                f"{len(live[0].pages)} стр. · {total_size}\n"
                f"Путь: {live[0].path}\n\n"
                "Папка/файл будет перемещена в Корзину Windows — при необходимости её можно восстановить оттуда."
            )
        else:
            preview_names = "\n".join(f"• {Path(it.path).name}" for it in live[:6])
            if len(live) > 6:
                preview_names += f"\n… и ещё {len(live) - 6}"
            heading = f"Удалить {len(live)} папок/архивов в Корзину?"
            body = (
                f"{preview_names}\n\n"
                f"Всего: {total_pages} стр. · {total_size}\n"
                "Всё будет перемещено в Корзину Windows (можно восстановить из Корзины)."
            )
        if not dialogs.message(self, heading, body, ask=True):
            return
        try:
            move_to_trash([it.path for it in live], self._allowed_file_roots())
        except FileOpError as exc:
            dialogs.message(self, "Не удалось удалить в Корзину", str(exc))
            return
        removed_uids = {it.uid for it in live}
        self.items = [it for it in self.items if it.uid not in removed_uids]
        self.store.remove_items(removed_uids)
        self.builder_view.remove_uids(removed_uids)
        self.refresh()

    def _author_entries(self):
        effective = self._effective_items()
        disp_map = build_author_display_map(effective)
        counts = Counter(canonical_author_key(it.author) for it in effective if it.author)
        return [(ak, disp_map[ak], counts[ak]) for ak in disp_map]

    def _on_rename_author(self, author_key, display_name):
        if not author_key or author_key in ("__all__", "__none__"):
            return
        d = QDialog(self)
        d.setWindowTitle("Переименовать автора")
        d.setMinimumWidth(440)
        lay = QVBoxLayout(d)
        lay.setContentsMargins(20, 18, 20, 18)
        lay.setSpacing(12)
        lay.addWidget(label("Переименовать / объединить автора", "headline"))
        lay.addWidget(label(
            "Если ввести имя другого существующего автора, их работы автоматически объединятся в один раздел.",
            "muted", True,
        ))
        edit = QLineEdit(display_name)
        edit.selectAll()
        lay.addWidget(edit)

        def save_alias():
            new_name = edit.text().strip()
            if not new_name:
                dialogs.message(d, "Введите имя", "Имя автора не может быть пустым.")
                return
            merge_authors_in_store(self.store, self.items, self.decisions, [author_key], new_name)
            d.accept()

        edit.returnPressed.connect(save_alias)
        lay.addLayout(row(None, button("Отмена", d.reject), button("Сохранить", save_alias, "check", "primary")))
        if d.exec() == QDialog.Accepted:
            self.refresh()

    def _on_merge_authors(self, source_keys, default_target_key=""):
        by_key = {ak: (ak, name, cnt) for ak, name, cnt in self._author_entries()}
        entries = [by_key[k] for k in dict.fromkeys(source_keys) if k in by_key]
        if len(entries) < 2:
            return
        default_name = by_key[default_target_key][1] if default_target_key in by_key else entries[0][1]
        dlg = MergeAuthorsDialog(self, entries, default_target_name=default_name)
        if dlg.exec() == QDialog.Accepted and dlg.chosen_name:
            merge_authors_in_store(
                self.store, self.items, self.decisions,
                [ak for ak, _, _ in entries], dlg.chosen_name,
            )
            self.refresh()

    def _on_pick_merge_target(self, source_key):
        all_entries = self._author_entries()
        src = next((e for e in all_entries if e[0] == source_key), None)
        if not src or len(all_entries) < 2:
            dialogs.message(self, "Не с кем объединять", "В библиотеке пока только один автор.")
            return
        dlg = PickMergeTargetDialog(self, src[0], src[1], src[2], all_entries)
        if dlg.exec() == QDialog.Accepted and dlg.target_key and dlg.chosen_name:
            merge_authors_in_store(
                self.store, self.items, self.decisions,
                [src[0], dlg.target_key], dlg.chosen_name,
            )
            self.refresh()

    def _on_find_duplicate_authors(self):
        effective = self._effective_items()
        disp_map = build_author_display_map(effective)
        pairs = find_duplicate_author_candidates(effective, disp_map)
        if not pairs:
            dialogs.message(
                self,
                "Дубликатов не найдено",
                "Похожих записей одного и того же автора не обнаружено.\n\n"
                "Если нужно объединить два разных написания (например, на японском и английском), "
                "просто перетащите одного автора на другого в левом списке или выделите их через Ctrl+клик.",
            )
            return
        dlg = DuplicateAuthorsDialog(self, pairs)
        if dlg.exec() == QDialog.Accepted and dlg.selected_merges:
            for key_a, key_b, chosen_name in dlg.selected_merges:
                current_decisions = self.store.decisions()
                merge_authors_in_store(
                    self.store, self.items, current_decisions,
                    [key_a, key_b], chosen_name,
                )
            self.refresh()

    def _on_unmerge_author(self, author_key, display_name):
        aliases = aliases_for_author(author_key, display_name, self.store)
        if not aliases:
            dialogs.message(self, "Нет объединённых имён", "Для этого автора нет сохранённых объединений.")
            return
        dlg = UnmergeAuthorDialog(self, display_name, aliases)
        if dlg.exec() == QDialog.Accepted and dlg.selected_subjects:
            unmerge_author_aliases(self.store, dlg.selected_subjects)
            self.refresh()

    def _on_assign_library_authors(self, pairs):
        if not pairs:
            return
        raw_by_uid = {it.uid: it for it in self.items}
        applied = 0
        for it, author_name in pairs:
            clean_author = (author_name or "").strip()
            if not clean_author:
                continue
            raw = raw_by_uid.get(it.uid, it)
            fields = dict(
                title=it.title,
                author=clean_author,
                number=it.number,
                volume=it.volume,
                lang=it.lang,
                translator=it.translator,
                marker=it.marker,
            )
            self.store.decide("edit", it.uid, {"digest": raw.digest, "fields": fields}, raw.path)
            applied += 1
        if applied:
            self.refresh()
            self._bg_hide_timer.stop()
            self.bg_progress.hide()
            self.bg_stop_btn.setText("Скрыть")
            self.bg_stop_btn.setEnabled(True)
            self.bg_label.setObjectName("good")
            self.bg_label.setText(f"Прикреплено к существующим авторам из библиотеки: {applied}")
            self.bg_label.style().unpolish(self.bg_label)
            self.bg_label.style().polish(self.bg_label)
            self.bg_bar_wrap.show()
            self._bg_hide_timer.start(7000)

    def _on_open_library_suggestions(self):
        suggs = list(self.library_view.library_author_suggestions)
        if not suggs:
            dialogs.message(self, "Совпадений не найдено",
                            "Для папок без автора не нашлось похожих названий среди остальных авторов библиотеки.")
            return
        dlg = LibraryAuthorSuggestionsDialog(self, suggs)
        if dlg.exec() == QDialog.Accepted and dlg.accepted_pairs:
            self._on_assign_library_authors(dlg.accepted_pairs)

    def _on_delete_ready_plan(self, plan):
        if self.worker or not plan:
            return
        dest = Path(plan["dest"])
        targets = []
        if dest.exists():
            targets.append(dest)
        if plan.get("archive"):
            arc = archive_path(dest, plan["archive"])
            if arc.exists():
                targets.append(arc)
        if not dialogs.message(
            self,
            f"Удалить сборник «{plan.get('title', dest.name)}» в Корзину?",
            f"Папка каталога:\n{dest}\n\n"
            "Собранная папка будет перемещена в Корзину Windows. Ваши исходные папки манги останутся нетронутыми.",
            ask=True,
        ):
            return
        if targets:
            try:
                move_to_trash(targets, self._allowed_file_roots())
            except FileOpError as exc:
                dialogs.message(self, "Не удалось удалить в Корзину", str(exc))
                return
        self.store.forget(plan["series"])
        self.refresh()

    def _on_online_lookup(self, item, initial_tab=0):
        if self.worker:
            return
        effective = self._effective_items()
        dlg = OnlineDialog(self, self.config, effective, seed_item=item, initial_tab=initial_tab)
        if dlg.exec() != QDialog.Accepted or not dlg.outcome:
            return
        outcome = dlg.outcome
        action = outcome.get("action")
        if action == "apply_meta" and item is not None:
            new_author = outcome.get("author", "").strip()
            new_title = item.title
            if new_author:
                fields = dict(
                    title=new_title,
                    author=new_author,
                    number=item.number,
                    volume=item.volume,
                    lang=item.lang,
                    translator=item.translator,
                    marker=item.marker,
                )
                self.store.decide("edit", item.uid, {"digest": item.digest, "fields": fields}, item.path)
                if self.active_tab == 2 and not self.builder_view.author_edit.text().strip():
                    self.builder_view.author_edit.setText(new_author)
            from ..core.search import normalize_tags
            existing_meta = self.store.get_work_meta(item.uid)
            merged_tags = normalize_tags([existing_meta.get("tags", ""), *(outcome.get("tags") or [])])
            self.store.save_work_meta(
                item.uid,
                title_jp=outcome.get("title_jp") or None,
                series=outcome.get("series") or None,
                release_date=outcome.get("release_date") or None,
                rj_code=outcome.get("rj_code") or None,
                source_url=outcome.get("source_url") or None,
                tags=merged_tags or None,
            )
            self.refresh()
        elif action == "load_builder":
            self.builder_view.load_items(
                outcome["items"],
                title=outcome.get("title", ""),
                author=outcome.get("author", ""),
                replace_queue=True,
            )
            self.switch_tab(2)
        elif action == "ai_match":
            from ..core.catalog import Catalog
            cat = Catalog.read(
                outcome.get("title", "Серия"),
                outcome.get("author", ""),
                outcome.get("source", "Вставленный список"),
                "\n".join(f"{i}. {t}" for i, t in enumerate(outcome["titles"], 1)),
            )
            seed = item or (self.items[0] if self.items else None)
            if seed:
                self._open_legacy_research(seed, downloaded=cat)

    def _on_builder_online(self):
        if self.worker:
            return
        queued = self.builder_view.queued_items()
        effective = self._effective_items()
        if not queued:
            seed = self.items[0] if self.items else None
            self._on_online_lookup(seed, initial_tab=0 if seed else 2)
            return
        dlg = OrderVerifyDialog(
            self,
            self.store,
            self.config,
            queued,
            effective,
            series_title=self.builder_view.title_edit.text().strip(),
            author=self.builder_view.author_edit.text().strip(),
            auto_start=True,
        )
        if dlg.exec() != QDialog.Accepted or not dlg.outcome:
            self.refresh()
            return
        outcome = dlg.outcome
        action = outcome.get("action")
        if action in ("apply_order", "load_builder"):
            self.builder_view.load_items(
                outcome["items"],
                title=outcome.get("title", ""),
                author=outcome.get("author", ""),
                replace_queue=True,
            )
            self.refresh()
            self.switch_tab(2)
        elif action == "ai_verify":
            self.refresh()
            self._on_builder_ai(
                site_report=outcome.get("report"),
                auto_provider=outcome.get("provider"),
                auto_run=bool(outcome.get("auto_run", False)),
            )
        elif action == "ai_match":
            from ..core.catalog import Catalog
            cat = Catalog.read(
                outcome.get("title", "Серия"),
                outcome.get("author", ""),
                outcome.get("source", "Вставленный список"),
                "\n".join(f"{i}. {t}" for i, t in enumerate(outcome["titles"], 1)),
            )
            self._open_legacy_research(queued[0], downloaded=cat)

    def _on_builder_ai(self, site_report=None, auto_provider=None, auto_run=False):
        if self.worker:
            return
        effective = self._effective_items()
        if not effective:
            dialogs.message(self, "Библиотека пуста", "Сначала выберите папку с мангой.")
            return
        queued = self.builder_view.queued_items()
        current_author = self.builder_view.author_edit.text().strip()
        dlg = AIDialog(
            self, self.store, effective, queued,
            current_author=current_author,
            site_report=site_report,
            auto_provider=auto_provider,
            auto_run=auto_run,
        )
        if dlg.exec() == QDialog.Accepted and dlg.outcome:
            pid = dlg.outcome.get("mcp_proposal_id")
            if pid:
                self._remove_builder_mcp_proposal(pid)
            self.builder_view.load_items(
                dlg.outcome["items"],
                title=dlg.outcome.get("title", ""),
                author=dlg.outcome.get("author", ""),
                replace_queue=True,
            )
            self._sync_mcp_badges()
            self.switch_tab(2)

    def _remove_builder_mcp_proposal(self, proposal_id):
        if not self.store or not proposal_id:
            return
        cur = [p for p in (self.store.get("builder_proposals") or []) if p.get("id") != proposal_id]
        self.store.set("builder_proposals", cur)

    def _on_dismiss_builder_mcp_proposal(self, proposal_id):
        self._remove_builder_mcp_proposal(proposal_id)
        self._sync_mcp_badges()

    def _on_open_builder_mcp_proposal(self, _proposal):
        if self.worker:
            return
        effective = self._effective_items()
        queued = self.builder_view.queued_items()
        dlg = AIDialog(self, self.store, effective, queued,
                       current_author=self.builder_view.author_edit.text().strip())
        idx_agent = dlg.provider_box.findData("agent")
        if idx_agent >= 0:
            dlg.provider_box.setCurrentIndex(idx_agent)
        dlg._load_mcp_builder_proposals(silent=False)
        if dlg.exec() == QDialog.Accepted and dlg.outcome:
            pid = dlg.outcome.get("mcp_proposal_id")
            if pid:
                self._remove_builder_mcp_proposal(pid)
            self.builder_view.load_items(
                dlg.outcome["items"],
                title=dlg.outcome.get("title", ""),
                author=dlg.outcome.get("author", ""),
                replace_queue=True,
            )
            self._sync_mcp_badges()
            self.switch_tab(2)

    def _open_legacy_research(self, seed_item, downloaded=None):
        """Temporary bridge to existing research dialog until Stage 4 & 5 replace it."""
        if self.worker:
            return
        from types import SimpleNamespace
        seed = SimpleNamespace(title=seed_item.title, author=seed_item.author, sid="")
        selection = research.choose(self, seed, downloaded)
        if not selection:
            return
        if isinstance(selection, wiki.Lookup):
            def fetch(store, progress, check):
                try:
                    return wiki.fetch(selection, check)
                except ValueError as exc:
                    return str(exc)

            def done_fetch(val):
                if isinstance(val, str):
                    dialogs.message(self, "Поиск оглавления", val)
                else:
                    self._open_legacy_research(seed_item, val)

            self.run_task("Загрузка оглавления…", fetch, done_fetch)
            return
        catalog, model = selection
        items = self._effective_items()

        def finish(report):
            story = research.review(self, report, items)
            if story:
                by_uid = {it.uid: it for it in items}
                ordered = [by_uid[uid] for uid, _ in story["entries"] if uid in by_uid]
                self.builder_view.load_items(ordered, title=story["title"], author=story["author"],
                                             replace_queue=True)
                self.switch_tab(2)

        self.run_task("Поиск совпадений…", lambda store, progress, check:
                      investigate(items, catalog, model, store, progress, check), finish)

    def _on_external_drop(self, paths):
        """Handle folders or ZIP/CBZ files dragged directly from Windows Explorer."""
        if self.worker or not paths:
            return
        valid_paths = [str(Path(p).resolve()) for p in paths if Path(p).exists()]
        if not valid_paths:
            return
        # Ensure dropped locations are part of configured sources so builder allows them
        current_sources = list(self.config.get("sources", []))
        target = self.config.get("target") or None

        def perform(store, progress, check):
            # Include parent dir for dropped archive files, or the folder itself
            drop_roots = [str(Path(p).parent) if Path(p).is_file() else p for p in valid_paths]
            merged_sources, _ = validate_dirs(current_sources + drop_roots, target, store.path.parent)
            # Scan just the dropped items quickly
            drop_scan = scan(drop_roots, target, store.items(), progress, check, store.path.parent, fast=True)
            selected_set = set(valid_paths)
            matched = [it for it in drop_scan.items
                       if str(Path(it.path).resolve()) in selected_set
                       or any(Path(it.path).resolve().is_relative_to(Path(p)) for p in selected_set if Path(p).is_dir())]
            return matched, list(map(str, merged_sources))

        def done(res):
            matched, merged_sources = res
            if not matched:
                dialogs.message(self, "Картинки не найдены",
                                "В перетащенных папках или архивах не нашлось изображений манги.")
                return
            if merged_sources != self.config.get("sources"):
                self.config["sources"] = merged_sources
                self.store.set("config", self.config)
            existing_uids = {it.uid for it in self.items}
            for it in matched:
                if it.uid not in existing_uids:
                    self.items.append(it)
            self.builder_view.load_items(matched)
            self.refresh()
            self.switch_tab(2)

        self.run_task("Чтение добавленных папок…", perform, done)

    def _on_build_requested(self, payload):
        if self.worker or self.preview:
            return
        target = self.config.get("target", "")
        if not target:
            picked = self._choose_target_dir()
            if not picked:
                return
            target = str(picked)
        elif not Path(target).is_dir():
            if not dialogs.message(
                self,
                "Папка общего каталога не найдена",
                f"Сохранённая папка каталога сейчас недоступна:\n{target}\n\n"
                "Выбрать другую папку для общего каталога?",
                ask=True,
            ):
                return
            picked = self._choose_target_dir()
            if not picked:
                return
            target = str(picked)

        title = payload["title"]
        author = payload["author"]
        items = payload["items"]
        archive = payload["archive"]
        active_plan = payload.get("active_plan")
        active_sid = payload.get("active_sid")

        layout_mode = self.config.get("catalog_layout", CATALOG_AUTHOR_FOLDER)
        min_digits = self.config.get("page_digits", 3)
        author_sub, folder_name = catalog_destination(title, author, layout_mode)
        if active_plan:
            dest_path = Path(active_plan["dest"])
            if dest_path.name != folder_name or (author_sub and dest_path.parent.name != author_sub):
                # User renamed or changed author -> build as a fresh entry
                active_plan = None
                active_sid = None

        series = custom_series(title, author, items, sid=active_sid, active=active_plan)
        if series.errors:
            dialogs.message(self, "Не удалось подготовить сборку", "\n".join(series.errors))
            return

        sources = list(self.config.get("sources", []))
        # Make sure every item's root is included in sources
        for it in items:
            if it.root and it.root not in sources:
                sources.append(it.root)

        try:
            plan = make_plan(series, sources, target, folder_name, archive,
                             self.store.path.parent, author_folder=author_sub, min_digits=min_digits)
        except (ValueError, OSError) as exc:
            dialogs.message(self, "Проверьте параметры сборки", str(exc))
            return

        self._confirm_and_publish(plan, active_plan)

    def _confirm_and_publish(self, plan, old):
        token = plan["id"][:12]
        if not dialogs.confirm(self, plan, old):
            return
        with diag.operation(token):
            diag.log.info("План подтверждён | series=%s", plan["series"][:12])
        self.run_task(
            "Сборка в каталог…",
            lambda store, progress, check: publish(store, plan, progress, check),
            self._on_build_completed,
            token,
        )

    def _on_build_completed(self, plan):
        self.builder_view.clear_queue()
        self.refresh()
        self.switch_tab(3)
        if dialogs.message(self, "Готово! Открыть собранную папку?", plan["dest"], ask=True):
            dialogs.open_dir(plan["dest"])

    def _on_edit_ready_plan(self, plan):
        by_path = {it.path: it for it in self._effective_items()}
        items = [by_path[src["path"]] for src in plan.get("inputs", []) if src["path"] in by_path]
        if not items:
            dialogs.message(self, "Исходные папки не найдены",
                            "Некоторые исходные папки этой серии сейчас недоступны. Проверьте список источников.")
            return
        self.builder_view.load_items(
            items,
            title=plan.get("title", ""),
            author=plan.get("author", ""),
            replace_queue=True,
            active_sid=plan.get("series"),
            active_plan=plan,
        )
        self.switch_tab(2)

    def _on_rollback_plan(self, plan):
        try:
            prev = rollback_plan(self.store, plan)
        except (ValueError, OSError) as exc:
            dialogs.message(self, "Не удалось откатить", str(exc))
            return
        self._confirm_and_publish(prev, plan)

    def _on_forget_plan(self, plan):
        if dialogs.message(self, "Убрать сборник из списка?",
                           "Сама папка с картинками на диске останется нетронутой.", ask=True):
            self.store.forget(plan["series"])
            self.refresh()

    def closeEvent(self, event):
        if self.worker:
            event.ignore()
            if dialogs.message(self, "Задача ещё выполняется",
                               "Остановить задачу и закрыть программу?", ask=True):
                self.cancel_task()
                if self.bg_worker:
                    self.bg_worker.requestInterruption()
                self._close_when_ready()
            return
        self._closing = True
        self._bg_hide_timer.stop()
        if self.bg_worker:
            self.bg_worker.requestInterruption()
            self.bg_worker.wait(2500)
            self.bg_worker = None
        if self.store:
            store, self.store = self.store, None
            store.close()
        event.accept()

    def _close_when_ready(self):
        if self.worker or self.bg_worker:
            QTimer.singleShot(100, self._close_when_ready)
        else:
            self.close()
