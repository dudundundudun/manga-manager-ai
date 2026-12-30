"""Smart AI chapter ordering, conflict resolution, relation graph mapping & author-works clustering.

Supports:
1) Unsloth Studio local OpenAI-compatible server (127.0.0.1:8888, optional sk-unsloth API key)
2) Local OpenAI-compatible servers (LM Studio on :1234, Ollama on :11434 — strictly loopback 127.0.0.1)
3) Any local .gguf model via Unsloth's llama-server.exe (auto-discovered or user-chosen)
4) Direct 1-click CLI Agents (OpenAI Codex, Google Antigravity agy, Claude Code, Gemini CLI)
5) External Cloud AI APIs (Google Gemini, OpenAI, OpenRouter, DeepSeek, or custom HTTPS OpenAI-compatible API)
6) Copy/Paste & MCP bridge helpers for Antigravity, Codex, Unsloth Studio, Claude, ChatGPT
"""
from contextlib import contextmanager
from dataclasses import dataclass, field
import http.client
import json
from pathlib import Path
import secrets
import socket
import ssl
import subprocess
import tempfile
import time
from urllib.error import HTTPError, URLError
from urllib.parse import urlparse
from urllib.request import Request, urlopen

from .. import diagnostics as diag
from .agent_cli import find_unsloth_studio_app, run_cli_agent_prompt
from .local_ai import stop
from .models import ModelError, discover_paths, server_env, server_exe, weight_files
from .planner import identifier
from .scanner import quiet

UNSLOTH_DEFAULT_URL = "http://127.0.0.1:8888"

DEFAULT_ENDPOINTS = [
    ("Unsloth Studio (127.0.0.1:8888)", UNSLOTH_DEFAULT_URL),
    ("LM Studio (127.0.0.1:1234)", "http://127.0.0.1:1234"),
    ("Ollama (127.0.0.1:11434)", "http://127.0.0.1:11434"),
]

# Ready-to-use external Cloud AI presets (OpenAI-compatible chat/completions endpoints)
CLOUD_API_PRESETS = [
    {
        "id": "gemini",
        "name": "Google Gemini API",
        "base_url": "https://generativelanguage.googleapis.com/v1beta/openai",
        "default_model": "gemini-2.5-flash",
        "note": "Быстро и точно понимает японские названия додзинси (ключ в Google AI Studio)",
    },
    {
        "id": "openai",
        "name": "OpenAI (GPT / Codex)",
        "base_url": "https://api.openai.com/v1",
        "default_model": "gpt-4.1-mini",
        "note": "Официальный API OpenAI (gpt-4.1-mini, gpt-4.1, o4-mini)",
    },
    {
        "id": "openrouter",
        "name": "OpenRouter (Claude / Gemini / GPT / DeepSeek)",
        "base_url": "https://openrouter.ai/api/v1",
        "default_model": "google/gemini-2.5-flash",
        "note": "Один ключ для всех топовых моделей (Claude, Gemini, GPT, DeepSeek)",
    },
    {
        "id": "deepseek",
        "name": "DeepSeek API",
        "base_url": "https://api.deepseek.com/v1",
        "default_model": "deepseek-chat",
        "note": "Недорогой облачный API с хорошим пониманием японского и английского",
    },
    {
        "id": "custom",
        "name": "Свой OpenAI-совместимый сервер (HTTPS)",
        "base_url": "",
        "default_model": "",
        "note": "Любой внешний OpenAI-совместимый API-адрес и ключ",
    },
]

ORDER_PROMPT = (
    "You organize a user's local manga / doujinshi chapters into the correct reading order. "
    "Input is a JSON list of items with numeric ids and folder/title names (often Japanese, romaji, or English). "
    "Sort ALL given ids from first chapter to last chapter based on chapter/volume numbers, Roman numerals, "
    "Japanese markers (Zenpen/前編 < Chuhen/中編 < Kouhen/後編, base work < Zoku/続 < 2 < 3 < Final/Saishu < Extra/Omake/Bangai), "
    "and sequel/title clues. Keep every input id exactly once. "
    "Write a very short Russian explanation (1 sentence) in 'reason'. "
    "Return ONLY valid JSON: {\"title\": \"...\", \"order\": [1, 2, ...], \"reason\": \"...\"}."
)

CONFLICT_ORDER_PROMPT = (
    "You are an expert manga & Japanese doujinshi archivist verifying reading order across multiple online catalogs. "
    "Input JSON contains: (1) 'chapters' with numeric id, folder name, Japanese title, pages, language, event tag "
    "(e.g. C86, COMITIA108) and per-site findings (DLsite official dates/series positions, E-Hentai/ExHentai/Chaika upload dates, "
    "AniList relations), and (2) 'warnings' listing detected discrepancies between sites or mixed series.\n"
    "Rules:\n"
    "- Prefer OFFICIAL publication chronology (DLsite series order, DLsite release date, Comiket/COMITIA print event date, "
    "explicit sequel numbers like Part 1 < Part 2, Zenpen < Kouhen) over E-Hentai/Chaika upload dates (which often reflect late translations).\n"
    "- If the list clearly contains MULTIPLE UNRELATED stories/series of the same author, separate them into multiple objects in 'groups', "
    "each in chronological reading order. If they belong to one story/series, put them into a single group.\n"
    "- Every input id must appear at most once (keep all chapters unless clearly duplicate translations — if duplicates exist, keep them right after the main chapter and warn in 'warnings').\n"
    "- Explain in plain Russian ('summary' and 'warnings') why conflicts between sites were resolved this way, and flag compilations (Soushuuhen) or different languages.\n"
    "Return ONLY valid JSON:\n"
    "{\"summary\": \"Короткий вывод на русском\", "
    "\"warnings\": [\"Предупреждение о расхождении сайтов или дублях на русском\"], "
    "\"groups\": [{\"title\": \"Чистое название истории\", \"ids\": [1, 2, 3], \"note\": \"Короткое пояснение порядка\"}]}"
)

