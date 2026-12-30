"""Minimalist Online Lookup dialog: Auto-search (E-Hentai/DLsite/MangaUpdates),
1-click 18+ site directory, and flexible series order import."""
from pathlib import Path

from PySide6.QtCore import Qt, QThread, QUrl, Signal
from PySide6.QtGui import QDesktopServices
from PySide6.QtWidgets import (QAbstractItemView, QComboBox, QDialog, QHBoxLayout, QLineEdit,
                               QListWidget, QListWidgetItem, QPlainTextEdit, QProgressBar,
                               QScrollArea, QSizePolicy, QTabWidget, QVBoxLayout, QWidget)

from . import dialogs
from .style import button, label, panel, row
from ..core.online import (OnlineError, build_site_url, fetch_dlsite_series,
                           fetch_mangaupdates_series, fetch_series_from_url, get_sites,
                           has_exhentai_cookies, match_toc_to_items, parse_flexible_toc,
                           search_anilist, search_bookwalker_jp, search_by_cover_hash,
                           search_cascade, search_chaika, search_dlsite, search_ehentai,
                           search_exhentai, search_mangadex, search_mangaupdates)


class _NetWorker(QThread):
    done = Signal(object, str)

    def __init__(self, fn):
        super().__init__()
        self.fn = fn

    def check(self):
        if self.isInterruptionRequested():
            raise OnlineError("Поиск отменён.")

    def run(self):
        try:
            res = self.fn(self.check)
            self.done.emit(res, "")
        except OnlineError as exc:
            self.done.emit(None, str(exc))
        except Exception as exc:
            self.done.emit(None, f"Ошибка поиска: {exc}")


