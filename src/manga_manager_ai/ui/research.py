"""Local catalog entry and per-position review."""
from pathlib import Path

from PySide6.QtCore import Qt
from PySide6.QtWidgets import (QAbstractItemView, QComboBox, QFileDialog, QHeaderView, QLineEdit,
                               QListWidget, QPlainTextEdit, QSizePolicy, QTableWidget, QTableWidgetItem)
from PySide6.QtGui import QColor

from .dialogs import dialog, message
from .style import button, label, row, GOLD, MINT
from ..core.models import DEFAULT, PROFILES, LocalModel, ModelError, discover_paths, weight_files
from ..core.catalog import BUILTIN, Catalog
from ..core.research import describe
from ..core.wiki import Lookup


def lookup(parent, authors):
    d, layout = dialog(parent, "Оглавление из Wikipedia", 605)
    d.resize(660, 360)
    layout.addWidget(label("Английское название серии", "section"))
    query = QLineEdit()
    query.setPlaceholderText("Например, Death Note")
    query.setMaxLength(120)
    layout.addWidget(query)
    language = QComboBox()
    language.addItems(["Названия глав на английском", "Ромадзи, если есть в статье"])
    layout.addWidget(language)
    url = label("", "muted", True)
    url.setTextInteractionFlags(Qt.TextSelectableByMouse)
    layout.addWidget(url)
    layout.addWidget(label("Один запрос на en.wikipedia.org. Сайт получит введённое название и обычные данные "
                           "соединения. Автор, список папок и файлы останутся на ПК. Поддерживаются нумерованные "
                           "главы в таблицах томов. Проверьте результат перед применением.", "tiny", True))
    start = button("Загрузить оглавление", d.accept, "search", "primary")
    layout.addLayout(row(None, button("Отмена", d.reject), start))

    def update():
        try:
            url.setText(Lookup(query.text()).url)
            start.setEnabled(True)
        except ValueError as exc:
            url.setText(str(exc))
            start.setEnabled(False)

    query.textChanged.connect(update)
    update()
    if d.exec() and start.isEnabled():
        return Lookup(query.text().strip(), authors, bool(language.currentIndex()))


