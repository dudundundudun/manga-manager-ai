from pathlib import Path
import shutil

from PySide6.QtCore import Qt, QUrl
from PySide6.QtGui import QDesktopServices, QSyntaxHighlighter, QColor
from PySide6.QtWidgets import (QApplication, QDialog, QVBoxLayout, QFormLayout, QListWidget,
    QLineEdit, QComboBox, QMessageBox, QFileDialog, QPlainTextEdit, QScrollArea,
    QCheckBox, QAbstractItemView)

from .style import label, button, row, panel, cover
from .. import diagnostics as diag
from ..core.builder import required_space
from ..core.scanner import validate_dirs
from ..core.parser import key, clean_number
from ..core.planner import human_size, page_names


def open_dir(path):
    if not Path(path).is_dir() or not QDesktopServices.openUrl(QUrl.fromLocalFile(str(path))):
        raise ValueError(f"Не удалось открыть папку • {path}")


def message(parent, title, text, ask=False, details=""):
    box = QMessageBox(parent)
    box.setWindowTitle("Manga Manager AI")
    box.setTextFormat(Qt.PlainText)
    box.setText(title)
    box.setInformativeText(text)
    if details:
        box.setDetailedText(details)
    if ask:
        ok = box.addButton("Подтвердить", QMessageBox.AcceptRole)
        cancel = box.addButton("Отмена", QMessageBox.RejectRole)
        box.setDefaultButton(cancel)
    else:
        ok = box.addButton("Закрыть", QMessageBox.AcceptRole)
    box.exec()
    return box.clickedButton() is ok


def dialog(parent, title, width=580):
    d = QDialog(parent)
    d.setWindowTitle(title)
    d.setMinimumWidth(width)
    layout = QVBoxLayout(d)
    layout.setContentsMargins(22, 22, 22, 22)
    layout.setSpacing(13)
    layout.addWidget(label(title, "headline"))
    return d, layout


def settings(parent, cfg, profile, preview):
    d, layout = dialog(parent, "Папки библиотеки", 630)
    layout.addWidget(label("Источники    /    Только чтение", "section"))
    roots = QListWidget()
    roots.addItems(cfg["sources"])
    roots.setSelectionMode(QAbstractItemView.ExtendedSelection)
    layout.addWidget(roots)

    def add():
        path = QFileDialog.getExistingDirectory(d, "Папка с мангой")
        if path and not roots.findItems(path, Qt.MatchExactly):
            roots.addItem(path)

    def remove():
        for item in roots.selectedItems():
            roots.takeItem(roots.row(item))

    layout.addLayout(row(button("Добавить", add, "add"), button("Убрать из списка", remove), None))
    layout.addWidget(label("Папка сборников", "section"))
    target = QLineEdit(cfg.get("target", ""))
    target.setPlaceholderText("Можно выбрать позже")

    def browse():
        path = QFileDialog.getExistingDirectory(d, "Куда складывать готовые сборники")
        if path:
            target.setText(path)
    layout.addLayout(row(target, button("Обзор", browse, "folder")))
    layout.addWidget(label("Выберите отдельную папку. Вложенная цель будет исключена из сканирования. "
                           "Изменения списка не удаляют файлы.", "muted", True))
    archive = QComboBox()
    archive.addItems(["Только папка", "Папка и CBZ", "Папка и ZIP"])
    extensions = ["", ".cbz", ".zip"]
    archive.setCurrentIndex(extensions.index(cfg.get("archive", "")))
    if not preview:
        layout.addLayout(row(label("Формат по умолчанию"), archive, None))
    result = {}

    def save():
        try:
            values = [roots.item(i).text() for i in range(roots.count())]
            if not values:
                raise ValueError("Добавьте хотя бы одну папку с мангой")
            paths, output = validate_dirs(values, target.text().strip(), profile)
        except (ValueError, OSError) as exc:
            diag.fault("Отклонены настройки папок", exc, warning=True)
            message(d, "Проверьте папки", str(exc))
            return
        result.update(sources=list(map(str, paths)), target=str(output or ""),
                      archive=extensions[archive.currentIndex()])
        d.accept()
    layout.addLayout(row(None, button("Отмена", d.reject), button("Сохранить и сканировать", save, "scan", "primary")))
    if d.exec():
        return result


