"""Online metadata lookup, series chronology parsers, and editable 18+ site directory.

All requests respect the Windows system VPN/proxy automatically and show clear
VPN instructions if a site cannot be reached or blocks the connection.
"""
from dataclasses import dataclass, field
from datetime import datetime, timezone
import hashlib
import html as html_lib
import json
from pathlib import Path
import re
import socket
import ssl
import time
from urllib.error import HTTPError, URLError
from urllib.parse import quote, quote_plus, urlparse
from urllib.request import Request, urlopen

from .. import diagnostics as diag
from .parser import RJ, canonical_title, key, norm, similar_titles
from .scanner import quiet, read_page_bytes

BROWSER_USER_AGENT = (
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36"
)
API_USER_AGENT = "MangaManagerAI/1.3 (+https://github.com/manga-manager-ai)"
USER_AGENT = BROWSER_USER_AGENT
TIMEOUT = 12
MAX_BODY = 5 * 1024 * 1024

DEFAULT_SITES = [
    {
        "id": "ehentai",
        "name": "E-Hentai",
        "category": "author",
        "note": "Англ/ромадзи → автор, кружок и японское название",
        "url": "https://e-hentai.org/?f_search={query}",
    },
    {
        "id": "exhentai",
        "name": "ExHentai",
        "category": "author",
        "note": "Расширенный каталог E-Hentai (нужен аккаунт в браузере или cookie ниже)",
        "url": "https://exhentai.org/?f_search={query}",
    },
    {
        "id": "chaika",
        "name": "Chaika Archive",
        "category": "author",
        "note": "Архив удалённых галерей, FAKKU и Irodori (авторы, кружки, яп. названия)",
        "url": "https://panda.chaika.moe/?title={query}",
    },
    {
        "id": "mangaupdates",
        "name": "MangaUpdates",
        "category": "author",
        "note": "Энциклопедия манги: авторы, альтернативные названия, сиквелы",
        "url": "https://www.mangaupdates.com/site/search/result?search={query}",
    },
    {
        "id": "nhentai",
        "name": "nHentai",
        "category": "author",
        "note": "Переводы, теги авторов, кружков и связанных частей",
        "url": "https://nhentai.net/search/?q={query}",
    },
    {
        "id": "hitomi",
        "name": "Hitomi.la",
        "category": "author",
        "note": "Быстрый поиск переведённых додзинси и авторов",
        "url": "https://hitomi.la/search.html?{query}",
    },
    {
        "id": "saucenao",
        "name": "SauceNAO (по обложке)",
        "category": "author",
        "note": "Поиск по картинке обложки, если в имени папки нет названия",
        "url": "https://saucenao.com/",
    },
    {
        "id": "dlsite",
        "name": "DLsite (18+)",
        "category": "order",
        "note": "Главный японский каталог: официальные серии, даты выхода и коды RJ",
        "url": "https://www.dlsite.com/maniax/fsr/=/keyword/{query_path}/order/release",
    },
    {
        "id": "bookwalker_jp",
        "name": "BookWalker JP",
        "category": "order",
        "note": "Крупнейший японский магазин манги и танкобонов (авторы и тома)",
        "url": "https://bookwalker.jp/search/?word={query}",
    },
    {
        "id": "kobo_jp",
        "name": "Rakuten Kobo JP",
        "category": "order",
        "note": "Пронумерованные серии, даже если у томов совсем разные названия",
        "url": "https://www.kobo.com/jp/ja/search?query={query}",
    },
    {
        "id": "doujinlabo",
        "name": "DoujinLabo",
        "category": "order",
        "note": "Каталог кружков FANZA с датами выхода (работает без японского VPN)",
        "url": "https://doujinlabo.jp/search?q={query}",
    },
    {
        "id": "melonbooks",
        "name": "Melonbooks",
        "category": "order",
        "note": "Крупнейший каталог печатных и цифровых додзинси Японии",
        "url": "https://www.melonbooks.co.jp/search/search.php?name={query}",
    },
    {
        "id": "fanza",
        "name": "FANZA (DMM)",
        "category": "order",
        "note": "Крупнейший японский 18+ магазин (обычно нужен японский VPN)",
        "url": "https://www.dmm.co.jp/dc/doujin/-/list/narrow/=/word={query_path}/sort=date/",
    },
]


class OnlineError(Exception):
    """User-friendly network/access error with a clear VPN hint when appropriate."""


@dataclass
class OnlineHit:
    source: str
    title: str
    title_jp: str = ""
    author: str = ""
    circle: str = ""
    artist: str = ""
    series: str = ""
    series_url: str = ""
    date: str = ""
    pages: int = 0
    url: str = ""
    rj_code: str = ""
    tags: list[str] = field(default_factory=list)
    extra: list[str] = field(default_factory=list)


@dataclass
class SeriesListResult:
    source: str
    title: str
    author: str
    url: str
    titles: list[str]
    dates: list[str] = field(default_factory=list)


def get_sites(config):
    saved = config.get("sites")
    if isinstance(saved, list) and saved:
        return [dict(s) for s in saved if s.get("name") and s.get("url")]
    return [dict(s) for s in DEFAULT_SITES]


def build_site_url(template, query):
    q = " ".join(norm(query).split())
    if "{query_path}" in template:
        return template.replace("{query_path}", quote(q, safe=""))
    if "{query}" in template:
        return template.replace("{query}", quote_plus(q))
    return template


def _vpn_message(site_name, reason=""):
    base = (f"Не удалось подключиться к {site_name}.\n"
            "Проверьте, включён ли VPN, и попробуйте ещё раз.")
    return f"{base}\n({reason})" if reason else base


