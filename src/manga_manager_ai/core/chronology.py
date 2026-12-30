"""Offline release-order suggestions. Positions are not official chapter numbers."""
from dataclasses import dataclass, replace
import re
from .parser import key


@dataclass(frozen=True)
class Release:
    date: str
    titles: tuple[str, ...]


@dataclass(frozen=True)
class ReadingList:
    name: str
    author: str
    aliases: tuple[str, ...]
    source: str
    releases: tuple[Release, ...]


# Local folder titles and the digital dates in the catalogue. Print editions
# sometimes appeared in a different month. Never infer a slot from an author alone.
PREFIX = "H na Fuushuu ga Aru "
LISTS = (
    ReadingList(
        PREFIX.strip(), "Shin Hijiridou Honpo (Hijiri Tsukasa)",
        ("True Seido☆Honpo (Sei☆Shi)", "真・聖堂☆本舗 (聖☆司)"),
        "https://doujinlabo.jp/circle/75006",
        (
            Release("2024-01-10", (
                PREFIX + "Gibo no Inaka de, Shotaimen no Juumai to H Suru Hanashi",
                "The story of having sex with a cousin whom she has never met before in her mother-in-law's countryside where there is an H custom",
            )),
            Release("2024-09-18", (
                PREFIX + "Inaka de, Itoko to Gishi to Issho ni Ofuro ni Hairu Hanashi In",
                PREFIX + "Inaka de, Itoko to Gishi to Issho ni Ofuro ni Hairu Hanashi",
            )),
            Release("2025-01-22", (PREFIX + "Inaka no Shinseki ga, Zenin Sukebe Sugiru Hanashi",)),
            Release("2025-06-30", (
                PREFIX + "Wagaya no, Ero Sugiru Nichijou",
                PREFIX + "Wagaya no, Ero Sugiru Nichijou The perverted daily life in our household, which is full of naughty customs",
            )),
            Release("2025-10-21", (PREFIX + "Inaka no Shinseki ga, Zenin Sukebe Sugiru Hanashi 2",)),
            Release("2026-03-27", (PREFIX + "Inaka Kara Kita Watashi Wa, Tokai no Hō ga da to Omotta",)),
        ),
    ),
)


def canonical(text):
    return re.sub(r"[\W_]+", "", key(text).replace("ū", "uu").replace("ō", "ou"))


INDEX = {(canonical(author), canonical(title)): (series, i, release.date)
         for series in LISTS for author in (series.author, *series.aliases)
         for i, release in enumerate(series.releases, 1) for title in release.titles}


def suggest(item):
    match = INDEX.get((canonical(item.author), canonical(item.title)))
    if not match or item.marker or item.number or item.volume:
        return item
    series, index, date = match
    return replace(item, author=series.author, title=series.name, number=str(index),
                   warnings=item.warnings + [f"Цифровой выпуск • {date}"], release_source=series.source)
