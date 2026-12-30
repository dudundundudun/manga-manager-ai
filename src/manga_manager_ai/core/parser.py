from dataclasses import dataclass
from difflib import SequenceMatcher
from pathlib import Path
import re
import unicodedata as ud

LANG = {tag: code for code, tags in {
    "EN": "en english eng 英訳 英語", "RU": "ru russian rus русский рус русская",
    "JA": "jp japanese ja jpn 日本語", "ZH": "zh chinese cn 中国語",
    "FR": "fr french", "ES": "es spanish", "KO": "ko korean",
}.items() for tag in tags.split()}
TECH = set("decensored uncensored censored digital ongoing finished complete dl版 無修正 修正 mtl web hd raw scan scans fullcolor color".split())
MARKS = {
    "zenpen": (1, "Начало"), "前編": (1, "Начало"),
    "chuhen": (2, "Середина"), "中編": (2, "Середина"),
    "kouhen": (3, "Конец"), "後編": (3, "Конец"),
    "zoku": (4, "Продолжение"), "続": (4, "Продолжение"),
    "saishu": (5, "Финал"), "saishuuka": (5, "Финал"), "final": (5, "Финал"),
    "bangai": (6, "Бонус"), "omake": (7, "Омакэ"), "extra": (8, "Экстра"),
    "epilogue": (9, "Эпилог"),
}
ROMAN = "I II III IV V VI VII VIII IX X XI XII XIII XIV XV XVI XVII XVIII XIX XX".split()
NUM = r"\d{1,7}(?:[.,]\d{1,5})?[a-zа-я]?"
RANGE = rf"({NUM})(?:\s*[-–—~]\s*({NUM}))?"
PART = re.compile(rf"(?:^|[\s_.,-])(?:chapters?|chap|ch|глав[аы]?|гл|part|часть|#)\.?[\s_]*{RANGE}\s*$", re.I)
JP = re.compile(rf"第\s*{RANGE}\s*[話章]\s*$", re.I)
RJ = re.compile(r"RJ\d{6,8}(?!\d)", re.I)


def norm(value):
    return ud.normalize("NFKC", value).strip()


def key(value):
    return " ".join(norm(value).casefold().split()).strip(" ._-")


def natural(name):
    parts = re.split(r"(\d+)", norm(name).casefold())
    return tuple(int(p) if i % 2 else p for i, p in enumerate(parts)), name


_COVER_FRONT = re.compile(
    r"^(?:0+[\s_.-]*)?(?:(?:front[\s_.-]*)?(?:cover|hyoushi|表紙|обложк[аи])(?:[\s_.-]*0*\d{0,2})?|front|fc)$",
    re.I,
)
_COVER_BACK = re.compile(
    r"^(?:z+[\s_.-]*|9+[\s_.-]*|0+[\s_.-]*)?(?:back[\s_.-]*cover|back|rear|ura[\s_.-]*hyoushi|裏表紙|"
    r"credits?(?:[\s_.-]*page)?|cred|afterword|atogaki|colophon|奥付|あとがき|"
    r"recruit(?:ment)?|staff|tl[\s_.-]*note|end(?:ing)?)(?:[\s_.-]*\d{0,2})?$",
    re.I,
)


def page_sort_key(name):
    """Natural page ordering: front covers first, main pages in natural order, back/credits last."""
    parts = Path(name.replace("\\", "/")).parts
    dirs = tuple(natural(p) for p in parts[:-1])
    filename = parts[-1] if parts else name
    stem = norm(Path(filename).stem).strip(" _-.")
    if _COVER_BACK.fullmatch(stem):
        bucket = 2
    elif _COVER_FRONT.fullmatch(stem):
        bucket = 0
    else:
        bucket = 1
    return dirs, bucket, natural(filename)


def canonical_title(value):
    """Normalized title key ignoring punctuation and macrons (ū/ō)."""
    return re.sub(r"[\W_]+", "", key(value).replace("ū", "uu").replace("ō", "ou"))


def _primary_alias(text):
    """Take the primary name before '|' (e.g. 'suga hideo | maa-kun' -> 'suga hideo')."""
    part = text.split("|", 1)[0].strip()
    return part or text.strip()


