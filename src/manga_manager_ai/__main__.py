from pathlib import Path
import os
import sys
import traceback


def _apply_staged_mcp_update():
    """Silently promote staged manga-manager-mcp-new.exe when Antigravity/Codex is not holding the lock."""
    if not getattr(sys, "frozen", False):
        return
    exe_dir = Path(sys.executable).resolve().parent
    staged = exe_dir / "manga-manager-mcp-new.exe"
    target = exe_dir / "manga-manager-mcp.exe"
    if staged.is_file():
        try:
            os.replace(staged, target)
        except OSError:
            pass


def main(preview=False):
    # Headless MCP stdio mode for Antigravity, Codex, Claude, Cursor (no Qt needed!)
    if "--mcp" in sys.argv:
        from manga_manager_ai.mcp_server import serve_stdio
        db_arg = None
        if "--db" in sys.argv:
            idx = sys.argv.index("--db")
            if idx + 1 < len(sys.argv):
                db_arg = sys.argv[idx + 1]
        return serve_stdio(db_arg)

    _apply_staged_mcp_update()

    from PySide6.QtCore import QLockFile, QStandardPaths, qVersion
    from PySide6.QtWidgets import QApplication

    from manga_manager_ai import VERSION, PREVIEW, diagnostics
    from manga_manager_ai.ui.dialogs import message
    from manga_manager_ai.ui.style import STYLE, icon
    from manga_manager_ai.ui.window import Window

    app = QApplication(sys.argv)
    app.setApplicationName("Manga Manager AI")
    app.setStyle("Fusion")
    app.setStyleSheet(STYLE)
    app.setWindowIcon(icon("logo"))
    preview = preview or "--preview" in sys.argv
    if "--self-test" in sys.argv:
        from manga_manager_ai.smoke import smoke_test
        return smoke_test(app, preview)
    if any(flag in sys.argv for flag in ("--self-test-7b", "--self-test-model", "--self-test-35b")):
        from manga_manager_ai.smoke import test_local_model
        return test_local_model(legacy="--self-test-7b" in sys.argv, split="--self-test-35b" in sys.argv)

    showing_error = False

    def error(kind, exc, tb):
        nonlocal showing_error
        diagnostics.fault("Необработанная ошибка интерфейса", exc)
        full = "".join(traceback.format_exception(kind, exc, tb))
        if sys.stderr:
            sys.stderr.write(full)
        if showing_error:
            return
        showing_error = True
        try:
            message(app.activeWindow(), "Не удалось выполнить действие", str(exc), details=full)
        finally:
            showing_error = False

    sys.excepthook = error
    home = Path(os.environ.get("LOCALAPPDATA") or QStandardPaths.writableLocation(
        QStandardPaths.AppLocalDataLocation)) / "Manga Manager AI"
    home.mkdir(parents=True, exist_ok=True)
    lock = QLockFile(str(home / "app.lock"))
    lock.setStaleLockTime(0)
    if not lock.tryLock(0):
        message(None, "Библиотека занята", "Закройте другой экземпляр Manga Manager AI и повторите запуск.")
        return 1
    with diagnostics.session(home, PREVIEW if preview else VERSION, qVersion()):
        window = Window(home, preview)
        window.show()
        return app.exec()


if __name__ == "__main__":
    sys.exit(main())
