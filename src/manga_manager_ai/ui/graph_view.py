"""Interactive AniDB-style Relation Graph tab (QGraphicsView) with covers,
labeled arrows (sequel / prequel / extra / alt), missing-chapter cards, and 1-click Build."""
from collections import Counter, defaultdict
from pathlib import Path
from uuid import uuid4

from PySide6.QtCore import QPointF, QRectF, Qt, QTimer, Signal
from PySide6.QtGui import (QColor, QFont, QPainter, QPainterPath, QPainterPathStroker, QPen,
                           QPolygonF, QTextLayout, QTextOption)
from PySide6.QtWidgets import (QComboBox, QDialog, QFormLayout, QGraphicsItem, QGraphicsScene,
                               QGraphicsView, QLineEdit, QMenu, QSizePolicy, QStyle,
                               QVBoxLayout, QWidget)

from . import dialogs
from .style import (CARD, GOLD, MINT, MUTED, PURPLE, TEXT,
                    button, icon, label, load_cover, panel, row)
from .viewer import PageViewer
from ..core.authors import build_author_display_map
from ..core.parser import canonical_author_key, natural
from ..core.relations import (EDGE_KINDS, GraphEdge, GraphNode, RelationGraph, build_graph,
                              extract_reading_chain, filter_connected_component, has_sequel_cycle)

NODE_W = 320
NODE_H = 116
VGAP = 76
HGAP = 48
MARGIN = 34

EDGE_STYLE = {
    "sequel": ("#ff6e84", Qt.SolidLine, "продолжение"),
    "extra": (GOLD, Qt.DashLine, "бонус / экстра"),
    "alt": (MINT, Qt.DotLine, "другая версия"),
    "related": ("#8ba2d0", Qt.DashDotLine, "связано"),
}


class NodeGraphicsItem(QGraphicsItem):
    """Chapter with cover, type, title and metadata."""

    def __init__(self, node: GraphNode, on_move, on_double_click):
        super().__init__()
        self.node = node
        self.on_move = on_move
        self.on_double_click = on_double_click
        self.edges = []
        self._pix = load_cover(node.item, 72, 96) if (node.item and not node.missing) else None
        self.setAcceptHoverEvents(True)
        self.setFlags(
            QGraphicsItem.ItemIsMovable
            | QGraphicsItem.ItemIsSelectable
            | QGraphicsItem.ItemSendsGeometryChanges
        )
        self.setCacheMode(QGraphicsItem.DeviceCoordinateCache)
        self.setZValue(2)
        self.setToolTip(
            f"{node.title}\n{node.author or 'Без автора'}"
            + (f"\n{node.pages} стр." if not node.missing else "\nГлава отсутствует на диске")
            + (f"\n{node.note}" if node.note else "")
        )

    def boundingRect(self):
        return QRectF(-4, -4, NODE_W + 8, NODE_H + 8)

    def center_top(self):
        return self.scenePos() + QPointF(NODE_W / 2, 0)

    def center_bottom(self):
        return self.scenePos() + QPointF(NODE_W / 2, NODE_H)

    def itemChange(self, change, value):
        if change == QGraphicsItem.ItemPositionHasChanged:
            for edge in self.edges:
                edge.sync_geometry()
            if self.on_move:
                self.on_move()
        elif change == QGraphicsItem.ItemSelectedHasChanged:
            for edge in self.edges:
                edge.update()
        return super().itemChange(change, value)

    def mouseDoubleClickEvent(self, event):
        if self.on_double_click:
            self.on_double_click(self.node)
        super().mouseDoubleClickEvent(event)

    def paint(self, painter: QPainter, option, widget=None):
        painter.save()
        painter.setRenderHint(QPainter.Antialiasing)
        painter.setRenderHint(QPainter.SmoothPixmapTransform)

        selected, missing = self.isSelected(), self.node.missing
        hovered = bool(option.state & QStyle.State_MouseOver)
        fill = "#28223f" if selected else ("#241f1b" if missing else ("#22273a" if hovered else CARD))
        outline = GOLD if missing else (PURPLE if selected or hovered else "#3a425b")
        painter.setBrush(QColor(fill))
        painter.setPen(QPen(QColor(outline), 2 if selected else 1.2,
                            Qt.DashLine if missing else Qt.SolidLine))
        painter.drawRoundedRect(QRectF(0, 0, NODE_W, NODE_H), 12, 12)

        cover = QRectF(10, 10, 72, 96)
        clip = QPainterPath()
        clip.addRoundedRect(cover, 6, 6)
        painter.save()
        painter.setClipPath(clip)
        painter.fillRect(cover, QColor("#10131e"))
        if self._pix and not self._pix.isNull():
            painter.drawPixmap(cover.center() - QPointF(self._pix.width() / 2, self._pix.height() / 2),
                               self._pix)
        else:
            painter.setFont(_font(24, True))
            painter.setPen(QColor(GOLD if missing else MUTED))
            painter.drawText(cover, Qt.AlignCenter, "?" if missing else "—")
        painter.restore()

        left, width = 94, NODE_W - 106
        painter.setFont(_font(12, True))
        fm = painter.fontMetrics()
        badge = fm.elidedText(self.node.badge or "Манга", Qt.ElideRight, width - 58)
        tag = QRectF(left, 10, fm.horizontalAdvance(badge) + 16, 22)
        painter.setPen(Qt.NoPen)
        painter.setBrush(QColor("#45321e" if missing else "#362e56"))
        painter.drawRoundedRect(tag, 6, 6)
        painter.setPen(QColor(GOLD if missing else "#d2c3ff"))
        painter.drawText(tag, Qt.AlignCenter, badge)
        if selected:
            painter.setPen(Qt.NoPen)
            painter.setBrush(QColor("#ff7088"))
            painter.drawEllipse(QPointF(NODE_W - 18, 21), 5, 5)
        if self.node.lang:
            painter.setPen(QColor(MINT))
            painter.drawText(QRectF(NODE_W - (76 if selected else 58), 10, 46, 22), Qt.AlignRight | Qt.AlignVCenter,
                             fm.elidedText(self.node.lang, Qt.ElideRight, 46))

        # Break CJK and long filenames as well as ordinary words, and elide the second line.
        painter.setFont(_font(15, True))
        painter.setPen(QColor(GOLD if missing else TEXT))
        title = " ".join(self.node.title.split())
        if self.node.item and self.node.item.number:
            title = title.removesuffix(f" · {self.node.item.number}")
        text_layout = QTextLayout(title, painter.font())
        opt = QTextOption()
        opt.setWrapMode(QTextOption.WrapAtWordBoundaryOrAnywhere)
        text_layout.setTextOption(opt)
        text_layout.beginLayout()
        line = text_layout.createLine()
        if line.isValid():
            line.setLineWidth(width)
            # QTextLine uses UTF-16 offsets. Draw the first line directly.
            line.draw(painter, QPointF(left, 35))
            rest = title.encode("utf-16-le")[2 * line.textLength():].decode("utf-16-le").lstrip()
            if rest:
                painter.drawText(QRectF(left, 56, width, 22), Qt.AlignVCenter | Qt.AlignLeft,
                                 painter.fontMetrics().elidedText(rest, Qt.ElideRight, width))
        text_layout.endLayout()

        painter.setPen(QColor("#363d52"))
        painter.drawLine(QPointF(left, 83), QPointF(NODE_W - 12, 83))
        painter.setFont(_font(13))
        painter.setPen(QColor("#acb5d0"))
        details = [self.node.date or self.node.author]
        if not missing:
            details.insert(0, f"{self.node.pages} стр.")
        metadata = "   ·   ".join(filter(None, details))
        painter.drawText(QRectF(left, 86, width, 23), Qt.AlignLeft | Qt.AlignVCenter,
                         painter.fontMetrics().elidedText(metadata, Qt.ElideRight, width))
        painter.restore()