def edit(parent, item, series, choices):
    d, layout = dialog(parent, "Исправить данные")
    layout.addWidget(label(item.path, "muted", True))
    if item.conflicts:
        layout.addWidget(label("\n".join(item.conflicts), "warning", True))
    layout.addWidget(label("Выберите существующую серию для привязки или введите название и автора вручную. "
                           "Исправления хранятся в базе программы.", "muted", True))
    form = QFormLayout()
    form.setSpacing(10)
    layout.addLayout(form)
    link = QComboBox()
    link.addItem("Ввести вручную")
    for s in choices:
        link.addItem(f"{s.title}   /   {s.author or '—'}", s)
    form.addRow("Привязать к", link)
    title = QLineEdit(item.title)
    author = QLineEdit(item.author)
    number = QLineEdit(item.number)
    volume = QLineEdit(item.volume)
    lang = QLineEdit(item.lang)
    translator = QLineEdit(item.translator)

    def linked(index):
        if index:
            s = link.currentData()
            title.setText(s.title)
            author.setText(s.author)
    link.currentIndexChanged.connect(linked)
    for caption, field in (("Серия", title), ("Автор", author), ("Номер или диапазон", number),
                           ("Том", volume), ("Язык", lang), ("Группа перевода", translator)):
        form.addRow(caption, field)
    separate = QCheckBox("Не объединять с другими работами")
    separate.setChecked(parent.decisions.get(("split", item.uid), False))
    layout.addWidget(separate)
    alias = QCheckBox("Запомнить новое имя автора для всех его работ")
    alias.setEnabled(bool(item.author))
    layout.addWidget(alias)

    def save():
        num = clean_number(number.text())
        if not key(title.text()) or (number.text().strip() and not num):
            message(d, "Проверьте поля", "Нужны название и корректный номер, например 2, 1.10 или 1-63.")
            return
        fields = dict(title=title.text().strip(), author=author.text().strip(), number=num,
                      volume=volume.text().strip(), lang=lang.text().strip().upper(),
                      translator=translator.text().strip(), marker="" if num else item.marker)
        if alias.isChecked() and fields["author"]:
            parent.store.decide("alias", key(item.author), fields["author"], item.author)
        parent.store.decide("split", item.uid, True if separate.isChecked() else None, item.path)
        parent.store.decide("edit", item.uid, {"digest": item.digest, "fields": fields}, item.path)
        d.accept()
    layout.addLayout(row(None, button("Отмена", d.reject), button("Применить", save, "check", "primary")))
    return d.exec()


def compare(parent, slot, series):
    d, layout = dialog(parent, slot.label + "   /   Издания", 410)
    d.resize(min(980, 365 * len(slot.options) + 60), 660)
    scroll = QScrollArea()
    scroll.setWidgetResizable(True)
    content, flow = panel(horizontal=True)
    scroll.setWidget(content)
    layout.addWidget(scroll)
    selected = []
    def select(it, action):
        selected.append((it, action))
        d.accept()

    def card(it):
        widget, group = panel("card", 9, 14)
        widget.setMinimumWidth(316)
        picture = label("", "picture")
        picture.setAlignment(Qt.AlignCenter)
        picture.setFixedHeight(205)
        group.addWidget(picture)
        index = 0
        counter = label("", "muted")
        def show(delta):
            nonlocal index
            index = (index + delta) % len(it.pages)
            page = it.pages[index]
            counter.setText(f"{index+1} / {len(it.pages)}")
            pic = cover(Path(it.path, page.name), 275, 200) if not it.offline else None
            if pic and not pic.isNull():
                picture.setPixmap(pic)
            else:
                picture.setText("Страница недоступна")
        show(0)
        group.addLayout(row(None, button("‹", lambda: show(-1)), counter,
                            button("›", lambda: show(1)), None))
        group.addWidget(label(f"{it.lang or 'Язык не указан'}   ·   {human_size(it.size)}", "section"))
        details = QPlainTextEdit()
        details.setReadOnly(True)
        details.setPlainText("\n".join([it.path, *it.conflicts, *it.warnings,
            f"Номер из имени • {it.parsed.number or '—'}",
            f"Теги • {', '.join(it.parsed.tags) or '—'}",
            *it.parsed.codes,
            *[f"{k} • {v}" for k, v in it.xml.items() if v],
            f"Код папки в журнале • {diag.reference(Path(it.path))}",
            f"SHA-256 • {it.digest}"]))
        group.addWidget(details)
        group.addLayout(row(button("Папка", lambda: open_dir(it.path), "open"),
                            button("Исправить", lambda: select(it, "edit"), "edit")))
        use = button("Выбрать это издание", lambda: select(it, "pick"), "check", "primary")
        use.setEnabled(not it.offline)
        group.addWidget(use)
        return widget
    for option in slot.options:
        flow.addWidget(card(option))
    layout.addLayout(row(None, button("Закрыть", d.reject)))
    if d.exec():
        return selected[0]