def clean_author_name(author):
    """Clean redundant duplicate comma entries like 'armjaw, armjaw' -> 'armjaw'."""
    text = norm(author)
    if not text:
        return ""
    if "(" not in text and "," in text:
        parts = [p.strip() for p in text.split(",") if p.strip()]
        if len(parts) >= 2 and len({key(p) for p in parts}) == 1:
            return parts[0]
    return text


def extract_artist(author):
    """Return the individual artist from 'Circle (Artist)', 'artist, circle', or 'artist | alias'."""
    text = clean_author_name(author)
    if not text:
        return ""
    pair = re.fullmatch(r"(.+?)\s*\(([^()]+)\)", text)
    if pair:
        return _primary_alias(pair[2].strip())
    # ComicInfo.xml convention (Hitomi/E-Hentai downloaders): "artist, circle" or "artist | alias, circle"
    if "," in text:
        parts = [p.strip() for p in text.split(",") if p.strip()]
        if len(parts) == 2:
            return _primary_alias(parts[0])
    if "|" in text:
        return _primary_alias(text)
    return text


def canonical_author_key(author):
    """Canonical grouping key for an author (unifies '[Circle (Artist)]', '[Artist]', and 'artist, circle')."""
    return key(extract_artist(author))


def _trailing_digits(text):
    m = re.fullmatch(r"(.+?)([0-9]+)?", text)
    return m.groups() if m else (text, None)


def similar_titles(a, b):
    """Return True if two titles by the same author are almost certainly the same series."""
    ca, cb = canonical_title(a), canonical_title(b)
    if not ca or not cb:
        return False
    if ca == cb:
        return True
    base_a, dig_a = _trailing_digits(ca)
    base_b, dig_b = _trailing_digits(cb)
    if dig_a != dig_b:
        return False
    short, long = (ca, cb) if len(ca) <= len(cb) else (cb, ca)
    # Windows-truncated long folder names (e.g. cut off at ~100-140 chars)
    if len(short) >= 24 and long.startswith(short):
        return True
    # Minor romanization or typo variations on sufficiently long titles
    if len(short) >= 12 and SequenceMatcher(None, ca, cb).ratio() >= 0.92:
        return True
    return False


def component(num):
    m = re.fullmatch(r"(\d+)(?:[.,](\d+))?([a-zа-я]?)", num.casefold())
    if not m:
        return (0, 0, "", "")
    first, dot, letter = m.groups()
    return int(first), int(dot or 0), dot or "", letter


def number_key(value):
    return tuple(component(n) for n in value.split("-")) if value else ()


def clean_number(text):
    m = re.fullmatch(RANGE, norm(text), re.I)
    if not m:
        return ""
    a, b = m.groups()
    if b and (not a.isdecimal() or not b.isdecimal() or int(a) >= int(b)):
        return ""
    return "-".join(x.replace(",", ".") for x in (a, b) if x)


@dataclass
class Parsed:
    raw: str
    title: str
    variants: list[str]
    author: str
    circle: str
    artist: str
    tags: list[str]
    lang: str
    number: str
    marker: str
    volume: str
    codes: list[str]
    translator: str = ""