def _font(size, bold=False):
    font = QFont("Segoe UI")
    font.setPixelSize(size)
    if bold:
        font.setWeight(QFont.DemiBold)
    return font


class EdgeGraphicsItem(QGraphicsItem):
    """Directional relation arrow with AniDB-style labels (prequel/sequel, extra, alt)."""

    def __init__(self, edge: GraphEdge, src_item: NodeGraphicsItem, dst_item: NodeGraphicsItem):
        super().__init__()
        self.edge = edge
        self.src_item = src_item
        self.dst_item = dst_item
        self.p1 = QPointF()
        self.p2 = QPointF()
        self.setFlag(QGraphicsItem.ItemIsSelectable, True)
        self.setZValue(1)
        tip = EDGE_STYLE.get(edge.kind, EDGE_STYLE["related"])[2]
        if edge.note:
            tip += f" · {edge.note}"
        self.setToolTip(tip)
        src_item.edges.append(self)
        dst_item.edges.append(self)
        self.rail = 0
        self.sync_geometry()

    def sync_geometry(self):
        self.prepareGeometryChange()
        down = self.dst_item.y() > self.src_item.y()
        self.p1 = self.src_item.center_bottom() if down else self.src_item.center_top()
        self.p2 = self.dst_item.center_top() if down else self.dst_item.center_bottom()
        x1, y1 = self.p1.x(), self.p1.y()
        x2, y2 = self.p2.x(), self.p2.y()
        gap = y2 - y1
        self.path = QPainterPath(self.p1)
        if abs(gap) > VGAP + 1 or not down:
            # Take long edges around intermediate rows, including a return edge in a cycle.
            side = 1 if x2 >= 0 else -1
            rail = side * max(abs(x1) + NODE_W / 2 + 20, abs(x2) + NODE_W / 2 + 20,
                              self.rail)
            turn = 17 if down else -17
            self.path.lineTo(x1, y1 + turn)
            self.path.lineTo(rail, y1 + turn)
            self.path.lineTo(rail, y2 - 3 * turn)
            self.path.lineTo(x2, y2 - 3 * turn)
        elif abs(x1 - x2) > 1:
            self.path.cubicTo(x1, y1 + gap * .5, x2, y1 + gap * .18, x2, y1 + gap * .60)
        self.path.lineTo(self.p2)
        direction = 1 if down else -1
        self.arrow = QPolygonF([self.p2, self.p2 + QPointF(-5, -direction * 10),
                                self.p2 + QPointF(5, -direction * 10)])
        # Multiple incoming links share the landing point. Label them separately.
        incoming = [e for e in self.dst_item.edges if e.dst_item is self.dst_item]
        index = incoming.index(self)
        self.label_rect = QRectF()
        if len(incoming) <= 2 or index == 0:
            anchor = x2 + (index - (len(incoming) - 1) / 2) * 134 if len(incoming) <= 2 else x2
            y = y2 - direction * (36 if x1 == x2 else 26)
            self.label_rect = QRectF(anchor - 64, y - 11, 128, 22)
        self.update()

    def boundingRect(self):
        return self.path.boundingRect().adjusted(-10, -10, 10, 10).united(self.label_rect)

    def shape(self):
        stroker = QPainterPathStroker()
        stroker.setWidth(14)
        area = stroker.createStroke(self.path)
        area.setFillRule(Qt.WindingFill)
        area.addRect(self.label_rect)
        return area

    def paint(self, painter: QPainter, option, widget=None):
        painter.save()
        painter.setRenderHint(QPainter.Antialiasing)
        tint, style, text = EDGE_STYLE.get(self.edge.kind, EDGE_STYLE["related"])
        if self.edge.origin == "auto" and self.edge.kind == "sequel":
            tint = "#b39aff"
        elif self.edge.origin == "proposal":
            tint = "#4ee2ff"
        active = self.isSelected() or self.src_item.isSelected() or self.dst_item.isSelected()
        color = QColor("#ffffff" if self.isSelected() else tint)
        painter.setPen(QPen(color, 2.6 if active else 1.8, style, Qt.RoundCap, Qt.RoundJoin))
        painter.drawPath(self.path)
        painter.setPen(Qt.NoPen)
        painter.setBrush(color)
        painter.drawPolygon(self.arrow)
        if not self.label_rect.isEmpty():
            painter.setFont(_font(12, True))
            label_width = painter.fontMetrics().horizontalAdvance(text) + 18
            pill = QRectF(0, 0, label_width, 22)
            pill.moveCenter(self.label_rect.center())
            painter.setBrush(QColor("#191e2d"))
            painter.drawRoundedRect(pill, 10, 10)
            painter.setPen(color)
            painter.drawText(pill, Qt.AlignCenter, text)
        painter.restore()


