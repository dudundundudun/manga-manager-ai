"""Small synthetic fixtures for the optional, isolated demo library."""
from pathlib import Path
import math
import random

from PIL import Image, ImageDraw, ImageFont

PALETTES = [
    ("#221342", "#ee869b", "#ffeeaa", "#291b50"),
    ("#142957", "#57dcca", "#fff3c0", "#15395d"),
    ("#251e58", "#9378f9", "#ffd9bc", "#201646"),
    ("#693459", "#f7b478", "#fff9b7", "#48244b"),
    ("#17263d", "#8bb5cc", "#ffedbb", "#132539"),
]


def font(size):
    try:
        return ImageFont.truetype("segoeuib.ttf", size)
    except OSError:
        return ImageFont.load_default(size=size)


def sheet(palette, chapter, lang, page):
    sky, light, sun, land = PALETTES[palette]
    im = Image.linear_gradient("L").resize((480, 680))
    im = Image.composite(Image.new("RGB", im.size, light), Image.new("RGB", im.size, sky), im)
    draw = ImageDraw.Draw(im)
    seed = f"{palette}/{chapter}/{lang}/{page}"
    rng = random.Random(seed)
    for _ in range(160):
        x, y = rng.randrange(480), rng.randrange(410)
        r = rng.choice([1, 1, 2])
        draw.ellipse((x-r, y-r, x+r, y+r), fill=sun)
    x, y = rng.randrange(140, 340), 320
    draw.ellipse((x-86, y-86, x+86, y+86), fill=sun)
    for layer in range(3):
        path = [(0, 680)]
        for col in range(0, 500, 10):
            h = 355 + layer * 78 + 48 * math.sin(col / 85 + layer * 2 + palette)
            path.append((col, h + rng.randint(-7, 7)))
        path.append((480, 680))
        draw.polygon(path, fill=[sky, land, "#10142a"][layer])
    draw.text((34, 32), f"{chapter:02}   /   {lang}", font=font(46), fill="white")
    draw.text((34, 600), f"M M    /    {page:03}", font=font(24), fill=sun)
    return im


def create_demo(base: Path):
    library, output = base / "library", base / "result"
    if not library.exists():
        library.mkdir(parents=True)
        for index, (title, chapters) in enumerate([
            ("После дождя", [(1, "RU"), (2, "EN"), (2, "RU"), (3, "RU")]),
            ("Сад комет", [(1, "RU"), (3, "RU")]),
            ("Тихая орбита", [(1, "RU"), (2, "RU"), (3, "RU"), (4, "RU")]),
            ("Последний поезд", [(1, "JA"), (2, "JA")]),
            ("Северный ветер", [(1, "RU")]),
        ]):
            for number, lang in chapters:
                directory = library / title / f"Глава {number} [{lang}]"
                directory.mkdir(parents=True)
                for page in range(1, 4):
                    sheet(index, number, lang, page).save(directory / f"{page}.png")
                if index != 3:
                    author = ["Аки Мори", "Аки Мори", "Юки Аса", "", "Юки Аса"][index]
                    team = "Moon Press" if lang == "EN" else "Команда Сова"
                    (directory / "ComicInfo.xml").write_text(
                        f"<ComicInfo><Writer>{author}</Writer><Translator>{team}</Translator></ComicInfo>",
                        encoding="utf-8")
                if index == 3 and number == 2:
                    (directory / "ComicInfo.xml").write_text(
                        "<ComicInfo><Number>3</Number><PageCount>3</PageCount></ComicInfo>", encoding="utf-8")
    output.mkdir(exist_ok=True)
    return {"sources": [str(library)], "target": str(output), "archive": ".cbz"}
