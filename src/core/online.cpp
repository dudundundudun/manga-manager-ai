#include "core/online.hpp"

#include "core/authors.hpp"
#include "core/jp_authors.hpp"
#include "core/parser.hpp"
#include "core/scanner.hpp"
#include "core/visual_similarity.hpp"
#include "core/wiki.hpp"
#include "core/win_paths.hpp"
#include "core/zip_reader.hpp"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QEventLoop>
#include <QFile>
#include <QImage>
#include <QMutex>
#include <QMutexLocker>
#include <QNetworkAccessManager>
#include <QNetworkProxyFactory>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSet>
#include <QThread>
#include <QTimeZone>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <atomic>
#include <mutex>

namespace mma::core {

namespace {

QMutex gTransportMutex;
HttpTransport gTestTransport;

void callCancelCheck(const OnlineCancelCheck& check) {
    if (check) {
        check();
    }
}

void sleepWithCancel(int ms, const OnlineCancelCheck& check) {
    if (ms <= 0) return;
    int remaining = ms;
    while (remaining > 0) {
        callCancelCheck(check);
        const int step = std::min(remaining, 25);
        QThread::msleep(static_cast<unsigned long>(step));
        remaining -= step;
    }
    callCancelCheck(check);
}

HttpResponse executeQtNetworkRequest(const HttpRequest& req, const OnlineCancelCheck& check) {
    static std::once_flag proxyOnce;
    std::call_once(proxyOnce, []() {
        QNetworkProxyFactory::setUseSystemConfiguration(true);
    });

    callCancelCheck(check);

    HttpResponse out;
    QNetworkAccessManager nam;
    nam.setTransferTimeout(std::max(100, req.timeoutMs));

    QNetworkRequest qreq{QUrl(req.url)};
    qreq.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                      QNetworkRequest::NoLessSafeRedirectPolicy);
    qreq.setTransferTimeout(std::max(100, req.timeoutMs));
    for (auto it = req.headers.constBegin(); it != req.headers.constEnd(); ++it) {
        qreq.setRawHeader(it.key().toUtf8(), it.value().toUtf8());
    }

    QNetworkReply* reply = nullptr;
    const QString methodUpper = req.method.toUpper();
    if (methodUpper == QLatin1String("POST")) {
        reply = nam.post(qreq, req.body);
    } else if (methodUpper == QLatin1String("PUT")) {
        reply = nam.put(qreq, req.body);
    } else if (methodUpper == QLatin1String("HEAD")) {
        reply = nam.head(qreq);
    } else {
        reply = nam.get(qreq);
    }

    QEventLoop loop;
    bool timedOut = false;
    bool cancelled = false;
    bool bodyExceeded = false;
    QByteArray buffer;

    QObject::connect(reply, &QNetworkReply::readyRead, &loop, [&]() {
        if (reply->bytesAvailable() <= 0) return;
        const QByteArray chunk = reply->readAll();
        if (static_cast<qint64>(buffer.size()) + chunk.size() > req.maxBodyBytes) {
            const qint64 allowed = std::max<qint64>(0, req.maxBodyBytes - buffer.size());
            if (allowed > 0) {
                buffer.append(chunk.constData(), static_cast<qsizetype>(allowed));
            }
            bodyExceeded = true;
            reply->abort();
            return;
        }
        buffer.append(chunk);
    });

    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);

    QTimer timeoutTimer;
    timeoutTimer.setSingleShot(true);
    QObject::connect(&timeoutTimer, &QTimer::timeout, &loop, [&]() {
        timedOut = true;
        reply->abort();
        loop.quit();
    });
    timeoutTimer.start(std::max(100, req.timeoutMs));

    QTimer cancelTimer;
    cancelTimer.setInterval(40);
    QObject::connect(&cancelTimer, &QTimer::timeout, &loop, [&]() {
        if (!check) return;
        try {
            check();
        } catch (const mma::diag::CancelledError&) {
            cancelled = true;
            reply->abort();
            loop.quit();
        }
    });
    if (check) {
        cancelTimer.start();
    }

    loop.exec();
    timeoutTimer.stop();
    cancelTimer.stop();

    if (reply->bytesAvailable() > 0 && !bodyExceeded) {
        const QByteArray rest = reply->readAll();
        const qint64 allowed = std::max<qint64>(0, req.maxBodyBytes - buffer.size());
        if (allowed > 0) {
            buffer.append(rest.constData(), static_cast<qsizetype>(std::min<qint64>(allowed, rest.size())));
        }
    }

    out.cancelled = cancelled;
    out.timedOut = timedOut || reply->error() == QNetworkReply::TimeoutError;
    const QVariant statusVar = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
    if (statusVar.isValid()) {
        out.statusCode = statusVar.toInt();
    }
    out.body = std::move(buffer);
    if (!bodyExceeded && reply->error() != QNetworkReply::NoError && out.statusCode == 0) {
        out.networkError = reply->errorString();
    }

    reply->deleteLater();
    return out;
}

HttpTransport resolveTransport(const HttpFetchOptions& options) {
    if (options.transport) {
        return options.transport;
    }
    QMutexLocker locker(&gTransportMutex);
    if (gTestTransport) {
        return gTestTransport;
    }
    return executeQtNetworkRequest;
}

}  // namespace

JsonObject SiteEntry::toJson() const {
    JsonObject obj;
    obj.insert(QStringLiteral("id"), JsonValue(id));
    obj.insert(QStringLiteral("name"), JsonValue(name));
    obj.insert(QStringLiteral("category"), JsonValue(category));
    obj.insert(QStringLiteral("note"), JsonValue(note));
    obj.insert(QStringLiteral("url"), JsonValue(url));
    return obj;
}

std::optional<SiteEntry> SiteEntry::fromJson(const JsonValue& val) {
    if (!val.isObject()) return std::nullopt;
    const JsonObject& obj = val.asObject();
    SiteEntry s;
    s.id = obj.value(QStringLiteral("id")).toString().trimmed();
    s.name = obj.value(QStringLiteral("name")).toString().trimmed();
    s.category = obj.value(QStringLiteral("category")).toString().trimmed();
    s.note = obj.value(QStringLiteral("note")).toString().trimmed();
    s.url = obj.value(QStringLiteral("url")).toString().trimmed();
    if (s.name.isEmpty() || s.url.isEmpty()) {
        return std::nullopt;
    }
    if (s.category.isEmpty()) {
        s.category = QStringLiteral("order");
    }
    return s;
}

const std::vector<SiteEntry>& defaultSites() {
    static const std::vector<SiteEntry> sites = {
        {QStringLiteral("ehentai"), QStringLiteral("E-Hentai"), QStringLiteral("author"),
         QStringLiteral("Англ/ромадзи → автор, кружок и японское название"),
         QStringLiteral("https://e-hentai.org/?f_search={query}")},
        {QStringLiteral("exhentai"), QStringLiteral("ExHentai"), QStringLiteral("author"),
         QStringLiteral("Расширенный каталог E-Hentai (нужен аккаунт в браузере или cookie ниже)"),
         QStringLiteral("https://exhentai.org/?f_search={query}")},
        {QStringLiteral("chaika"), QStringLiteral("Chaika Archive"), QStringLiteral("author"),
         QStringLiteral("Архив удалённых галерей, FAKKU и Irodori (авторы, кружки, яп. названия)"),
         QStringLiteral("https://panda.chaika.moe/?title={query}")},
        {QStringLiteral("mangaupdates"), QStringLiteral("MangaUpdates"), QStringLiteral("author"),
         QStringLiteral("Энциклопедия манги: авторы, альтернативные названия, сиквелы"),
         QStringLiteral("https://www.mangaupdates.com/site/search/result?search={query}")},
        {QStringLiteral("nhentai"), QStringLiteral("nHentai"), QStringLiteral("author"),
         QStringLiteral("Переводы, теги авторов, кружков и связанных частей"),
         QStringLiteral("https://nhentai.net/search/?q={query}")},
        {QStringLiteral("hitomi"), QStringLiteral("Hitomi.la"), QStringLiteral("author"),
         QStringLiteral("Быстрый поиск переведённых додзинси и авторов"),
         QStringLiteral("https://hitomi.la/search.html?{query}")},
        {QStringLiteral("saucenao"), QStringLiteral("SauceNAO (по обложке)"), QStringLiteral("author"),
         QStringLiteral("Поиск по картинке обложки, если в имени папки нет названия"),
         QStringLiteral("https://saucenao.com/")},
        {QStringLiteral("dlsite"), QStringLiteral("DLsite (18+)"), QStringLiteral("order"),
         QStringLiteral("Главный японский каталог: официальные серии, даты выхода и коды RJ"),
         QStringLiteral("https://www.dlsite.com/maniax/fsr/=/keyword/{query_path}/order/release")},
        {QStringLiteral("bookwalker_jp"), QStringLiteral("BookWalker JP"), QStringLiteral("order"),
         QStringLiteral("Крупнейший японский магазин манги и танкобонов (авторы и тома)"),
         QStringLiteral("https://bookwalker.jp/search/?word={query}")},
        {QStringLiteral("kobo_jp"), QStringLiteral("Rakuten Kobo JP"), QStringLiteral("order"),
         QStringLiteral("Пронумерованные серии, даже если у томов совсем разные названия"),
         QStringLiteral("https://www.kobo.com/jp/ja/search?query={query}")},
        {QStringLiteral("doujinlabo"), QStringLiteral("DoujinLabo"), QStringLiteral("order"),
         QStringLiteral("Каталог кружков FANZA с датами выхода (работает без японского VPN)"),
         QStringLiteral("https://doujinlabo.jp/search?q={query}")},
        {QStringLiteral("melonbooks"), QStringLiteral("Melonbooks"), QStringLiteral("order"),
         QStringLiteral("Крупнейший каталог печатных и цифровых додзинси Японии"),
         QStringLiteral("https://www.melonbooks.co.jp/search/search.php?name={query}")},
        {QStringLiteral("fanza"), QStringLiteral("FANZA (DMM)"), QStringLiteral("order"),
         QStringLiteral("Крупнейший японский 18+ магазин (обычно нужен японский VPN)"),
         QStringLiteral("https://www.dmm.co.jp/dc/doujin/-/list/narrow/=/word={query_path}/sort=date/")},
    };
    return sites;
}

std::vector<SiteEntry> getSites(const JsonObject& configObj) {
    if (const JsonValue* saved = configObj.find(QStringLiteral("sites"));
        saved != nullptr && saved->isArray()) {
        std::vector<SiteEntry> out;
        for (const JsonValue& row : saved->asArray()) {
            if (auto entry = SiteEntry::fromJson(row); entry.has_value()) {
                out.push_back(std::move(*entry));
            }
        }
        if (!out.empty()) {
            return out;
        }
    }
    return defaultSites();
}

QString buildSiteUrl(const QString& urlTemplate, const QString& query) {
    const QString q = norm(query).simplified();
    if (urlTemplate.contains(QStringLiteral("{query_path}"))) {
        const QString encoded = QString::fromLatin1(QUrl::toPercentEncoding(q));
        QString out = urlTemplate;
        out.replace(QStringLiteral("{query_path}"), encoded);
        return out;
    }
    if (urlTemplate.contains(QStringLiteral("{query}"))) {
        // Match Python urllib.parse.quote_plus: percent-encode UTF-8, space -> '+'
        const QByteArray utf8 = q.toUtf8();
        QByteArray enc = QUrl::toPercentEncoding(q, " ");
        enc.replace(' ', '+');
        Q_UNUSED(utf8);
        QString out = urlTemplate;
        out.replace(QStringLiteral("{query}"), QString::fromLatin1(enc));
        return out;
    }
    return urlTemplate;
}

QString vpnErrorMessage(const QString& siteName, const QString& reason) {
    const QString base =
        QStringLiteral("Не удалось подключиться к %1.\n"
                       "Проверьте, включён ли VPN, и попробуйте ещё раз.")
            .arg(siteName);
    if (!reason.trimmed().isEmpty()) {
        return QStringLiteral("%1\n(%2)").arg(base, reason.trimmed());
    }
    return base;
}

void setDefaultHttpTransportForTests(HttpTransport transport) {
    QMutexLocker locker(&gTransportMutex);
    gTestTransport = std::move(transport);
}

ScopedHttpTransport::ScopedHttpTransport(HttpTransport transport) {
    QMutexLocker locker(&gTransportMutex);
    previous_ = std::move(gTestTransport);
    gTestTransport = std::move(transport);
}

ScopedHttpTransport::~ScopedHttpTransport() {
    QMutexLocker locker(&gTransportMutex);
    gTestTransport = std::move(previous_);
}

HttpResponse httpExecuteRaw(const HttpRequest& request, const OnlineCancelCheck& check) {
    callCancelCheck(check);
    const HttpTransport transport = resolveTransport({});
    return transport(request, check);
}

QByteArray httpFetchBytes(const QString& url,
                          const QString& siteName,
                          const HttpFetchOptions& options) {
    callCancelCheck(options.check);

    HttpRequest req;
    req.url = url;
    req.maxBodyBytes = options.maxBodyBytes > 0 ? options.maxBodyBytes : kDefaultMaxBodyBytes;
    req.headers.insert(QStringLiteral("User-Agent"), QString::fromUtf8(kBrowserUserAgent));
    req.headers.insert(QStringLiteral("Accept-Language"), QStringLiteral("ja,en;q=0.8,ru;q=0.6"));

    if (options.jsonBody.has_value()) {
        req.body = dumpJsonUtf8(*options.jsonBody);
        req.headers.insert(QStringLiteral("Content-Type"), QStringLiteral("application/json"));
        req.method = options.method.isEmpty() ? QStringLiteral("POST") : options.method;
    } else if (!options.rawBody.isEmpty()) {
        req.body = options.rawBody;
        req.method = options.method.isEmpty() ? QStringLiteral("POST") : options.method;
    } else {
        req.method = options.method.isEmpty() ? QStringLiteral("GET") : options.method;
    }

    for (auto it = options.headers.constBegin(); it != options.headers.constEnd(); ++it) {
        req.headers.insert(it.key(), it.value());
    }

    const HttpTransport transport = resolveTransport(options);
    QString lastNetErr;

    for (int attempt = 0; attempt < 2; ++attempt) {
        callCancelCheck(options.check);
        req.timeoutMs = (attempt == 0) ? options.firstTimeoutMs : options.retryTimeoutMs;

        HttpResponse resp;
        try {
            resp = transport(req, options.check);
        } catch (const mma::diag::CancelledError&) {
            throw;
        } catch (const std::exception& exc) {
            lastNetErr = QString::fromUtf8(exc.what());
            if (attempt == 0) {
                sleepWithCancel(options.retryDelayMs, options.check);
                continue;
            }
            break;
        }

        if (resp.cancelled) {
            throw mma::diag::CancelledError();
        }
        callCancelCheck(options.check);

        if (resp.statusCode > 0) {
            const int st = resp.statusCode;
            if (st == 200) {
                if (resp.body.size() > req.maxBodyBytes) {
                    return resp.body.left(static_cast<qsizetype>(req.maxBodyBytes));
                }
                return resp.body;
            }
            if (st == 403 || st == 429 || st == 451 || st == 503) {
                throw OnlineError(vpnErrorMessage(siteName, QStringLiteral("HTTP %1").arg(st)));
            }
            if (st == 404) {
                throw OnlineError(
                    QStringLiteral("На %1 ничего не найдено по этому адресу (404).").arg(siteName));
            }
            throw OnlineError(vpnErrorMessage(siteName, QStringLiteral("HTTP %1").arg(st)));
        }

        lastNetErr = resp.timedOut ? QStringLiteral("Превышено время ожидания")
                                   : (!resp.networkError.isEmpty() ? resp.networkError
                                                                   : QStringLiteral("Сбой соединения"));
        if (attempt == 0) {
            sleepWithCancel(options.retryDelayMs, options.check);
            continue;
        }
    }

    const mma::diag::AppError netExc(lastNetErr.toStdString(), "NetworkError");
    mma::diag::fault(QStringLiteral("Сетевая ошибка (%1)").arg(siteName), netExc, /*warning=*/true);
    throw OnlineError(vpnErrorMessage(siteName), lastNetErr.toStdString());
}

QString httpFetch(const QString& url,
                  const QString& siteName,
                  const HttpFetchOptions& options) {
    const QByteArray raw = httpFetchBytes(url, siteName, options);
    return QString::fromUtf8(raw);
}

QString htmlUnescape(const QString& text) {
    if (!text.contains(QLatin1Char('&'))) {
        return text;
    }
    static const QRegularExpression reEntity(
        QStringLiteral(R"(&(#x[0-9a-fA-F]+|#[0-9]+|[A-Za-z]+);)"));
    QString out;
    out.reserve(text.size());
    qsizetype lastPos = 0;
    auto it = reEntity.globalMatch(text);
    while (it.hasNext()) {
        const auto m = it.next();
        out.append(text.mid(lastPos, m.capturedStart() - lastPos));
        const QString ent = m.captured(1);
        QString rep;
        if (ent.startsWith(QStringLiteral("#x"), Qt::CaseInsensitive)) {
            bool ok = false;
            const uint cp = ent.mid(2).toUInt(&ok, 16);
            if (ok && cp > 0 && cp <= 0x10FFFF) rep = QString::fromUcs4(reinterpret_cast<const char32_t*>(&cp), 1);
        } else if (ent.startsWith(QLatin1Char('#'))) {
            bool ok = false;
            const uint cp = ent.mid(1).toUInt(&ok, 10);
            if (ok && cp > 0 && cp <= 0x10FFFF) rep = QString::fromUcs4(reinterpret_cast<const char32_t*>(&cp), 1);
        } else if (ent == QLatin1String("amp")) {
            rep = QStringLiteral("&");
        } else if (ent == QLatin1String("lt")) {
            rep = QStringLiteral("<");
        } else if (ent == QLatin1String("gt")) {
            rep = QStringLiteral(">");
        } else if (ent == QLatin1String("quot")) {
            rep = QStringLiteral("\"");
        } else if (ent == QLatin1String("apos")) {
            rep = QStringLiteral("'");
        } else if (ent == QLatin1String("nbsp")) {
            rep = QStringLiteral(" ");
        } else {
            rep = m.captured(0);
        }
        out.append(rep);
        lastPos = m.capturedEnd();
    }
    out.append(text.mid(lastPos));
    return out;
}

