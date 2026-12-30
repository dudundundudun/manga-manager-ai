"""Auto-detection & 1-click MCP configuration for Antigravity, Codex, Claude Desktop, and Cursor.

Reads/writes only the official local MCP config files for the user's installed AI clients,
updating strictly the 'manga-manager-ai' entry while preserving all other settings intact.
"""
from dataclasses import dataclass
import json
import os
from pathlib import Path
import re
import sys

SERVER_KEY = "manga-manager-ai"


@dataclass
class MCPClientStatus:
    id: str
    name: str
    kind: str            # "json" | "toml"
    config_path: Path
    installed: bool
    connected: bool
    note: str = ""


def mcp_server_entry() -> dict:
    """Return the exact command/args/env dict to launch Manga Manager AI's MCP server."""
    candidates = []
    if getattr(sys, "frozen", False):
        candidates.append(Path(sys.executable).resolve().with_name("manga-manager-mcp.exe"))
    else:
        candidates.append(Path(__file__).resolve().parents[3] / "dist" / "manga-manager-mcp.exe")
    mcp_exe = next((p for p in candidates if p.is_file()), None)
    if mcp_exe is not None:
        return {"command": str(mcp_exe), "args": []}
    src_dir = str(Path(__file__).resolve().parents[2])
    return {
        "command": str(Path(sys.executable).resolve()),
        "args": ["-m", "manga_manager_ai", "--mcp"],
        "env": {"PYTHONPATH": src_dir},
    }


def build_json_mcp_snippet() -> str:
    return json.dumps({"mcpServers": {SERVER_KEY: mcp_server_entry()}}, ensure_ascii=False, indent=2)


def _toml_escape(value: str) -> str:
    return '"' + value.replace("\\", "\\\\").replace('"', '\\"') + '"'


def build_codex_toml_snippet() -> str:
    entry = mcp_server_entry()
    args_str = ", ".join(_toml_escape(a) for a in entry.get("args", []))
    lines = [
        f'[mcp_servers."{SERVER_KEY}"]',
        f'command = {_toml_escape(entry["command"])}',
        f'args = [{args_str}]',
    ]
    env = entry.get("env") or {}
    if env:
        env_pairs = ", ".join(f'{k} = {_toml_escape(v)}' for k, v in env.items())
        lines.append(f'env = {{ {env_pairs} }}')
    return "\n".join(lines)


def _default_client_specs(home: Path | None = None, appdata: Path | None = None):
    user_home = Path(home) if home else Path.home()
    roaming = Path(appdata) if appdata else Path(os.environ.get("APPDATA") or (user_home / "AppData" / "Roaming"))

    # Antigravity stores mcp_config.json under ~/.gemini/config/ (or ~/.gemini/antigravity/)
    agy_cfg = user_home / ".gemini" / "config" / "mcp_config.json"
    agy_alt = user_home / ".gemini" / "antigravity" / "mcp_config.json"
    if not agy_cfg.exists() and agy_alt.exists():
        agy_cfg = agy_alt

    return [
        (
            "antigravity",
            "Google Antigravity",
            "json",
            agy_cfg,
            user_home / ".gemini",
            "Прямая работа с вашей библиотекой, графом «Связи» и очередью «Сборка»",
        ),
        (
            "codex",
            "OpenAI Codex",
            "toml",
            user_home / ".codex" / "config.toml",
            user_home / ".codex",
            "Подключение через ~/.codex/config.toml (Codex CLI / приложение Codex)",
        ),
        (
            "claude",
            "Claude Desktop",
            "json",
            roaming / "Claude" / "claude_desktop_config.json",
            roaming / "Claude",
            "Настольное приложение Claude (Anthropic)",
        ),
        (
            "cursor",
            "Cursor",
            "json",
            user_home / ".cursor" / "mcp.json",
            user_home / ".cursor",
            "Редактор Cursor с ИИ-агентом",
        ),
    ]


def _is_json_connected(path: Path) -> bool:
    if not path.is_file():
        return False
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return False
    servers = data.get("mcpServers") if isinstance(data, dict) else None
    return isinstance(servers, dict) and SERVER_KEY in servers


_TOML_SECTION_RE = re.compile(
    rf'(?ms)^\[mcp_servers\.(?:{re.escape(SERVER_KEY)}|"{re.escape(SERVER_KEY)}")\]\s*\n.*?(?=^\[|\Z)'
)


def _is_toml_connected(path: Path) -> bool:
    if not path.is_file():
        return False
    try:
        text = path.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return False
    return bool(_TOML_SECTION_RE.search(text))


def detect_mcp_clients(home: Path | None = None, appdata: Path | None = None) -> list[MCPClientStatus]:
    """Inspect known external AI agent configs and return installation & connection status."""
    out = []
    for cid, name, kind, cfg_path, parent_marker, note in _default_client_specs(home, appdata):
        installed = cfg_path.is_file() or parent_marker.is_dir()
        connected = _is_json_connected(cfg_path) if kind == "json" else _is_toml_connected(cfg_path)
        out.append(MCPClientStatus(
            id=cid,
            name=name,
            kind=kind,
            config_path=cfg_path,
            installed=installed,
            connected=connected,
            note=note,
        ))
    return out


def connect_mcp_client(client_id: str, home: Path | None = None, appdata: Path | None = None) -> MCPClientStatus:
    """Safely register (or update) manga-manager-ai in the chosen client's MCP config file."""
    clients = {c.id: c for c in detect_mcp_clients(home, appdata)}
    if client_id not in clients:
        raise ValueError(f"Неизвестный клиент MCP: {client_id}")
    st = clients[client_id]
    cfg_path = st.config_path
    cfg_path.parent.mkdir(parents=True, exist_ok=True)

    if st.kind == "json":
        data = {}
        if cfg_path.is_file():
            raw = cfg_path.read_text(encoding="utf-8").strip()
            if raw:
                try:
                    parsed = json.loads(raw)
                except ValueError as exc:
                    raise ValueError(
                        f"Файл конфигурации {cfg_path.name} повреждён (неверный JSON). "
                        "Скопируйте конфиг вручную."
                    ) from exc
                if isinstance(parsed, dict):
                    data = parsed
        servers = data.setdefault("mcpServers", {})
        if not isinstance(servers, dict):
            raise ValueError(f"В файле {cfg_path.name} поле mcpServers имеет неожиданный формат.")
        servers[SERVER_KEY] = mcp_server_entry()
        cfg_path.write_text(json.dumps(data, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    else:
        snippet = build_codex_toml_snippet()
        existing = cfg_path.read_text(encoding="utf-8") if cfg_path.is_file() else ""
        if _TOML_SECTION_RE.search(existing):
            updated = _TOML_SECTION_RE.sub(snippet + "\n", existing, count=1)
        else:
            sep = "\n\n" if existing.strip() else ""
            updated = existing.rstrip() + sep + snippet + "\n"
        cfg_path.write_text(updated, encoding="utf-8")

    return MCPClientStatus(
        id=st.id,
        name=st.name,
        kind=st.kind,
        config_path=cfg_path,
        installed=True,
        connected=True,
        note=st.note,
    )
