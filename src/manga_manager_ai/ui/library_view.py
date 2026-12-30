"""Minimalist Library tab: Authors sidebar + Smart Search & Filters + Cover Card Grid."""
from collections import Counter
import json
from pathlib import Path

from PySide6.QtCore import QEvent, QMimeData, QPoint, QRect, QSize, Qt, Signal
from PySide6.QtGui import QColor, QDrag, QFont, QPainter, QPainterPath, QPen
from PySide6.QtWidgets import (QAbstractItemView, QAbstractSpinBox, QApplication, QComboBox,
                               QHBoxLayout, QLineEdit, QListView, QListWidget, QListWidgetItem,
                               QMenu, QPushButton, QScrollArea, QSizePolicy, QSpinBox,
                               QStyledItemDelegate, QStyle, QVBoxLayout, QWidget)

from . import dialogs
from .style import (BORDER, CARD, CARD_HOVER, GOLD, MINT, MUTED, PURPLE, TEXT,
                    button, icon, label, load_cover, panel, row)
from .viewer import PageViewer
from ..core.authors import (build_author_display_map, find_duplicate_author_candidates,
                            suggest_authors_from_library)
from ..core.parser import canonical_author_key, key, natural
from ..core.planner import human_size
from ..core.search import (SearchFilter, collect_facets, filter_and_sort,
                           item_tags, normalize_tags)

_AUTHOR_MIME = "application/x-mma-author-keys"

CARD_W = 188
CARD_H = 294
COVER_W = 168
COVER_H = 216
CHECK_RECT = QRect(16, 16, 24, 24)

ROLE_ITEM = Qt.UserRole
ROLE_CHECKED = Qt.UserRole + 1
ROLE_IN_READY = Qt.UserRole + 2
ROLE_AUTHOR_DISPLAY = Qt.UserRole + 3

PAGE_PRESETS = [
    ("≤ 30", None, 30),
    ("31–100", 31, 100),
    ("100+", 100, None),
    ("200+", 200, None),
]


class CoverCardDelegate(QStyledItemDelegate):
    """Smooth 60-FPS cover card renderer for large manga collections."""

    def sizeHint(self, option, index):
        return QSize(CARD_W + 12, CARD_H + 12)

    def paint(self, painter: QPainter, option, index):
        item = index.data(ROLE_ITEM)
        if item is None:
            return
        checked = bool(index.data(ROLE_CHECKED))
        in_ready = bool(index.data(ROLE_IN_READY))
        author_display = index.data(ROLE_AUTHOR_DISPLAY) or ""

        painter.save()
        painter.setRenderHint(QPainter.Antialiasing)
        painter.setRenderHint(QPainter.SmoothPixmapTransform)

        rect = option.rect.adjusted(6, 6, -6, -6)
        selected = bool(option.state & QStyle.State_Selected)
        hover = bool(option.state & QStyle.State_MouseOver)

        # Card background & border
        bg = QColor("#24203a" if checked else (CARD_HOVER if hover or selected else CARD))
        border_col = QColor(PURPLE if (checked or selected) else ("#3a425c" if hover else BORDER))
        painter.setBrush(bg)
        painter.setPen(QPen(border_col, 1.5 if (checked or selected) else 1.0))
        painter.drawRoundedRect(rect, 12, 12)

        # Cover image area
        cov_rect = QRect(rect.left() + 10, rect.top() + 10, COVER_W, COVER_H)
        clip = QPainterPath()
        clip.addRoundedRect(cov_rect, 8, 8)
        painter.save()
        painter.setClipPath(clip)
        painter.fillRect(cov_rect, QColor("#0d0f15"))
        pix = load_cover(item, COVER_W, COVER_H)
        if pix and not pix.isNull():
            x = cov_rect.left() + (cov_rect.width() - pix.width()) // 2
            y = cov_rect.top() + (cov_rect.height() - pix.height()) // 2
            painter.drawPixmap(x, y, pix)
        else:
            painter.setPen(QColor(MUTED))
            painter.drawText(cov_rect, Qt.AlignCenter, "Нет обложки")
        painter.restore()

        # Selection checkbox badge (top-left of cover)
        chk = QRect(rect.left() + 16, rect.top() + 16, 22, 22)
        if checked or hover or selected:
            painter.setBrush(QColor(PURPLE if checked else "#161923cc"))
            painter.setPen(QPen(QColor(PURPLE if checked else "#9aa3be"), 1.5))
            painter.drawRoundedRect(chk, 6, 6)
            if checked:
                painter.setPen(QPen(QColor("#151126"), 2.2, Qt.SolidLine, Qt.RoundCap, Qt.RoundJoin))
                painter.drawLine(chk.left() + 5, chk.top() + 11, chk.left() + 9, chk.top() + 15)
                painter.drawLine(chk.left() + 9, chk.top() + 15, chk.left() + 17, chk.top() + 7)

        # Top-right compact badges (lang, archive, ready dot)
        badge_x = cov_rect.right() - 6
        badge_y = cov_rect.top() + 6
        badges = []
        if item.lang:
            badges.append((item.lang, "#2c2444", "#dfd3ff"))
        if item.is_archive:
            badges.append((Path(item.path).suffix.upper().lstrip("."), "#1f2e3a", "#95d3ff"))
        if in_ready:
            badges.append(("✓", "#19362d", MINT))
        bf = QFont("Segoe UI")
        bf.setPixelSize(11)
        bf.setWeight(QFont.DemiBold)
        painter.setFont(bf)
        fm = painter.fontMetrics()
        for text, bbg, bfg in badges:
            bw = fm.horizontalAdvance(text) + 12
            br = QRect(badge_x - bw, badge_y, bw, 20)
            painter.setPen(Qt.NoPen)
            painter.setBrush(QColor(bbg))
            painter.drawRoundedRect(br, 5, 5)
            painter.setPen(QColor(bfg))
            painter.drawText(br, Qt.AlignCenter, text)
            badge_x -= bw + 4

        # Title (2 lines)
        tf = QFont("Segoe UI")
        tf.setPixelSize(13)
        tf.setWeight(QFont.DemiBold)
        painter.setFont(tf)
        painter.setPen(QColor(TEXT))
        title_text = Path(item.path).stem if item.is_archive else Path(item.path).name
        if item.title and item.title.casefold() != title_text.casefold():
            display_title = item.title + (f" · {item.number}" if item.number else "")
        else:
            display_title = title_text
        title_rect = QRect(rect.left() + 10, cov_rect.bottom() + 8, COVER_W, 34)
        painter.drawText(title_rect, Qt.AlignLeft | Qt.AlignTop | Qt.TextWordWrap, display_title)

        # Subtitle (pages + author)
        sf = QFont("Segoe UI")
        sf.setPixelSize(11)
        painter.setFont(sf)
        painter.setPen(QColor(GOLD if not author_display else MUTED))
        sub = f"{len(item.pages)} стр.  ·  {author_display or 'Без автора'}"
        sub_rect = QRect(rect.left() + 10, rect.bottom() - 22, COVER_W, 18)
        painter.drawText(sub_rect, Qt.AlignLeft | Qt.AlignVCenter,
                         painter.fontMetrics().elidedText(sub, Qt.ElideRight, sub_rect.width()))
        painter.restore()


