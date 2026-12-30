"""Auto-discovery and safe cancellable 1-click runners for external CLI AI agents.

Discovers official installed binaries on Windows without hardcoded versions:
- OpenAI Codex CLI (`codex` on PATH OR `codex.exe` inside the installed Microsoft Store `OpenAI.Codex` package via `winreg`)
- Google Antigravity CLI (`agy` on PATH or standard `%LOCALAPPDATA%` install paths) + Desktop App fallback (`Antigravity.exe`)
- Claude Code CLI (`claude`) & Gemini CLI (`gemini`) if installed

All invocations run inside an empty temporary working directory in read-only/print mode
with clean subprocess termination on cancel.
"""
from dataclasses import dataclass
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time

from .. import diagnostics as diag
from .local_ai import stop
from .models import ModelError
from .scanner import quiet

AGY_INSTALL_CMD = "irm https://antigravity.google/cli/install.ps1 | iex"


@dataclass
class CLIAgentInfo:
    id: str                  # "codex_cli" | "agy_cli" | "claude_cli" | "gemini_cli"
    name: str
    exe_path: str            # empty if CLI binary not found
    desktop_app: str = ""    # optional desktop launcher (e.g. Antigravity.exe)
    available: bool = False
    note: str = ""


def _find_codex_exe() -> str:
    on_path = shutil.which("codex")
    if on_path:
        return str(Path(on_path).resolve())
    if os.name == "nt":
        try:
            import winreg
            reg_path = r"Software\Classes\Local Settings\Software\Microsoft\Windows\CurrentVersion\AppModel\Repository\Packages"
            with winreg.OpenKey(winreg.HKEY_CURRENT_USER, reg_path) as key:
                idx = 0
                candidates = []
                while True:
                    try:
                        sub = winreg.EnumKey(key, idx)
                        idx += 1
                    except OSError:
                        break
                    if not sub.startswith("OpenAI.Codex_"):
                        continue
                    try:
                        with winreg.OpenKey(key, sub) as sk:
                            root, _ = winreg.QueryValueEx(sk, "PackageRootFolder")
                            p = Path(root) / "app" / "resources" / "codex.exe"
                            if p.is_file():
                                candidates.append(p)
                    except OSError:
                        continue
                if candidates:
                    # Prefer newest version directory lexicographically
                    candidates.sort(reverse=True)
                    return str(candidates[0])
        except OSError:
            pass
    return ""


def _find_agy_cli_and_app() -> tuple[str, str]:
    cli = shutil.which("agy") or ""
    if not cli:
        local = Path(os.environ.get("LOCALAPPDATA") or (Path.home() / "AppData" / "Local"))
        user_home = Path.home()
        for cand in (
            local / "antigravity" / "agy.exe",
            local / "Antigravity" / "agy.exe",
            local / "Programs" / "Antigravity CLI" / "agy.exe",
            local / "Programs" / "Antigravity" / "bin" / "agy.exe",
            local / "Programs" / "Antigravity" / "resources" / "bin" / "agy.exe",
            user_home / ".local" / "bin" / "agy.exe",
            user_home / ".gemini" / "antigravity-cli" / "agy.exe",
        ):
            if cand.is_file():
                cli = str(cand)
                break
    app = ""
    local = Path(os.environ.get("LOCALAPPDATA") or (Path.home() / "AppData" / "Local"))
    for cand in (
        local / "Programs" / "Antigravity" / "Antigravity.exe",
        local / "Programs" / "Antigravity IDE" / "Antigravity IDE.exe",
    ):
        if cand.is_file():
            app = str(cand)
            break
    return cli, app