def _http_fetch(url, site_name, *, data=None, headers=None, check=quiet):
    check()
    req_headers = {"User-Agent": USER_AGENT, "Accept-Language": "ja,en;q=0.8,ru;q=0.6"}
    if headers:
        req_headers.update(headers)
    body_bytes = None
    if data is not None:
        body_bytes = json.dumps(data, ensure_ascii=False).encode("utf-8")
        req_headers.setdefault("Content-Type", "application/json")
    req = Request(url, data=body_bytes, headers=req_headers, method="POST" if body_bytes is not None else "GET")
    last_net_exc = None
    for attempt in range(2):
        check()
        try:
            with urlopen(req, timeout=5 if attempt == 0 else TIMEOUT) as resp:
                status = getattr(resp, "status", 200)
                if status in (403, 451, 503):
                    raise OnlineError(_vpn_message(site_name, f"сайт ограничил доступ: HTTP {status}"))
                if status != 200:
                    raise OnlineError(f"{site_name} вернул ошибку HTTP {status}.")
                buf = bytearray()
                while len(buf) <= MAX_BODY:
                    check()
                    chunk = resp.read(65536)
                    if not chunk:
                        break
                    buf.extend(chunk)
                return buf.decode("utf-8", errors="replace")
        except HTTPError as exc:
            if exc.code in (403, 429, 451, 503):
                raise OnlineError(_vpn_message(site_name, f"HTTP {exc.code}")) from exc
            if exc.code == 404:
                raise OnlineError(f"На {site_name} ничего не найдено по этому адресу (404).") from exc
            raise OnlineError(_vpn_message(site_name, f"HTTP {exc.code}")) from exc
        except (URLError, TimeoutError, socket.timeout, ssl.SSLError, OSError) as exc:
            last_net_exc = exc
            if attempt == 0:
                time.sleep(0.35)
                continue
    diag.fault(f"Сетевая ошибка ({site_name})", last_net_exc, warning=True)
    raise OnlineError(_vpn_message(site_name)) from last_net_exc


# --- 1. E-Hentai & ExHentai (search HTML -> official JSON gdata API) ---
_EH_GALLERY = re.compile(r"https?://(?:e-hentai|exhentai)\.org/g/(\d+)/([0-9a-f]+)/", re.I)


_EXHENTAI_KEYS = ("ipb_member_id", "ipb_pass_hash", "igneous")


def parse_exhentai_cookies(raw_text: str) -> dict[str, str]:
    """Parse ExHentai cookies exported from Cookie-Editor (JSON, Header String, or Netscape)."""
    text = (raw_text or "").strip()
    if not text:
        return {}
    found = {}

    # 1. Cookie-Editor JSON export (list of cookie dicts or flat dict)
    if text.startswith(("[", "{")):
        try:
            obj = json.loads(text)
            if isinstance(obj, list):
                for entry in obj:
                    if isinstance(entry, dict):
                        name = str(entry.get("name") or "").strip()
                        val = str(entry.get("value") or "").strip()
                        if name in _EXHENTAI_KEYS and val:
                            found[name] = val
            elif isinstance(obj, dict):
                for k in _EXHENTAI_KEYS:
                    val = str(obj.get(k) or "").strip()
                    if val:
                        found[k] = val
            if found:
                return found
        except ValueError:
            pass

    # 2. Netscape cookie format (tab-separated lines: domain flag path secure expiry name value)
    for line in text.splitlines():
        s = line.strip()
        if not s or s.startswith("#"):
            continue
        cols = s.split("\t")
        if len(cols) >= 7:
            name, val = cols[5].strip(), cols[6].strip()
            if name in _EXHENTAI_KEYS and val:
                found[name] = val
    if found:
        return found

    # 3. Header String ("igneous=...; ipb_member_id=...; ipb_pass_hash=...") or key=value pairs
    cleaned = re.sub(r"^cookie\s*:\s*", "", text, flags=re.I)
    for k in _EXHENTAI_KEYS:
        m = re.search(rf"(?:^|[;\s,]){k}\s*=\s*([^\s;,\"']+)", cleaned)
        if m:
            found[k] = m.group(1).strip()
    return found


def has_exhentai_cookies(cookies) -> bool:
    if not isinstance(cookies, dict):
        return False
    return bool(
        str(cookies.get("ipb_member_id") or "").strip()
        and str(cookies.get("ipb_pass_hash") or "").strip()
    )


def _exhentai_cookie_header(cookies) -> str:
    parts = []
    for k in ("ipb_member_id", "ipb_pass_hash", "igneous"):
        v = str((cookies or {}).get(k) or "").strip()
        if v:
            parts.append(f"{k}={v}")
    return "; ".join(parts)


def _ehentai_fetch_gdata(pairs, check=quiet, *, host="e-hentai.org", source_name="E-Hentai"):
    if not pairs:
        return []
    raw_api = _http_fetch(
        "https://api.e-hentai.org/api.php",
        source_name,
        data={"method": "gdata", "gidlist": pairs, "namespace": 1},
        check=check,
    )
    try:
        payload = json.loads(raw_api)
    except ValueError as exc:
        raise OnlineError(f"{source_name} вернул неожиданный ответ.") from exc
    hits = []
    for meta in payload.get("gmetadata", []):
        if "error" in meta:
            continue
        tags = meta.get("tags") or []
        artists = [t.split(":", 1)[1] for t in tags if t.startswith("artist:")]
        groups = [t.split(":", 1)[1] for t in tags if t.startswith("group:")]
        clean_tags = [
            t.split(":", 1)[1] if ":" in t else t
            for t in tags
            if not t.startswith(("artist:", "group:", "language:", "reclass:"))
        ][:24]
        artist = ", ".join(a.title() for a in artists[:2])
        circle = ", ".join(g.title() for g in groups[:2])
        author = f"{circle} ({artist})" if (circle and artist) else (artist or circle)
        posted = ""
        if str(meta.get("posted", "")).isdigit():
            posted = datetime.fromtimestamp(int(meta["posted"]), timezone.utc).strftime("%Y-%m-%d")
        gid, token = meta.get("gid"), meta.get("token")
        hits.append(OnlineHit(
            source=source_name,
            title=html_lib.unescape(meta.get("title") or ""),
            title_jp=html_lib.unescape(meta.get("title_jpn") or ""),
            author=author,
            circle=circle,
            artist=artist,
            date=posted,
            pages=int(meta.get("filecount") or 0),
            url=f"https://{host}/g/{gid}/{token}/",
            tags=clean_tags,
        ))
    return hits


