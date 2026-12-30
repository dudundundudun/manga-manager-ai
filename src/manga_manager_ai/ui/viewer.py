"""Minimalist Quick Page Viewer (Fullscreen + Slideshow + PageUp/PageDown) & Chapter Seam Viewer."""
from pathlib import Path

from PySide6.QtCore import QEvent, Qt, QTimer
from PySide6.QtGui import QKeySequence, QShortcut
from PySide6.QtWidgets import (QCheckBox, QComboBox, QDialog, QHBoxLayout, QLabel,
                               QMenu, QSizePolicy, QSpinBox, QVBoxLayout, QWidget)

from . import dialogs
from .style import button, icon, label, load_page_image, panel, row

SLIDESHOW_PRESETS = (1, 2, 3, 4, 5, 7, 10, 12, 15, 20, 30, 45, 60)
SLIDESHOW_MIN_SEC = 1
SLIDESHOW_MAX_SEC = 600


class PageViewer(QDialog):
    """Fast, distraction-free manga page reader with Fullscreen, Slideshow and PageUp/PageDown."""

    def __init__(self, parent, item, start_index=0):
        super().__init__(parent)
        self.item = item
        self.index = max(0, min(start_index, len(item.pages) - 1)) if item.pages else 0
        self._store = self._find_store(parent)
        saved_prefs = (self._store.get("viewer_prefs", {}) if self._store else {}) or {}
        initial_delay = int(saved_prefs.get("slideshow_sec") or 5)
        initial_delay = max(SLIDESHOW_MIN_SEC, min(SLIDESHOW_MAX_SEC, initial_delay))
        initial_loop = bool(saved_prefs.get("slideshow_loop", False))

        self._slideshow_active = False
        self._chrome_hidden = False
        self._slide_timer = QTimer(self)
        self._slide_timer.timeout.connect(self._on_slideshow_tick)

        self.setWindowFlags(
            Qt.Window
            | Qt.WindowMinimizeButtonHint
            | Qt.WindowMaximizeButtonHint
            | Qt.WindowCloseButtonHint
        )
        self.setWindowTitle(Path(item.path).name)
        self.resize(980, 840)
        self.setMinimumSize(640, 520)

        self._layout = QVBoxLayout(self)
        self._layout.setContentsMargins(18, 14, 18, 14)
        self._layout.setSpacing(10)

        # --- Top Bar ---
        self.top_bar = QWidget()
        top_row = QHBoxLayout(self.top_bar)
        top_row.setContentsMargins(0, 0, 0, 0)
        top_row.setSpacing(8)

        self.header = label(Path(item.path).name, "section")
        self.header.setMinimumWidth(100)
        self.header.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Preferred)
        self.header.setToolTip(item.path)
        self.counter = label("", "tag")
        self.slide_badge = label("", "good")
        self.slide_badge.hide()

        self.btn_fullscreen = button(
            "Во весь экран",
            self.toggle_fullscreen,
            "fullscreen",
            "flat",
            "Открыть / выйти из полноэкранного режима (F11, F или двойной клик по странице)",
        )
        self.btn_hide_bars = button(
            "Скрыть панели",
            self.toggle_chrome,
            role="flat",
            tip="Скрыть или вернуть верхнюю и нижнюю панели (клавиша H)",
        )
        self.btn_folder = button("Папка", self.open_folder, "open", "flat")

        top_row.addWidget(self.header, 1)
        top_row.addWidget(self.slide_badge)
        top_row.addWidget(self.counter)
        top_row.addWidget(self.btn_fullscreen)
        top_row.addWidget(self.btn_hide_bars)
        top_row.addWidget(self.btn_folder)
        self._layout.addWidget(self.top_bar)

        # --- Main Page Canvas ---
        self.canvas = QLabel()
        self.canvas.setObjectName("picture")
        self.canvas.setAlignment(Qt.AlignCenter)
        self.canvas.setMinimumSize(400, 360)
        self.canvas.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Expanding)
        self.canvas.setFocusPolicy(Qt.StrongFocus)
        self.canvas.setContextMenuPolicy(Qt.CustomContextMenu)
        self.canvas.customContextMenuRequested.connect(self._show_canvas_menu)
        self.canvas.setToolTip(
            "Колёсико мыши или PageUp / PageDown / ← / → — листать страницы · "
            "Двойной клик или F11 — во весь экран · S — слайд-шоу · H — скрыть/показать панели · ПКМ — меню"
        )
        self.canvas.installEventFilter(self)
        self._layout.addWidget(self.canvas, 1)

        # --- Bottom Bar (filename hint + navigation + slideshow controls) ---
        self.bottom_bar = QWidget()
        bottom_l = QVBoxLayout(self.bottom_bar)
        bottom_l.setContentsMargins(0, 0, 0, 0)
        bottom_l.setSpacing(8)

        self.file_hint = label("", "tiny")
        self.file_hint.setAlignment(Qt.AlignCenter)
        bottom_l.addWidget(self.file_hint)

        self.btn_first = button("Первая", lambda: self.go(0), role="flat", tip="Перейти на первую страницу (Home)")
        self.btn_prev = button(
            "Назад",
            lambda: self.step(-1),
            "left",
            tip="Предыдущая страница (← / A / Page Up)",
        )
        self.btn_next = button(
            "Вперёд",
            lambda: self.step(1),
            "right",
            "primary",
            tip="Следующая страница (→ / D / Пробел / Page Down)",
        )
        self.btn_last = button(
            "Последняя",
            lambda: self.go(len(self.item.pages) - 1),
            role="flat",
            tip="Перейти на последнюю страницу (End)",
        )

        # Slideshow controls: Start/Pause + Delay presets (1..60s) + Custom spinbox (1..600s) + Loop
        self.btn_slideshow = button(
            "Слайд-шоу",
            self.toggle_slideshow,
            "play",
            tip="Запустить или поставить на паузу автоматическое листание страниц (клавиша S)",
        )
        self.btn_slideshow.setEnabled(len(self.item.pages) >= 2)

        self.delay_preset = QComboBox()
        self.delay_preset.setToolTip("Задержка между страницами в слайд-шоу (от 1 до 60+ секунд)")
        for sec in SLIDESHOW_PRESETS:
            self.delay_preset.addItem(f"{sec} сек", sec)
        self.delay_preset.addItem("Своё время…", "custom")

        self.delay_spin = QSpinBox()
        self.delay_spin.setRange(SLIDESHOW_MIN_SEC, SLIDESHOW_MAX_SEC)
        self.delay_spin.setSuffix(" сек")
        self.delay_spin.setFixedWidth(84)
        self.delay_spin.setToolTip("Укажите любую задержку в секундах (от 1 до 600 сек)")

        self.loop_check = QCheckBox("По кругу")
        self.loop_check.setChecked(initial_loop)
        self.loop_check.setToolTip("Если включено, после последней страницы слайд-шоу начнётся снова с первой")
        self.loop_check.toggled.connect(self._save_prefs)

        # Initialize preset/spinbox with saved delay
        if initial_delay in SLIDESHOW_PRESETS:
            self.delay_preset.setCurrentIndex(self.delay_preset.findData(initial_delay))
            self.delay_spin.setValue(initial_delay)
            self.delay_spin.hide()
        else:
            self.delay_preset.setCurrentIndex(self.delay_preset.findData("custom"))
            self.delay_spin.setValue(initial_delay)
            self.delay_spin.show()

        self.delay_preset.currentIndexChanged.connect(self._on_delay_preset_changed)
        self.delay_spin.valueChanged.connect(self._on_delay_spin_changed)
        self.delay_spin.editingFinished.connect(lambda: self.canvas.setFocus())

        # Keep Space / arrow keys focused on page navigation instead of re-clicking toolbar buttons
        for ctrl in (
            self.btn_fullscreen, self.btn_hide_bars, self.btn_folder,
            self.btn_first, self.btn_prev, self.btn_next, self.btn_last,
            self.btn_slideshow, self.loop_check,
        ):
            ctrl.setFocusPolicy(Qt.NoFocus)

        controls = row(
            self.btn_first,
            self.btn_prev,
            self.btn_next,
            self.btn_last,
            None,
            self.btn_slideshow,
            self.delay_preset,
            self.delay_spin,
            self.loop_check,
            space=8,
        )
        bottom_l.addLayout(controls)
        self._layout.addWidget(self.bottom_bar)

        # Global window shortcuts (always work, including duplicated PageUp / PageDown!)
        for seq, fn in (
            (Qt.Key_PageUp, lambda: self.step(-1)),
            (Qt.Key_PageDown, lambda: self.step(1)),
            (Qt.Key_F11, self.toggle_fullscreen),
            (Qt.Key_F, self.toggle_fullscreen),
            (Qt.Key_S, self.toggle_slideshow),
            (Qt.Key_H, self.toggle_chrome),
        ):
            sc = QShortcut(QKeySequence(seq), self)
            sc.setContext(Qt.WindowShortcut)
            sc.activated.connect(fn)

        self.canvas.setFocus()
        self.render_page()

    @staticmethod
    def _find_store(parent):
        cur = parent
        while cur is not None:
            st = getattr(cur, "store", None)
            if st is not None and not getattr(st, "closed", False):
                return st
            cur = cur.parent() if hasattr(cur, "parent") else None
        return None

    def _save_prefs(self):
        if self._store is None or getattr(self._store, "closed", False):
            return
        try:
            self._store.set("viewer_prefs", {
                "slideshow_sec": self.slideshow_delay_seconds(),
                "slideshow_loop": self.loop_check.isChecked(),
            })
        except Exception:
            pass

    def slideshow_delay_seconds(self) -> int:
        data = self.delay_preset.currentData()
        if isinstance(data, int):
            return max(SLIDESHOW_MIN_SEC, min(SLIDESHOW_MAX_SEC, data))
        return max(SLIDESHOW_MIN_SEC, min(SLIDESHOW_MAX_SEC, self.delay_spin.value()))

    def set_slideshow_delay(self, seconds: int):
        sec = max(SLIDESHOW_MIN_SEC, min(SLIDESHOW_MAX_SEC, int(seconds)))
        self.delay_preset.blockSignals(True)
        self.delay_spin.blockSignals(True)
        idx = self.delay_preset.findData(sec)
        if idx >= 0:
            self.delay_preset.setCurrentIndex(idx)
            self.delay_spin.setValue(sec)
            self.delay_spin.hide()
        else:
            self.delay_preset.setCurrentIndex(self.delay_preset.findData("custom"))
            self.delay_spin.setValue(sec)
            self.delay_spin.show()
        self.delay_preset.blockSignals(False)
        self.delay_spin.blockSignals(False)
        self._apply_delay_change()

    def _on_delay_preset_changed(self, _idx):
        data = self.delay_preset.currentData()
        if data == "custom":
            self.delay_spin.show()
            self.delay_spin.setFocus()
            self.delay_spin.selectAll()
        else:
            self.delay_spin.blockSignals(True)
            self.delay_spin.setValue(int(data))
            self.delay_spin.blockSignals(False)
            self.delay_spin.hide()
            self.canvas.setFocus()
        self._apply_delay_change()

    def _on_delay_spin_changed(self, _val):
        self._apply_delay_change()

    def _apply_delay_change(self):
        self._save_prefs()
        if self._slideshow_active:
            sec = self.slideshow_delay_seconds()
            self._slide_timer.start(sec * 1000)
            self.slide_badge.setText(f"Слайд-шоу · {sec} сек")

    def start_slideshow(self):
        if len(self.item.pages) < 2:
            return
        sec = self.slideshow_delay_seconds()
        self._slideshow_active = True
        self._slide_timer.start(sec * 1000)
        self.btn_slideshow.setText("Пауза")
        self.btn_slideshow.setIcon(icon("pause", "#c4cbe0"))
        self.slide_badge.setText(f"Слайд-шоу · {sec} сек")
        self.slide_badge.show()

    def stop_slideshow(self, *, finished=False):
        self._slideshow_active = False
        self._slide_timer.stop()
        self.btn_slideshow.setText("Слайд-шоу")
        self.btn_slideshow.setIcon(icon("play", "#c4cbe0"))
        if finished:
            self.slide_badge.setText("Слайд-шоу завершено")
            self.slide_badge.show()
        else:
            self.slide_badge.hide()

    def toggle_slideshow(self):
        if self._slideshow_active:
            self.stop_slideshow()
        else:
            self.start_slideshow()

    def _on_slideshow_tick(self):
        if not self._slideshow_active or not self.item.pages:
            self.stop_slideshow()
            return
        if self.index >= len(self.item.pages) - 1:
            if self.loop_check.isChecked():
                self.index = 0
                self.render_page()
            else:
                self.stop_slideshow(finished=True)
            return
        self.index += 1
        self.render_page()

    def toggle_fullscreen(self):
        if self.isFullScreen():
            self.showNormal()
        else:
            self.showFullScreen()
        self._sync_fullscreen_ui()
        QTimer.singleShot(0, self.render_page)

    def _sync_fullscreen_ui(self):
        fs = self.isFullScreen()
        if fs:
            self._layout.setContentsMargins(6, 6, 6, 6)
            self._layout.setSpacing(6)
            self.btn_fullscreen.setText("Обычное окно")
            self.btn_fullscreen.setIcon(icon("exit_fullscreen", "#c4cbe0"))
        else:
            self._layout.setContentsMargins(18, 14, 18, 14)
            self._layout.setSpacing(10)
            self.btn_fullscreen.setText("Во весь экран")
            self.btn_fullscreen.setIcon(icon("fullscreen", "#c4cbe0"))

    def toggle_chrome(self):
        self._chrome_hidden = not self._chrome_hidden
        self.top_bar.setVisible(not self._chrome_hidden)
        self.bottom_bar.setVisible(not self._chrome_hidden)
        QTimer.singleShot(0, self.render_page)

    def eventFilter(self, obj, event):
        if obj is self.canvas:
            if event.type() == QEvent.MouseButtonDblClick and event.button() == Qt.LeftButton:
                self.toggle_fullscreen()
                return True
            if event.type() == QEvent.Wheel:
                delta = event.angleDelta().y()
                if delta > 0:
                    self.step(-1)
                    return True
                if delta < 0:
                    self.step(1)
                    return True
        return super().eventFilter(obj, event)

    def _show_canvas_menu(self, pos):
        menu = QMenu(self)
        menu.addAction(icon("right"), "Следующая страница (Page Down / →)", lambda: self.step(1))
        menu.addAction(icon("left"), "Предыдущая страница (Page Up / ←)", lambda: self.step(-1))
        menu.addSeparator()
        if self._slideshow_active:
            menu.addAction(icon("pause"), "Пауза слайд-шоу (S)", self.stop_slideshow)
        elif len(self.item.pages) >= 2:
            menu.addAction(icon("play"), f"Запустить слайд-шоу ({self.slideshow_delay_seconds()} сек)", self.start_slideshow)
        fs_label = "Выйти из полноэкранного режима (Esc / F11)" if self.isFullScreen() else "Во весь экран (F11)"
        menu.addAction(icon("exit_fullscreen" if self.isFullScreen() else "fullscreen"), fs_label, self.toggle_fullscreen)
        menu.addAction("Показать панели (H)" if self._chrome_hidden else "Скрыть панели (H)", self.toggle_chrome)
        menu.addSeparator()
        menu.addAction(icon("open"), "Открыть папку", self.open_folder)
        menu.exec(self.canvas.mapToGlobal(pos))

    def keyPressEvent(self, event):
        key_code = event.key()
        if key_code == Qt.Key_Escape:
            if self._chrome_hidden:
                self.toggle_chrome()
                return
            if self.isFullScreen():
                self.toggle_fullscreen()
                return
            super().keyPressEvent(event)
            return
        # Allow typing digits/arrows freely inside the custom seconds spinbox
        if self.delay_spin.hasFocus():
            super().keyPressEvent(event)
            return
        if key_code in (Qt.Key_Right, Qt.Key_PageDown, Qt.Key_Down, Qt.Key_D, Qt.Key_Space):
            self.step(1)
            return
        if key_code in (Qt.Key_Left, Qt.Key_PageUp, Qt.Key_Up, Qt.Key_A, Qt.Key_Backspace):
            self.step(-1)
            return
        if key_code == Qt.Key_Home:
            self.go(0)
            return
        if key_code == Qt.Key_End:
            self.go(len(self.item.pages) - 1)
            return
        super().keyPressEvent(event)

    def changeEvent(self, event):
        super().changeEvent(event)
        if event.type() == QEvent.WindowStateChange:
            self._sync_fullscreen_ui()
            QTimer.singleShot(0, self.render_page)

    def open_folder(self):
        target = Path(self.item.path).parent if self.item.is_archive else Path(self.item.path)
        dialogs.open_dir(target)

    def go(self, idx):
        if not self.item.pages:
            return
        self.index = max(0, min(idx, len(self.item.pages) - 1))
        if self._slideshow_active:
            self._slide_timer.start(self.slideshow_delay_seconds() * 1000)
        self.render_page()

    def step(self, delta):
        if not self.item.pages:
            return
        self.index = (self.index + delta) % len(self.item.pages)
        if self._slideshow_active:
            self._slide_timer.start(self.slideshow_delay_seconds() * 1000)
        self.render_page()

    def render_page(self):
        if not self.item.pages:
            self.canvas.setText("Нет страниц")
            return
        page = self.item.pages[self.index]
        self.counter.setText(f"{self.index + 1} / {len(self.item.pages)}")
        self.file_hint.setText(
            f"{page.name}   ·   Листание: ← / → / Page Up / Page Down / колёсико   ·   F11 — во весь экран   ·   S — слайд-шоу"
        )
        w = max(420, self.canvas.width() - 12)
        h = max(360, self.canvas.height() - 12)
        pix = load_page_image(self.item, self.index, w, h)
        if pix and not pix.isNull():
            self.canvas.setPixmap(pix)
        else:
            self.canvas.setText("Не удалось показать картинку")

    def resizeEvent(self, event):
        super().resizeEvent(event)
        self.render_page()

    def closeEvent(self, event):
        self._slide_timer.stop()
        self._slideshow_active = False
        super().closeEvent(event)