namespace {

const QStringList& exhentaiCookieKeys() {
    static const QStringList keys = {
        QStringLiteral("ipb_member_id"),
        QStringLiteral("ipb_pass_hash"),
        QStringLiteral("igneous"),
    };
    return keys;
}

QString exhentaiCookieHeader(const QMap<QString, QString>& cookies) {
    QStringList parts;
    for (const QString& k : exhentaiCookieKeys()) {
        const QString v = cookies.value(k).trimmed();
        if (!v.isEmpty()) {
            parts.append(QStringLiteral("%1=%2").arg(k, v));
        }
    }
    return parts.join(QStringLiteral("; "));
}

bool isExhentaiHostUrl(const QString& url) {
    const QString host = QUrl(url).host().toLower();
    return host == QLatin1String("exhentai.org") || host.endsWith(QStringLiteral(".exhentai.org"));
}

QString titleCaseWords(const QString& input) {
    QString out;
    out.reserve(input.size());
    bool startOfWord = true;
    for (const QChar c : input) {
        if (c.isLetterOrNumber()) {
            out.append(startOfWord ? c.toUpper() : c.toLower());
            startOfWord = false;
        } else {
            out.append(c);
            startOfWord = true;
        }
    }
    return out;
}

QString quotePlusUtf8(const QString& s) {
    QByteArray enc = QUrl::toPercentEncoding(s, " ");
    enc.replace(' ', '+');
    return QString::fromLatin1(enc);
}

QString formatUnixDateUtc(qint64 epochSecs) {
    if (epochSecs <= 0) return {};
    return QDateTime::fromSecsSinceEpoch(epochSecs, QTimeZone::utc()).toString(QStringLiteral("yyyy-MM-dd"));
}

struct EhGalleryPair {
    qint64 gid = 0;
    QString token;
};

std::vector<EhGalleryPair> extractEhPairs(const QString& pageHtml, int limit) {
    static const QRegularExpression reGallery(
        QStringLiteral(R"(https?://(?:e-hentai|exhentai)\.org/g/(\d+)/([0-9a-f]+)/)"),
        QRegularExpression::CaseInsensitiveOption);
    std::vector<EhGalleryPair> pairs;
    QSet<qint64> seen;
    auto it = reGallery.globalMatch(pageHtml);
    while (it.hasNext() && static_cast<int>(pairs.size()) < limit) {
        const auto m = it.next();
        bool ok = false;
        const qint64 gid = m.captured(1).toLongLong(&ok);
        if (ok && !seen.contains(gid)) {
            seen.insert(gid);
            pairs.push_back({gid, m.captured(2)});
        }
    }
    return pairs;
}

std::vector<OnlineHit> fetchEhGdata(const std::vector<EhGalleryPair>& pairs,
                                    const QString& host,
                                    const QString& sourceName,
                                    const OnlineCancelCheck& check,
                                    const HttpTransport& transport) {
    if (pairs.empty()) {
        return {};
    }
    JsonArray gidList;
    gidList.reserve(pairs.size());
    for (const EhGalleryPair& p : pairs) {
        JsonArray row;
        row.emplace_back(p.gid);
        row.emplace_back(p.token);
        gidList.emplace_back(std::move(row));
    }
    JsonObject reqBody;
    reqBody.insert(QStringLiteral("method"), JsonValue(QStringLiteral("gdata")));
    reqBody.insert(QStringLiteral("gidlist"), JsonValue(std::move(gidList)));
    reqBody.insert(QStringLiteral("namespace"), JsonValue(static_cast<qint64>(1)));

    // NOTE: api.e-hentai.org is NEVER given ExHentai cookies (strict credential host isolation!)
    HttpFetchOptions opts;
    opts.jsonBody = JsonValue(std::move(reqBody));
    opts.check = check;
    opts.transport = transport;
    const QString rawApi = httpFetch(QStringLiteral("https://api.e-hentai.org/api.php"), sourceName, opts);

    const auto parsed = parseJson(rawApi);
    if (!parsed.has_value() || !parsed->isObject()) {
        throw OnlineError(QStringLiteral("%1 вернул неожиданный ответ.").arg(sourceName));
    }
    const JsonValue* metaVal = parsed->asObject().find(QStringLiteral("gmetadata"));
    if (metaVal == nullptr || !metaVal->isArray()) {
        return {};
    }

    std::vector<OnlineHit> hits;
    for (const JsonValue& entry : metaVal->asArray()) {
        if (!entry.isObject()) continue;
        const JsonObject& meta = entry.asObject();
        if (meta.find(QStringLiteral("error")) != nullptr) continue;

        QStringList artists;
        QStringList groups;
        QStringList cleanTags;
        if (const JsonValue* tv = meta.find(QStringLiteral("tags")); tv != nullptr && tv->isArray()) {
            for (const JsonValue& tVal : tv->asArray()) {
                const QString t = tVal.toString();
                if (t.startsWith(QStringLiteral("artist:"))) {
                    const QString a = titleCaseWords(t.mid(7));
                    if (!a.isEmpty() && !artists.contains(a) && artists.size() < 2) artists.append(a);
                } else if (t.startsWith(QStringLiteral("group:"))) {
                    const QString g = titleCaseWords(t.mid(6));
                    if (!g.isEmpty() && !groups.contains(g) && groups.size() < 2) groups.append(g);
                } else if (!t.startsWith(QStringLiteral("language:")) &&
                           !t.startsWith(QStringLiteral("reclass:"))) {
                    const qsizetype colon = t.indexOf(QLatin1Char(':'));
                    const QString ct = colon >= 0 ? t.mid(colon + 1) : t;
                    if (!ct.isEmpty() && cleanTags.size() < 24) cleanTags.append(ct);
                }
            }
        }

        const QString artist = artists.join(QStringLiteral(", "));
        const QString circle = groups.join(QStringLiteral(", "));
        const QString author =
            (!circle.isEmpty() && !artist.isEmpty())
                ? QStringLiteral("%1 (%2)").arg(circle, artist)
                : (!artist.isEmpty() ? artist : circle);

        QString posted;
        const JsonValue* pv = meta.find(QStringLiteral("posted"));
        if (pv != nullptr) {
            if (pv->isInteger()) {
                posted = formatUnixDateUtc(pv->toInt64(0));
            } else if (pv->isString()) {
                bool ok = false;
                const qint64 secs = pv->toString().toLongLong(&ok);
                if (ok) posted = formatUnixDateUtc(secs);
            }
        }

        int pages = 0;
        if (const JsonValue* fv = meta.find(QStringLiteral("filecount")); fv != nullptr) {
            if (fv->isInteger()) {
                pages = static_cast<int>(fv->toInt64(0));
            } else if (fv->isString()) {
                pages = fv->toString().toInt();
            }
        }

        QString gidStr;
        if (const JsonValue* gv = meta.find(QStringLiteral("gid")); gv != nullptr) {
            gidStr = gv->isInteger() ? QString::number(gv->toInt64(0)) : gv->toString();
        }
        const QString token = meta.value(QStringLiteral("token")).toString();

        OnlineHit h;
        h.source = sourceName;
        h.title = htmlUnescape(meta.value(QStringLiteral("title")).toString());
        h.titleJp = htmlUnescape(meta.value(QStringLiteral("title_jpn")).toString());
        h.author = author;
        h.circle = circle;
        h.artist = artist;
        h.date = posted;
        h.pages = pages;
        h.url = QStringLiteral("https://%1/g/%2/%3/").arg(host, gidStr, token);
        h.coverUrl = meta.value(QStringLiteral("thumb")).toString().trimmed();
        h.tags = cleanTags;
        hits.push_back(std::move(h));
    }
    return hits;
}

}  // namespace