def choose(parent, current, downloaded=None):
    d, layout = dialog(parent, "Исследовать серию", 680)
    d.resize(805, 710)
    saved = parent.store.get("catalogs", [])
    catalogs = [Catalog(**fields) for fields in saved] + list(BUILTIN)
    if downloaded:
        catalogs.insert(0, downloaded)
    selector = QComboBox()
    for c in catalogs:
        selector.addItem(f"{c.title}   ·   {len(c.titles)} поз.   ·   {c.checked}")
    selector.addItem("Вставить своё оглавление…")
    def online():
        query = lookup(d, authors.text())
        if query:
            result.append(query)
            d.accept()

    layout.addLayout(row(selector, button("Из Wikipedia…", online, "book")))
    title = QLineEdit()
    title.setPlaceholderText("Общее название сборника")
    unit = QComboBox()
    unit.addItems(["Том", "Глава", "Выпуск"])
    layout.addLayout(row(title, unit))
    authors = QLineEdit()
    authors.setPlaceholderText("Автор и псевдонимы через |   ·   Пусто — все авторы")
    layout.addWidget(authors)
    source = QLineEdit()
    source.setPlaceholderText("Ссылка или название источника для сверки")
    layout.addWidget(source)
    layout.addWidget(label("Нумерация из источника", "section"))
    text = QPlainTextEdit()
    text.setPlaceholderText("Вставьте названия, по одному на строку.\n1. Первая встреча\n2. Поездка к морю")
    text.setMinimumHeight(98)
    layout.addWidget(text, 1)
    layout.addWidget(label("Проверим папки автора и его псевдонимов, а также папки без автора. "
                           "Ссылки в полях не открываются. Интернет нужен только для кнопки «Из Wikipedia».", "muted", True))
    settings = parent.store.get("local_models", {})
    paths = discover_paths()
    legacy = parent.store.get("qwen_file")
    if legacy:
        paths["ollama7"] = legacy
        paths.setdefault("qwen7", legacy)
    paths.update(settings.get("paths", {}))
    picker = QComboBox()
    picker.setObjectName("modelPicker")
    picker.setAccessibleName("Локальная модель")
    for key, profile in PROFILES.items():
        picker.addItem(f"{profile.name}   ·   {profile.engine}   ·   {profile.purpose}", key)
    picker.setCurrentIndex(max(0, picker.findData(settings.get("selected", DEFAULT))))
    layout.addLayout(row(label("Локальная модель", "section"), picker))
    path = QLineEdit()
    path.setPlaceholderText("Выберите файл модели GGUF")
    path.setAccessibleName("Файл локальной модели")
    start = button("", lambda: begin(True), "search", "primary")
    part_info = label("", "tiny", True)

    def switch():
        key = picker.currentData()
        path.setText(paths.get(key, ""))
        path.setCursorPosition(0)
        remember()
        start.setText("Начать с " + PROFILES[key].size.upper())

    def remember():
        value = path.text().strip()
        paths[picker.currentData()] = value
        path.setToolTip(path.text())
        try:
            count = len(weight_files(Path(value))) if value else 0
        except ModelError:
            count = 0
        part_info.setText(f"Частей GGUF • {count}. Сервер откроет их вместе из одной папки."
                          if count > 1 else "Выберите первую часть GGUF. Остальные должны лежать рядом.")
        part_info.setVisible(count > 1 or (not value and picker.currentData() == "qwen35"))

    path.textChanged.connect(remember)
    picker.currentIndexChanged.connect(switch)
    switch()

    def browse():
        value = QFileDialog.getOpenFileName(d, "Локальная модель", path.text(), "GGUF (*.gguf)")[0]
        if value:
            try:
                path.setText(str(weight_files(Path(value))[0]))
            except ModelError as exc:
                message(d, "Проверьте комплект GGUF", str(exc))

    layout.addLayout(row(path, button("Файл модели", browse, "folder")))
    layout.addWidget(part_info)
    layout.addWidget(label("Модель получает только очищенные названия. Кеш ответов хранится отдельно для каждой "
                           "модели и движка. Без ИИ доступны точные совпадения и ручной выбор.", "tiny", True))
    result = []

    def load(index):
        cat = catalogs[index] if index < len(catalogs) else None
        title.setText(cat.title if cat else current.title)
        unit.setCurrentText(cat.unit if cat else "Том")
        authors.setText(" | ".join(cat.authors) if cat else current.author)
        source.setText(cat.source if cat else "")
        text.setPlainText(cat.numbered() if cat else "")

    def begin(use_ai):
        try:
            cat = Catalog.read(title.text(), authors.text(), source.text(), text.toPlainText(), unit.currentText())
        except ValueError as exc:
            message(d, "Проверьте оглавление", str(exc))
            return
        model = LocalModel(picker.currentData(), path.text().strip()) if use_ai else None
        if use_ai and not model.path:
            message(d, "Укажите файл модели", "Выберите GGUF или запустите поиск без ИИ.")
            return
        original = next((c for c in catalogs if c.title == cat.title and c.unit == cat.unit
                         and tuple(c.authors) == cat.authors and tuple(c.titles) == cat.titles
                         and c.source == cat.source), None)
        if original and original is not downloaded:
            cat = original
        else:
            saved[:] = [c for c in saved if c["title"] != cat.title or c["source"] != cat.source]
            parent.store.set("catalogs", [vars(cat), *saved])
        if use_ai:
            parent.store.set("local_models", {"selected": model.key, "paths": paths})
        result.append((cat, model))
        d.accept()

    selector.currentIndexChanged.connect(load)
    index = next((i for i, c in enumerate(catalogs) if current.title == c.title),
                 next((i for i, c in enumerate(catalogs) if c.recognizes(current.author)), len(catalogs)))
    if downloaded:
        index = 0
    selector.setCurrentIndex(index)
    load(index)
    layout.addLayout(row(button("Отмена", d.reject), None, button("Без ИИ", lambda: begin(False)), start))
    if d.exec() and result:
        return result[0]