CLUSTER_PROMPT = (
    "You organize a user's local manga / doujinshi folders (possibly from the same author) into separate stories "
    "and put each story's chapters in reading order. "
    "Input is a JSON list of items with numeric ids and titles (may be in Japanese, romaji, or English). "
    "Group together items that belong to the SAME story/series (including sequels, parts, or translations of the same story). "
    "Do NOT merge completely unrelated stories just because the author is the same. "
    "Put each group's ids in chronological reading order. Every input id must appear at most once. "
    "For each group, give a clean 'title', the ordered 'ids' list, and a short Russian 'note' (1 sentence). "
    "Return ONLY valid JSON: {\"groups\": [{\"title\": \"...\", \"ids\": [1, 2], \"note\": \"...\"}]}."
)

RELATIONS_PROMPT = (
    "You are an expert manga & Japanese doujinshi archivist building an AniDB-style relation graph for local folders. "
    "Input JSON has 'works' (each with short id W1, W2..., folder name, title, author, pages, lang), "
    "optional 'author_hint', and optional 'existing_links'.\n"
    "Rules:\n"
    "- Link chapters of the SAME story in chronological reading order using edges with kind='sequel' (earlier -> later).\n"
    "- Never create cycles in 'sequel' edges.\n"
    "- Use kind='extra' for bonuses/omake/epilogues/fanbooks, kind='alt' for another translation/uncensored/edition "
    "of the exact same chapter, and kind='related' for spin-offs or shared universe.\n"
    "- Do NOT link completely unrelated stories just because they share an author.\n"
    "- If an item has an empty author and clearly belongs to an author seen in other items or 'author_hint', "
    "suggest it in 'author_updates' (e.g. {\"W4\": \"Author Name\"}).\n"
    "- If a numbered chapter is clearly missing between existing chapters (e.g. Ch. 1 and Ch. 3 exist, Ch. 2 is missing), "
    "you may add a placeholder in 'missing' with id 'M1', 'M2'... and link it in 'edges'.\n"
    "- Write 'summary' and edge 'note' in short plain Russian.\n"
    "Return ONLY valid JSON:\n"
    "{\"series_title\": \"...\", \"summary\": \"Короткое пояснение на русском\", "
    "\"author_updates\": {}, \"missing\": [], "
    "\"edges\": [{\"from\": \"W1\", \"to\": \"W2\", \"kind\": \"sequel\", \"note\": \"Часть 1 -> Часть 2\"}]}"
)

IDENTIFY_AUTHOR_PROMPT = (
    "You are an expert manga & Japanese doujinshi archivist. "
    "Input JSON contains 'works' (list of local folders/archives with numeric id, folder name, parsed title, "
    "current_author, pages, lang, codes) and 'known_library_authors' (sample of authors already in the user's library).\n"
    "Task: For each work, use web search (when available) to verify the exact author / circle on manga & doujinshi catalogs "
    "(E-Hentai, DLsite, MangaUpdates, MangaDex, AniList, Chaika, Melonbooks, BookWalker JP, Pixiv, etc.).\n"
    "Rules:\n"
    "- Format doujinshi authors as 'Circle (Artist)' when both are known, or 'Artist' / 'Circle' otherwise.\n"
    "- If the true author matches someone in 'known_library_authors', prefer that EXACT spelling so no duplicate is created.\n"
    "- NEVER guess or fabricate an author! If you cannot reliably verify the author, return author='' and confidence='low'.\n"
    "- Optionally include cleaned 'title' (only if current title is broken/missing), 'title_jp', 'release_date' (YYYY-MM-DD or YYYY), "
    "'source_url' (direct catalog URL where you verified it), and a short 1-sentence Russian 'reason'.\n"
    "Return ONLY valid JSON:\n"
    "{\"items\": [{\"id\": 1, \"author\": \"Circle (Artist)\", \"title\": \"\", \"title_jp\": \"\", "
    "\"release_date\": \"\", \"source_url\": \"https://...\", \"confidence\": \"high\", "
    "\"reason\": \"Найдено на ... (коротко по-русски)\"}]}"
)


@dataclass
class ProposedGroup:
    title: str
    items: list
    note: str = ""


@dataclass
class AIOrderResolution:
    groups: list[ProposedGroup]
    summary: str = ""
    warnings: list[str] = field(default_factory=list)


@dataclass
class AIIdentifiedWork:
    item: object
    author: str = ""
    matched_library: bool = False
    title: str = ""
    title_jp: str = ""
    release_date: str = ""
    source_url: str = ""
    confidence: str = "low"   # "high" | "medium" | "low"
    reason: str = ""


@dataclass
class AIEndpoint:
    mode: str        # "unsloth_studio" | "server" | "gguf" | "cloud_api" | "cli_agent"
    target: str      # loopback URL | path to .gguf | HTTPS API URL | agent_id ("codex_cli", "agy_cli", ...)
    model_name: str = ""
    api_key: str = ""
    web_search: bool = True


@dataclass
class UnslothLocalStatus:
    studio_app_path: str
    llama_server_path: str
    gguf_models: list[tuple[str, str]]
    default_gguf_path: str
    default_gguf_label: str
    studio_url: str
    studio_api_key: str
    studio_model: str

    @property
    def studio_installed(self) -> bool:
        return bool(self.studio_app_path)

    @property
    def gguf_ready(self) -> bool:
        return bool(self.llama_server_path and self.default_gguf_path)

    @property
    def preferred_mode(self) -> str:
        """Choose the most frictionless Unsloth mode for 1-click dispatch."""
        if self.studio_api_key:
            return "unsloth_studio"
        if self.gguf_ready:
            return "gguf"
        return "unsloth_studio"