def parse(raw, *, nested=False):
    s = norm(raw).translate(str.maketrans("【】", "[]"))
    codes = [x.upper() for x in RJ.findall(s)]
    author = circle = artist = lang = number = marker = volume = ""
    tags = []
    translators = []
    team = re.compile(r"^(?:перевод(?:чик|чики)?|группа перевода|translated by|translation|translator|scanlation)\s*[:=–—-]?\s+(.+)$", re.I)
    # Strip leading event/format tags like (C84), (COMITIA108), (COMIC1☆6), (SC51), (同人誌), (成年コミック)
    # when followed directly by a [Circle (Artist)] author bracket (closed or unclosed-with-parens).
    event_lead = re.match(r"^(\([^()]{1,60}\))[\s_]+(\[(?:[^\[\]]+\]|[^\[\]()]{1,80}\([^()]{1,80}\)[\s_]+\S))", s)
    if event_lead:
        tags.append(event_lead[1][1:-1].strip())
        s = s[event_lead.start(2):]
    first = re.match(r"^\[([^\[\]]+)\][\s_]*", s)
    if first and key(first[1]) not in LANG.keys() | TECH and not RJ.fullmatch(first[1]) and not team.match(first[1]):
        author = clean_author_name(first[1].replace("_", " ").strip())
        s = s[first.end():]
        pair = re.fullmatch(r"(.*?)\s*\((.+)\)", author)
        if pair:
            circle, artist = pair[1].strip(), pair[2].strip()
        else:
            artist = author
    elif not first and s.startswith("["):
        # Forgotten closing ']' right after '[Circle (Artist) Title...'
        unclosed_pair = re.match(r"^\[([^\[\]()]{1,80}\([^()]{1,80}\))[\s_]+(.+)$", s)
        if unclosed_pair:
            cand = clean_author_name(unclosed_pair[1].replace("_", " ").strip())
            if key(cand) not in LANG.keys() | TECH and not RJ.fullmatch(cand) and not team.match(cand):
                author = cand
                pair = re.fullmatch(r"(.*?)\s*\((.+)\)", author)
                if pair:
                    circle, artist = pair[1].strip(), pair[2].strip()
                else:
                    artist = author
                s = unclosed_pair[2].strip()
        if not author:
            # Keep the rest of the name instead of losing the title to a stray '['
            s = s[1:].lstrip(" _")
    # Now strip any trailing truncated bracket tag left at the end of a long filename
    s = re.sub(r"\s*\[[^\]]*$", "", s)

    def tag(m):
        tags.append(m[0][1:-1].strip())
        if m[0].startswith("="):
            translators.append(tags[-1])
        elif match := team.match(tags[-1]):
            translators.append(match[1].strip())
        return " "

    s = re.sub(r"\[[^\]]*\]|=[^=]+=|\((?:MTL|Digital|English|Russian|RU|EN)\)", tag, s, flags=re.I)
    s = RJ.sub("", s).strip(" _")
    for t in tags:
        lang = LANG.get(key(t), lang)
    tail = re.search(r"[\s_](ru|en|jp|rus|eng|english|russian)$", s, re.I)
    if tail:
        lang = LANG[key(tail[1])]
        s = s[:tail.start()].strip()
    vol = re.search(r"(?:^|[\s_])(?:vol(?:ume)?|том)\.?\s*(\d{1,5})\b", s, re.I)
    if vol:
        volume = vol[1]
        s = (s[:vol.start()] + " " + s[vol.end():]).strip()

    variants = []
    for part in s.split("|"):
        p = part.strip(" _")
        n = ""
        match = PART.search(p) or JP.search(p)
        if not match and (nested or not re.fullmatch(r"(19|20)\d{2}", p)):
            match = re.fullmatch(RANGE, p, re.I)
        roman = re.search(r"(?:^|[\s_])([IVX]+)$", p)
        if match:
            n = clean_number("-".join(x for x in match.groups() if x))
            if n:
                p = p[:match.start()]
        elif roman and roman[1] in ROMAN:
            n = str(1 + ROMAN.index(roman[1]))
            p = p[:roman.start()]
        elif nested and (m := re.fullmatch(r"(\d{1,3})[ ._-]+.+", p)):
            n = m[1]
            p = ""
        elif (m := re.match(r"^(Zoku\s+|続)(.+)", p, re.I)):
            marker, p = key(m[1]), m[2]
        else:
            for mark in MARKS:
                if key(p) == mark or re.search(r"[\s_]" + mark + "$", p, re.I) or (
                    mark in ("前編", "中編", "後編") and p.endswith(mark)
                ):
                    marker = mark
                    p = p[:-len(mark)]
                    break
        if n:
            number = number or n
        if p.strip(" ._-"):
            variants.append(p.strip(" ._-"))
    return Parsed(raw, variants[0] if variants else "", variants, author, circle, artist,
                  tags, lang, number, marker, volume, codes, " + ".join(dict.fromkeys(translators)))
