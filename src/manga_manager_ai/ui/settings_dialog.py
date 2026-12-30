"""Clean, plain-Russian Settings dialog (folders, sites, AI & external agents, maintenance)."""
from pathlib import Path

from PySide6.QtCore import QStandardPaths, Qt, QThread, Signal
from PySide6.QtWidgets import (QAbstractItemView, QApplication, QComboBox, QDialog, QFileDialog,
                               QFormLayout, QFrame, QHeaderView, QLineEdit, QListWidget,
                               QScrollArea, QSizePolicy, QTableWidget, QTableWidgetItem,
                               QTabWidget, QVBoxLayout, QWidget)

from . import dialogs
from .style import button, label, panel, row
from .. import diagnostics as diag
from ..core.agent_cli import detect_cli_agents, launch_agy_cli_installer, launch_desktop_app
from ..core.ai_cluster import (CLOUD_API_PRESETS, DEFAULT_ENDPOINTS, UNSLOTH_DEFAULT_URL,
                               detect_unsloth_local, discover_all_gguf, probe_cloud_api,
                               probe_local_server_detailed)
from ..core.builder import cleanup_backups, list_backups
from ..core.mcp_clients import (build_codex_toml_snippet, build_json_mcp_snippet,
                                connect_mcp_client, detect_mcp_clients)
from ..core.models import ModelError, weight_files
from ..core.online import DEFAULT_SITES, get_sites, parse_exhentai_cookies, test_exhentai_cookies
from ..core.planner import (CATALOG_AUTHOR_FOLDER, CATALOG_BRACKET_FLAT, CATALOG_TITLE_FLAT,
                            human_size)
from ..core.scanner import validate_dirs

LAYOUT_OPTIONS = [
    (CATALOG_AUTHOR_FOLDER, "Каталог \\ Автор \\ Название (по папкам авторов)"),
    (CATALOG_BRACKET_FLAT, "Каталог \\ [Автор] Название (в одной папке)"),
    (CATALOG_TITLE_FLAT, "Каталог \\ Название"),
]
ARCHIVE_OPTIONS = [
    ("", "Только папка с картинками"),
    (".cbz", "Папка + архив CBZ"),
    (".zip", "Папка + архив ZIP"),
]
DIGIT_OPTIONS = [
    (3, "001, 002, … (авторасширение до 4 цифр с 1000 стр.)"),
    (4, "0001, 0002, … (всегда 4 цифры)"),
]


