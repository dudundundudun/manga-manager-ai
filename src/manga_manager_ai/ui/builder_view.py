"""Minimalist Collection Builder tab with covers, Drag-and-Drop, Explorer drop, and Seam Check."""
from pathlib import Path

from PySide6.QtCore import QRect, QSize, Qt, Signal
from PySide6.QtGui import QColor, QFont, QPainter, QPainterPath, QPen
from PySide6.QtWidgets import (QAbstractItemView, QComboBox, QDialog, QHBoxLayout, QLineEdit,
                               QListWidget, QListWidgetItem, QMenu, QSizePolicy,
                               QStyledItemDelegate, QStyle, QVBoxLayout, QWidget)

from . import dialogs
from .style import (BORDER, CARD, CARD_HOVER, GOLD, MINT, MUTED, PURPLE, TEXT,
                    button, icon, label, load_cover, panel, row)
from .viewer import PageViewer, SeamViewer
from ..core.parser import key, natural
from ..core.planner import (CATALOG_AUTHOR_FOLDER, catalog_destination, human_size, safe_name)

ROW_H = 78
THUMB_W = 46
THUMB_H = 62

ROLE_CHAPTER = Qt.UserRole
ROLE_INDEX = Qt.UserRole + 1
ROLE_RANGE = Qt.UserRole + 2


class ChapterRowDelegate(QStyledItemDelegate):
    def sizeHint(self, option, index):
        return QSize(320, ROW_H)

    def paint(self, painter: QPainter, option, index):
        item = index.data(ROLE_CHAPTER)
        if item is None:
            return
        pos = index.data(ROLE_INDEX) or 1
        page_range = index.data(ROLE_RANGE) or ""

        painter.save()
        painter.setRenderHint(QPainter.Antialiasing)
        painter.setRenderHint(QPainter.SmoothPixmapTransform)

        rect = option.rect.adjusted(4, 3, -4, -3)
        selected = bool(option.state & QStyle.State_Selected)
        hover = bool(option.state & QStyle.State_MouseOver)

        bg = QColor("#24203b" if selected else (CARD_HOVER if hover else CARD))
        border_col = QColor(PURPLE if selected else ("#3a425c" if hover else BORDER))
        painter.setBrush(bg)
        painter.setPen(QPen(border_col, 1.4 if selected else 1.0))
        painter.drawRoundedRect(rect, 10, 10)

        # Position number pill
        num_rect = QRect(rect.left() + 12, rect.center().y() - 14, 32, 28)
        painter.setPen(Qt.NoPen)
        painter.setBrush(QColor("#2c2444" if selected else "#202534"))
        painter.drawRoundedRect(num_rect, 7, 7)
        nf = QFont("Segoe UI")
        nf.setPixelSize(13)
        nf.setWeight(QFont.Bold)
        painter.setFont(nf)
        painter.setPen(QColor("#d9ccff" if selected else MUTED))
        painter.drawText(num_rect, Qt.AlignCenter, f"{pos:02d}")

        # Cover thumbnail
        thumb_rect = QRect(num_rect.right() + 12, rect.top() + 5, THUMB_W, THUMB_H)
        clip = QPainterPath()
        clip.addRoundedRect(thumb_rect, 6, 6)
        painter.save()
        painter.setClipPath(clip)
        painter.fillRect(thumb_rect, QColor("#0d0f15"))
        pix = load_cover(item, THUMB_W, THUMB_H)
        if pix and not pix.isNull():
            x = thumb_rect.left() + (thumb_rect.width() - pix.width()) // 2
            y = thumb_rect.top() + (thumb_rect.height() - pix.height()) // 2
            painter.drawPixmap(x, y, pix)
        painter.restore()

        # Right-side page range badge
        right_w = 132
        range_rect = QRect(rect.right() - right_w - 12, rect.top() + 14, right_w, 22)
        rf = QFont("Segoe UI")
        rf.setPixelSize(12)
        rf.setWeight(QFont.DemiBold)
        painter.setFont(rf)
        painter.setPen(QColor(MINT))
        painter.drawText(range_rect, Qt.AlignRight | Qt.AlignVCenter, page_range)

        pages_rect = QRect(rect.right() - right_w - 12, rect.top() + 38, right_w, 20)
        pf = QFont("Segoe UI")
        pf.setPixelSize(11)
        painter.setFont(pf)
        painter.setPen(QColor(MUTED))
        lang_tag = f"{item.lang}  ·  " if item.lang else ""
        painter.drawText(pages_rect, Qt.AlignRight | Qt.AlignVCenter,
                         f"{lang_tag}{len(item.pages)} стр.")

        # Folder / chapter name
        text_left = thumb_rect.right() + 14
        text_w = max(80, range_rect.left() - text_left - 12)
        tf = QFont("Segoe UI")
        tf.setPixelSize(14)
        tf.setWeight(QFont.DemiBold)
        painter.setFont(tf)
        painter.setPen(QColor(TEXT))
        name = Path(item.path).name
        name_rect = QRect(text_left, rect.top() + 13, text_w, 24)
        painter.drawText(name_rect, Qt.AlignLeft | Qt.AlignVCenter,
                         painter.fontMetrics().elidedText(name, Qt.ElideMiddle, text_w))

        sub_rect = QRect(text_left, rect.top() + 39, text_w, 20)
        painter.setFont(pf)
        painter.setPen(QColor(GOLD if item.offline else MUTED))
        sub = "Источник недоступен" if item.offline else (
            f"{item.author or 'Без автора'}   ·   {human_size(item.size)}"
            + ("   ·   Архив" if item.is_archive else "")
        )
        painter.drawText(sub_rect, Qt.AlignLeft | Qt.AlignVCenter,
                         painter.fontMetrics().elidedText(sub, Qt.ElideRight, text_w))
        painter.restore()


