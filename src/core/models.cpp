#include "core/models.hpp"

#include <QCryptographicHash>

namespace mma::core {

namespace {

QString sha256Hex(QByteArrayView data) {
    return QString::fromLatin1(
        QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

}  // namespace

qint64 Item::totalSize() const noexcept {
    qint64 sum = 0;
    for (const Page& p : pages) {
        sum += p.size;
    }
    return sum;
}

bool Item::hashed() const noexcept {
    if (pages.empty()) {
        return false;
    }
    for (const Page& p : pages) {
        if (p.digest.isEmpty()) {
            return false;
        }
    }
    return true;
}

ComicInfo Item::comicInfo() const {
    return comicInfoFromJsonObject(xml);
}

void Item::setComicInfo(const ComicInfo& info) {
    xml = comicInfoToJsonObject(info);
}

JsonObject parsedToJson(const Parsed& p) {
    // Exact 13 keys of Python 1.8.0 Parsed dataclass (do NOT emit extra keys so Python Item.load works!)
    JsonObject obj;
    obj.insert(QStringLiteral("artist"), p.artist);
    obj.insert(QStringLiteral("author"), p.author);
    obj.insert(QStringLiteral("circle"), p.circle);
    obj.insert(QStringLiteral("codes"), toJsonArray(p.codes));
    obj.insert(QStringLiteral("lang"), p.lang);
    obj.insert(QStringLiteral("marker"), p.marker);
    obj.insert(QStringLiteral("number"), p.number);
    obj.insert(QStringLiteral("raw"), p.raw);
    obj.insert(QStringLiteral("tags"), toJsonArray(p.tags));
    obj.insert(QStringLiteral("title"), p.title);
    obj.insert(QStringLiteral("translator"), p.translator);
    obj.insert(QStringLiteral("variants"), toJsonArray(p.variants));
    obj.insert(QStringLiteral("volume"), p.volume);
    return obj;
}

Parsed parsedFromJson(const JsonObject& obj) {
    Parsed p;
    p.raw = obj.value(QStringLiteral("raw")).toString();
    p.title = obj.value(QStringLiteral("title")).toString();
    p.variants = toStringList(obj.value(QStringLiteral("variants")));
    p.author = obj.value(QStringLiteral("author")).toString();
    p.circle = obj.value(QStringLiteral("circle")).toString();
    p.artist = obj.value(QStringLiteral("artist")).toString();
    p.tags = toStringList(obj.value(QStringLiteral("tags")));
    p.lang = obj.value(QStringLiteral("lang")).toString();
    p.number = obj.value(QStringLiteral("number")).toString();
    p.marker = obj.value(QStringLiteral("marker")).toString();
    p.volume = obj.value(QStringLiteral("volume")).toString();
    p.codes = toStringList(obj.value(QStringLiteral("codes")));
    p.translator = obj.value(QStringLiteral("translator")).toString();
    p.gid = obj.value(QStringLiteral("gid")).toString();
    return p;
}

JsonObject pageToJson(const Page& p) {
    JsonObject obj;
    obj.insert(QStringLiteral("dev"), p.dev);
    obj.insert(QStringLiteral("digest"), p.digest);
    obj.insert(QStringLiteral("ino"), p.ino);
    obj.insert(QStringLiteral("mtime"), p.mtime);
    obj.insert(QStringLiteral("name"), p.name);
    obj.insert(QStringLiteral("size"), p.size);
    return obj;
}

Page pageFromJson(const JsonObject& obj) {
    Page p;
    p.name = obj.value(QStringLiteral("name")).toString();
    p.size = obj.value(QStringLiteral("size")).toInt64();
    p.mtime = obj.value(QStringLiteral("mtime")).toInt64();
    p.dev = obj.value(QStringLiteral("dev")).toUInt64();
    p.ino = obj.value(QStringLiteral("ino")).toUInt64();
    p.digest = obj.value(QStringLiteral("digest")).toString();
    return p;
}

JsonObject comicInfoToJsonObject(const ComicInfo& info) {
    if (!info.valid) {
        return {};
    }
    JsonObject obj;
    obj.insert(QStringLiteral("urls"), toJsonArray(info.urls));
    auto put = [&](const QString& k, const QString& v) {
        if (!v.isEmpty()) {
            obj.insert(k, v);
        }
    };
    put(QStringLiteral("Series"), info.series);
    put(QStringLiteral("Title"), info.title);
    put(QStringLiteral("Writer"), info.writer);
    put(QStringLiteral("Translator"), info.translator);
    put(QStringLiteral("Number"), info.number);
    put(QStringLiteral("Volume"), info.volume);
    put(QStringLiteral("Count"), info.count);
    put(QStringLiteral("PageCount"), info.pageCount);
    put(QStringLiteral("LanguageISO"), info.languageIso);
    put(QStringLiteral("Tags"), info.tags);
    put(QStringLiteral("Genre"), info.genre);
    put(QStringLiteral("Characters"), info.characters);
    put(QStringLiteral("Summary"), info.summary);
    put(QStringLiteral("ScanInformation"), info.scanInformation);
    put(QStringLiteral("AlternateSeries"), info.alternateSeries);
    put(QStringLiteral("Notes"), info.notes);
    return obj;
}

ComicInfo comicInfoFromJsonObject(const JsonObject& obj) {
    ComicInfo info;
    if (obj.empty()) {
        return info;
    }
    info.valid = true;
    info.urls = toStringList(obj.value(QStringLiteral("urls")));
    auto take = [&](const QString& k) { return obj.value(k).toString(); };
    info.series = take(QStringLiteral("Series"));
    info.title = take(QStringLiteral("Title"));
    info.writer = take(QStringLiteral("Writer"));
    info.translator = take(QStringLiteral("Translator"));
    info.number = take(QStringLiteral("Number"));
    info.volume = take(QStringLiteral("Volume"));
    info.count = take(QStringLiteral("Count"));
    info.pageCount = take(QStringLiteral("PageCount"));
    info.languageIso = take(QStringLiteral("LanguageISO"));
    info.tags = take(QStringLiteral("Tags"));
    info.genre = take(QStringLiteral("Genre"));
    info.characters = take(QStringLiteral("Characters"));
    info.summary = take(QStringLiteral("Summary"));
    info.scanInformation = take(QStringLiteral("ScanInformation"));
    info.alternateSeries = take(QStringLiteral("AlternateSeries"));
    info.notes = take(QStringLiteral("Notes"));
    return info;
}

JsonObject itemToJson(const Item& it) {
    // Exact 19 keys of Python 1.8.0 Item dataclass
    JsonObject obj;
    obj.insert(QStringLiteral("author"), it.author);
    obj.insert(QStringLiteral("conflicts"), toJsonArray(it.conflicts));
    obj.insert(QStringLiteral("digest"), it.digest);
    obj.insert(QStringLiteral("is_archive"), it.isArchive);
    obj.insert(QStringLiteral("lang"), it.lang);
    obj.insert(QStringLiteral("marker"), it.marker);
    obj.insert(QStringLiteral("number"), it.number);
    obj.insert(QStringLiteral("offline"), it.offline);

    JsonArray pagesArr;
    pagesArr.reserve(it.pages.size());
    for (const Page& p : it.pages) {
        pagesArr.emplace_back(pageToJson(p));
    }
    obj.insert(QStringLiteral("pages"), std::move(pagesArr));
    obj.insert(QStringLiteral("parsed"), parsedToJson(it.parsed));
    obj.insert(QStringLiteral("path"), it.path);
    obj.insert(QStringLiteral("release_source"), it.releaseSource);
    obj.insert(QStringLiteral("root"), it.root);
    obj.insert(QStringLiteral("title"), it.title);
    obj.insert(QStringLiteral("translator"), it.translator);
    obj.insert(QStringLiteral("uid"), it.uid);
    obj.insert(QStringLiteral("volume"), it.volume);
    obj.insert(QStringLiteral("warnings"), toJsonArray(it.warnings));
    obj.insert(QStringLiteral("xml"), it.xml);
    return obj;
}

std::optional<Item> itemFromJson(const JsonObject& obj) {
    if (!obj.contains(QStringLiteral("uid")) || !obj.contains(QStringLiteral("path"))) {
        return std::nullopt;
    }
    Item it;
    it.uid = obj.value(QStringLiteral("uid")).toString();
    it.root = obj.value(QStringLiteral("root")).toString();
    it.path = obj.value(QStringLiteral("path")).toString();
    it.parsed = parsedFromJson(obj.value(QStringLiteral("parsed")).asObject());
    it.xml = obj.value(QStringLiteral("xml")).asObject();
    const auto publication = it.xml.value(QStringLiteral("harvester_id")).toString();
    if (publication.startsWith("gid:")) it.parsed.gid = publication.mid(4);

    if (const JsonValue* pagesVal = obj.find(QStringLiteral("pages"));
        pagesVal != nullptr && pagesVal->isArray()) {
        const JsonArray& pagesArr = pagesVal->asArray();
        it.pages.reserve(pagesArr.size());
        for (const JsonValue& pv : pagesArr) {
            if (pv.isObject()) {
                it.pages.push_back(pageFromJson(pv.asObject()));
            }
        }
    }

    it.title = obj.value(QStringLiteral("title")).toString();
    it.author = obj.value(QStringLiteral("author")).toString();
    it.number = obj.value(QStringLiteral("number")).toString();
    it.volume = obj.value(QStringLiteral("volume")).toString();
    it.lang = obj.value(QStringLiteral("lang")).toString();
    it.marker = obj.value(QStringLiteral("marker")).toString();
    it.digest = obj.value(QStringLiteral("digest")).toString();
    it.warnings = toStringList(obj.value(QStringLiteral("warnings")));
    it.conflicts = toStringList(obj.value(QStringLiteral("conflicts")));
    it.offline = obj.value(QStringLiteral("offline")).toBool(false);
    it.translator = obj.value(QStringLiteral("translator")).toString();
    it.releaseSource = obj.value(QStringLiteral("release_source")).toString();
    // Legacy Item records without is_archive default cleanly to false
    it.isArchive = obj.value(QStringLiteral("is_archive")).toBool(false);
    return it;
}

std::optional<Item> itemFromJsonBytes(QByteArrayView utf8, QString* errorOut) {
    const auto parsed = parseJson(utf8, errorOut);
    if (!parsed || !parsed->isObject()) {
        return std::nullopt;
    }
    return itemFromJson(parsed->asObject());
}

QString computeMetaDigest(const std::vector<Page>& pages) {
    QByteArray fingerprint;
    for (std::size_t i = 0; i < pages.size(); ++i) {
        if (i > 0) {
            fingerprint.append('|');
        }
        fingerprint.append(pages[i].name.toUtf8());
        fingerprint.append(':');
        fingerprint.append(QByteArray::number(pages[i].size));
        fingerprint.append(':');
        fingerprint.append(QByteArray::number(pages[i].mtime));
    }
    return QStringLiteral("meta:") + sha256Hex(fingerprint);
}

QString computeItemDigest(const std::vector<Page>& pages) {
    bool allHashed = !pages.empty();
    for (const Page& p : pages) {
        if (p.digest.isEmpty()) {
            allHashed = false;
            break;
        }
    }
    if (allHashed) {
        QByteArray joined;
        joined.reserve(static_cast<qsizetype>(pages.size() * 64));
        for (const Page& p : pages) {
            joined.append(p.digest.toUtf8());
        }
        return sha256Hex(joined);
    }

    return computeMetaDigest(pages);
}

QString identifier(const JsonArray& parts) {
    return sha256Hex(dumpPythonDefaultJsonUtf8(JsonValue(parts)));
}

QString computeSeal(const JsonObject& plan) {
    JsonObject withoutSeal;
    for (const auto& [k, v] : plan.entries()) {
        if (k != QLatin1String("seal")) {
            withoutSeal.insert(k, v);
        }
    }
    return sha256Hex(dumpJsonUtf8(JsonValue(withoutSeal)));
}

JsonObject sealPlan(JsonObject plan) {
    plan.insert(QStringLiteral("seal"), computeSeal(plan));
    return plan;
}

}  // namespace mma::core