def show_text(parent, title, text):
    d, layout = dialog(parent, title)
    d.resize(820, 560)
    field = QPlainTextEdit()
    field.setReadOnly(True)
    field.setPlainText(text)
    layout.addWidget(field)
    layout.addLayout(row(None, button("Закрыть", d.accept)))
    d.exec()


class LogColors(QSyntaxHighlighter):
    def highlightBlock(self, text):
        prefix, _, _ = text.partition(" | ")
        self.setFormat(0, len(prefix), QColor("#969fb7"))
        start = prefix.find("[")
        for level, color in (("[ERROR]", "#ff929f"), ("[WARNING]", "#ffca7b"),
                             ("[DEBUG]", "#b39aff"), ("[INFO]", "#72debf")):
            if level in prefix:
                self.setFormat(start, len(level), QColor(color))
                if level in ("[ERROR]", "[WARNING]"):
                    self.setFormat(len(prefix), len(text) - len(prefix), QColor(color))
                break


def journal(parent):
    d, layout = dialog(parent, "Журнал работы", 810)
    d.resize(1020, 670)
    directory = parent.home / "logs"
    files = QComboBox()
    files.addItem("Текущий журнал", diag.FILENAME)
    for i in range(1, diag.BACKUPS + 1):
        name = f"{diag.FILENAME}.{i}"
        if (directory / name).is_file():
            files.addItem(f"Архив {i}", name)
    search = QLineEdit()
    search.setPlaceholderText("Код операции, исключение или текст")
    search.setClearButtonEnabled(True)
    issues = QCheckBox("Ошибки и предупреждения")
    layout.addLayout(row(files, search, issues))
    view = QPlainTextEdit()
    view.setReadOnly(True)
    view.setStyleSheet('font-family: Consolas; font-size: 13px;')
    view.highlighter = LogColors(view.document())
    layout.addWidget(view)
    status = label("", "muted", True)
    layout.addWidget(status)
    verbose = QCheckBox("Подробно до закрытия программы")
    verbose.setChecked(diag.is_detailed())
    verbose.setToolTip("Записывать этапы обработки отдельных папок и страниц")
    lines = []

    def show():
        term = search.text().casefold().strip()
        found = [line for line in lines if (not issues.isChecked()
                 or "[ERROR]" in line or "[WARNING]" in line) and term in line.casefold()]
        view.setPlainText("\n".join(found[-1000:]))
        view.verticalScrollBar().setValue(view.verticalScrollBar().maximum())
        status.setText(f"Последние записи • {min(1000, len(found))} из {len(found)}    /    "
                       "Хранятся на этом компьютере. Автоматической отправки нет.")
        if not diag.available():
            status.setText("Запись журнала недоступна. Проверьте права на папку и свободное место.")

    def refresh():
        lines.clear()
        try:
            path = directory / files.currentData()
            with path.open("rb") as stream:
                lines.extend(stream.read(diag.MAX_BYTES + 65536).decode("utf-8", "replace").splitlines())
        except OSError:
            view.clear()
            status.setText("Не удалось прочитать файл журнала.")
            return
        show()

    def copy():
        if view.toPlainText():
            QApplication.clipboard().setText(view.toPlainText())
            status.setText("Показанные записи скопированы в буфер обмена.")

    def toggle(enabled):
        diag.detailed(enabled)
        refresh()

    verbose.toggled.connect(toggle)
    files.currentIndexChanged.connect(refresh)
    issues.toggled.connect(show)
    search.textChanged.connect(show)
    layout.addLayout(row(verbose, None, button("Обновить", refresh, "reset"),
                         button("Копировать", copy), button("Папка", lambda: open_dir(directory), "folder"),
                         button("Закрыть", d.accept)))
    refresh()
    d.exec()