class SeamViewer(QDialog):
    """Side-by-side comparison of two chapter boundaries (Last page of A | First page of B)."""

    def __init__(self, parent, left_item, right_item):
        super().__init__(parent)
        self.left_item = left_item
        self.right_item = right_item
        self.left_idx = max(0, len(left_item.pages) - 1)
        self.right_idx = 0
        self.setWindowTitle("Проверка стыка глав")
        self.resize(1060, 740)

        layout = QVBoxLayout(self)
        layout.setContentsMargins(18, 14, 18, 14)
        layout.setSpacing(10)
        layout.addWidget(label("Сверьте конец предыдущей главы и начало следующей", "muted"))

        cols = QHBoxLayout()
        cols.setSpacing(14)
        self.left_box, self.left_img, self.left_meta = self._pane(
            "Конец: " + Path(left_item.path).name,
            lambda d: self._step("left", d),
        )
        self.right_box, self.right_img, self.right_meta = self._pane(
            "Начало: " + Path(right_item.path).name,
            lambda d: self._step("right", d),
        )
        cols.addWidget(self.left_box, 1)
        cols.addWidget(self.right_box, 1)
        layout.addLayout(cols, 1)
        layout.addLayout(row(None, button("Закрыть", self.accept, role="primary")))
        self.render_both()

    def _pane(self, title, stepper):
        box, box_layout = panel("card", 8, 12)
        head = label(title, "section")
        head.setMinimumWidth(80)
        head.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Preferred)
        head.setToolTip(title)
        box_layout.addWidget(head)
        img = QLabel()
        img.setObjectName("picture")
        img.setAlignment(Qt.AlignCenter)
        img.setMinimumSize(300, 380)
        img.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Expanding)
        box_layout.addWidget(img, 1)
        meta = label("", "tiny")
        meta.setAlignment(Qt.AlignCenter)
        box_layout.addLayout(row(
            button("", lambda: stepper(-1), "left", "mini"),
            None, meta, None,
            button("", lambda: stepper(1), "right", "mini"),
        ))
        return box, img, meta

    def _step(self, side, delta):
        if side == "left" and self.left_item.pages:
            self.left_idx = (self.left_idx + delta) % len(self.left_item.pages)
        elif side == "right" and self.right_item.pages:
            self.right_idx = (self.right_idx + delta) % len(self.right_item.pages)
        self.render_both()

    def render_both(self):
        for item, idx, img, meta in (
            (self.left_item, self.left_idx, self.left_img, self.left_meta),
            (self.right_item, self.right_idx, self.right_img, self.right_meta),
        ):
            if not item.pages:
                img.setText("Нет страниц")
                continue
            w = max(280, img.width() - 12)
            h = max(340, img.height() - 12)
            pix = load_page_image(item, idx, w, h)
            if pix and not pix.isNull():
                img.setPixmap(pix)
            else:
                img.setText("Недоступно")
            meta.setText(f"Стр. {idx + 1} / {len(item.pages)}  ·  {item.pages[idx].name}")

    def resizeEvent(self, event):
        super().resizeEvent(event)
        self.render_both()
