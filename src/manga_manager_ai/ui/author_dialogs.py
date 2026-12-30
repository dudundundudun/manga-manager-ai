"""Dialogs for merging, renaming, unmerging, and deduplicating authors right in the Library."""
from difflib import SequenceMatcher

from PySide6.QtCore import Qt
from PySide6.QtWidgets import (QAbstractItemView, QButtonGroup, QCheckBox, QComboBox, QDialog,
                               QHBoxLayout, QLineEdit, QListWidget, QListWidgetItem, QRadioButton,
                               QScrollArea, QVBoxLayout, QWidget)

from . import dialogs
from .style import MUTED, button, icon, label, panel, row
from ..core.parser import key, natural


class MergeAuthorsDialog(QDialog):
    """Confirm merging 2+ authors and pick which name to keep."""

    def __init__(self, parent, entries, *, default_target_name=""):
        """entries: list of (author_key, display_name, count)."""
        super().__init__(parent)
        self.entries = list(entries)
        self.chosen_name = ""

        self.setWindowTitle("Объединить авторов")
        self.setMinimumWidth(480)

        lay = QVBoxLayout(self)
        lay.setContentsMargins(20, 18, 20, 18)
        lay.setSpacing(12)

        total_works = sum(c for _, _, c in self.entries)
        lay.addWidget(label(f"Объединить авторов ({len(self.entries)})", "headline"))
        lay.addWidget(label(
            f"Все работы этих записей (всего: {total_works}) окажутся в одном разделе. "
            "Выберите, какое имя оставить главным:",
            "muted", True,
        ))

        card, cl = panel("card", 8, 12)
        self.group = QButtonGroup(self)
        self.radios = []
        default_k = key(default_target_name) if default_target_name else ""
        chosen_idx = 0
        for idx, (_ak, name, cnt) in enumerate(self.entries):
            rb = QRadioButton(f"{name}   ({cnt})")
            self.group.addButton(rb, idx)
            self.radios.append((rb, name))
            cl.addWidget(rb)
            if default_k and key(name) == default_k:
                chosen_idx = idx

        self.custom_rb = QRadioButton("Другое имя:")
        self.group.addButton(self.custom_rb, len(self.entries))
        self.custom_edit = QLineEdit()
        self.custom_edit.setPlaceholderText("Введите своё название автора или кружка…")
        self.custom_edit.textEdited.connect(lambda _: self.custom_rb.setChecked(True))
        cl.addLayout(row(self.custom_rb, self.custom_edit))

        if self.radios:
            self.radios[chosen_idx][0].setChecked(True)
        lay.addWidget(card)

        lay.addWidget(label(
            "Папки на диске не переименовываются и не удаляются. "
            "Объединение в любой момент можно отменить через правую кнопку на авторе.",
            "tiny", True,
        ))

        self.custom_edit.returnPressed.connect(self._accept)
        lay.addLayout(row(
            None,
            button("Отмена", self.reject),
            button("Объединить", self._accept, "merge", "primary"),
        ))

    def _accept(self):
        if self.custom_rb.isChecked():
            val = self.custom_edit.text().strip()
        else:
            idx = self.group.checkedId()
            val = self.radios[idx][1] if 0 <= idx < len(self.radios) else ""
        if not val:
            dialogs.message(self, "Укажите имя", "Выберите или введите итоговое имя автора.")
            return
        self.chosen_name = val
        self.accept()