def detect_cli_agents() -> dict[str, CLIAgentInfo]:
    """Return auto-detected external CLI agents and desktop fallbacks."""
    codex_exe = _find_codex_exe()
    agy_cli, agy_app = _find_agy_cli_and_app()
    claude_exe = shutil.which("claude") or ""
    gemini_exe = shutil.which("gemini") or ""

    return {
        "codex_cli": CLIAgentInfo(
            id="codex_cli",
            name="OpenAI Codex",
            exe_path=codex_exe,
            available=bool(codex_exe),
            note=(
                "Готов к автозапуску в 1 клик (использует ваш вход в Codex, без API-ключа)"
                if codex_exe else
                "Установите приложение OpenAI Codex или Codex CLI"
            ),
        ),
        "agy_cli": CLIAgentInfo(
            id="agy_cli",
            name="Google Antigravity",
            exe_path=agy_cli,
            desktop_app=agy_app,
            available=bool(agy_cli),
            note=(
                "Готов к автозапуску в 1 клик через agy CLI (без API-ключа)"
                if agy_cli else
                (
                    "Приложение Antigravity найдено. Установите agy CLI для полностью автоматического ответа прямо в программу"
                    if agy_app else
                    "Установите Antigravity CLI (agy)"
                )
            ),
        ),
        "claude_cli": CLIAgentInfo(
            id="claude_cli",
            name="Claude Code CLI",
            exe_path=claude_exe,
            available=bool(claude_exe),
            note="Готов к запуску в 1 клик" if claude_exe else "Не установлен",
        ),
        "gemini_cli": CLIAgentInfo(
            id="gemini_cli",
            name="Gemini CLI",
            exe_path=gemini_exe,
            available=bool(gemini_exe),
            note="Готов к запуску в 1 клик" if gemini_exe else "Не установлен",
        ),
    }


def find_unsloth_studio_app() -> str:
    """Locate the installed Unsloth Studio Desktop executable on Windows (if present)."""
    local = Path(os.environ.get("LOCALAPPDATA") or (Path.home() / "AppData" / "Local"))
    for cand in (
        local / "Unsloth Studio (Desktop)" / "unsloth-studio.exe",
        local / "Unsloth Studio" / "unsloth-studio.exe",
        local / "Programs" / "Unsloth Studio" / "unsloth-studio.exe",
    ):
        if cand.is_file():
            return str(cand)
    return ""