class OnlineDialog(QDialog):
    """Unified, plain-Russian helper for finding missing authors, Japanese titles & series order."""

    def __init__(self, parent, config, library_items, seed_item=None, *, initial_tab=0):
        super().__init__(parent)
        self.config = config
        self.library_items = list(library_items)
        self.seed_item = seed_item
        self.worker = None
        self.hits = []
        self.found_jp_title = ""
        self.found_author = seed_item.author if seed_item else ""
        # Outcome dict filled on accept:
        # {"action": "apply_meta", "author": ..., "title": ..., "title_jp": ...}
        # or {"action": "load_builder", "title": ..., "author": ..., "items": [...]}
        # or {"action": "ai_match", "title": ..., "author": ..., "titles": [...], "source": ...}
        self.outcome = None

        self.setWindowTitle("Найти автора и порядок серии")
        self.resize(840, 650)
        self.setMinimumSize(680, 520)

        root = QVBoxLayout(self)
        root.setContentsMargins(20, 16, 20, 16)
        root.setSpacing(12)

        root.addWidget(label("Найти автора и порядок серии", "headline"))

        self.error_banner = label("", "warning", True)
        self.error_banner.hide()
        root.addWidget(self.error_banner)

        self.tabs = QTabWidget()
        root.addWidget(self.tabs, 1)

        self._build_search_tab()
        self._build_sites_tab()
        self._build_order_tab()

        # Slim progress indicator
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

        root.addLayout(row(None, button("Закрыть", self.reject)))
        self.tabs.setCurrentIndex(initial_tab)

    # --- Tab 1: Auto-search (E-Hentai / DLsite / MangaUpdates) ---
    def _build_search_tab(self):
        tab = QWidget()
        tl = QVBoxLayout(tab)
        tl.setContentsMargins(14, 14, 14, 12)
        tl.setSpacing(10)

        tl.addWidget(label(
            "Если в имени папки нет автора или нужно узнать оригинальное японское название — "
            "поищите работу прямо здесь.",
            "muted", True,
        ))

        initial_query = ""
        if self.seed_item:
            if self.seed_item.parsed.codes:
                initial_query = self.seed_item.parsed.codes[0]
            else:
                initial_query = self.seed_item.title or Path(self.seed_item.path).stem

        self.query_edit = QLineEdit(initial_query)
        self.query_edit.setPlaceholderText("Название манги или код RJ…")
        self.query_edit.returnPressed.connect(self._run_auto_search)

        ex_ok = has_exhentai_cookies(self.config.get("exhentai_cookies"))
        self.source_box = QComboBox()
        self.source_box.addItem(
            "Умный каскад (все 9 источников с ExHentai)" if ex_ok else "Умный каскад (все 8 источников)",
            "cascade",
        )
        self.source_box.addItem("E-Hentai (додзинси и переводы)", "ehentai")
        if ex_ok:
            self.source_box.addItem("ExHentai (по вашим cookie)", "exhentai")
        self.source_box.addItem("Chaika (архив удалённых и FAKKU)", "chaika")
        self.source_box.addItem("DLsite (японский, серии и RJ)", "dlsite")
        self.source_box.addItem("BookWalker JP (японский каталог манги)", "bookwalker")
        self.source_box.addItem("MangaDex (веб-манга и переводы)", "mangadex")
        self.source_box.addItem("AniList (манга, теги и связи серий)", "anilist")
        self.source_box.addItem("MangaUpdates (энциклопедия манги)", "mangaupdates")
        if self.seed_item and self.seed_item.pages:
            self.source_box.addItem("По обложке (SHA-1, без загрузки файла)", "cover")
        if self.seed_item and self.seed_item.parsed.codes:
            idx_dl = self.source_box.findData("dlsite")
            if idx_dl >= 0:
                self.source_box.setCurrentIndex(idx_dl)

        self.search_btn = button("Искать", self._run_auto_search, "search", "primary")
        tl.addLayout(row(self.query_edit, self.source_box, self.search_btn))

        self.results_list = QListWidget()
        self.results_list.setSelectionMode(QAbstractItemView.SingleSelection)
        self.results_list.currentRowChanged.connect(self._update_hit_details)
        tl.addWidget(self.results_list, 1)

        self.hit_info = label("Введите название и нажмите «Искать».", "muted", True)
        self.hit_info.setTextInteractionFlags(Qt.TextSelectableByMouse)
        tl.addWidget(self.hit_info)

        self.btn_apply_author = button("Применить автора", self._apply_hit_author, "check", "primary")
        self.btn_to_sites = button("Искать порядок по яп. названию →", self._send_hit_to_sites, "globe")
        self.btn_load_dlsite_series = button("Загрузить всю серию DLsite", self._load_hit_dlsite_series, "list")
        self.btn_open_hit = button("Открыть страницу", self._open_hit_url, "open", "flat")
        for b in (self.btn_apply_author, self.btn_to_sites, self.btn_load_dlsite_series, self.btn_open_hit):
            b.setEnabled(False)
        self.btn_load_dlsite_series.hide()

        tl.addLayout(row(
            self.btn_apply_author,
            self.btn_to_sites,
            self.btn_load_dlsite_series,
            None,
            self.btn_open_hit,
        ))
        self.tabs.addTab(tab, "Автопоиск")

    # --- Tab 2: Built-in 1-click site directory ---
    def _build_sites_tab(self):
        tab = QWidget()
        tl = QVBoxLayout(tab)
        tl.setContentsMargins(14, 14, 14, 12)
        tl.setSpacing(10)

        seed_title = (self.seed_item.title or Path(self.seed_item.path).stem) if self.seed_item else ""
        self.site_query = QLineEdit(seed_title)
        self.site_query.setPlaceholderText("Что искать на сайтах (название, японское название или автор)…")

        self.btn_fill_title = button("Название", lambda: self.site_query.setText(seed_title), role="flat")
        self.btn_fill_jp = button("Японское", lambda: self.site_query.setText(self.found_jp_title), role="flat")
        self.btn_fill_jp.setVisible(False)
        self.btn_fill_author = button("Автор", lambda: self.site_query.setText(self.found_author), role="flat")
        self.btn_fill_author.setVisible(bool(self.found_author))

        tl.addLayout(row(self.site_query, self.btn_fill_title, self.btn_fill_jp, self.btn_fill_author))

        scroll = QScrollArea()
        scroll.setWidgetResizable(True)
        scroll.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        content, cl = panel(spacing=8)
        scroll.setWidget(content)
        tl.addWidget(scroll, 1)

        sites = get_sites(self.config)
        groups = [
            ("Найти автора, кружок и японское название", [s for s in sites if s.get("category") == "author"]),
            ("Посмотреть порядок выхода и список частей серии", [s for s in sites if s.get("category") != "author"]),
        ]
        for heading, entries in groups:
            if not entries:
                continue
            cl.addWidget(label(heading, "section"))
            for site in entries:
                card, row_l = panel("card", 10, 10, horizontal=True)
                info_col = QVBoxLayout()
                info_col.setSpacing(2)
                info_col.addWidget(label(site["name"], "section"))
                if site.get("note"):
                    info_col.addWidget(label(site["note"], "tiny", True))
                row_l.addLayout(info_col, 1)
                if site.get("id") == "saucenao" and self.seed_item:
                    row_l.addWidget(button("Папка с обложкой", self._open_seed_dir, "folder", "flat"))
                row_l.addWidget(button(
                    "Открыть",
                    lambda tpl=site["url"]: self._open_site_template(tpl),
                    "open",
                ))
                cl.addWidget(card)
        cl.addStretch()
        tl.addWidget(label(
            "Список сайтов можно редактировать в Настройках → «Сайты».",
            "tiny",
        ))
        self.tabs.addTab(tab, "Сайты в 1 клик")

    # --- Tab 3: Series order by URL or pasted list ---
    def _build_order_tab(self):
        tab = QWidget()
        tl = QVBoxLayout(tab)
        tl.setContentsMargins(14, 14, 14, 12)
        tl.setSpacing(10)

        tl.addWidget(label(
            "Вставьте ссылку на серию (DLsite, Rakuten Kobo JP, Wikipedia) или просто скопируйте "
            "список названий по порядку — по одному в строке.",
            "muted", True,
        ))

        self.url_edit = QLineEdit()
        self.url_edit.setPlaceholderText("Ссылка на страницу серии (https://www.dlsite.com/... или kobo.com/...)")
        self.btn_fetch_url = button("Загрузить список", self._fetch_from_url, "globe")
        tl.addLayout(row(self.url_edit, self.btn_fetch_url))

        self.series_title_edit = QLineEdit(self.seed_item.title if self.seed_item else "")
        self.series_title_edit.setPlaceholderText("Название общего сборника")
        self.series_author_edit = QLineEdit(self.found_author)
        self.series_author_edit.setPlaceholderText("Автор (пусто — искать по всей библиотеке)")
        tl.addLayout(row(self.series_title_edit, self.series_author_edit))

        self.toc_edit = QPlainTextEdit()
        self.toc_edit.setPlaceholderText(
            "Вставьте названия частей сверху вниз, например:\n"
            "1. Первая часть\n"
            "2. Вторая часть\n"
            "или просто скопированные строки со страницы каталога"
        )
        tl.addWidget(self.toc_edit, 1)

        self.match_summary = label("", "muted", True)
        tl.addWidget(self.match_summary)

        self.btn_match_local = button("Найти в библиотеке", self._apply_local_match, "search", "primary")
        self.btn_match_ai = button("Сопоставить с ИИ", self._request_ai_match, "sparkle")
        tl.addLayout(row(None, self.btn_match_ai, self.btn_match_local))
        self.tabs.addTab(tab, "Порядок серии")

    # --- Background network runner ---
    def _start_net(self, title, fn, on_done):
        if self.worker:
            return
        self.error_banner.hide()
        self.busy_label.setText(title)
        self.busy_row.show()
        self.tabs.setEnabled(False)
        self.worker = _NetWorker(fn)
        self.worker.done.connect(lambda res, err: self._finish_net(res, err, on_done))
        self.worker.start()

    def _finish_net(self, res, err, on_done):
        w, self.worker = self.worker, None
        if w:
            w.deleteLater()
        self.busy_row.hide()
        self.tabs.setEnabled(True)
        if err:
            self.error_banner.setText(err)
            self.error_banner.show()
            return
        on_done(res)

    def _cancel_worker(self):
        if self.worker:
            self.worker.requestInterruption()

    # --- Tab 1 actions ---
    def _run_auto_search(self):
        q = self.query_edit.text().strip()
        src = self.source_box.currentData()
        if src != "cover" and not q:
            return
        ex_cookies = self.config.get("exhentai_cookies")
        dispatch = {
            "cascade": lambda check: search_cascade(q, item=self.seed_item, check=check, exhentai_cookies=ex_cookies),
            "ehentai": lambda check: search_ehentai(q, check=check),
            "exhentai": lambda check: search_exhentai(q, ex_cookies, check=check),
            "chaika": lambda check: search_chaika(q, check=check),
            "dlsite": lambda check: search_dlsite(q, check=check),
            "bookwalker": lambda check: search_bookwalker_jp(q, check=check),
            "mangadex": lambda check: search_mangadex(q, check=check),
            "anilist": lambda check: search_anilist(q, check=check),
            "mangaupdates": lambda check: search_mangaupdates(q, check=check),
            "cover": lambda check: search_by_cover_hash(self.seed_item, check=check, exhentai_cookies=ex_cookies),
        }
        fn = dispatch[src]
        label_name = self.source_box.currentText().split("(")[0].strip()
        self._start_net(f"Поиск: {label_name}…", fn, self._show_hits)

    def _show_hits(self, hits):
        self.hits = list(hits or [])
        self.results_list.clear()
        if not self.hits:
            self.hit_info.setText(
                "Ничего не найдено. Попробуйте укоротить название, переключить сайт "
                "или поискать на вкладке «Сайты в 1 клик»."
            )
            self._update_hit_details(-1)
            return
        for hit in self.hits:
            parts = [hit.title]
            if hit.author:
                parts.append(f"Автор: {hit.author}")
            if hit.series:
                parts.append(f"Серия: {hit.series}")
            if hit.date:
                parts.append(hit.date)
            if hit.pages:
                parts.append(f"{hit.pages} стр.")
            self.results_list.addItem(QListWidgetItem("   ·   ".join(parts)))
        self.results_list.setCurrentRow(0)

    def _current_hit(self):
        i = self.results_list.currentRow()
        return self.hits[i] if 0 <= i < len(self.hits) else None

    def _update_hit_details(self, _row):
        hit = self._current_hit()
        has = hit is not None
        self.btn_apply_author.setEnabled(has and bool(hit.author or hit.title))
        self.btn_to_sites.setEnabled(has)
        self.btn_open_hit.setEnabled(has and bool(hit.url))
        self.btn_load_dlsite_series.setVisible(has and bool(hit.series_url))
        self.btn_load_dlsite_series.setEnabled(has and bool(hit.series_url))
        if not hit:
            return
        lines = [f"Название: {hit.title}"]
        if hit.title_jp and hit.title_jp != hit.title:
            lines.append(f"Японское название: {hit.title_jp}")
        lines.append(f"Автор / Кружок: {hit.author or 'не указан'}")
        if hit.series:
            lines.append(f"Серия: {hit.series}")
        if hit.rj_code:
            lines.append(f"Код: {hit.rj_code}")
        if hit.tags:
            lines.append("Теги: " + ", ".join(hit.tags[:10]))
        if hit.extra and hit.source in ("AniList", "MangaUpdates"):
            lines.append("Связи: " + "  ·  ".join(hit.extra[:4]))
        lines.append(f"Источник: {hit.source}")
        self.hit_info.setText("\n".join(lines))

        # If MangaUpdates hit doesn't have authors yet, offer seamless detail fetch on apply
        if hit.title_jp:
            self.found_jp_title = hit.title_jp
            self.btn_fill_jp.setVisible(True)
        if hit.author:
            self.found_author = hit.author
            self.btn_fill_author.setVisible(True)

    def _apply_hit_author(self):
        hit = self._current_hit()
        if not hit:
            return
        if hit.source == "MangaUpdates" and not hit.author and hit.extra:
            sid = hit.extra[0]

            def done_mu(detail):
                self.outcome = {
                    "action": "apply_meta",
                    "author": detail.author,
                    "title": detail.title,
                    "title_jp": detail.title_jp,
                    "series": detail.series,
                    "release_date": detail.date,
                    "rj_code": detail.rj_code,
                    "source_url": detail.url,
                    "tags": list(detail.tags),
                }
                self.accept()

            self._start_net("Загрузка карточки MangaUpdates…",
                            lambda check: fetch_mangaupdates_series(sid, check=check), done_mu)
            return
        self.outcome = {
            "action": "apply_meta",
            "author": hit.author,
            "title": hit.series or hit.title,
            "title_jp": hit.title_jp,
            "series": hit.series,
            "release_date": hit.date,
            "rj_code": hit.rj_code,
            "source_url": hit.url,
            "tags": list(hit.tags),
        }
        self.accept()

    def _send_hit_to_sites(self):
        hit = self._current_hit()
        if not hit:
            return
        query = hit.title_jp or hit.author or hit.title
        self.site_query.setText(query)
        if hit.author:
            self.series_author_edit.setText(hit.author)
        self.tabs.setCurrentIndex(1)

    def _load_hit_dlsite_series(self):
        hit = self._current_hit()
        if not hit or not hit.series_url:
            return
        self.url_edit.setText(hit.series_url)
        self.tabs.setCurrentIndex(2)
        self._fetch_from_url()

    def _open_hit_url(self):
        hit = self._current_hit()
        if hit and hit.url:
            QDesktopServices.openUrl(QUrl(hit.url))

    # --- Tab 2 actions ---
    def _open_site_template(self, template):
        url = build_site_url(template, self.site_query.text())
        QDesktopServices.openUrl(QUrl(url))

    def _open_seed_dir(self):
        if not self.seed_item:
            return
        target = Path(self.seed_item.path).parent if self.seed_item.is_archive else Path(self.seed_item.path)
        dialogs.open_dir(target)

    # --- Tab 3 actions ---
    def _fetch_from_url(self):
        url = self.url_edit.text().strip()
        if not url:
            return
        self._start_net("Загрузка списка серии…",
                        lambda check: fetch_series_from_url(url, check=check), self._populate_series_list)

    def _populate_series_list(self, result):
        if result.title and not self.series_title_edit.text().strip():
            self.series_title_edit.setText(result.title)
        if result.author and not self.series_author_edit.text().strip():
            self.series_author_edit.setText(result.author)
        lines = [f"{i}. {t}" for i, t in enumerate(result.titles, 1)]
        self.toc_edit.setPlainText("\n".join(lines))
        self.match_summary.setText(f"Загружено позиций: {len(result.titles)} ({result.source}). "
                                   "Теперь нажмите «Найти в библиотеке» или «Сопоставить с ИИ».")

    def _apply_local_match(self):
        titles = parse_flexible_toc(self.toc_edit.toPlainText())
        if not titles:
            dialogs.message(self, "Список пуст", "Вставьте хотя бы одно название части.")
            return
        author = self.series_author_edit.text().strip()
        rows = match_toc_to_items(titles, self.library_items, author_hint=author)
        matched = []
        seen = set()
        for candidates in rows:
            for it in candidates:
                if it.uid not in seen:
                    seen.add(it.uid)
                    matched.append(it)
                    break
        if not matched:
            self.match_summary.setText(
                "По точному совпадению папок не нашлось — если названия в библиотеке на английском/ромадзи, "
                "а список на японском, нажмите «Сопоставить с ИИ»."
            )
            return
        self.outcome = {
            "action": "load_builder",
            "title": self.series_title_edit.text().strip() or titles[0],
            "author": author,
            "items": matched,
        }
        self.accept()

    def _request_ai_match(self):
        titles = parse_flexible_toc(self.toc_edit.toPlainText())
        if len(titles) < 2:
            dialogs.message(self, "Нужен список частей", "Вставьте хотя бы два названия для сверки с ИИ.")
            return
        self.outcome = {
            "action": "ai_match",
            "title": self.series_title_edit.text().strip() or titles[0],
            "author": self.series_author_edit.text().strip(),
            "titles": titles,
            "source": self.url_edit.text().strip() or "Вставленный список",
        }
        self.accept()

    def closeEvent(self, event):
        if self.worker:
            self.worker.requestInterruption()
            self.worker.wait(1500)
        super().closeEvent(event)
