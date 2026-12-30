from collections import OrderedDict
from pathlib import Path

from PySide6.QtCore import QBuffer, QIODevice, QSize, Qt
from PySide6.QtGui import QColor, QFont, QIcon, QImageReader, QPainter, QPixmap
from PySide6.QtWidgets import (QFrame, QHBoxLayout, QLabel, QPushButton, QStyle,
                               QStyledItemDelegate, QVBoxLayout, QWidget)

from ..core.scanner import read_page_bytes

BG = "#0f1117"
SURFACE = "#161923"
CARD = "#1b1f2c"
CARD_HOVER = "#232839"
BORDER = "#272d3f"
TEXT = "#eef0f8"
MUTED = "#8f98b2"
PURPLE = "#9f85ff"
PURPLE_HOVER = "#b59fff"
GOLD = "#f5be6b"
MINT = "#64d8b4"
DANGER = "#ef7d8a"

LOGO = """<svg width="96" height="96" viewBox="0 0 96 96" xmlns="http://www.w3.org/2000/svg">
<rect x="2" y="2" width="92" height="92" rx="24" fill="#9f85ff"/>
<path d="M17 25L40 31L48 42L56 31L79 25V68L55 74L48 79L41 74L17 68Z" fill="#181329"/>
<path d="M25 35L38 39L48 55L58 39L71 35V60L58 64L48 70L38 64L25 60Z" fill="#ede8ff"/>
<path d="M48 54V71M25 35L38 39V64M71 35L58 39V64" stroke="#181329" stroke-width="4" fill="none"/>
</svg>"""

ICONS = {
    "folder": "M3 19V5H10L12 8H21V19Z M3 11H21",
    "scan": "M4 4V10H10M4 10A8 8 0 1 1 6 17.5",
    "search": "M17 10A7 7 0 1 1 3 10A7 7 0 1 1 17 10M15.5 15.5L21 21",
    "build": "M3 8L12 3L21 8V17L12 22L3 17Z M3 8L12 13L21 8M12 13V22",
    "book": "M12 6Q7 3 2 5V19Q7 17 12 20Q17 17 22 19V5Q17 3 12 6V20",
    "list": "M8 6H21M8 12H21M8 18H21M3 6H4M3 12H4M3 18H4",
    "grid": "M3 3H10V10H3ZM14 3H21V10H14ZM3 14H10V21H3ZM14 14H21V21H14Z",
    "edit": "M4 16L16 4L20 8L8 20L3 21Z M14 6L18 10",
    "up": "M5 15L12 8L19 15",
    "down": "M5 9L12 16L19 9",
    "left": "M15 5L8 12L15 19",
    "right": "M9 5L16 12L9 19",
    "open": "M10 5H4V20H19V14 M14 4H20V10 M20 4L10 14",
    "reset": "M4 4V10H10M4 10A8.5 8.5 0 1 1 5 17",
    "more": "M4 12H5M11.5 12H12.5M19 12H20",
    "add": "M4 12H20M12 4V20",
    "close": "M5 5L19 19M5 19L19 5",
    "settings": "M3 7H7M11 7H21M3 17H13M17 17H21M11 7A2 2 0 1 1 7 7A2 2 0 1 1 11 7M17 17A2 2 0 1 1 13 17A2 2 0 1 1 17 17",
    "check": "M4 12L9 17L20 6",
    "compare": "M2 5H9V19H2ZM15 5H22V19H15Z",
    "eye": "M2 12C5 6.5 19 6.5 22 12C19 17.5 5 17.5 2 12ZM12 9A3 3 0 1 1 12 15A3 3 0 1 1 12 9Z",
    "globe": "M12 2A10 10 0 1 1 12 22A10 10 0 1 1 12 2ZM2 12H22M12 2C15 6 15 18 12 22C9 18 9 6 12 2Z",
    "sparkle": "M12 2L14.5 9.5L22 12L14.5 14.5L12 22L9.5 14.5L2 12L9.5 9.5Z",
    "trash": "M4 7H20M9 7V4H15V7M6 7L7 20H17L18 7",
    "user": "M12 12A4 4 0 1 0 12 4A4 4 0 1 0 12 12ZM4 20C4 16.5 7.5 14.5 12 14.5C16.5 14.5 20 16.5 20 20",
    "filter": "M3 5H21L14 13V19L10 21V13L3 5Z",
    "tag": "M3 11V4H10L20 14L13 21L3 11ZM7.5 7.5H7.51",
    "graph": "M6 6A2.5 2.5 0 1 0 6 1A2.5 2.5 0 1 0 6 6ZM6 23A2.5 2.5 0 1 0 6 18A2.5 2.5 0 1 0 6 23ZM18 14.5A2.5 2.5 0 1 0 18 9.5A2.5 2.5 0 1 0 18 14.5ZM6 6V18M8.3 4.8L15.7 10.7M8.3 19.2L15.7 13.3",
    "fullscreen": "M4 9V4H9M15 4H20V9M20 15V20H15M9 20H4V15",
    "exit_fullscreen": "M9 4V9H4M20 9H15V4M15 20V15H20M4 15H9V20",
    "play": "M7 5L19 12L7 19Z",
    "pause": "M7 5H10V19H7ZM14 5H17V19H14Z",
    "merge": "M6 4V9C6 12 9 13 12 13M18 4V9C18 12 15 13 12 13M12 13V20M9 17L12 20L15 17",
    "unlink": "M8 12H4M20 12H16M10 7L7 4M14 17L17 20M14 7L17 4M10 17L7 20",
}