class AuthorListWidget(QListWidget):
    """Author sidebar supporting Ctrl/Shift multi-select and Drag-and-Drop author merging."""

    merge_dropped = Signal(list, str)  # dragged author_keys, target author_key

    def __init__(self, parent=None):
        super().__init__(parent)
        self._drop_target_row = -1
        self.setSelectionMode(QAbstractItemView.ExtendedSelection)
        self.setDragEnabled(True)
        self.setAcceptDrops(True)
        self.setDragDropMode(QAbstractItemView.DragDrop)
        self.setDefaultDropAction(Qt.MoveAction)
        self.setDropIndicatorShown(False)

    def selected_author_keys(self) -> list[str]:
        out = []
        for it in self.selectedItems():
            ak = it.data(Qt.UserRole)
            if ak and ak not in ("__all__", "__none__") and ak not in out:
                out.append(ak)
        return out

    def startDrag(self, supported_actions):
        keys = self.selected_author_keys()
        if not keys:
            cur = self.currentItem()
            ak = cur.data(Qt.UserRole) if cur else None
            if ak and ak not in ("__all__", "__none__"):
                keys = [ak]
        if not keys:
            return
        mime = QMimeData()
        mime.setData(_AUTHOR_MIME, json.dumps(keys, ensure_ascii=False).encode("utf-8"))
        drag = QDrag(self)
        drag.setMimeData(mime)
        drag.exec(Qt.MoveAction)
        self._set_drop_row(-1)

    def _set_drop_row(self, row_idx: int):
        if self._drop_target_row != row_idx:
            self._drop_target_row = row_idx
            self.viewport().update()

    def _dragged_keys_from(self, event) -> list[str]:
        md = event.mimeData()
        if not md or not md.hasFormat(_AUTHOR_MIME):
            return []
        try:
            raw = bytes(md.data(_AUTHOR_MIME)).decode("utf-8")
            vals = json.loads(raw)
            return [str(v) for v in vals if v] if isinstance(vals, list) else []
        except (ValueError, UnicodeDecodeError):
            return []

    def dragEnterEvent(self, event):
        if self._dragged_keys_from(event):
            event.acceptProposedAction()
        else:
            event.ignore()

    def dragMoveEvent(self, event):
        dragged = self._dragged_keys_from(event)
        if not dragged:
            event.ignore()
            return
        pos = event.position().toPoint() if hasattr(event, "position") else event.pos()
        target = self.itemAt(pos)
        ak = target.data(Qt.UserRole) if target else None
        if target and ak and ak not in ("__all__", "__none__") and ak not in dragged:
            self._set_drop_row(self.row(target))
            event.acceptProposedAction()
        else:
            self._set_drop_row(-1)
            event.ignore()

    def dragLeaveEvent(self, event):
        self._set_drop_row(-1)
        super().dragLeaveEvent(event)

    def dropEvent(self, event):
        dragged = self._dragged_keys_from(event)
        self._set_drop_row(-1)
        if not dragged:
            event.ignore()
            return
        pos = event.position().toPoint() if hasattr(event, "position") else event.pos()
        target = self.itemAt(pos)
        target_key = target.data(Qt.UserRole) if target else None
        if target and target_key and target_key not in ("__all__", "__none__") and target_key not in dragged:
            event.acceptProposedAction()
            self.merge_dropped.emit(dragged, target_key)
        else:
            event.ignore()

    def paintEvent(self, event):
        super().paintEvent(event)
        if 0 <= self._drop_target_row < self.count():
            item = self.item(self._drop_target_row)
            rect = self.visualItemRect(item).adjusted(2, 1, -2, -1)
            if rect.isValid():
                painter = QPainter(self.viewport())
                painter.setRenderHint(QPainter.Antialiasing)
                painter.setBrush(QColor(159, 133, 255, 55))
                painter.setPen(QPen(QColor(PURPLE), 1.8))
                painter.drawRoundedRect(rect, 8, 8)
                painter.end()