def _extract_eh_pairs(page_html, limit=8):
    pairs, seen = [], set()
    for gid_str, token in _EH_GALLERY.findall(page_html):
        gid = int(gid_str)
        if gid not in seen:
            seen.add(gid)
            pairs.append([gid, token])
        if len(pairs) >= limit:
            break
    return pairs


def search_ehentai(query, check=quiet, limit=8):
    q = " ".join(norm(query).split())
    if not q:
        return []
    search_url = f"https://e-hentai.org/?f_search={quote_plus(q)}"
    page = _http_fetch(search_url, "E-Hentai", check=check)
    return _ehentai_fetch_gdata(_extract_eh_pairs(page, limit=limit), check=check)


def search_exhentai(query, cookies, check=quiet, limit=8):
    """Search ExHentai using the user's own locally configured browser cookies."""
    q = " ".join(norm(query).split())
    if not q or not has_exhentai_cookies(cookies):
        return []
    url = f"https://exhentai.org/?f_search={quote_plus(q)}"
    page = _http_fetch(
        url,
        "ExHentai",
        headers={"Cookie": _exhentai_cookie_header(cookies)},
        check=check,
    )
    head_cf = page[:600].casefold()
    if "<html" not in head_cf and "<!doctype" not in head_cf:
        raise OnlineError(
            "ExHentai не принял cookie (вернул заглушку вместо каталога).\n"
            "Проверьте ipb_member_id, ipb_pass_hash и igneous в Настройках → Сайты."
        )
    return _ehentai_fetch_gdata(
        _extract_eh_pairs(page, limit=limit),
        check=check,
        host="exhentai.org",
        source_name="ExHentai",
    )


def test_exhentai_cookies(cookies, check=quiet) -> tuple[bool, str]:
    """Verify whether user-supplied ExHentai cookies open the ExHentai catalog."""
    if not has_exhentai_cookies(cookies):
        return False, "Заполните хотя бы ipb_member_id и ipb_pass_hash."
    try:
        page = _http_fetch(
            "https://exhentai.org/",
            "ExHentai",
            headers={"Cookie": _exhentai_cookie_header(cookies)},
            check=check,
        )
    except OnlineError as exc:
        return False, str(exc)
    head_cf = page[:800].casefold()
    if "<html" in head_cf and ("exhentai.org/g/" in page or "exhentai.org" in head_cf):
        return True, "Подключение к ExHentai работает!"
    return False, "ExHentai отклонил эти cookie — проверьте значения (особенно igneous)."


def search_by_cover_hash(item, check=quiet, limit=4, *, exhentai_cookies=None):
    """Identify a folder/archive by the SHA-1 hash of its cover image (image is NEVER uploaded)."""
    if item is None or item.offline or not item.pages:
        return []
    check()
    try:
        raw = read_page_bytes(item.path, item.pages[0].name, is_archive=item.is_archive)
    except OSError as exc:
        raise OnlineError("Не удалось прочитать файл обложки для поиска по хэшу.") from exc
    sha1 = hashlib.sha1(raw).hexdigest()
    url = f"https://e-hentai.org/?f_shash={sha1}&fs_similar=1&fs_covers=1"
    page = _http_fetch(url, "E-Hentai (по обложке)", check=check)
    hits = _ehentai_fetch_gdata(_extract_eh_pairs(page, limit=limit), check=check)
    if hits:
        for h in hits:
            h.source = "E-Hentai (обложка)"
        return hits
    if has_exhentai_cookies(exhentai_cookies):
        ex_url = f"https://exhentai.org/?f_shash={sha1}&fs_similar=1&fs_covers=1"
        ex_page = _http_fetch(
            ex_url,
            "ExHentai (по обложке)",
            headers={"Cookie": _exhentai_cookie_header(exhentai_cookies)},
            check=check,
        )
        if "<html" in ex_page[:600].casefold():
            ex_hits = _ehentai_fetch_gdata(
                _extract_eh_pairs(ex_page, limit=limit),
                check=check,
                host="exhentai.org",
                source_name="ExHentai (обложка)",
            )
            if ex_hits:
                return ex_hits
    return []


# --- 4. MangaDex Official REST API ---
def search_mangadex(query, check=quiet, limit=6):
    q = " ".join(norm(query).split())
    if not q:
        return []
    url = (
        f"https://api.mangadex.org/manga?title={quote_plus(q)}&limit={limit}"
        "&includes[]=author&includes[]=artist"
        "&contentRating[]=safe&contentRating[]=suggestive&contentRating[]=erotica&contentRating[]=pornographic"
    )
    raw = _http_fetch(
        url,
        "MangaDex",
        headers={"User-Agent": API_USER_AGENT, "Accept": "application/json"},
        check=check,
    )
    try:
        payload = json.loads(raw)
    except ValueError as exc:
        raise OnlineError("MangaDex вернул неожиданный ответ.") from exc
    hits = []
    for entry in payload.get("data") or []:
        attrs = entry.get("attributes") or {}
        titles = attrs.get("title") or {}
        title = titles.get("en") or next(iter(titles.values()), "")
        if not title:
            continue
        alt_titles = attrs.get("altTitles") or []
        title_jp = ""
        for alt in alt_titles:
            if isinstance(alt, dict) and alt.get("ja"):
                title_jp = alt["ja"]
                break
        if not title_jp:
            title_jp = titles.get("ja") or ""
        authors = []
        for rel in entry.get("relationships") or []:
            if rel.get("type") in ("author", "artist"):
                name = (rel.get("attributes") or {}).get("name") or ""
                if name and name not in authors:
                    authors.append(name)
        mid = entry.get("id") or ""
        md_tags = [
            ((tg.get("attributes") or {}).get("name") or {}).get("en", "")
            for tg in (attrs.get("tags") or [])
        ]
        hits.append(OnlineHit(
            source="MangaDex",
            title=html_lib.unescape(title),
            title_jp=html_lib.unescape(title_jp),
            author=", ".join(authors[:2]),
            date=str(attrs.get("year") or ""),
            url=f"https://mangadex.org/title/{mid}" if mid else "",
            tags=[t for t in md_tags if t][:16],
        ))
    return hits