def launch_desktop_app(exe_path: str) -> bool:
    """Launch or bring forward an installed desktop AI app (e.g. Antigravity.exe)."""
    if not exe_path or not Path(exe_path).is_file():
        return False
    try:
        subprocess.Popen([exe_path], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        return True
    except OSError:
        return False


def launch_agy_cli_installer() -> bool:
    """Open a visible PowerShell window running the official Google Antigravity CLI installer."""
    if os.name != "nt":
        return False
    script = (
        f"Write-Host 'Установка Google Antigravity CLI (agy)...' -ForegroundColor Cyan; "
        f"{AGY_INSTALL_CMD}; "
        f"Write-Host ''; "
        f"Write-Host 'Готово! Теперь выполните команду agy один раз для входа в аккаунт Google, затем перезапустите Manga Manager AI.' -ForegroundColor Green"
    )
    try:
        subprocess.Popen(
            ["powershell.exe", "-NoExit", "-ExecutionPolicy", "Bypass", "-Command", script],
            creationflags=getattr(subprocess, "CREATE_NEW_CONSOLE", 0),
        )
        return True
    except OSError:
        return False


def _run_subprocess_cancellable(args, *, stdin_text: str, cwd: str, timeout: int = 240, check=quiet):
    """Run a CLI agent safely without flashing a console window, supporting cancellation."""
    check()
    proc = subprocess.Popen(
        args,
        cwd=cwd,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
    )
    try:
        if proc.stdin is not None:
            proc.stdin.write(stdin_text.encode("utf-8"))
            proc.stdin.close()
        deadline = time.monotonic() + timeout
        while proc.poll() is None:
            check()
            if time.monotonic() >= deadline:
                raise ModelError("Истекло время ожидания ответа от внешнего агента.")
            time.sleep(0.15)
        out_bytes = proc.stdout.read() if proc.stdout else b""
        err_bytes = proc.stderr.read() if proc.stderr else b""
        return proc.returncode, out_bytes.decode("utf-8", errors="replace"), err_bytes.decode("utf-8", errors="replace")
    except Exception:
        stop(proc)
        raise


def run_cli_agent_prompt(agent_id: str, system_prompt: str, user_payload: str, *,
                         web_search: bool = True, timeout: int = 240, check=quiet) -> str:
    """Execute a non-interactive read-only prompt in Codex, Antigravity (agy), Claude, or Gemini CLI."""
    agents = detect_cli_agents()
    info = agents.get(agent_id)
    if not info or not info.available:
        if agent_id == "agy_cli":
            raise ModelError(
                "Не найден Antigravity CLI (agy).\n"
                "Нажмите «Установить agy CLI» в Настройках → ИИ и агенты (или в этом окне), "
                "войдите в аккаунт Google один раз — и Antigravity начнёт отвечать прямо в программу в 1 клик."
            )
        if agent_id == "codex_cli":
            raise ModelError(
                "Не найден OpenAI Codex CLI (codex.exe).\n"
                "Установите приложение OpenAI Codex из Microsoft Store или Codex CLI."
            )
        raise ModelError(f"Внешний CLI-агент {agent_id} не найден на этом компьютере.")

    full_prompt = (
        f"{system_prompt.strip()}\n\n"
        "IMPORTANT: Return ONLY the raw JSON object described above with no extra commentary.\n\n"
        f"INPUT DATA:\n{user_payload}"
    )

    with tempfile.TemporaryDirectory(prefix="mma-cli-agent-") as tmpdir:
        out_file = Path(tmpdir) / "last_message.txt"

        if agent_id == "codex_cli":
            args = [
                info.exe_path, "exec",
                "--sandbox", "read-only",
                "--skip-git-repo-check",
                "--ephemeral",
                "-c", 'approval_policy="never"',
                "-C", tmpdir,
                "-o", str(out_file),
            ]
            if web_search:
                args.extend(["--web-search", "live"])
            args.append("-")
            diag.log.info("Запуск OpenAI Codex CLI | web_search=%s", web_search)
            rc, stdout, stderr = _run_subprocess_cancellable(
                args, stdin_text=full_prompt, cwd=tmpdir, timeout=timeout, check=check
            )
            if out_file.is_file():
                reply = out_file.read_text(encoding="utf-8", errors="replace").strip()
                if reply:
                    return reply
            if rc != 0:
                msg = (stderr or stdout or "").strip().splitlines()
                tail = msg[-1][:200] if msg else f"код выхода {rc}"
                raise ModelError(f"Codex не смог выполнить запрос ({tail}). Проверьте, что вы вошли в аккаунт Codex и включён VPN.")
            return stdout.strip()

        if agent_id == "agy_cli":
            args = [
                info.exe_path,
                "-p",
                f"{system_prompt.strip()}\nRead the JSON data from stdin and return ONLY the requested JSON object.",
            ]
            diag.log.info("Запуск Google Antigravity CLI (agy)")
            rc, stdout, stderr = _run_subprocess_cancellable(
                args, stdin_text=user_payload, cwd=tmpdir, timeout=timeout, check=check
            )
            if rc != 0 and not stdout.strip():
                msg = (stderr or "").strip().splitlines()
                tail = msg[-1][:200] if msg else f"код выхода {rc}"
                raise ModelError(f"Antigravity CLI (agy) вернул ошибку ({tail}). Убедитесь, что вы вошли в аккаунт командой `agy`.")
            return stdout.strip()

        if agent_id == "claude_cli":
            args = [
                info.exe_path,
                "-p",
                f"{system_prompt.strip()}\nRead the JSON data from stdin and return ONLY the requested JSON object.",
                "--output-format", "text",
            ]
            diag.log.info("Запуск Claude Code CLI")
            rc, stdout, stderr = _run_subprocess_cancellable(
                args, stdin_text=user_payload, cwd=tmpdir, timeout=timeout, check=check
            )
            if rc != 0 and not stdout.strip():
                raise ModelError(f"Claude CLI вернул ошибку (код {rc}).")
            return stdout.strip()

        if agent_id == "gemini_cli":
            args = [
                info.exe_path,
                "-p",
                f"{system_prompt.strip()}\nRead the JSON data from stdin and return ONLY the requested JSON object.",
            ]
            diag.log.info("Запуск Gemini CLI")
            rc, stdout, stderr = _run_subprocess_cancellable(
                args, stdin_text=user_payload, cwd=tmpdir, timeout=timeout, check=check
            )
            if rc != 0 and not stdout.strip():
                raise ModelError(f"Gemini CLI вернул ошибку (код {rc}).")
            return stdout.strip()

    raise ModelError(f"Неподдерживаемый агент: {agent_id}")
