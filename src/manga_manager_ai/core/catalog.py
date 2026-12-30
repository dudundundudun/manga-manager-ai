"""Numbered bibliographies contain original titles, never local edition IDs."""
from dataclasses import dataclass
from datetime import date
import re

from .chronology import canonical
from .parser import norm


def names(value):
    value = norm(value)
    result = {canonical(value)}
    pair = re.fullmatch(r"(.+?)\s*\((.+)\)", value)
    if pair:
        result.update(canonical(s) for s in pair.groups())
    return result - {""}


@dataclass(frozen=True)
class Catalog:
    title: str
    authors: tuple[str, ...]
    source: str
    checked: str
    titles: tuple[str, ...]
    unit: str = "Том"

    def recognizes(self, author):
        return any(names(a) & names(author) for a in self.authors)

    def numbered(self):
        return "\n".join(f"{i}. {value}" for i, value in enumerate(self.titles, 1))

    @classmethod
    def read(cls, title, authors, source, text, unit="Том", checked=None):
        if not canonical(title):
            raise ValueError("Укажите название серии.")
        if unit not in ("Том", "Глава", "Выпуск"):
            raise ValueError("Выберите вид нумерации.")
        found = {}
        for line in text.splitlines():
            if not line.strip():
                continue
            m = re.fullmatch(r"(?:№|#|том|глава|выпуск)?\s*([0-9]{1,4})(?:[.):、–—-]\s*|\s+)(.+)", norm(line), re.I)
            if not m or not canonical(m[2]) or not 0 < int(m[1]) <= 500:
                raise ValueError("Нужны строки вида «1. Название», от 1 до 500.")
            number = int(m[1])
            if number in found:
                raise ValueError(f"Номер {number} указан дважды.")
            found[number] = m[2].strip()
        if len(found) < 2:
            raise ValueError("Вставьте хотя бы две пронумерованные строки.")
        if max(found) != len(found):
            missing = next(i for i in range(1, max(found)) if i not in found)
            raise ValueError(f"В оглавлении пропущен номер {missing}. Проверьте источник.")
        aliases = tuple(a.strip() for a in authors.split("|") if names(a))
        return cls(title.strip(), aliases, source.strip() or "Введено вручную",
                   checked or date.today().isoformat(), tuple(found[i] for i in sorted(found)), unit)


# Japanese edition, ordered by explicit Kobo volume numbers, not page layout.
KOBO = Catalog(
    "Hな義姉シリーズ",
    ("Shin Hijiridou Honpo (Hijiri Tsukasa)", "真・聖堂☆本舗 (聖☆司)",
     "True Seido☆Honpo (Sei☆Shi)"),
    "https://www.kobo.com/jp/ja/ebook/JmvVldGfAjyS3H-HQYMnnw",
    "2026-12-28",
    (
        "弟の性欲処理は、姉がするものだと お義姉ちゃんは思っている。",
        "お姉ちゃんと、ママと、お風呂に入ろ",
        "友達が羨むHすぎる僕のママとお姉ちゃんは、ところかまわず僕を誘惑してきます。",
        "姉の性欲処理は、弟がするものだと、義弟は思いはじめている。",
        "新しくできたママがエロすぎる日常。",
        "いつもの弟の性欲処理を、今日はラブホでしたい姉。",
        "Hな風習がある義母の田舎で、初対面の従妹とHする話。",
        "Hな風習がある田舎で、従妹と義姉と一緒にお風呂に入る話。",
        "Hな風習がある田舎の親戚が、全員スケベすぎる話。",
        "Hな風習がある我が家の、エロすぎる日常。",
        "Hな風習がある田舎の親戚が、全員スケベすぎる話。2",
        "Hな風習がある田舎からきた私は、都会のほうがHだと思った。",
    ),
)
BUILTIN = (KOBO,)