_ICON_CACHE = {}
_COVER_CACHE = OrderedDict()
_COVER_LIMIT = 450


def icon(name, color="#d8ddf0"):
    cache_key = (name, color)
    if cache_key in _ICON_CACHE:
        return _ICON_CACHE[cache_key]
    pic = QPixmap()
    svg = LOGO if name == "logo" else (
        f'<svg width="24" height="24" xmlns="http://www.w3.org/2000/svg"><path d="{ICONS[name]}" '
        f'stroke="{color}" stroke-width="1.8" fill="none" stroke-linecap="round" stroke-linejoin="round"/></svg>'
    )
    pic.loadFromData(svg.encode(), "SVG")
    ic = QIcon(pic)
    _ICON_CACHE[cache_key] = ic
    return ic


def _decode_pixmap(source, width, height, *, is_bytes=False):
    if is_bytes:
        buf = QBuffer()
        buf.setData(source)
        buf.open(QIODevice.ReadOnly)
        reader = QImageReader(buf)
    else:
        reader = QImageReader(str(source))
    reader.setAutoTransform(True)
    size = reader.size()
    if not size.isValid() or size.width() * size.height() > 90_000_000:
        return QPixmap()
    target = QSize(size)
    target.scale(width * 2, height * 2, Qt.KeepAspectRatio)
    if target.width() < size.width() or target.height() < size.height():
        reader.setScaledSize(target)
    img = reader.read()
    if img.isNull():
        return QPixmap()
    return QPixmap.fromImage(img).scaled(width, height, Qt.KeepAspectRatio, Qt.SmoothTransformation)


def cover(file, width=100, height=132):
    return _decode_pixmap(file, width, height, is_bytes=False)


def load_cover(item, width=164, height=212, page_index=0):
    """Cached cover/page thumbnail loader for both regular folders and ZIP/CBZ archives."""
    if item is None or item.offline or not item.pages:
        return QPixmap()
    idx = max(0, min(page_index, len(item.pages) - 1))
    page = item.pages[idx]
    cache_key = (item.path, page.name, page.mtime, width, height)
    if cache_key in _COVER_CACHE:
        _COVER_CACHE.move_to_end(cache_key)
        return _COVER_CACHE[cache_key]
    try:
        if item.is_archive:
            raw = read_page_bytes(item.path, page.name, is_archive=True)
            pix = _decode_pixmap(raw, width, height, is_bytes=True)
        else:
            pix = _decode_pixmap(Path(item.path, page.name), width, height, is_bytes=False)
    except OSError:
        pix = QPixmap()
    _COVER_CACHE[cache_key] = pix
    while len(_COVER_CACHE) > _COVER_LIMIT:
        _COVER_CACHE.popitem(last=False)
    return pix


def load_page_image(item, page_index, max_w=1100, max_h=1100):
    """Load a crisp full-size page pixmap for the Quick Page Viewer."""
    if item is None or item.offline or not item.pages:
        return QPixmap()
    idx = max(0, min(page_index, len(item.pages) - 1))
    page = item.pages[idx]
    try:
        if item.is_archive:
            raw = read_page_bytes(item.path, page.name, is_archive=True)
            return _decode_pixmap(raw, max_w, max_h, is_bytes=True)
        return _decode_pixmap(Path(item.path, page.name), max_w, max_h, is_bytes=False)
    except OSError:
        return QPixmap()


def label(text="", name="", wrap=False):
    w = QLabel(text)
    w.setTextFormat(Qt.PlainText)
    w.setObjectName(name)
    w.setWordWrap(wrap)
    return w