def detect_unsloth_local(saved_ai: dict | None = None) -> UnslothLocalStatus:
    """Fast local filesystem check for Unsloth Studio Desktop, llama-server.exe and GGUF weights."""
    prefs = dict(saved_ai or {})
    exe = server_exe()
    llama_path = str(exe) if exe.is_file() else ""
    ggufs = discover_all_gguf()
    saved_gguf = str(prefs.get("gguf_path") or "").strip()
    if saved_gguf and Path(saved_gguf).is_file():
        default_gguf = saved_gguf
        default_label = next((cap for cap, p in ggufs if p == saved_gguf), Path(saved_gguf).stem)
    elif ggufs:
        default_label, default_gguf = ggufs[0]
    else:
        default_label, default_gguf = "", ""
    return UnslothLocalStatus(
        studio_app_path=find_unsloth_studio_app(),
        llama_server_path=llama_path,
        gguf_models=ggufs,
        default_gguf_path=default_gguf,
        default_gguf_label=default_label,
        studio_url=(prefs.get("unsloth_url") or UNSLOTH_DEFAULT_URL).strip(),
        studio_api_key=(prefs.get("unsloth_api_key") or "").strip(),
        studio_model=(prefs.get("unsloth_model") or "").strip(),
    )


def _parse_local_url(url):
    clean = (url or "").strip().rstrip("/")
    parsed = urlparse(clean)
    if parsed.scheme not in ("http", "https") or parsed.hostname not in ("127.0.0.1", "localhost", "::1"):
        raise ModelError("Для безопасности разрешены только локальные адреса (127.0.0.1 или localhost).")
    host = "127.0.0.1" if parsed.hostname == "localhost" else parsed.hostname
    port = parsed.port or (443 if parsed.scheme == "https" else 80)
    return host, port


def _normalize_cloud_base_url(url: str) -> str:
    clean = (url or "").strip().rstrip("/")
    parsed = urlparse(clean)
    if parsed.scheme != "https" or not parsed.netloc:
        raise ModelError("Укажите корректный HTTPS-адрес внешнего API (начинается с https://).")
    if clean.endswith("/chat/completions"):
        clean = clean[: -len("/chat/completions")]
    return clean


def _extract_model_ids(data: dict) -> list[str]:
    """Extract OpenAI /v1/models ids, placing already-loaded local models first (Unsloth Studio sets loaded=True)."""
    raw = data.get("data") or []
    loaded = []
    other = []
    for m in raw:
        if not isinstance(m, dict):
            continue
        mid = str(m.get("id") or "").strip()
        if not mid:
            continue
        if m.get("loaded") is True:
            loaded.append(mid)
        else:
            other.append(mid)
    return loaded + other


def probe_local_server_detailed(
    url: str = UNSLOTH_DEFAULT_URL,
    api_key: str = "",
    timeout: float = 2.5,
) -> tuple[bool, str, list[str], bool]:
    """Probe a local OpenAI-compatible server (Unsloth Studio / LM Studio / Ollama).

    Returns (ok, message, model_ids, auth_required). Loaded models appear first.
    """
    try:
        host, port = _parse_local_url(url)
    except ModelError as exc:
        return False, str(exc), [], False

    headers = {"Accept": "application/json"}
    key_str = (api_key or "").strip()
    if key_str:
        headers["Authorization"] = f"Bearer {key_str}"

    auth_required = False
    reachable = False
    conn = http.client.HTTPConnection(host, port, timeout=timeout)
    try:
        conn.request("GET", "/v1/models", headers=headers)
        resp = conn.getresponse()
        reachable = True
        body = resp.read(524288)
        if resp.status == 200:
            data = json.loads(body)
            models = _extract_model_ids(data) if isinstance(data, dict) else []
            if models:
                loaded_hint = " (загружена)" if any(
                    isinstance(m, dict) and m.get("loaded") is True for m in (data.get("data") or [])
                ) else ""
                return True, f"Подключено: {models[0][:40]}{loaded_hint} (всего моделей: {len(models)})", models, False
            return True, "Сервер отвечает, но модель ещё не загружена — загрузите модель в приложении.", [], False
        if resp.status in (401, 403):
            auth_required = True
    except (OSError, ValueError, http.client.HTTPException):
        pass
    finally:
        conn.close()

    if auth_required:
        return (
            False,
            "Unsloth Studio запущен, но нужен API-ключ. В Unsloth Studio откройте Settings → API, создайте ключ (sk-unsloth-…) и вставьте сюда.",
            [],
            True,
        )

    # Check Unsloth Studio health endpoint when /v1/models returned another status
    if reachable:
        conn = http.client.HTTPConnection(host, port, timeout=timeout)
        try:
            conn.request("GET", "/api/health", headers={"Accept": "application/json"})
            resp = conn.getresponse()
            resp.read(4096)
            if resp.status == 200:
                return True, "Unsloth Studio запущен, но список моделей пока пуст.", [], False
        except (OSError, http.client.HTTPException):
            pass
        finally:
            conn.close()

    # Fallback check for native Ollama /api/tags
    conn = http.client.HTTPConnection(host, port, timeout=timeout)
    try:
        conn.request("GET", "/api/tags", headers={"Accept": "application/json"})
        resp = conn.getresponse()
        if resp.status == 200:
            data = json.loads(resp.read(262144))
            models = [m.get("name", "") for m in data.get("models", []) if m.get("name")]
            if models:
                return True, f"Подключено (Ollama): {models[0][:38]}", models, False
            return True, "Ollama запущена, но модели не найдены.", [], False
    except (OSError, ValueError, http.client.HTTPException):
        pass
    finally:
        conn.close()

    return False, f"Сервер на {host}:{port} не отвечает. Запустите приложение и проверьте порт.", [], False


def probe_running_server(url="http://127.0.0.1:1234", timeout=2.5, api_key=""):
    """Check if Unsloth Studio / LM Studio / Ollama is running locally and return loaded model names."""
    _ok, _msg, models, _auth = probe_local_server_detailed(url, api_key=api_key, timeout=timeout)
    return models