class GraphCanvas(QGraphicsView):
    context_requested = Signal(object, object)
    width_changed = Signal()
    zoom_changed = Signal(float)

    def __init__(self, scene, parent=None):
        super().__init__(scene, parent)
        self.setRenderHints(QPainter.Antialiasing | QPainter.SmoothPixmapTransform)
        self.setDragMode(QGraphicsView.ScrollHandDrag)
        self.setFocusPolicy(Qt.StrongFocus)
        self.viewport().setMouseTracking(True)
        self.setAlignment(Qt.AlignHCenter | Qt.AlignTop)
        self.setViewportUpdateMode(QGraphicsView.BoundingRectViewportUpdate)
        self.setStyleSheet("QGraphicsView { background: #10131c; border: 1px solid #2a3044; border-radius: 12px; }")

    def resizeEvent(self, event):
        super().resizeEvent(event)
        if event.oldSize().width() != event.size().width():
            self.width_changed.emit()

    def contextMenuEvent(self, event):
        self.context_requested.emit(self.itemAt(event.pos()), event.globalPos())
        event.accept()

    def zoom(self, factor=None, *, mouse=False):
        current = self.transform().m11()
        scale = 1.0 if factor is None else min(2.5, max(min(0.35, current), current * factor))
        self.setTransformationAnchor(QGraphicsView.AnchorUnderMouse if mouse else QGraphicsView.AnchorViewCenter)
        self.scale(scale / current, scale / current)
        self.setTransformationAnchor(QGraphicsView.AnchorViewCenter)
        self.zoom_changed.emit(scale)

    def wheelEvent(self, event):
        if event.modifiers() & Qt.ControlModifier:
            delta = event.angleDelta().y() or event.pixelDelta().y()
            if delta:
                self.zoom(1.15 if delta > 0 else 1 / 1.15, mouse=True)
            event.accept()
        else:
            super().wheelEvent(event)

    def navigate(self, key):
        bar = self.verticalScrollBar()
        page = max(1, self.viewport().height() - round(NODE_H * self.transform().m11()))
        if key == Qt.Key_Home:
            bar.setValue(bar.minimum())
        elif key == Qt.Key_End:
            bar.setValue(bar.maximum())
        elif key in (Qt.Key_PageDown, Qt.Key_PageUp):
            bar.setValue(bar.value() + (page if key == Qt.Key_PageDown else -page))
        else:
            bar.setValue(bar.value() + (60 if key == Qt.Key_Down else -60))

    def keyPressEvent(self, event):
        key = event.key()
        if event.modifiers() & Qt.ControlModifier and key in (Qt.Key_0, Qt.Key_Plus, Qt.Key_Equal, Qt.Key_Minus):
            self.zoom(None if key == Qt.Key_0 else (1 / 1.15 if key == Qt.Key_Minus else 1.15))
        elif key in (Qt.Key_PageUp, Qt.Key_PageDown, Qt.Key_Home, Qt.Key_End, Qt.Key_Up, Qt.Key_Down):
            self.navigate(key)
        else:
            return super().keyPressEvent(event)
        event.accept()


