import re
from defusedxml import ElementTree
from defusedxml.common import DefusedXmlException
from .. import diagnostics as diag

FIELDS = {
    "Series", "Title", "Writer", "Translator", "Number", "Volume",
    "Count", "PageCount", "LanguageISO", "Web", "Tags", "Genre", "Characters", "Summary",
}
LIMIT = 1024 * 1024


def read_xml_bytes(data, source_ref=None):
    if not data:
        return {}, ["Не удалось прочитать ComicInfo.xml, использовано имя папки"]
    try:
        if len(data) > LIMIT:
            if source_ref is not None:
                diag.log.warning("ComicInfo.xml больше лимита | folder=%s", diag.reference(source_ref))
            return {}, ["ComicInfo.xml больше 1 МБ"]
        root = ElementTree.fromstring(data, forbid_dtd=True)
        if root.tag.split("}")[-1].casefold() != "comicinfo":
            raise ValueError()
        info = {"urls": []}
        for node in root:
            name = node.tag.split("}")[-1]
            value = (node.text or "").strip()
            if name in FIELDS and value:
                if name == "Web":
                    info["urls"].extend(re.findall(r"https?://[^\s,;]+", value, re.I))
                else:
                    info[name] = value[:1024]
        return info, []
    except (OSError, ValueError, LookupError, DefusedXmlException, ElementTree.ParseError) as exc:
        if source_ref is not None:
            diag.fault("Не удалось прочитать ComicInfo.xml | folder=" + diag.reference(source_ref),
                       exc, warning=True)
        return {}, ["Не удалось прочитать ComicInfo.xml, использовано имя папки"]


def read_xml(path):
    if path is None:
        return {}, []
    try:
        with path.open("rb") as stream:
            data = stream.read(LIMIT + 1)
    except OSError as exc:
        diag.fault("Не удалось прочитать ComicInfo.xml | folder=" + diag.reference(path.parent),
                   exc, warning=True)
        return {}, ["Не удалось прочитать ComicInfo.xml, использовано имя папки"]
    return read_xml_bytes(data, path.parent)