def probe_cloud_api(base_url: str, api_key: str, timeout=8) -> tuple[bool, str, list[str]]:
    """Verify an external OpenAI-compatible HTTPS API key and return available model IDs."""
    try:
        clean_base = _normalize_cloud_base_url(base_url)
    except ModelError as exc:
        return False, str(exc), []
    key_str = (api_key or "").strip()
    if not key_str:
        return False, "Введите API-ключ для подключения к внешней модели.", []
    req = Request(
        f"{clean_base}/models",
        headers={
            "Authorization": f"Bearer {key_str}",
            "Accept": "application/json",
            "User-Agent": "MangaManagerAI/1.7",
        },
        method="GET",
    )
    try:
        with urlopen(req, timeout=timeout) as resp:
            raw = resp.read(524288).decode("utf-8", errors="replace")
            data = json.loads(raw)
            models = [m.get("id", "") for m in (data.get("data") or []) if isinstance(m, dict) and m.get("id")]
            models = [m.removeprefix("models/") for m in models]
            if models:
                return True, f"Подключено! Доступно моделей: {len(models)}", models[:60]
            return True, "Подключение к API работает!", []
    except HTTPError as exc:
        if exc.code in (401, 403):
            return False, f"API отклонил ключ (HTTP {exc.code}). Проверьте правильность API-ключа.", []
        if exc.code == 429:
            return False, "Превышен лимит запросов (HTTP 429) — ключ рабочий, но закончилась квота.", []
        return False, f"Внешний API вернул HTTP {exc.code}. Проверьте адрес и VPN.", []
    except (URLError, TimeoutError, socket.timeout, ssl.SSLError, OSError):
        return False, "Не удалось связаться с внешним API. Проверьте интернет или включите VPN.", []
    except ValueError:
        return False, "Внешний API вернул неожиданный ответ.", []


def _chat_cloud_openai(base_url: str, api_key: str, messages, *, model_name="", max_tokens=2200, timeout=90):
    clean_base = _normalize_cloud_base_url(base_url)
    key_str = (api_key or "").strip()
    if not key_str:
        raise ModelError("Не указан API-ключ для внешней облачной модели.")
    if not model_name.strip():
        raise ModelError("Укажите название модели (например: gemini-2.5-flash или gpt-4.1-mini).")
    payload = {
        "model": model_name.strip(),
        "messages": messages,
        "temperature": 0,
        "max_tokens": max_tokens,
        "stream": False,
    }
    req = Request(
        f"{clean_base}/chat/completions",
        data=json.dumps(payload, ensure_ascii=False).encode("utf-8"),
        headers={
            "Content-Type": "application/json",
            "Accept": "application/json",
            "Authorization": f"Bearer {key_str}",
            "User-Agent": "MangaManagerAI/1.7",
        },
        method="POST",
    )
    try:
        with urlopen(req, timeout=timeout) as resp:
            raw = resp.read(1048576).decode("utf-8", errors="replace")
            data = json.loads(raw)
            choices = data.get("choices") or []
            if not choices:
                raise ModelError("Внешняя нейросеть вернула пустой ответ.")
            return choices[0].get("message", {}).get("content", "")
    except HTTPError as exc:
        if exc.code in (401, 403):
            raise ModelError(f"Внешний API отклонил ключ (HTTP {exc.code}). Проверьте API-ключ в Настройках → ИИ и агенты.") from exc
        if exc.code == 429:
            raise ModelError("Внешний API ограничил частоту запросов или закончилась квота (HTTP 429).") from exc
        raise ModelError(f"Ошибка внешнего API (HTTP {exc.code}). Проверьте модель и VPN.") from exc
    except (URLError, TimeoutError, socket.timeout, ssl.SSLError, OSError) as exc:
        raise ModelError("Не удалось подключиться к внешнему API. Проверьте интернет или VPN.") from exc
    except ValueError as exc:
        raise ModelError("Внешняя нейросеть вернула некорректный JSON.") from exc


def _chat_openai(host, port, messages, *, model_name="", secret=None, max_tokens=2600, timeout=240,
                 server_label="Локальный ИИ"):
    conn = http.client.HTTPConnection(host, port, timeout=timeout)
    try:
        payload = {
            "messages": messages,
            "temperature": 0,
            "seed": 42,
            "max_tokens": max_tokens,
            "stream": False,
        }
        if model_name:
            payload["model"] = model_name
        headers = {"Content-Type": "application/json", "Accept": "application/json"}
        if secret:
            headers["Authorization"] = "Bearer " + secret
        conn.request("POST", "/v1/chat/completions", json.dumps(payload, ensure_ascii=False).encode("utf-8"), headers)
        resp = conn.getresponse()
        raw = resp.read(1048576)
        if resp.status in (401, 403):
            raise ModelError(
                f"{server_label} отклонил запрос (HTTP {resp.status}) — нужен правильный API-ключ.\n"
                "Если это Unsloth Studio, откройте в нём Settings → API, создайте ключ (sk-unsloth-…) и вставьте его в поле ключа."
            )
        if resp.status != 200:
            detail = ""
            try:
                err_obj = json.loads(raw)
                err_msg = (err_obj.get("error", {}) or {}).get("message") if isinstance(err_obj, dict) else ""
                if err_msg:
                    detail = f" ({str(err_msg)[:160]})"
            except ValueError:
                pass
            raise ModelError(f"{server_label} вернул HTTP {resp.status}{detail}. Проверьте, загружена ли модель.")
        data = json.loads(raw)
        choices = data.get("choices") or []
        if not choices:
            raise ModelError(f"{server_label} вернул пустой ответ.")
        return choices[0].get("message", {}).get("content", "")
    except (OSError, ValueError, http.client.HTTPException) as exc:
        raise ModelError(
            f"Не удалось получить ответ от {server_label}. Проверьте, запущено ли приложение и загружена ли модель."
        ) from exc
    finally:
        conn.close()


def extract_json_object(text):
    """Robustly extract the first JSON object even if the model wrapped it in markdown fences or <think>."""
    cleaned = text.strip()
    if "</think>" in cleaned:
        cleaned = cleaned.split("</think>", 1)[-1].strip()
    if cleaned.startswith("```"):
        lines = cleaned.splitlines()
        cleaned = "\n".join(line for line in lines if not line.strip().startswith("```")).strip()
    start = cleaned.find("{")
    end = cleaned.rfind("}")
    if start < 0 or end <= start:
        raise ModelError("Модель вернула ответ не в формате JSON.")
    try:
        obj = json.loads(cleaned[start:end + 1])
    except ValueError as exc:
        raise ModelError("Не удалось разобрать JSON из ответа модели.") from exc
    if not isinstance(obj, dict):
        raise ModelError("Ожидался JSON-объект от модели.")
    return obj


