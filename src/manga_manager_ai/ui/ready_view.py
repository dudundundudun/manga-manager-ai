"""Minimalist Ready Catalog tab: visual shelf of assembled series."""
from pathlib import Path

from PySide6.QtCore import QRect, QSize, Qt, Signal
from PySide6.QtGui import QColor, QFont, QPainter, QPainterPath, QPen
from PySide6.QtWidgets import (QAbstractItemView, QApplication, QListView, QListWidget,
                               QListWidgetItem, QMenu, QSizePolicy, QStyledItemDelegate, QStyle,
                               QVBoxLayout, QWidget)

from . import dialogs
from .style import (BORDER, CARD, CARD_HOVER, MINT, MUTED, PURPLE, TEXT,
                    button, cover, icon, label, panel, row)
from ..core.planner import human_size

CARD_W = 200
CARD_H = 304
COVER_W = 180
COVER_H = 220


def _first_output_cover(plan):
    dest = Path(plan["dest"])
    if not dest.is_dir():
        return None
    for src in plan.get("inputs", []):
        for page in src.get("pages", []):
            candidate = dest / page[3]
            if candidate.is_file():
                return candidate
    return None


class ReadyCardDelegate(QStyledItemDelegate):
    def sizeHint(self, option, index):
        return QSize(CARD_W + 12, CARD_H + 12)

    def paint(self, painter: QPainter, option, index):
        plan = index.data(Qt.UserRole)
        pix = index.data(Qt.UserRole + 1)
        if plan is None:
            return

        painter.save()
        painter.setRenderHint(QPainter.Antialiasing)
        painter.setRenderHint(QPainter.SmoothPixmapTransform)

        rect = option.rect.adjusted(6, 6, -6, -6)
        selected = bool(option.state & QStyle.State_Selected)
        hover = bool(option.state & QStyle.State_MouseOver)

        painter.setBrush(QColor("#24203a" if selected else (CARD_HOVER if hover else CARD)))
        painter.setPen(QPen(QColor(PURPLE if selected else ("#3a425c" if hover else BORDER)),
                            1.5 if selected else 1.0))
        painter.drawRoundedRect(rect, 12, 12)

        cov_rect = QRect(rect.left() + 10, rect.top() + 10, COVER_W, COVER_H)
        clip = QPainterPath()
        clip.addRoundedRect(cov_rect, 8, 8)
        painter.save()
        painter.setClipPath(clip)
        painter.fillRect(cov_rect, QColor("#0d0f15"))
        if pix and not pix.isNull():
            x = cov_rect.left() + (cov_rect.width() - pix.width()) // 2
            y = cov_rect.top() + (cov_rect.height() - pix.height()) // 2
            painter.drawPixmap(x, y, pix)
        else:
            painter.setPen(QColor(MUTED))
            painter.drawText(cov_rect, Qt.AlignCenter, "Готовый сборник")
        painter.restore()

        # Archive badge if present
        if plan.get("archive"):
            badge = plan["archive"].upper().lstrip(".")
            bf = QFont("Segoe UI")
            bf.setPixelSize(11)
            bf.setWeight(QFont.DemiBold)
            painter.setFont(bf)
            bw = painter.fontMetrics().horizontalAdvance(badge) + 12
            br = QRect(cov_rect.right() - bw - 6, cov_rect.top() + 6, bw, 20)
            painter.setPen(Qt.NoPen)
            painter.setBrush(QColor("#1a352c"))
            painter.drawRoundedRect(br, 5, 5)
            painter.setPen(QColor(MINT))
            painter.drawText(br, Qt.AlignCenter, badge)

        tf = QFont("Segoe UI")
        tf.setPixelSize(13)
        tf.setWeight(QFont.DemiBold)
        painter.setFont(tf)
        painter.setPen(QColor(TEXT))
        title_rect = QRect(rect.left() + 10, cov_rect.bottom() + 8, COVER_W, 36)
        painter.drawText(title_rect, Qt.AlignLeft | Qt.AlignTop | Qt.TextWordWrap, plan.get("title", ""))

        sf = QFont("Segoe UI")
        sf.setPixelSize(11)
        painter.setFont(sf)
        painter.setPen(QColor(MUTED))
        pages = sum(len(src.get("pages", [])) for src in plan.get("inputs", []))
        author = plan.get("author") or "Без автора"
        sub = f"{len(plan.get('inputs', []))} гл.  ·  {pages} стр.  ·  {author}"
        sub_rect = QRect(rect.left() + 10, rect.bottom() - 22, COVER_W, 18)
        painter.drawText(sub_rect, Qt.AlignLeft | Qt.AlignVCenter,
                         painter.fontMetrics().elidedText(sub, Qt.ElideRight, sub_rect.width()))
        painter.restore()