def preview_text(s):
    lines = [s.title, s.coverage, *s.errors, *s.notes, ""]
    for slot in s.slots:
        it = slot.sample
        source = "дата цифрового выпуска" if it.release_source else "XML и имя" if it.xml.get("Number") and it.parsed.number else (
            "XML" if it.xml.get("Number") else "имя папки")
        lines.extend([f"{slot.label}   ·   {slot.status}   ·   {slot.basis or source}",
                      *[f"   {o.lang or '—'}   {o.path}" for o in slot.options]])
    lines.extend(["", "Будущие файлы в порядке чтения", ""])
    lines.extend(f"{out}   ←   {it.path}\\{p.name}" for it, p, out in page_names(s))
    return "\n".join(lines)


def differences(plan, old):
    previous = {entry[0]: entry for entry in old["signature"]}
    selected = {entry[0]: entry for entry in plan["signature"]}
    lines = []
    for i, (entry, src) in enumerate(zip(plan["signature"], plan["inputs"]), 1):
        if entry[0] not in previous:
            lines.append(f"+  Позиция {i}    {Path(src['path']).name}")
        elif previous[entry[0]] != entry:
            lines.append(f"↻  Изменено на позиции {i}    {Path(src['path']).name}")
    for entry, src in zip(old["signature"], old["inputs"]):
        if entry[0] not in selected:
            lines.append(f"−  Выйдет из сборника    {Path(src['path']).name}")
    if [k for k in previous if k in selected] != [k for k in selected if k in previous]:
        lines.append("Изменился порядок чтения")
    return lines


def _existing_ancestor(path):
    cur = Path(path)
    while not cur.exists() and cur != cur.parent:
        cur = cur.parent
    return cur


def confirm(parent, plan, old):
    folder = Path(plan["dest"])
    title = ("Вернуть предыдущую версию?" if plan.get("restore") else
             "Обновить сборник?" if old else "Собрать неполную серию?" if plan["partial"] else "Собрать серию?")
    d, layout = dialog(parent, title, 620)
    layout.addWidget(label(str(folder), "section", True))
    count = sum(len(src["pages"]) for src in plan["inputs"])
    archive = plan["archive"].upper() or "нет"
    layout.addWidget(label(f"{plan['coverage']}   ·   {count} стр.   ·   Архив • {archive}", "muted", True))
    space_probe = folder.parent if folder.parent.exists() else _existing_ancestor(plan.get("target_root") or folder.parent)
    layout.addWidget(label(f"Нужно около {human_size(required_space(plan))}   /   "
                           f"Свободно {human_size(shutil.disk_usage(space_probe).free)}", "muted"))
    if old:
        prev = old["archive"].upper() or "нет"
        layout.addWidget(label(f"Прошлая версия • {old['coverage']}   /   Архив • {prev}\n"
                               "Предыдущая папка и её архив останутся в резерве.", "warning", True))
    text = QPlainTextEdit()
    text.setReadOnly(True)
    changes = differences(plan, old) if old else []
    text.setPlainText("\n".join([*changes, *plan["notes"], "", *[s["path"] for s in plan["inputs"]]]).strip())
    layout.addWidget(text)
    layout.addWidget(label("Исходники останутся без изменений. Перед записью программа проверит страницы.", "muted", True))
    layout.addLayout(row(None, button("Отмена", d.reject), button("Подтвердить", d.accept, "check", "primary")))
    return d.exec()