@contextmanager
def open_chat_session(endpoint: AIEndpoint, check=quiet):
    """Yields chat(messages) -> str for CLI agents, Cloud API, localhost server, or GGUF file."""
    if endpoint.mode == "cli_agent":
        def _cli_chat(messages):
            sys_parts = [m.get("content", "") for m in messages if m.get("role") == "system"]
            usr_parts = [m.get("content", "") for m in messages if m.get("role") != "system"]
            return run_cli_agent_prompt(
                endpoint.target,
                "\n\n".join(sys_parts),
                "\n\n".join(usr_parts),
                web_search=endpoint.web_search,
                check=check,
            )
        yield _cli_chat
        return

    if endpoint.mode == "cloud_api":
        clean_base = _normalize_cloud_base_url(endpoint.target)
        diag.log.info("Подключение к внешнему облачному API | model=%s", endpoint.model_name)
        yield lambda messages: _chat_cloud_openai(
            clean_base, endpoint.api_key, messages, model_name=endpoint.model_name
        )
        return

    if endpoint.mode == "unsloth_studio":
        target_url = (endpoint.target or UNSLOTH_DEFAULT_URL).strip()
        host, port = _parse_local_url(target_url)
        key_str = (endpoint.api_key or "").strip()
        model_name = (endpoint.model_name or "").strip()
        if not model_name:
            ok, msg, models, auth_req = probe_local_server_detailed(target_url, api_key=key_str)
            if auth_req:
                raise ModelError(msg)
            if not ok or not models:
                raise ModelError(
                    f"Unsloth Studio на {target_url} не отвечает или в нём не загружена модель.\n"
                    "Запустите Unsloth Studio (и загрузите модель / укажите API-ключ из Settings → API) "
                    "либо выберите режим «Unsloth — локальный файл .gguf»."
                )
            model_name = models[0]
        diag.log.info("Подключение к Unsloth Studio | port=%d model=%s", port, model_name)
        yield lambda messages: _chat_openai(
            host, port, messages,
            model_name=model_name,
            secret=key_str or None,
            server_label="Unsloth Studio",
        )
        return

    if endpoint.mode == "server":
        host, port = _parse_local_url(endpoint.target)
        key_str = (endpoint.api_key or "").strip()
        model_name = (endpoint.model_name or "").strip()
        if not model_name:
            ok, msg, models, auth_req = probe_local_server_detailed(endpoint.target, api_key=key_str)
            if auth_req:
                raise ModelError(msg)
            if not ok or not models:
                raise ModelError(
                    f"Сервер на {endpoint.target} не отвечает или в нём не загружена модель.\n"
                    "Запустите Unsloth Studio / LM Studio / Ollama (и загрузите модель) либо выберите файл .gguf."
                )
            model_name = models[0]
        diag.log.info("Подключение к локальному серверу ИИ | port=%d", port)
        yield lambda messages: _chat_openai(
            host, port, messages,
            model_name=model_name,
            secret=key_str or None,
        )
        return

    # Mode: "gguf" -> launch private temporary llama-server for ANY valid .gguf (including split shards)
    path = Path(endpoint.target)
    if not endpoint.target or not path.is_absolute() or path.suffix.lower() != ".gguf":
        raise ModelError("Выберите локальный файл модели .gguf.")
    parts = weight_files(path)
    for idx, part in enumerate(parts, 1):
        if not part.is_file():
            raise ModelError(f"Не найден файл модели {idx} из {len(parts)}.")
        with part.open("rb") as f:
            if f.read(4) != b"GGUF":
                raise ModelError(f"Файл {part.name} не является корректным GGUF.")
    exe = server_exe()
    if not exe.is_file():
        raise ModelError(
            "Не найден локальный движок llama-server.exe.\n"
            "Запустите модель в LM Studio / Ollama или выберите внешний ИИ (Antigravity / облачный API)."
        )
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    secret = secrets.token_hex(24)
    with tempfile.TemporaryDirectory(prefix="mma-ai-") as folder:
        keyfile = Path(folder) / "session.key"
        keyfile.write_text(secret + "\n", encoding="ascii")
        args = [
            str(exe), "-m", str(parts[0]), "--host", "127.0.0.1", "--port", str(port),
            "--api-key-file", str(keyfile), "--offline", "--no-webui", "--log-disable",
            "-c", "8192", "-np", "1", "--fit", "on", "--fit-target", "1536",
            "--reasoning", "off", "-b", "512", "-ub", "256",
        ]
        diag.log.info("Запуск локального GGUF для группировки | parts=%d", len(parts))
        proc = subprocess.Popen(
            args, cwd=folder, env=server_env(),
            stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
        )
        try:
            deadline = time.monotonic() + 180
            while time.monotonic() < deadline:
                check()
                if proc.poll() is not None:
                    raise ModelError("Не удалось загрузить файл GGUF. Проверьте свободную видеопамять.")
                conn = http.client.HTTPConnection("127.0.0.1", port, timeout=1)
                try:
                    conn.request("GET", "/health", headers={"Authorization": "Bearer " + secret})
                    if conn.getresponse().status == 200:
                        break
                except (OSError, http.client.HTTPException):
                    pass
                finally:
                    conn.close()
                time.sleep(0.25)
            else:
                raise ModelError("Истекло время запуска модели GGUF.")
            yield lambda messages: _chat_openai(
                "127.0.0.1", port, messages, secret=secret, server_label="Unsloth (GGUF)"
            )
        finally:
            stop(proc)


def _item_brief(idx, item):
    name = Path(item.path).stem if item.is_archive else Path(item.path).name
    return {
        "id": idx,
        "name": name[:220],
        "title": (item.title or "")[:180],
        "pages": len(item.pages),
        "lang": item.lang or "",
    }