# --- 5. AniList Official GraphQL API (also returns prequel/sequel relations!) ---
_ANILIST_QUERY = """
query ($search: String, $perPage: Int) {
  Page(page: 1, perPage: $perPage) {
    media(search: $search, type: MANGA) {
      id
      siteUrl
      genres
      tags { name rank isMediaSpoiler }
      title { romaji english native }
      startDate { year month day }
      staff(perPage: 5) {
        edges { role node { name { full } } }
      }
      relations {
        edges {
          relationType
          node { type title { romaji native } }
        }
      }
    }
  }
}
"""


def search_anilist(query, check=quiet, limit=6):
    q = " ".join(norm(query).split())
    if not q:
        return []
    raw = _http_fetch(
        "https://graphql.anilist.co",
        "AniList",
        data={"query": _ANILIST_QUERY, "variables": {"search": q, "perPage": limit}},
        headers={"Accept": "application/json"},
        check=check,
    )
    try:
        payload = json.loads(raw)
    except ValueError as exc:
        raise OnlineError("AniList вернул неожиданный ответ.") from exc
    media = ((payload.get("data") or {}).get("Page") or {}).get("media") or []
    hits = []
    for m in media:
        t = m.get("title") or {}
        title = t.get("english") or t.get("romaji") or t.get("native") or ""
        if not title:
            continue
        staff_edges = (m.get("staff") or {}).get("edges") or []
        authors = []
        for se in staff_edges:
            role = (se.get("role") or "").casefold()
            name = ((se.get("node") or {}).get("name") or {}).get("full") or ""
            if name and (not role or any(k in role for k in ("story", "art", "original", "author"))):
                if name not in authors:
                    authors.append(name)
        sd = m.get("startDate") or {}
        date_str = ""
        if sd.get("year"):
            date_str = f"{sd['year']:04d}"
            if sd.get("month"):
                date_str += f"-{sd['month']:02d}"
                if sd.get("day"):
                    date_str += f"-{sd['day']:02d}"
        rels = []
        for re_edge in (m.get("relations") or {}).get("edges") or []:
            node = re_edge.get("node") or {}
            if node.get("type") != "MANGA":
                continue
            rt = re_edge.get("relationType") or ""
            rtitle = (node.get("title") or {}).get("romaji") or (node.get("title") or {}).get("native") or ""
            if rtitle and rt in ("PREQUEL", "SEQUEL", "SIDE_STORY", "SPIN_OFF"):
                rels.append(f"{rt}: {rtitle}")
        al_genres = [g for g in (m.get("genres") or []) if isinstance(g, str)]
        al_tags = [
            tg.get("name", "")
            for tg in sorted(
                (m.get("tags") or []),
                key=lambda x: -(int(x.get("rank") or 0) if isinstance(x, dict) else 0),
            )
            if isinstance(tg, dict)
            and tg.get("name")
            and not tg.get("isMediaSpoiler")
            and int(tg.get("rank") or 0) >= 50
        ]
        merged_tags = list(dict.fromkeys(al_genres + al_tags))[:20]
        hits.append(OnlineHit(
            source="AniList",
            title=html_lib.unescape(title),
            title_jp=html_lib.unescape(t.get("native") or ""),
            author=", ".join(authors[:2]),
            date=date_str,
            url=m.get("siteUrl") or "",
            tags=merged_tags,
            extra=rels,
        ))
    return hits


# --- 6. Chaika Archive JSON API (expunged galleries, FAKKU, Irodori, E-Hentai) ---
def search_chaika(query, check=quiet, limit=6):
    q = " ".join(norm(query).split())
    if not q:
        return []
    url = f"https://panda.chaika.moe/jsearch/?gsp=&title={quote_plus(q)}"
    raw = _http_fetch(
        url,
        "Chaika Archive",
        headers={"User-Agent": API_USER_AGENT, "Accept": "application/json"},
        check=check,
    )
    try:
        payload = json.loads(raw)
    except ValueError as exc:
        raise OnlineError("Chaika Archive вернул неожиданный ответ.") from exc
    hits = []
    for g in (payload.get("galleries") or [])[:limit]:
        title = html_lib.unescape(g.get("title") or "").strip()
        if not title:
            continue
        tags = g.get("tags") or []
        artists = [t.split(":", 1)[1].replace("_", " ").title() for t in tags if t.startswith("artist:")]
        groups = [t.split(":", 1)[1].replace("_", " ").title() for t in tags if t.startswith("group:")]
        clean_tags = [
            (t.split(":", 1)[1] if ":" in t else t).replace("_", " ")
            for t in tags
            if not t.startswith(("artist:", "group:", "language:", "publisher:"))
        ][:24]
        artist = ", ".join(dict.fromkeys(artists[:2]))
        circle = ", ".join(dict.fromkeys(groups[:2]))
        author = f"{circle} ({artist})" if (circle and artist) else (artist or circle)
        posted_val = g.get("posted")
        date_str = ""
        if isinstance(posted_val, int) and posted_val > 0:
            date_str = datetime.fromtimestamp(posted_val, timezone.utc).strftime("%Y-%m-%d")
        gid = g.get("id")
        href = g.get("url") or (f"https://panda.chaika.moe/gallery/{gid}/" if gid else "")
        hits.append(OnlineHit(
            source="Chaika",
            title=title,
            title_jp=html_lib.unescape(g.get("title_jpn") or "").strip(),
            author=author,
            circle=circle,
            artist=artist,
            date=date_str,
            pages=int(g.get("filecount") or 0),
            url=href,
            tags=clean_tags,
        ))
    return hits


# --- 7. BookWalker JP Search (major Japanese manga & tankobon ebook catalog) ---
_BW_CARD = re.compile(
    r'<h3[^>]*class="[^"]*t-o-heading-book-title[^"]*"[^>]*>\s*'
    r'<a[^>]+href="([^"]+)"[^>]*>(.*?)</a>\s*</h3>'
    r'(.*?)(?=<h3[^>]*class="[^"]*t-o-heading-book-title|$)',
    re.S | re.I,
)


