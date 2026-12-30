# MANGA MANAGER AI v1.8.0 (C++20 + Qt 6) — THE GREATEST, FASTEST MANGA MANAGER IN HISTORY, MAYBE EVER!

Everybody is talking about it, folks — we took **Manga Manager AI** and rebuilt the ENTIRE THING from the ground up in **pure, blazing-fast Native C++20 + Qt 6.8.3** for Windows x64! **ZERO Python. ZERO PyInstaller. ZERO bloat.** People said it couldn't be done — **107 out of 107 migration checkpoints COMPLETED**, **105 out of 105 CTest suites PASSING**, **ZERO compiler warnings (`/W4`)**, and speeds so HUGE your jaw will hit the floor, BELIEVE ME!

> **Looking for the original Python 1.8.0 version?** We didn't lose a SINGLE LINE — the complete original Python 1.8.0 codebase is safely archived forever on branch **[`archive/python-1.8.0`](https://github.com/dudundundudun/manga-manager-ai/tree/archive/python-1.8.0)** and tag **[`v1.8.0-python`](https://github.com/dudundundudun/manga-manager-ai/releases/tag/v1.8.0-python)**! And your SQLite profile (`user_version = 1`) is **100% compatible in BOTH directions**!

---

## TREMENDOUS BENCHMARKS — TOTAL DOMINATION OVER PYTHON 1.8.0

Measured head-to-head on identical **50,000 synthetic PNGs**, **10,000 works**, and a **100-page CBZ** (Windows 11 Pro x64, Ryzen 5 7600, NVMe SSD — full report in [`docs/BENCHMARK.md`](docs/BENCHMARK.md)):

| Benchmark | Python 1.8.0 | Native C++20 + Qt 6.8.3 | Result |
| --- | ---: | ---: | --- |
| **50,000 PNGs · 1st Scan + SQLite Save** | 42.81 s / 107.4 MiB | **10.31 s / 39.8 MiB** | **4.15× FASTER, 2.70× LESS RAM** |
| **50,000 PNGs · 2nd Cached Scan** | 6.23 s / 203.1 MiB | **2.12 s / 58.1 MiB** | **2.94× FASTER, 3.49× LESS RAM** |
| **10,000-Work Search (FTS5 Trigram)** | 238.72 ms | **1.79 ms** | **133× FASTER (100% PARITY!)** |
| **100-Page CBZ · Open First Page** | 54.71 ms | **6.24 ms** (1 ZIP open!) | **8.77× FASTER** |
| **Cold GUI Startup (`--preview --self-test`)** | 1,945.1 ms | **583.9 ms** | **3.33× FASTER** |
| **Native MCP Server Startup (`manga-manager-mcp.exe`)** | 625.7 ms (10.9 MiB) | **25.0 ms (0.6 MiB)** | **25× FASTER!** |
| **Autonomous Windows x64 Package** | 57.7 MiB (PyInstaller) | **36.15 MiB** (38 files) | **37% SMALLER, ZERO PYTHON!** |

---

## HUGE FEATURES — EVERYTHING YOU NEED AND MORE!

### Core Library, Reader & Safe Builder (Stages A–H + Post-Release Upgrades)
- **4-Tab Native Qt 6 Desktop Shell:** **Библиотека** (Library), **Связи** (AniDB-style vertical relation graph with drag-to-link arrows), **Сборка** (Builder queue with Auto-Assemble & Explorer Drag & Drop), and **Готовые** (Published catalog with direct reading, rollback, and separate backup cleanup).
- **TREMENDOUS Expanded Manga Cards:** Wide, crystal-clear 6-line wrapped titles (~190–200 chars, zero half-cut lines!), dedicated **chapter / volume pills** (`Гл. 1-24`, `Т.2 · Гл. 10-18`) right on the cover, release dates on the card subtitle, and full HTML-safe tooltips showing the exact folder/archive filename and confirming Japanese store!
- **Japanese Retail Store Chronology Engine (THE BEST IN HISTORY!):** Automatically prioritizes official Japanese retail stores (**DLsite & DLsite Books**, **BookWalker JP** + series pages, **Rakuten Kobo JP** + series pages, **DoujinLabo / FANZA**, **Melonbooks**) — checking BOTH when each release appeared on the store AND the official series order on the store's website — so fan upload dates NEVER override true Japanese chronology! Runs **quietly in the background** (toggleable in Settings, strictly OFF in Offline mode), plus a **1-click «Выстроить хронологию»** button and **«Сверка…»** table right on any author in «Библиотека» — NO need to send anything to «Сборка» first!
- **Lightning-Fast Search & Organization:** SQLite **FTS5** full-text search, **637 Russian-to-English tag synonyms**, chronological **«Хронология (по выходу)»** sorting, removable filter chips, **6 Smart Shelves**, **Version Stacks**, **Order Center**, exact byte-verified duplicate cleanup to Windows **Recycle Bin**, Japanese ↔ Romaji author alias detection, and visual `dHash`/`pHash` edition matching.
- **Next-Level Manga Reader:** Fullscreen (`F11` / `F`), Slideshow (up to 600 s), **2-page RTL Spread** (respecting cover & wide spreads), **Vertical Webtoon Strip** (lazy loaded), `Ctrl+Wheel` Zoom, reversible auto-crop, persistent bookmarks, favorites, and `PageDigest`-resilient progress that survives rebuilds!
- **Unified Smart Assistant & 1-Click MCP:** 3 crystal-clear privacy modes (**Авто** / **Только офлайн на этом ПК** / **Облачный ИИ по ключу** with explicit consent), 1-click native MCP setup for **Google Antigravity**, **OpenAI Codex**, **Claude Desktop**, **Cursor**, and **Unsloth Studio** (`manga-manager-mcp.exe` links ONLY `Qt6Core.dll` and `Qt6Sql.dll` — ZERO GUI overhead!), plus automatic staged `-new.exe` updates when an AI client is running!