def story(parent, current):
    """Choose one edition per position, independently of automatic grouping."""
    d, layout = dialog(parent, "Собрать историю из разных папок", 850)
    d.resize(950, 660)
    previous = parent.decisions.get(("story", current.sid))
    sid = current.sid if previous else diag.new_id()
    title = QLineEdit(current.title if previous else "")
    title.setPlaceholderText("Название общего сборника")
    author = QLineEdit(current.author)
    author.setPlaceholderText("Автор")
    layout.addLayout(row(title, author))
    layout.addWidget(label("Отметьте по одной версии каждой части. Перетащите папки в порядке чтения "
                           "или используйте стрелки. В план войдут только отмеченные строки сверху вниз.", "muted", True))
    search = QLineEdit()
    search.setPlaceholderText("Поиск по папке и автору")
    same = QCheckBox("Только этот автор")
    same.setChecked(bool(current.author))
    listing = QListWidget()
    listing.setDragDropMode(QAbstractItemView.InternalMove)
    listing.setHorizontalScrollBarPolicy(Qt.ScrollBarAsNeeded)
    order = {uid: i for i, (uid, _) in enumerate(previous["entries"])} if previous else {}
    items = {it.uid: it for s in parent.series if not s.hidden
             and (s.sid == sid or ("story", s.sid) not in parent.decisions)
             for slot in s.slots for it in slot.options}
    for uid in sorted(items, key=lambda u: (order.get(u, len(order)), items[u].path.casefold())):
        it = items[uid]
        folder = Path(it.path)
        name = folder.name if str(folder.parent) == it.root else f"{folder.parent.name} / {folder.name}"
        listing.addItem(f"{len(it.pages)} стр.    {name}")
        cell = listing.item(listing.count()-1)
        cell.setToolTip(it.path)
        cell.setData(Qt.UserRole, uid)
        cell.setCheckState(Qt.Checked if uid in order else Qt.Unchecked)
        if it.offline or it.conflicts:
            cell.setFlags(cell.flags() & ~Qt.ItemIsEnabled)
    summary = label("", "muted")
    save = button("Сохранить порядок", None, "check", "primary")

    def selected():
        return [items[c.data(Qt.UserRole)] for c in (listing.item(i) for i in range(listing.count()))
                if c.checkState() == Qt.Checked]

    def update():
        chosen = selected()
        summary.setText(f"Выбрано • {len(chosen)}    /    Страниц • {sum(len(it.pages) for it in chosen)}")
        save.setEnabled(bool(key(title.text())) and len(chosen) >= 2)

    def filter_rows():
        for i in range(listing.count()):
            cell = listing.item(i)
            it = items[cell.data(Qt.UserRole)]
            match = key(search.text()) in key(it.path + " " + it.author)
            if same.isChecked() and key(it.author) != key(current.author):
                match = False
            cell.setHidden(not match and cell.checkState() != Qt.Checked)

    def shift(delta):
        i = listing.currentRow()
        j = i + delta
        while 0 <= j < listing.count() and listing.item(j).isHidden():
            j += delta
        if i >= 0 and 0 <= j < listing.count():
            listing.insertItem(j, listing.takeItem(i))
            listing.setCurrentRow(j)
            filter_rows()

    def submit():
        chosen = selected()
        if any(it.conflicts or it.offline for it in chosen):
            message(d, "Проверьте состав", "Есть недоступные или спорные папки.")
            return
        if len({it.digest for it in chosen}) != len(chosen):
            message(d, "Две папки содержат одинаковые страницы", "Снимите отметку с повторной копии.")
            return
        value = dict(title=title.text().strip(), author=author.text().strip(),
                     entries=[[it.uid, it.digest] for it in chosen])
        parent.store.decide("story", sid, value, value["title"])
        parent.store.decide("order", sid, None)
        d.accept()

    layout.addLayout(row(search, same, button("", lambda: shift(-1), "up"),
                         button("", lambda: shift(1), "down")))
    layout.addWidget(listing, 1)
    layout.addLayout(row(summary, None, button("Отмена", d.reject), save))
    search.textChanged.connect(filter_rows)
    same.toggled.connect(filter_rows)
    listing.itemChanged.connect(update)
    title.textChanged.connect(update)
    save.clicked.connect(submit)
    filter_rows()
    update()
    if d.exec():
        return selected()[0].uid


def decisions(parent):
    d, layout = dialog(parent, "Сохранённые решения")
    d.resize(780, 450)
    listing = QListWidget()
    layout.addWidget(listing)
    tags = dict(edit="Правка", choice="Издание / исключение", order="Порядок", hide="Скрытие",
                split="Не объединять", total="Вышло глав", alias="Псевдоним", story="Ручной сборник")
    for r in parent.store.db.execute("SELECT * FROM decisions ORDER BY updated DESC"):
        listing.addItem(f"{r['updated'][:10]}   ·   {tags.get(r['kind'])}   ·   {r['label']}")
        listing.item(listing.count()-1).setData(Qt.UserRole, (r["kind"], r["subject"]))
    def undo():
        item = listing.currentItem()
        if item:
            parent.store.decide(*item.data(Qt.UserRole), None)
            listing.takeItem(listing.currentRow())
    layout.addLayout(row(button("Отменить выбранное", undo, "reset"), None, button("Закрыть", d.accept)))
    d.exec()