def order_chapters_with_ai(items, endpoint: AIEndpoint, store=None, progress=quiet, check=quiet):
    """Order an already-chosen list of chapters cleanly using local or cloud AI (no TOC required)."""
    if len(items) < 2:
        return ProposedGroup(items[0].title if items else "", list(items), "Всего одна глава")
    briefs = [_item_brief(i, it) for i, it in enumerate(items, 1)]
    cache_key = "ai_order/" + identifier(endpoint.mode, endpoint.target, endpoint.model_name, briefs)
    cached = store.get(cache_key) if store else None
    if isinstance(cached, dict) and isinstance(cached.get("order"), list):
        data = cached
    else:
        progress(0, 1, "Подключение к ИИ…")
        with open_chat_session(endpoint, check=check) as chat:
            check()
            progress(0, 1, "ИИ анализирует порядок глав…")
            raw = chat([
                {"role": "system", "content": ORDER_PROMPT},
                {"role": "user", "content": json.dumps({"chapters": briefs}, ensure_ascii=False)},
            ])
        data = extract_json_object(raw)
        if store:
            store.set(cache_key, data)
    progress(1, 1, "Готово")

    by_id = {i: it for i, it in enumerate(items, 1)}
    ordered = []
    seen = set()
    for raw_id in data.get("order", []):
        try:
            num = int(raw_id)
        except (TypeError, ValueError):
            continue
        if num in by_id and num not in seen:
            seen.add(num)
            ordered.append(by_id[num])
    for i, it in by_id.items():
        if i not in seen:
            ordered.append(it)
    return ProposedGroup(
        title=str(data.get("title") or items[0].title or "").strip(),
        items=ordered,
        note=str(data.get("reason") or "Порядок предложен ИИ").strip(),
    )


def _parse_order_resolution_dict(data: dict, items: list, id_map: dict) -> AIOrderResolution:
    """Convert AI JSON dict (either {groups:[...]} or {order:[...]}) into AIOrderResolution."""
    by_uid = {it.uid: it for it in items}
    lookup = dict(id_map)
    for idx, it in enumerate(items, 1):
        lookup.setdefault(str(idx), it.uid)
        lookup.setdefault(f"W{idx}", it.uid)
        lookup[it.uid] = it.uid
        lookup[Path(it.path).name] = it.uid

    def _resolve(tok):
        if tok is None:
            return None
        s = str(tok).strip()
        uid = lookup.get(s)
        return by_uid.get(uid) if uid else None

    groups = []
    used_uids = set()

    if isinstance(data.get("groups"), list) and data["groups"]:
        for entry in data["groups"]:
            if not isinstance(entry, dict):
                continue
            members = []
            for raw_id in entry.get("ids") or entry.get("order") or []:
                it = _resolve(raw_id)
                if it and it.uid not in used_uids:
                    used_uids.add(it.uid)
                    members.append(it)
            if members:
                groups.append(ProposedGroup(
                    title=str(entry.get("title") or members[0].title or "").strip(),
                    items=members,
                    note=str(entry.get("note") or entry.get("reason") or "").strip(),
                ))
    elif isinstance(data.get("order"), list) and data["order"]:
        members = []
        for raw_id in data["order"]:
            it = _resolve(raw_id)
            if it and it.uid not in used_uids:
                used_uids.add(it.uid)
                members.append(it)
        for it in items:
            if it.uid not in used_uids:
                used_uids.add(it.uid)
                members.append(it)
        if members:
            groups.append(ProposedGroup(
                title=str(data.get("title") or data.get("series_title") or members[0].title or "").strip(),
                items=members,
                note=str(data.get("reason") or data.get("summary") or "").strip(),
            ))

    if not groups:
        raise ModelError("ИИ не вернул ни одной группы или порядка глав.")

    warnings = [str(w).strip() for w in (data.get("warnings") or []) if str(w).strip()]
    summary = str(data.get("summary") or data.get("reason") or "").strip()
    return AIOrderResolution(groups=groups, summary=summary, warnings=warnings)


def resolve_order_with_ai(items, site_report, endpoint: AIEndpoint, store=None,
                          progress=quiet, check=quiet) -> AIOrderResolution:
    """Use Local AI or External Cloud API to verify reading order & resolve cross-site conflicts."""
    if len(items) < 2:
        g = ProposedGroup(items[0].title if items else "", list(items), "Всего одна глава")
        return AIOrderResolution([g], summary="Всего одна глава.")

    if site_report is not None:
        payload = site_report.to_ai_payload()
        id_map = {str(ch["id"]): ch["uid"] for ch in payload.get("chapters", [])}
    else:
        briefs = [_item_brief(i, it) for i, it in enumerate(items, 1)]
        payload = {"chapters": briefs, "warnings": [], "source_orders": []}
        id_map = {str(i): it.uid for i, it in enumerate(items, 1)}

    cache_key = "ai_resolve/" + identifier(endpoint.mode, endpoint.target, endpoint.model_name, payload)
    cached = store.get(cache_key) if store else None
    if isinstance(cached, dict) and (cached.get("groups") or cached.get("order")):
        data = cached
    else:
        who_map = {
            "unsloth_studio": "Unsloth Studio",
            "gguf": "Unsloth (локальный GGUF)",
            "cloud_api": "внешнему API",
            "cli_agent": {
                "codex_cli": "OpenAI Codex (с проверкой в сети)",
                "agy_cli": "Google Antigravity (agy CLI)",
                "claude_cli": "Claude Code CLI",
                "gemini_cli": "Gemini CLI",
            }.get(endpoint.target, "внешнему агенту"),
        }
        label_who = who_map.get(endpoint.mode, "локальному ИИ")
        progress(0, 1, f"Запуск: {label_who}…")
        with open_chat_session(endpoint, check=check) as chat:
            check()
            progress(0, 1, f"{label_who}: сверка порядка и расхождений сайтов…")
            raw = chat([
                {"role": "system", "content": CONFLICT_ORDER_PROMPT},
                {"role": "user", "content": json.dumps(payload, ensure_ascii=False)},
            ])
        data = extract_json_object(raw)
        if store:
            store.set(cache_key, data)
    progress(1, 1, "Готово")
    return _parse_order_resolution_dict(data, items, id_map)