class PickMergeTargetDialog(QDialog):
    """Right-click 'Объединить с другим автором…': searchable list of existing authors."""

    def __init__(self, parent, source_key: str, source_name: str, source_count: int, all_authors):
        """all_authors: list of (author_key, display_name, count) excluding source_key."""
        super().__init__(parent)
        self.source_key = source_key
        self.source_name = source_name
        self.source_count = source_count
        self.target_key = ""
        self.chosen_name = ""

        # Sort most similar names first so likely duplicates sit right at the top
        src_k = key(source_name)

        def sim_rank(entry):
            _ak, name, cnt = entry
            nk = key(name)
            prefix_hit = nk.startswith(src_k[:4]) or src_k.startswith(nk[:4]) if len(src_k) >= 3 and len(nk) >= 3 else False
            ratio = SequenceMatcher(None, src_k, nk).ratio() if src_k and nk else 0.0
            return (0 if ratio >= 0.55 or prefix_hit else 1, -ratio, -cnt, natural(name))

        self.candidates = sorted(
            [e for e in all_authors if e[0] != source_key],
            key=sim_rank,
        )

        self.setWindowTitle("Объединить с другим автором")
        self.resize(520, 560)
        self.setMinimumSize(440, 440)

        lay = QVBoxLayout(self)
        lay.setContentsMargins(20, 18, 20, 18)
        lay.setSpacing(10)

        lay.addWidget(label("Объединить с другим автором", "headline"))
        lay.addWidget(label(
            f"Выберите, с кем объединить «{source_name}» ({source_count}). Похожие имена показаны сверху:",
            "muted", True,
        ))

        self.search = QLineEdit()
        self.search.setPlaceholderText("Быстрый поиск по авторам…")
        self.search.setClearButtonEnabled(True)
        self.search.addAction(icon("search", MUTED), QLineEdit.LeadingPosition)
        self.search.textChanged.connect(self._rebuild_list)
        lay.addWidget(self.search)

        self.list_w = QListWidget()
        self.list_w.setSelectionMode(QAbstractItemView.SingleSelection)
        self.list_w.currentItemChanged.connect(self._on_target_changed)
        self.list_w.itemDoubleClicked.connect(lambda _: self._accept())
        lay.addWidget(self.list_w, 1)

        lay.addWidget(label("Какое имя оставить после объединения:", "tiny"))
        self.name_combo = QComboBox()
        self.name_combo.setEditable(True)
        lay.addWidget(self.name_combo)

        lay.addWidget(label(
            "Подсказка: в основном окне можно также перетащить одного автора на другого мышкой "
            "или выделить нескольких через Ctrl+клик.",
            "tiny", True,
        ))

        self.btn_merge = button("Объединить", self._accept, "merge", "primary")
        self.btn_merge.setEnabled(False)
        lay.addLayout(row(None, button("Отмена", self.reject), self.btn_merge))

        self._rebuild_list()

    def _rebuild_list(self):
        q = key(self.search.text())
        self.list_w.clear()
        for ak, name, cnt in self.candidates:
            if q and q not in key(name) and q not in ak:
                continue
            item = QListWidgetItem(f"{name}   ({cnt})")
            item.setData(Qt.UserRole, (ak, name, cnt))
            self.list_w.addItem(item)
        if self.list_w.count():
            self.list_w.setCurrentRow(0)
        else:
            self._on_target_changed(None, None)

    def _on_target_changed(self, current, _prev):
        self.name_combo.clear()
        if current is None:
            self.btn_merge.setEnabled(False)
            return
        _ak, target_name, _cnt = current.data(Qt.UserRole)
        self.name_combo.addItem(target_name)
        if key(self.source_name) != key(target_name):
            self.name_combo.addItem(self.source_name)
        self.name_combo.setCurrentIndex(0)
        self.btn_merge.setEnabled(True)

    def _accept(self):
        current = self.list_w.currentItem()
        if current is None:
            return
        ak, _name, _cnt = current.data(Qt.UserRole)
        final_name = self.name_combo.currentText().strip()
        if not final_name:
            dialogs.message(self, "Укажите имя", "Итоговое имя автора не может быть пустым.")
            return
        self.target_key = ak
        self.chosen_name = final_name
        self.accept()


