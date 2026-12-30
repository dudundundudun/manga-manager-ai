"""Generate and verify deterministic RU/JP golden reference fixtures from Python 1.8.0.

Read-only with respect to Python sources and the user profile: creates synthetic folders
only inside a temporary directory and writes a reproducible JSON snapshot with relative paths.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import sys
import tempfile
from zipfile import ZIP_STORED, ZipFile

from PIL import Image

REPO_ROOT = Path(__file__).resolve().parents[3]
SRC_DIR = REPO_ROOT / "src"
if str(SRC_DIR) not in sys.path:
    sys.path.insert(0, str(SRC_DIR))

from manga_manager_ai import VERSION, diagnostics as diag
from manga_manager_ai.core.parser import canonical_author_key, page_sort_key, parse
from manga_manager_ai.core.planner import (CATALOG_AUTHOR_FOLDER, CATALOG_BRACKET_FLAT,
                                           CATALOG_TITLE_FLAT, catalog_destination, group)
from manga_manager_ai.core.scanner import scan

DEFAULT_OUT = Path(__file__).resolve().parent / "reference_snapshot.json"

PARSE_INPUTS = [
    "[Аки Мори] После дождя Глава 1 [RU]",
    "[Аки Мори] После дождя Глава 2 [EN] =Moon Press=",
    "[真･聖堂☆本舗 (聖☆司)] 日本語の題名 ｜ English Title [英訳] [無修正] [DL版]",
    "(COMITIA108) [AquaDrop (Mikami Mika)] Oyasumi Sex [English] [RJ01234567]",
    "[TWILIGHT DUSK (Aya) Kakeochi Shoujo Netorare ~Soushuu Kanketsuhen~",
    "[Gomikasu Tarou (Namaribou Nayonayo)] Boku... Fuuzoku Ch. 2",
    "[Artist] Sea Ch. 2 [English] [",
    "海の声 前編",
    "海の声後編",
]

PAGE_ORDER_INPUT = [
    "10.jpg", "credits.png", "2.jpg", "cover.jpg", "обложка.png",
    "表紙.jpg", "backcover.jpg", "01.jpg", "front.png", "あとがき.png",
]

REFERENCE_HASH_INPUTS = [
    "C:/Temp/Private Work/01",
    "D:/МАНГА/После дождя/Глава 1 [RU]",
    "日本語フォルダ/表紙.png",
]


def _write_png(path: Path, color: tuple[int, int, int]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    Image.new("RGB", (24, 32), color).save(path)


def build_snapshot() -> dict:
    with tempfile.TemporaryDirectory(prefix="mma-ref-") as tmp:
        root = Path(tmp) / "library"
        root.mkdir(parents=True)

        # Synthetic RU + JP + archive fixture tree (mirrors demo.py + Japanese cases)
        folders = [
            ("После дождя/Глава 1 [RU]", (180, 60, 80), ["cover.png", "10.png", "2.png", "credits.png"],
             "<ComicInfo><Writer>Аки Мори</Writer><Translator>Команда Сова</Translator></ComicInfo>"),
            ("После дождя/Глава 2 [RU]", (60, 140, 190), ["01.png", "02.png"],
             "<ComicInfo><Writer>Аки Мори</Writer><Translator>Команда Сова</Translator></ComicInfo>"),
            ("После дождя/Глава 2 [EN]", (90, 180, 120), ["01.png", "02.png"],
             "<ComicInfo><Writer>Аки Мори</Writer><Translator>Moon Press</Translator></ComicInfo>"),
            ("[真・聖堂☆本舗 (聖☆司)] 日本語の物語 前編 [JP]", (200, 160, 70), ["表紙.png", "01.png", "あとがき.png"], None),
            ("[真・聖堂☆本舗 (聖☆司)] 日本語の物語 後編 [JP]", (140, 90, 200), ["01.png", "02.png"], None),
            ("[TWILIGHT DUSK (Aya) Kakeochi Shoujo Netorare ~Soushuu Kanketsuhen~", (70, 110, 150), ["01.png"], None),
        ]
        for rel, color, pages, xml in folders:
            folder = root / rel
            for p in pages:
                _write_png(folder / p, color)
            if xml is not None:
                (folder / "ComicInfo.xml").write_text(xml, encoding="utf-8")

        # Add a synthetic CBZ archive with ComicInfo.xml
        cbz_path = root / "[Аки Мори] После дождя Глава 3 [RU].cbz"
        tmp_img = Path(tmp) / "_cbz_page.png"
        _write_png(tmp_img, (40, 190, 170))
        with ZipFile(cbz_path, "w", compression=ZIP_STORED) as zf:
            zf.write(tmp_img, arcname="cover.png")
            zf.write(tmp_img, arcname="01.png")
            zf.writestr("ComicInfo.xml", "<ComicInfo><LanguageISO>RU</LanguageISO></ComicInfo>")

        report = scan([root], fast=False)
        series_list = group(report.items, {})

        scan_items = []
        for it in sorted(report.items, key=lambda x: Path(x.path).relative_to(root).as_posix()):
            rel_path = Path(it.path).relative_to(root).as_posix()
            scan_items.append({
                "rel_path": rel_path,
                "title": it.title,
                "author": it.author,
                "canonical_author_key": canonical_author_key(it.author),
                "number": it.number,
                "volume": it.volume,
                "lang": it.lang,
                "marker": it.marker,
                "translator": it.translator,
                "is_archive": it.is_archive,
                "pages": [p.name for p in it.pages],
                "warnings": list(it.warnings),
                "conflicts": list(it.conflicts),
            })

        series_out = []
        for s in series_list:
            series_out.append({
                "title": s.title,
                "author": s.author,
                "category": s.category,
                "slot_count": len(s.slots),
                "slot_labels": [sl.label for sl in s.slots],
                "page_count": s.page_count,
                "destinations": {
                    CATALOG_AUTHOR_FOLDER: list(catalog_destination(s.title, s.author, CATALOG_AUTHOR_FOLDER)),
                    CATALOG_BRACKET_FLAT: list(catalog_destination(s.title, s.author, CATALOG_BRACKET_FLAT)),
                    CATALOG_TITLE_FLAT: list(catalog_destination(s.title, s.author, CATALOG_TITLE_FLAT)),
                },
            })

    parse_cases = []
    for raw in PARSE_INPUTS:
        p = parse(raw)
        parse_cases.append({
            "raw": raw,
            "title": p.title,
            "variants": list(p.variants),
            "author": p.author,
            "circle": p.circle,
            "artist": p.artist,
            "canonical_author_key": canonical_author_key(p.author),
            "lang": p.lang,
            "number": p.number,
            "marker": p.marker,
            "volume": p.volume,
            "codes": list(p.codes),
            "translator": p.translator,
        })

    return {
        "schema": "mma-reference-v1",
        "python_version": VERSION,
        "parse_cases": parse_cases,
        "page_order": {
            "input": list(PAGE_ORDER_INPUT),
            "expected": sorted(PAGE_ORDER_INPUT, key=page_sort_key),
        },
        "reference_hashes": {
            val: diag.reference(val) for val in REFERENCE_HASH_INPUTS
        },
        "scan_items": scan_items,
        "series": series_out,
    }


def main() -> int:
    ap = argparse.ArgumentParser(description="Export/verify Python 1.8.0 golden reference JSON.")
    ap.add_argument("--out", type=Path, default=DEFAULT_OUT)
    ap.add_argument("--check", action="store_true", help="Verify existing file matches regenerated output.")
    args = ap.parse_args()

    rendered = json.dumps(build_snapshot(), ensure_ascii=False, indent=2, sort_keys=True) + "\n"
    if args.check:
        if not args.out.is_file():
            print(f"MISSING reference file: {args.out}", file=sys.stderr)
            return 2
        existing = args.out.read_text(encoding="utf-8")
        if existing != rendered:
            print(f"MISMATCH: {args.out} differs from freshly generated Python 1.8.0 reference!", file=sys.stderr)
            return 1
        print(f"OK: {args.out.name} matches regenerated Python 1.8.0 reference identically.")
        return 0

    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(rendered, encoding="utf-8")
    print(f"Wrote {args.out} ({len(rendered)} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