def button(text, fn=None, glyph="", role="", tip=""):
    w = QPushButton(text)
    w.setObjectName(role)
    w.setCursor(Qt.PointingHandCursor)
    if glyph:
        tint = "#161128" if role == "primary" else (DANGER if role == "danger" else "#c4cbe0")
        w.setIcon(icon(glyph, tint))
        w.setIconSize(QSize(17, 17))
    if fn:
        w.clicked.connect(lambda: fn())
    if tip:
        w.setToolTip(tip)
    w.setAutoDefault(False)
    return w


def panel(name="", spacing=10, margin=0, horizontal=False):
    w = QFrame() if name else QWidget()
    w.setObjectName(name)
    layout = (QHBoxLayout if horizontal else QVBoxLayout)(w)
    layout.setSpacing(spacing)
    layout.setContentsMargins(margin, margin, margin, margin)
    return w, layout


def row(*widgets, space=8):
    layout = QHBoxLayout()
    layout.setSpacing(space)
    for widget in widgets:
        if widget is None:
            layout.addStretch()
        else:
            layout.addWidget(widget)
    return layout


class SeriesDelegate(QStyledItemDelegate):
    """Kept for compatibility with auxiliary lists."""
    def sizeHint(self, option, index):
        return QSize(100, 62)

    def paint(self, painter: QPainter, option, index):
        title, subtitle, color = index.data(Qt.UserRole)
        painter.save()
        painter.setRenderHint(QPainter.Antialiasing)
        r = option.rect.adjusted(0, 2, 0, -2)
        selected = option.state & QStyle.State_Selected
        hover = option.state & QStyle.State_MouseOver
        if selected or hover:
            painter.setBrush(QColor("#2c2642" if selected else "#202433"))
            painter.setPen(Qt.NoPen)
            painter.drawRoundedRect(r, 9, 9)
        painter.setPen(Qt.NoPen)
        painter.setBrush(QColor(color))
        painter.drawEllipse(r.left() + 12, r.center().y() - 3, 7, 7)
        for text, y, bold, ink in ((title, 8, True, TEXT), (subtitle, 31, False, MUTED)):
            f = QFont("Segoe UI")
            f.setPixelSize(13 if bold else 12)
            if bold:
                f.setWeight(QFont.DemiBold)
            painter.setFont(f)
            painter.setPen(QColor(ink))
            area = r.adjusted(28, y, -10, 0)
            painter.drawText(area, Qt.AlignLeft | Qt.AlignTop,
                             painter.fontMetrics().elidedText(text, Qt.ElideRight, area.width()))
        painter.restore()