class LibraryView(QWidget):
    """Browse all scanned folders & archives by Author with Smart Search & Cover Cards."""

    send_to_builder = Signal(list)               # list[Item]
    request_edit = Signal(object)                # Item
    request_online_lookup = Signal(object)       # Item
    request_auto_identify_items = Signal(list)   # list[Item] (1-click no-AI author+tags)
    request_ai_identify_items = Signal(list)     # list[Item] (AI-with-internet author lookup)
    request_batch_identify = Signal(list)        # list[Item]
    request_batch_tags = Signal(list, str)       # list[Item], scope_label
    request_rename_item = Signal(object)         # Item
    request_delete_items = Signal(list)          # list[Item]
    request_reveal_item = Signal(object)         # Item
    request_rename_author = Signal(str, str)     # canonical_key, display_name
    request_merge_authors = Signal(list, str)    # source_keys, default_target_key
    request_pick_merge_target = Signal(str)      # source_key
    request_find_duplicate_authors = Signal()
    request_unmerge_author = Signal(str, str)    # canonical_key, display_name
    request_assign_library_authors = Signal(list)  # list[(Item, author_name)]
    request_open_library_suggestions = Signal()
    request_open_author_graph = Signal(str)      # canonical_key
    request_open_item_graph = Signal(object)     # Item

    def __init__(self, parent=None):
        super().__init__(parent)
        self.all_items = []
        self.ready_uids = set()
        self.work_meta = {}
        self.author_display_map = {}        # canonical_author_key -> display name
        self.author_alias_counts = {}       # canonical_author_key -> number of merged aliases
        self.duplicate_pairs = []           # detected DuplicateAuthorPair list
        self.library_author_suggestions = []  # detected TitleAuthorSuggestion list for unassigned items
        self.library_suggestions_by_uid = {}  # uid -> TitleAuthorSuggestion
        self.checked_uids = set()
        self.current_filter_author = "__all__"
        self.selected_author_keys = []      # when 2+ real authors selected with Ctrl/Shift
        self.selected_tags = []             # clicked include tags (casefold-deduped)
        self.excluded_tags = []             # Ctrl-clicked / right-clicked exclude tags
        self._page_preset_btns = []
        self._tag_chip_btns = []

        root = QHBoxLayout(self)
        root.setContentsMargins(0, 0, 0, 0)
        root.setSpacing(0)

        # --- Left sidebar: Authors ---
        side, side_l = panel("side", 10)
        side.setFixedWidth(256)
        side_l.setContentsMargins(14, 16, 14, 14)

        self.author_search = QLineEdit()
        self.author_search.setPlaceholderText("Найти автора…")
        self.author_search.setClearButtonEnabled(True)
        self.author_search.addAction(icon("user", MUTED), QLineEdit.LeadingPosition)
        self.author_search.textChanged.connect(self._rebuild_authors)
        side_l.addWidget(self.author_search)

        self.dupes_btn = button(
            "Дубли",
            lambda: self.request_find_duplicate_authors.emit(),
            "merge",
            "chip",
            "Найти похожих авторов и объединить дубликаты в 1 клик.\n"
            "Также можно перетащить одного автора на другого мышкой или выделить нескольких через Ctrl+клик.",
        )
        side_l.addLayout(row(label("Авторы", "tiny"), None, self.dupes_btn, space=4))

        self.authors = AuthorListWidget()
        self.authors.setObjectName("authors")
        self.authors.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        self.authors.setContextMenuPolicy(Qt.CustomContextMenu)
        self.authors.customContextMenuRequested.connect(self._show_author_menu)
        self.authors.currentItemChanged.connect(self._on_author_changed)
        self.authors.itemSelectionChanged.connect(self._on_author_selection_changed)
        self.authors.merge_dropped.connect(self._on_authors_dropped)
        side_l.addWidget(self.authors, 1)

        self.merge_sel_btn = button(
            "Объединить (2)",
            self._trigger_merge_selected_authors,
            "merge",
            "primary",
            "Объединить выделенных авторов в один раздел",
        )
        self.merge_sel_btn.hide()
        side_l.addWidget(self.merge_sel_btn)
        root.addWidget(side)

        # --- Right main area: Header + Smart Search + Collapsible Filters + Cover Grid + Action Strip ---
        main_w, main_l = panel(spacing=0)
        root.addWidget(main_w, 1)

        head_w, head_l = panel(spacing=10)
        head_l.setContentsMargins(20, 14, 20, 10)

        # Row 1: Title, count, batch/selection actions
        self.heading = label("Вся библиотека", "headline")
        self.count_tag = label("0", "tag")

        self.batch_find_btn = button(
            "Найти всех в сети", self._trigger_batch_identify, "globe", "primary",
            "Автоматически найти авторов, японские названия и теги по всем сайтам без траты токенов ИИ",
        )
        self.batch_find_btn.hide()
        self.batch_tags_btn = button(
            "Подтянуть теги", self._trigger_batch_tags, "tag", "flat",
            "Автоматически загрузить теги и жанры из интернета для папок без тегов (или отмеченных галочками)",
        )
        self.select_all_btn = button("Выбрать все", self._toggle_select_visible, role="flat")
        self.assemble_btn = button("Собрать выбранные", self._send_checked, "build", "primary")
        self.assemble_btn.hide()
        self.clear_sel_btn = button("Снять выбор", self._clear_checked, role="flat")
        self.clear_sel_btn.hide()

        head_l.addLayout(row(
            self.heading, self.count_tag, None,
            self.batch_find_btn, self.batch_tags_btn,
            self.select_all_btn, self.clear_sel_btn, self.assemble_btn,
        ))

        # Row 2: Prominent Smart Search Bar + Sort + Collapsible Filter toggle
        self.search = QLineEdit()
        self.search.setPlaceholderText("Умный поиск: название, автор, #тег, стр:30-100, язык:ru, -слово…")
        self.search.setClearButtonEnabled(True)
        self.search.addAction(icon("search", MUTED), QLineEdit.LeadingPosition)
        self.search.setToolTip(
            "Ищет по названию, японскому названию, автору, тегам, серии, заметкам и коду RJ.\n"
            "Примеры умных запросов:\n"
            "• фрирен #full color\n"
            "• стр:20-80  или  >100  или  от 50 стр\n"
            "• #романтика -#черновик  или  -слово\n"
            "• автор:имя   язык:ru   год:2025   формат:архив"
        )
        self.search.textChanged.connect(self._apply_grid)

        self.sort_box = QComboBox()
        self.sort_box.addItem("По автору", "author")
        self.sort_box.addItem("Больше страниц", "pages_desc")
        self.sort_box.addItem("Меньше страниц", "pages_asc")
        self.sort_box.addItem("По размеру", "size_desc")
        self.sort_box.addItem("Сначала новые", "date_desc")
        self.sort_box.addItem("По названию", "title")
        self.sort_box.currentIndexChanged.connect(self._apply_grid)

        self.filter_toggle_btn = button("Фильтры", self._toggle_filter_panel, "filter", "filter_btn",
                                        "Открыть панель фильтров по страницам, тегам, языку и формату")
        self.reset_filters_btn = button("Сбросить", self.reset_filters, "reset", "flat",
                                        "Сбросить поиск и все активные фильтры")
        self.reset_filters_btn.hide()

        head_l.addLayout(row(
            self.search, self.sort_box, self.filter_toggle_btn, self.reset_filters_btn,
        ))

        # Row 3: Collapsible Smart Filter Panel (hidden by default to keep UI clean!)
        self.filter_panel, fl = panel("filterbar", spacing=9, margin=12)
        self.filter_panel.hide()

        # Sub-row A: Pages range + Quick page presets + Language + Format + Status
        self.min_pages_spin = QSpinBox()
        self.min_pages_spin.setRange(0, 9999)
        self.min_pages_spin.setButtonSymbols(QAbstractSpinBox.NoButtons)
        self.min_pages_spin.setSpecialValueText("От")
        self.min_pages_spin.setFixedWidth(64)
        self.min_pages_spin.setAlignment(Qt.AlignCenter)
        self.min_pages_spin.valueChanged.connect(self._on_pages_spin_changed)

        self.max_pages_spin = QSpinBox()
        self.max_pages_spin.setRange(0, 9999)
        self.max_pages_spin.setButtonSymbols(QAbstractSpinBox.NoButtons)
        self.max_pages_spin.setSpecialValueText("До")
        self.max_pages_spin.setFixedWidth(64)
        self.max_pages_spin.setAlignment(Qt.AlignCenter)
        self.max_pages_spin.valueChanged.connect(self._on_pages_spin_changed)

        preset_widgets = [label("Страницы:", "tiny"), self.min_pages_spin, label("–", "tiny"), self.max_pages_spin]
        for title_txt, lo, hi in PAGE_PRESETS:
            b = QPushButton(title_txt)
            b.setObjectName("chip")
            b.setCursor(Qt.PointingHandCursor)
            b.setAutoDefault(False)
            b.clicked.connect(lambda _=False, a=lo, c=hi: self._toggle_page_preset(a, c))
            self._page_preset_btns.append((b, lo, hi))
            preset_widgets.append(b)

        self.lang_filter = QComboBox()
        self.lang_filter.addItem("Любой язык", "all")
        self.lang_filter.currentIndexChanged.connect(self._apply_grid)

        self.format_filter = QComboBox()
        self.format_filter.addItem("Все форматы", "all")
        self.format_filter.addItem("Только папки", "folder")
        self.format_filter.addItem("Только архивы", "archive")
        self.format_filter.currentIndexChanged.connect(self._apply_grid)

        self.status_filter = QComboBox()
        self.status_filter.addItem("Все папки", "all")
        self.status_filter.addItem("Ещё не собраны", "unsorted")
        self.status_filter.addItem("Уже в каталоге", "ready")
        self.status_filter.addItem("С тегами", "tagged")
        self.status_filter.addItem("Без тегов", "untagged")
        self.status_filter.currentIndexChanged.connect(self._apply_grid)

        fl.addLayout(row(*preset_widgets, None, self.lang_filter, self.format_filter, self.status_filter, space=6))

        # Sub-row B: Tags input + Clickable library tag chips
        self.tags_edit = QLineEdit()
        self.tags_edit.setPlaceholderText("Теги через запятую…")
        self.tags_edit.setClearButtonEnabled(True)
        self.tags_edit.setFixedWidth(210)
        self.tags_edit.addAction(icon("tag", MUTED), QLineEdit.LeadingPosition)
        self.tags_edit.textChanged.connect(self._apply_grid)

        self.tag_chips_wrap = QWidget()
        self.tag_chips_layout = QHBoxLayout(self.tag_chips_wrap)
        self.tag_chips_layout.setContentsMargins(0, 0, 0, 0)
        self.tag_chips_layout.setSpacing(6)
        self.tag_chips_layout.addStretch()

        self.tag_scroll = QScrollArea()
        self.tag_scroll.setWidgetResizable(True)
        self.tag_scroll.setFixedHeight(32)
        self.tag_scroll.setVerticalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        self.tag_scroll.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        self.tag_scroll.setWidget(self.tag_chips_wrap)

        fl.addLayout(row(label("Теги:", "tiny"), self.tags_edit, self.tag_scroll, space=8))

        fl.addWidget(label(
            "Подсказка: в строке поиска можно писать сразу — например:  #романтика   #full_color   стр:30-100   >50   язык:ru   год:2025   -слово  (ПКМ по тегу — исключить)",
            "tiny",
        ))
        head_l.addWidget(self.filter_panel)
        main_l.addWidget(head_w)

        # Empty-search hint strip (shown only when filters yield 0 items)
        self.empty_strip, el = panel("card", 10, 14, horizontal=True)
        self.empty_label = label("По текущим условиям поиска ничего не нашлось.", "muted")
        el.addWidget(self.empty_label, 1)
        el.addWidget(button("Сбросить фильтры", self.reset_filters, "reset", "primary"))
        empty_wrap, ew_l = panel()
        ew_l.setContentsMargins(20, 4, 20, 4)
        ew_l.addWidget(self.empty_strip)
        self.empty_wrap = empty_wrap
        self.empty_wrap.hide()
        main_l.addWidget(self.empty_wrap)

        # Inline Library Title-Match Suggestions Strip (shown in "Без автора" when catalog titles match!)
        self.sugg_card, self.sugg_card_l = panel("card", 8, 12)
        sugg_wrap, sw_l = panel()
        sw_l.setContentsMargins(20, 0, 20, 8)
        sw_l.addWidget(self.sugg_card)
        self.sugg_wrap = sugg_wrap
        self.sugg_wrap.hide()
        main_l.addWidget(self.sugg_wrap)

        # Cover Grid
        self.grid = QListWidget()
        self.grid.setObjectName("clean")
        self.grid.setViewMode(QListView.IconMode)
        self.grid.setResizeMode(QListView.Adjust)
        self.grid.setMovement(QListView.Static)
        self.grid.setWrapping(True)
        self.grid.setSpacing(6)
        self.grid.setUniformItemSizes(True)
        self.grid.setMouseTracking(True)
        self.grid.setSelectionMode(QAbstractItemView.SingleSelection)
        self.grid.setContextMenuPolicy(Qt.CustomContextMenu)
        self.grid.customContextMenuRequested.connect(self._show_card_menu)
        self.grid.setItemDelegate(CoverCardDelegate(self.grid))
        self.grid.viewport().installEventFilter(self)
        self.grid.itemDoubleClicked.connect(self._open_viewer_for_cell)
        self.grid.currentItemChanged.connect(self._update_bottom_bar)
        grid_wrap, gw_l = panel()
        gw_l.setContentsMargins(14, 0, 14, 8)
        gw_l.addWidget(self.grid, 1)
        main_l.addWidget(grid_wrap, 1)

        # Clean bottom contextual strip
        self.bottom, bl = panel("bar", 10, horizontal=True)
        bl.setContentsMargins(20, 10, 20, 10)
        self.focused_title = label("Кликните по обложке для просмотра или отметьте галочками главы для сборки", "muted")
        self.focused_title.setMinimumWidth(100)
        self.focused_title.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Preferred)
        bl.addWidget(self.focused_title, 1)

        self.btn_add_build = button("В сборку", self._send_focused, "add", "primary")
        self.btn_view = button("Листать", self._view_focused, "eye")
        self.btn_relations = button("Связи", self._open_focused_graph, "graph",
                                    tip="Открыть граф связей для этой манги (продолжения, бонусы, переводы)")
        self.btn_online = button("Найти в сети", self._lookup_focused, "globe")
        self.btn_edit = button("Изменить", self._edit_focused, "edit", "flat")
        self.btn_folder = button("Папка", self._open_focused_dir, "open", "flat")
        for b in (self.btn_add_build, self.btn_view, self.btn_relations, self.btn_online, self.btn_edit, self.btn_folder):
            bl.addWidget(b)
        main_l.addWidget(self.bottom)
        self._update_bottom_bar()

    def set_data(self, items, ready_uids=(), work_meta=None, alias_counts=None):
        self.all_items = list(items)
        self.ready_uids = set(ready_uids)
        self.work_meta = dict(work_meta or {})
        self.author_alias_counts = dict(alias_counts or {})
        valid_uids = {it.uid for it in self.all_items}
        self.checked_uids.intersection_update(valid_uids)

        self.author_display_map = build_author_display_map(self.all_items)
        self.duplicate_pairs = find_duplicate_author_candidates(self.all_items, self.author_display_map)
        self.library_author_suggestions = suggest_authors_from_library(self.all_items, self.author_display_map)
        self.library_suggestions_by_uid = {s.item.uid: s for s in self.library_author_suggestions}
        n_dupes = len(self.duplicate_pairs)
        self.dupes_btn.setText(f"Дубли · {n_dupes}" if n_dupes else "Дубли")
        self.dupes_btn.setProperty("active", n_dupes > 0)
        self.dupes_btn.style().unpolish(self.dupes_btn)
        self.dupes_btn.style().polish(self.dupes_btn)

        self._rebuild_authors()
        self._rebuild_facets()
        self._apply_grid()

    def _display_author(self, item):
        if not item.author:
            return ""
        return self.author_display_map.get(canonical_author_key(item.author), item.author)

    def _rebuild_authors(self):
        prev = self.current_filter_author
        af = key(self.author_search.text())
        self.authors.blockSignals(True)
        self.authors.clear()

        counts = Counter()
        no_author = 0
        for it in self.all_items:
            if it.author:
                counts[canonical_author_key(it.author)] += 1
            else:
                no_author += 1

        def add_row(caption, data, tint=None):
            entry = QListWidgetItem(caption)
            entry.setData(Qt.UserRole, data)
            if tint:
                entry.setForeground(QColor(tint))
            self.authors.addItem(entry)

        if not af:
            add_row(f"Все работы  ({len(self.all_items)})", "__all__")
            if no_author:
                add_row(f"Без автора  ({no_author})", "__none__", GOLD)
        elif "без автора".startswith(af) and no_author:
            add_row(f"Без автора  ({no_author})", "__none__", GOLD)

        for ak in sorted(counts, key=lambda k: natural(self.author_display_map[k])):
            name = self.author_display_map[ak]
            if af and af not in key(name):
                continue
            add_row(f"{name}  ({counts[ak]})", ak)

        chosen = 0
        for i in range(self.authors.count()):
            if self.authors.item(i).data(Qt.UserRole) == prev:
                chosen = i
                break
        if self.authors.count():
            self.authors.setCurrentRow(chosen)
            self.current_filter_author = self.authors.item(chosen).data(Qt.UserRole)
        else:
            self.current_filter_author = "__all__"
        self.selected_author_keys = []
        self.merge_sel_btn.hide()
        self.authors.blockSignals(False)
        if self.all_items:
            self._apply_grid()

    def _rebuild_facets(self):
        facets = collect_facets(self.all_items, self.work_meta, max_tags=14)

        # Refresh language dropdown preserving current choice
        prev_lang = self.lang_filter.currentData() or "all"
        self.lang_filter.blockSignals(True)
        self.lang_filter.clear()
        self.lang_filter.addItem("Любой язык", "all")
        for lg in facets["languages"]:
            self.lang_filter.addItem(f"Язык: {lg}", lg)
        self.lang_filter.addItem("Без языка", "__none__")
        idx = self.lang_filter.findData(prev_lang)
        self.lang_filter.setCurrentIndex(idx if idx >= 0 else 0)
        self.lang_filter.blockSignals(False)

        # Refresh clickable tag chips
        while self.tag_chips_layout.count():
            item = self.tag_chips_layout.takeAt(0)
            if item.widget():
                item.widget().deleteLater()
        self._tag_chip_btns.clear()

        if not facets["tags"]:
            self.tag_chips_layout.addWidget(label("Теги появятся после поиска в сети или в «Изменить»", "tiny"))
        else:
            for tag_name, cnt in facets["tags"]:
                chip = QPushButton(f"#{tag_name} · {cnt}")
                chip.setObjectName("chip")
                chip.setCursor(Qt.PointingHandCursor)
                chip.setAutoDefault(False)
                chip.setToolTip("Левый клик — показать этот тег · Правый клик — исключить")
                chip.setContextMenuPolicy(Qt.CustomContextMenu)
                chip.clicked.connect(lambda _=False, t=tag_name: self._toggle_tag_chip(t, exclude=False))
                chip.customContextMenuRequested.connect(lambda _pos, t=tag_name: self._toggle_tag_chip(t, exclude=True))
                self.tag_chips_layout.addWidget(chip)
                self._tag_chip_btns.append((chip, tag_name))
        self.tag_chips_layout.addStretch()
        self._refresh_chip_states()

    def _toggle_filter_panel(self):
        self.filter_panel.setVisible(not self.filter_panel.isVisible())
        self._refresh_filter_badge()

    def _toggle_page_preset(self, lo, hi):
        cur_lo = self.min_pages_spin.value() or None
        cur_hi = self.max_pages_spin.value() or None
        self.min_pages_spin.blockSignals(True)
        self.max_pages_spin.blockSignals(True)
        if cur_lo == lo and cur_hi == hi:
            self.min_pages_spin.setValue(0)
            self.max_pages_spin.setValue(0)
        else:
            self.min_pages_spin.setValue(lo or 0)
            self.max_pages_spin.setValue(hi or 0)
        self.min_pages_spin.blockSignals(False)
        self.max_pages_spin.blockSignals(False)
        self._refresh_chip_states()
        self._apply_grid()

    def _on_pages_spin_changed(self):
        self._refresh_chip_states()
        self._apply_grid()

    def _toggle_tag_chip(self, tag_name, *, exclude=False):
        k = tag_name.casefold()
        if exclude:
            self.selected_tags = [t for t in self.selected_tags if t.casefold() != k]
            if any(t.casefold() == k for t in self.excluded_tags):
                self.excluded_tags = [t for t in self.excluded_tags if t.casefold() != k]
            else:
                self.excluded_tags.append(tag_name)
        else:
            self.excluded_tags = [t for t in self.excluded_tags if t.casefold() != k]
            if any(t.casefold() == k for t in self.selected_tags):
                self.selected_tags = [t for t in self.selected_tags if t.casefold() != k]
            else:
                self.selected_tags.append(tag_name)
        self._refresh_chip_states()
        self._apply_grid()

    def _refresh_chip_states(self):
        cur_lo = self.min_pages_spin.value() or None
        cur_hi = self.max_pages_spin.value() or None
        for btn, lo, hi in self._page_preset_btns:
            active = (cur_lo == lo and cur_hi == hi) and (lo is not None or hi is not None)
            btn.setProperty("active", active)
            btn.style().unpolish(btn)
            btn.style().polish(btn)
        sel_cf = {t.casefold() for t in self.selected_tags}
        exc_cf = {t.casefold() for t in self.excluded_tags}
        for btn, tag_name in self._tag_chip_btns:
            k = tag_name.casefold()
            btn.setProperty("active", k in sel_cf)
            btn.setProperty("excluded", k in exc_cf)
            btn.style().unpolish(btn)
            btn.style().polish(btn)

    def _parse_tags_input(self):
        inc, exc = list(self.selected_tags), list(self.excluded_tags)
        raw = self.tags_edit.text().strip()
        if raw:
            for part in raw.replace(";", ",").split(","):
                tok = part.strip()
                if not tok:
                    continue
                if tok.startswith("-"):
                    exc.extend(normalize_tags(tok[1:]))
                else:
                    inc.extend(normalize_tags(tok))
        return normalize_tags(inc), normalize_tags(exc)

    def _current_filter(self) -> SearchFilter:
        inc_tags, exc_tags = self._parse_tags_input()
        lo = self.min_pages_spin.value() or None
        hi = self.max_pages_spin.value() or None
        if lo is not None and hi is not None and lo > hi:
            lo, hi = hi, lo
        return SearchFilter(
            query=self.search.text(),
            author_key=self.current_filter_author,
            author_keys=list(self.selected_author_keys) if len(self.selected_author_keys) > 1 else [],
            status=self.status_filter.currentData() or "all",
            lang=self.lang_filter.currentData() or "all",
            fmt=self.format_filter.currentData() or "all",
            min_pages=lo,
            max_pages=hi,
            include_tags=inc_tags,
            exclude_tags=exc_tags,
            sort_by=self.sort_box.currentData() or "author",
        )

    def _active_filter_count(self) -> int:
        count = 0
        if self.min_pages_spin.value() or self.max_pages_spin.value():
            count += 1
        if (self.lang_filter.currentData() or "all") != "all":
            count += 1
        if (self.format_filter.currentData() or "all") != "all":
            count += 1
        if (self.status_filter.currentData() or "all") != "all":
            count += 1
        inc, exc = self._parse_tags_input()
        count += len(inc) + len(exc)
        return count

    def _refresh_filter_badge(self):
        n = self._active_filter_count()
        self.filter_toggle_btn.setText(f"Фильтры · {n}" if n else "Фильтры")
        self.filter_toggle_btn.setProperty("active", n > 0 or self.filter_panel.isVisible())
        self.filter_toggle_btn.style().unpolish(self.filter_toggle_btn)
        self.filter_toggle_btn.style().polish(self.filter_toggle_btn)
        has_any = n > 0 or bool(self.search.text().strip()) or (self.sort_box.currentData() != "author")
        self.reset_filters_btn.setVisible(has_any)

    def reset_filters(self):
        for w in (self.search, self.tags_edit, self.min_pages_spin, self.max_pages_spin,
                  self.lang_filter, self.format_filter, self.status_filter, self.sort_box):
            w.blockSignals(True)
        self.search.clear()
        self.tags_edit.clear()
        self.min_pages_spin.setValue(0)
        self.max_pages_spin.setValue(0)
        self.lang_filter.setCurrentIndex(0)
        self.format_filter.setCurrentIndex(0)
        self.status_filter.setCurrentIndex(0)
        self.sort_box.setCurrentIndex(0)
        self.selected_tags.clear()
        self.excluded_tags.clear()
        for w in (self.search, self.tags_edit, self.min_pages_spin, self.max_pages_spin,
                  self.lang_filter, self.format_filter, self.status_filter, self.sort_box):
            w.blockSignals(False)
        self._refresh_chip_states()
        self._apply_grid()

    def _on_author_changed(self, current, _previous):
        if current is None:
            return
        self.current_filter_author = current.data(Qt.UserRole)
        self._sync_multi_author_selection()
        self._apply_grid()

    def _on_author_selection_changed(self):
        prev = list(self.selected_author_keys)
        self._sync_multi_author_selection()
        if self.selected_author_keys != prev:
            self._apply_grid()

    def _sync_multi_author_selection(self):
        keys = self.authors.selected_author_keys()
        if len(keys) >= 2:
            self.selected_author_keys = keys
            self.merge_sel_btn.setText(f"Объединить выбранных ({len(keys)})")
            self.merge_sel_btn.show()
        else:
            self.selected_author_keys = []
            self.merge_sel_btn.hide()

    def _on_authors_dropped(self, dragged_keys, target_key):
        all_keys = list(dict.fromkeys([*dragged_keys, target_key]))
        if len(all_keys) >= 2:
            self.request_merge_authors.emit(all_keys, target_key)

    def _trigger_merge_selected_authors(self):
        keys = self.authors.selected_author_keys()
        if len(keys) >= 2:
            self.request_merge_authors.emit(keys, keys[0])

    def _visible_items(self):
        return filter_and_sort(
            self.all_items,
            self._current_filter(),
            meta_map=self.work_meta,
            ready_uids=self.ready_uids,
            author_display_map=self.author_display_map,
        )

    def _apply_grid(self):
        self._refresh_filter_badge()
        items = self._visible_items()
        if len(self.selected_author_keys) >= 2:
            self.heading.setText(f"Выбрано авторов: {len(self.selected_author_keys)}")
        elif self.current_filter_author == "__all__":
            self.heading.setText("Вся библиотека")
        elif self.current_filter_author == "__none__":
            self.heading.setText("Без автора")
        else:
            self.heading.setText(self.author_display_map.get(self.current_filter_author, "Автор"))
        self.count_tag.setText(f"{len(items)}")
        self.batch_find_btn.setVisible(self.current_filter_author == "__none__" and bool(items))
        self.batch_tags_btn.setVisible(bool(items) and self.current_filter_author != "__none__")

        has_filters = self._active_filter_count() > 0 or bool(self.search.text().strip())
        self.empty_wrap.setVisible(bool(self.all_items) and not items and has_filters)
        self._refresh_library_suggestions_banner(items)

        scroll_pos = self.grid.verticalScrollBar().value()
        focused_uid = self._focused_item().uid if self._focused_item() else None
        self.grid.blockSignals(True)
        self.grid.clear()
        restore_row = -1
        for i, it in enumerate(items):
            cell = QListWidgetItem()
            cell.setData(ROLE_ITEM, it)
            cell.setData(ROLE_CHECKED, it.uid in self.checked_uids)
            cell.setData(ROLE_IN_READY, it.uid in self.ready_uids)
            cell.setData(ROLE_AUTHOR_DISPLAY, self._display_author(it))
            meta = self.work_meta.get(it.uid) or {}
            tags = item_tags(it, meta)
            tip_lines = [Path(it.path).name]
            if meta.get("title_jp"):
                tip_lines.append(f"Яп.: {meta['title_jp']}")
            stat_line = f"{len(it.pages)} стр. · {human_size(it.size)}"
            if meta.get("release_date"):
                stat_line += f" · {meta['release_date']}"
            tip_lines.append(stat_line)
            if tags:
                tip_lines.append("Теги: " + ", ".join(tags[:10]))
            tip_lines.append(it.path)
            cell.setToolTip("\n".join(tip_lines))
            self.grid.addItem(cell)
            if it.uid == focused_uid:
                restore_row = i
        if restore_row >= 0:
            self.grid.setCurrentRow(restore_row)
        self.grid.verticalScrollBar().setValue(scroll_pos)
        self.grid.blockSignals(False)
        self._refresh_selection_controls()
        self._update_bottom_bar()

    def eventFilter(self, obj, event):
        if obj is self.grid.viewport() and event.type() == QEvent.MouseButtonPress:
            if event.button() == Qt.LeftButton:
                pos = event.position().toPoint() if hasattr(event, "position") else event.pos()
                idx = self.grid.indexAt(pos)
                if idx.isValid():
                    rect = self.grid.visualRect(idx).adjusted(6, 6, -6, -6)
                    chk = QRect(rect.left() + 10, rect.top() + 10, 34, 34)
                    if chk.contains(pos) or (event.modifiers() & Qt.ControlModifier):
                        self._toggle_cell(self.grid.item(idx.row()))
                        return True
        return super().eventFilter(obj, event)

    def keyPressEvent(self, event):
        if event.key() == Qt.Key_Space and self.grid.currentItem():
            self._toggle_cell(self.grid.currentItem())
            return
        if event.key() == Qt.Key_Delete:
            targets = self._selected_or_focused_items()
            if targets:
                self.request_delete_items.emit(targets)
            return
        super().keyPressEvent(event)

    def _selected_or_focused_items(self, anchor_item=None):
        by_uid = {it.uid: it for it in self.all_items}
        if self.checked_uids and (anchor_item is None or anchor_item.uid in self.checked_uids):
            chosen = [by_uid[u] for u in self.checked_uids if u in by_uid and not by_uid[u].offline]
            if chosen:
                return chosen
        target = anchor_item or self._focused_item()
        return [target] if (target and not target.offline) else []

    def _show_card_menu(self, pos):
        cell = self.grid.itemAt(pos)
        if cell is None:
            menu = QMenu(self)
            menu.addAction(icon("tag"), "Подтянуть теги для показанных", self._trigger_batch_tags)
            menu.addAction(icon("check"), "Выбрать все показанные", self._toggle_select_visible)
            if self._active_filter_count() or self.search.text().strip():
                menu.addAction(icon("reset"), "Сбросить фильтры", self.reset_filters)
            menu.exec(self.grid.viewport().mapToGlobal(pos))
            return

        self.grid.setCurrentItem(cell)
        it = cell.data(ROLE_ITEM)
        batch = self._selected_or_focused_items(it)
        multi = len(batch) > 1

        menu = QMenu(self)
        menu.addAction(icon("eye"), "Листать страницы", lambda: PageViewer(self, it).exec())
        menu.addAction(icon("graph"), "Связи (граф продолжений)", lambda: self.request_open_item_graph.emit(it))
        if multi:
            menu.addAction(icon("build"), f"Собрать выбранные ({len(batch)})", self._send_checked)
        else:
            menu.addAction(icon("add"), "Добавить в сборку", lambda: self.send_to_builder.emit([it]))
        menu.addSeparator()
        lib_sugg = self.library_suggestions_by_uid.get(it.uid) if not multi else None
        if lib_sugg is not None:
            menu.addAction(
                icon("check", MINT),
                f"Прикрепить к «{lib_sugg.author_name}» (есть в библиотеке)",
                lambda s=lib_sugg: self.request_assign_library_authors.emit([(s.item, s.author_name)]),
            )
        auto_lbl = (
            f"Найти и вписать автора в сети ({len(batch)}, без ИИ)"
            if multi else "Найти и вписать автора в сети (без ИИ)"
        )
        menu.addAction(icon("globe"), auto_lbl,
                       lambda: self.request_auto_identify_items.emit(batch or [it]))
        ai_lbl = (
            f"Определить автора через ИИ с интернетом ({len(batch)})…"
            if multi else "Определить автора через ИИ с интернетом…"
        )
        menu.addAction(icon("sparkle"), ai_lbl,
                       lambda: self.request_ai_identify_items.emit(batch or [it]))
        menu.addAction(icon("search"), "Найти в сети вручную (каталоги, сайты, серии)…",
                       lambda: self.request_online_lookup.emit(it))
        tag_label = f"Подтянуть теги для выбранных ({len(batch)})" if multi else "Подтянуть теги для этой папки"
        menu.addAction(icon("tag"), tag_label, lambda: self.request_batch_tags.emit(batch, f"выбранных ({len(batch)})"))
        menu.addAction(icon("edit"), "Изменить данные и теги…", lambda: self.request_edit.emit(it))

        menu.addSeparator()
        menu.addAction(icon("folder"), "Открыть папку",
                       lambda: dialogs.open_dir(Path(it.path).parent if it.is_archive else Path(it.path)))
        menu.addAction(icon("open"), "Показать в Проводнике", lambda: self.request_reveal_item.emit(it))
        if not multi and not it.offline:
            menu.addAction(icon("edit"), "Переименовать на диске…", lambda: self.request_rename_item.emit(it))
        copy_menu = menu.addMenu("Копировать")
        copy_menu.addAction("Название", lambda: QApplication.clipboard().setText(it.title or Path(it.path).name))
        copy_menu.addAction("Имя папки / файла", lambda: QApplication.clipboard().setText(Path(it.path).name))
        copy_menu.addAction("Полный путь", lambda: QApplication.clipboard().setText(it.path))

        if batch:
            menu.addSeparator()
            del_label = f"Удалить выбранные в Корзину ({len(batch)})…" if multi else "Удалить в Корзину…"
            menu.addAction(icon("trash", "#ef7d8a"), del_label, lambda: self.request_delete_items.emit(batch))

        menu.exec(self.grid.viewport().mapToGlobal(pos))

    def _show_author_menu(self, pos):
        entry = self.authors.itemAt(pos)
        if entry is None:
            return
        if not entry.isSelected():
            self.authors.clearSelection()
            entry.setSelected(True)
            self.authors.setCurrentItem(entry)
        ak = entry.data(Qt.UserRole)
        sel_keys = self.authors.selected_author_keys()
        menu = QMenu(self)
        if len(sel_keys) >= 2 and ak not in ("__all__", "__none__"):
            menu.addAction(
                icon("merge"),
                f"Объединить выбранных авторов ({len(sel_keys)})…",
                lambda: self.request_merge_authors.emit(sel_keys, ak),
            )
            menu.addSeparator()
        if ak == "__none__":
            items = [it for it in self.all_items if not it.author and not it.offline]
            if self.library_author_suggestions:
                menu.addAction(
                    icon("check", MINT),
                    f"Прикрепить по названиям из библиотеки ({len(self.library_author_suggestions)})…",
                    lambda: self.request_open_library_suggestions.emit(),
                )
            if items:
                menu.addAction(icon("globe"), f"Найти всех в сети ({len(items)}, без ИИ)",
                               lambda: self.request_batch_identify.emit(items))
                menu.addAction(icon("sparkle"), f"Определить через ИИ с интернетом ({len(items)})…",
                               lambda: self.request_ai_identify_items.emit(items))
                menu.addAction(icon("tag"), f"Подтянуть теги ({len(items)})",
                               lambda: self.request_batch_tags.emit(items, "без автора"))
        elif ak == "__all__":
            menu.addAction(icon("merge"), "Найти похожих авторов (дубликаты)…",
                           lambda: self.request_find_duplicate_authors.emit())
            menu.addAction(icon("tag"), "Подтянуть теги для всей библиотеки", self._trigger_batch_tags)
        else:
            disp = self.author_display_map.get(ak, "")
            items = sorted(
                [it for it in self.all_items if it.author and canonical_author_key(it.author) == ak and not it.offline],
                key=lambda x: natural(x.path),
            )
            if items:
                menu.addAction(icon("build"), f"Все главы автора в сборку ({len(items)})",
                               lambda: self.send_to_builder.emit(items))
                menu.addAction(icon("graph"), "Открыть автора на графе «Связи»",
                               lambda: self.request_open_author_graph.emit(ak))
                untagged = [it for it in items if not (self.work_meta.get(it.uid) or {}).get("tags")]
                tag_targets = untagged or items
                menu.addAction(icon("tag"), f"Подтянуть теги для автора ({len(tag_targets)})",
                               lambda: self.request_batch_tags.emit(tag_targets, f"автора «{disp}»"))
            menu.addSeparator()
            menu.addAction(icon("merge"), "Объединить с другим автором…",
                           lambda: self.request_pick_merge_target.emit(ak))
            menu.addAction(icon("edit"), "Переименовать автора…",
                           lambda: self.request_rename_author.emit(ak, disp))
            alias_n = self.author_alias_counts.get(ak, 0)
            if alias_n:
                menu.addAction(icon("unlink"), f"Объединённые имена ({alias_n}) — разъединить…",
                               lambda: self.request_unmerge_author.emit(ak, disp))
            menu.addSeparator()
            menu.addAction(icon("search"), "Найти похожих авторов (дубликаты)…",
                           lambda: self.request_find_duplicate_authors.emit())
        if not menu.isEmpty():
            menu.exec(self.authors.viewport().mapToGlobal(pos))

    def _clear_layout_recursive(self, lay):
        while lay.count():
            child = lay.takeAt(0)
            if child.widget():
                child.widget().deleteLater()
            elif child.layout():
                self._clear_layout_recursive(child.layout())
                child.layout().deleteLater()

    def _refresh_library_suggestions_banner(self, visible_items):
        self._clear_layout_recursive(self.sugg_card_l)

        if self.current_filter_author != "__none__":
            self.sugg_wrap.hide()
            return
        vis_uids = {it.uid for it in visible_items}
        relevant = [s for s in self.library_author_suggestions if s.item.uid in vis_uids]
        if not relevant:
            self.sugg_wrap.hide()
            return

        hdr_widgets = [
            label(f"Найдены совпадения с уже существующими в библиотеке ({len(relevant)})", "section"),
            None,
        ]
        if len(relevant) > 3:
            hdr_widgets.append(button(
                f"Показать все ({len(relevant)})…",
                lambda: self.request_open_library_suggestions.emit(),
                role="flat",
            ))
        hdr_widgets.append(button(
            f"Прикрепить все ({len(relevant)})" if len(relevant) > 1 else "Прикрепить",
            lambda rs=list(relevant): self.request_assign_library_authors.emit([(s.item, s.author_name) for s in rs]),
            "check",
            "primary",
        ))
        self.sugg_card_l.addLayout(row(*hdr_widgets))

        for s in relevant[:3]:
            info_col = QVBoxLayout()
            info_col.setSpacing(1)
            info_col.addWidget(label(f"«{s.item.title}»  →  {s.author_name}", "section", True))
            info_col.addWidget(label(s.reason, "good" if s.confidence == "exact" else "tiny", True))
            line = QHBoxLayout()
            line.setSpacing(10)
            line.addLayout(info_col, 1)
            if len(relevant) > 1:
                line.addWidget(button(
                    "Прикрепить",
                    lambda sug=s: self.request_assign_library_authors.emit([(sug.item, sug.author_name)]),
                    "check",
                ))
            self.sugg_card_l.addLayout(line)
        self.sugg_wrap.show()

    def _toggle_cell(self, cell):
        if cell is None:
            return
        it = cell.data(ROLE_ITEM)
        if it.uid in self.checked_uids:
            self.checked_uids.remove(it.uid)
            cell.setData(ROLE_CHECKED, False)
        else:
            self.checked_uids.add(it.uid)
            cell.setData(ROLE_CHECKED, True)
        self._refresh_selection_controls()

    def _toggle_select_visible(self):
        visible = [self.grid.item(i) for i in range(self.grid.count())]
        if not visible:
            return
        all_checked = all(c.data(ROLE_CHECKED) for c in visible)
        for c in visible:
            it = c.data(ROLE_ITEM)
            if all_checked:
                self.checked_uids.discard(it.uid)
                c.setData(ROLE_CHECKED, False)
            else:
                self.checked_uids.add(it.uid)
                c.setData(ROLE_CHECKED, True)
        self._refresh_selection_controls()

    def _clear_checked(self):
        self.checked_uids.clear()
        for i in range(self.grid.count()):
            self.grid.item(i).setData(ROLE_CHECKED, False)
        self._refresh_selection_controls()

    def _refresh_selection_controls(self):
        n = len(self.checked_uids)
        self.assemble_btn.setVisible(n > 0)
        self.clear_sel_btn.setVisible(n > 0)
        if n > 0:
            self.assemble_btn.setText(f"Собрать вместе ({n})")
        visible = [self.grid.item(i) for i in range(self.grid.count())]
        all_checked = bool(visible) and all(c.data(ROLE_CHECKED) for c in visible)
        self.select_all_btn.setText("Снять все" if all_checked else "Выбрать все")
        self.select_all_btn.setEnabled(bool(visible))

    def _focused_item(self):
        cell = self.grid.currentItem()
        return cell.data(ROLE_ITEM) if cell else None

    def _update_bottom_bar(self, *_):
        it = self._focused_item()
        enabled = it is not None
        for b in (self.btn_add_build, self.btn_view, self.btn_relations, self.btn_online, self.btn_edit, self.btn_folder):
            b.setEnabled(enabled)
        if it is None:
            self.focused_title.setText("Кликните по обложке для просмотра или отметьте галочками главы для сборки")
            self.focused_title.setToolTip("")
            return
        name = Path(it.path).name
        author = self._display_author(it) or "Без автора"
        meta = self.work_meta.get(it.uid) or {}
        tags = item_tags(it, meta)
        parts = [name, author, f"{len(it.pages)} стр. ({human_size(it.size)})"]
        if tags:
            parts.append("Теги: " + ", ".join(tags[:5]))
        self.focused_title.setText("   ·   ".join(parts))
        self.focused_title.setToolTip(it.path)

    def _open_viewer_for_cell(self, cell):
        if cell:
            PageViewer(self, cell.data(ROLE_ITEM)).exec()

    def _view_focused(self):
        it = self._focused_item()
        if it:
            PageViewer(self, it).exec()

    def _open_focused_graph(self):
        it = self._focused_item()
        if it:
            self.request_open_item_graph.emit(it)

    def _send_checked(self):
        by_uid = {it.uid: it for it in self.all_items}
        chosen = [by_uid[uid] for uid in self.checked_uids if uid in by_uid]
        if chosen:
            chosen.sort(key=lambda it: natural(it.path))
            self.send_to_builder.emit(chosen)
            self._clear_checked()

    def _send_focused(self):
        if self.checked_uids:
            self._send_checked()
            return
        it = self._focused_item()
        if it:
            self.send_to_builder.emit([it])

    def _edit_focused(self):
        it = self._focused_item()
        if it:
            self.request_edit.emit(it)

    def _lookup_focused(self):
        it = self._focused_item()
        if it:
            self.request_online_lookup.emit(it)

    def _trigger_batch_identify(self):
        items = [it for it in self._visible_items() if not it.author and not it.offline]
        if items:
            self.request_batch_identify.emit(items)

    def _trigger_batch_tags(self):
        if self.checked_uids:
            by_uid = {it.uid: it for it in self.all_items}
            chosen = [by_uid[u] for u in self.checked_uids if u in by_uid and not by_uid[u].offline]
            if chosen:
                self.request_batch_tags.emit(chosen, f"отмеченных ({len(chosen)})")
            return
        visible = [it for it in self._visible_items() if not it.offline]
        if not visible:
            return
        untagged = [it for it in visible if not (self.work_meta.get(it.uid) or {}).get("tags")]
        if untagged:
            scope = "без тегов" if self.current_filter_author == "__all__" else f"автора без тегов"
            self.request_batch_tags.emit(untagged, scope)
        else:
            self.request_batch_tags.emit(visible, "всех показанных (обновить)")

    def _open_focused_dir(self):
        it = self._focused_item()
        if it:
            target = Path(it.path).parent if it.is_archive else Path(it.path)
            dialogs.open_dir(target)