QMap<QString, QString> parseExhentaiCookies(const QString& rawText) {
    const QString text = rawText.trimmed();
    if (text.isEmpty()) {
        return {};
    }
    QMap<QString, QString> found;

    // 1) Cookie-Editor JSON export (list of cookie dicts or flat dict)
    if (text.startsWith(QLatin1Char('[')) || text.startsWith(QLatin1Char('{'))) {
        if (const auto parsed = parseJson(text); parsed.has_value()) {
            if (parsed->isArray()) {
                for (const JsonValue& entry : parsed->asArray()) {
                    if (!entry.isObject()) continue;
                    const QString name = entry.asObject().value(QStringLiteral("name")).toString().trimmed();
                    const QString val = entry.asObject().value(QStringLiteral("value")).toString().trimmed();
                    if (exhentaiCookieKeys().contains(name) && !val.isEmpty()) {
                        found.insert(name, val);
                    }
                }
            } else if (parsed->isObject()) {
                for (const QString& k : exhentaiCookieKeys()) {
                    const QString val = parsed->asObject().value(k).toString().trimmed();
                    if (!val.isEmpty()) {
                        found.insert(k, val);
                    }
                }
            }
            if (!found.isEmpty()) {
                return found;
            }
        }
    }

    // 2) Netscape cookie format (tab-separated lines: domain flag path secure expiry name value)
    for (const QString& rawLine : text.split(QLatin1Char('\n'))) {
        const QString s = rawLine.trimmed();
        if (s.isEmpty() || s.startsWith(QLatin1Char('#'))) continue;
        const QStringList cols = s.split(QLatin1Char('\t'));
        if (cols.size() >= 7) {
            const QString name = cols[5].trimmed();
            const QString val = cols[6].trimmed();
            if (exhentaiCookieKeys().contains(name) && !val.isEmpty()) {
                found.insert(name, val);
            }
        }
    }
    if (!found.isEmpty()) {
        return found;
    }

    // 3) Header String ("Cookie: igneous=...; ipb_member_id=...; ipb_pass_hash=...") or key=value pairs
    QString cleaned = text;
    static const QRegularExpression reCookieLead(
        QStringLiteral(R"(^cookie\s*:\s*)"), QRegularExpression::CaseInsensitiveOption);
    cleaned.remove(reCookieLead);

    for (const QString& k : exhentaiCookieKeys()) {
        const QRegularExpression reKv(
            QStringLiteral(R"((?:^|[;\s,])%1\s*=\s*([^\s;,"']+))").arg(QRegularExpression::escape(k)));
        const auto m = reKv.match(cleaned);
        if (m.hasMatch()) {
            found.insert(k, m.captured(1).trimmed());
        }
    }
    return found;
}

bool hasExhentaiCookies(const QMap<QString, QString>& cookies) {
    return !cookies.value(QStringLiteral("ipb_member_id")).trimmed().isEmpty() &&
           !cookies.value(QStringLiteral("ipb_pass_hash")).trimmed().isEmpty();
}

QPair<bool, QString> testExhentaiCookies(const QMap<QString, QString>& cookies,
                                         const OnlineCancelCheck& check,
                                         const HttpTransport& transport) {
    if (!hasExhentaiCookies(cookies)) {
        return {false, QStringLiteral("Заполните хотя бы ipb_member_id и ipb_pass_hash.")};
    }
    const QString url = QStringLiteral("https://exhentai.org/");
    HttpFetchOptions opts;
    if (isExhentaiHostUrl(url)) {
        opts.headers.insert(QStringLiteral("Cookie"), exhentaiCookieHeader(cookies));
    }
    opts.check = check;
    opts.transport = transport;
    try {
        const QString page = httpFetch(url, QStringLiteral("ExHentai"), opts);
        const QString headCf = page.left(800).toLower();
        if (headCf.contains(QStringLiteral("<html")) &&
            (page.contains(QStringLiteral("exhentai.org/g/")) || headCf.contains(QStringLiteral("exhentai.org")))) {
            return {true, QStringLiteral("Подключение к ExHentai работает!")};
        }
        return {false, QStringLiteral("ExHentai отклонил эти cookie — проверьте значения (особенно igneous).")};
    } catch (const OnlineError& exc) {
        return {false, QString::fromUtf8(exc.what())};
    }
}

std::vector<OnlineHit> searchEHentai(const QString& query,
                                     int limit,
                                     const OnlineCancelCheck& check,
                                     const HttpTransport& transport) {
    const QString q = norm(query).simplified();
    if (q.isEmpty()) {
        return {};
    }
    const QString searchUrl = QStringLiteral("https://e-hentai.org/?f_search=%1").arg(quotePlusUtf8(q));
    HttpFetchOptions opts;
    opts.check = check;
    opts.transport = transport;
    const QString page = httpFetch(searchUrl, QStringLiteral("E-Hentai"), opts);
    return fetchEhGdata(extractEhPairs(page, limit), QStringLiteral("e-hentai.org"),
                        QStringLiteral("E-Hentai"), check, transport);
}

std::vector<OnlineHit> searchExHentai(const QString& query,
                                      const QMap<QString, QString>& cookies,
                                      int limit,
                                      const OnlineCancelCheck& check,
                                      const HttpTransport& transport) {
    const QString q = norm(query).simplified();
    if (q.isEmpty() || !hasExhentaiCookies(cookies)) {
        return {};
    }
    const QString url = QStringLiteral("https://exhentai.org/?f_search=%1").arg(quotePlusUtf8(q));
    HttpFetchOptions opts;
    // Strict host isolation: attach Cookie header ONLY to exhentai.org!
    if (isExhentaiHostUrl(url)) {
        opts.headers.insert(QStringLiteral("Cookie"), exhentaiCookieHeader(cookies));
    }
    opts.check = check;
    opts.transport = transport;
    const QString page = httpFetch(url, QStringLiteral("ExHentai"), opts);
    const QString headCf = page.left(600).toLower();
    if (!headCf.contains(QStringLiteral("<html")) && !headCf.contains(QStringLiteral("<!doctype"))) {
        throw OnlineError(QStringLiteral(
            "ExHentai не принял cookie (вернул заглушку вместо каталога).\n"
            "Проверьте ipb_member_id, ipb_pass_hash и igneous в Настройках → Сайты."));
    }
    return fetchEhGdata(extractEhPairs(page, limit), QStringLiteral("exhentai.org"),
                        QStringLiteral("ExHentai"), check, transport);
}

std::vector<OnlineHit> searchChaika(const QString& query,
                                    int limit,
                                    const OnlineCancelCheck& check,
                                    const HttpTransport& transport) {
    const QString q = norm(query).simplified();
    if (q.isEmpty()) {
        return {};
    }
    const QString url = QStringLiteral("https://panda.chaika.moe/jsearch/?gsp=&title=%1").arg(quotePlusUtf8(q));
    HttpFetchOptions opts;
    opts.headers.insert(QStringLiteral("User-Agent"), QString::fromUtf8(kApiUserAgent));
    opts.headers.insert(QStringLiteral("Accept"), QStringLiteral("application/json"));
    opts.check = check;
    opts.transport = transport;
    const QString raw = httpFetch(url, QStringLiteral("Chaika Archive"), opts);

    const auto parsed = parseJson(raw);
    if (!parsed.has_value() || !parsed->isObject()) {
        throw OnlineError(QStringLiteral("Chaika Archive вернул неожиданный ответ."));
    }
    const JsonValue* galVal = parsed->asObject().find(QStringLiteral("galleries"));
    if (galVal == nullptr || !galVal->isArray()) {
        return {};
    }

    std::vector<OnlineHit> hits;
    for (const JsonValue& row : galVal->asArray()) {
        if (static_cast<int>(hits.size()) >= limit) break;
        if (!row.isObject()) continue;
        const JsonObject& g = row.asObject();
        const QString title = htmlUnescape(g.value(QStringLiteral("title")).toString()).trimmed();
        if (title.isEmpty()) continue;

        QStringList artists;
        QStringList groups;
        QStringList cleanTags;
        if (const JsonValue* tv = g.find(QStringLiteral("tags")); tv != nullptr && tv->isArray()) {
            for (const JsonValue& tVal : tv->asArray()) {
                const QString t = tVal.toString();
                if (t.startsWith(QStringLiteral("artist:"))) {
                    QString a = t.mid(7);
                    a.replace(QLatin1Char('_'), QLatin1Char(' '));
                    a = titleCaseWords(a);
                    if (!a.isEmpty() && !artists.contains(a) && artists.size() < 2) artists.append(a);
                } else if (t.startsWith(QStringLiteral("group:"))) {
                    QString grp = t.mid(6);
                    grp.replace(QLatin1Char('_'), QLatin1Char(' '));
                    grp = titleCaseWords(grp);
                    if (!grp.isEmpty() && !groups.contains(grp) && groups.size() < 2) groups.append(grp);
                } else if (!t.startsWith(QStringLiteral("language:")) &&
                           !t.startsWith(QStringLiteral("publisher:"))) {
                    const qsizetype colon = t.indexOf(QLatin1Char(':'));
                    QString ct = colon >= 0 ? t.mid(colon + 1) : t;
                    ct.replace(QLatin1Char('_'), QLatin1Char(' '));
                    if (!ct.isEmpty() && cleanTags.size() < 24) cleanTags.append(ct);
                }
            }
        }

        const QString artist = artists.join(QStringLiteral(", "));
        const QString circle = groups.join(QStringLiteral(", "));
        const QString author =
            (!circle.isEmpty() && !artist.isEmpty())
                ? QStringLiteral("%1 (%2)").arg(circle, artist)
                : (!artist.isEmpty() ? artist : circle);

        QString dateStr;
        if (const JsonValue* pv = g.find(QStringLiteral("posted")); pv != nullptr && pv->isInteger()) {
            dateStr = formatUnixDateUtc(pv->toInt64(0));
        }

        QString href = g.value(QStringLiteral("url")).toString();
        if (href.isEmpty()) {
            if (const JsonValue* idv = g.find(QStringLiteral("id")); idv != nullptr) {
                const QString idStr = idv->isInteger() ? QString::number(idv->toInt64(0)) : idv->toString();
                if (!idStr.isEmpty()) {
                    href = QStringLiteral("https://panda.chaika.moe/gallery/%1/").arg(idStr);
                }
            }
        }

        OnlineHit h;
        h.source = QStringLiteral("Chaika");
        h.title = title;
        h.titleJp = htmlUnescape(g.value(QStringLiteral("title_jpn")).toString()).trimmed();
        h.author = author;
        h.circle = circle;
        h.artist = artist;
        h.date = dateStr;
        h.pages = static_cast<int>(g.value(QStringLiteral("filecount")).toInt64(0));
        h.url = href;
        h.coverUrl = g.value(QStringLiteral("thumb")).toString().trimmed();
        h.tags = cleanTags;
        hits.push_back(std::move(h));
    }
    return hits;
}

std::vector<OnlineHit> searchByCoverHash(const Item& item,
                                         int limit,
                                         const QMap<QString, QString>& exhentaiCookies,
                                         const OnlineCancelCheck& check,
                                         const HttpTransport& transport) {
    if (item.offline || item.pages.empty()) {
        return {};
    }
    callCancelCheck(check);

    QByteArray rawCover;
    try {
        if (item.isArchive) {
            ZipReader zr(item.path);
            rawCover = zr.readEntryBytes(item.pages.front().name);
        } else {
            QFile f(toWinLongPath(winJoinPath(item.path, item.pages.front().name)));
            if (!f.open(QIODevice::ReadOnly)) {
                throw OnlineError(QStringLiteral("Не удалось прочитать файл обложки для поиска по хэшу."));
            }
            rawCover = f.readAll();
        }
    } catch (const OnlineError&) {
        throw;
    } catch (const std::exception&) {
        throw OnlineError(QStringLiteral("Не удалось прочитать файл обложки для поиска по хэшу."));
    }

    if (rawCover.isEmpty()) {
        throw OnlineError(QStringLiteral("Не удалось прочитать файл обложки для поиска по хэшу."));
    }

    // Only the SHA-1 hash is transmitted in the GET query; image bytes are NEVER uploaded!
    const QString sha1 = QString::fromLatin1(
        QCryptographicHash::hash(rawCover, QCryptographicHash::Sha1).toHex());

    const QString url = QStringLiteral("https://e-hentai.org/?f_shash=%1&fs_similar=1&fs_covers=1").arg(sha1);
    HttpFetchOptions ehOpts;
    ehOpts.check = check;
    ehOpts.transport = transport;
    const QString page = httpFetch(url, QStringLiteral("E-Hentai (по обложке)"), ehOpts);
    auto hits = fetchEhGdata(extractEhPairs(page, limit), QStringLiteral("e-hentai.org"),
                             QStringLiteral("E-Hentai (обложка)"), check, transport);
    if (!hits.empty()) {
        return hits;
    }

    if (hasExhentaiCookies(exhentaiCookies)) {
        const QString exUrl =
            QStringLiteral("https://exhentai.org/?f_shash=%1&fs_similar=1&fs_covers=1").arg(sha1);
        HttpFetchOptions exOpts;
        if (isExhentaiHostUrl(exUrl)) {
            exOpts.headers.insert(QStringLiteral("Cookie"), exhentaiCookieHeader(exhentaiCookies));
        }
        exOpts.check = check;
        exOpts.transport = transport;
        const QString exPage = httpFetch(exUrl, QStringLiteral("ExHentai (по обложке)"), exOpts);
        if (exPage.left(600).toLower().contains(QStringLiteral("<html"))) {
            auto exHits = fetchEhGdata(extractEhPairs(exPage, limit), QStringLiteral("exhentai.org"),
                                       QStringLiteral("ExHentai (обложка)"), check, transport);
            if (!exHits.empty()) {
                return exHits;
            }
        }
    }
    return {};
}

// ============================================================================
// F05: Series Catalogs (DLsite, Kobo JP, MangaUpdates, MangaDex, AniList, BookWalker JP, Wikipedia URL)
// ============================================================================

namespace {

bool containsJapanese(const QString& s) {
    static const QRegularExpression reJp(QStringLiteral("[\\x{3040}-\\x{30ff}\\x{4e00}-\\x{9fff}]"));
    return reJp.match(s).hasMatch();
}

QString stripHtmlTags(const QString& raw) {
    static const QRegularExpression reTag(QStringLiteral("<[^>]+>"));
    QString s = raw;
    s.remove(reTag);
    return htmlUnescape(s).simplified();
}

QString formatParsedDate(int y, int mo, int d) {
    if (y < 1980 || y > 2099 || mo < 1 || mo > 12) {
        return {};
    }
    if (d >= 1 && d <= 31) {
        return QStringLiteral("%1-%2-%3")
            .arg(y, 4, 10, QLatin1Char('0'))
            .arg(mo, 2, 10, QLatin1Char('0'))
            .arg(d, 2, 10, QLatin1Char('0'));
    }
    return QStringLiteral("%1-%2")
        .arg(y, 4, 10, QLatin1Char('0'))
        .arg(mo, 2, 10, QLatin1Char('0'));
}

QString extractJapaneseDate(const QString& rawText) {
    if (rawText.isEmpty()) {
        return {};
    }
    const QString text = stripHtmlTags(rawText);
    // 1) Prefer explicitly labeled release/publication dates on JP store pages
    static const QRegularExpression reLabeled(
        QStringLiteral("(?:\\x{914D}\\x{4FE1}\\x{958B}\\x{59CB}\\x{65E5}|"
                       "\\x{767A}\\x{58F2}\\x{65E5}|"
                       "\\x{914D}\\x{4FE1}\\x{65E5}|"
                       "\\x{8CA9}\\x{58F2}\\x{6307}\\x{5B9A}\\x{65E5}|"
                       "\\x{8CA9}\\x{58F2}\\x{65E5}|"
                       "\\x{516C}\\x{958B}\\x{65E5}|"
                       "datePublished|releaseDate)[^0-9]{0,28}"
                       "(20\\d{2}|199\\d)\\s*[\\x{5E74}/\\-.]\\s*(\\d{1,2})(?:\\s*[\\x{6708}/\\-.]\\s*(\\d{1,2}))?"),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = reLabeled.match(text); m.hasMatch()) {
        const QString formatted = formatParsedDate(m.captured(1).toInt(), m.captured(2).toInt(),
                                                   m.captured(3).isEmpty() ? 0 : m.captured(3).toInt());
        if (!formatted.isEmpty()) return formatted;
    }
    // 2) Japanese kanji date (YYYY年MM月DD日 or YYYY年MM月)
    static const QRegularExpression reKanji(
        QStringLiteral("(20\\d{2}|199\\d)\\s*\\x{5E74}\\s*(\\d{1,2})\\s*\\x{6708}(?:\\s*(\\d{1,2})\\s*\\x{65E5})?"));
    if (const auto m = reKanji.match(text); m.hasMatch()) {
        const QString formatted = formatParsedDate(m.captured(1).toInt(), m.captured(2).toInt(),
                                                   m.captured(3).isEmpty() ? 0 : m.captured(3).toInt());
        if (!formatted.isEmpty()) return formatted;
    }
    // 3) Full numeric ISO/slash date (YYYY-MM-DD or YYYY/MM/DD)
    static const QRegularExpression reNumeric(
        QStringLiteral("\\b(20\\d{2}|199\\d)[/-](\\d{1,2})[/-](\\d{1,2})\\b"));
    if (const auto m = reNumeric.match(text); m.hasMatch()) {
        const QString formatted = formatParsedDate(m.captured(1).toInt(), m.captured(2).toInt(), m.captured(3).toInt());
        if (!formatted.isEmpty()) return formatted;
    }
    return {};
}

bool isCancelOnlineError(const OnlineError& exc) {
    const QString msg = QString::fromUtf8(exc.what()).toLower();
    return msg.contains(QStringLiteral("остановлен")) || msg.contains(QStringLiteral("отменен"));
}

QString normalizeAbsUrl(const QString& baseOrigin, const QString& href) {
    const QString h = htmlUnescape(href).trimmed();
    if (h.isEmpty()) return {};
    if (h.startsWith(QStringLiteral("http://")) || h.startsWith(QStringLiteral("https://"))) {
        return h;
    }
    if (h.startsWith(QStringLiteral("//"))) {
        return QStringLiteral("https:") + h;
    }
    if (h.startsWith(QLatin1Char('/'))) {
        return baseOrigin + h;
    }
    return baseOrigin + QLatin1Char('/') + h;
}

const QSet<QString>& dlsiteNonComicTypes() {
    static const QSet<QString> s = {
        QStringLiteral("SOU"), QStringLiteral("MUS"), QStringLiteral("MOV"),
        QStringLiteral("RPG"), QStringLiteral("ADV"), QStringLiteral("ACN"),
        QStringLiteral("SLN"), QStringLiteral("STG"), QStringLiteral("PZL"),
        QStringLiteral("TBL"), QStringLiteral("TYP"), QStringLiteral("QIZ"),
        QStringLiteral("TOL"),
    };
    return s;
}

}  // namespace

std::optional<OnlineHit> fetchDlsiteWork(const QString& rjCode,
                                         bool comicOnly,
                                         const OnlineCancelCheck& check,
                                         const HttpTransport& transport) {
    const QString code = rjCode.trimmed().toUpper();
    static const QRegularExpression reCode(QStringLiteral("\\A[RVB]J\\d{6,8}\\z"));
    if (!reCode.match(code).hasMatch()) {
        throw OnlineError(QStringLiteral("Неверный код DLsite (ожидается, например, RJ01234567)."));
    }
    const QString site = (code[0] == QLatin1Char('B')) ? QStringLiteral("books")
                         : (code[0] == QLatin1Char('V')) ? QStringLiteral("pro")
                                                         : QStringLiteral("maniax");

    HttpFetchOptions opts;
    opts.headers.insert(QStringLiteral("Accept"), QStringLiteral("application/json"));
    opts.check = check;
    opts.transport = transport;
    const QString raw = httpFetch(
        QStringLiteral("https://www.dlsite.com/%1/api/=/product.json?workno=%2").arg(site, code),
        QStringLiteral("DLsite"), opts);

    const auto parsed = parseJson(raw);
    if (!parsed.has_value() || !parsed->isArray()) {
        throw OnlineError(QStringLiteral("DLsite вернул неожиданный ответ."));
    }
    const JsonArray& arr = parsed->asArray();
    if (arr.empty() || !arr[0].isObject()) {
        return std::nullopt;
    }

    const JsonObject& item = arr[0].asObject();
    const QString workType = item.value(QStringLiteral("work_type")).toString().toUpper();
    if (comicOnly && dlsiteNonComicTypes().contains(workType)) {
        return std::nullopt;
    }

    const QString seriesId = item.value(QStringLiteral("series_id")).toString();
    const QString seriesName = htmlUnescape(item.value(QStringLiteral("series_name")).toString());
    const QString maker = htmlUnescape(item.value(QStringLiteral("maker_name")).toString());

    QStringList artists;
    if (const JsonValue* cv = item.find(QStringLiteral("creaters")); cv != nullptr && cv->isObject()) {
        const JsonObject& creaters = cv->asObject();
        for (const char* role : {"illust", "story", "author", "created_by"}) {
            if (const JsonValue* rv = creaters.find(QString::fromLatin1(role)); rv != nullptr && rv->isArray()) {
                for (const JsonValue& pVal : rv->asArray()) {
                    if (!pVal.isObject()) continue;
                    const QString name = pVal.asObject().value(QStringLiteral("name")).toString().trimmed();
                    if (!name.isEmpty() && !artists.contains(name) && artists.size() < 2) {
                        artists.append(name);
                    }
                }
            }
        }
    }
    const QString artist = artists.join(QStringLiteral(", "));
    const QString author =
        (!maker.isEmpty() && !artist.isEmpty() && casefold(artist) != casefold(maker))
            ? QStringLiteral("%1 (%2)").arg(maker, artist)
            : (!maker.isEmpty() ? maker : artist);

    const QString regDate = item.value(QStringLiteral("regist_date")).toString().left(10);
    const QString seriesUrl =
        seriesId.isEmpty()
            ? QString()
            : QStringLiteral("https://www.dlsite.com/%1/works/series/=/series_id/%2").arg(site, seriesId);

    QStringList dlGenres;
    if (const JsonValue* gv = item.find(QStringLiteral("genres")); gv != nullptr && gv->isArray()) {
        for (const JsonValue& gVal : gv->asArray()) {
            if (!gVal.isObject()) continue;
            const QString gn = gVal.asObject().value(QStringLiteral("name")).toString().trimmed();
            if (!gn.isEmpty() && !dlGenres.contains(gn) && dlGenres.size() < 14) {
                dlGenres.append(gn);
            }
        }
    }

    int pageCount = 0;
    if (const JsonValue* pv = item.find(QStringLiteral("page_count")); pv != nullptr) {
        pageCount = pv->isInteger() ? static_cast<int>(pv->toInt64(0)) : pv->toString().toInt();
    }

    const QString workName = htmlUnescape(item.value(QStringLiteral("work_name")).toString());
    OnlineHit hit;
    hit.source = QStringLiteral("DLsite");
    hit.title = workName;
    hit.titleJp = workName;
    hit.author = author;
    hit.circle = maker;
    hit.artist = artist;
    hit.series = seriesName;
    hit.seriesUrl = seriesUrl;
    hit.date = regDate;
    hit.pages = pageCount;
    hit.url = QStringLiteral("https://www.dlsite.com/%1/work/=/product_id/%2.html").arg(site, code);
    hit.rjCode = code;
    if (const JsonValue* imgVal = item.find(QStringLiteral("image_main")); imgVal != nullptr && imgVal->isObject()) {
        QString imgUrl = imgVal->asObject().value(QStringLiteral("url")).toString().trimmed();
        if (imgUrl.startsWith(QStringLiteral("//"))) {
            imgUrl.prepend(QStringLiteral("https:"));
        }
        hit.coverUrl = imgUrl;
    }
    hit.tags = dlGenres;
    return hit;
}

namespace {

QStringList findDlsiteProductCodes(const QString& text) {
    static const QRegularExpression reCode(
        QStringLiteral("\\b[RVB]J\\d{6,8}(?!\\d)"),
        QRegularExpression::CaseInsensitiveOption);
    QStringList out;
    QSet<QString> seen;
    auto it = reCode.globalMatch(text);
    while (it.hasNext()) {
        const QString code = it.next().captured(0).toUpper();
        if (!seen.contains(code)) {
            seen.insert(code);
            out.append(code);
        }
    }
    return out;
}

std::vector<OnlineHit> searchDlsiteSection(const QString& query,
                                           const QString& siteSection,
                                           int limit,
                                           const OnlineCancelCheck& check,
                                           const HttpTransport& transport) {
    const QString q = norm(query).simplified();
    if (q.isEmpty()) {
        return {};
    }
    const QStringList directCodes = findDlsiteProductCodes(q);
    if (!directCodes.isEmpty()) {
        const auto hit = fetchDlsiteWork(directCodes.first(), /*comicOnly=*/false, check, transport);
        if (hit.has_value()) {
            return {*hit};
        }
        return {};
    }

    const QString encoded = QString::fromLatin1(QUrl::toPercentEncoding(q));
    static const QRegularExpression reList(
        QStringLiteral("id=\"search_result_list\"(.*?)(?:<!-- /#search_result_list -->|class=\"page_bottom\"|</section>)"),
        QRegularExpression::DotMatchesEverythingOption | QRegularExpression::CaseInsensitiveOption);

    const QString sectionUrl = QStringLiteral(
        "https://www.dlsite.com/%1/fsr/=/work_type_category[0]/comic/keyword/%2/order/release")
                                   .arg(siteSection, encoded);
    HttpFetchOptions opts;
    opts.check = check;
    opts.transport = transport;
    const QString page = httpFetch(sectionUrl, QStringLiteral("DLsite"), opts);
    if (page.contains(QStringLiteral("該当する作品はありません")) ||
        page.contains(QStringLiteral("search_result_nothing"))) {
        return {};
    }
    const auto mList = reList.match(page);
    const QString scope = mList.hasMatch() ? mList.captured(1) : page;

    const QStringList foundCodes = findDlsiteProductCodes(scope);
    std::vector<OnlineHit> sectionHits;
    for (const QString& code : foundCodes) {
        if (static_cast<int>(sectionHits.size()) >= limit) break;
        callCancelCheck(check);
        try {
            if (auto h = fetchDlsiteWork(code, /*comicOnly=*/true, check, transport); h.has_value()) {
                sectionHits.push_back(std::move(*h));
            }
        } catch (const OnlineError& exc) {
            if (isCancelOnlineError(exc)) throw;
            continue;
        }
    }
    return sectionHits;
}

}  // namespace

std::vector<OnlineHit> searchDlsite(const QString& query,
                                    int limit,
                                    const OnlineCancelCheck& check,
                                    const HttpTransport& transport) {
    return searchDlsiteSection(query, QStringLiteral("maniax"), limit, check, transport);
}

std::vector<OnlineHit> searchDlsiteBooks(const QString& query,
                                         int limit,
                                         const OnlineCancelCheck& check,
                                         const HttpTransport& transport) {
    return searchDlsiteSection(query, QStringLiteral("books"), limit, check, transport);
}

SeriesListResult fetchDlsiteSeries(const QString& seriesUrlOrId,
                                   const OnlineCancelCheck& check,
                                   const HttpTransport& transport) {
    static const QRegularExpression reSri(QStringLiteral("(SRI\\d+)"), QRegularExpression::CaseInsensitiveOption);
    const auto mSri = reSri.match(seriesUrlOrId);
    if (!mSri.hasMatch()) {
        const QStringList rjList = findDlsiteProductCodes(seriesUrlOrId);
        if (!rjList.isEmpty()) {
            const auto work = fetchDlsiteWork(rjList.first(), false, check, transport);
            if (work.has_value() && !work->seriesUrl.isEmpty()) {
                return fetchDlsiteSeries(work->seriesUrl, check, transport);
            }
        }
        throw OnlineError(QStringLiteral("Не удалось найти номер серии DLsite (SRI…) в этой ссылке."));
    }

    const QString sri = mSri.captured(1).toUpper();
    QString site = QStringLiteral("maniax");
    if (seriesUrlOrId.contains(QStringLiteral("/books/"), Qt::CaseInsensitive)) {
        site = QStringLiteral("books");
    } else if (seriesUrlOrId.contains(QStringLiteral("/pro/"), Qt::CaseInsensitive)) {
        site = QStringLiteral("pro");
    }
    const QString url =
        (site == QLatin1String("books"))
            ? QStringLiteral("https://www.dlsite.com/books/fsr/=/series_id/%1/order/release").arg(sri)
            : QStringLiteral("https://www.dlsite.com/%1/fsr/=/work_category[0]/doujin/series_id/%2/order/release")
                  .arg(site, sri);
    HttpFetchOptions opts;
    opts.check = check;
    opts.transport = transport;
    const QString page = httpFetch(url, QStringLiteral("DLsite"), opts);

    QStringList codes = findDlsiteProductCodes(page);
    if (codes.size() > 40) codes = codes.mid(0, 40);
    if (codes.isEmpty()) {
        throw OnlineError(QStringLiteral("На странице серии DLsite не найдено работ."));
    }

    std::vector<OnlineHit> works;
    for (const QString& code : codes) {
        callCancelCheck(check);
        try {
            if (auto w = fetchDlsiteWork(code, false, check, transport); w.has_value()) {
                works.push_back(std::move(*w));
            }
        } catch (const OnlineError&) {
            continue;
        }
    }

    std::sort(works.begin(), works.end(), [](const OnlineHit& a, const OnlineHit& b) {
        const QString da = a.date.isEmpty() ? QStringLiteral("9999-99-99") : a.date;
        const QString db = b.date.isEmpty() ? QStringLiteral("9999-99-99") : b.date;
        if (da != db) return da < db;
        return a.rjCode < b.rjCode;
    });

    QString title = sri;
    QString author;
    QStringList titles;
    QStringList dates;
    for (const OnlineHit& w : works) {
        if (title == sri && !w.series.isEmpty()) title = w.series;
        if (author.isEmpty() && !w.author.isEmpty()) author = w.author;
        titles.append(!w.titleJp.isEmpty() ? w.titleJp : w.title);
        dates.append(w.date);
    }

    return SeriesListResult{QStringLiteral("DLsite"), title, author, url, titles, dates};
}

SeriesListResult fetchKoboSeries(const QString& url,
                                 const OnlineCancelCheck& check,
                                 const HttpTransport& transport) {
    HttpFetchOptions opts;
    opts.check = check;
    opts.transport = transport;
    const QString page = httpFetch(url, QStringLiteral("Rakuten Kobo JP"), opts);

    QMap<int, QPair<QString, QString>> found;  // volume/order index -> {title, date}
    // Pattern 1: aria-label="..." followed by volume number (巻 / 第)
    static const QRegularExpression reAria(
        QStringLiteral("aria-label=\"([^\"]{2,200})\".{0,400}?(?:\\x{5DFB}|\\x{7B2C})\\s*(\\d{1,3})"),
        QRegularExpression::DotMatchesEverythingOption);
    auto itAria = reAria.globalMatch(page);
    while (itAria.hasNext()) {
        const auto m = itAria.next();
        const int num = m.captured(2).toInt();
        if (!found.contains(num)) {
            const QString snippet = page.mid(m.capturedStart(), std::min<qsizetype>(600, page.size() - m.capturedStart()));
            found.insert(num, {htmlUnescape(m.captured(1)).trimmed(), extractJapaneseDate(snippet)});
        }
    }

    // Pattern 2: JSON-LD ItemList
    static const QRegularExpression reLd(
        QStringLiteral("<script[^>]+type=\"application/ld\\+json\"[^>]*>(.*?)</script>"),
        QRegularExpression::DotMatchesEverythingOption | QRegularExpression::CaseInsensitiveOption);
    auto itLd = reLd.globalMatch(page);
    while (itLd.hasNext()) {
        const auto m = itLd.next();
        const auto parsed = parseJson(m.captured(1));
        if (!parsed.has_value() || !parsed->isObject()) continue;
        const JsonValue* listVal = parsed->asObject().find(QStringLiteral("itemListElement"));
        if (listVal == nullptr || !listVal->isArray()) continue;
        int idx = 0;
        for (const JsonValue& entry : listVal->asArray()) {
            ++idx;
            QString name;
            QString dt;
            if (entry.isObject()) {
                const JsonObject& eo = entry.asObject();
                if (const JsonValue* iv = eo.find(QStringLiteral("item")); iv != nullptr && iv->isObject()) {
                    const JsonObject& io = iv->asObject();
                    name = io.value(QStringLiteral("name")).toString();
                    dt = extractJapaneseDate(io.value(QStringLiteral("datePublished")).toString());
                    if (dt.isEmpty()) dt = extractJapaneseDate(io.value(QStringLiteral("releaseDate")).toString());
                } else {
                    name = eo.value(QStringLiteral("name")).toString();
                    dt = extractJapaneseDate(eo.value(QStringLiteral("datePublished")).toString());
                }
            }
            if (!name.trimmed().isEmpty() && !found.contains(idx)) {
                found.insert(idx, {htmlUnescape(name).trimmed(), dt});
            }
        }
    }

    if (found.size() < 2) {
        throw OnlineError(QStringLiteral(
            "На этой странице Kobo не удалось автоматически разобрать список томов.\n"
            "Откройте страницу в браузере, скопируйте названия томов и вставьте их в текстовое поле ниже."));
    }

    QStringList ordered;
    QStringList dates;
    bool hasAnyDate = false;
    for (auto it = found.constBegin(); it != found.constEnd(); ++it) {
        ordered.append(it.value().first);
        dates.append(it.value().second);
        if (!it.value().second.isEmpty()) hasAnyDate = true;
    }
    if (!hasAnyDate) {
        dates.clear();
    }
    return SeriesListResult{QStringLiteral("Rakuten Kobo JP"), {}, {}, url, ordered, dates};
}

std::vector<OnlineHit> searchKoboJp(const QString& query,
                                    int limit,
                                    const OnlineCancelCheck& check,
                                    const HttpTransport& transport) {
    const QString q = norm(query).simplified();
    if (q.isEmpty()) {
        return {};
    }
    const QString url = QStringLiteral("https://www.kobo.com/jp/ja/search?query=%1").arg(quotePlusUtf8(q));
    HttpFetchOptions opts;
    opts.check = check;
    opts.transport = transport;
    const QString page = httpFetch(url, QStringLiteral("Rakuten Kobo JP"), opts);

    std::vector<OnlineHit> hits;
    QSet<QString> seen;

    // Pattern 1: JSON-LD ItemList / Book entries
    static const QRegularExpression reLd(
        QStringLiteral("<script[^>]+type=\"application/ld\\+json\"[^>]*>(.*?)</script>"),
        QRegularExpression::DotMatchesEverythingOption | QRegularExpression::CaseInsensitiveOption);
    auto itLd = reLd.globalMatch(page);
    while (itLd.hasNext() && static_cast<int>(hits.size()) < limit) {
        const auto m = itLd.next();
        const auto parsed = parseJson(m.captured(1));
        if (!parsed.has_value() || !parsed->isObject()) continue;
        const JsonValue* listVal = parsed->asObject().find(QStringLiteral("itemListElement"));
        if (listVal == nullptr || !listVal->isArray()) continue;
        for (const JsonValue& entry : listVal->asArray()) {
            if (static_cast<int>(hits.size()) >= limit) break;
            if (!entry.isObject()) continue;
            const JsonObject& eo = entry.asObject();
            const JsonObject& obj = (eo.find(QStringLiteral("item")) != nullptr && eo.value(QStringLiteral("item")).isObject())
                                        ? eo.value(QStringLiteral("item")).asObject()
                                        : eo;
            const QString title = htmlUnescape(obj.value(QStringLiteral("name")).toString()).trimmed();
            const QString itemUrl = normalizeAbsUrl(QStringLiteral("https://www.kobo.com"),
                                                    obj.value(QStringLiteral("url")).toString());
            if (title.isEmpty() || (!itemUrl.isEmpty() && seen.contains(itemUrl))) continue;
            if (!itemUrl.isEmpty()) seen.insert(itemUrl);

            QString author;
            if (const JsonValue* av = obj.find(QStringLiteral("author")); av != nullptr) {
                if (av->isObject()) author = htmlUnescape(av->asObject().value(QStringLiteral("name")).toString()).trimmed();
                else if (av->isString()) author = htmlUnescape(av->toString()).trimmed();
            }
            QString dt = extractJapaneseDate(obj.value(QStringLiteral("datePublished")).toString());
            if (dt.isEmpty()) dt = extractJapaneseDate(obj.value(QStringLiteral("releaseDate")).toString());

            OnlineHit h;
            h.source = QStringLiteral("Rakuten Kobo JP");
            h.title = title;
            h.titleJp = containsJapanese(title) ? title : QString();
            h.author = author;
            h.date = dt;
            h.url = itemUrl;
            hits.push_back(std::move(h));
        }
    }

    // Pattern 2: HTML product cards (ebook links + optional series link & date)
    if (hits.empty()) {
        static const QRegularExpression reCard(
            QStringLiteral("<a[^>]+href=\"((?:https://www\\.kobo\\.com)?/jp/ja/ebook/[^\"]+)\"[^>]*>(.*?)</a>"
                           "(.{0,900}?)(?=<a[^>]+href=\"(?:https://www\\.kobo\\.com)?/jp/ja/ebook/|\\z)"),
            QRegularExpression::DotMatchesEverythingOption | QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression reSeries(
            QStringLiteral("href=\"((?:https://www\\.kobo\\.com)?/jp/ja/series/[^\"]+)\""),
            QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression reAuthor(
            QStringLiteral("class=\"[^\"]*contributor-name[^\"]*\"[^>]*>(.*?)</a>"),
            QRegularExpression::DotMatchesEverythingOption | QRegularExpression::CaseInsensitiveOption);

        auto it = reCard.globalMatch(page);
        while (it.hasNext() && static_cast<int>(hits.size()) < limit) {
            const auto m = it.next();
            const QString itemUrl = normalizeAbsUrl(QStringLiteral("https://www.kobo.com"), m.captured(1));
            if (seen.contains(itemUrl)) continue;
            const QString title = stripHtmlTags(m.captured(2));
            if (title.size() < 2) continue;
            seen.insert(itemUrl);

            const QString tail = m.captured(3);
            OnlineHit h;
            h.source = QStringLiteral("Rakuten Kobo JP");
            h.title = title;
            h.titleJp = containsJapanese(title) ? title : QString();
            if (const auto ma = reAuthor.match(tail); ma.hasMatch()) {
                h.author = stripHtmlTags(ma.captured(1));
            }
            if (const auto ms = reSeries.match(tail); ms.hasMatch()) {
                h.seriesUrl = normalizeAbsUrl(QStringLiteral("https://www.kobo.com"), ms.captured(1));
            }
            h.date = extractJapaneseDate(tail);
            h.url = itemUrl;
            hits.push_back(std::move(h));
        }
    }
    return hits;
}

std::vector<OnlineHit> searchMangaUpdates(const QString& query,
                                          int limit,
                                          const OnlineCancelCheck& check,
                                          const HttpTransport& transport) {
    const QString q = norm(query).simplified();
    if (q.isEmpty()) {
        return {};
    }
    JsonObject body;
    body.insert(QStringLiteral("search"), JsonValue(q));
    body.insert(QStringLiteral("perpage"), JsonValue(static_cast<qint64>(limit)));

    HttpFetchOptions opts;
    opts.jsonBody = JsonValue(std::move(body));
    opts.headers.insert(QStringLiteral("Accept"), QStringLiteral("application/json"));
    opts.check = check;
    opts.transport = transport;
    const QString raw = httpFetch(QStringLiteral("https://api.mangaupdates.com/v1/series/search"),
                                  QStringLiteral("MangaUpdates"), opts);

    const auto parsed = parseJson(raw);
    if (!parsed.has_value() || !parsed->isObject()) {
        throw OnlineError(QStringLiteral("MangaUpdates вернул неожиданный ответ."));
    }
    const JsonValue* resVal = parsed->asObject().find(QStringLiteral("results"));
    if (resVal == nullptr || !resVal->isArray()) {
        return {};
    }

    std::vector<OnlineHit> hits;
    for (const JsonValue& entry : resVal->asArray()) {
        if (static_cast<int>(hits.size()) >= limit) break;
        if (!entry.isObject()) continue;
        const JsonValue* recVal = entry.asObject().find(QStringLiteral("record"));
        if (recVal == nullptr || !recVal->isObject()) continue;
        const JsonObject& rec = recVal->asObject();

        const QString title = htmlUnescape(rec.value(QStringLiteral("title")).toString());
        if (title.isEmpty()) continue;

        QString sid;
        if (const JsonValue* sv = rec.find(QStringLiteral("series_id")); sv != nullptr) {
            sid = sv->isInteger() ? QString::number(sv->toInt64(0)) : sv->toString();
        }
        QString url = rec.value(QStringLiteral("url")).toString();
        if (url.isEmpty() && !sid.isEmpty()) {
            url = QStringLiteral("https://www.mangaupdates.com/series.html?id=%1").arg(sid);
        }
        QString year;
        if (const JsonValue* yv = rec.find(QStringLiteral("year")); yv != nullptr) {
            year = yv->isInteger() ? QString::number(yv->toInt64(0)) : yv->toString();
        }

        QStringList authors;
        if (const JsonValue* av = rec.find(QStringLiteral("authors")); av != nullptr && av->isArray()) {
            for (const JsonValue& aVal : av->asArray()) {
                if (!aVal.isObject()) continue;
                const QString n = aVal.asObject().value(QStringLiteral("name")).toString().trimmed();
                if (!n.isEmpty() && !authors.contains(n)) authors.append(n);
            }
        }

        OnlineHit h;
        h.source = QStringLiteral("MangaUpdates");
        h.title = title;
        h.author = authors.join(QStringLiteral(", "));
        h.date = year;
        h.url = url;
        if (const JsonValue* iv = rec.find(QStringLiteral("image")); iv != nullptr && iv->isObject()) {
            if (const JsonValue* uv = iv->asObject().find(QStringLiteral("url")); uv != nullptr && uv->isObject()) {
                QString cu = uv->asObject().value(QStringLiteral("thumb")).toString().trimmed();
                if (cu.isEmpty()) cu = uv->asObject().value(QStringLiteral("original")).toString().trimmed();
                h.coverUrl = cu;
            }
        }
        if (!sid.isEmpty()) h.extra = {sid};
        hits.push_back(std::move(h));
    }
    return hits;
}

OnlineHit fetchMangaUpdatesSeries(const QString& seriesId,
                                  const OnlineCancelCheck& check,
                                  const HttpTransport& transport) {
    HttpFetchOptions opts;
    opts.headers.insert(QStringLiteral("Accept"), QStringLiteral("application/json"));
    opts.check = check;
    opts.transport = transport;
    const QString raw = httpFetch(
        QStringLiteral("https://api.mangaupdates.com/v1/series/%1").arg(seriesId.trimmed()),
        QStringLiteral("MangaUpdates"), opts);

    const auto parsed = parseJson(raw);
    if (!parsed.has_value() || !parsed->isObject()) {
        throw OnlineError(QStringLiteral("MangaUpdates вернул неожиданный ответ."));
    }
    const JsonObject& data = parsed->asObject();

    QStringList authors;
    if (const JsonValue* av = data.find(QStringLiteral("authors")); av != nullptr && av->isArray()) {
        for (const JsonValue& aVal : av->asArray()) {
            if (!aVal.isObject()) continue;
            const QString n = aVal.asObject().value(QStringLiteral("name")).toString().trimmed();
            if (!n.isEmpty() && !authors.contains(n)) authors.append(n);
        }
    }

    QString jpTitle;
    QStringList assocTitles;
    if (const JsonValue* asv = data.find(QStringLiteral("associated")); asv != nullptr && asv->isArray()) {
        for (const JsonValue& row : asv->asArray()) {
            if (!row.isObject()) continue;
            const QString t = htmlUnescape(row.asObject().value(QStringLiteral("title")).toString()).trimmed();
            if (t.isEmpty()) continue;
            if (!assocTitles.contains(t)) assocTitles.append(t);
            if (jpTitle.isEmpty() && containsJapanese(t)) {
                jpTitle = t;
            }
        }
    }

    QStringList related;
    if (const JsonValue* rv = data.find(QStringLiteral("related_series")); rv != nullptr && rv->isArray()) {
        for (const JsonValue& row : rv->asArray()) {
            if (!row.isObject()) continue;
            const QString rn = row.asObject().value(QStringLiteral("related_series_name")).toString().trimmed();
            if (rn.isEmpty()) continue;
            const QString rt = row.asObject().value(QStringLiteral("relation_type")).toString().trimmed();
            related.append(rt.isEmpty() ? rn : QStringLiteral("%1: %2").arg(rt, rn));
        }
    }

    QStringList genres;
    if (const JsonValue* gv = data.find(QStringLiteral("genres")); gv != nullptr && gv->isArray()) {
        for (const JsonValue& row : gv->asArray()) {
            if (!row.isObject()) continue;
            const QString g = row.asObject().value(QStringLiteral("genre")).toString().trimmed();
            if (!g.isEmpty() && !genres.contains(g)) genres.append(g);
        }
    }

    struct CatVote {
        QString name;
        qint64 votes = 0;
    };
    std::vector<CatVote> cats;
    if (const JsonValue* cv = data.find(QStringLiteral("categories")); cv != nullptr && cv->isArray()) {
        for (const JsonValue& row : cv->asArray()) {
            if (!row.isObject()) continue;
            const QString cn = row.asObject().value(QStringLiteral("category")).toString().trimmed();
            if (cn.isEmpty()) continue;
            const JsonValue* vv = row.asObject().find(QStringLiteral("votes"));
            const qint64 v = (vv != nullptr)
                                 ? (vv->isInteger() ? vv->toInt64(0) : vv->toString().toLongLong())
                                 : 0;
            cats.push_back({cn, v});
        }
    }
    std::stable_sort(cats.begin(), cats.end(), [](const CatVote& a, const CatVote& b) {
        return a.votes > b.votes;
    });

    QStringList mergedTags = genres;
    int addedCats = 0;
    for (const CatVote& c : cats) {
        if (addedCats >= 14 || mergedTags.size() >= 20) break;
        if (!mergedTags.contains(c.name)) {
            mergedTags.append(c.name);
        }
        ++addedCats;
    }

    QString year;
    if (const JsonValue* yv = data.find(QStringLiteral("year")); yv != nullptr) {
        year = yv->isInteger() ? QString::number(yv->toInt64(0)) : yv->toString();
    }

    OnlineHit h;
    h.source = QStringLiteral("MangaUpdates");
    h.title = htmlUnescape(data.value(QStringLiteral("title")).toString());
    h.titleJp = htmlUnescape(jpTitle);
    h.author = authors.join(QStringLiteral(", "));
    h.date = year;
    h.url = data.value(QStringLiteral("url")).toString();
    if (const JsonValue* iv = data.find(QStringLiteral("image")); iv != nullptr && iv->isObject()) {
        if (const JsonValue* uv = iv->asObject().find(QStringLiteral("url")); uv != nullptr && uv->isObject()) {
            QString cu = uv->asObject().value(QStringLiteral("thumb")).toString().trimmed();
            if (cu.isEmpty()) cu = uv->asObject().value(QStringLiteral("original")).toString().trimmed();
            h.coverUrl = cu;
        }
    }
    h.altTitles = assocTitles;
    h.tags = mergedTags;
    h.extra = related;
    return h;
}

std::vector<OnlineHit> searchMangaDex(const QString& query,
                                      int limit,
                                      const OnlineCancelCheck& check,
                                      const HttpTransport& transport) {
    const QString q = norm(query).simplified();
    if (q.isEmpty()) {
        return {};
    }
    const QString url = QStringLiteral(
        "https://api.mangadex.org/manga?title=%1&limit=%2"
        "&includes[]=author&includes[]=artist"
        "&contentRating[]=safe&contentRating[]=suggestive&contentRating[]=erotica&contentRating[]=pornographic")
                            .arg(quotePlusUtf8(q))
                            .arg(limit);

    HttpFetchOptions opts;
    opts.headers.insert(QStringLiteral("User-Agent"), QString::fromUtf8(kApiUserAgent));
    opts.headers.insert(QStringLiteral("Accept"), QStringLiteral("application/json"));
    opts.check = check;
    opts.transport = transport;
    const QString raw = httpFetch(url, QStringLiteral("MangaDex"), opts);

    const auto parsed = parseJson(raw);
    if (!parsed.has_value() || !parsed->isObject()) {
        throw OnlineError(QStringLiteral("MangaDex вернул неожиданный ответ."));
    }
    const JsonValue* dataVal = parsed->asObject().find(QStringLiteral("data"));
    if (dataVal == nullptr || !dataVal->isArray()) {
        return {};
    }

    std::vector<OnlineHit> hits;
    for (const JsonValue& entry : dataVal->asArray()) {
        if (!entry.isObject()) continue;
        const JsonObject& eo = entry.asObject();
        const JsonValue* attrVal = eo.find(QStringLiteral("attributes"));
        if (attrVal == nullptr || !attrVal->isObject()) continue;
        const JsonObject& attrs = attrVal->asObject();

        QString title;
        QString titleJp;
        if (const JsonValue* tv = attrs.find(QStringLiteral("title")); tv != nullptr && tv->isObject()) {
            const JsonObject& tObj = tv->asObject();
            title = tObj.value(QStringLiteral("en")).toString();
            if (title.isEmpty() && !tObj.entries().empty()) {
                title = tObj.entries().front().second.toString();
            }
            titleJp = tObj.value(QStringLiteral("ja")).toString();
        }
        if (title.isEmpty()) continue;

        QStringList mdAlts;
        if (const JsonValue* altVal = attrs.find(QStringLiteral("altTitles"));
            altVal != nullptr && altVal->isArray()) {
            for (const JsonValue& alt : altVal->asArray()) {
                if (alt.isObject()) {
                    for (const auto& [ak, av] : alt.asObject().entries()) {
                        const QString s = htmlUnescape(av.toString()).trimmed();
                        if (!s.isEmpty() && !mdAlts.contains(s)) mdAlts.append(s);
                        if (ak == QLatin1String("ja") && titleJp.isEmpty() && !s.isEmpty()) {
                            titleJp = s;
                        }
                    }
                }
            }
        }

        QStringList authors;
        if (const JsonValue* relVal = eo.find(QStringLiteral("relationships"));
            relVal != nullptr && relVal->isArray()) {
            for (const JsonValue& rel : relVal->asArray()) {
                if (!rel.isObject()) continue;
                const QString rtype = rel.asObject().value(QStringLiteral("type")).toString();
                if (rtype == QLatin1String("author") || rtype == QLatin1String("artist")) {
                    if (const JsonValue* rav = rel.asObject().find(QStringLiteral("attributes"));
                        rav != nullptr && rav->isObject()) {
                        const QString n = rav->asObject().value(QStringLiteral("name")).toString().trimmed();
                        if (!n.isEmpty() && !authors.contains(n) && authors.size() < 2) {
                            authors.append(n);
                        }
                    }
                }
            }
        }

        QStringList tags;
        if (const JsonValue* tgv = attrs.find(QStringLiteral("tags")); tgv != nullptr && tgv->isArray()) {
            for (const JsonValue& tg : tgv->asArray()) {
                if (!tg.isObject()) continue;
                if (const JsonValue* ta = tg.asObject().find(QStringLiteral("attributes"));
                    ta != nullptr && ta->isObject()) {
                    if (const JsonValue* tn = ta->asObject().find(QStringLiteral("name"));
                        tn != nullptr && tn->isObject()) {
                        const QString en = tn->asObject().value(QStringLiteral("en")).toString().trimmed();
                        if (!en.isEmpty() && tags.size() < 16) tags.append(en);
                    }
                }
            }
        }

        QString year;
        if (const JsonValue* yv = attrs.find(QStringLiteral("year")); yv != nullptr) {
            if (yv->isInteger()) year = QString::number(yv->toInt64(0));
            else if (yv->isString()) year = yv->toString();
        }
        const QString mid = eo.value(QStringLiteral("id")).toString();

        OnlineHit h;
        h.source = QStringLiteral("MangaDex");
        h.title = htmlUnescape(title);
        h.titleJp = htmlUnescape(titleJp);
        h.author = authors.join(QStringLiteral(", "));
        h.date = year;
        h.url = mid.isEmpty() ? QString() : QStringLiteral("https://mangadex.org/title/%1").arg(mid);
        h.altTitles = mdAlts;
        h.tags = tags;
        hits.push_back(std::move(h));
    }
    return hits;
}

std::vector<OnlineHit> searchAniList(const QString& query,
                                     int limit,
                                     const OnlineCancelCheck& check,
                                     const HttpTransport& transport) {
    const QString q = norm(query).simplified();
    if (q.isEmpty()) {
        return {};
    }
    static const QString kAniListQuery = QStringLiteral(
        "query ($search: String, $perPage: Int) {"
        "  Page(page: 1, perPage: $perPage) {"
        "    media(search: $search, type: MANGA) {"
        "      id siteUrl genres coverImage { medium large }"
        "      tags { name rank isMediaSpoiler }"
        "      title { romaji english native }"
        "      startDate { year month day }"
        "      staff(perPage: 5) { edges { role node { name { full } } } }"
        "      relations { edges { relationType node { type title { romaji native } } } }"
        "    }"
        "  }"
        "}");

    JsonObject vars;
    vars.insert(QStringLiteral("search"), JsonValue(q));
    vars.insert(QStringLiteral("perPage"), JsonValue(static_cast<qint64>(limit)));
    JsonObject body;
    body.insert(QStringLiteral("query"), JsonValue(kAniListQuery));
    body.insert(QStringLiteral("variables"), JsonValue(std::move(vars)));

    HttpFetchOptions opts;
    opts.jsonBody = JsonValue(std::move(body));
    opts.headers.insert(QStringLiteral("Accept"), QStringLiteral("application/json"));
    opts.check = check;
    opts.transport = transport;
    const QString raw = httpFetch(QStringLiteral("https://graphql.anilist.co"),
                                  QStringLiteral("AniList"), opts);

    const auto parsed = parseJson(raw);
    if (!parsed.has_value() || !parsed->isObject()) {
        throw OnlineError(QStringLiteral("AniList вернул неожиданный ответ."));
    }
    const JsonValue* dv = parsed->asObject().find(QStringLiteral("data"));
    if (dv == nullptr || !dv->isObject()) return {};
    const JsonValue* pv = dv->asObject().find(QStringLiteral("Page"));
    if (pv == nullptr || !pv->isObject()) return {};
    const JsonValue* mv = pv->asObject().find(QStringLiteral("media"));
    if (mv == nullptr || !mv->isArray()) return {};

    std::vector<OnlineHit> hits;
    for (const JsonValue& mVal : mv->asArray()) {
        if (!mVal.isObject()) continue;
        const JsonObject& m = mVal.asObject();

        QString title;
        QString nativeTitle;
        QStringList alAlts;
        if (const JsonValue* tv = m.find(QStringLiteral("title")); tv != nullptr && tv->isObject()) {
            const JsonObject& t = tv->asObject();
            nativeTitle = t.value(QStringLiteral("native")).toString();
            const QString eng = t.value(QStringLiteral("english")).toString();
            const QString rom = t.value(QStringLiteral("romaji")).toString();
            for (const QString& cand : {eng, rom, nativeTitle}) {
                const QString clean = htmlUnescape(cand).trimmed();
                if (!clean.isEmpty() && !alAlts.contains(clean)) alAlts.append(clean);
            }
            title = !eng.isEmpty() ? eng : (!rom.isEmpty() ? rom : nativeTitle);
        }
        if (title.isEmpty()) continue;

        QStringList authors;
        if (const JsonValue* sv = m.find(QStringLiteral("staff")); sv != nullptr && sv->isObject()) {
            if (const JsonValue* ev = sv->asObject().find(QStringLiteral("edges"));
                ev != nullptr && ev->isArray()) {
                for (const JsonValue& seVal : ev->asArray()) {
                    if (!seVal.isObject()) continue;
                    const QString role = seVal.asObject().value(QStringLiteral("role")).toString().toLower();
                    QString full;
                    if (const JsonValue* nv = seVal.asObject().find(QStringLiteral("node"));
                        nv != nullptr && nv->isObject()) {
                        if (const JsonValue* nmv = nv->asObject().find(QStringLiteral("name"));
                            nmv != nullptr && nmv->isObject()) {
                            full = nmv->asObject().value(QStringLiteral("full")).toString().trimmed();
                        }
                    }
                    const bool roleOk = role.isEmpty() || role.contains(QStringLiteral("story")) ||
                                        role.contains(QStringLiteral("art")) ||
                                        role.contains(QStringLiteral("original")) ||
                                        role.contains(QStringLiteral("author"));
                    if (!full.isEmpty() && roleOk && !authors.contains(full) && authors.size() < 2) {
                        authors.append(full);
                    }
                }
            }
        }

        QString dateStr;
        if (const JsonValue* sdv = m.find(QStringLiteral("startDate")); sdv != nullptr && sdv->isObject()) {
            const int y = static_cast<int>(sdv->asObject().value(QStringLiteral("year")).toInt64(0));
            const int mo = static_cast<int>(sdv->asObject().value(QStringLiteral("month")).toInt64(0));
            const int d = static_cast<int>(sdv->asObject().value(QStringLiteral("day")).toInt64(0));
            if (y > 0) {
                dateStr = QStringLiteral("%1").arg(y, 4, 10, QLatin1Char('0'));
                if (mo > 0) {
                    dateStr += QStringLiteral("-%1").arg(mo, 2, 10, QLatin1Char('0'));
                    if (d > 0) dateStr += QStringLiteral("-%1").arg(d, 2, 10, QLatin1Char('0'));
                }
            }
        }

        QStringList rels;
        if (const JsonValue* rv = m.find(QStringLiteral("relations")); rv != nullptr && rv->isObject()) {
            if (const JsonValue* ev = rv->asObject().find(QStringLiteral("edges"));
                ev != nullptr && ev->isArray()) {
                for (const JsonValue& reVal : ev->asArray()) {
                    if (!reVal.isObject()) continue;
                    const QString rt = reVal.asObject().value(QStringLiteral("relationType")).toString();
                    if (rt != QLatin1String("PREQUEL") && rt != QLatin1String("SEQUEL") &&
                        rt != QLatin1String("SIDE_STORY") && rt != QLatin1String("SPIN_OFF")) {
                        continue;
                    }
                    if (const JsonValue* nv = reVal.asObject().find(QStringLiteral("node"));
                        nv != nullptr && nv->isObject()) {
                        if (nv->asObject().value(QStringLiteral("type")).toString() != QLatin1String("MANGA")) {
                            continue;
                        }
                        if (const JsonValue* ntv = nv->asObject().find(QStringLiteral("title"));
                            ntv != nullptr && ntv->isObject()) {
                            QString rTitle = ntv->asObject().value(QStringLiteral("romaji")).toString();
                            if (rTitle.isEmpty()) rTitle = ntv->asObject().value(QStringLiteral("native")).toString();
                            if (!rTitle.isEmpty()) rels.append(QStringLiteral("%1: %2").arg(rt, rTitle));
                        }
                    }
                }
            }
        }

        QStringList mergedTags;
        if (const JsonValue* gv = m.find(QStringLiteral("genres")); gv != nullptr && gv->isArray()) {
            for (const JsonValue& g : gv->asArray()) {
                const QString gs = g.toString().trimmed();
                if (!gs.isEmpty() && !mergedTags.contains(gs)) mergedTags.append(gs);
            }
        }
        struct RankedTag {
            QString name;
            qint64 rank = 0;
        };
        std::vector<RankedTag> rankedTags;
        if (const JsonValue* tgv = m.find(QStringLiteral("tags")); tgv != nullptr && tgv->isArray()) {
            for (const JsonValue& tg : tgv->asArray()) {
                if (!tg.isObject()) continue;
                const JsonObject& to = tg.asObject();
                const QString tn = to.value(QStringLiteral("name")).toString().trimmed();
                const bool spoiler = to.value(QStringLiteral("isMediaSpoiler")).toBool(false);
                const qint64 rank = to.value(QStringLiteral("rank")).toInt64(0);
                if (!tn.isEmpty() && !spoiler && rank >= 50) {
                    rankedTags.push_back({tn, rank});
                }
            }
        }
        std::stable_sort(rankedTags.begin(), rankedTags.end(), [](const RankedTag& a, const RankedTag& b) {
            return a.rank > b.rank;
        });
        for (const RankedTag& rt : rankedTags) {
            if (mergedTags.size() >= 20) break;
            if (!mergedTags.contains(rt.name)) mergedTags.append(rt.name);
        }

        OnlineHit h;
        h.source = QStringLiteral("AniList");
        h.title = htmlUnescape(title);
        h.titleJp = htmlUnescape(nativeTitle);
        h.author = authors.join(QStringLiteral(", "));
        h.date = dateStr;
        h.url = m.value(QStringLiteral("siteUrl")).toString();
        if (const JsonValue* civ = m.find(QStringLiteral("coverImage")); civ != nullptr && civ->isObject()) {
            QString cu = civ->asObject().value(QStringLiteral("medium")).toString().trimmed();
            if (cu.isEmpty()) cu = civ->asObject().value(QStringLiteral("large")).toString().trimmed();
            h.coverUrl = cu;
        }
        h.altTitles = alAlts;
        h.tags = mergedTags;
        h.extra = rels;
        hits.push_back(std::move(h));
    }
    return hits;
}

std::vector<OnlineHit> searchBookWalkerJp(const QString& query,
                                          int limit,
                                          const OnlineCancelCheck& check,
                                          const HttpTransport& transport) {
    const QString q = norm(query).simplified();
    if (q.isEmpty()) {
        return {};
    }
    const QString url = QStringLiteral("https://bookwalker.jp/search/?word=%1").arg(quotePlusUtf8(q));
    HttpFetchOptions opts;
    opts.check = check;
    opts.transport = transport;
    const QString page = httpFetch(url, QStringLiteral("BookWalker JP"), opts);

    static const QRegularExpression reCard(
        QStringLiteral("<h3[^>]*class=\"[^\"]*t-o-heading-book-title[^\"]*\"[^>]*>\\s*"
                       "<a[^>]+href=\"([^\"]+)\"[^>]*>(.*?)</a>\\s*</h3>"
                       "(.*?)(?=<h3[^>]*class=\"[^\"]*t-o-heading-book-title|\\z)"),
        QRegularExpression::DotMatchesEverythingOption | QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reAuthor(
        QStringLiteral("--author[^>]*>(.*?)</p>"),
        QRegularExpression::DotMatchesEverythingOption | QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reAuthorLead(
        QStringLiteral("\\A(?:\\x{8457}|\\x{753B}|\\x{539F}\\x{4F5C}|\\x{4F5C}\\x{753B}|\\x{6587})\\s*[\\x{FF1A}:]\\s*"));
    static const QRegularExpression reAuthorTail(QStringLiteral("\\s+\\x{4ED6}\\z"));
    static const QRegularExpression reLabel(
        QStringLiteral("--label[^>]*>(.*?)</p>"),
        QRegularExpression::DotMatchesEverythingOption | QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reSeriesHref(
        QStringLiteral("href=\"((?:https?://bookwalker\\.jp)?/series/\\d+/?)\""),
        QRegularExpression::CaseInsensitiveOption);

    std::vector<OnlineHit> hits;
    QSet<QString> seen;
    auto it = reCard.globalMatch(page);
    while (it.hasNext() && static_cast<int>(hits.size()) < limit) {
        const auto m = it.next();
        const QString href = normalizeAbsUrl(QStringLiteral("https://bookwalker.jp"), m.captured(1));
        if (seen.contains(href)) continue;
        const QString title = stripHtmlTags(m.captured(2));
        if (title.isEmpty()) continue;
        seen.insert(href);

        const QString tail = m.captured(3);
        QString author;
        if (const auto ma = reAuthor.match(tail); ma.hasMatch()) {
            author = stripHtmlTags(ma.captured(1));
            author.remove(reAuthorLead);
            author.remove(reAuthorTail);
            author = author.trimmed();
        }
        QString series;
        if (const auto ml = reLabel.match(tail); ml.hasMatch()) {
            series = stripHtmlTags(ml.captured(1));
        }
        QString seriesUrl;
        if (href.contains(QStringLiteral("/series/"), Qt::CaseInsensitive)) {
            seriesUrl = href;
        } else if (const auto ms = reSeriesHref.match(tail); ms.hasMatch()) {
            seriesUrl = normalizeAbsUrl(QStringLiteral("https://bookwalker.jp"), ms.captured(1));
        }
        const QString releaseDate = extractJapaneseDate(tail);

        OnlineHit h;
        h.source = QStringLiteral("BookWalker JP");
        h.title = title;
        h.titleJp = containsJapanese(title) ? title : QString();
        h.author = author;
        h.series = series;
        h.seriesUrl = seriesUrl;
        h.date = releaseDate;
        h.url = href;
        hits.push_back(std::move(h));
    }
    return hits;
}

SeriesListResult fetchBookWalkerSeries(const QString& seriesOrProductUrl,
                                       const OnlineCancelCheck& check,
                                       const HttpTransport& transport) {
    QString targetUrl = seriesOrProductUrl.trimmed();
    static const QRegularExpression reSeriesId(
        QStringLiteral("bookwalker\\.jp/series/(\\d+)"),
        QRegularExpression::CaseInsensitiveOption);

    HttpFetchOptions opts;
    opts.check = check;
    opts.transport = transport;

    if (!reSeriesId.match(targetUrl).hasMatch()) {
        // Product page -> discover series link on the page
        const QString prodPage = httpFetch(targetUrl, QStringLiteral("BookWalker JP"), opts);
        static const QRegularExpression reRelSeries(
            QStringLiteral("href=\"((?:https?://bookwalker\\.jp)?/series/\\d+/?)\""),
            QRegularExpression::CaseInsensitiveOption);
        const auto ms = reRelSeries.match(prodPage);
        if (!ms.hasMatch()) {
            throw OnlineError(QStringLiteral("Не удалось найти ссылку на серию BookWalker JP (/series/…)."));
        }
        targetUrl = normalizeAbsUrl(QStringLiteral("https://bookwalker.jp"), ms.captured(1));
    }

    const QString page = httpFetch(targetUrl, QStringLiteral("BookWalker JP"), opts);

    QString seriesTitle;
    static const QRegularExpression reH1(
        QStringLiteral("<h1[^>]*>(.*?)</h1>"),
        QRegularExpression::DotMatchesEverythingOption | QRegularExpression::CaseInsensitiveOption);
    if (const auto mh = reH1.match(page); mh.hasMatch()) {
        seriesTitle = stripHtmlTags(mh.captured(1));
    }

    struct BwEntry {
        QString title;
        QString date;
        QString author;
    };
    std::vector<BwEntry> entries;
    QSet<QString> seenTitles;

    // Pattern 1: Standard BookWalker card markup (same structure as search/series pages)
    static const QRegularExpression reCard(
        QStringLiteral("<(?:h2|h3|p)[^>]*class=\"[^\"]*(?:t-o-heading-book-title|m-book-item__title|a-tile-ttl)[^\"]*\"[^>]*>\\s*"
                       "<a[^>]+href=\"([^\"]+)\"[^>]*>(.*?)</a>\\s*</(?:h2|h3|p)>"
                       "(.*?)(?=<(?:h2|h3|p)[^>]*class=\"[^\"]*(?:t-o-heading-book-title|m-book-item__title|a-tile-ttl)|\\z)"),
        QRegularExpression::DotMatchesEverythingOption | QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reAuthor(
        QStringLiteral("--author[^>]*>(.*?)</p>"),
        QRegularExpression::DotMatchesEverythingOption | QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reAuthorLead(
        QStringLiteral("\\A(?:\\x{8457}|\\x{753B}|\\x{539F}\\x{4F5C}|\\x{4F5C}\\x{753B}|\\x{6587})\\s*[\\x{FF1A}:]\\s*"));

    auto it = reCard.globalMatch(page);
    while (it.hasNext() && entries.size() < 80) {
        const auto m = it.next();
        const QString title = stripHtmlTags(m.captured(2));
        if (title.isEmpty() || seenTitles.contains(title)) continue;
        seenTitles.insert(title);
        const QString tail = m.captured(3);
        QString author;
        if (const auto ma = reAuthor.match(tail); ma.hasMatch()) {
            author = stripHtmlTags(ma.captured(1));
            author.remove(reAuthorLead);
            author = author.trimmed();
        }
        entries.push_back({title, extractJapaneseDate(tail), author});
    }

    // Pattern 2: JSON-LD ItemList fallback
    if (entries.size() < 2) {
        static const QRegularExpression reLd(
            QStringLiteral("<script[^>]+type=\"application/ld\\+json\"[^>]*>(.*?)</script>"),
            QRegularExpression::DotMatchesEverythingOption | QRegularExpression::CaseInsensitiveOption);
        auto itLd = reLd.globalMatch(page);
        while (itLd.hasNext()) {
            const auto m = itLd.next();
            const auto parsed = parseJson(m.captured(1));
            if (!parsed.has_value() || !parsed->isObject()) continue;
            const JsonValue* listVal = parsed->asObject().find(QStringLiteral("itemListElement"));
            if (listVal == nullptr || !listVal->isArray()) continue;
            for (const JsonValue& row : listVal->asArray()) {
                if (!row.isObject()) continue;
                const JsonObject& ro = row.asObject();
                const JsonObject& obj = (ro.find(QStringLiteral("item")) != nullptr && ro.value(QStringLiteral("item")).isObject())
                                            ? ro.value(QStringLiteral("item")).asObject()
                                            : ro;
                const QString title = htmlUnescape(obj.value(QStringLiteral("name")).toString()).trimmed();
                if (title.isEmpty() || seenTitles.contains(title)) continue;
                seenTitles.insert(title);
                QString dt = extractJapaneseDate(obj.value(QStringLiteral("datePublished")).toString());
                if (dt.isEmpty()) dt = extractJapaneseDate(obj.value(QStringLiteral("releaseDate")).toString());
                entries.push_back({title, dt, {}});
            }
        }
    }

    if (entries.size() < 2) {
        throw OnlineError(QStringLiteral(
            "На странице серии BookWalker JP не удалось разобрать список томов.\n"
            "Скопируйте список названий со страницы и вставьте его в текстовое поле ниже."));
    }

    // If the store page lists volumes newest-first (dated descending), reverse to chronological ascending order
    QString firstDated;
    QString lastDated;
    for (const BwEntry& e : entries) {
        if (!e.date.isEmpty()) {
            if (firstDated.isEmpty()) firstDated = e.date;
            lastDated = e.date;
        }
    }
    if (!firstDated.isEmpty() && !lastDated.isEmpty() && firstDated > lastDated) {
        std::reverse(entries.begin(), entries.end());
    }

    QString author;
    QStringList titles;
    QStringList dates;
    bool hasAnyDate = false;
    for (const BwEntry& e : entries) {
        if (author.isEmpty() && !e.author.isEmpty()) author = e.author;
        titles.append(e.title);
        dates.append(e.date);
        if (!e.date.isEmpty()) hasAnyDate = true;
    }
    if (!hasAnyDate) dates.clear();
    return SeriesListResult{QStringLiteral("BookWalker JP"), seriesTitle, author, targetUrl, titles, dates};
}

std::vector<OnlineHit> searchMelonbooks(const QString& query,
                                        int limit,
                                        const OnlineCancelCheck& check,
                                        const HttpTransport& transport) {
    const QString q = norm(query).simplified();
    if (q.isEmpty()) {
        return {};
    }
    const QString url = QStringLiteral("https://www.melonbooks.co.jp/search/search.php?name=%1&adult_view=1")
                            .arg(quotePlusUtf8(q));
    HttpFetchOptions opts;
    opts.check = check;
    opts.transport = transport;
    const QString page = httpFetch(url, QStringLiteral("Melonbooks"), opts);

    static const QRegularExpression reCard(
        QStringLiteral("<a[^>]+href=\"((?:https?://www\\.melonbooks\\.co\\.jp)?/detail/detail\\.php\\?product_id=\\d+[^\"]*)\"[^>]*>(.*?)</a>"
                       "(.{0,900}?)(?=<a[^>]+href=\"(?:https?://www\\.melonbooks\\.co\\.jp)?/detail/detail\\.php\\?product_id=|\\z)"),
        QRegularExpression::DotMatchesEverythingOption | QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reCircle(
        QStringLiteral("(?:class=\"[^\"]*(?:circle|author)[^\"]*\"[^>]*>|\\x{30B5}\\x{30FC}\\x{30AF}\\x{30EB}[^<]{0,12}<[^>]+>)(.*?)</(?:a|p|span|div|td|dd)>"),
        QRegularExpression::DotMatchesEverythingOption | QRegularExpression::CaseInsensitiveOption);

    std::vector<OnlineHit> hits;
    QSet<QString> seen;
    auto it = reCard.globalMatch(page);
    while (it.hasNext() && static_cast<int>(hits.size()) < limit) {
        const auto m = it.next();
        const QString itemUrl = normalizeAbsUrl(QStringLiteral("https://www.melonbooks.co.jp"), m.captured(1));
        if (seen.contains(itemUrl)) continue;
        const QString title = stripHtmlTags(m.captured(2));
        if (title.size() < 2) continue;
        seen.insert(itemUrl);

        const QString tail = m.captured(3);
        OnlineHit h;
        h.source = QStringLiteral("Melonbooks");
        h.title = title;
        h.titleJp = containsJapanese(title) ? title : QString();
        if (const auto mc = reCircle.match(tail); mc.hasMatch()) {
            h.author = stripHtmlTags(mc.captured(1));
            h.circle = h.author;
        }
        h.date = extractJapaneseDate(tail);
        h.url = itemUrl;
        hits.push_back(std::move(h));
    }
    return hits;
}

std::vector<OnlineHit> searchDoujinLabo(const QString& query,
                                        int limit,
                                        const OnlineCancelCheck& check,
                                        const HttpTransport& transport) {
    const QString q = norm(query).simplified();
    if (q.isEmpty()) {
        return {};
    }
    const QString url = QStringLiteral("https://doujinlabo.jp/search?q=%1").arg(quotePlusUtf8(q));
    HttpFetchOptions opts;
    opts.check = check;
    opts.transport = transport;
    const QString page = httpFetch(url, QStringLiteral("DoujinLabo"), opts);

    static const QRegularExpression reCard(
        QStringLiteral("<a[^>]+href=\"((?:https?://doujinlabo\\.jp)?/(?:work|works|item|d_\\d+)[^\"]*)\"[^>]*>(.*?)</a>"
                       "(.{0,900}?)(?=<a[^>]+href=\"(?:https?://doujinlabo\\.jp)?/(?:work|works|item|d_\\d+)|\\z)"),
        QRegularExpression::DotMatchesEverythingOption | QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reCircle(
        QStringLiteral("(?:class=\"[^\"]*(?:circle|maker|author)[^\"]*\"[^>]*>|\\x{30B5}\\x{30FC}\\x{30AF}\\x{30EB}[^<]{0,12}<[^>]+>)(.*?)</(?:a|p|span|div|td|dd)>"),
        QRegularExpression::DotMatchesEverythingOption | QRegularExpression::CaseInsensitiveOption);

    std::vector<OnlineHit> hits;
    QSet<QString> seen;
    auto it = reCard.globalMatch(page);
    while (it.hasNext() && static_cast<int>(hits.size()) < limit) {
        const auto m = it.next();
        const QString itemUrl = normalizeAbsUrl(QStringLiteral("https://doujinlabo.jp"), m.captured(1));
        if (seen.contains(itemUrl)) continue;
        const QString title = stripHtmlTags(m.captured(2));
        if (title.size() < 2) continue;
        seen.insert(itemUrl);

        const QString tail = m.captured(3);
        OnlineHit h;
        h.source = QStringLiteral("DoujinLabo");
        h.title = title;
        h.titleJp = containsJapanese(title) ? title : QString();
        if (const auto mc = reCircle.match(tail); mc.hasMatch()) {
            h.author = stripHtmlTags(mc.captured(1));
            h.circle = h.author;
        }
        h.date = extractJapaneseDate(tail);
        h.url = itemUrl;
        hits.push_back(std::move(h));
    }
    return hits;
}

SeriesListResult fetchSeriesFromUrl(const QString& url,
                                    const OnlineCancelCheck& check,
                                    const HttpTransport& transport) {
    const QString clean = url.trimmed();
    const QUrl parsed(clean);
    const QString scheme = parsed.scheme().toLower();
    const QString host = parsed.host().toLower();
    if ((scheme != QLatin1String("http") && scheme != QLatin1String("https")) || host.isEmpty()) {
        throw OnlineError(QStringLiteral("Вставьте корректную ссылку, начинающуюся с https://"));
    }
    if (host.contains(QStringLiteral("dlsite.com"))) {
        return fetchDlsiteSeries(clean, check, transport);
    }
    if (host.contains(QStringLiteral("bookwalker.jp"))) {
        return fetchBookWalkerSeries(clean, check, transport);
    }
    if (host.contains(QStringLiteral("kobo.com"))) {
        return fetchKoboSeries(clean, check, transport);
    }
    if (host.contains(QStringLiteral("wikipedia.org"))) {
        static const QRegularExpression reWikiPath(QStringLiteral("/wiki/List_of_(.+)_chapters"));
        const auto m = reWikiPath.match(parsed.path());
        if (!m.hasMatch()) {
            throw OnlineError(QStringLiteral("Для Wikipedia нужна ссылка вида …/wiki/List_of_…_chapters"));
        }
        QString name = m.captured(1);
        name.replace(QLatin1Char('_'), QLatin1Char(' '));
        try {
            const Catalog cat = fetchWikiCatalog(WikiLookup{name, {}, false}, check, transport);
            return SeriesListResult{QStringLiteral("Wikipedia"), cat.title, {}, clean, cat.titles, {}};
        } catch (const mma::diag::AppError& exc) {
            throw OnlineError(QString::fromUtf8(exc.what()));
        }
    }
    throw OnlineError(QStringLiteral(
        "Автозагрузка по ссылке поддерживается для японских магазинов (DLsite, BookWalker JP, Rakuten Kobo JP) и Wikipedia.\n"
        "С других сайтов просто скопируйте список названий и вставьте в поле ниже."));
}

// ============================================================================
// F06: Smart cascade, candidate verification hook, and batch identify / tags
// ============================================================================

namespace {

bool isAllDigits(const QString& s) {
    if (s.isEmpty()) return false;
    for (const QChar c : s) {
        if (!c.isDigit()) return false;
    }
    return true;
}

QString winPathLeafStem(const QString& path, bool isArchive) {
    const QString name = winFileName(path);
    if (!isArchive) return name;
    const qsizetype dot = name.lastIndexOf(QLatin1Char('.'));
    return dot > 0 ? name.left(dot) : name;
}

std::optional<OnlineHit> pickBestHit(const std::vector<OnlineHit>& hits,
                                     const Item* item,
                                     bool preferTags,
                                     const CandidateVerifier& verifier = {},
                                     CandidateVerification* outVer = nullptr) {
    if (hits.empty()) return std::nullopt;
    const QString authorHint = (item != nullptr && !item->author.isEmpty()) ? key(item->author) : QString();
    const CandidateVerifier checkFn = verifier ? verifier : defaultVerifyOnlineCandidate;

    struct ScoredHit {
        const OnlineHit* hit = nullptr;
        CandidateVerification ver;
    };
    std::vector<ScoredHit> passed;
    passed.reserve(hits.size());
    for (const OnlineHit& h : hits) {
        if (item != nullptr) {
            CandidateVerification v = checkFn(*item, h);
            if (!v.accepted) {
                continue;  // F08: reject false catalog hits BEFORE ranking!
            }
            passed.push_back({&h, std::move(v)});
        } else {
            CandidateVerification v;
            v.accepted = true;
            v.score = 1.0;
            passed.push_back({&h, std::move(v)});
        }
    }
    if (passed.empty()) {
        return std::nullopt;
    }

    auto scoreOf = [&](const ScoredHit& sh) -> std::tuple<int, int, int, int, int, int> {
        const OnlineHit& h = *sh.hit;
        const int confident = sh.ver.uncertain ? 0 : 1;
        const int verBucket = static_cast<int>(std::lround(sh.ver.score * 100.0));
        const QString hKey = key(h.author);
        const int authorMatch =
            (sh.ver.authorMatch > 0 ||
             (!authorHint.isEmpty() && !hKey.isEmpty() &&
              (hKey.contains(authorHint) || authorHint.contains(hKey))))
                ? 1
                : 0;
        const int hasTags = !h.tags.isEmpty() ? 1 : 0;
        const int hasAuthor = !h.author.isEmpty() ? 1 : 0;
        const int hasMeta = (!h.author.isEmpty() || !h.titleJp.isEmpty()) ? 1 : 0;
        if (preferTags) {
            return {confident, verBucket, hasTags, authorMatch, static_cast<int>(h.tags.size()), hasMeta};
        }
        return {confident, verBucket, authorMatch, hasAuthor, hasTags, hasMeta};
    };

    const ScoredHit* best = &passed.front();
    auto bestScore = scoreOf(*best);
    for (std::size_t i = 1; i < passed.size(); ++i) {
        const auto sc = scoreOf(passed[i]);
        if (sc > bestScore) {
            best = &passed[i];
            bestScore = sc;
        }
    }
    if (outVer != nullptr) {
        *outVer = best->ver;
    }
    return *best->hit;
}

using FinderFn = std::function<std::vector<OnlineHit>(const QString&, int)>;

std::vector<FinderFn> buildCascadeFinders(const QString& query,
                                          const QMap<QString, QString>& exhentaiCookies,
                                          const OnlineCancelCheck& check,
                                          const HttpTransport& transport) {
    const bool exOk = hasExhentaiCookies(exhentaiCookies);
    auto fDlsite = [=](const QString& q, int lim) { return searchDlsite(q, lim, check, transport); };
    auto fEh = [=](const QString& q, int lim) { return searchEHentai(q, lim, check, transport); };
    auto fEx = [=](const QString& q, int lim) { return searchExHentai(q, exhentaiCookies, lim, check, transport); };
    auto fChaika = [=](const QString& q, int lim) { return searchChaika(q, lim, check, transport); };
    auto fBw = [=](const QString& q, int lim) { return searchBookWalkerJp(q, lim, check, transport); };
    auto fMu = [=](const QString& q, int lim) { return searchMangaUpdates(q, lim, check, transport); };
    auto fMd = [=](const QString& q, int lim) { return searchMangaDex(q, lim, check, transport); };
    auto fAl = [=](const QString& q, int lim) { return searchAniList(q, lim, check, transport); };

    std::vector<FinderFn> seq;
    if (containsJapanese(query)) {
        seq.push_back(fDlsite);
        seq.push_back(fEh);
        if (exOk) seq.push_back(fEx);
        seq.push_back(fChaika);
        seq.push_back(fBw);
        seq.push_back(fAl);
        seq.push_back(fMd);
    } else {
        seq.push_back(fEh);
        if (exOk) seq.push_back(fEx);
        seq.push_back(fChaika);
        seq.push_back(fMu);
        seq.push_back(fMd);
        seq.push_back(fAl);
        seq.push_back(fBw);
    }
    return seq;
}

}  // namespace

QString cleanLookupQuery(const Item& item) {
    if (!item.parsed.codes.isEmpty()) {
        return item.parsed.codes.first();
    }
    const QString rawLeaf = winPathLeafStem(item.path, item.isArchive);
    const QString xmlSeries = item.xml.value(QStringLiteral("Series")).toString();
    QString q;
    if (item.parsed.title.isEmpty() && xmlSeries.isEmpty() &&
        !item.root.isEmpty() && item.title == winFileName(item.root)) {
        static const QRegularExpression reLeafStrip(QStringLiteral("[\\[\\]{}()_~]+"));
        QString leaf = norm(rawLeaf);
        leaf.replace(reLeafStrip, QStringLiteral(" "));
        leaf = leaf.simplified();
        if (leaf.isEmpty() || isAllDigits(leaf) || leaf.size() < 3) {
            return {};
        }
        q = leaf;
    } else {
        q = !item.title.isEmpty() ? item.title : rawLeaf;
    }
    static const QRegularExpression reNhLead(QStringLiteral("\\Anhentai-\\d+\\s*-\\s*"),
                                             QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reBr(QStringLiteral("[\\[\\]{}()]"));
    static const QRegularExpression reEdgeUnderscore(QStringLiteral("(?:^|\\s)_+|_+(?:\\s|$)"));
    q.remove(reNhLead);
    q.replace(reBr, QStringLiteral(" "));
    q.replace(reEdgeUnderscore, QStringLiteral(" "));
    return q.simplified().left(90);
}

QString shortFallbackQuery(const QString& query) {
    if (query.isEmpty()) return {};
    static const QRegularExpression reSplit(
        QStringLiteral("\\s*(?:~|\\x{FF5E}|[:|\\x{2014}\\x{2013}]|side\\s+story|compilation|soushuuhen)\\s*"),
        QRegularExpression::CaseInsensitiveOption);
    const auto m = reSplit.match(query);
    QString cand = m.hasMatch() ? query.left(m.capturedStart()).trimmed() : query.trimmed();
    const QStringList words = cand.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
    if (words.size() > 6) {
        cand = words.mid(0, 5).join(QLatin1Char(' '));
    }
    if (!cand.isEmpty() && casefold(cand) != casefold(query) && cand.size() >= 4) {
        return cand;
    }
    return {};
}

namespace {

QString stripTitleBracketsForVerify(const QString& raw) {
    QString s = norm(raw).trimmed();
    static const QRegularExpression leadRe(
        QStringLiteral("^\\s*(?:\\([^)]{1,45}\\)|\\[[^\\]]{1,80}\\]|\\x{3010}[^\\x{3011}]{1,80}\\x{3011}|\\x{ff08}[^\\x{ff09}]{1,45}\\x{ff09})\\s*"));
    static const QRegularExpression trailRe(
        QStringLiteral("\\s*(?:\\[[^\\]]{1,60}\\]|\\{[^}]{1,40}\\}|\\x{3010}[^\\x{3011}]{1,60}\\x{3011}|\\((?:DL\\x{7248}|\\x{4e2d}\\x{56fd}\\x{7ffb}\\x{8a33}|\\x{82f1}\\x{8a33}|\\x{7121}\\x{4fee}\\x{6b63}|\\x{30c7}\\x{30b8}\\x{30bf}\\x{30eb}\\x{7248}|\\x{30c7}\\x{30b8}\\x{30bf}\\x{30eb}\\x{4fee}\\x{6b63}\\x{7248})\\))\\s*$"),
        QRegularExpression::CaseInsensitiveOption);
    for (int i = 0; i < 12; ++i) {
        QString nxt = s;
        nxt.remove(leadRe);
        if (nxt == s) break;
        s = nxt;
    }
    for (int i = 0; i < 12; ++i) {
        QString nxt = s;
        nxt.remove(trailRe);
        if (nxt == s) break;
        s = nxt;
    }
    return s.simplified();
}

const QSet<QString>& titleStopWords() {
    static const QSet<QString> s = {
        QStringLiteral("the"),      QStringLiteral("and"),       QStringLiteral("for"),
        QStringLiteral("vol"),      QStringLiteral("volume"),    QStringLiteral("ch"),
        QStringLiteral("chapter"),  QStringLiteral("part"),      QStringLiteral("side"),
        QStringLiteral("story"),    QStringLiteral("digital"),   QStringLiteral("english"),
        QStringLiteral("japanese"), QStringLiteral("russian"),   QStringLiteral("chinese"),
        QStringLiteral("manga"),    QStringLiteral("doujinshi"), QStringLiteral("comic"),
        QStringLiteral("edition"),  QStringLiteral("mtl"),       QStringLiteral("decensored"),
        QStringLiteral("uncensored"),
    };
    return s;
}

QSet<QString> meaningfulTitleTokens(const QString& text) {
    static const QRegularExpression reNonWord(QStringLiteral("[^\\p{L}\\p{N}]+"));
    QSet<QString> filtered;
    QSet<QString> fallback;
    for (const QString& tok : key(text).split(reNonWord, Qt::SkipEmptyParts)) {
        if (tok.size() < 2) continue;
        fallback.insert(tok);
        if (!titleStopWords().contains(tok)) {
            filtered.insert(tok);
        }
    }
    return !filtered.isEmpty() ? filtered : fallback;
}

double charBigramDice(const QString& a, const QString& b) {
    if (a.size() < 4 || b.size() < 4) return 0.0;
    QSet<QString> ga;
    QSet<QString> gb;
    for (qsizetype i = 0; i + 1 < a.size(); ++i) ga.insert(a.mid(i, 2));
    for (qsizetype i = 0; i + 1 < b.size(); ++i) gb.insert(b.mid(i, 2));
    if (ga.isEmpty() || gb.isEmpty()) return 0.0;
    int inter = 0;
    for (const QString& g : ga) {
        if (gb.contains(g)) ++inter;
    }
    return (2.0 * static_cast<double>(inter)) / static_cast<double>(ga.size() + gb.size());
}

double computeTitlePairScore(const QString& a, const QString& b) {
    const QString ca = canonicalTitle(a);
    const QString cb = canonicalTitle(b);
    if (ca.isEmpty() || cb.isEmpty()) return 0.0;
    if (ca == cb) return 1.0;

    double best = 0.0;
    if (similarTitles(a, b)) {
        best = std::max(best, 0.90);
    }

    if (containsJapanese(a) && containsJapanese(b)) {
        const qsizetype minL = std::min(ca.size(), cb.size());
        const qsizetype maxL = std::max(ca.size(), cb.size());
        if (minL >= 3 && (cb.contains(ca) || ca.contains(cb))) {
            const double ratio = static_cast<double>(minL) / static_cast<double>(std::max<qsizetype>(1, maxL));
            if (ratio >= 0.45) {
                best = std::max(best, 0.85);
            } else {
                best = std::max(best, 0.45);
            }
        }
    }

    const QSet<QString> ta = meaningfulTitleTokens(a);
    const QSet<QString> tb = meaningfulTitleTokens(b);
    if (!ta.isEmpty() && !tb.isEmpty()) {
        int inter = 0;
        for (const QString& w : ta) {
            if (tb.contains(w)) ++inter;
        }
        if (inter > 0) {
            const double minOv = static_cast<double>(inter) /
                                 static_cast<double>(std::min(ta.size(), tb.size()));
            const double unionSz = static_cast<double>(ta.size() + tb.size() - inter);
            const double jaccard = static_cast<double>(inter) / std::max(1.0, unionSz);
            const double combined = 0.35 * minOv + 0.65 * jaccard;
            best = std::max(best, std::min(0.86, combined));
        }
    }

    // Character bigram Dice catches minor Romaji/spelling differences (e.g. "Oyasumi" vs "Oyasumii")
    const double dice = charBigramDice(ca, cb);
    if (dice >= 0.60) {
        best = std::max(best, std::min(0.80, dice));
    }
    return best;
}

bool isGenericAuthorPlaceholder(const QString& author) {
    const QString k = key(author);
    if (k.isEmpty()) return true;
    static const QStringList kGenericTokens = {
        QStringLiteral("magazine"), QStringLiteral("anthology"), QStringLiteral("various"),
        QStringLiteral("unknown"),  QStringLiteral("comic"),     QStringLiteral("без автора"),
        QStringLiteral("сборник"),  QStringLiteral("журнал"),    QStringLiteral("publisher"),
    };
    for (const QString& tok : kGenericTokens) {
        if (k.contains(tok)) return true;
    }
    return false;
}

void collectAuthorSignatures(const QString& raw,
                             QSet<QString>& canonKeys,
                             QSet<QString>& phoneticKeys) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) return;

    auto addSingle = [&](const QString& piece) {
        const QString s = piece.trimmed();
        if (s.isEmpty()) return;
        const QString ck = canonicalAuthorKey(s);
        if (!ck.isEmpty()) canonKeys.insert(ck);

        const QString k = key(s);
        if (!k.isEmpty()) {
            const QString ph = normalizeRomajiPhonetic(k);
            if (ph.size() >= 3) phoneticKeys.insert(ph);
            // Also index reversed 2-word order ("Mikami Mika" <-> "Mika Mikami")
            const QStringList words = k.split(QLatin1Char(' '), Qt::SkipEmptyParts);
            if (words.size() == 2) {
                const QString rev = normalizeRomajiPhonetic(words[1] + QLatin1Char(' ') + words[0]);
                if (rev.size() >= 3) phoneticKeys.insert(rev);
            }
        }

        if (containsJapaneseScript(s)) {
            const QStringList roms = KanjiReadingDict::builtin().romajiCandidates(s, 16);
            for (const QString& r : roms) {
                const QString ph = normalizeRomajiPhonetic(r);
                if (ph.size() >= 3) phoneticKeys.insert(ph);
            }
        }
    };

    addSingle(trimmed);
    // Split "Circle (Artist)" or "Circle (A, B)" into individual components
    static const QRegularExpression reParens(QStringLiteral("^(.*?)\\s*[(\\x{ff08}]([^)\\x{ff09}]+)[)\\x{ff09}]\\s*$"));
    if (const auto m = reParens.match(trimmed); m.hasMatch()) {
        addSingle(m.captured(1));
        for (const QString& sub : m.captured(2).split(QRegularExpression(QStringLiteral("[,、/&+]")), Qt::SkipEmptyParts)) {
            addSingle(sub);
        }
    } else {
        for (const QString& sub : trimmed.split(QRegularExpression(QStringLiteral("[,、/&+]")), Qt::SkipEmptyParts)) {
            addSingle(sub);
        }
    }
}

QString extractEhGalleryId(const QString& text) {
    static const QRegularExpression reUrl(QStringLiteral("(?:e-hentai|exhentai)\\.org/g/(\\d{4,10})/"),
                                          QRegularExpression::CaseInsensitiveOption);
    if (const auto m = reUrl.match(text); m.hasMatch()) {
        return m.captured(1);
    }
    return {};
}

std::optional<std::uint64_t> computeLocalCoverDHash(const Item& item) {
    if (item.offline || item.pages.empty()) return std::nullopt;
    const QByteArray raw = readPageBytes(item.path, item.pages.front().name, item.isArchive);
    if (raw.isEmpty()) return std::nullopt;
    QImage img;
    if (!img.loadFromData(raw) || img.isNull()) return std::nullopt;
    return computeDHash64(img);
}

std::optional<std::uint64_t> computeRemoteCoverDHash(const QString& coverUrl,
                                                     const OnlineCancelCheck& check,
                                                     const HttpTransport& transport) {
    if (coverUrl.trimmed().isEmpty()) return std::nullopt;
    try {
        HttpFetchOptions opts;
        opts.check = check;
        opts.transport = transport;
        opts.firstTimeoutMs = 3500;
        opts.retryTimeoutMs = 5000;
        opts.maxBodyBytes = 4LL * 1024LL * 1024LL;
        const QByteArray bytes = httpFetchBytes(coverUrl, QStringLiteral("Обложка каталога"), opts);
        if (bytes.isEmpty()) return std::nullopt;
        QImage img;
        if (!img.loadFromData(bytes) || img.isNull()) return std::nullopt;
        return computeDHash64(img);
    } catch (const OnlineError&) {
        return std::nullopt;
    } catch (const mma::diag::CancelledError&) {
        throw;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

}  // namespace

CandidateVerification verifyOnlineCandidate(const Item& item,
                                            const OnlineHit& hit,
                                            const CandidateVerifyOptions& options) {
    CandidateVerification ver;
    if (hit.title.trimmed().isEmpty() && hit.titleJp.trimmed().isEmpty() &&
        hit.rjCode.trimmed().isEmpty() && hit.author.trimmed().isEmpty() && hit.tags.isEmpty()) {
        ver.accepted = false;
        ver.uncertain = false;
        ver.score = 0.0;
        ver.reason = QStringLiteral("Пустой ответ каталога");
        return ver;
    }

    // 1) ID / RJ / gallery code check (exact match vs conflicting code!)
    QSet<QString> localCodes;
    for (const QString& c : item.parsed.codes) {
        if (!c.trimmed().isEmpty()) localCodes.insert(c.trimmed().toUpper());
    }
    for (const QString& c : findRjCodes(item.path)) localCodes.insert(c.toUpper());
    if (options.existingMeta != nullptr && !options.existingMeta->rjCode.trimmed().isEmpty()) {
        localCodes.insert(options.existingMeta->rjCode.trimmed().toUpper());
    }

    QSet<QString> hitCodes;
    if (!hit.rjCode.trimmed().isEmpty()) hitCodes.insert(hit.rjCode.trimmed().toUpper());
    for (const QString& c : findRjCodes(hit.url + QLatin1Char(' ') + hit.title)) {
        hitCodes.insert(c.toUpper());
    }

    if (!localCodes.isEmpty() && !hitCodes.isEmpty()) {
        bool matched = false;
        for (const QString& c : localCodes) {
            if (hitCodes.contains(c)) {
                matched = true;
                break;
            }
        }
        ver.idMatch = matched ? 1 : -1;
    }
    if (ver.idMatch == 0) {
        const QString hitGid = extractEhGalleryId(hit.url);
        if (!hitGid.isEmpty()) {
            const QString savedGid = options.existingMeta != nullptr
                                         ? extractEhGalleryId(options.existingMeta->sourceUrl)
                                         : QString();
            if (!savedGid.isEmpty()) {
                ver.idMatch = (savedGid == hitGid) ? 1 : -1;
            } else if (!item.parsed.gid.isEmpty() && item.parsed.gid == hitGid) {
                ver.idMatch = 1;
            }
        }
    }

    // Hard reject on conflicting ID/RJ code BEFORE ranking
    if (ver.idMatch == -1) {
        ver.accepted = false;
        ver.uncertain = false;
        ver.score = 0.0;
        ver.reason = QStringLiteral("Конфликт кода RJ / ID галереи (%1)").arg(hit.source);
        return ver;
    }

    // 2) Title similarity across all local & hit variants
    QStringList localTitles;
    auto addLocalTitle = [&](const QString& t) {
        const QString s = t.trimmed();
        if (!s.isEmpty() && !localTitles.contains(s)) localTitles.append(s);
    };
    addLocalTitle(item.title);
    addLocalTitle(cleanLookupQuery(item));
    for (const QString& v : item.parsed.variants) addLocalTitle(v);
    if (options.existingMeta != nullptr) {
        addLocalTitle(options.existingMeta->titleJp);
        addLocalTitle(stripTitleBracketsForVerify(options.existingMeta->titleJp));
        addLocalTitle(options.existingMeta->series);
    }

    QStringList hitTitles;
    auto addHitTitle = [&](const QString& t) {
        const QString s = t.trimmed();
        if (!s.isEmpty() && !hitTitles.contains(s)) hitTitles.append(s);
    };
    addHitTitle(hit.title);
    addHitTitle(stripTitleBracketsForVerify(hit.title));
    addHitTitle(hit.titleJp);
    addHitTitle(stripTitleBracketsForVerify(hit.titleJp));
    addHitTitle(hit.series);
    for (const QString& alt : hit.altTitles) {
        addHitTitle(alt);
        addHitTitle(stripTitleBracketsForVerify(alt));
    }

    double bestTitle = 0.0;
    for (const QString& lt : localTitles) {
        for (const QString& ht : hitTitles) {
            bestTitle = std::max(bestTitle, computeTitlePairScore(lt, ht));
            if (bestTitle >= 1.0) break;
        }
        if (bestTitle >= 1.0) break;
    }
    ver.titleScore = bestTitle;

    // 3) Author & name variants (including JP<->Romaji via C08 + caller aliases)
    const bool localHasRealAuthor = !item.author.trimmed().isEmpty() && !isGenericAuthorPlaceholder(item.author);
    QSet<QString> localAuthKeys;
    QSet<QString> localAuthPhon;
    if (localHasRealAuthor) {
        collectAuthorSignatures(item.author, localAuthKeys, localAuthPhon);
        if (options.authorAltNames != nullptr) {
            const QString ak = canonicalAuthorKey(item.author);
            for (const QString& alt : options.authorAltNames->value(ak)) {
                collectAuthorSignatures(alt, localAuthKeys, localAuthPhon);
            }
        }
    }

    QSet<QString> hitAuthKeys;
    QSet<QString> hitAuthPhon;
    collectAuthorSignatures(hit.author, hitAuthKeys, hitAuthPhon);
    collectAuthorSignatures(hit.circle, hitAuthKeys, hitAuthPhon);
    collectAuthorSignatures(hit.artist, hitAuthKeys, hitAuthPhon);
    if (!hit.titleJp.isEmpty()) {
        const JpTitleCreatorInfo jpCreator = extractJpCreatorFromTitle(hit.titleJp);
        if (jpCreator.hasCreator()) {
            collectAuthorSignatures(jpCreator.rawCreator, hitAuthKeys, hitAuthPhon);
            collectAuthorSignatures(jpCreator.circle, hitAuthKeys, hitAuthPhon);
            collectAuthorSignatures(jpCreator.artist, hitAuthKeys, hitAuthPhon);
        }
    }
    const bool hitHasRealAuthor = !hitAuthKeys.isEmpty() || !hitAuthPhon.isEmpty();

    if (localHasRealAuthor && hitHasRealAuthor) {
        bool matched = false;
        for (const QString& la : localAuthKeys) {
            for (const QString& ha : hitAuthKeys) {
                if (la == ha || (la.size() >= 3 && ha.contains(la)) || (ha.size() >= 3 && la.contains(ha))) {
                    matched = true;
                    break;
                }
            }
            if (matched) break;
        }
        if (!matched) {
            for (const QString& lp : localAuthPhon) {
                for (const QString& hp : hitAuthPhon) {
                    if (lp == hp || (lp.size() >= 4 && hp.contains(lp)) || (hp.size() >= 4 && lp.contains(hp))) {
                        matched = true;
                        break;
                    }
                }
                if (matched) break;
            }
        }
        if (matched) {
            ver.authorMatch = 1;
        } else {
            // Only flag a hard author conflict (-1) when both sides share a script (Latin<->Latin or JP<->JP).
            // Untransliterated Kanji or Katakana loanwords across scripts remain neutral (0) rather than false conflict.
            const bool localJp = containsJapaneseScript(item.author);
            const bool localLat = containsLatinScript(item.author);
            const QString hitAuthorBlob = hit.author + QLatin1Char(' ') + hit.circle + QLatin1Char(' ') + hit.artist;
            const bool hitJp = containsJapaneseScript(hitAuthorBlob);
            const bool hitLat = containsLatinScript(hitAuthorBlob);
            const bool sharedScript = (localLat && hitLat) || (localJp && hitJp);
            ver.authorMatch = sharedScript ? -1 : 0;
        }
    } else {
        ver.authorMatch = 0;
    }

    // 4) Cover dHash visual signal (C10 reuse) when precomputed or coverUrl fetching enabled
    const bool wantCover = hit.coverDHash.has_value() || (options.enableCoverDHash && !hit.coverUrl.isEmpty());
    if (wantCover) {
        const std::optional<std::uint64_t> localHash =
            options.itemCoverDHash.has_value() ? options.itemCoverDHash : computeLocalCoverDHash(item);
        if (localHash.has_value()) {
            const std::optional<std::uint64_t> remoteHash =
                hit.coverDHash.has_value()
                    ? hit.coverDHash
                    : computeRemoteCoverDHash(hit.coverUrl, options.check, options.transport);
            if (remoteHash.has_value()) {
                ver.coverDHashDist = hammingDistance64(*localHash, *remoteHash);
            }
        }
    }
    const bool coverConfirmed = ver.coverDHashDist.has_value() && (*ver.coverDHashDist <= options.coverMatchMaxDist);
    const bool coverMismatch = ver.coverDHashDist.has_value() && (*ver.coverDHashDist >= options.coverMismatchMinDist);

    // 5) Combined score & pre-ranking decision gate
    double combined = ver.titleScore * 0.72;
    if (ver.idMatch == 1) combined = std::max(combined, 0.98);
    if (ver.authorMatch == 1) combined += 0.22;
    else if (ver.authorMatch == -1) combined -= 0.28;
    if (coverConfirmed) combined += 0.28;
    else if (coverMismatch) combined -= 0.30;
    ver.score = std::clamp(combined, 0.0, 1.0);

    // Exact RJ / gallery ID match
    if (ver.idMatch == 1) {
        if (coverMismatch && *ver.coverDHashDist >= 32 && ver.titleScore < 0.30) {
            ver.accepted = true;
            ver.uncertain = true;
            ver.reason = QStringLiteral("Код совпал, но обложка сильно отличается (dHash=%1) — только предложение")
                             .arg(*ver.coverDHashDist);
            return ver;
        }
        ver.accepted = true;
        ver.uncertain = false;
        ver.score = std::max(ver.score, 0.96);
        ver.reason = QStringLiteral("Точное совпадение кода работы (%1)").arg(hit.source);
        return ver;
    }

    // Hard rejects BEFORE ranking
    if (ver.titleScore < 0.35 && !coverConfirmed) {
        ver.accepted = false;
        ver.uncertain = false;
        ver.reason = QStringLiteral("Название не совпадает с локальной работой (%1, схожесть %2%)")
                         .arg(hit.source)
                         .arg(static_cast<int>(std::lround(ver.titleScore * 100.0)));
        return ver;
    }
    if (ver.authorMatch == -1 && ver.titleScore < 0.85 && !coverConfirmed) {
        ver.accepted = false;
        ver.uncertain = false;
        ver.reason = QStringLiteral("Другой автор и неполное совпадение названия (%1)").arg(hit.source);
        return ver;
    }
    if (coverMismatch && ver.titleScore < 0.65 && ver.authorMatch <= 0) {
        ver.accepted = false;
        ver.uncertain = false;
        ver.reason = QStringLiteral("Обложка не совпала (dHash=%1) и текст ненадёжен (%2)")
                         .arg(*ver.coverDHashDist)
                         .arg(hit.source);
        return ver;
    }

    // Disputed / borderline cases -> PROPOSAL ONLY (uncertain = true, NEVER auto-applied!)
    if (ver.authorMatch == -1 && !coverConfirmed) {
        ver.accepted = true;
        ver.uncertain = true;
        ver.reason = QStringLiteral("Название похоже, но указан другой автор (%1) — только предложение").arg(hit.author);
        return ver;
    }
    if (coverMismatch) {
        ver.accepted = true;
        ver.uncertain = true;
        ver.reason = QStringLiteral("Обложка отличается (dHash=%1) — проверьте вручную перед применением")
                         .arg(*ver.coverDHashDist);
        return ver;
    }
    if (ver.titleScore < 0.35 && coverConfirmed && ver.authorMatch <= 0) {
        ver.accepted = true;
        ver.uncertain = true;
        ver.reason = QStringLiteral("Обложка совпала по dHash (%1), но название отличается — только предложение")
                         .arg(*ver.coverDHashDist);
        return ver;
    }
    if (ver.titleScore < 0.65 && ver.authorMatch == 0 && !coverConfirmed) {
        ver.accepted = true;
        ver.uncertain = true;
        ver.reason = QStringLiteral("Частичное совпадение названия (%1%) без подтверждения автора/обложки — только предложение")
                         .arg(static_cast<int>(std::lround(ver.titleScore * 100.0)));
        return ver;
    }

    // Confident accept
    ver.accepted = true;
    ver.uncertain = false;
    if (coverConfirmed) {
        ver.reason = QStringLiteral("Подтверждено по тексту и обложке dHash=%1 (%2)")
                         .arg(*ver.coverDHashDist)
                         .arg(hit.source);
    } else if (ver.authorMatch == 1) {
        ver.reason = QStringLiteral("Подтверждено по названию и автору (%1)").arg(hit.source);
    } else {
        ver.reason = QStringLiteral("Подтверждено по названию (%1)").arg(hit.source);
    }
    return ver;
}

CandidateVerification defaultVerifyOnlineCandidate(const Item& item, const OnlineHit& hit) {
    return verifyOnlineCandidate(item, hit, CandidateVerifyOptions{});
}

std::vector<OnlineHit> searchCascade(const QString& query,
                                     const Item* item,
                                     int limit,
                                     const QMap<QString, QString>& exhentaiCookies,
                                     const OnlineCancelCheck& check,
                                     const HttpTransport& transport) {
    const QString q = norm(query).simplified();
    if (item != nullptr && (q.isEmpty() || isAllDigits(q) || q.size() < 3)) {
        return searchByCoverHash(*item, limit, exhentaiCookies, check, transport);
    }
    if (q.isEmpty()) {
        return {};
    }
    const QStringList codes = findRjCodes(q);
    if (!codes.isEmpty()) {
        if (auto hit = fetchDlsiteWork(codes.first(), false, check, transport); hit.has_value()) {
            return {*hit};
        }
    }

    QString lastErr;
    for (const FinderFn& finder : buildCascadeFinders(q, exhentaiCookies, check, transport)) {
        callCancelCheck(check);
        try {
            auto hits = finder(q, limit);
            if (!hits.empty()) {
                return hits;
            }
        } catch (const OnlineError& exc) {
            lastErr = QString::fromUtf8(exc.what());
            continue;
        }
    }

    if (item != nullptr) {
        try {
            auto coverHits = searchByCoverHash(*item, 4, exhentaiCookies, check, transport);
            if (!coverHits.empty()) {
                return coverHits;
            }
        } catch (const OnlineError& exc) {
            if (lastErr.isEmpty()) lastErr = QString::fromUtf8(exc.what());
        }
    }
    if (!lastErr.isEmpty()) {
        throw OnlineError(lastErr);
    }
    return {};
}

IdentifiedCandidate autoIdentifyItemDetailed(const Item& item,
                                             const QMap<QString, QString>& exhentaiCookies,
                                             bool preferTags,
                                             const OnlineCancelCheck& check,
                                             const HttpTransport& transport,
                                             const CandidateVerifier& verifier) {
    const CandidateVerifier checkCand = verifier ? verifier : defaultVerifyOnlineCandidate;
    std::optional<IdentifiedCandidate> bestUncertain;

    auto evaluateHit = [&](const std::optional<OnlineHit>& cand) -> std::optional<IdentifiedCandidate> {
        if (!cand.has_value()) return std::nullopt;
        const CandidateVerification v = checkCand(item, *cand);
        if (!v.accepted) return std::nullopt;
        if (v.uncertain) {
            if (!bestUncertain.has_value() || v.score > bestUncertain->verification.score) {
                bestUncertain = IdentifiedCandidate{cand, v};
            }
            return std::nullopt;
        }
        return IdentifiedCandidate{cand, v};
    };

    const QString q = cleanLookupQuery(item);
    if (q.isEmpty() || isAllDigits(q) || q.size() < 3) {
        const auto hits = searchByCoverHash(item, 3, exhentaiCookies, check, transport);
        if (auto ok = evaluateHit(pickBestHit(hits, &item, preferTags, checkCand)); ok.has_value()) {
            return *ok;
        }
        return bestUncertain.value_or(IdentifiedCandidate{});
    }

    if (!item.parsed.codes.isEmpty()) {
        const auto hit = fetchDlsiteWork(item.parsed.codes.first(), false, check, transport);
        if (hit.has_value() && (preferTags ? !hit->tags.isEmpty() : (!hit->author.isEmpty() || !hit->titleJp.isEmpty()))) {
            if (auto verified = evaluateHit(hit); verified.has_value()) {
                return *verified;
            }
        }
    }

    const QString queryStr =
        (!item.author.isEmpty() && q.size() < 8 && !containsJapanese(q))
            ? QStringLiteral("%1 %2").arg(item.author, q)
            : q;
    const QString shortQ = shortFallbackQuery(q);
    QStringList queries{queryStr};
    if (!shortQ.isEmpty() && casefold(shortQ) != casefold(queryStr)) {
        queries.append(shortQ);
    }

    QString lastErr;
    std::optional<IdentifiedCandidate> fallbackHit;
    for (const QString& qTry : queries) {
        for (const FinderFn& finder : buildCascadeFinders(qTry, exhentaiCookies, check, transport)) {
            callCancelCheck(check);
            std::vector<OnlineHit> hits;
            try {
                hits = finder(qTry, 4);
            } catch (const OnlineError& exc) {
                lastErr = QString::fromUtf8(exc.what());
                continue;
            }
            if (hits.empty()) continue;

            // Pre-filter BEFORE ranking (F08)!
            std::optional<OnlineHit> best = pickBestHit(hits, &item, preferTags, checkCand);
            if (!best.has_value()) {
                continue;
            }
            if (best->source == QLatin1String("MangaUpdates") &&
                !best->extra.isEmpty() &&
                (best->author.isEmpty() || (preferTags && best->tags.isEmpty()))) {
                try {
                    best = fetchMangaUpdatesSeries(best->extra.first(), check, transport);
                } catch (const OnlineError&) {
                }
            }
            const auto evaluated = evaluateHit(best);
            if (evaluated.has_value()) {
                if (preferTags) {
                    if (!evaluated->hit->tags.isEmpty()) return *evaluated;
                    if (!fallbackHit.has_value() &&
                        (!evaluated->hit->author.isEmpty() || !evaluated->hit->titleJp.isEmpty())) {
                        fallbackHit = evaluated;
                    }
                } else if (!evaluated->hit->author.isEmpty() || !evaluated->hit->titleJp.isEmpty()) {
                    return *evaluated;
                }
            }
        }
    }
    if (fallbackHit.has_value()) {
        return *fallbackHit;
    }

    // Last resort: cover SHA-1 lookup
    try {
        const auto coverHits = searchByCoverHash(item, 2, exhentaiCookies, check, transport);
        if (!coverHits.empty()) {
            const auto evaluated = evaluateHit(pickBestHit(coverHits, &item, preferTags, checkCand));
            if (evaluated.has_value() &&
                (!evaluated->hit->tags.isEmpty() || !evaluated->hit->author.isEmpty() ||
                 !evaluated->hit->titleJp.isEmpty())) {
                return *evaluated;
            }
        }
    } catch (const OnlineError& exc) {
        if (lastErr.isEmpty()) lastErr = QString::fromUtf8(exc.what());
    }

    if (bestUncertain.has_value()) {
        return *bestUncertain;
    }
    if (!lastErr.isEmpty()) {
        throw OnlineError(lastErr);
    }
    return {};
}

std::optional<OnlineHit> autoIdentifyItem(const Item& item,
                                          const QMap<QString, QString>& exhentaiCookies,
                                          bool preferTags,
                                          const OnlineCancelCheck& check,
                                          const HttpTransport& transport,
                                          const CandidateVerifier& verifier) {
    const IdentifiedCandidate res =
        autoIdentifyItemDetailed(item, exhentaiCookies, preferTags, check, transport, verifier);
    if (res.hit.has_value() && res.verification.accepted && !res.verification.uncertain) {
        return res.hit;
    }
    return std::nullopt;
}

BatchIdentifyResult batchIdentifyItems(const std::vector<Item>& items,
                                       Store& store,
                                       const BatchIdentifyOptions& options) {
    const bool preferTags = (options.mode == QLatin1String("tags"));
    QMap<QString, QString> authorMap = options.existingAuthorMap;
    const DecisionsMap existingDecisions = store.decisions();
    const CandidateVerifier checkCand =
        options.verifier ? options.verifier : defaultVerifyOnlineCandidate;

    BatchIdentifyResult res;
    const int total = static_cast<int>(items.size());
    const QString prefix = preferTags ? QStringLiteral("Загрузка тегов") : QStringLiteral("Поиск в сети");

    for (int idx = 0; idx < total; ++idx) {
        try {
            callCancelCheck(options.check);
        } catch (const mma::diag::CancelledError&) {
            res.cancelled = true;
            return res;
        }

        const Item& it = items[static_cast<std::size_t>(idx)];
        if (options.progress) {
            options.progress(idx, total,
                             QStringLiteral("%1 (%2/%3, найдено %4): %5")
                                 .arg(prefix)
                                 .arg(idx + 1)
                                 .arg(total)
                                 .arg(res.found)
                                 .arg(it.title.left(34)));
        }

        std::optional<OnlineHit> hit;
        try {
            if (options.itemFinderOverride) {
                hit = options.itemFinderOverride(it);
            } else {
                const IdentifiedCandidate detailed = autoIdentifyItemDetailed(
                    it, options.exhentaiCookies, preferTags, options.check, options.transport, checkCand);
                hit = detailed.hit;
            }
        } catch (const mma::diag::CancelledError&) {
            res.cancelled = true;
            return res;
        } catch (const OnlineError& exc) {
            const QString errMsg = QString::fromUtf8(exc.what());
            res.errors.append(errMsg);
            if (res.errors.size() >= 3) {
                throw OnlineError(errMsg);
            }
            continue;
        }

        const bool useful = hit.has_value() &&
                            (!hit->tags.isEmpty() || !hit->author.isEmpty() || !hit->titleJp.isEmpty());
        if (!useful) {
            res.skipped += 1;
        } else {
            const CandidateVerification ver = checkCand(it, *hit);
            if (!ver.accepted) {
                res.skipped += 1;
            } else if (ver.uncertain) {
                // Uncertain match -> record as suggestion only, NEVER overwrite local metadata!
                if (!hit->author.isEmpty()) {
                    res.authorSuggestions.push_back(BatchAuthorSuggestion{
                        it.uid, it.title, it.author, hit->author, hit->source, hit->url, ver.reason});
                }
                res.skipped += 1;
            } else {
                const QString matchedAuthor =
                    !hit->author.isEmpty() ? matchExistingAuthor(hit->author, authorMap) : QString();
                const bool hasManualEdit = existingDecisions.contains({QStringLiteral("edit"), it.uid});

                if (!matchedAuthor.isEmpty() && it.author.isEmpty() && !preferTags && !hasManualEdit) {
                    JsonObject fields;
                    fields.insert(QStringLiteral("title"), JsonValue(it.title));
                    fields.insert(QStringLiteral("author"), JsonValue(matchedAuthor));
                    fields.insert(QStringLiteral("number"), JsonValue(it.number));
                    fields.insert(QStringLiteral("volume"), JsonValue(it.volume));
                    fields.insert(QStringLiteral("lang"), JsonValue(it.lang));
                    fields.insert(QStringLiteral("translator"), JsonValue(it.translator));
                    fields.insert(QStringLiteral("marker"), JsonValue(it.marker));

                    JsonObject editVal;
                    editVal.insert(QStringLiteral("digest"), JsonValue(it.digest));
                    editVal.insert(QStringLiteral("fields"), JsonValue(std::move(fields)));
                    store.decide(QStringLiteral("edit"), it.uid, JsonValue(std::move(editVal)), it.path);

                    const QString ak = canonicalAuthorKey(matchedAuthor);
                    if (!ak.isEmpty() && !authorMap.contains(ak)) {
                        authorMap.insert(ak, matchedAuthor);
                    }
                } else if (!matchedAuthor.isEmpty() && !it.author.isEmpty() && !preferTags &&
                           canonicalAuthorKey(matchedAuthor) != canonicalAuthorKey(it.author)) {
                    res.authorSuggestions.push_back(BatchAuthorSuggestion{
                        it.uid, it.title, it.author, matchedAuthor, hit->source, hit->url, ver.reason});
                }

                const std::optional<WorkMeta> existingMeta = store.getWorkMeta(it.uid);
                QStringList rawTags;
                if (existingMeta.has_value() && !existingMeta->tags.isEmpty()) {
                    rawTags.append(existingMeta->tags);
                }
                rawTags.append(hit->tags);
                const QStringList mergedTags = normalizeTags(rawTags);

                WorkMetaPatch patch;
                auto pickFill = [&](const QString& existing, const QString& incoming) -> std::optional<QString> {
                    const QString val = !existing.isEmpty() ? existing : incoming;
                    return !val.isEmpty() ? std::optional<QString>(val) : std::nullopt;
                };
                patch.titleJp = pickFill(existingMeta ? existingMeta->titleJp : QString(), hit->titleJp);
                patch.series = pickFill(existingMeta ? existingMeta->series : QString(), hit->series);
                patch.releaseDate = pickFill(existingMeta ? existingMeta->releaseDate : QString(), hit->date);
                patch.rjCode = pickFill(existingMeta ? existingMeta->rjCode : QString(), hit->rjCode);
                patch.sourceUrl = pickFill(existingMeta ? existingMeta->sourceUrl : QString(), hit->url);
                if (!mergedTags.isEmpty()) {
                    patch.tagsList = mergedTags;
                }
                store.saveWorkMeta(it.uid, patch);
                res.found += 1;
                if (options.onSaved) {
                    options.onSaved(res.found, idx + 1, total);
                }
            }
        }

        if (idx + 1 < total && options.delayMs > 0) {
            try {
                sleepWithCancel(options.delayMs, options.check);
            } catch (const mma::diag::CancelledError&) {
                res.cancelled = true;
                return res;
            }
        }
    }

    if (options.progress) {
        options.progress(total, total, QStringLiteral("Готово"));
    }
    return res;
}

BatchIdentifyResult batchFetchTags(const std::vector<Item>& items,
                                   Store& store,
                                   BatchIdentifyOptions options) {
    options.mode = QStringLiteral("tags");
    return batchIdentifyItems(items, store, options);
}

BindingAuditReport auditExistingOnlineBindings(const std::vector<Item>& items,
                                               const Store& store,
                                               const BindingAuditOptions& options) {
    // Strictly read-only audit against `const Store&` — NEVER writes or overwrites any binding!
    const QMap<QString, WorkMeta> metaMap = store.allWorkMeta();
    BindingAuditReport report;

    for (const Item& it : items) {
        callCancelCheck(options.check);
        const auto mIt = metaMap.constFind(it.uid);
        if (mIt == metaMap.constEnd()) continue;
        const WorkMeta& wm = mIt.value();
        const bool hasBinding = !wm.rjCode.trimmed().isEmpty() || !wm.sourceUrl.trimmed().isEmpty() ||
                                !wm.titleJp.trimmed().isEmpty() || !wm.series.trimmed().isEmpty();
        if (!hasBinding) continue;

        report.checked += 1;
        OnlineHit candidate;
        if (options.bindingHitProvider) {
            if (const auto provided = options.bindingHitProvider(it, wm); provided.has_value()) {
                candidate = *provided;
            }
        }
        if (candidate.title.isEmpty() && candidate.titleJp.isEmpty() &&
            candidate.rjCode.isEmpty() && candidate.url.isEmpty()) {
            candidate.source = QStringLiteral("Сохранённая привязка");
            candidate.title = !wm.series.isEmpty() ? wm.series : wm.titleJp;
            candidate.titleJp = wm.titleJp;
            candidate.series = wm.series;
            candidate.rjCode = wm.rjCode;
            candidate.url = wm.sourceUrl;
        }

        CandidateVerifyOptions vOpts;
        vOpts.authorAltNames = options.authorAltNames;
        vOpts.enableCoverDHash = options.enableCoverDHash;
        vOpts.transport = options.transport;
        vOpts.check = options.check;
        const CandidateVerification ver = verifyOnlineCandidate(it, candidate, vOpts);

        BindingAuditEntry entry;
        entry.uid = it.uid;
        entry.title = it.title;
        entry.author = it.author;
        entry.score = ver.score;
        entry.savedRjCode = wm.rjCode;
        entry.savedSourceUrl = wm.sourceUrl;
        entry.savedTitleJp = wm.titleJp;
        entry.savedSeries = wm.series;
        entry.coverDHashDist = ver.coverDHashDist;
        entry.reason = ver.reason;

        if (!ver.accepted) {
            entry.status = QStringLiteral("mismatch");
            report.mismatchCount += 1;
        } else if (ver.uncertain) {
            entry.status = QStringLiteral("uncertain");
            report.uncertainCount += 1;
        } else {
            entry.status = QStringLiteral("ok");
            report.okCount += 1;
        }
        report.entries.push_back(std::move(entry));
    }

    return report;
}

}  // namespace mma::core