def build_order_audit_external_prompt(items, site_report=None, author_hint="") -> tuple[str, dict[str, str]]:
    """Build a crisp prompt for Antigravity / Codex / ChatGPT / Claude with multi-site evidence & conflicts."""
    if site_report is not None:
        payload = site_report.to_ai_payload()
        short_map = {}
        for ch in payload.get("chapters", []):
            code = f"W{ch['id']}"
            short_map[code] = ch["uid"]
            short_map[str(ch["id"])] = ch["uid"]
            ch["id"] = code
    else:
        short_map = {}
        chapters = []
        for idx, it in enumerate(items, 1):
            code = f"W{idx}"
            short_map[code] = it.uid
            short_map[str(idx)] = it.uid
            chapters.append({
                "id": code,
                "folder": Path(it.path).name,
                "title": it.title or "",
                "author": it.author or "",
                "lang": it.lang or "",
                "pages": len(it.pages),
            })
        payload = {"author_hint": author_hint, "warnings": [], "chapters": chapters}

    prompt = (
        "Помоги проверить и расставить правильный хронологический порядок чтения для глав из моей «Сборки» в Manga Manager AI.\n"
        "Ниже — список глав и то, что программа уже автоматически нашла на сайтах (DLsite, E-Hentai, Chaika, даты Comiket/COMITIA), "
        "а также найденные расхождения между сайтами.\n"
        "Пожалуйста:\n"
        "1. Проверь по официальным каталогам (DLsite, Rakuten Kobo JP, Melonbooks, DoujinLabo, MangaUpdates), какой порядок действительно правильный.\n"
        "2. Если среди папок смешаны РАЗНЫЕ отдельные истории одного автора — раздели их на разные группы в массиве groups.\n"
        "3. Предупреди в warnings, если на каких-то сайтах были ошибки, перепутаны даты загрузки или есть дубликаты / сборники (Soushuuhen).\n\n"
        "Верни ТОЛЬКО JSON вот такого формата (или отправь его напрямую через MCP-инструмент propose_builder_order):\n"
        "```json\n"
        "{\n"
        '  "summary": "Короткий вывод на русском, откуда взят правильный порядок",\n'
        '  "warnings": ["На E-Hentai дата загрузки была позже, верный порядок по DLsite/COMITIA..."],\n'
        '  "groups": [\n'
        '    {"title": "Название серии 1", "ids": ["W2", "W1"], "note": "COMITIA108 -> C86"}\n'
        '  ]\n'
        "}\n"
        "```\n\n"
        "Данные Сборки и сверки сайтов:\n"
        + json.dumps(payload, ensure_ascii=False, indent=2)
    )
    return prompt, short_map


def parse_order_audit_reply(raw_text: str, items: list, short_map: dict | None = None) -> AIOrderResolution:
    """Parse JSON returned by Antigravity / Codex / ChatGPT / Claude for Builder order verification."""
    data = extract_json_object(raw_text)
    return _parse_order_resolution_dict(data, items, short_map or {})


def cluster_author_works_with_ai(items, endpoint: AIEndpoint, store=None, progress=quiet, check=quiet):
    """Group messy folders of an author into separate ordered stories (no TOC required)."""
    if not items:
        return []
    working = list(items[:60])
    briefs = [_item_brief(i, it) for i, it in enumerate(working, 1)]
    cache_key = "ai_cluster/" + identifier(endpoint.mode, endpoint.target, endpoint.model_name, briefs)
    cached = store.get(cache_key) if store else None
    if isinstance(cached, dict) and isinstance(cached.get("groups"), list):
        data = cached
    else:
        progress(0, 1, "Подключение к ИИ…")
        with open_chat_session(endpoint, check=check) as chat:
            check()
            progress(0, 1, "ИИ разбирает работы по историям…")
            raw = chat([
                {"role": "system", "content": CLUSTER_PROMPT},
                {"role": "user", "content": json.dumps({"works": briefs}, ensure_ascii=False)},
            ])
        data = extract_json_object(raw)
        if store:
            store.set(cache_key, data)
    progress(1, 1, "Готово")

    by_id = {i: it for i, it in enumerate(working, 1)}
    used = set()
    groups = []
    for entry in data.get("groups", []):
        if not isinstance(entry, dict):
            continue
        members = []
        for raw_id in entry.get("ids", []):
            try:
                num = int(raw_id)
            except (TypeError, ValueError):
                continue
            if num in by_id and num not in used:
                used.add(num)
                members.append(by_id[num])
        if members:
            groups.append(ProposedGroup(
                title=str(entry.get("title") or members[0].title).strip(),
                items=members,
                note=str(entry.get("note") or "").strip(),
            ))
    groups.sort(key=lambda g: -len(g.items))
    return groups