def search_bookwalker_jp(query, check=quiet, limit=6):
    q = " ".join(norm(query).split())
    if not q:
        return []
    url = f"https://bookwalker.jp/search/?word={quote_plus(q)}"
    page = _http_fetch(url, "BookWalker JP", check=check)
    hits = []
    seen = set()
    for href, raw_title, tail in _BW_CARD.findall(page):
        if href in seen:
            continue
        title = html_lib.unescape(re.sub(r"\s+", " ", re.sub(r"<[^>]+>", "", raw_title))).strip()
        if not title:
            continue
        seen.add(href)
        m_auth = re.search(r"--author[^>]*>(.*?)</p>", tail, re.S | re.I)
        author = ""
        if m_auth:
            author = html_lib.unescape(re.sub(r"\s+", " ", re.sub(r"<[^>]+>", "", m_auth.group(1)))).strip()
            author = re.sub(r"^(?:著|画|原作|作画|文)\s*[：:]\s*", "", author)
            author = re.sub(r"\s+他$", "", author).strip()
        m_lbl = re.search(r"--label[^>]*>(.*?)</p>", tail, re.S | re.I)
        label_name = html_lib.unescape(re.sub(r"\s+", " ", re.sub(r"<[^>]+>", "", m_lbl.group(1)))).strip() if m_lbl else ""
        hits.append(OnlineHit(
            source="BookWalker JP",
            title=title,
            title_jp=title if _HAS_JAPANESE.search(title) else "",
            author=author,
            series=label_name,
            url=href,
        ))
        if len(hits) >= limit:
            break
    return hits


# --- 2. MangaUpdates API v1 ---
def search_mangaupdates(query, check=quiet, limit=8):
    q = " ".join(norm(query).split())
    if not q:
        return []
    raw = _http_fetch(
        "https://api.mangaupdates.com/v1/series/search",
        "MangaUpdates",
        data={"search": q, "perpage": limit},
        headers={"Accept": "application/json"},
        check=check,
    )
    try:
        payload = json.loads(raw)
    except ValueError as exc:
        raise OnlineError("MangaUpdates вернул неожиданный ответ.") from exc
    hits = []
    for entry in payload.get("results", [])[:limit]:
        rec = entry.get("record") or {}
        title = html_lib.unescape(rec.get("title") or "")
        if not title:
            continue
        sid = rec.get("series_id")
        url = rec.get("url") or (f"https://www.mangaupdates.com/series.html?id={sid}" if sid else "")
        year = str(rec.get("year") or "")
        # Try to fetch quick detail for author/JP title for top results if needed later
        authors = [a.get("name", "") for a in (rec.get("authors") or []) if a.get("name")]
        hits.append(OnlineHit(
            source="MangaUpdates",
            title=title,
            author=", ".join(dict.fromkeys(authors)),
            date=year,
            url=url,
            extra=[str(sid)] if sid else [],
        ))
    return hits


def fetch_mangaupdates_series(series_id, check=quiet):
    """Fetch full details (authors, Japanese title, related prequels/sequels) from MangaUpdates."""
    raw = _http_fetch(
        f"https://api.mangaupdates.com/v1/series/{series_id}",
        "MangaUpdates",
        headers={"Accept": "application/json"},
        check=check,
    )
    data = json.loads(raw)
    authors = [a.get("name", "") for a in (data.get("authors") or []) if a.get("name")]
    associated = [a.get("title", "") for a in (data.get("associated") or []) if a.get("title")]
    jp = next((t for t in associated if re.search(r"[\u3040-\u30ff\u4e00-\u9fff]", t)), "")
    related = [
        f"{r.get('relation_type', '')}: {r.get('related_series_name', '')}".strip(": ")
        for r in (data.get("related_series") or []) if r.get("related_series_name")
    ]
    genres = [g.get("genre", "") for g in (data.get("genres") or []) if isinstance(g, dict) and g.get("genre")]
    cats_raw = [c for c in (data.get("categories") or []) if isinstance(c, dict) and c.get("category")]
    cats_raw.sort(key=lambda c: -int(c.get("votes") or 0))
    categories = [c["category"] for c in cats_raw[:14]]
    return OnlineHit(
        source="MangaUpdates",
        title=html_lib.unescape(data.get("title") or ""),
        title_jp=html_lib.unescape(jp),
        author=", ".join(dict.fromkeys(authors)),
        date=str(data.get("year") or ""),
        url=data.get("url") or "",
        tags=list(dict.fromkeys(genres + categories))[:20],
        extra=related,
    )


# --- 3. DLsite (product JSON API + keyword search + SRI series list) ---
_DLSITE_NON_COMIC = {"SOU", "MUS", "MOV", "RPG", "ADV", "ACN", "SLN", "STG", "PZL", "TBL", "TYP", "QIZ", "TOL"}


def fetch_dlsite_work(rj_code, check=quiet, *, comic_only=False):
    code = rj_code.strip().upper()
    if not re.fullmatch(r"[RVB]J\d{6,8}", code):
        raise OnlineError("Неверный код DLsite (ожидается, например, RJ01234567).")
    site = {"B": "books", "V": "pro"}.get(code[0], "maniax")
    raw = _http_fetch(
        f"https://www.dlsite.com/{site}/api/=/product.json?workno={code}",
        "DLsite",
        headers={"Accept": "application/json"},
        check=check,
    )
    try:
        arr = json.loads(raw)
    except ValueError as exc:
        raise OnlineError("DLsite вернул неожиданный ответ.") from exc
    if not isinstance(arr, list) or not arr:
        return None
    item = arr[0]
    work_type = str(item.get("work_type") or "").upper()
    if comic_only and work_type in _DLSITE_NON_COMIC:
        return None
    series_id = item.get("series_id") or ""
    series_name = html_lib.unescape(item.get("series_name") or "")
    maker = html_lib.unescape(item.get("maker_name") or "")
    creaters = item.get("creaters") or {}
    artists = []
    if isinstance(creaters, dict):
        for role in ("illust", "story", "author", "created_by"):
            for person in creaters.get(role) or []:
                name = person.get("name") if isinstance(person, dict) else ""
                if name and name not in artists:
                    artists.append(name)
    artist = ", ".join(artists[:2])
    author = f"{maker} ({artist})" if (maker and artist and artist.casefold() != maker.casefold()) else (maker or artist)
    reg = str(item.get("regist_date") or "")[:10]
    series_url = f"https://www.dlsite.com/{site}/works/series/=/series_id/{series_id}" if series_id else ""
    dl_genres = [
        g.get("name", "") for g in (item.get("genres") or [])
        if isinstance(g, dict) and g.get("name")
    ][:14]
    return OnlineHit(
        source="DLsite",
        title=html_lib.unescape(item.get("work_name") or ""),
        title_jp=html_lib.unescape(item.get("work_name") or ""),
        author=author,
        circle=maker,
        artist=artist,
        series=series_name,
        series_url=series_url,
        date=reg,
        pages=int(item.get("page_count") or 0),
        url=f"https://www.dlsite.com/{site}/work/=/product_id/{code}.html",
        rj_code=code,
        tags=dl_genres,
    )