class ChapterListWidget(QListWidget):
    """Supports both internal Drag-and-Drop reordering and dropping folders/ZIPs from Explorer."""

    reordered = Signal()
    external_paths_dropped = Signal(list)

    def __init__(self, parent=None):
        super().__init__(parent)
        self.setObjectName("clean")
        self.setDragEnabled(True)
        self.setAcceptDrops(True)
        self.setDropIndicatorShown(True)
        self.setDragDropMode(QAbstractItemView.InternalMove)
        self.setDefaultDropAction(Qt.MoveAction)
        self.setSelectionMode(QAbstractItemView.SingleSelection)
        self.setItemDelegate(ChapterRowDelegate(self))
        self.setMouseTracking(True)
        self.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)

    def dragEnterEvent(self, event):
        if event.mimeData().hasUrls():
            event.acceptProposedAction()
        else:
            super().dragEnterEvent(event)

    def dragMoveEvent(self, event):
        if event.mimeData().hasUrls():
            event.acceptProposedAction()
        else:
            super().dragMoveEvent(event)

    def dropEvent(self, event):
        if event.mimeData().hasUrls():
            paths = [u.toLocalFile() for u in event.mimeData().urls() if u.isLocalFile()]
            if paths:
                self.external_paths_dropped.emit(paths)
            event.acceptProposedAction()
            return
        super().dropEvent(event)
        self.reordered.emit()


def pick_items_dialog(parent, all_items, already_uids):
    """Simple visual picker to add chapters from the scanned library."""
    d = QDialog(parent)
    d.setWindowTitle("Добавить главы в сборку")
    d.resize(760, 560)
    layout = QVBoxLayout(d)
    layout.setContentsMargins(20, 18, 20, 18)
    layout.setSpacing(12)
    layout.addWidget(label("Добавить папки или архивы", "headline"))

    search = QLineEdit()
    search.setPlaceholderText("Поиск по автору или названию…")
    search.setClearButtonEnabled(True)
    layout.addWidget(search)

    listing = QListWidget()
    listing.setSelectionMode(QAbstractItemView.NoSelection)
    available = [it for it in all_items if it.uid not in already_uids and not it.offline]
    available.sort(key=lambda it: (natural(it.author or "\uffff"), natural(it.path)))
    for it in available:
        prefix = f"[{it.author}] " if it.author else ""
        cell = QListWidgetItem(f"{prefix}{Path(it.path).name}   ·   {len(it.pages)} стр.")
        cell.setData(Qt.UserRole, it)
        cell.setCheckState(Qt.Unchecked)
        cell.setToolTip(it.path)
        listing.addItem(cell)
    layout.addWidget(listing, 1)

    def filter_rows():
        q = key(search.text())
        for i in range(listing.count()):
            cell = listing.item(i)
            it = cell.data(Qt.UserRole)
            match = not q or q in key(f"{it.author} {it.title} {Path(it.path).name}")
            cell.setHidden(not match and cell.checkState() != Qt.Checked)

    search.textChanged.connect(filter_rows)
    add_btn = button("Добавить выбранные", d.accept, "add", "primary")
    add_btn.setEnabled(False)

    def on_change():
        n = sum(listing.item(i).checkState() == Qt.Checked for i in range(listing.count()))
        add_btn.setEnabled(n > 0)
        add_btn.setText(f"Добавить ({n})" if n else "Добавить выбранные")

    listing.itemChanged.connect(on_change)
    layout.addLayout(row(None, button("Отмена", d.reject), add_btn))
    if d.exec() == QDialog.Accepted:
        return [listing.item(i).data(Qt.UserRole) for i in range(listing.count())
                if listing.item(i).checkState() == Qt.Checked]
    return []