def _compute_layout(graph: RelationGraph, columns=3):
    """Layer each connected set top to bottom. Wrap wide levels instead of shrinking the scene."""
    children = defaultdict(set)
    parents = defaultdict(set)
    continuations = set()
    for edge in graph.edges:
        if edge.src in graph.nodes and edge.dst in graph.nodes and edge.src != edge.dst:
            children[edge.src].add(edge.dst)
            parents[edge.dst].add(edge.src)
            if edge.kind == "sequel":
                continuations.add(edge.dst)

    # Natural order is stable even when two editions have the same title.
    order = sorted(graph.nodes, key=lambda uid: natural(graph.nodes[uid].title))
    rank = {uid: i for i, uid in enumerate(order)}
    seen = set()
    groups, singles = [], []
    for uid in order:
        if uid in seen:
            continue
        group, pending = set(), [uid]
        seen.add(uid)
        while pending:
            current = pending.pop()
            group.add(current)
            for other in (children[current] | parents[current]) - seen:
                pending.append(other)
                seen.add(other)
        if len(group) == 1:
            singles.append(uid)
        else:
            groups.append(group)

    positions = {}
    y = 0
    pitch = NODE_W + HGAP

    def place(level, spacing):
        nonlocal y
        for offset in range(0, len(level), columns):
            row_ids = level[offset:offset + columns]
            for col, uid in enumerate(row_ids):
                x = (col - (len(row_ids) - 1) / 2) * pitch
                positions[uid] = QPointF(x - NODE_W / 2, y)
            y += NODE_H + spacing

    def position_key(uid):
        # Keep the main chapters in the same lane when their titles sort after a bonus.
        px = [positions[p].x() for p in parents[uid] if p in positions]
        return (sum(px) / len(px) if px else 0, uid not in continuations, rank[uid])

    for group in sorted(groups, key=len, reverse=True):
        remaining = set(group)
        degree = {uid: len(parents[uid]) for uid in group}
        ready = [uid for uid in group if degree[uid] == 0]
        while remaining:
            # Related/alternative links may form cycles. Break ties only for layout.
            if not ready:
                ready = [min(remaining, key=rank.get)]
            ready.sort(key=position_key)
            place(ready, VGAP)
            remaining.difference_update(ready)
            next_level = []
            for uid in ready:
                for other in children[uid] & remaining:
                    degree[other] -= 1
                    if degree[other] == 0:
                        next_level.append(other)
            ready = next_level
    place(singles, 20)
    return positions


