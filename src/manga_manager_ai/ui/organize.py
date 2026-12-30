from collections import Counter
from pathlib import Path

from PySide6.QtCore import Qt
from PySide6.QtWidgets import (QAbstractItemView, QComboBox, QDialog, QFileDialog, QHeaderView,
                               QLineEdit, QTableWidget, QTableWidgetItem)
from PySide6.QtGui import QColor

from .dialogs import dialog, message
from .style import button, label, row, GOLD, MINT
from ..core.organize import Entry, blocked
from ..core.planner import human_size
from ..core.scanner import validate_dirs


def choose(parent):
    d, layout = dialog(parent, "Разложить по папкам", 880)
    d.resize(1080, 670)
    mode = QComboBox()
    mode.addItems(["По автору", "По группе перевода"])
    mode.setCurrentIndex(parent.store.get("organize_mode", 0))
    fallback = QLineEdit()
    fallback.setPlaceholderText("Имя для пустых строк")
    layout.addWidget(label("Каждое издание из отфильтрованного списка получит отдельную папку. "
                           "Снимите отметки с ненужных вариантов. Двойной щелчок по имени позволяет его исправить.", "muted", True))
    table = QTableWidget(0, 4)
    table.setHorizontalHeaderLabels(["Серия", "Папка источника", "Имя для раскладки", "Будущий путь"])
    table.setSelectionBehavior(QAbstractItemView.SelectRows)
    table.verticalHeader().hide()
    table.verticalHeader().setDefaultSectionSize(36)
    table.setShowGrid(False)
    table.setAlternatingRowColors(True)
    table.horizontalHeader().setSectionResizeMode(3, QHeaderView.Stretch)
    for i, size in enumerate((185, 190, 185)):
        table.setColumnWidth(i, size)
    items = [(o, slot.excluded) for s in parent.filtered if not s.hidden
             for slot in s.slots for o in slot.options]
    edits = [{}, {}]
    table.setRowCount(len(items))
    for i, (it, excluded) in enumerate(items):
        reason = blocked(it)
        for column, value in enumerate((it.title, Path(it.path).name, "", "")):
            cell = QTableWidgetItem(value)
            if column != 2:
                cell.setFlags(cell.flags() & ~Qt.ItemIsEditable)
            if column == 0:
                cell.setCheckState(Qt.Unchecked if excluded or reason else Qt.Checked)
            if reason:
                cell.setFlags(cell.flags() & ~Qt.ItemIsEnabled)
            cell.setToolTip(reason or it.path)
            table.setItem(i, column, cell)
    target = QLineEdit(parent.config["target"])
    target.setReadOnly(True)
    target.setPlaceholderText("Выберите отдельную папку для результата")
    summary = label("", "muted", True)
    apply = button("Скопировать", None, "folder", "primary")
    chosen = []

    def update():
        table.blockSignals(True)
        chosen.clear()
        counts = Counter()
        paths = []
        problems = 0
        for i, (it, _) in enumerate(items):
            entry = Entry(it, table.item(i, 2).text())
            try:
                path = entry.relative()
            except ValueError:
                path = None
            paths.append(path)
            if table.item(i, 0).checkState() == Qt.Checked:
                chosen.append(entry)
                counts[path] += 1
        for i, (it, _) in enumerate(items):
            path = paths[i]
            included = table.item(i, 0).checkState() == Qt.Checked
            reason = blocked(it)
            if included and not path:
                reason = "Укажите корректное имя"
            elif included and counts[path] > 1:
                reason = "Совпадение путей • уточните имя"
            if included and reason:
                problems += 1
            cell = table.item(i, 3)
            cell.setText(reason or (str(path) if path else "—"))
            cell.setToolTip(str(path or reason))
            cell.setForeground(QColor(GOLD if reason else MINT))
        table.blockSignals(False)
        size = human_size(sum(e.item.size for e in chosen))
        summary.setText(f"Выбрано • {len(chosen)} из {len(items)}    /    {size}    /    Требуют правки • {problems}")
        apply.setEnabled(bool(chosen and not problems and target.text()))

    def populate():
        table.blockSignals(True)
        k = mode.currentIndex()
        for i, (it, _) in enumerate(items):
            table.item(i, 2).setText(edits[k].get(i, it.translator if k else it.author))
        table.blockSignals(False)
        fallback.clear()
        update()

    def changed(cell):
        if cell.column() == 2:
            edits[mode.currentIndex()][cell.row()] = cell.text()
        update()

    def fill(from_root=False):
        k = mode.currentIndex()
        for i, (it, _) in enumerate(items):
            if not table.item(i, 2).text().strip() and not blocked(it):
                edits[k][i] = Path(it.root).name if from_root else fallback.text().strip()
        populate()

    def select_all(on):
        table.blockSignals(True)
        for i, (it, _) in enumerate(items):
            if not blocked(it):
                table.item(i, 0).setCheckState(Qt.Checked if on else Qt.Unchecked)
        table.blockSignals(False)
        update()

    def browse():
        value = QFileDialog.getExistingDirectory(d, "Папка вне источников")
        if value:
            target.setText(value)
            update()

    def submit():
        try:
            roots, output = validate_dirs(parent.config["sources"], target.text(), parent.store.path.parent)
            if any(output.is_relative_to(r) for r in roots):
                raise ValueError("Для раскладки нужна папка вне библиотеки")
        except (ValueError, OSError) as exc:
            message(d, "Проверьте папку", str(exc))
            return
        if message(d, f"Скопировать изданий • {len(chosen)}?", str(output) +
                   "\n\nБудут скопированы только страницы. Существующие папки изданий пропускаются. "
                   "При отмене уже готовые копии останутся.", ask=True):
            parent.store.set("organize_mode", mode.currentIndex())
            d.accept()

    layout.addLayout(row(mode, fallback, button("Заполнить пустые", fill),
                         button("Из имени источника", lambda: fill(True), tip="Взять имя выбранной папки библиотеки для пустых строк"),
                         button("Все", lambda: select_all(True)), button("Снять все", lambda: select_all(False))))
    layout.addWidget(table, 1)
    layout.addLayout(row(target, button("Куда сохранить", browse, "folder")))
    layout.addLayout(row(summary, None, button("Отмена", d.reject), apply))
    apply.clicked.connect(submit)
    table.itemChanged.connect(changed)
    mode.currentIndexChanged.connect(populate)
    populate()
    if d.exec() == QDialog.Accepted:
        return list(chosen), target.text()