def search_dlsite(query, check=quiet, limit=6):
    q = " ".join(norm(query).split())
    if not q:
        return []
    codes = RJ.findall(q)
    if codes:
        hit = fetch_dlsite_work(codes[0], check=check)
        return [hit] if hit else []
    url = f"https://www.dlsite.com/maniax/fsr/=/work_type_category[0]/comic/keyword/{quote(q, safe='')}/order/release"
    page = _http_fetch(url, "DLsite", check=check)
    if "該当する作品はありません" in page or "search_result_nothing" in page:
        return []
    m_list = re.search(
        r'id="search_result_list"(.*?)(?:<!-- /#search_result_list -->|class="page_bottom"|</section>)',
        page, re.S | re.I,
    )
    scope = m_list.group(1) if m_list else page
    found_codes = list(dict.fromkeys(c.upper() for c in RJ.findall(scope)))[:limit]
    hits = []
    for code in found_codes:
        check()
        try:
            hit = fetch_dlsite_work(code, check=check, comic_only=True)
            if hit:
                hits.append(hit)
        except OnlineError:
            continue
    return hits


def fetch_dlsite_series(series_url_or_id, check=quiet):
    """Fetch chronological works list for a DLsite SRI series ID or URL."""
    m = re.search(r"(SRI\d+)", series_url_or_id, re.I)
    if not m:
        # Maybe the user pasted an RJ product page URL — follow its series_id!
        rj = RJ.search(series_url_or_id)
        if rj:
            work = fetch_dlsite_work(rj.group(0), check=check)
            if work and work.series_url:
                return fetch_dlsite_series(work.series_url, check=check)
        raise OnlineError("Не удалось найти номер серии DLsite (SRI…) в этой ссылке.")
    sri = m.group(1).upper()
    url = f"https://www.dlsite.com/maniax/fsr/=/work_category[0]/doujin/series_id/{sri}/order/release"
    page = _http_fetch(url, "DLsite", check=check)
    codes = list(dict.fromkeys(c.upper() for c in RJ.findall(page)))[:40]
    if not codes:
        raise OnlineError("На странице серии DLsite не найдено работ.")
    works = []
    for code in codes:
        check()
        try:
            w = fetch_dlsite_work(code, check=check)
            if w:
                works.append(w)
        except OnlineError:
            continue
    works.sort(key=lambda w: (w.date or "9999-99-99", w.rj_code))
    title = next((w.series for w in works if w.series), sri)
    author = next((w.author for w in works if w.author), "")
    return SeriesListResult(
        source="DLsite",
        title=title,
        author=author,
        url=url,
        titles=[w.title_jp or w.title for w in works],
        dates=[w.date for w in works],
    )


def fetch_kobo_series(url, check=quiet):
    """Extract numbered series list from a Rakuten Kobo JP book/series page."""
    page = _http_fetch(url, "Rakuten Kobo JP", check=check)
    # Kobo embeds book titles & series volume numbers in product cards or JSON-LD
    found = {}
    # Pattern 1: structured volume links like data-track-info or item cards with volume numbers
    for m in re.finditer(r'aria-label="([^"]{2,200})".{0,400}?(?:巻|第)\s*(\d{1,3})', page, re.S):
        title, num = html_lib.unescape(m.group(1)).strip(), int(m.group(2))
        found.setdefault(num, title)
    # Pattern 2: JSON-LD ItemList / Book entries
    for block in re.findall(r'<script[^>]+type="application/ld\+json"[^>]*>(.*?)</script>', page, re.S | re.I):
        try:
            obj = json.loads(block)
        except ValueError:
            continue
        items = obj.get("itemListElement") if isinstance(obj, dict) else None
        if isinstance(items, list):
            for idx, entry in enumerate(items, 1):
                item = entry.get("item") if isinstance(entry, dict) else entry
                name = (item.get("name") if isinstance(item, dict) else "") or ""
                if name:
                    found.setdefault(idx, html_lib.unescape(name).strip())
    if len(found) < 2:
        raise OnlineError(
            "На этой странице Kobo не удалось автоматически разобрать список томов.\n"
            "Откройте страницу в браузере, скопируйте названия томов и вставьте их в текстовое поле ниже."
        )
    ordered = [found[k] for k in sorted(found)]
    return SeriesListResult(source="Rakuten Kobo JP", title="", author="", url=url, titles=ordered)


def fetch_series_from_url(url, check=quiet):
    """Auto-detect site from pasted URL and extract chronological series titles."""
    clean = url.strip()
    parsed = urlparse(clean)
    if parsed.scheme not in ("http", "https") or not parsed.netloc:
        raise OnlineError("Вставьте корректную ссылку, начинающуюся с https://")
    host = parsed.netloc.casefold()
    if "dlsite.com" in host:
        return fetch_dlsite_series(clean, check=check)
    if "kobo.com" in host:
        return fetch_kobo_series(clean, check=check)
    if "wikipedia.org" in host:
        from . import wiki
        m = re.search(r"/wiki/List_of_(.+)_chapters", parsed.path)
        if not m:
            raise OnlineError("Для Wikipedia нужна ссылка вида …/wiki/List_of_…_chapters")
        name = m.group(1).replace("_", " ")
        try:
            cat = wiki.fetch(wiki.Lookup(name), check)
        except ValueError as exc:
            raise OnlineError(str(exc)) from exc
        return SeriesListResult(source="Wikipedia", title=cat.title, author="",
                                url=clean, titles=list(cat.titles))
    raise OnlineError(
        "Автозагрузка по ссылке поддерживается для DLsite, Rakuten Kobo JP и Wikipedia.\n"
        "С других сайтов просто скопируйте список названий и вставьте в поле ниже."
    )