class DuplicateAuthorsDialog(QDialog):
    """Batch assistant showing likely duplicate author pairs with 1-click merge."""

    def __init__(self, parent, pairs):
        super().__init__(parent)
        self.pairs = list(pairs)
        self.rows = []  # (checkbox, pair, combo)
        self.selected_merges = []  # list of (key_a, key_b, chosen_name)

        self.setWindowTitle("Похожие авторы и дубликаты")
        self.resize(740, 580)
        self.setMinimumSize(600, 440)

        lay = QVBoxLayout(self)
        lay.setContentsMargins(20, 18, 20, 18)
        lay.setSpacing(12)

        lay.addWidget(label(f"Найдено похожих пар авторов: {len(self.pairs)}", "headline"))
        lay.addWidget(label(
            "Отметьте галочками пары, которые на самом деле являются одним автором, "
            "и выберите нужное имя справа. Объединение безопасно и всегда обратимо.",
            "muted", True,
        ))

        lay.addLayout(row(
            button("Выбрать уверенные", self._select_high, role="flat"),
            button("Выбрать все", self._select_all, role="flat"),
            button("Снять все", self._select_none, role="flat"),
            None,
        ))

        scroll = QScrollArea()
        scroll.setWidgetResizable(True)
        scroll.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        content, cl = panel(spacing=8)
        scroll.setWidget(content)
        lay.addWidget(scroll, 1)

        for p in self.pairs:
            card, card_l = panel("card", 10, 10, horizontal=True)
            chk = QCheckBox()
            chk.setChecked(p.confidence == "high")
            chk.toggled.connect(self._update_btn)

            info_col = QVBoxLayout()
            info_col.setSpacing(3)
            info_col.addWidget(label(f"{p.name_a} ({p.count_a})   ↔   {p.name_b} ({p.count_b})", "section", True))
            tag_txt = f"Уверенно · {p.reason}" if p.confidence == "high" else f"Проверьте · {p.reason}"
            info_col.addWidget(label(tag_txt, "good" if p.confidence == "high" else "tiny", True))

            combo = QComboBox()
            combo.setEditable(True)
            combo.setMinimumWidth(220)
            ordered_names = [p.suggested_name]
            for nm in (p.name_a, p.name_b):
                if nm not in ordered_names:
                    ordered_names.append(nm)
            for nm in ordered_names:
                combo.addItem(nm)
            combo.setCurrentIndex(0)

            card_l.addWidget(chk, 0, Qt.AlignTop)
            card_l.addLayout(info_col, 1)
            card_l.addWidget(combo, 0, Qt.AlignVCenter)
            cl.addWidget(card)
            self.rows.append((chk, p, combo))
        cl.addStretch()

        self.btn_apply = button("Объединить выбранные", self._accept, "merge", "primary")
        lay.addLayout(row(None, button("Закрыть", self.reject), self.btn_apply))
        self._update_btn()

    def _select_high(self):
        for chk, p, _ in self.rows:
            chk.setChecked(p.confidence == "high")

    def _select_all(self):
        for chk, _, _ in self.rows:
            chk.setChecked(True)

    def _select_none(self):
        for chk, _, _ in self.rows:
            chk.setChecked(False)

    def _update_btn(self):
        n = sum(1 for chk, _, _ in self.rows if chk.isChecked())
        self.btn_apply.setEnabled(n > 0)
        self.btn_apply.setText(f"Объединить выбранные ({n})" if n else "Объединить выбранные")

    def _accept(self):
        merges = []
        for chk, p, combo in self.rows:
            if not chk.isChecked():
                continue
            target = combo.currentText().strip()
            if target:
                merges.append((p.key_a, p.key_b, target))
        if not merges:
            return
        self.selected_merges = merges
        self.accept()