STYLE = """
* { font-family: "Segoe UI"; font-size: 14px; color: #eef0f8; outline: none; }
QWidget { background: transparent; }
QMainWindow, QDialog, QMessageBox, QFrame#base { background: #0f1117; }
QFrame#top { background: #151822; border-bottom: 1px solid #232838; }
QFrame#side { background: #141721; border-right: 1px solid #232838; }
QFrame#bar { background: #151822; border-top: 1px solid #232838; }
QFrame#card, QFrame#sheet { background: #181c28; border: 1px solid #272d3f; border-radius: 14px; }
QFrame#pillbar { background: #0f1117; border: 1px solid #262c3e; border-radius: 10px; }

QLabel#brand { font-size: 17px; font-weight: 700; letter-spacing: -0.2px; }
QLabel#headline { font-size: 23px; font-weight: 700; letter-spacing: -0.3px; }
QLabel#section { font-size: 15px; font-weight: 600; }
QLabel#tiny { font-size: 12px; color: #8f98b2; }
QLabel#muted { color: #959eb8; font-size: 13px; }
QLabel#tag { color: #cbb9ff; background: #2c2444; font-size: 12px; font-weight: 600; padding: 3px 9px; border-radius: 6px; }
QLabel#good { color: #64d8b4; font-size: 13px; font-weight: 600; }
QLabel#warning { color: #f7c77c; background: #2d261e; border: 1px solid #443728; padding: 8px 12px; border-radius: 9px; font-size: 13px; }
QLabel#picture { background: #0d0f15; border-radius: 9px; color: #757f99; }

QPushButton, QComboBox, QLineEdit, QSpinBox {
  background: #202534; border: 1px solid #2e3447; border-radius: 8px; padding: 6px 13px; min-height: 22px; }
QLineEdit, QSpinBox, QComboBox { background: #12151e; padding: 6px 10px; selection-background-color: #6b52b3; }
QComboBox { padding-right: 18px; }
QComboBox QAbstractItemView, QMenu {
  background: #1d2130; border: 1px solid #32394e; selection-background-color: #3f3466; padding: 5px; border-radius: 8px; }
QMenu::item { padding: 7px 18px; border-radius: 5px; }
QMenu::item:selected, QComboBox QAbstractItemView::item:selected { background: #3f3466; }

QPushButton { font-weight: 600; }
QPushButton#primary { color: #161128; background: #9f85ff; border-color: #9f85ff; }
QPushButton#primary:hover { background: #b59fff; border-color: #b59fff; }
QPushButton#flat { background: transparent; border-color: transparent; color: #bcc3d9; font-weight: 500; }
QPushButton#flat:hover { background: #222737; color: #ffffff; border-color: transparent; }
QPushButton#mini { padding: 5px 8px; min-height: 20px; }
QPushButton#chip {
  background: #1a1e2b; border: 1px solid #2b3246; border-radius: 13px;
  padding: 3px 11px; min-height: 18px; font-size: 12px; font-weight: 500; color: #b8c0d9; }
QPushButton#chip:hover { background: #242a3c; border-color: #465070; color: #ffffff; }
QPushButton#chip[active="true"] {
  background: #2f264c; border-color: #9f85ff; color: #e6dcff; font-weight: 600; }
QPushButton#chip[excluded="true"] {
  background: #331e26; border-color: #ef7d8a; color: #f6b3bc; font-weight: 600; }
QPushButton#filter_btn[active="true"] {
  background: #2b2444; border-color: #9f85ff; color: #e2d8ff; }
QFrame#filterbar {
  background: #141824; border: 1px solid #262c3e; border-radius: 12px; }
QPushButton#danger { color: #f38c98; background: #281b22; border-color: #442732; }
QPushButton#danger:hover { background: #37212b; border-color: #613545; }

QPushButton#nav {
  background: transparent; border: none; border-radius: 8px; padding: 6px 16px;
  color: #9ba4be; font-weight: 600; min-height: 22px; }
QPushButton#nav:hover { color: #eef0f8; background: #1d2130; }
QPushButton#nav[active="true"] { background: #2b2444; color: #d8cbff; }

QPushButton:hover { background: #292f42; border-color: #3e4661; }
QPushButton:pressed { background: #342d50; }
QPushButton:disabled, QPushButton#primary:disabled, QComboBox:disabled {
  background: #1a1d28; color: #5f6882; border-color: #252a38; }
QLineEdit:focus, QComboBox:focus, QSpinBox:focus, QPlainTextEdit:focus { border-color: #9f85ff; }

QListWidget, QTableWidget, QPlainTextEdit {
  background: #151822; border: 1px solid #262c3d; border-radius: 10px;
  selection-background-color: #322a4d; selection-color: #ffffff; }
QPlainTextEdit { padding: 10px; }
QListWidget#clean { background: transparent; border: none; }
QListWidget#authors { background: transparent; border: none; }
QListWidget#authors::item { padding: 7px 10px; border-radius: 8px; margin: 1px 0; }
QListWidget#authors::item:hover { background: #1c202e; }
QListWidget#authors::item:selected { background: #2c2444; color: #e2d8ff; font-weight: 600; }

QTableWidget::item { padding: 0 8px; border: none; }
QTableWidget { alternate-background-color: #181c28; }
QHeaderView::section { background: #1c202e; color: #959eb8; border: none; padding: 8px; font-size: 12px; font-weight: 600; }

QProgressBar { background: #202534; border: none; border-radius: 3px; max-height: 6px; }
QProgressBar::chunk { background: #9f85ff; border-radius: 3px; }
QScrollBar:vertical { width: 8px; background: transparent; margin: 2px; }
QScrollBar::handle:vertical { min-height: 30px; background: #333a4f; border-radius: 4px; }
QScrollBar::handle:vertical:hover { background: #47506c; }
QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
QScrollArea { border: none; }
QCheckBox { spacing: 8px; }
QCheckBox::indicator { width: 16px; height: 16px; border-radius: 4px; border: 1px solid #4e5773; background: #141722; }
QCheckBox::indicator:checked { background: #9f85ff; border-color: #9f85ff; }
QTabWidget::pane { border: 1px solid #252b3d; border-radius: 10px; background: #141721; top: -1px; }
QTabBar::tab { background: transparent; color: #959eb8; padding: 8px 16px; border: 1px solid transparent; border-top-left-radius: 8px; border-top-right-radius: 8px; font-weight: 600; }
QTabBar::tab:hover { color: #eef0f8; background: #1a1e2b; }
QTabBar::tab:selected { background: #141721; color: #d8cbff; border-color: #252b3d; border-bottom-color: #141721; }
QToolTip { color: #f0f2fa; background: #23283a; border: 1px solid #3c445e; padding: 6px 8px; border-radius: 6px; }
"""