def open_settings(parent, cfg, profile_dir):
    d = QDialog(parent)
    d.setWindowTitle("Настройки")
    d.resize(740, 650)
    d.setMinimumWidth(640)
    root_layout = QVBoxLayout(d)
    root_layout.setContentsMargins(20, 18, 20, 18)
    root_layout.setSpacing(14)
    root_layout.addWidget(label("Настройки", "headline"))

    tabs = QTabWidget()
    root_layout.addWidget(tabs, 1)

    # --- Tab 1: Папки и сохранение ---
    main_tab = QWidget()
    main_l = QVBoxLayout(main_tab)
    main_l.setContentsMargins(12, 14, 12, 12)
    main_l.setSpacing(12)

    main_l.addWidget(label("Откуда брать мангу (исходники не изменяются)", "section"))
    roots = QListWidget()
    roots.addItems(cfg.get("sources", []))
    roots.setSelectionMode(QAbstractItemView.ExtendedSelection)
    roots.setMaximumHeight(115)
    main_l.addWidget(roots)

    def _start_dir(for_target=False):
        if for_target:
            cur = target.text().strip()
            if cur and Path(cur).is_dir():
                return cur
            if roots.count():
                p = Path(roots.item(0).text()).parent
                if p.is_dir():
                    return str(p)
        elif roots.count():
            p = Path(roots.item(roots.count() - 1).text()).parent
            if p.is_dir():
                return str(p)
        docs = QStandardPaths.writableLocation(QStandardPaths.DocumentsLocation)
        return docs if docs and Path(docs).is_dir() else str(Path.home())

    def add_source():
        path = QFileDialog.getExistingDirectory(d, "Выберите папку с мангой", _start_dir(False))
        if path and not roots.findItems(path, dialogs.Qt.MatchExactly):
            roots.addItem(path)

    def remove_source():
        for item in roots.selectedItems():
            roots.takeItem(roots.row(item))

    main_l.addLayout(row(button("Добавить папку", add_source, "add"),
                         button("Убрать", remove_source), None))

    main_l.addWidget(label("Куда складывать готовый каталог", "section"))
    target = QLineEdit(cfg.get("target", ""))
    target.setPlaceholderText("Выберите отдельную папку для вашего общего каталога")

    def browse_target():
        path = QFileDialog.getExistingDirectory(d, "Папка общего каталога", _start_dir(True))
        if path:
            target.setText(path)
            refresh_backups()

    main_l.addLayout(row(target, button("Выбрать…", browse_target, "folder")))

    form = QFormLayout()
    form.setSpacing(10)
    layout_box = QComboBox()
    for code, title in LAYOUT_OPTIONS:
        layout_box.addItem(title, code)
    cur_layout = cfg.get("catalog_layout", CATALOG_AUTHOR_FOLDER)
    layout_box.setCurrentIndex(max(0, layout_box.findData(cur_layout)))
    form.addRow("Структура каталога", layout_box)

    digits_box = QComboBox()
    for val, title in DIGIT_OPTIONS:
        digits_box.addItem(title, val)
    digits_box.setCurrentIndex(max(0, digits_box.findData(cfg.get("page_digits", 3))))
    form.addRow("Нумерация картинок", digits_box)

    archive_box = QComboBox()
    for ext, title in ARCHIVE_OPTIONS:
        archive_box.addItem(title, ext)
    archive_box.setCurrentIndex(max(0, archive_box.findData(cfg.get("archive", ""))))
    form.addRow("Формат сборки", archive_box)
    main_l.addLayout(form)
    main_l.addStretch()
    tabs.addTab(main_tab, "Папки и каталог")

    # --- Tab 2: Сайты для поиска ---
    sites_tab = QWidget()
    sites_l = QVBoxLayout(sites_tab)
    sites_l.setContentsMargins(12, 14, 12, 12)
    sites_l.setSpacing(10)
    sites_l.addWidget(label(
        "Эти сайты открываются по кнопке «Найти в сети». Используйте {query} в адресе для подстановки названия.",
        "muted", True,
    ))
    sites_table = QTableWidget(0, 3)
    sites_table.setHorizontalHeaderLabels(["Название", "Назначение", "Адрес поиска"])
    sites_table.verticalHeader().hide()
    sites_table.setSelectionBehavior(QAbstractItemView.SelectRows)
    sites_table.setShowGrid(False)
    sites_table.setAlternatingRowColors(True)
    sites_table.horizontalHeader().setSectionResizeMode(2, QHeaderView.Stretch)
    sites_table.setColumnWidth(0, 145)
    sites_table.setColumnWidth(1, 130)

    def load_sites_table(entries):
        sites_table.setRowCount(len(entries))
        for r, s in enumerate(entries):
            sites_table.setItem(r, 0, QTableWidgetItem(s.get("name", "")))
            cat = "Автор / перевод" if s.get("category") == "author" else "Порядок серии"
            sites_table.setItem(r, 1, QTableWidgetItem(cat))
            url_item = QTableWidgetItem(s.get("url", ""))
            url_item.setToolTip(s.get("note", ""))
            sites_table.setItem(r, 2, url_item)

    load_sites_table(get_sites(cfg))
    sites_l.addWidget(sites_table, 1)

    def add_site_row():
        r = sites_table.rowCount()
        sites_table.insertRow(r)
        sites_table.setItem(r, 0, QTableWidgetItem("Новый сайт"))
        sites_table.setItem(r, 1, QTableWidgetItem("Порядок серии"))
        sites_table.setItem(r, 2, QTableWidgetItem("https://example.com/?q={query}"))
        sites_table.setCurrentCell(r, 0)

    def remove_site_row():
        r = sites_table.currentRow()
        if r >= 0:
            sites_table.removeRow(r)

    sites_l.addLayout(row(
        button("Добавить сайт", add_site_row, "add"),
        button("Удалить", remove_site_row),
        None,
        button("Сбросить по умолчанию", lambda: load_sites_table(DEFAULT_SITES), "reset", "flat"),
    ))

    # Optional ExHentai cookies card
    ex_card, ex_l = panel("card", 6, 12)
    ex_saved = cfg.get("exhentai_cookies") or {}
    ex_member = QLineEdit(str(ex_saved.get("ipb_member_id") or ""))
    ex_member.setPlaceholderText("ipb_member_id")
    ex_pass = QLineEdit(str(ex_saved.get("ipb_pass_hash") or ""))
    ex_pass.setPlaceholderText("ipb_pass_hash")
    ex_pass.setEchoMode(QLineEdit.Password)
    ex_igneous = QLineEdit(str(ex_saved.get("igneous") or ""))
    ex_igneous.setPlaceholderText("igneous")
    ex_status = label("", "tiny", True)
    ex_status.hide()
    ex_worker = {"t": None}

    class _ExProbe(QThread):
        done = Signal(bool, str)

        def __init__(self, cookies):
            super().__init__()
            self.cookies = cookies

        def run(self):
            ok, msg = test_exhentai_cookies(self.cookies)
            self.done.emit(ok, msg)

    def _set_ex_status(kind, text):
        ex_status.setObjectName(kind)
        ex_status.style().unpolish(ex_status)
        ex_status.style().polish(ex_status)
        ex_status.setText(text)
        ex_status.show()

    ex_test_btn = button("Проверить", None, "globe", "flat")

    def run_ex_test():
        if ex_worker["t"] is not None:
            return
        cur = {
            "ipb_member_id": ex_member.text().strip(),
            "ipb_pass_hash": ex_pass.text().strip(),
            "igneous": ex_igneous.text().strip(),
        }
        ex_test_btn.setEnabled(False)
        _set_ex_status("tiny", "Проверяю доступ к ExHentai…")
        t = _ExProbe(cur)
        ex_worker["t"] = t

        def finish(ok, msg):
            ex_worker["t"] = None
            t.deleteLater()
            ex_test_btn.setEnabled(True)
            _set_ex_status("good" if ok else "warning", msg)

        t.done.connect(finish)
        t.start()

    def _apply_parsed_cookies(parsed, *, auto_test=True):
        if not parsed:
            return False
        for field_w, k in ((ex_member, "ipb_member_id"), (ex_pass, "ipb_pass_hash"), (ex_igneous, "igneous")):
            if parsed.get(k):
                field_w.blockSignals(True)
                field_w.setText(parsed[k])
                field_w.blockSignals(False)
        if auto_test:
            run_ex_test()
        return True

    def paste_from_cookie_editor():
        clip = QApplication.clipboard().text() or ""
        parsed = parse_exhentai_cookies(clip)
        if not parsed or not (parsed.get("ipb_member_id") and parsed.get("ipb_pass_hash")):
            _set_ex_status(
                "warning",
                "В буфере не найдены cookie ExHentai. В Cookie-Editor нажмите Export → JSON (или Header String / Netscape), затем нажмите эту кнопку снова.",
            )
            return
        _apply_parsed_cookies(parsed, auto_test=True)

    def _on_field_pasted(text):
        if len(text) > 36 and ("ipb_member_id" in text or "ipb_pass_hash" in text or "\t" in text):
            parsed = parse_exhentai_cookies(text)
            if parsed.get("ipb_member_id") and parsed.get("ipb_pass_hash"):
                _apply_parsed_cookies(parsed, auto_test=True)

    for w in (ex_member, ex_pass, ex_igneous):
        w.textEdited.connect(_on_field_pasted)

    ex_paste_btn = button("Вставить из Cookie-Editor", paste_from_cookie_editor, "add")
    ex_test_btn.clicked.connect(run_ex_test)

    ex_l.addLayout(row(
        label("ExHentai (необязательно)", "section"),
        None,
        ex_paste_btn,
        ex_test_btn,
        space=6,
    ))
    ex_l.addWidget(label(
        "В Cookie-Editor нажмите Export → JSON, Header String или Netscape, затем «Вставить из Cookie-Editor» (хранятся только на вашем ПК).",
        "tiny", True,
    ))
    ex_l.addLayout(row(ex_member, ex_pass, ex_igneous, space=6))
    ex_l.addWidget(ex_status)
    sites_l.addWidget(ex_card)
    tabs.addTab(sites_tab, "Сайты")

    # --- Tab 3: ИИ и агенты (Antigravity / Codex / Unsloth / Cloud API / Local AI) ---
    ai_scroll = QScrollArea()
    ai_scroll.setWidgetResizable(True)
    ai_scroll.setFrameShape(QFrame.NoFrame)
    ai_scroll.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
    ai_tab, ai_l = panel(spacing=12, margin=12)
    ai_scroll.setWidget(ai_tab)

    saved_ai = (parent.store.get("ai_assistant", {}) if getattr(parent, "store", None) else {}) or {}
    unsloth_info = detect_unsloth_local(saved_ai)
    local_workers = {"unsloth": None, "other": None}

    class _LocalServerProbe(QThread):
        done = Signal(bool, str, list, bool)

        def __init__(self, u, k=""):
            super().__init__()
            self.u = u
            self.k = k

        def run(self):
            ok, msg, models, auth_req = probe_local_server_detailed(self.u, api_key=self.k)
            self.done.emit(ok, msg, models, auth_req)

    # Card 0: Direct 1-Click CLI Agents (Codex / Antigravity agy — zero API key!)
    cli_card, clil = panel("card", 8, 12)
    clil.addWidget(label("Прямой запуск в 1 клик (без отдельного API-ключа)", "section"))
    clil.addWidget(label(
        "Позволяет кнопками «Antigravity», «Codex» и «Unsloth» в окне сверки расхождений отправлять задачу "
        "напрямую и сразу получать проверенный порядок обратно в программу.",
        "tiny", True,
    ))
    cli_info = detect_cli_agents()
    for cid in ("codex_cli", "agy_cli"):
        info = cli_info[cid]
        st_lbl = label("Готов к запуску в 1 клик" if info.available else "Не установлен",
                       "good" if info.available else "tiny")
        if cid == "agy_cli" and not info.available:
            clil.addLayout(row(
                label(info.name, "section"),
                st_lbl,
                None,
                button("Установить agy CLI…", launch_agy_cli_installer, "add"),
            ))
        else:
            clil.addLayout(row(label(info.name, "section"), st_lbl, None))
    ai_l.addWidget(cli_card)

    # Card U: Unsloth (Unsloth Studio 127.0.0.1:8888 + direct local GGUF engine)
    us_card, usl = panel("card", 8, 12)
    usl.addWidget(label("Unsloth (Unsloth Studio и локальные модели .gguf)", "section"))
    usl.addWidget(label(
        "Работает в «Сборке» (кнопка «Unsloth» и «Порядок с ИИ») и в графе «Связи» (вкладка «Unsloth / Прямой ИИ»). "
        "Можно слать запросы в запущенный Unsloth Studio (127.0.0.1:8888) или напрямую запускать .gguf через движок Unsloth.",
        "tiny", True,
    ))
    us_app_lbl = label(
        "Установлен на ПК" if unsloth_info.studio_installed else "Приложение не найдено",
        "good" if unsloth_info.studio_installed else "tiny",
    )
    us_app_row = [label("Unsloth Studio", "section"), us_app_lbl, None]
    if unsloth_info.studio_installed:
        us_app_row.append(button(
            "Открыть Unsloth Studio",
            lambda: launch_desktop_app(unsloth_info.studio_app_path),
            "open",
            "flat",
        ))
    usl.addLayout(row(*us_app_row))

    us_engine_lbl = label(
        f"Готов (найдено GGUF-моделей: {len(unsloth_info.gguf_models)})"
        if unsloth_info.gguf_ready else
        ("llama-server.exe найден, выберите .gguf" if unsloth_info.llama_server_path else "llama-server.exe не найден"),
        "good" if unsloth_info.gguf_ready else "tiny",
    )
    usl.addLayout(row(label("Движок Unsloth (.gguf)", "section"), us_engine_lbl, None))

    unsloth_url = QLineEdit(saved_ai.get("unsloth_url") or UNSLOTH_DEFAULT_URL)
    unsloth_url.setPlaceholderText("http://127.0.0.1:8888")
    unsloth_key = QLineEdit(saved_ai.get("unsloth_api_key", ""))
    unsloth_key.setEchoMode(QLineEdit.Password)
    unsloth_key.setPlaceholderText("sk-unsloth-… (в Unsloth Studio: Settings → API, если включён)")
    unsloth_model = QComboBox()
    unsloth_model.setEditable(True)
    unsloth_model.setSizeAdjustPolicy(QComboBox.AdjustToMinimumContentsLengthWithIcon)
    unsloth_model.setMinimumContentsLength(20)
    unsloth_model.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Fixed)
    if unsloth_model.lineEdit():
        unsloth_model.lineEdit().setPlaceholderText("Пусто = текущая загруженная модель")
    if saved_ai.get("unsloth_model"):
        unsloth_model.addItem(saved_ai["unsloth_model"])
        unsloth_model.setCurrentText(saved_ai["unsloth_model"])

    gguf_combo = QComboBox()
    gguf_combo.setEditable(True)
    gguf_combo.setSizeAdjustPolicy(QComboBox.AdjustToMinimumContentsLengthWithIcon)
    gguf_combo.setMinimumContentsLength(20)
    gguf_combo.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Fixed)
    discovered_ggufs = discover_all_gguf()
    for cap, gpath in discovered_ggufs:
        gguf_combo.addItem(f"{cap}   —   {Path(gpath).name}", gpath)
    if saved_ai.get("gguf_path"):
        g_idx = gguf_combo.findData(saved_ai["gguf_path"])
        if g_idx >= 0:
            gguf_combo.setCurrentIndex(g_idx)
        else:
            gguf_combo.setCurrentText(saved_ai["gguf_path"])

    def selected_gguf():
        gi = gguf_combo.currentIndex()
        gd = gguf_combo.itemData(gi) if gi >= 0 else None
        gt = gguf_combo.currentText().strip()
        return gd if (gd and gt == gguf_combo.itemText(gi)) else gt

    def browse_gguf():
        picked = QFileDialog.getOpenFileName(d, "Выберите файл модели GGUF", selected_gguf(), "GGUF (*.gguf)")[0]
        if picked:
            try:
                first = str(weight_files(Path(picked))[0])
            except ModelError as exc:
                dialogs.message(d, "Проверьте файл модели", str(exc))
                return
            gguf_combo.setCurrentText(first)

    gguf_row_w, gguf_rl = panel(spacing=6, horizontal=True)
    gguf_rl.addWidget(gguf_combo, 1)
    gguf_rl.addWidget(button("Выбрать…", browse_gguf, "folder", "flat"))

    uform = QFormLayout()
    uform.setSpacing(8)
    uform.addRow("Адрес Studio", unsloth_url)
    uform.addRow("API-ключ", unsloth_key)
    uform.addRow("Модель Studio", unsloth_model)
    uform.addRow("Файл .gguf", gguf_row_w)
    usl.addLayout(uform)

    unsloth_status = label("", "tiny", True)
    unsloth_status.hide()
    unsloth_test_btn = button("Проверить Unsloth Studio", None, "scan", "flat")

    def run_unsloth_test():
        if local_workers["unsloth"] is not None:
            return
        unsloth_test_btn.setEnabled(False)
        unsloth_status.setObjectName("tiny")
        unsloth_status.style().unpolish(unsloth_status)
        unsloth_status.style().polish(unsloth_status)
        unsloth_status.setText("Проверяю Unsloth Studio…")
        unsloth_status.show()
        t = _LocalServerProbe(unsloth_url.text().strip() or UNSLOTH_DEFAULT_URL, unsloth_key.text().strip())
        local_workers["unsloth"] = t

        def finish(ok, msg, models, _auth_req):
            local_workers["unsloth"] = None
            t.deleteLater()
            unsloth_test_btn.setEnabled(True)
            unsloth_status.setObjectName("good" if (ok and models) else "warning")
            unsloth_status.style().unpolish(unsloth_status)
            unsloth_status.style().polish(unsloth_status)
            unsloth_status.setText(msg)
            if models:
                cur = unsloth_model.currentText().strip()
                unsloth_model.clear()
                for m in models:
                    unsloth_model.addItem(m)
                if cur and cur in models:
                    unsloth_model.setCurrentText(cur)
                else:
                    unsloth_model.setCurrentIndex(0)

        t.done.connect(finish)
        t.start()

    unsloth_test_btn.clicked.connect(run_unsloth_test)
    usl.addLayout(row(unsloth_test_btn, unsloth_status, None))
    ai_l.addWidget(us_card)

    # Card A: External AI Agents via MCP (Antigravity, Codex, Unsloth Studio, Claude Desktop, Cursor)
    mcp_card, mcpl = panel("card", 8, 12)
    mcpl.addWidget(label("Внешние агенты: Antigravity, Codex, Unsloth Studio, Claude, Cursor (через MCP)", "section"))
    mcpl.addWidget(label(
        "Нажмите «Подключить» один раз (или скопируйте JSON для Unsloth Studio → MCP Servers → Import) — "
        "и агенты сами увидят вашу библиотеку, граф «Связи» и очередь «Сборки».",
        "tiny", True,
    ))
    mcp_rows = {}

    def refresh_mcp_rows():
        for st in detect_mcp_clients():
            if st.id not in mcp_rows:
                continue
            lbl, btn = mcp_rows[st.id]
            if st.connected:
                lbl.setObjectName("good")
                lbl.setText("Подключён")
                btn.setText("Обновить")
            elif st.installed:
                lbl.setObjectName("tiny")
                lbl.setText("Найден на ПК")
                btn.setText("Подключить")
            else:
                lbl.setObjectName("tiny")
                lbl.setText("Не найден")
                btn.setText("Создать конфиг")
            lbl.style().unpolish(lbl)
            lbl.style().polish(lbl)

    def do_connect_mcp(cid):
        try:
            st = connect_mcp_client(cid)
        except Exception as exc:
            dialogs.message(d, "Не удалось подключить MCP", str(exc))
            return
        refresh_mcp_rows()
        dialogs.message(
            d,
            f"{st.name} подключён!",
            f"Конфигурация сохранена в:\n{st.config_path}\n\n"
            f"Перезапустите {st.name} один раз (если он уже открыт), и напишите ему: «Проверь порядок глав в Сборке».",
        )

    for st in detect_mcp_clients():
        status_lbl = label("", "tiny")
        conn_btn = button("Подключить", lambda cid=st.id: do_connect_mcp(cid), "check")
        mcp_rows[st.id] = (status_lbl, conn_btn)
        mcpl.addLayout(row(label(st.name, "section"), status_lbl, None, conn_btn))
    refresh_mcp_rows()

    mcp_copy_msg = label("", "good")

    def copy_json_cfg():
        QApplication.clipboard().setText(build_json_mcp_snippet())
        mcp_copy_msg.setText("JSON скопирован!")

    def copy_toml_cfg():
        QApplication.clipboard().setText(build_codex_toml_snippet())
        mcp_copy_msg.setText("TOML для Codex скопирован!")

    mcpl.addLayout(row(
        button("Скопировать JSON (Antigravity / Unsloth / Claude)", copy_json_cfg, "open", "flat"),
        button("Скопировать TOML (Codex)", copy_toml_cfg, "open", "flat"),
        mcp_copy_msg,
        None,
    ))
    ai_l.addWidget(mcp_card)

    # Card B: External Cloud AI API (Gemini / OpenAI / OpenRouter / DeepSeek)
    cloud_card, cl = panel("card", 8, 12)
    cl.addWidget(label("Внешние облачные модели по API-ключу", "section"))
    cl.addWidget(label(
        "Если хотите вызывать внешние нейросети прямо из кнопки «Порядок с ИИ» без отдельного чата — "
        "укажите провайдера и API-ключ (хранится только в вашей локальной базе).",
        "tiny", True,
    ))
    cloud_preset = QComboBox()
    cloud_preset.setSizeAdjustPolicy(QComboBox.AdjustToMinimumContentsLengthWithIcon)
    cloud_preset.setMinimumContentsLength(20)
    cloud_preset.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Fixed)
    for p in CLOUD_API_PRESETS:
        cloud_preset.addItem(p["name"], p["id"])
    idx_cp = cloud_preset.findData(saved_ai.get("cloud_preset", "gemini"))
    cloud_preset.setCurrentIndex(idx_cp if idx_cp >= 0 else 0)

    cloud_url = QLineEdit(saved_ai.get("cloud_url") or CLOUD_API_PRESETS[0]["base_url"])
    cloud_url.setPlaceholderText("https://...")
    cloud_model = QLineEdit(saved_ai.get("cloud_model") or CLOUD_API_PRESETS[0]["default_model"])
    cloud_model.setPlaceholderText("gemini-2.5-flash / gpt-4.1-mini")
    cloud_key = QLineEdit(saved_ai.get("cloud_api_key", ""))
    cloud_key.setEchoMode(QLineEdit.Password)
    cloud_key.setPlaceholderText("Вставьте ваш API-ключ (необязательно)")
    cloud_status = label("", "tiny", True)
    cloud_status.hide()
    cloud_worker = {"t": None}

    def on_preset_change(_i):
        pid = cloud_preset.currentData()
        preset = next((p for p in CLOUD_API_PRESETS if p["id"] == pid), None)
        if preset:
            if preset["base_url"]:
                cloud_url.setText(preset["base_url"])
            if preset["default_model"]:
                cloud_model.setText(preset["default_model"])

    cloud_preset.currentIndexChanged.connect(on_preset_change)

    class _CloudProbe(QThread):
        done = Signal(bool, str, list)

        def __init__(self, u, k):
            super().__init__()
            self.u = u
            self.k = k

        def run(self):
            ok, msg, models = probe_cloud_api(self.u, self.k)
            self.done.emit(ok, msg, models)

    cloud_test_btn = button("Проверить API", None, "globe", "flat")

    def run_cloud_test():
        if cloud_worker["t"] is not None:
            return
        cloud_test_btn.setEnabled(False)
        cloud_status.setObjectName("tiny")
        cloud_status.setText("Проверяю подключение к внешнему API…")
        cloud_status.show()
        t = _CloudProbe(cloud_url.text().strip(), cloud_key.text().strip())
        cloud_worker["t"] = t

        def finish(ok, msg, models):
            cloud_worker["t"] = None
            t.deleteLater()
            cloud_test_btn.setEnabled(True)
            cloud_status.setObjectName("good" if ok else "warning")
            cloud_status.style().unpolish(cloud_status)
            cloud_status.style().polish(cloud_status)
            cloud_status.setText(msg)
            if ok and models and not cloud_model.text().strip():
                cloud_model.setText(models[0])

        t.done.connect(finish)
        t.start()

    cloud_test_btn.clicked.connect(run_cloud_test)

    cform = QFormLayout()
    cform.setSpacing(8)
    cform.addRow("Провайдер", cloud_preset)
    cform.addRow("Адрес API", cloud_url)
    cform.addRow("Модель", cloud_model)
    cform.addRow("API-ключ", cloud_key)
    cl.addLayout(cform)
    cl.addLayout(row(cloud_test_btn, cloud_status, None))
    ai_l.addWidget(cloud_card)

    # Card C: Default AI Mode & Local Server
    loc_card, ll = panel("card", 8, 12)
    ll.addWidget(label("Локальный сервер и ИИ по умолчанию", "section"))
    default_ai_mode = QComboBox()
    default_ai_mode.setSizeAdjustPolicy(QComboBox.AdjustToMinimumContentsLengthWithIcon)
    default_ai_mode.setMinimumContentsLength(20)
    default_ai_mode.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Fixed)
    default_ai_mode.addItem("OpenAI Codex — 1 клик (CLI)", "codex_cli")
    default_ai_mode.addItem("Google Antigravity — 1 клик (agy CLI)", "agy_cli")
    default_ai_mode.addItem("Unsloth Studio — запущенное приложение (127.0.0.1:8888)", "unsloth_studio")
    default_ai_mode.addItem("Unsloth — локальный файл .gguf", "gguf")
    default_ai_mode.addItem("Внешний агент (MCP / чат)", "agent")
    default_ai_mode.addItem("Внешняя облачная модель (API-ключ)", "cloud_api")
    default_ai_mode.addItem("Другой локальный сервер (LM Studio / Ollama)", "server")
    idx_dm = default_ai_mode.findData(saved_ai.get("mode", "codex_cli"))
    default_ai_mode.setCurrentIndex(idx_dm if idx_dm >= 0 else 0)

    local_url = QComboBox()
    local_url.setEditable(True)
    local_url.setSizeAdjustPolicy(QComboBox.AdjustToMinimumContentsLengthWithIcon)
    local_url.setMinimumContentsLength(18)
    local_url.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Fixed)
    for _cap, u in DEFAULT_ENDPOINTS:
        local_url.addItem(u)
    if saved_ai.get("server_url"):
        local_url.setCurrentText(saved_ai["server_url"])
    local_probe_lbl = label("", "tiny")
    local_probe_btn = button("Проверить", None, "scan", "flat")

    def probe_local():
        if local_workers["other"] is not None:
            return
        local_probe_btn.setEnabled(False)
        local_probe_lbl.setText("Проверяю…")
        t = _LocalServerProbe(local_url.currentText().strip())
        local_workers["other"] = t

        def finish(ok, msg, models, _auth_req):
            local_workers["other"] = None
            t.deleteLater()
            local_probe_btn.setEnabled(True)
            local_probe_lbl.setText(f"Готов: {models[0][:26]}" if (ok and models) else msg[:48])

        t.done.connect(finish)
        t.start()

    local_probe_btn.clicked.connect(probe_local)

    lform = QFormLayout()
    lform.setSpacing(8)
    lform.addRow("ИИ по умолчанию", default_ai_mode)
    ll.addLayout(lform)
    ll.addLayout(row(label("Локальный сервер", "muted"), local_url, local_probe_btn, local_probe_lbl))
    ai_l.addWidget(loc_card)
    ai_l.addStretch()
    tabs.addTab(ai_scroll, "ИИ и агенты")

    # --- Tab 4: Обслуживание и диагностика ---
    maint_tab = QWidget()
    maint_l = QVBoxLayout(maint_tab)
    maint_l.setContentsMargins(12, 14, 12, 12)
    maint_l.setSpacing(14)

    backup_card, bl = panel("card", 8, 14)
    bl.addWidget(label("Старые резервные копии", "section"))
    backup_info = label("", "muted", True)
    bl.addWidget(backup_info)
    clean_btn = button("Очистить старые резервы", None, "trash", "danger")

    def refresh_backups():
        t = target.text().strip()
        items = list_backups(t, parent.store) if t else []
        total = sum(sz for _, sz in items)
        if items:
            backup_info.setText(f"Найдено резервных папок: {len(items)} ({human_size(total)}). "
                                "Это старые копии после обновления сборников. Готовые сборники не пострадают.")
            clean_btn.setEnabled(True)
        else:
            backup_info.setText("Лишних резервных копий нет — на диске чисто.")
            clean_btn.setEnabled(False)

    def do_clean():
        t = target.text().strip()
        if not t:
            return
        if dialogs.message(d, "Удалить старые резервные копии?",
                           "Готовые сборники и исходники останутся на месте.", ask=True):
            removed, freed = cleanup_backups(t, parent.store)
            refresh_backups()
            dialogs.message(d, "Очистка завершена",
                            f"Удалено папок: {removed} · Освобождено: {human_size(freed)}")

    clean_btn.clicked.connect(do_clean)
    bl.addLayout(row(clean_btn, None))
    maint_l.addWidget(backup_card)

    db_card, dbl = panel("card", 8, 14)
    dbl.addWidget(label("База данных коллекции (SQLite)", "section"))
    db_path = parent.store.path
    db_size = human_size(db_path.stat().st_size) if db_path.is_file() else "0 Б"
    dbl.addWidget(label(
        f"Все найденные связи, авторы, японские названия, заметки и история сборок хранятся здесь ({db_size}):\n{db_path}",
        "muted", True,
    ))

    def backup_db():
        dest = QFileDialog.getSaveFileName(
            d, "Сохранить резервную копию базы", "manga_manager_ai_backup.db", "SQLite DB (*.db)"
        )[0]
        if dest:
            try:
                parent.store.export_backup(dest)
                dialogs.message(d, "Резервная копия сохранена", dest)
            except OSError as exc:
                dialogs.message(d, "Не удалось сохранить копию", str(exc))

    dbl.addLayout(row(
        button("Сохранить копию базы…", backup_db, "folder", "primary"),
        button("Открыть папку базы", lambda: dialogs.open_dir(db_path.parent), "open", "flat"),
        None,
    ))
    maint_l.addWidget(db_card)

    diag_card, dl = panel("card", 8, 14)
    dl.addWidget(label("Дополнительно", "section"))
    dl.addWidget(label("Служебные инструменты для проверки ошибок и тестового режима.", "muted", True))
    demo_label = "Выйти из демо-режима" if getattr(parent, "demo", False) else "Попробовать демо-библиотеку"
    demo_action = {"toggle": False}

    def toggle_demo():
        demo_action["toggle"] = True
        d.reject()

    dl.addLayout(row(
        button("Журнал работы", lambda: dialogs.journal(parent), "list"),
        button("Сохранённые правки", lambda: dialogs.decisions(parent), "reset"),
        button(demo_label, toggle_demo, "book", "flat"),
        None,
    ))
    maint_l.addWidget(diag_card)
    maint_l.addStretch()
    tabs.addTab(maint_tab, "Обслуживание")

    refresh_backups()

    result = {}

    def save():
        try:
            values = [roots.item(i).text() for i in range(roots.count())]
            if not values:
                raise ValueError("Добавьте хотя бы одну папку с мангой.")
            paths, output = validate_dirs(values, target.text().strip(), profile_dir)
        except (ValueError, OSError) as exc:
            diag.fault("Отклонены настройки папок", exc, warning=True)
            dialogs.message(d, "Проверьте выбранные папки", str(exc))
            return
        collected_sites = []
        for r in range(sites_table.rowCount()):
            name = (sites_table.item(r, 0).text() if sites_table.item(r, 0) else "").strip()
            cat_txt = (sites_table.item(r, 1).text() if sites_table.item(r, 1) else "").strip().casefold()
            url = (sites_table.item(r, 2).text() if sites_table.item(r, 2) else "").strip()
            note = sites_table.item(r, 2).toolTip() if sites_table.item(r, 2) else ""
            if name and url:
                collected_sites.append({
                    "id": name.casefold().replace(" ", "_"),
                    "name": name,
                    "category": "author" if "автор" in cat_txt else "order",
                    "note": note,
                    "url": url,
                })
        ex_cookies = {}
        if ex_member.text().strip() or ex_pass.text().strip() or ex_igneous.text().strip():
            ex_cookies = {
                "ipb_member_id": ex_member.text().strip(),
                "ipb_pass_hash": ex_pass.text().strip(),
                "igneous": ex_igneous.text().strip(),
            }
        # Persist AI preferences directly to store as well
        if getattr(parent, "store", None):
            merged_ai = dict(saved_ai)
            merged_ai.update({
                "mode": default_ai_mode.currentData(),
                "unsloth_url": unsloth_url.text().strip() or UNSLOTH_DEFAULT_URL,
                "unsloth_api_key": unsloth_key.text().strip(),
                "unsloth_model": unsloth_model.currentText().strip(),
                "gguf_path": selected_gguf(),
                "server_url": local_url.currentText().strip(),
                "cloud_preset": cloud_preset.currentData(),
                "cloud_url": cloud_url.text().strip(),
                "cloud_model": cloud_model.text().strip(),
                "cloud_api_key": cloud_key.text().strip(),
            })
            parent.store.set("ai_assistant", merged_ai)
        result.update(
            sources=list(map(str, paths)),
            target=str(output or ""),
            catalog_layout=layout_box.currentData(),
            page_digits=digits_box.currentData(),
            archive=archive_box.currentData(),
            sites=collected_sites or list(DEFAULT_SITES),
            exhentai_cookies=ex_cookies,
        )
        d.accept()

    root_layout.addLayout(row(
        None,
        button("Отмена", d.reject),
        button("Сохранить", save, "check", "primary"),
    ))

    accepted = d.exec() == QDialog.Accepted
    for t in (ex_worker["t"], cloud_worker["t"], local_workers["unsloth"], local_workers["other"]):
        if t is not None:
            t.requestInterruption()
            t.wait(1500)
    if demo_action["toggle"]:
        return {"__toggle_demo__": True}
    return result if accepted else None