def edition_text(c):
    return f"{c.item.lang or '—'}  ·  {len(c.item.pages)} стр.  ·  {Path(c.item.path).name}"


def pick_manual(parent, items):
    d, layout = dialog(parent, "Выбрать папку для позиции", 700)
    d.resize(850, 520)
    find = QLineEdit()
    find.setPlaceholderText("Поиск по папке или автору")
    layout.addWidget(find)
    listing = QListWidget()
    layout.addWidget(listing)
    for it in items:
        listing.addItem(edition_text(describe(it)))
        listing.item(listing.count()-1).setToolTip(it.path)

    def narrow():
        for i, it in enumerate(items):
            listing.item(i).setHidden(find.text().casefold() not in (it.path + " " + it.author).casefold())
        listing.setCurrentRow(-1)

    find.textChanged.connect(narrow)
    listing.itemDoubleClicked.connect(d.accept)
    layout.addLayout(row(None, button("Отмена", d.reject), button("Выбрать", d.accept, "check", "primary")))
    if d.exec() and listing.currentRow() >= 0 and not listing.currentItem().isHidden():
        selected = describe(items[listing.currentRow()])
        selected.reason = "Ручной выбор"
        return selected


def review(parent, report, items, previous=None):
    cat = report.catalog
    d, layout = dialog(parent, "Проверить порядок", 820)
    d.resize(1030, min(740, 440 + 42 * len(report.rows)))
    title = label(cat.title, "section")
    title.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Preferred)
    title.setToolTip(cat.title)
    layout.addLayout(row(title, label(f"Найдено {report.found} из {len(report.rows)}", "good"),
                         label(f"Проверено папок • {report.considered}", "tag")))
    ref = label(f"{cat.checked}   ·   {cat.source}", "muted")
    ref.setTextInteractionFlags(Qt.TextSelectableByMouse)
    ref.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Preferred)
    ref.setToolTip(ref.text())
    layout.addWidget(ref)
    if report.failure:
        layout.addWidget(label(report.failure + " Доступны уже найденные совпадения и ручной выбор.", "warning", True))
    mode = f"{report.model_name} · {report.engine}" if report.model_name else "Без ИИ"
    layout.addWidget(label(f"{mode}    Запросов • {report.requests}    Из кеша • {report.cached}    "
                           f"Без решения • {report.unanswered}    Отклонено при повторной проверке • {report.rejected}",
                           "tiny", True))
    table = QTableWidget(len(report.rows), 4)
    table.setHorizontalHeaderLabels([cat.unit, "По оглавлению", "Папка и издание", "Основание выбора"])
    table.setSelectionMode(QAbstractItemView.SingleSelection)
    table.setSelectionBehavior(QAbstractItemView.SelectRows)
    table.setEditTriggers(QAbstractItemView.NoEditTriggers)
    table.setAlternatingRowColors(True)
    table.setShowGrid(False)
    table.verticalHeader().hide()
    table.verticalHeader().setDefaultSectionSize(42)
    table.setColumnWidth(0, 75)
    table.setColumnWidth(1, 233)
    table.setColumnWidth(3, 177)
    table.horizontalHeader().setSectionResizeMode(2, QHeaderView.Stretch)
    layout.addWidget(table, 1)
    choices = []
    detail = label("", "muted", True)
    detail.setMinimumHeight(52)
    detail.setMaximumHeight(90)
    detail.setTextInteractionFlags(Qt.TextSelectableByMouse)
    layout.addWidget(detail)
    summary = label("", "section")
    apply = button("Применить порядок", d.accept, "check", "primary")

    def selected():
        return [options[combo.currentIndex()-1] if combo.currentIndex() else None
                for options, combo in zip(report.rows, choices)]

    def update():
        picked = selected()
        page_count, count, digests = 0, 0, set()
        for i, c in enumerate(picked):
            if c:
                count += 1
                page_count += len(c.item.pages)
                digests.add(c.item.digest)
            info = table.item(i, 3)
            info.setText(c.reason if c else "Вне плана")
            info.setToolTip((c.reason + (" · Автор не указан" if not c.author else "")) if c else "Вне плана")
            info.setForeground(QColor(GOLD if not c or not c.author or len(report.rows[i]) > 1 else MINT))
            choices[i].setToolTip(c.item.path if c else "Выберите папку вручную или пропустите позицию.")
        valid = count == len(digests)
        summary.setText(f"В плане • {count} из {len(picked)}   /   {page_count} стр." if valid
                        else "Одни страницы выбраны дважды")
        apply.setEnabled(count >= 2 and valid)
        i = table.currentRow()
        if i >= 0:
            c = picked[i]
            value = f"{cat.unit} {i+1}   ·   {cat.titles[i]}\n" + (
                f"{c.author or 'Автор не указан'}   ·   {Path(c.item.path).name}" if c else "Папка не выбрана")
            detail.setText(value)
            detail.setToolTip(value)

    def change(i):
        table.setCurrentCell(i, 1)
        update()

    def manual():
        i = table.currentRow()
        if i < 0:
            return
        c = pick_manual(d, items)
        if c:
            options = report.rows[i]
            n = next((n for n, o in enumerate(options) if o.item.uid == c.item.uid), len(options))
            if n == len(options):
                options.append(c)
                choices[i].addItem(edition_text(c))
            choices[i].setCurrentIndex(n+1)
            update()

    saved = {}
    if previous and previous.get("evidence") and previous["title"] == cat.title:
        saved = dict(zip(previous["positions"], previous["entries"]))
        by_id = {(it.uid, it.digest): it for it in items}
        for n, pair in saved.items():
            it = by_id.get(tuple(pair))
            if it and n <= len(report.rows) and not any(c.item.uid == it.uid for c in report.rows[n-1]):
                old = describe(it)
                old.reason = "Ваш выбор"
                report.rows[n-1].append(old)
    for i, options in enumerate(report.rows):
        for col, value in enumerate([str(i+1), cat.titles[i], "", ""]):
            cell = QTableWidgetItem(value)
            cell.setToolTip(value)
            table.setItem(i, col, cell)
        combo = QComboBox()
        combo.setMinimumWidth(90)
        combo.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Fixed)
        combo.addItem("Пропустить" if options else "Нет совпадения")
        for n, candidate in enumerate(options, 1):
            prefix = f"{n}/{len(options)}  ·  " if len(options) > 1 else ""
            combo.addItem(prefix + edition_text(candidate))
            combo.setItemData(n, candidate.item.path, Qt.ToolTipRole)
        if i + 1 in saved:
            combo.setCurrentIndex(next((j for j, c in enumerate(options, 1)
                                      if [c.item.uid, c.item.digest] == saved[i+1]), 0))
        elif options:
            combo.setCurrentIndex(1)
        choices.append(combo)
        combo.currentIndexChanged.connect(lambda _, idx=i: change(idx))
        table.setCellWidget(i, 2, combo)

    table.currentCellChanged.connect(update)
    table.setCurrentCell(0, 1)
    update()
    layout.addWidget(label("Проверьте строки с несколькими изданиями и без автора. "
                           "Применение сохраняет план. Для копирования нажмите «Собрать» в главном окне.", "tiny", True))
    layout.addLayout(row(button("Другая папка…", manual, "folder"), summary, None,
                         button("Отмена", d.reject), apply))
    if d.exec() and apply.isEnabled():
        return report.story(selected())
