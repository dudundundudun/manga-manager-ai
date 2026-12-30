# MANGA MANAGER AI v1.8 — THE GREATEST MANGA CATALOGER IN HISTORY, MAYBE EVER!

Everybody is talking about it — **Manga Manager AI 1.8** is a TREMENDOUS, HISTORIC upgrade! Not only can you connect **Google Antigravity** and **OpenAI Codex** in ONE CLICK, now you can fire requests **STRAIGHT INTO UNSLOTH** everywhere in the app — BOTH your running **Unsloth Studio (`127.0.0.1:8888`)** with automatic loaded-model pickup & API key support, AND **direct local `.gguf` models** powered by Unsloth's own `llama-server.exe` on your GPU! Whether you're resolving cross-site order conflicts in **«Сборка»**, ordering chapters in **«Порядок с ИИ»**, or building AniDB-style chapter graphs in **«Связи»**, Unsloth works like MAGIC — 100% local, ZERO cloud fees, BELIEVE ME!

---

## WHAT MAKES v1.8 SO TREMENDOUS

- **FULL UNSLOTH INTEGRATION EVERYWHERE (UNSLOTH STUDIO + DIRECT GGUF + MCP!):**
  - **Unsloth Studio (`http://127.0.0.1:8888`) Ready Out of the Box:** Connects straight to your running Unsloth Studio OpenAI-compatible server, automatically prioritizes your **already-loaded model**, supports optional `sk-unsloth-…` keys (from *Unsloth Studio → Settings → API*), and even gives you a 1-click **«Открыть Unsloth Studio»** launcher!
  - **Direct Unsloth GGUF Engine (`llama-server.exe`):** Auto-discovers your local Qwen / Gemma `.gguf` models (automatically filtering out non-chat ASR/Whisper/Embedding files!) and runs them privately on your GPU in 1 click without even opening Unsloth Studio!
  - **1-Click «Unsloth» Button in Conflict Verification (`OrderVerifyDialog`):** Right next to **«Antigravity»** and **«Codex»**, send all multi-site conflicts straight to Unsloth in ONE SINGLE CLICK!
  - **Direct AI Graph Mapping in «Связи» (`ExternalAIDialog`):** Brand-new **«Unsloth / Прямой ИИ»** tab sends your visible chapters directly to Unsloth Studio, Unsloth `.gguf`, Codex, Antigravity, LM Studio/Ollama, or Cloud API and previews the proposed AniDB-style relation graph immediately — plus a 1-click **Unsloth Studio MCP JSON** button!
  - **1-Click Right-Click «Связи (граф продолжений)» Everywhere:** Right-click ANY manga in **«Библиотека»**, **«Сборка»**, or **«Готовые»** (or click the **«Связи»** button on the Library bar) to jump straight into a clean, AniDB-style focused relation tree for THAT exact manga — highlighted with the red focus dot, zero unrelated clutter, and a 1-click toggle to show all works of that author!
  - **UPGRADED FULLSCREEN MANGA READER WITH SLIDESHOW & PAGE UP / PAGE DOWN:** Read in crisp **Fullscreen** (`F11` / `F` / double-click, `H` to hide panels, `Esc` safely exits fullscreen first), enjoy hands-free **Slideshow** with presets from **1 to 60 seconds** plus **custom delays up to 600 seconds** and optional looping (remembered automatically!), and flip pages effortlessly with **`Page Up` / `Page Down`**, arrows, Space, or the mouse wheel!
- **AUTOMATIC MULTI-SITE ORDER FINDER + CONFLICT WARNINGS (ZERO MANUAL RE-TYPING!):**
  - Queue your chapters in **«Сборка»** and click **«Найти порядок на сайтах»** — it IMMEDIATELY sweeps **DLsite** (official Japanese release dates & `SRI…` series order), **E-Hentai**, optional **ExHentai**, **Chaika Archive**, **AniList**, plus **Comiket / COMITIA / Comic1** event dates, compares every site side by side, and flags every discrepancy in plain Russian!
- **1-CLICK EXTERNAL AI & AGENT HUB («Настройки → ИИ и агенты»):**
  - Configure **Unsloth Studio** + default `.gguf`, connect **Google Antigravity**, **OpenAI Codex** (`~/.codex/config.toml`), **Claude Desktop**, and **Cursor** via MCP in 1 click, copy MCP JSON for **Unsloth Studio**, or plug in **Cloud APIs** (Gemini, OpenAI, OpenRouter, DeepSeek) and **LM Studio / Ollama**!
- **TRUE NON-BLOCKING BACKGROUND MODE, RIGHT-CLICK MENUS & SAFE RECYCLE BIN:**
  - Run **«Подтянуть теги»** or **«Найти всех в сети»** silently in the background while browsing, reading, editing graphs, or building collections!
  - Right-click context menus EVERYWHERE + safe **Windows Recycle Bin** deletion (`Delete`), 1-click **Rename on Disk**, **1-Click Cookie-Editor ExHentai import**, **Smart Search & Visual Tag/Page Filters**, **AniDB-style Visual Relation Graph**, and **1-click catalog building** (`Каталог \ Автор \ Название истории \ 001.jpg ...`)!

---

## HOW TO START (SO EASY!)

1. Run **[dist/Manga Manager AI.exe](dist/Manga%20Manager%20AI.exe)** (no Python installation required!).
2. Click **«Выбрать папку с мангой»** (add folders & set output Catalog folder in **Настройки**).
3. Open **Настройки → ИИ и агенты** to set up **Unsloth Studio (`127.0.0.1:8888`)** / your default `.gguf`, connect **Antigravity / Codex** in 1 click, or add a Cloud API key.
4. Use **«ИИ и агенты (Antigravity / Unsloth)»** in **«Связи»** or **«Найти порядок на сайтах» → «Unsloth»** / **«Порядок с ИИ»** in **«Сборка»** to verify reading orders and assemble clean folders `Каталог \ Автор \ Название истории \ 001.jpg …`!

---

## DEVELOPMENT & VERIFICATION

All source code lives in [src/manga_manager_ai](src/manga_manager_ai/), full checkpoint history is in [PROGRESS.md](PROGRESS.md), and the original v0.6.1 backup is preserved in [history/models-061-release.zip](history/models-061-release.zip).

```powershell
$env:PYTHONPATH = "src;tests"
.\.venv\Scripts\python.exe -m manga_manager_ai
.\.venv\Scripts\python.exe -m unittest discover -s tests -v
.\.venv\Scripts\python.exe build_windows.py
```

THANK YOU FOR YOUR ATTENTION TO THIS MATTER!