# --- Flexible pasted list parser & local library matcher ---
_LINE_PREFIX = re.compile(
    r"^\s*(?:№|#|vol\.?|volume|том|глава|выпуск|часть|ch\.?|part|ep\.?|episode)?\s*"
    r"(?:\d{1,4}(?:[.,]\d{1,2})?)\s*(?:[.):、–—-]\s*|\s+)",
    re.I,
)


def parse_flexible_toc(text):
    """Parse any pasted chapter/volume list (numbered, unnumbered, with 0 or 1.5, or copied lines)."""
    titles = []
    for raw in text.splitlines():
        line = " ".join(norm(raw).split())
        if not line:
            continue
        stripped = _LINE_PREFIX.sub("", line).strip(" -–—•·\t")
        value = stripped if stripped and canonical_title(stripped) else line
        if canonical_title(value):
            titles.append(value)
    return titles


def match_toc_to_items(toc_titles, items, author_hint=""):
    """Fast local (no-AI) matching of ordered series titles against library items.

    Returns list[list[Item]] aligned with toc_titles.
    """
    from .parser import canonical_author_key
    author_key = canonical_author_key(author_hint) if author_hint else ""
    candidates = []
    for it in items:
        if it.offline:
            continue
        if author_key and it.author and canonical_author_key(it.author) != author_key:
            continue
        candidates.append(it)

    rows = []
    for target in toc_titles:
        ct = canonical_title(target)
        matched = []
        for it in candidates:
            local_names = [it.title, *it.parsed.variants]
            if any(canonical_title(n) == ct or similar_titles(n, target) for n in local_names if n):
                matched.append(it)
        rows.append(matched)
    return rows


_HAS_JAPANESE = re.compile(r"[\u3040-\u30ff\u4e00-\u9fff]")


def _clean_lookup_query(item):
    if item.parsed.codes:
        return item.parsed.codes[0]
    raw_leaf = Path(item.path).stem if item.is_archive else Path(item.path).name
    if not item.parsed.title and not item.xml.get("Series") and item.title == Path(item.root).name:
        # Folder had no parsed title (e.g. bare chapter "1" or unclosed bracket);
        # keep real text from leaf folder name, skip bare numbers.
        leaf = re.sub(r"[\[\]{}()_~]+", " ", norm(raw_leaf))
        leaf = " ".join(leaf.split())
        if not leaf or leaf.isdigit() or len(leaf) < 3:
            return ""
        q = leaf
    else:
        q = item.title or raw_leaf or ""
    # Strip nhentai-123456 prefix, stray brackets, and standalone/leading underscores (preserve tokens like am2_00)
    q = re.sub(r"^nhentai-\d+\s*-\s*", "", q, flags=re.I)
    q = re.sub(r"[\[\]{}()]", " ", q)
    q = re.sub(r"(?:^|\s)_+|_+(?:\s|$)", " ", q)
    q = " ".join(q.split())
    return q[:90]


def _short_fallback_query(q: str) -> str:
    """Derive a shorter core title query when a long/subtitled title yields no hits."""
    if not q:
        return ""
    # Strip subtitle after ~, :, —, or 'Side Story' / 'Compilation'
    cand = re.split(r"\s*(?:~|～|[:|—–]|side\s+story|compilation|soushuuhen)\s*", q, maxsplit=1, flags=re.I)[0].strip()
    words = cand.split()
    if len(words) > 6:
        cand = " ".join(words[:5])
    if cand and cand.casefold() != q.casefold() and len(cand) >= 4:
        return cand
    return ""


def _build_finders(query, *, exhentai_cookies=None, prefer_tags=False):
    ex = (lambda q, check=quiet, limit=6: search_exhentai(q, exhentai_cookies, check=check, limit=limit)) if has_exhentai_cookies(exhentai_cookies) else None
    if _HAS_JAPANESE.search(query):
        # Always prefer DLsite + E-Hentai/ExHentai/Chaika ahead of BookWalker JP for doujin accuracy
        seq = [search_dlsite, search_ehentai, ex, search_chaika, search_bookwalker_jp, search_anilist, search_mangadex]
    else:
        seq = [search_ehentai, ex, search_chaika, search_mangaupdates, search_mangadex, search_anilist, search_bookwalker_jp]
    return tuple(f for f in seq if f is not None)


def _pick_best_hit(hits, item=None, *, prefer_tags=False):
    if not hits:
        return None
    author_hint = key(item.author) if (item is not None and item.author) else ""

    def score(h):
        author_match = 1 if (author_hint and h.author and (author_hint in key(h.author) or key(h.author) in author_hint)) else 0
        has_tags = 1 if h.tags else 0
        has_meta = 1 if (h.author or h.title_jp) else 0
        if prefer_tags:
            return (has_tags, author_match, len(h.tags), has_meta)
        return (author_match, bool(h.author), has_tags, has_meta)

    return max(hits, key=score)


def search_cascade(query, *, item=None, check=quiet, limit=6, exhentai_cookies=None):
    """Smart cascade across all sources: stops at the first reliable source with hits."""
    q = " ".join(norm(query).split())
    if item is not None and (not q or q.isdigit() or len(q) < 3):
        return search_by_cover_hash(item, check=check, limit=limit, exhentai_cookies=exhentai_cookies)
    if not q:
        return []
    codes = RJ.findall(q)
    if codes:
        hit = fetch_dlsite_work(codes[0], check=check)
        if hit:
            return [hit]
    last_err = None
    for finder in _build_finders(q, exhentai_cookies=exhentai_cookies):
        check()
        try:
            hits = finder(q, check=check, limit=limit)
        except OnlineError as exc:
            last_err = exc
            continue
        if hits:
            return hits
    if item is not None:
        try:
            cover_hits = search_by_cover_hash(item, check=check, limit=4, exhentai_cookies=exhentai_cookies)
            if cover_hits:
                return cover_hits
        except OnlineError as exc:
            last_err = last_err or exc
    if last_err:
        raise last_err
    return []