class UnmergeAuthorDialog(QDialog):
    """View merged aliases pointing to an author and undo selected merges."""

    def __init__(self, parent, display_name: str, aliases: list[dict]):
        super().__init__(parent)
        self.aliases = list(aliases)
        self.selected_subjects = []
        self.checks = []

        self.setWindowTitle("Объединённые имена автора")
        self.setMinimumWidth(460)

        lay = QVBoxLayout(self)
        lay.setContentsMargins(20, 18, 20, 18)
        lay.setSpacing(12)

        lay.addWidget(label(f"Объединённые имена: {display_name}", "headline", True))
        lay.addWidget(label(
            "Отметьте имена, которые нужно снова отделить от этого автора:",
            "muted", True,
        ))

        card, cl = panel("card", 8, 12)
        for al in self.aliases:
            chk = QCheckBox(al["label"])
            chk.setChecked(True)
            chk.toggled.connect(self._update_btn)
            cl.addWidget(chk)
            self.checks.append((chk, al["subject"]))
        lay.addWidget(card)

        self.btn_unmerge = button("Разъединить выбранные", self._accept, "unlink", "primary")
        lay.addLayout(row(None, button("Отмена", self.reject), self.btn_unmerge))
        self._update_btn()

    def _update_btn(self):
        n = sum(1 for chk, _ in self.checks if chk.isChecked())
        self.btn_unmerge.setEnabled(n > 0)
        self.btn_unmerge.setText(f"Разъединить выбранные ({n})" if n else "Разъединить выбранные")

    def _accept(self):
        self.selected_subjects = [subj for chk, subj in self.checks if chk.isChecked()]
        if self.selected_subjects:
            self.accept()


class LibraryAuthorSuggestionsDialog(QDialog):
    """Review and 1-click apply authors suggested by matching existing titles in the library."""

    def __init__(self, parent, suggestions):
        super().__init__(parent)
        self.suggestions = list(suggestions)
        self.rows = []
        self.accepted_pairs = []

        self.setWindowTitle("Совпадения по названиям в библиотеке")
        self.resize(740, 540)
        self.setMinimumSize(580, 400)

        lay = QVBoxLayout(self)
        lay.setContentsMargins(20, 18, 20, 18)
        lay.setSpacing(12)

        lay.addWidget(label(f"Найдены совпадения в библиотеке: {len(self.suggestions)}", "headline"))
        lay.addWidget(label(
            "У этих папок без автора нашлись работы с таким же или очень похожим названием, "
            "которые уже прикреплены к автору. Отметьте нужные, чтобы сразу добавить их к автору:",
            "muted", True,
        ))

        scroll = QScrollArea()
        scroll.setWidgetResizable(True)
        scroll.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        content, cl = panel(spacing=8)
        scroll.setWidget(content)
        lay.addWidget(scroll, 1)

        for s in self.suggestions:
            card, card_l = panel("card", 10, 10, horizontal=True)
            chk = QCheckBox()
            chk.setChecked(True)
            chk.toggled.connect(self._update_btn)

            info_col = QVBoxLayout()
            info_col.setSpacing(3)
            info_col.addWidget(label(f"«{s.item.title}»   →   {s.author_name}", "section", True))
            badge_style = "good" if s.confidence == "exact" else "tiny"
            info_col.addWidget(label(s.reason, badge_style, True))

            card_l.addWidget(chk, 0, Qt.AlignTop)
            card_l.addLayout(info_col, 1)
            cl.addWidget(card)
            self.rows.append((chk, s))
        cl.addStretch()

        self.btn_apply = button("Прикрепить выбранные", self._accept, "check", "primary")
        lay.addLayout(row(None, button("Закрыть", self.reject), self.btn_apply))
        self._update_btn()

    def _update_btn(self):
        n = sum(1 for chk, _ in self.rows if chk.isChecked())
        self.btn_apply.setEnabled(n > 0)
        self.btn_apply.setText(f"Прикрепить выбранные ({n})" if n else "Прикрепить выбранные")

    def _accept(self):
        pairs = [(s.item, s.author_name) for chk, s in self.rows if chk.isChecked()]
        if pairs:
            self.accepted_pairs = pairs
            self.accept()