class ReadyView(QWidget):
    """Browse assembled series in the unified catalog."""

    edit_plan_requested = Signal(dict)      # load plan back into Builder tab
    rollback_requested = Signal(dict)
    forget_requested = Signal(dict)
    delete_plan_requested = Signal(dict)    # move assembled folder to Windows Recycle Bin
    reveal_plan_requested = Signal(dict)
    open_relations_requested = Signal(dict)  # open Graph focused on this assembled series

    def __init__(self, parent=None):
        super().__init__(parent)
        self.plans = []

        layout = QVBoxLayout(self)
        layout.setContentsMargins(0, 0, 0, 0)
        layout.setSpacing(0)

        head, hl = panel(spacing=8)
        hl.setContentsMargins(24, 16, 24, 10)
        self.heading = label("Готовый каталог", "headline")
        self.count_tag = label("0", "tag")
        hl.addLayout(row(self.heading, self.count_tag, None))
        layout.addWidget(head)

        self.empty_label = label(
            "Здесь появятся ваши собранные серии.\n"
            "Выберите нужные главы в «Библиотеке» и нажмите «Собрать вместе».",
            "muted", True,
        )
        self.empty_label.setAlignment(Qt.AlignCenter)
        layout.addWidget(self.empty_label, 1)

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
        self.grid.customContextMenuRequested.connect(self._show_ready_menu)
        self.grid.setItemDelegate(ReadyCardDelegate(self.grid))
        self.grid.currentItemChanged.connect(self._update_bar)
        self.grid.itemDoubleClicked.connect(lambda _: self._open_dir())

        wrap, wl = panel()
        wl.setContentsMargins(16, 0, 16, 8)
        wl.addWidget(self.grid, 1)
        layout.addWidget(wrap, 1)

        bar, bl = panel("bar", 10, horizontal=True)
        bl.setContentsMargins(20, 10, 20, 10)
        self.info = label("Выберите сборник", "muted")
        self.info.setMinimumWidth(100)
        self.info.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Preferred)
        bl.addWidget(self.info, 1)
        self.btn_open = button("Открыть папку", self._open_dir, "open", "primary")
        self.btn_edit = button("Добавить главы / Изменить", self._edit_plan, "edit")
        self.btn_rollback = button("Откатить", self._rollback, "reset", "flat")
        self.btn_forget = button("Убрать из списка", self._forget, "trash", "flat")
        for b in (self.btn_open, self.btn_edit, self.btn_rollback, self.btn_forget):
            bl.addWidget(b)
        layout.addWidget(bar)
        self._update_bar()

    def set_plans(self, plans):
        self.plans = list(plans)
        self.count_tag.setText(str(len(self.plans)))
        self.empty_label.setVisible(not self.plans)
        self.grid.parentWidget().setVisible(bool(self.plans))
        self.grid.clear()
        for plan in sorted(self.plans, key=lambda p: (p.get("author", "").casefold(), p.get("title", "").casefold())):
            cell = QListWidgetItem()
            cell.setData(Qt.UserRole, plan)
            img_path = _first_output_cover(plan)
            pix = cover(img_path, COVER_W, COVER_H) if img_path else None
            cell.setData(Qt.UserRole + 1, pix)
            cell.setToolTip(f"{plan.get('title', '')}\n{plan.get('dest', '')}")
            self.grid.addItem(cell)
        if self.grid.count():
            self.grid.setCurrentRow(0)
        self._update_bar()

    def _current_plan(self):
        cell = self.grid.currentItem()
        return cell.data(Qt.UserRole) if cell else None

    def _update_bar(self, *_):
        plan = self._current_plan()
        has = plan is not None
        self.btn_open.setEnabled(has)
        self.btn_edit.setEnabled(has)
        self.btn_rollback.setEnabled(has and bool(plan.get("base")))
        self.btn_forget.setEnabled(has)
        if not plan:
            self.info.setText("Выберите сборник")
            self.info.setToolTip("")
            return
        self.info.setText(f"{plan['dest']}   ·   {human_size(plan.get('size', 0))}")
        self.info.setToolTip(plan["dest"])

    def _open_dir(self):
        plan = self._current_plan()
        if plan:
            dialogs.open_dir(plan["dest"])

    def _edit_plan(self):
        plan = self._current_plan()
        if plan:
            self.edit_plan_requested.emit(plan)

    def _rollback(self):
        plan = self._current_plan()
        if plan:
            self.rollback_requested.emit(plan)

    def _forget(self):
        plan = self._current_plan()
        if plan:
            self.forget_requested.emit(plan)

    def _show_ready_menu(self, pos):
        cell = self.grid.itemAt(pos)
        if cell is None:
            return
        self.grid.setCurrentItem(cell)
        plan = cell.data(Qt.UserRole)
        menu = QMenu(self)
        menu.addAction(icon("open"), "Открыть папку сборника", self._open_dir)
        menu.addAction(icon("graph"), "Связи (граф продолжений)", lambda: self.open_relations_requested.emit(plan))
        menu.addAction(icon("folder"), "Показать в Проводнике", lambda: self.reveal_plan_requested.emit(plan))
        menu.addAction(icon("edit"), "Добавить главы / Изменить сборку", self._edit_plan)
        if plan.get("base"):
            menu.addAction(icon("reset"), "Откатить к прошлой версии", self._rollback)
        menu.addAction("Копировать путь", lambda: QApplication.clipboard().setText(plan["dest"]))
        menu.addSeparator()
        menu.addAction("Убрать из списка (папку оставить)", self._forget)
        menu.addAction(icon("trash", "#ef7d8a"), "Удалить папку сборника в Корзину…",
                       lambda: self.delete_plan_requested.emit(plan))
        menu.exec(self.grid.viewport().mapToGlobal(pos))