def auto_identify_item(item, check=quiet, *, exhentai_cookies=None, prefer_tags=False):
    """Find best matching OnlineHit across the smart cascade (0 AI tokens)."""
    q = _clean_lookup_query(item)
    if not q or q.isdigit() or len(q) < 3:
        hits = search_by_cover_hash(item, check=check, limit=3, exhentai_cookies=exhentai_cookies)
        return _pick_best_hit(hits, item, prefer_tags=prefer_tags)
    if item.parsed.codes:
        hit = fetch_dlsite_work(item.parsed.codes[0], check=check)
        if hit and (hit.tags if prefer_tags else (hit.author or hit.title_jp)):
            return hit
    # If title is very short and author is already known, combine for sharper hits
    query_str = f"{item.author} {q}" if (item.author and len(q) < 8 and not _HAS_JAPANESE.search(q)) else q
    short_q = _short_fallback_query(q)
    queries_to_try = [query_str] + ([short_q] if short_q and short_q.casefold() != query_str.casefold() else [])
    last_err = None
    fallback_hit = None
    for q_try in queries_to_try:
        for finder in _build_finders(q_try, exhentai_cookies=exhentai_cookies, prefer_tags=prefer_tags):
            check()
            try:
                hits = finder(q_try, check=check, limit=4)
            except OnlineError as exc:
                last_err = exc
                continue
            if hits:
                best = _pick_best_hit(hits, item, prefer_tags=prefer_tags)
                if best and best.source == "MangaUpdates" and best.extra and (not best.author or (prefer_tags and not best.tags)):
                    try:
                        best = fetch_mangaupdates_series(best.extra[0], check=check)
                    except OnlineError:
                        pass
                if best:
                    if prefer_tags:
                        if best.tags:
                            return best
                        if fallback_hit is None and (best.author or best.title_jp):
                            fallback_hit = best
                    elif best.author or best.title_jp:
                        return best
    if fallback_hit is not None:
        return fallback_hit
    # Last resort: cover image SHA-1 lookup
    try:
        cover_hits = search_by_cover_hash(item, check=check, limit=2, exhentai_cookies=exhentai_cookies)
        if cover_hits:
            best = _pick_best_hit(cover_hits, item, prefer_tags=prefer_tags)
            if best and (best.tags or best.author or best.title_jp):
                return best
    except OnlineError as exc:
        last_err = last_err or exc
    if last_err:
        raise last_err
    return None


def batch_identify_items(items, store, progress=quiet, check=quiet, *,
                         delay=1.0, exhentai_cookies=None, mode="identify", on_saved=None,
                         existing_author_map=None):
    """Autonomous 0-token batch lookup for multiple items, saving each hit immediately.

    mode='identify': fills missing authors + metadata + tags (matches existing library author format).
    mode='tags': fetches & merges tags (+ any missing JP title/date/URL/RJ) without overwriting existing authors.
    """
    from .authors import match_existing_author
    from .parser import canonical_author_key
    from .search import normalize_tags
    prefer_tags = (mode == "tags")
    author_map = dict(existing_author_map or {})
    found = 0
    skipped = 0
    errors = []
    author_suggestions = []  # items that already had a different author (for optional user confirm)
    total = len(items)
    label_prefix = "Загрузка тегов" if prefer_tags else "Поиск в сети"
    for idx, it in enumerate(items, 1):
        check()
        progress(idx - 1, total, f"{label_prefix} ({idx}/{total}, найдено {found}): {it.title[:34]}")
        try:
            hit = auto_identify_item(it, check=check, exhentai_cookies=exhentai_cookies, prefer_tags=prefer_tags)
        except OnlineError as exc:
            errors.append(str(exc))
            if len(errors) >= 3:
                raise OnlineError(str(exc)) from exc
            continue
        useful = bool(hit and (hit.tags or hit.author or hit.title_jp))
        if useful:
            matched_author = match_existing_author(hit.author, author_map) if hit.author else ""
            if matched_author and not it.author and not prefer_tags:
                fields = dict(
                    title=it.title, author=matched_author, number=it.number, volume=it.volume,
                    lang=it.lang, translator=it.translator, marker=it.marker,
                )
                store.decide("edit", it.uid, {"digest": it.digest, "fields": fields}, it.path)
                ak = canonical_author_key(matched_author)
                if ak:
                    author_map.setdefault(ak, matched_author)
            elif (matched_author and it.author and not prefer_tags
                  and canonical_author_key(matched_author) != canonical_author_key(it.author)):
                author_suggestions.append({
                    "uid": it.uid,
                    "title": it.title,
                    "current_author": it.author,
                    "found_author": matched_author,
                    "source": hit.source,
                    "url": hit.url,
                })
            existing_meta = store.get_work_meta(it.uid)
            merged_tags = normalize_tags([existing_meta.get("tags", ""), *(hit.tags or [])])
            store.save_work_meta(
                it.uid,
                title_jp=(existing_meta.get("title_jp") or hit.title_jp) or None,
                series=(existing_meta.get("series") or hit.series) or None,
                release_date=(existing_meta.get("release_date") or hit.date) or None,
                rj_code=(existing_meta.get("rj_code") or hit.rj_code) or None,
                source_url=(existing_meta.get("source_url") or hit.url) or None,
                tags=merged_tags or None,
            )
            found += 1
            if on_saved:
                on_saved(found, idx, total)
        else:
            skipped += 1
        if idx < total and delay > 0:
            step_end = time.monotonic() + delay
            while time.monotonic() < step_end:
                check()
                time.sleep(0.1)
    progress(total, total, "Готово")
    return {"found": found, "skipped": skipped, "errors": errors, "author_suggestions": author_suggestions}


def batch_fetch_tags(items, store, progress=quiet, check=quiet, *,
                     delay=1.0, exhentai_cookies=None, on_saved=None):
    """Convenience wrapper to batch-fetch online tags & metadata for any library items."""
    return batch_identify_items(
        items, store, progress, check,
        delay=delay, exhentai_cookies=exhentai_cookies, mode="tags", on_saved=on_saved,
    )