class GraphView(QWidget):
    """Visual AniDB-style Relation Graph tab."""

    send_chain_to_builder = Signal(list, str, str)   # items, title, author
    open_external_ai = Signal(list, list, str)       # visible items, edges, author_label
    edge_added = Signal(str, str, str, str)          # src, dst, kind, note
    edge_deleted = Signal(str, str, str)             # src, dst, kind
    missing_added = Signal(str, str, str, str, str)  # id, title, author, date, note
    missing_deleted = Signal(str)
    proposal_accepted = Signal(object)               # ExternalProposal
    proposal_rejected = Signal()
    request_edit_item = Signal(object)               # Item
    request_online_lookup = Signal(object)           # Item
    request_rename_item = Signal(object)             # Item
    request_delete_items = Signal(list)              # list[Item]
    request_reveal_item = Signal(object)             # Item

    def __init__(self, parent=None):
        super().__init__(parent)
        self.all_items = []
        self.series_list = []
        self.saved_edges = []
        self.missing_nodes = []
        self.author_display_map = {}
        self.current_author_key = "__all__"
        self.graph = RelationGraph()
        self.node_graphics = {}
        self.preview_proposal = None
        self.pending_count = 0
        self.focused_uid = None
        self.focus_only_branch = False
        self._columns = 0
        self._view_key = None
        self._manual_layout = False
        self._edges = []

        layout = QVBoxLayout(self)
        layout.setContentsMargins(20, 14, 20, 12)
        layout.setSpacing(10)

        # --- Top toolbar ---
        self.author_combo = QComboBox()
        self.author_combo.setMinimumWidth(220)
        self.author_combo.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Fixed)
        self.author_combo.setMaximumWidth(440)
        self.author_combo.currentIndexChanged.connect(self._on_author_changed)

        self.btn_link = button("Связать", self._add_link_dialog, "add")
        self.btn_missing = button("Пропуск", self._add_missing_dialog, "edit", "flat",
                                  "Добавить карточку отсутствующей главы (как на AniDB)")
        self.btn_del = button("Убрать", self._delete_selected, "trash", "flat")
        self.btn_ext_ai = button("ИИ и агенты", self._trigger_external_ai, "sparkle",
                                 tip="Предложить связи через Antigravity, Codex или Unsloth")
        self.btn_to_build = button("Цепочку в Сборку", self._send_chain, "build", "primary")

        toolbar = row(
            self.author_combo,
            self.btn_link,
            self.btn_missing,
            self.btn_del,
            None,
            self.btn_ext_ai,
            self.btn_to_build,
        )
        toolbar.setStretch(0, 1)
        layout.addLayout(toolbar)

        # --- Proposal banner (shown when reviewing External AI / MCP proposal) ---
        self.prop_banner, pl = panel("card", 10, 10, horizontal=True)
        self.prop_label = label("", "good", True)
        self.prop_label.setMinimumWidth(120)
        self.prop_label.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Preferred)
        pl.addWidget(self.prop_label, 1)
        pl.addWidget(button("Применить связи", self._accept_proposal, "check", "primary"))
        pl.addWidget(button("Отклонить", self._reject_proposal, "close", "flat"))
        self.prop_banner.hide()
        layout.addWidget(self.prop_banner)

        # --- Item focus banner (shown when opened via right-click -> "Связи" on a specific manga) ---
        self.focus_banner, fl = panel("card", 10, 10, horizontal=True)
        self.focus_label = label("", "section", True)
        self.focus_label.setMinimumWidth(120)
        self.focus_label.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Preferred)
        self.btn_focus_toggle = button("Все работы автора", self._toggle_focus_scope, "grid", "flat")
        self.btn_focus_ai = button("Найти связи (ИИ / Unsloth)", self._trigger_external_ai, "sparkle", "flat")
        self.btn_focus_clear = button("Сбросить", self.clear_item_focus, "close", "flat")
        fl.addWidget(self.focus_label, 1)
        fl.addWidget(self.btn_focus_toggle)
        fl.addWidget(self.btn_focus_ai)
        fl.addWidget(self.btn_focus_clear)
        self.focus_banner.hide()
        layout.addWidget(self.focus_banner)

        # --- Interactive Scene & Canvas ---
        self.scene = QGraphicsScene(self)
        self.scene.selectionChanged.connect(self._update_controls)
        self.canvas = GraphCanvas(self.scene, self)
        self.canvas.context_requested.connect(self._show_canvas_menu)
        layout.addWidget(self.canvas, 1)
        self._resize_timer = QTimer(self)
        self._resize_timer.setSingleShot(True)
        self._resize_timer.timeout.connect(self._reflow)
        self.canvas.width_changed.connect(lambda: self._resize_timer.start(0))

        # --- Slim bottom hint & zoom controls ---
        self.hint_lbl = label("Колесо или PgUp / PgDn — прокрутка    ·    Ctrl + колесо — масштаб", "tiny")
        self.hint_lbl.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Preferred)
        self.hint_lbl.setToolTip("Стрелки — прокрутка, Home и End — начало и конец. "
                                 "Двойной щелчок — читать, правая кнопка — меню, "
                                 "перетаскивание — переместить карточку или схему.")
        self.zoom_button = button("100%", self.reset_zoom, role="flat", tip="Обычный размер · Ctrl+0")
        self.zoom_button.setMinimumWidth(70)
        self.canvas.zoom_changed.connect(lambda value: self.zoom_button.setText(f"{value:.0%}"))
        footer = row(
            button("↑", lambda: self.canvas.navigate(Qt.Key_PageUp), role="mini", tip="Вверх · Page Up"),
            button("↓", lambda: self.canvas.navigate(Qt.Key_PageDown), role="mini", tip="Вниз · Page Down"),
            self.hint_lbl,
            button("−", lambda: self.canvas.zoom(1 / 1.15), role="mini", tip="Уменьшить · Ctrl+−"),
            self.zoom_button,
            button("+", lambda: self.canvas.zoom(1.15), role="mini", tip="Увеличить · Ctrl++"),
            button("Весь граф", self.fit_graph, role="flat", tip="Показать все связи в одном окне"),
        )
        footer.setStretch(2, 1)
        for i in range(footer.count()):
            control = footer.itemAt(i).widget()
            if control is not self.hint_lbl:
                control.setFocusPolicy(Qt.TabFocus)
        layout.addLayout(footer)
        self.setFocusProxy(self.canvas)
        self._update_controls()

    def set_data(self, items, series_list, saved_edges, missing_nodes, *, pending_proposals=0):
        self.all_items = list(items)
        self.series_list = list(series_list)
        self.saved_edges = list(saved_edges)
        self.missing_nodes = list(missing_nodes)
        self.pending_count = pending_proposals

        self.btn_ext_ai.setText(
            f"ИИ · новых: {pending_proposals}" if pending_proposals
            else "ИИ и агенты"
        )

        # Build author dropdown
        counts = Counter()
        for it in self.all_items:
            if it.author:
                counts[canonical_author_key(it.author)] += 1
        self.author_display_map = build_author_display_map(self.all_items)

        prev = self.current_author_key
        self.author_combo.blockSignals(True)
        self.author_combo.clear()
        self.author_combo.addItem(f"Все авторы ({len(self.all_items)})", "__all__")
        no_auth = sum(1 for it in self.all_items if not it.author)
        if no_auth:
            self.author_combo.addItem(f"Без автора ({no_auth})", "__none__")
        for ak in sorted(self.author_display_map, key=lambda k: natural(self.author_display_map[k])):
            self.author_combo.addItem(f"{self.author_display_map[ak]} ({counts[ak]})", ak)

        idx = self.author_combo.findData(prev)
        if idx < 0:
            # Default to first real author when library is large so graph stays clean
            idx = 2 if (len(self.all_items) > 20 and self.author_combo.count() > 2) else 0
        self.author_combo.setCurrentIndex(idx)
        self.current_author_key = self.author_combo.currentData() or "__all__"
        self.author_combo.blockSignals(False)

        self.rebuild_scene()

    def show_proposal_preview(self, proposal):
        self.preview_proposal = proposal
        parts = []
        if proposal.edges:
            parts.append(f"связей: {len(proposal.edges)}")
        if proposal.missing:
            parts.append(f"пропусков: {len(proposal.missing)}")
        if proposal.author_updates:
            parts.append(f"авторов: {len(proposal.author_updates)}")
        summary = f" — {proposal.summary}" if proposal.summary else ""
        self.prop_label.setText(f"Предложение ({proposal.source}): {', '.join(parts)}{summary}")
        self.prop_banner.show()
        self.rebuild_scene()

    def clear_proposal_preview(self):
        self.preview_proposal = None
        self.prop_banner.hide()
        self.rebuild_scene()

    def _on_author_changed(self, _index):
        self.current_author_key = self.author_combo.currentData() or "__all__"
        self.focused_uid = None
        self.focus_only_branch = False
        self.focus_banner.hide()
        self.rebuild_scene()
        self.canvas.setFocus()

    def select_author_key(self, author_key):
        idx = self.author_combo.findData(author_key)
        if idx >= 0:
            self.author_combo.setCurrentIndex(idx)

    def focus_item(self, item):
        """Open AniDB-style relation view focused directly on one chosen manga."""
        if item is None:
            return
        ak = canonical_author_key(item.author) if item.author else "__none__"
        idx = self.author_combo.findData(ak)
        if idx < 0:
            idx = 0
        self.author_combo.blockSignals(True)
        self.author_combo.setCurrentIndex(idx)
        self.current_author_key = self.author_combo.currentData() or "__all__"
        self.author_combo.blockSignals(False)

        self.focused_uid = item.uid
        # Check if this manga already has any connected nodes across the full library
        full_graph = build_graph(
            self.all_items, self.series_list, self.saved_edges, self.missing_nodes,
            author_key="__all__", proposal=self.preview_proposal,
        )
        comp = filter_connected_component(full_graph, item.uid)
        self.focus_only_branch = len(comp.nodes) > 1
        # Explicitly reopening the same work should return to it after scrolling away.
        self._view_key = None
        self.rebuild_scene()

    def _toggle_focus_scope(self):
        if not self.focused_uid:
            return
        self.focus_only_branch = not self.focus_only_branch
        self.rebuild_scene()

    def clear_item_focus(self):
        self.focused_uid = None
        self.focus_only_branch = False
        self.focus_banner.hide()
        self.rebuild_scene()

    def _show_canvas_menu(self, hit, global_pos):
        menu = QMenu(self)
        if isinstance(hit, NodeGraphicsItem):
            self.scene.clearSelection()
            hit.setSelected(True)
            node = hit.node
            if node.missing:
                if len(self.graph.nodes) >= 2:
                    menu.addAction(icon("add"), "Связать с другой главой…", self._add_link_dialog)
                menu.addAction(icon("trash", "#ef7d8a"), "Удалить пропуск с графа",
                               lambda: self.missing_deleted.emit(node.id))
            elif node.item is not None:
                it = node.item
                menu.addAction(icon("eye"), "Листать страницы", lambda: self._open_node_viewer(node))
                if len(self.graph.nodes) >= 2:
                    menu.addAction(icon("add"), "Связать с другой главой…", self._add_link_dialog)
                menu.addAction(icon("build"), "Отправить цепочку в Сборку", self._send_chain)
                menu.addSeparator()
                menu.addAction(icon("globe"), "Найти в сети…", lambda: self.request_online_lookup.emit(it))
                menu.addAction(icon("edit"), "Изменить данные и теги…", lambda: self.request_edit_item.emit(it))
                menu.addAction(icon("folder"), "Открыть папку",
                               lambda: dialogs.open_dir(Path(it.path).parent if it.is_archive else Path(it.path)))
                menu.addAction(icon("open"), "Показать в Проводнике", lambda: self.request_reveal_item.emit(it))
                if not it.offline:
                    menu.addAction(icon("edit"), "Переименовать на диске…", lambda: self.request_rename_item.emit(it))
                    menu.addSeparator()
                    menu.addAction(icon("trash", "#ef7d8a"), "Удалить папку в Корзину…",
                                   lambda: self.request_delete_items.emit([it]))
        elif isinstance(hit, EdgeGraphicsItem):
            self.scene.clearSelection()
            hit.setSelected(True)
            if hit.edge.origin != "auto":
                menu.addAction(icon("trash", "#ef7d8a"), "Удалить эту связь",
                               lambda: self.edge_deleted.emit(hit.edge.src, hit.edge.dst, hit.edge.kind))
            else:
                act = menu.addAction("Автоматическая связь серии")
                act.setEnabled(False)
        else:
            if len(self.graph.nodes) >= 2:
                menu.addAction(icon("add"), "Связать главы…", self._add_link_dialog)
            menu.addAction(icon("edit"), "Добавить недостающую главу…", self._add_missing_dialog)
            menu.addAction(icon("sparkle"), "ИИ и агенты (Antigravity / Unsloth)…", self._trigger_external_ai)
            menu.addSeparator()
            menu.addAction("Подогнать масштаб", self.fit_graph)
        if not menu.isEmpty():
            menu.exec(global_pos)

    def rebuild_scene(self):
        old_center = self.canvas.mapToScene(self.canvas.viewport().rect().center())
        old_key = self._view_key
        old_selection = self._selected_node_item()
        selected_id = old_selection.node.id if old_selection else None
        self.scene.clearSelection()
        self._edges.clear()
        self.scene.clear()
        self.node_graphics.clear()

        if self.focused_uid and self.focus_only_branch:
            full_graph = build_graph(
                self.all_items, self.series_list, self.saved_edges, self.missing_nodes,
                author_key="__all__", proposal=self.preview_proposal,
            )
            comp = filter_connected_component(full_graph, self.focused_uid)
            if len(comp.nodes) > 1:
                self.graph = comp
            else:
                self.focus_only_branch = False
                self.graph = build_graph(
                    self.all_items, self.series_list, self.saved_edges, self.missing_nodes,
                    author_key=self.current_author_key, proposal=self.preview_proposal,
                )
        else:
            self.graph = build_graph(
                self.all_items, self.series_list, self.saved_edges, self.missing_nodes,
                author_key=self.current_author_key, proposal=self.preview_proposal,
            )

        self._view_key = (self.current_author_key, self.focused_uid, self.focus_only_branch,
                          id(self.preview_proposal), frozenset(self.graph.nodes))
        preserve = old_key == self._view_key
        self._manual_layout = False
        self._columns = self._column_count()
        positions = _compute_layout(self.graph, self._columns)
        for nid, node in self.graph.nodes.items():
            gitem = NodeGraphicsItem(node, None, self._open_node_viewer)
            gitem.setPos(positions[nid])
            gitem.on_move = self._node_moved
            self.scene.addItem(gitem)
            self.node_graphics[nid] = gitem

        for edge in self.graph.edges:
            if edge.src in self.node_graphics and edge.dst in self.node_graphics:
                eitem = EdgeGraphicsItem(edge, self.node_graphics[edge.src], self.node_graphics[edge.dst])
                self._edges.append(eitem)
                self.scene.addItem(eitem)

        self._update_bounds()

        if self.focused_uid and self.focused_uid in self.node_graphics:
            target_g = self.node_graphics[self.focused_uid]
            target_g.setSelected(True)
            node = target_g.node
            if self.focus_only_branch:
                self.focus_label.setText(f"Связи для «{node.title}»  ·  карточек в ветке: {len(self.graph.nodes)}")
                self.btn_focus_toggle.setText("Показать все работы автора")
                self.btn_focus_toggle.show()
                self.btn_focus_ai.hide()
            else:
                full_graph = build_graph(
                    self.all_items, self.series_list, self.saved_edges, self.missing_nodes,
                    author_key="__all__", proposal=self.preview_proposal,
                )
                comp = filter_connected_component(full_graph, self.focused_uid)
                if len(comp.nodes) > 1:
                    self.focus_label.setText(f"Выбрана «{node.title}»  ·  показаны все работы автора ({len(self.graph.nodes)})")
                    self.btn_focus_toggle.setText("Только ветка этой манги")
                    self.btn_focus_toggle.show()
                    self.btn_focus_ai.hide()
                else:
                    self.focus_label.setText(
                        f"У «{node.title}» пока нет связей — показаны работы автора. Свяжите вручную или через ИИ / Unsloth."
                    )
                    self.btn_focus_toggle.hide()
                    self.btn_focus_ai.show()
            self.focus_banner.show()
        else:
            if self.focused_uid:
                self.focused_uid = None
                self.focus_only_branch = False
            self.focus_banner.hide()

        if preserve:
            if selected_id in self.node_graphics:
                self.scene.clearSelection()
                self.node_graphics[selected_id].setSelected(True)
            self.canvas.centerOn(old_center)
        else:
            self._start_view()
        self._update_controls()

    def _column_count(self):
        # Leave space for the outer connector rails and their hit areas.
        width = self.canvas.viewport().width() - 2 * (MARGIN + 30)
        return max(1, min(4, (width + HGAP) // (NODE_W + HGAP)))

    def _update_bounds(self):
        rail = max((abs(n.x() + NODE_W / 2) for n in self.node_graphics.values()), default=0)
        for edge in self._edges:
            edge.rail = rail + NODE_W / 2 + 20
            edge.sync_geometry()
        rect = self.scene.itemsBoundingRect()
        self.scene.setSceneRect(rect.adjusted(-MARGIN, -MARGIN, MARGIN, MARGIN))

    def _node_moved(self):
        self._manual_layout = True
        self._resize_timer.start(80)

    def _reflow(self):
        if not self.isVisible() or not self.node_graphics:
            return
        if self._manual_layout:
            self._update_bounds()
            return
        columns = self._column_count()
        if columns == self._columns:
            return
        self._columns = columns
        canvas = self.canvas
        at_start = canvas.verticalScrollBar().value() == canvas.verticalScrollBar().minimum()
        center = canvas.mapToScene(canvas.viewport().rect().center())
        anchor = min(self.node_graphics.values(), key=lambda n: (
            n.sceneBoundingRect().center() - center).manhattanLength())
        offset = anchor.pos() - center
        for uid, pos in _compute_layout(self.graph, columns).items():
            item = self.node_graphics[uid]
            item.on_move = None
            item.setPos(pos)
            item.on_move = self._node_moved
        self._update_bounds()
        if at_start and not self.focused_uid:
            canvas.navigate(Qt.Key_Home)
        else:
            canvas.centerOn(anchor.pos() - offset)

    def showEvent(self, event):
        super().showEvent(event)
        self._reflow()
        self.canvas.setFocus()

    def _start_view(self):
        self.canvas.zoom()
        if self.focused_uid in self.node_graphics:
            self.canvas.centerOn(self.node_graphics[self.focused_uid])
        else:
            self.canvas.centerOn(0, self.scene.sceneRect().top())
            self.canvas.navigate(Qt.Key_Home)

    def reset_zoom(self):
        self.canvas.zoom()
        self.canvas.setFocus()

    def fit_graph(self):
        self.canvas.zoom()
        rect = self.scene.sceneRect()
        if rect.width() > self.canvas.viewport().width() or rect.height() > self.canvas.viewport().height():
            self.canvas.fitInView(rect, Qt.KeepAspectRatio)
        self.canvas.zoom_changed.emit(self.canvas.transform().m11())
        self.canvas.setFocus()

    def _selected_node_item(self):
        for it in self.scene.selectedItems():
            if isinstance(it, NodeGraphicsItem):
                return it
        return None

    def _selected_edge_item(self):
        for it in self.scene.selectedItems():
            if isinstance(it, EdgeGraphicsItem):
                return it
        return None

    def _update_controls(self):
        has_nodes = len(self.graph.nodes) > 0
        if self.focused_uid and self.focus_only_branch:
            can_link = len(self.all_items) >= 2
        else:
            can_link = len(self.graph.nodes) >= 2
        self.btn_link.setEnabled(can_link)
        self.btn_to_build.setEnabled(any(not n.missing for n in self.graph.nodes.values()))
        sel_edge = self._selected_edge_item()
        sel_node = self._selected_node_item()
        can_del = (sel_edge is not None and sel_edge.edge.origin != "auto") or (
            sel_node is not None and sel_node.node.missing
        )
        self.btn_del.setEnabled(can_del)

    def _open_node_viewer(self, node: GraphNode):
        if node.item and not node.missing:
            PageViewer(self, node.item).exec()

    def _add_link_dialog(self):
        if self.focused_uid and self.focus_only_branch:
            author_graph = build_graph(
                self.all_items, self.series_list, self.saved_edges, self.missing_nodes,
                author_key=self.current_author_key, proposal=self.preview_proposal,
            )
            merged_nodes = {**author_graph.nodes, **self.graph.nodes}
            nodes = sorted(merged_nodes.values(), key=lambda n: natural(n.title))
        else:
            nodes = sorted(self.graph.nodes.values(), key=lambda n: natural(n.title))
        if len(nodes) < 2:
            return
        d = QDialog(self)
        d.setWindowTitle("Добавить связь между главами")
        d.setMinimumWidth(500)
        layout = QVBoxLayout(d)
        layout.setContentsMargins(20, 18, 20, 18)
        layout.setSpacing(12)
        layout.addWidget(label("Связать две главы", "headline"))

        form = QFormLayout()
        form.setSpacing(10)
        src_box = QComboBox()
        dst_box = QComboBox()
        for n in nodes:
            caption = f"{n.title} ({n.pages} стр.)" if not n.missing else f"[Нет на диске] {n.title}"
            src_box.addItem(caption, n.id)
            dst_box.addItem(caption, n.id)
        sel = self._selected_node_item()
        if sel:
            idx = src_box.findData(sel.node.id)
            if idx >= 0:
                src_box.setCurrentIndex(idx)
                dst_box.setCurrentIndex((idx + 1) % len(nodes))
        else:
            dst_box.setCurrentIndex(1)

        kind_box = QComboBox()
        for code, title in EDGE_KINDS.items():
            kind_box.addItem(title, code)
        note_edit = QLineEdit()
        note_edit.setPlaceholderText("Необязательно: например «Том 1 → Том 2»")

        form.addRow("От (предыдущая)", src_box)
        form.addRow("К (следующая)", dst_box)
        form.addRow("Тип связи", kind_box)
        form.addRow("Пояснение", note_edit)
        layout.addLayout(form)

        def save():
            s_id, d_id, kind = src_box.currentData(), dst_box.currentData(), kind_box.currentData()
            if s_id == d_id:
                dialogs.message(d, "Выберите две разные главы", "Глава не может быть связана сама с собой.")
                return
            if kind == "sequel" and has_sequel_cycle(self.graph.edges, s_id, d_id):
                dialogs.message(d, "Получается замкнутый круг",
                                "Эта связь создаёт цикл продолжений. Проверьте направление стрелки.")
                return
            d.accept()

        layout.addLayout(row(None, button("Отмена", d.reject), button("Связать", save, "check", "primary")))
        if d.exec() == QDialog.Accepted:
            self.edge_added.emit(src_box.currentData(), dst_box.currentData(),
                                 kind_box.currentData(), note_edit.text().strip())

    def _add_missing_dialog(self):
        d = QDialog(self)
        d.setWindowTitle("Добавить пропущенную главу")
        d.setMinimumWidth(440)
        layout = QVBoxLayout(d)
        layout.setContentsMargins(20, 18, 20, 18)
        layout.setSpacing(12)
        layout.addWidget(label("Карточка отсутствующей главы", "headline"))
        layout.addWidget(label("Она появится на графе пунктиром — так сразу видно, чего не хватает в серии.", "muted", True))
        form = QFormLayout()
        title = QLineEdit()
        title.setPlaceholderText("Например: Глава 2 или Том 5")
        date = QLineEdit()
        date.setPlaceholderText("Например: 2025-06 (необязательно)")
        note = QLineEdit()
        note.setPlaceholderText("Заметка (необязательно)")
        form.addRow("Название", title)
        form.addRow("Дата выхода", date)
        form.addRow("Заметка", note)
        layout.addLayout(form)

        def save():
            if not title.text().strip():
                dialogs.message(d, "Введите название", "Укажите название пропущенной части.")
                return
            d.accept()

        layout.addLayout(row(None, button("Отмена", d.reject), button("Добавить", save, "add", "primary")))
        if d.exec() == QDialog.Accepted:
            author = self.author_display_map.get(self.current_author_key, "")
            self.missing_added.emit(f"missing:{uuid4().hex[:8]}", title.text().strip(),
                                    author, date.text().strip(), note.text().strip())

    def _delete_selected(self):
        sel_edge = self._selected_edge_item()
        if sel_edge and sel_edge.edge.origin != "auto":
            self.edge_deleted.emit(sel_edge.edge.src, sel_edge.edge.dst, sel_edge.edge.kind)
            return
        sel_node = self._selected_node_item()
        if sel_node and sel_node.node.missing:
            self.missing_deleted.emit(sel_node.node.id)

    def _trigger_external_ai(self):
        visible_items = [n.item for n in self.graph.nodes.values() if n.item is not None and not n.missing]
        author_label = self.author_display_map.get(self.current_author_key, "")
        self.open_external_ai.emit(visible_items, list(self.graph.edges), author_label)

    def _send_chain(self):
        sel = self._selected_node_item()
        seed_id = sel.node.id if sel else None
        chain = extract_reading_chain(self.graph, seed_id)
        if not chain:
            dialogs.message(self, "Нет глав для сборки", "В выбранной цепочке нет локальных папок.")
            return
        title = (self.preview_proposal.series_title if self.preview_proposal and self.preview_proposal.series_title
                 else chain[0].title)
        author = self.author_display_map.get(self.current_author_key, "") or next((i.author for i in chain if i.author), "")
        self.send_chain_to_builder.emit(chain, title, author)

    def _accept_proposal(self):
        if self.preview_proposal:
            prop = self.preview_proposal
            self.preview_proposal = None
            self.prop_banner.hide()
            self.proposal_accepted.emit(prop)

    def _reject_proposal(self):
        self.clear_proposal_preview()
        self.proposal_rejected.emit()
