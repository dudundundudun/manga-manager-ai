"""Explicit public lookup. Only numbered lists inside English Wikipedia volume tables."""
from dataclasses import dataclass
from html.parser import HTMLParser
import http.client
import re
from urllib.parse import quote

from .catalog import Catalog
from .parser import norm
from .scanner import quiet
from .. import diagnostics as diag

HOST = "en.wikipedia.org"
LIMIT = 5 * 1024 * 1024


@dataclass(frozen=True)
class Lookup:
    name: str
    authors: str = ""
    romanized: bool = False

    @property
    def route(self):
        title = " ".join(norm(self.name).split())
        if (not 1 <= len(title) <= 120 or not re.search(r"[A-Za-z0-9]", title)
                or re.search(r"[/\\?#@]|://|[\x00-\x1f]", title)):
            raise ValueError("Введите английское название серии без ссылок и путей.")
        return "/wiki/List_of_" + quote(title.replace(" ", "_"), safe="-_()") + "_chapters"

    @property
    def url(self):
        return f"https://{HOST}" + self.route


class ChapterTable(HTMLParser):
    def __init__(self, romanized=False):
        super().__init__()
        self.romanized = romanized
        self.tables = []
        self.lists = []
        self.number = None
        self.words = []
        self.latin = []
        self.in_latin = False
        self.titles = {}

    def handle_starttag(self, tag, attrs):
        props = dict(attrs)
        if tag == "table":
            self.tables.append("wikitable" in (props.get("class") or "").split())
        if tag in ("ol", "ul"):
            start = props.get("start") or ""
            self.lists.append(int(start) if tag == "ol" and any(self.tables)
                              and re.fullmatch(r"[1-9][0-9]{0,3}", start) else None)
        if tag == "li" and self.lists and self.lists[-1] is not None:
            value = props.get("value") or ""
            if value and not re.fullmatch(r"[1-9][0-9]{0,3}", value):
                raise ValueError("Нестандартный номер главы в Wikipedia.")
            self.number = int(value or self.lists[-1])
            self.lists[-1] = self.number + 1
            self.words = []
            self.latin = []
        if tag == "i" and props.get("lang") == "ja-Latn":
            self.in_latin = True

    def handle_data(self, data):
        if self.number is not None and self.lists and self.lists[-1] is not None:
            if self.in_latin:
                self.latin.append(data)
            else:
                self.words.append(data)

    def handle_endtag(self, tag):
        if tag == "table" and self.tables:
            self.tables.pop()
        if tag in ("ol", "ul") and self.lists:
            self.lists.pop()
        if tag == "i":
            self.in_latin = False
        if tag != "li" or self.number is None or not self.lists or self.lists[-1] is None:
            return
        n, self.number = self.number, None
        text = " ".join("".join(self.words).split())
        match = re.match(r'["“](.+?)["”](?=\s*(?:\(|\[|$))', text)
        if not match or n > 500:
            raise ValueError("Оглавление содержит сложные позиции. Вставьте список вручную.")
        title = "".join(self.latin).strip() if self.romanized else ""
        title = title or match[1]
        if n in self.titles and self.titles[n] != title:
            raise ValueError("В статье пересекаются списки глав. Уточните порядок вручную.")
        self.titles[n] = title


def fetch(query, check=quiet):
    route = query.route
    check()
    diag.log.info("Получение списка глав | provider=Wikipedia")
    conn = http.client.HTTPSConnection(HOST, timeout=15)
    try:
        conn.request("GET", route, headers={"User-Agent": "MangaManagerAI/0.5 (bibliography; local Windows reader)",
                                            "Accept": "text/html", "Accept-Encoding": "identity"})
        response = conn.getresponse()
        if response.status == 404:
            raise ValueError("Статьи с таким названием нет. Проверьте написание или вставьте оглавление вручную.")
        if response.status != 200 or response.headers.get_content_type() != "text/html":
            raise ValueError(f"Wikipedia • HTTP {response.status}. Используйте ручной ввод.")
        body = bytearray()
        while len(body) <= LIMIT:
            check()
            chunk = response.read(65536)
            if not chunk:
                break
            body.extend(chunk)
        if len(body) > LIMIT:
            raise ValueError("Страница превышает 5 МиБ.")
    except (OSError, http.client.HTTPException) as exc:
        raise ValueError("Wikipedia недоступна. Проверьте подключение или вставьте список вручную.") from exc
    finally:
        conn.close()
    check()
    parser = ChapterTable(query.romanized)
    parser.feed(body.decode("utf-8"))
    parser.close()
    if len(parser.titles) < 2:
        raise ValueError("В статье нет подходящего нумерованного оглавления. Вставьте список вручную.")
    titles = "\n".join(f"{n}. {t}" for n, t in sorted(parser.titles.items()))
    result = Catalog.read(query.name, query.authors, query.url, titles, "Глава")
    diag.log.info("Получено оглавление | provider=Wikipedia count=%d", len(result.titles))
    return result