def propose_relations_with_ai(
    items,
    existing_edges,
    endpoint: AIEndpoint,
    *,
    author_label: str = "",
    store=None,
    progress=quiet,
    check=quiet,
    source_label: str = "",
):
    """Build an AniDB-style ExternalProposal directly via Unsloth, local AI, CLI agent, or Cloud API."""
    from .relations import parse_external_ai_reply

    working = list(items[:60])
    if len(working) < 2:
        raise ModelError("На графе меньше двух папок — связывать нечего.")

    short_map = {}
    works = []
    for idx, it in enumerate(working, 1):
        code = f"W{idx}"
        short_map[code] = it.uid
        works.append({
            "id": code,
            "folder": Path(it.path).name,
            "title": (it.title or "")[:180],
            "author": it.author or "",
            "pages": len(it.pages),
            "lang": it.lang or "",
        })
    uid_to_short = {uid: code for code, uid in short_map.items()}
    known = [
        {"from": uid_to_short[e.src], "to": uid_to_short[e.dst], "kind": e.kind}
        for e in (existing_edges or ())
        if e.src in uid_to_short and e.dst in uid_to_short and getattr(e, "origin", "") != "auto"
    ]
    payload = {"works": works}
    if author_label:
        payload["author_hint"] = author_label
    if known:
        payload["existing_links"] = known

    who_map = {
        "unsloth_studio": "Unsloth Studio",
        "gguf": "Unsloth (GGUF)",
        "cloud_api": "Облачный API",
        "server": "Локальный сервер",
        "cli_agent": {
            "codex_cli": "OpenAI Codex",
            "agy_cli": "Google Antigravity",
            "claude_cli": "Claude Code",
            "gemini_cli": "Gemini CLI",
        }.get(endpoint.target, "Внешний агент"),
    }
    label_who = source_label or who_map.get(endpoint.mode, "ИИ")

    cache_key = "ai_relations/" + identifier(endpoint.mode, endpoint.target, endpoint.model_name, payload)
    cached = store.get(cache_key) if store else None
    if isinstance(cached, dict) and (cached.get("edges") or cached.get("author_updates") or cached.get("missing")):
        data = cached
    else:
        progress(0, 1, f"Подключение: {label_who}…")
        with open_chat_session(endpoint, check=check) as chat:
            check()
            progress(0, 1, f"{label_who} анализирует связи ({len(working)} папок)…")
            raw = chat([
                {"role": "system", "content": RELATIONS_PROMPT},
                {"role": "user", "content": json.dumps(payload, ensure_ascii=False)},
            ])
        data = extract_json_object(raw)
        if store:
            store.set(cache_key, data)
    progress(1, 1, "Готово")
    try:
        return parse_external_ai_reply(
            json.dumps(data, ensure_ascii=False), working, short_map, source=label_who
        )
    except ValueError as exc:
        raise ModelError(str(exc)) from exc


def identify_authors_with_ai(
    items,
    existing_author_map: dict[str, str],
    endpoint: AIEndpoint,
    *,
    store=None,
    progress=quiet,
    check=quiet,
) -> list[AIIdentifiedWork]:
    """Use an AI agent (with web search when supported) to identify author & metadata for items."""
    from .authors import match_existing_author
    from .parser import canonical_author_key, key as norm_key

    working = list(items)[:20]
    if not working:
        return []
    author_map = dict(existing_author_map or {})
    # Keep library author hint compact (prioritize authors that share any token with target folder names)
    hint_words = set()
    for it in working:
        for tok in norm_key(f"{Path(it.path).name} {it.title}").split():
            if len(tok) >= 3:
                hint_words.add(tok)
    all_known = sorted(set(author_map.values()))
    prioritized = [a for a in all_known if any(w in norm_key(a) for w in hint_words)]
    remaining = [a for a in all_known if a not in prioritized]
    known_sample = (prioritized + remaining)[:120]

    payload = {
        "works": [
            {
                "id": idx,
                "folder": Path(it.path).name,
                "title": it.title,
                "current_author": it.author,
                "pages": len(it.pages),
                "lang": it.lang,
                "codes": list(it.parsed.codes),
            }
            for idx, it in enumerate(working, 1)
        ],
        "known_library_authors": known_sample,
    }

    who_map = {
        "unsloth_studio": "Unsloth Studio",
        "gguf": "Unsloth (GGUF)",
        "cloud_api": "Облачный API",
        "server": "Локальный сервер",
        "cli_agent": {
            "codex_cli": "OpenAI Codex",
            "agy_cli": "Google Antigravity",
            "claude_cli": "Claude Code",
            "gemini_cli": "Gemini CLI",
        }.get(endpoint.target, "Внешний агент"),
    }
    label_who = who_map.get(endpoint.mode, "ИИ")

    progress(0, 1, f"Подключение: {label_who}…")
    with open_chat_session(endpoint, check=check) as chat:
        check()
        progress(0, 1, f"{label_who} ищет авторов ({len(working)} папок)…")
        raw = chat([
            {"role": "system", "content": IDENTIFY_AUTHOR_PROMPT},
            {"role": "user", "content": json.dumps(payload, ensure_ascii=False)},
        ])
    data = extract_json_object(raw)
    by_id = {}
    for entry in data.get("items") or []:
        if isinstance(entry, dict) and isinstance(entry.get("id"), int):
            by_id[entry["id"]] = entry

    results = []
    for idx, it in enumerate(working, 1):
        rec = by_id.get(idx) or {}
        raw_author = str(rec.get("author") or "").strip()
        matched_author = match_existing_author(raw_author, author_map) if raw_author else ""
        matched_lib = bool(matched_author and canonical_author_key(matched_author) in author_map)
        conf = str(rec.get("confidence") or "low").strip().lower()
        if conf not in ("high", "medium", "low"):
            conf = "medium" if matched_author else "low"
        url = str(rec.get("source_url") or "").strip()
        if url and not url.lower().startswith(("http://", "https://")):
            url = ""
        results.append(AIIdentifiedWork(
            item=it,
            author=matched_author,
            matched_library=matched_lib,
            title=str(rec.get("title") or "").strip(),
            title_jp=str(rec.get("title_jp") or "").strip(),
            release_date=str(rec.get("release_date") or "").strip()[:16],
            source_url=url[:500],
            confidence=conf,
            reason=str(rec.get("reason") or "").strip()[:300],
        ))
    progress(1, 1, "Готово")
    return results


def discover_all_gguf():
    """Return discovered GGUF models (profile presets + any extra GGUF files in known folders)."""
    from .models import PROFILES, model_files
    found = []
    seen = set()
    preset_paths = discover_paths()
    for key, profile in PROFILES.items():
        if key in preset_paths and not profile.ollama:
            p = preset_paths[key]
            seen.add(p)
            found.append((f"{profile.name} ({profile.purpose})", p))
    for file in model_files():
        try:
            parts = weight_files(file)
        except ModelError:
            continue
        if file != parts[0] or not all(p.is_file() for p in parts):
            continue
        s = str(file)
        if s not in seen:
            seen.add(s)
            found.append((file.stem, s))
    return found
