"""Build the standalone Windows executable and run its built-in self-test."""
from pathlib import Path
import os
import subprocess
import sys

ROOT = Path(__file__).resolve().parent
os.chdir(ROOT)
sys.path.insert(0, str(ROOT / "src"))
from PySide6.QtGui import QImage, QPainter
from PySide6.QtSvg import QSvgRenderer
from PIL import Image
from manga_manager_ai.ui.style import LOGO


def build():
    if os.name != "nt":
        raise SystemExit("Run this build on Windows")
    Path("build").mkdir(exist_ok=True)
    canvas = QImage(256, 256, QImage.Format_RGBA8888)
    canvas.fill(0)
    painter = QPainter(canvas)
    QSvgRenderer(LOGO.encode()).render(painter)
    painter.end()
    ico = Image.frombytes("RGBA", (256, 256), bytes(canvas.bits()))
    ico.save("build/manga.ico")

    title = "Manga Manager AI"
    subprocess.run([
        sys.executable, "-m", "PyInstaller", "--noconfirm", "--windowed",
        "--onefile", "--noupx", "--name", title, "--specpath", "build",
        "--icon", str(ROOT / "build/manga.ico"), "--paths", str(ROOT / "src"),
        "--hidden-import", "PySide6.QtSvg", str(ROOT / "src/manga_manager_ai/__main__.py"),
    ], check=True)
    subprocess.run(
        [str(ROOT / "dist" / (title + ".exe")), "--self-test"],
        env=dict(os.environ, QT_QPA_PLATFORM="offscreen"),
        check=True,
        timeout=90,
    )
    print(f"{title} 1.8.0 - packaged self-test passed!", flush=True)

    # Lightweight console EXE for MCP stdio (Antigravity / Codex / Claude)
    mcp_exe = ROOT / "dist" / "manga-manager-mcp.exe"
    mcp_staged = ROOT / "dist" / "manga-manager-mcp-new.exe"
    locked = False
    if mcp_exe.exists():
        try:
            with mcp_exe.open("ab"):
                pass
        except PermissionError:
            locked = True

    mcp_name = "manga-manager-mcp-new" if locked else "manga-manager-mcp"
    built_mcp = mcp_staged if locked else mcp_exe
    subprocess.run([
        sys.executable, "-m", "PyInstaller", "--noconfirm", "--console",
        "--onefile", "--noupx", "--name", mcp_name, "--specpath", "build",
        "--paths", str(ROOT / "src"),
        "--exclude-module", "PySide6", "--exclude-module", "shiboken6", "--exclude-module", "PIL",
        str(ROOT / "mcp_entry.py"),
    ], check=True)
    probe = subprocess.run(
        [str(built_mcp)],
        input=(
            '{"jsonrpc":"2.0","id":1,"method":"initialize"}\n'
            '{"jsonrpc":"2.0","id":2,"method":"tools/list"}\n'
        ),
        text=True, capture_output=True, check=True, timeout=30,
    )
    if '"manga-manager-ai"' not in probe.stdout or '"get_builder_queue"' not in probe.stdout:
        raise RuntimeError(f"MCP self-test failed: {probe.stdout!r}")
    if locked:
        print("manga-manager-mcp-new.exe 1.8.0 - MCP self-test passed! (staged until Antigravity/Codex closes)", flush=True)
    else:
        if mcp_staged.exists():
            mcp_staged.unlink(missing_ok=True)
        print("manga-manager-mcp 1.8.0 - MCP stdio self-test passed!", flush=True)


if __name__ == "__main__":
    build()