### Optional Addons — Off by Default, Zero Interference (Stages I–L)
- **Stage I · Harvester & Miko Studio Integration (`docs/INTEGRATIONS.md`):** Opt-in download folder monitor (`ExManga Harvester Studio 2.3.0` / `Manga Harvester 1.2.0`), trusted JSON v1 completion signals, isolated working copies (`map.json` + SHA-256), Miko editor launch & verified translation return.
- **Stage J · Local Vision & Pluggable «Умное зрение» (ONNX / DirectML):** Local Unsloth Vision (`gguf + mmproj`) cover/colophon identification, **`T`-key region translation**, resumable background analysis queue, 1-command SHA-256-verified **Smart Vision** module (DirectML GPU ready, zero Python!) powering **WD-Tagger v3**, **SigLIP 2** similar-art search, **Qwen3-Embedding** Russian semantic search, and full-page bubble translation (`docs/FULL_PAGE_TRANSLATION_J09.md`).
- **Stage K · Extra Formats (`docs/FORMATS_K04.md`):** **«Только CBZ»** single-archive publishing (no duplicate folder), **lossless PDF 1.7 export** (raw JPEG DCT passthrough + EXIF 1–8 + lossless PNG/Flate), and native **RAR/CBR & 7z/CB7** reading via Windows `archiveint.dll` without installing WinRAR or 7-Zip!
- **Stage L · Home Wi-Fi, QR Reader, OPDS 1.2 & Progress Sync (`docs/PHONE_OPDS_L02.md`):** **OFF by default!** Explicitly pick one or more ready collections (full-collection publishing requires explicit confirmation!) and a private RFC 1918 Wi-Fi/Ethernet network, scan the local **QR 5-M** code (one-time 256-bit fragment token, IP-bound, zero disk paths/EXIF/settings exposed), read in your phone/tablet browser (cover shelf, RTL/LTR, 2-page spread, lazy webtoon, zoom, chapters) or optional **OPDS 1.2 / OPDS-PSE 1.1** (Panels compatible; Mihon uses the browser reader), with **two-device progress sync & conflict resolution** and instant revoke (plus total block in **Offline Only** mode)!

---

## QUICK START (WINDOWS x64 — ZERO PYTHON!)

1. Download **`Manga-Manager-AI-1.8.0-win64.zip`** from **[GitHub Releases (`v1.8.0`)](https://github.com/dudundundudun/manga-manager-ai/releases/tag/v1.8.0)**.
2. Extract the **entire folder** anywhere on disk (e.g., `C:\Programs\Manga Manager AI\`).
3. *(Optional safe preview without touching your collection)*: run `"Manga Manager AI.exe" --home "C:\Temp\MangaTest"` or `--preview`.
4. Double-click **`Manga Manager AI.exe`** — THAT'S IT! Full step-by-step installation, backup, rollback, and addon guides live in [`docs/RELEASE_WINDOWS.md`](docs/RELEASE_WINDOWS.md).

---

## BUILDING FROM SOURCE (WINDOWS x64)

Requirements: **Visual Studio Build Tools 2022** (MSVC x64, C++20), **CMake 3.22+**, **Ninja**, and **Qt 6.8.3 (`msvc2022_64`)**.

```bat
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
cmake -S . -B build\release -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="C:\Qt\6.8.3\msvc2022_64"
cmake --build build\release --parallel 6
ctest --test-dir build\release --output-on-failure -j 4
```

To build the self-contained Windows x64 `dist\` folder (zero Python, zero PyInstaller):

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File package_windows.ps1
```

Full build notes, verification coverage, and final release report:
- [`docs/BUILD.md`](docs/BUILD.md) · [`docs/RELEASE_WINDOWS.md`](docs/RELEASE_WINDOWS.md) · [`docs/RELEASE_REPORT_L04.md`](docs/RELEASE_REPORT_L04.md) · [`docs/COVERAGE.md`](docs/COVERAGE.md)

THANK YOU FOR YOUR ATTENTION TO THIS MATTER!