class BuilderView(QWidget):
    """Visual drag-and-drop chapter assembler."""

    build_requested = Signal(dict)        # {title, author, items, archive, active_sid}
    queue_changed = Signal(int)           # number of chapters queued
    online_requested = Signal()
    ai_requested = Signal()
    external_drop = Signal(list)          # list[str] paths from Explorer
    choose_target_requested = Signal()
    reveal_item_requested = Signal(object)  # Item
    open_relations_requested = Signal(object)  # Item
    mcp_proposal_open = Signal(dict)        # proposal dict from MCP propose_builder_order
    mcp_proposal_dismiss = Signal(str)      # proposal id

    def __init__(self, parent=None):
        super().__init__(parent)
        self.all_items = []
        self.detected_series = []
        self.config = {}
        self.active_sid = None
        self.active_plan = None

        layout = QVBoxLayout(self)
        layout.setContentsMargins(24, 16, 24, 14)
        layout.setSpacing(12)

        # --- Top metadata card ---
        meta_card, ml = panel("card", 10, 16)
        self.title_edit = QLineEdit()
        self.title_edit.setPlaceholderText("Название истории (так будет называться итоговая папка)")
        self.author_edit = QLineEdit()
        self.author_edit.setPlaceholderText("Имя автора (если пусто — «Без автора»)")
        self.title_edit.textChanged.connect(self._refresh_summary)
        self.author_edit.textChanged.connect(self._refresh_summary)

        fields = QHBoxLayout()
        fields.setSpacing(10)
        fields.addWidget(self.title_edit, 3)
        fields.addWidget(self.author_edit, 2)
        ml.addLayout(fields)

        self.dest_preview = label("", "tiny")
        self.dest_preview.setMinimumWidth(80)
        self.dest_preview.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Preferred)
        self.pick_dest_btn = button("Папка каталога…", self.choose_target_requested.emit, "folder", "flat")
        dest_row = QHBoxLayout()
        dest_row.setSpacing(10)
        dest_row.addWidget(self.dest_preview, 1)
        dest_row.addWidget(self.pick_dest_btn)
        ml.addLayout(dest_row)
        layout.addWidget(meta_card)

        # --- Quick toolbar ---
        self.series_combo = QComboBox()
        self.series_combo.setMinimumWidth(210)
        self.series_combo.setToolTip("Быстро загрузить автоматически найденную серию")
        self.series_combo.activated.connect(self._load_detected_series)

        self.btn_add = button("Добавить главы", self._add_from_library, "add")
        self.btn_online = button(
            "Найти порядок на сайтах",
            self.online_requested.emit,
            "globe",
            tip="Автоматически проверить все главы на DLsite, E-Hentai, Chaika, AniList и сверить расхождения",
        )
        self.btn_ai = button(
            "Порядок с ИИ",
            self.ai_requested.emit,
            "sparkle",
            tip="Проверить порядок через Antigravity, Codex, Unsloth (Studio / GGUF), облачный API или локальный ИИ",
        )
        self.btn_clear = button("Очистить", self.clear_queue, role="flat")

        layout.addLayout(row(
            self.btn_add,
            self.series_combo,
            None,
            self.btn_online,
            self.btn_ai,
            self.btn_clear,
        ))

        # --- Incoming External AI / MCP Order Proposal Banner ---
        self._pending_mcp_proposal = None
        self.mcp_banner, mbl = panel("card", 10, 10, horizontal=True)
        self.mcp_banner_lbl = label("", "good", True)
        self.mcp_banner_lbl.setMinimumWidth(120)
        self.mcp_banner_lbl.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Preferred)
        mbl.addWidget(self.mcp_banner_lbl, 1)
        mbl.addWidget(button("Открыть и применить", self._open_mcp_proposal, "sparkle", "primary"))
        mbl.addWidget(button("Скрыть", self._dismiss_mcp_proposal, "close", "flat"))
        self.mcp_banner.hide()
        layout.addWidget(self.mcp_banner)

        # --- Chapters Drag-and-Drop List ---
        self.empty_hint = label(
            "Перетащите сюда папки или архивы из Проводника,\n"
            "либо выберите главы на вкладке «Библиотека» и нажмите «Собрать вместе».",
            "muted", True,
        )
        self.empty_hint.setAlignment(Qt.AlignCenter)
        layout.addWidget(self.empty_hint)

        self.chapters = ChapterListWidget()
        self.chapters.reordered.connect(self._renumber_rows)
        self.chapters.external_paths_dropped.connect(self.external_drop.emit)
        self.chapters.currentRowChanged.connect(self._update_row_actions)
        self.chapters.itemDoubleClicked.connect(lambda cell: self._view_current())
        self.chapters.setContextMenuPolicy(Qt.CustomContextMenu)
        self.chapters.customContextMenuRequested.connect(self._show_chapter_menu)
        layout.addWidget(self.chapters, 1)

        # --- Row actions strip ---
        self.btn_up = button("", lambda: self._shift(-1), "up", "mini", "Поднять выше")
        self.btn_down = button("", lambda: self._shift(1), "down", "mini", "Опустить ниже")
        self.btn_view = button("Листать", self._view_current, "eye", "flat")
        self.btn_seam = button("Стык глав", self._check_seam, "compare", "flat",
                               "Показать последнюю страницу этой главы и первую страницу следующей")
        self.btn_remove = button("Убрать из списка", self._remove_current, "trash", "flat")
        layout.addLayout(row(
            self.btn_up, self.btn_down, self.btn_view, self.btn_seam, self.btn_remove, None,
        ))

        # --- Bottom build bar ---
        bar, bl = panel("card", 10, 12, horizontal=True)
        self.stats = label("Добавьте хотя бы одну главу", "muted")
        self.archive_box = QComboBox()
        self.archive_box.addItem("Только папка", "")
        self.archive_box.addItem("Папка + CBZ", ".cbz")
        self.archive_box.addItem("Папка + ZIP", ".zip")
        self.build_btn = button("Собрать в каталог", self._trigger_build, "build", "primary")
        bl.addWidget(self.stats, 1)
        bl.addWidget(self.archive_box)
        bl.addWidget(self.build_btn)
        layout.addWidget(bar)

        self._renumber_rows()

    def set_context(self, all_items, detected_series, config):
        self.all_items = list(all_items)
        self.detected_series = [s for s in detected_series if len(s.slots) >= 2 and not s.hidden]
        self.config = dict(config)

        # Sync archive default only when queue is empty
        if self.chapters.count() == 0:
            idx = self.archive_box.findData(self.config.get("archive", ""))
            if idx >= 0:
                self.archive_box.setCurrentIndex(idx)

        self.series_combo.blockSignals(True)
        self.series_combo.clear()
        self.series_combo.addItem("Авто-серии из библиотеки…", None)
        for s in self.detected_series:
            who = f" · {s.author}" if s.author else ""
            self.series_combo.addItem(f"{s.title}{who} ({len(s.slots)} гл.)", s)
        self.series_combo.setVisible(bool(self.detected_series))
        self.series_combo.blockSignals(False)

        # Refresh queued item snapshots if library re-scanned
        by_uid = {it.uid: it for it in self.all_items}
        for i in range(self.chapters.count()):
            cell = self.chapters.item(i)
            it = cell.data(ROLE_CHAPTER)
            if it.uid in by_uid:
                cell.setData(ROLE_CHAPTER, by_uid[it.uid])
        self._renumber_rows()

    def load_items(self, items, *, title="", author="", replace_queue=False, active_sid=None, active_plan=None):
        if replace_queue:
            self.chapters.clear()
            self.active_sid = active_sid
            self.active_plan = active_plan
        existing = {self.chapters.item(i).data(ROLE_CHAPTER).uid for i in range(self.chapters.count())}
        added = 0
        for it in items:
            if it.uid in existing:
                continue
            existing.add(it.uid)
            cell = QListWidgetItem()
            cell.setData(ROLE_CHAPTER, it)
            cell.setToolTip(it.path)
            self.chapters.addItem(cell)
            added += 1
        if title:
            self.title_edit.setText(title)
        elif not self.title_edit.text().strip() and items:
            self.title_edit.setText(items[0].title or Path(items[0].path).stem)
        if author:
            self.author_edit.setText(author)
        elif not self.author_edit.text().strip():
            first_author = next((it.author for it in items if it.author), "")
            if first_author:
                self.author_edit.setText(first_author)
        if active_plan:
            idx = self.archive_box.findData(active_plan.get("archive", ""))
            if idx >= 0:
                self.archive_box.setCurrentIndex(idx)
        self._renumber_rows()
        if added and self.chapters.currentRow() < 0:
            self.chapters.setCurrentRow(0)

    def queued_items(self):
        return [self.chapters.item(i).data(ROLE_CHAPTER) for i in range(self.chapters.count())]

    def set_mcp_proposal(self, proposal):
        self._pending_mcp_proposal = proposal
        if not proposal:
            self.mcp_banner.hide()
            return
        groups = proposal.get("groups") or []
        n_ch = sum(len(g.get("uids") or []) for g in groups)
        src = proposal.get("source") or "Внешний ИИ"
        summary = proposal.get("summary") or (groups[0].get("title") if groups else "Проверенный порядок")
        warns = proposal.get("warnings") or []
        w_note = f"  ·  предупреждений: {len(warns)}" if warns else ""
        self.mcp_banner_lbl.setText(
            f"{src} прислал порядок ({len(groups)} сер. / {n_ch} гл.){w_note}: {summary}"
        )
        self.mcp_banner.show()

    def _open_mcp_proposal(self):
        if self._pending_mcp_proposal:
            self.mcp_proposal_open.emit(self._pending_mcp_proposal)

    def _dismiss_mcp_proposal(self):
        if self._pending_mcp_proposal:
            pid = self._pending_mcp_proposal.get("id", "")
            self._pending_mcp_proposal = None
            self.mcp_banner.hide()
            if pid:
                self.mcp_proposal_dismiss.emit(pid)

    def clear_queue(self):
        self.chapters.clear()
        self.title_edit.clear()
        self.author_edit.clear()
        self.active_sid = None
        self.active_plan = None
        self._renumber_rows()

    def remove_uids(self, uids):
        bad = set(uids)
        changed = False
        for i in range(self.chapters.count() - 1, -1, -1):
            it = self.chapters.item(i).data(ROLE_CHAPTER)
            if it and it.uid in bad:
                self.chapters.takeItem(i)
                changed = True
        if changed:
            self._renumber_rows()

    def _show_chapter_menu(self, pos):
        cell = self.chapters.itemAt(pos)
        if cell is None:
            return
        row_idx = self.chapters.row(cell)
        self.chapters.setCurrentRow(row_idx)
        it = cell.data(ROLE_CHAPTER)
        n = self.chapters.count()
        menu = QMenu(self)
        menu.addAction(icon("eye"), "Листать страницы", self._view_current)
        menu.addAction(icon("graph"), "Связи (граф продолжений)", lambda: self.open_relations_requested.emit(it))
        if row_idx < n - 1:
            menu.addAction(icon("compare"), "Проверить стык со следующей главой", self._check_seam)
        menu.addSeparator()
        if row_idx > 0:
            menu.addAction(icon("up"), "Поднять выше", lambda: self._shift(-1))
        if row_idx < n - 1:
            menu.addAction(icon("down"), "Опустить ниже", lambda: self._shift(1))
        menu.addSeparator()
        menu.addAction(icon("folder"), "Открыть папку",
                       lambda: dialogs.open_dir(Path(it.path).parent if it.is_archive else Path(it.path)))
        menu.addAction(icon("open"), "Показать в Проводнике", lambda: self.reveal_item_requested.emit(it))
        menu.addSeparator()
        menu.addAction(icon("trash", "#ef7d8a"), "Убрать из очереди сборки", self._remove_current)
        menu.exec(self.chapters.viewport().mapToGlobal(pos))

    def _load_detected_series(self, index):
        s = self.series_combo.itemData(index)
        if s is None:
            return
        items = [sl.selected or sl.options[0] for sl in s.slots if not sl.excluded]
        self.load_items(items, title=s.title, author=s.author, replace_queue=True,
                        active_sid=s.sid if s.active else None, active_plan=s.active)
        self.series_combo.setCurrentIndex(0)

    def _add_from_library(self):
        already = {it.uid for it in self.queued_items()}
        picked = pick_items_dialog(self, self.all_items, already)
        if picked:
            self.load_items(picked)

    def _shift(self, delta):
        row_idx = self.chapters.currentRow()
        new_idx = row_idx + delta
        if row_idx < 0 or not 0 <= new_idx < self.chapters.count():
            return
        cell = self.chapters.takeItem(row_idx)
        self.chapters.insertItem(new_idx, cell)
        self.chapters.setCurrentRow(new_idx)
        self._renumber_rows()

    def _remove_current(self):
        row_idx = self.chapters.currentRow()
        if row_idx >= 0:
            self.chapters.takeItem(row_idx)
            self._renumber_rows()

    def _view_current(self):
        row_idx = self.chapters.currentRow()
        if row_idx >= 0:
            PageViewer(self, self.chapters.item(row_idx).data(ROLE_CHAPTER)).exec()

    def _check_seam(self):
        row_idx = self.chapters.currentRow()
        if 0 <= row_idx < self.chapters.count() - 1:
            left = self.chapters.item(row_idx).data(ROLE_CHAPTER)
            right = self.chapters.item(row_idx + 1).data(ROLE_CHAPTER)
            SeamViewer(self, left, right).exec()

    def _renumber_rows(self):
        items = self.queued_items()
        total_pages = sum(len(it.pages) for it in items)
        min_digits = self.config.get("page_digits", 3)
        width = max(min_digits, len(str(total_pages))) if total_pages else min_digits
        cursor = 1
        for i in range(self.chapters.count()):
            cell = self.chapters.item(i)
            it = cell.data(ROLE_CHAPTER)
            end = cursor + len(it.pages) - 1
            cell.setData(ROLE_INDEX, i + 1)
            cell.setData(ROLE_RANGE, f"{cursor:0{width}d}–{end:0{width}d}" if it.pages else "0 стр.")
            cursor = end + 1
        self.chapters.viewport().update()
        self.empty_hint.setVisible(not items)
        self.chapters.setVisible(bool(items))
        self.btn_clear.setEnabled(bool(items))
        self.queue_changed.emit(len(items))
        self._update_row_actions()
        self._refresh_summary()

    def _update_row_actions(self, *_):
        idx = self.chapters.currentRow()
        n = self.chapters.count()
        has = 0 <= idx < n
        self.btn_up.setEnabled(has and idx > 0)
        self.btn_down.setEnabled(has and idx < n - 1)
        self.btn_view.setEnabled(has)
        self.btn_seam.setEnabled(has and idx < n - 1)
        self.btn_remove.setEnabled(has)

    def _refresh_summary(self):
        items = self.queued_items()
        title = self.title_edit.text().strip()
        author = self.author_edit.text().strip()
        target = self.config.get("target", "")
        layout_mode = self.config.get("catalog_layout", CATALOG_AUTHOR_FOLDER)

        if target and title:
            author_sub, folder_name = catalog_destination(title, author, layout_mode)
            dest = (Path(target) / author_sub / folder_name) if author_sub else (Path(target) / folder_name)
            self.dest_preview.setText(f"Папка результата:  {dest}")
            self.dest_preview.setToolTip(str(dest))
        elif not target:
            self.dest_preview.setText("Папка общего каталога ещё не выбрана — укажите один раз через «Папка каталога…»")
            self.dest_preview.setToolTip("")
        else:
            self.dest_preview.setText("Введите название истории сверху")
            self.dest_preview.setToolTip("")

        total_pages = sum(len(it.pages) for it in items)
        total_size = sum(it.size for it in items)
        min_digits = self.config.get("page_digits", 3)
        width = max(min_digits, len(str(total_pages))) if total_pages else min_digits
        if items:
            self.stats.setText(
                f"Глав: {len(items)}   ·   Страниц: {total_pages} ({1:0{width}d}–{total_pages:0{width}d})   ·   {human_size(total_size)}"
            )
        else:
            self.stats.setText("Добавьте хотя бы одну главу")

        has_offline = any(it.offline for it in items)
        ready = bool(items and title and safe_name(title) and not has_offline)
        self.build_btn.setEnabled(ready)
        self.build_btn.setText("Обновить в каталоге" if self.active_plan else "Собрать в каталог")

    def _trigger_build(self):
        items = self.queued_items()
        title = self.title_edit.text().strip()
        author = self.author_edit.text().strip()
        if not items or not title:
            return
        self.build_requested.emit({
            "title": title,
            "author": author,
            "items": items,
            "archive": self.archive_box.currentData(),
            "active_sid": self.active_sid,
            "active_plan": self.active_plan,
        })
