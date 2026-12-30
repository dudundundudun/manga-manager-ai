#include "core/phone_session.hpp"

#include "core/diagnostics.hpp"
#include "core/phone_page.hpp"
#include "core/reading_state.hpp"
#include "core/zip_reader.hpp"

#include <QBuffer>
#include <QCryptographicHash>
#include <QDateTime>
#include <QFile>
#include <QImageReader>
#include <QPainter>
#include <QPointer>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSet>
#include <QTimeZone>

#include <algorithm>
#include <limits>
#include <utility>

namespace mma::core {
namespace {

constexpr int kMaxPendingJobs = 8;
constexpr int kPageMaxSide = 3072;
constexpr int kCoverMaxSide = 680;
constexpr const char* kOpdsUser = "reader";

QByteArray secret(int wordsCount = 8) {
    QList<quint32> words(wordsCount);
    QRandomGenerator::system()->fillRange(words.data(), words.size());
    return QByteArray(reinterpret_cast<const char*>(words.constData()),
                      words.size() * static_cast<qsizetype>(sizeof(quint32)))
        .toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
}

QByteArray digest(const QByteArray& data) {
    return QCryptographicHash::hash(data, QCryptographicHash::Sha256);
}

QByteArray response(const QByteArray& status,
                    const QByteArray& type = "text/plain",
                    const QByteArray& body = {},
                    const QByteArray& extraHeaders = {},
                    bool omitBody = false,
                    qsizetype explicitLength = -1) {
    const qsizetype contentLen = explicitLength >= 0 ? explicitLength : body.size();
    QByteArray out = "HTTP/1.1 " + status + "\r\nContent-Type: " + type +
                     "\r\nContent-Length: " + QByteArray::number(contentLen) +
                     "\r\nConnection: close\r\nCache-Control: no-store, private\r\nReferrer-Policy: no-referrer\r\n"
                     "X-Content-Type-Options: nosniff\r\nCross-Origin-Resource-Policy: same-origin\r\n"
                     "Content-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; "
                     "img-src blob: data:; connect-src 'self'; base-uri 'none'; form-action 'none'; frame-ancestors 'none'\r\n";
    if (!extraHeaders.isEmpty()) {
        out += extraHeaders;
    }
    out += "\r\n";
    if (!omitBody) {
        out += body;
    }
    return out;
}

QByteArray opdsUnauthorized() {
    return response("401 Unauthorized", "text/plain", {},
                    "WWW-Authenticate: Basic realm=\"Manga Manager AI\", charset=\"UTF-8\"\r\n");
}

struct Request {
    QByteArray verb, target, auth;
};

// Only HTTP/1.1 origin-form requests for the exact selected host. No
// decoding of paths, cookies, redirects, forwarded headers or query tokens.
bool parse(const QByteArray& bytes, const QByteArray& host, Request& request) {
    if (bytes.size() > 8192 || !bytes.endsWith("\r\n\r\n") || bytes.contains('\0')) return false;
    const auto lines = bytes.chopped(4).split('\n');
    if (lines.size() < 2 || lines.size() > 64) return false;
    const auto parts = lines.front().split(' ');
    if (parts.size() != 3 || parts[2] != "HTTP/1.1\r") return false;
    request.verb = parts[0];
    request.target = parts[1];
    QSet<QByteArray> seen;
    for (qsizetype i = 1; i < lines.size(); ++i) {
        auto line = lines[i];
        if (i + 1 < lines.size()) {
            if (!line.endsWith('\r')) return false;
            line.chop(1);
        }
        const auto colon = line.indexOf(':');
        if (colon <= 0 || line.contains('\r')) return false;
        const auto key = line.left(colon).toLower();
        for (char c : key) {
            if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') && c != '-') return false;
        }
        if (seen.contains(key)) return false;
        seen.insert(key);
        const auto value = line.mid(colon + 1).trimmed();
        if (key == "host" && value != host) return false;
        if (key == "origin" && value != "http://" + host) return false;
        if (key == "content-length" && value != "0") return false;
        if (key == "transfer-encoding" || key == "upgrade") return false;
        if (key == "authorization") request.auth = value;
    }
    return seen.contains("host");
}

bool parseCanonicalInt(const QByteArray& raw, int minVal, int maxVal, int& out) {
    bool ok = false;
    const int value = raw.toInt(&ok);
    if (!ok || value < minVal || value > maxVal || raw != QByteArray::number(value)) return false;
    out = value;
    return true;
}

bool parseCanonicalInt64(const QByteArray& raw, qint64 minVal, qint64 maxVal, qint64& out) {
    bool ok = false;
    const qint64 value = raw.toLongLong(&ok);
    if (!ok || value < minVal || value > maxVal || raw != QByteArray::number(value)) return false;
    out = value;
    return true;
}

QString sanitizeChapterLabel(const QString& raw, int index) {
    QString clean = raw.trimmed();
    if (clean.isEmpty() || clean.contains(QLatin1Char('\\')) || clean.contains(QLatin1Char('/')) ||
        clean.contains(QLatin1Char(':'))) {
        return QStringLiteral("Глава %1").arg(index + 1);
    }
    return clean;
}

bool matchesOwner(const QString& path, bool archive, const FileIdentity& owner) {
    const QString dir = archive ? winParentPath(path) : path;
    return winPathsEqual(realDir(dir), dir) && fileId(path) == owner;
}

// The client supplies an index, never a filename. Read only the published
// page, validate its digest, then copy pixels to a new image without EXIF,
// comments, source paths, or arbitrary trailing bytes.
QByteArray phoneImage(const QString& path,
                      bool archive,
                      FileIdentity owner,
                      const Page& page,
                      int maxSide = kPageMaxSide) {
    if (!matchesOwner(path, archive, owner)) return {};
    QByteArray bytes;
    if (archive) {
        ArchiveReader reader(path);
        bytes = reader.readEntryBytes(page.name, static_cast<quint64>(page.size));
    } else {
        const auto filename = winJoinPath(path, page.name);
        if (regularFile(filename).size != page.size) return {};
        QFile file(toWinLongPath(filename));
        if (!file.open(QIODevice::ReadOnly)) return {};
        bytes = file.read(page.size + 1);
    }
    if (bytes.size() != page.size || digest(bytes).toHex() != page.digest.toLatin1()) return {};
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer);
    reader.setDecideFormatFromContent(true);
    reader.setAutoTransform(true);
    const auto image = decodeVerifiedImage(reader, page.name);
    const auto size = image.size().boundedTo(QSize(maxSide, maxSide));
    const QSize fitted = image.size().scaled(size, Qt::KeepAspectRatio).expandedTo(QSize(1, 1));
    QImage clean(fitted, QImage::Format_RGB32);
    if (clean.isNull()) return {};
    clean.fill(Qt::white);
    QPainter painter(&clean);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.drawImage(clean.rect(), image);
    painter.end();
    QByteArray png;
    QBuffer sink(&png);
    if (!sink.open(QIODevice::WriteOnly) || !clean.save(&sink, "PNG")) return {};
    return png;
}

enum class CbzStatus { Ok, Gone, TooLarge };

std::pair<CbzStatus, QByteArray> buildVerifiedBookCbz(const QString& path,
                                                      bool archive,
                                                      FileIdentity owner,
                                                      const std::vector<Page>& pages) {
    if (!matchesOwner(path, archive, owner) || pages.empty()) return {CbzStatus::Gone, {}};
    std::vector<std::pair<QString, QByteArray>> entries;
    entries.reserve(pages.size());
    qint64 totalPngBytes = 0;
    const int width = pages.size() >= 1000 ? 4 : 3;
    for (std::size_t i = 0; i < pages.size(); ++i) {
        const QByteArray png = phoneImage(path, archive, owner, pages[i], kPageMaxSide);
        if (png.isEmpty()) return {CbzStatus::Gone, {}};
        totalPngBytes += png.size();
        if (totalPngBytes > kMaxOpdsCbzBytes) return {CbzStatus::TooLarge, {}};
        const QString neutralName =
            QStringLiteral("%1.png").arg(static_cast<int>(i + 1), width, 10, QLatin1Char('0'));
        entries.emplace_back(neutralName, png);
    }
    const QByteArray cbz = buildCleanMemoryCbz(entries, kMaxOpdsCbzBytes);
    if (cbz.isEmpty()) return {CbzStatus::TooLarge, {}};
    return {CbzStatus::Ok, cbz};
}

}  // namespace

PhoneProgressHooks makeStorePhoneProgressHooks(Store& store) {
    PhoneProgressHooks hooks;
    hooks.load = [&store](const QString& seriesId, const Item& item) -> PhoneProgressState {
        PhoneProgressState out;
        if (store.isClosed() || seriesId.isEmpty() || item.pages.empty()) return out;
        const QString uid = readyCollectionReadingUid(seriesId);
        const ReadingProgress st = loadReadingState(store, uid);
        out.syncRev = st.syncRev;
        out.updatedTs = st.lastReadTs;
        if (st.isStarted()) {
            out.page = resolvePageIndex(item, st.pageName, st.pageDigest, st.pageIndex) + 1;
        }
        return out;
    };
    hooks.save = [&store](const QString& seriesId,
                          const Item& item,
                          int pageIndexZeroBased,
                          qint64 baseSyncRev,
                          bool force,
                          qint64 nowSec) -> ReadingSyncResult {
        if (store.isClosed() || seriesId.isEmpty() || item.pages.empty()) return {};
        Item keyed = item;
        keyed.uid = readyCollectionReadingUid(seriesId);
        return syncReadingPosition(store, keyed, pageIndexZeroBased, baseSyncRev, force, nowSec);
    };
    return hooks;
}

PhoneSession::PhoneSession(std::unique_ptr<PhoneTransport> transport, Guard allowed, Clock clock)
    : transport_(std::move(transport)), allowed_(std::move(allowed)),
      now_(clock ? std::move(clock) : Clock(QDateTime::currentMSecsSinceEpoch)) {
    workers_.setMaxThreadCount(1);
    timer_.setInterval(1000);
    connect(&timer_, &QTimer::timeout, this, [this] {
        if (live() && !transport_->networks().contains(network_)) stop();
    });
}

PhoneSession::~PhoneSession() {
    blockSignals(true);
    stop();
    workers_.waitForDone();
}

bool PhoneSession::permitted() const {
    try {
        return transport_ && allowed_ && allowed_();
    } catch (const std::exception&) {
        return false;
    }
}

QList<PhoneNetwork> PhoneSession::networks() const {
    return permitted() ? transport_->networks() : QList<PhoneNetwork>{};
}

void PhoneSession::start(const JsonObject& plan, const PhoneNetwork& network, int minutes) {
    start(std::vector<JsonObject>{plan}, network, minutes, {});
}

void PhoneSession::start(const std::vector<JsonObject>& plans,
                         const PhoneNetwork& network,
                         int minutes,
                         const PhoneSessionOptions& options) {
    stop();
    if (!permitted()) throw diag::AppError("Доступ по сети отключён или сборник уже недоступен.");
    if (plans.empty()) throw diag::AppError("Выберите хотя бы один готовый сборник.");
    if (!isPhoneNetwork(network) || !networks().contains(network))
        throw diag::AppError("Выберите доступную домашнюю сеть.");
    if (minutes < 1 || minutes > 60) throw diag::AppError("Срок доступа — от 1 до 60 минут.");

    static const QRegularExpression nameRx(QStringLiteral(R"(\A[0-9]{1,12}\.(?:png|jpe?g|bmp|webp|gif)\z)"),
                                           QRegularExpression::CaseInsensitiveOption);
    std::vector<SharedBook> validated;
    validated.reserve(plans.size());
    QSet<QString> seenSeries;

    for (const auto& plan : plans) {
        verifyPlanSeal(plan);
        const QString sid = plan.value(QStringLiteral("series")).toString();
        const QString seal = plan.value(QStringLiteral("seal")).toString();
        if (sid.isEmpty() || seal.isEmpty() || seenSeries.contains(sid)) {
            throw diag::AppError("Проверьте список выбранных сборников.");
        }
        seenSeries.insert(sid);

        auto published = buildPublishedReadableItem(plan);
        if (!published) throw diag::AppError("Готовый сборник не найден.");
        auto& item = published->item;
        const auto identity = FileIdentity::fromJson(plan.value(item.isArchive ? u"archive_id" : u"folder_id"));
        if (!identity || !matchesOwner(item.path, item.isArchive, *identity))
            throw diag::AppError("Сборник изменился. Обновите каталог.");

        qint64 estBytes = 0;
        for (const auto& page : item.pages) {
            if (!nameRx.match(page.name).hasMatch() || page.digest.size() != 64 ||
                page.size <= 0 || page.size > 256LL * 1024 * 1024)
                throw diag::AppError("Проверьте карту страниц и размеры файлов сборника.");
            estBytes += page.size;
        }

        SharedBook entry;
        entry.summary.id = static_cast<int>(validated.size()) + 1;
        entry.summary.seriesId = sid;
        entry.summary.revision = seal.left(16);
        entry.summary.title = plan.value(QStringLiteral("title")).toString();
        entry.summary.author = plan.value(QStringLiteral("author")).toString();
        entry.summary.pageCount = static_cast<int>(item.pages.size());
        entry.summary.estimatedBytes = estBytes;
        for (const auto& ch : published->chapters) {
            entry.summary.chapters.push_back(PhoneChapterInfo{
                ch.chapterIndex,
                sanitizeChapterLabel(ch.label, ch.chapterIndex),
                ch.startPageIndex + 1,
                ch.pageCount,
            });
        }
        entry.item = std::move(item);
        entry.owner = *identity;
        validated.push_back(std::move(entry));
    }

    const auto id = ++generation_;
    const auto boundPort = transport_->listen(network, [this, id](QHostAddress peer, QByteArray wire, PhoneTransport::Reply reply) {
        if (id == generation_ && live()) handle(peer, wire, std::move(reply));
    });
    if (!boundPort) {
        transport_->stop();
        throw diag::AppError("Не удалось открыть доступ в выбранной сети.");
    }
    port_ = boundPort;
    network_ = network;
    host_ = network.address.toString().toLatin1() + ':' + QByteArray::number(port_);
    books_ = std::move(validated);
    code_ = secret(8);
    opdsEnabled_ = options.enableOpds;
    opdsClientSeen_ = false;
    opdsSyncApiUsed_ = false;
    syncClientSeen_ = false;
    lastSyncSummary_.clear();
    if (opdsEnabled_) {
        opdsPassword_ = secret(6);  // 32-char Base64Url, 192-bit ephemeral password
        const QByteArray basicPayload =
            (QByteArray(kOpdsUser) + ':' + opdsPassword_).toBase64();
        opdsAuthHash_ = digest(basicPayload);
    } else {
        opdsPassword_.clear();
        opdsAuthHash_.clear();
    }
    opdsPhone_.clear();
    updatedIso_ = QDateTime::fromMSecsSinceEpoch(now_(), QTimeZone::utc()).toString(Qt::ISODate);
    durationMs_ = minutes * 60000;
    deadline_ = now_() + durationMs_;
    elapsed_.start();
    timer_.start();
    emit stateChanged();
}

void PhoneSession::stop() {
    if (!active()) return;
    ++generation_;
    timer_.stop();
    port_ = 0;
    transport_->stop();
    phone_.clear();
    code_.clear();
    keyHash_.clear();
    opdsEnabled_ = false;
    opdsClientSeen_ = false;
    opdsSyncApiUsed_ = false;
    syncClientSeen_ = false;
    lastSyncSummary_.clear();
    opdsPassword_.clear();
    opdsAuthHash_.clear();
    opdsPhone_.clear();
    updatedIso_.clear();
    host_.clear();
    books_.clear();
    pending_ = 0;
    emit stateChanged();
}

int PhoneSession::remainingSeconds() const {
    if (!active()) return 0;
    const auto ms = std::min(deadline_ - now_(), durationMs_ - elapsed_.elapsed());
    return static_cast<int>((std::max<qint64>(0, ms) + 999) / 1000);
}

bool PhoneSession::live() {
    if (active() && remainingSeconds() > 0 && permitted()) return true;
    stop();
    return false;
}

QByteArray PhoneSession::invitation() const {
    if (code_.isEmpty() || !remainingSeconds()) return {};
    return "http://" + host_ + "/#" + code_;
}

QByteArray PhoneSession::opdsUrl() const {
    if (!opdsEnabled() || !remainingSeconds()) return {};
    return "http://" + host_ + "/opds";
}

QByteArray PhoneSession::opdsUsername() const {
    return opdsEnabled() ? QByteArray(kOpdsUser) : QByteArray{};
}

QByteArray PhoneSession::opdsPassword() const {
    return opdsEnabled() ? opdsPassword_ : QByteArray{};
}

PhoneProgressState PhoneSession::readBookProgress(const SharedBook& book) const {
    if (progressHooks_.load) {
        return progressHooks_.load(book.summary.seriesId, book.item);
    }
    return fallbackProgress_.value(book.summary.seriesId);
}

ReadingSyncResult PhoneSession::writeBookProgress(const SharedBook& book,
                                                  int pageIndexZeroBased,
                                                  qint64 baseSyncRev,
                                                  bool force) {
    const qint64 nowSec = std::max<qint64>(1, now_() / 1000);
    if (progressHooks_.save) {
        return progressHooks_.save(book.summary.seriesId, book.item, pageIndexZeroBased, baseSyncRev, force, nowSec);
    }
    const int n = static_cast<int>(book.item.pages.size());
    const int clamped = std::clamp(pageIndexZeroBased, 0, std::max(0, n - 1));
    PhoneProgressState cur = fallbackProgress_.value(book.summary.seriesId);
    ReadingSyncResult res;
    res.clientPage = clamped + 1;
    res.serverPage = cur.page;
    res.updatedTs = cur.updatedTs;
    res.syncRev = cur.syncRev;
    if (cur.syncRev != baseSyncRev) {
        if (!force && cur.page > 0 && cur.page == clamped + 1) {
            res.ok = true;
            res.recommendedPage = clamped + 1;
            return res;
        }
        if (force || (cur.page > 0 && cur.page != clamped + 1)) {
            res.conflict = true;
            res.recommendedPage = std::max(cur.page, clamped + 1);
            return res;
        }
    }
    cur.page = clamped + 1;
    cur.updatedTs = nowSec;
    cur.syncRev += 1;
    fallbackProgress_.insert(book.summary.seriesId, cur);
    res.ok = true;
    res.serverPage = cur.page;
    res.recommendedPage = cur.page;
    res.updatedTs = cur.updatedTs;
    res.syncRev = cur.syncRev;
    return res;
}

QByteArray PhoneSession::booksJson() const {
    JsonArray arr;
    for (const auto& entry : books_) {
        JsonArray chapters;
        for (const auto& ch : entry.summary.chapters) {
            chapters.emplace_back(JsonObject{
                {QStringLiteral("index"), static_cast<qint64>(ch.index)},
                {QStringLiteral("label"), ch.label},
                {QStringLiteral("start"), static_cast<qint64>(ch.startPage)},
                {QStringLiteral("count"), static_cast<qint64>(ch.pageCount)},
            });
        }
        const PhoneProgressState prog = readBookProgress(entry);
        arr.emplace_back(JsonObject{
            {QStringLiteral("id"), static_cast<qint64>(entry.summary.id)},
            {QStringLiteral("edition"), entry.summary.seriesId},
            {QStringLiteral("revision"), entry.summary.revision},
            {QStringLiteral("title"), entry.summary.title},
            {QStringLiteral("author"), entry.summary.author},
            {QStringLiteral("pages"), static_cast<qint64>(entry.summary.pageCount)},
            {QStringLiteral("cover"), QStringLiteral("/book/%1/cover").arg(entry.summary.id)},
            {QStringLiteral("sync_supported"), true},
            {QStringLiteral("progress"),
             JsonObject{
                 {QStringLiteral("page"), static_cast<qint64>(prog.page)},
                 {QStringLiteral("updated"), prog.updatedTs},
                 {QStringLiteral("sync_rev"), prog.syncRev},
             }},
            {QStringLiteral("chapters"), std::move(chapters)},
        });
    }
    return dumpJsonUtf8(JsonObject{{QStringLiteral("books"), std::move(arr)}});
}

void PhoneSession::handleProgress(int bookIndex,
                                  const QByteArray& verb,
                                  const QList<QByteArray>& parts,
                                  bool fromOpds,
                                  PhoneTransport::Reply reply) {
    const auto& book = books_[static_cast<std::size_t>(bookIndex)];
    const int totalPages = static_cast<int>(book.item.pages.size());

    if (verb == "GET" && parts.size() == 1) {
        if (fromOpds) {
            opdsSyncApiUsed_ = true;
            emit stateChanged();
        }
        const PhoneProgressState cur = readBookProgress(book);
        const JsonObject body{
            {QStringLiteral("edition"), book.summary.seriesId},
            {QStringLiteral("revision"), book.summary.revision},
            {QStringLiteral("page"), static_cast<qint64>(cur.page)},
            {QStringLiteral("pages"), static_cast<qint64>(totalPages)},
            {QStringLiteral("updated"), cur.updatedTs},
            {QStringLiteral("sync_rev"), cur.syncRev},
            {QStringLiteral("sync_supported"), true},
        };
        return reply(response("200 OK", "application/json; charset=utf-8", dumpJsonUtf8(body)));
    }

    // POST /book/<id>/progress/<page>/<revision>/<base_sync_rev>[/force]
    if (verb == "POST" && (parts.size() == 4 || (parts.size() == 5 && parts[4] == "force"))) {
        int pageOneBased = 0;
        qint64 baseSyncRev = 0;
        if (!parseCanonicalInt(parts[1], 1, totalPages, pageOneBased) ||
            !parseCanonicalInt64(parts[3], 0, std::numeric_limits<qint64>::max(), baseSyncRev)) {
            return reply(response("404 Not Found"));
        }
        if (fromOpds) {
            opdsSyncApiUsed_ = true;
        }
        const QByteArray suppliedRev = parts[2];
        if (suppliedRev != book.summary.revision.toLatin1()) {
            const PhoneProgressState cur = readBookProgress(book);
            const JsonObject body{
                {QStringLiteral("status"), QStringLiteral("revision_mismatch")},
                {QStringLiteral("edition"), book.summary.seriesId},
                {QStringLiteral("revision"), book.summary.revision},
                {QStringLiteral("server_page"), static_cast<qint64>(cur.page)},
                {QStringLiteral("pages"), static_cast<qint64>(totalPages)},
                {QStringLiteral("updated"), cur.updatedTs},
                {QStringLiteral("sync_rev"), cur.syncRev},
            };
            return reply(response("409 Conflict", "application/json; charset=utf-8", dumpJsonUtf8(body)));
        }

        const bool force = (parts.size() == 5);
        const ReadingSyncResult wr = writeBookProgress(book, pageOneBased - 1, baseSyncRev, force);
        if (wr.conflict) {
            const JsonObject body{
                {QStringLiteral("status"), QStringLiteral("conflict")},
                {QStringLiteral("edition"), book.summary.seriesId},
                {QStringLiteral("revision"), book.summary.revision},
                {QStringLiteral("server_page"), static_cast<qint64>(wr.serverPage)},
                {QStringLiteral("client_page"), static_cast<qint64>(pageOneBased)},
                {QStringLiteral("recommended_page"), static_cast<qint64>(wr.recommendedPage)},
                {QStringLiteral("pages"), static_cast<qint64>(totalPages)},
                {QStringLiteral("updated"), wr.updatedTs},
                {QStringLiteral("sync_rev"), wr.syncRev},
            };
            return reply(response("409 Conflict", "application/json; charset=utf-8", dumpJsonUtf8(body)));
        }
        if (!wr.ok) {
            return reply(response("410 Gone"));
        }

        syncClientSeen_ = true;
        lastSyncSummary_ = QStringLiteral("%1 · стр. %2 / %3")
                               .arg(book.summary.title.isEmpty() ? QStringLiteral("Сборник %1").arg(book.summary.id)
                                                                 : book.summary.title)
                               .arg(pageOneBased)
                               .arg(totalPages);
        const JsonObject body{
            {QStringLiteral("status"), QStringLiteral("ok")},
            {QStringLiteral("edition"), book.summary.seriesId},
            {QStringLiteral("revision"), book.summary.revision},
            {QStringLiteral("page"), static_cast<qint64>(wr.serverPage)},
            {QStringLiteral("pages"), static_cast<qint64>(totalPages)},
            {QStringLiteral("updated"), wr.updatedTs},
            {QStringLiteral("sync_rev"), wr.syncRev},
        };
        reply(response("200 OK", "application/json; charset=utf-8", dumpJsonUtf8(body)));
        emit progressSynced(book.summary.seriesId, wr.serverPage);
        emit stateChanged();
        return;
    }

    return reply(response("404 Not Found"));
}

void PhoneSession::handle(const QHostAddress& peer, const QByteArray& wire, PhoneTransport::Reply reply) {
    Request request;
    if (!phonePeerAllowed(network_, peer) || !parse(wire, host_, request))
        return reply(response("403 Forbidden"));
    if (request.verb == "GET" && request.target == "/")
        return reply(response("200 OK", "text/html; charset=utf-8", phoneLandingPage()));

    // OPDS endpoints are strictly opt-in and authenticated via ephemeral HTTP Basic Auth.
    if (opdsEnabled_ && (request.target == "/opds" || request.target.startsWith("/opds/"))) {
        handleOpds(peer, request.verb, request.target, request.auth, std::move(reply));
        return;
    }

    if (!request.auth.startsWith("Bearer ") || request.auth.size() != 50)
        return reply(response("401 Unauthorized"));

    const auto hash = digest(request.auth.mid(7));
    if (request.verb == "POST" && request.target == "/pair") {
        if (code_.isEmpty() || hash != digest(code_)) return reply(response("401 Unauthorized"));
        code_.clear();
        phone_ = peer;
        const auto key = secret(8);
        keyHash_ = digest(key);
        const int firstPages = books_.empty() ? 0 : static_cast<int>(books_.front().item.pages.size());
        const JsonObject details{{QStringLiteral("key"), QString::fromLatin1(key)},
                                 {QStringLiteral("pages"), static_cast<qint64>(firstPages)},
                                 {QStringLiteral("seconds"), static_cast<qint64>(remainingSeconds())}};
        reply(response("200 OK", "application/json", dumpJsonUtf8(details)));
        emit stateChanged();
        return;
    }
    if (!paired() || peer != phone_ || hash != keyHash_) return reply(response("401 Unauthorized"));

    // Progress endpoints accept GET and POST; all other browser routes accept GET only.
    if (request.target.startsWith("/book/")) {
        const auto parts = request.target.mid(6).split('/');
        int bookId = 0;
        if (parts.size() < 2 ||
            !parseCanonicalInt(parts[0], 1, static_cast<int>(books_.size()), bookId)) {
            return reply(response("404 Not Found"));
        }
        if (parts[1] == "progress") {
            return handleProgress(bookId - 1, request.verb, parts.mid(1), /*fromOpds=*/false, std::move(reply));
        }
        if (request.verb != "GET") return reply(response("404 Not Found"));
        const auto& book = books_[static_cast<std::size_t>(bookId - 1)];
        if (parts.size() == 2 && parts[1] == "cover") {
            return loadImage(bookId - 1, 0, kCoverMaxSide, std::move(reply));
        }
        if (parts.size() == 3 && parts[1] == "page") {
            int page = 0;
            if (!parseCanonicalInt(parts[2], 1, static_cast<int>(book.item.pages.size()), page)) {
                return reply(response("404 Not Found"));
            }
            return loadImage(bookId - 1, page - 1, kPageMaxSide, std::move(reply));
        }
        return reply(response("404 Not Found"));
    }

    if (request.verb != "GET") return reply(response("404 Not Found"));

    if (request.target == "/books") {
        return reply(response("200 OK", "application/json; charset=utf-8", booksJson()));
    }

    // L01 single-book alias: GET /page/<1..N> maps to book 1.
    if (request.target.startsWith("/page/")) {
        int page = 0;
        if (books_.empty() ||
            !parseCanonicalInt(request.target.mid(6), 1, static_cast<int>(books_.front().item.pages.size()), page)) {
            return reply(response("404 Not Found"));
        }
        return loadImage(0, page - 1, kPageMaxSide, std::move(reply));
    }

    return reply(response("404 Not Found"));
}

void PhoneSession::handleOpds(const QHostAddress& peer,
                              const QByteArray& verb,
                              const QByteArray& target,
                              const QByteArray& auth,
                              PhoneTransport::Reply reply) {
    if (!auth.startsWith("Basic ") || opdsAuthHash_.isEmpty()) {
        return reply(opdsUnauthorized());
    }
    const QByteArray provided = auth.mid(6).trimmed();
    if (provided.isEmpty() || provided.size() > 128 || digest(provided) != opdsAuthHash_) {
        return reply(opdsUnauthorized());
    }
    bool statusChanged = false;
    if (opdsPhone_.isNull()) {
        opdsPhone_ = peer;
        statusChanged = true;
    } else if (peer != opdsPhone_) {
        return reply(opdsUnauthorized());
    }

    // Optional progress sync endpoint for supporting OPDS+sync clients.
    if (target.startsWith("/opds/book/")) {
        const auto parts = target.mid(11).split('/');
        int bookId = 0;
        if (parts.size() >= 2 &&
            parseCanonicalInt(parts[0], 1, static_cast<int>(books_.size()), bookId) &&
            parts[1] == "progress") {
            handleProgress(bookId - 1, verb, parts.mid(1), /*fromOpds=*/true, std::move(reply));
            return;
        }
    }

    if (verb != "GET" && verb != "HEAD") {
        return reply(response("404 Not Found"));
    }

    if (!opdsClientSeen_) {
        opdsClientSeen_ = true;
        statusChanged = true;
    }
    if (statusChanged) {
        emit stateChanged();
    }

    std::vector<PhoneBookSummary> summaries;
    summaries.reserve(books_.size());
    for (const auto& b : books_) {
        PhoneBookSummary s = b.summary;
        const PhoneProgressState prog = readBookProgress(b);
        if (prog.page > 0) {
            s.lastReadPage = prog.page;
            if (prog.updatedTs > 0) {
                s.lastReadIso = QDateTime::fromSecsSinceEpoch(prog.updatedTs, QTimeZone::utc())
                                    .toString(Qt::ISODate);
            }
        }
        summaries.push_back(std::move(s));
    }

    if (target == "/opds") {
        const QByteArray xml = renderOpdsRootFeed(summaries, updatedIso_);
        return reply(response("200 OK",
                              "application/atom+xml;profile=opds-catalog;kind=navigation;charset=utf-8",
                              xml, {}, verb == "HEAD", xml.size()));
    }
    if (target == "/opds/books") {
        const QByteArray xml = renderOpdsBooksFeed(summaries, updatedIso_, kMaxOpdsCbzBytes);
        return reply(response("200 OK",
                              "application/atom+xml;profile=opds-catalog;kind=acquisition;charset=utf-8",
                              xml, {}, verb == "HEAD", xml.size()));
    }
    if (target.startsWith("/opds/book/")) {
        const auto parts = target.mid(11).split('/');
        int bookId = 0;
        if (parts.size() < 2 ||
            !parseCanonicalInt(parts[0], 1, static_cast<int>(books_.size()), bookId)) {
            return reply(response("404 Not Found"));
        }
        const auto& book = books_[static_cast<std::size_t>(bookId - 1)];
        if (parts.size() == 2 && parts[1] == "cover" && verb == "GET") {
            return loadImage(bookId - 1, 0, kCoverMaxSide, std::move(reply));
        }
        // OPDS-PSE 1.1 page streaming uses 0-based pageNumber (0..N-1).
        if (parts.size() == 3 && parts[1] == "page" && verb == "GET") {
            int pageZero = 0;
            if (!parseCanonicalInt(parts[2], 0, static_cast<int>(book.item.pages.size()) - 1, pageZero)) {
                return reply(response("404 Not Found"));
            }
            return loadImage(bookId - 1, pageZero, kPageMaxSide, std::move(reply));
        }
        if (parts.size() == 2 && parts[1] == "download.cbz") {
            return loadCbz(bookId - 1, verb == "HEAD", std::move(reply));
        }
    }

    return reply(response("404 Not Found"));
}

void PhoneSession::loadImage(int bookIndex, int pageIndex, int maxSide, PhoneTransport::Reply reply) {
    if (pending_ >= kMaxPendingJobs) {
        return reply(response("429 Too Many Requests"));
    }
    ++pending_;
    const auto& book = books_[static_cast<std::size_t>(bookIndex)];
    // Keep disk IO and image decoding off the GUI thread. A revoked or
    // superseded session must never deliver a pending frame.
    workers_.start([this, id = generation_, path = book.item.path, archive = book.item.isArchive,
                    owner = book.owner, page = book.item.pages[static_cast<std::size_t>(pageIndex)],
                    maxSide, reply = std::move(reply)] {
        QByteArray png;
        try {
            png = phoneImage(path, archive, owner, page, maxSide);
        } catch (const std::exception&) {
            // Local decoding errors may contain filenames; never forward them.
        }
        QMetaObject::invokeMethod(this, [this, id, reply, png = std::move(png)] {
            if (id != generation_ || !live()) return;
            pending_ = std::max(0, pending_ - 1);
            if (png.isEmpty()) return reply(response("410 Gone"));
            reply(response("200 OK", "image/png", png));
        }, Qt::QueuedConnection);
    });
}

void PhoneSession::loadCbz(int bookIndex, bool headOnly, PhoneTransport::Reply reply) {
    if (pending_ >= kMaxPendingJobs) {
        return reply(response("429 Too Many Requests"));
    }
    ++pending_;
    const auto& book = books_[static_cast<std::size_t>(bookIndex)];
    const int bookId = book.summary.id;
    workers_.start([this, id = generation_, bookId, headOnly, path = book.item.path,
                    archive = book.item.isArchive, owner = book.owner, pages = book.item.pages,
                    reply = std::move(reply)] {
        std::pair<CbzStatus, QByteArray> result{CbzStatus::Gone, {}};
        try {
            result = buildVerifiedBookCbz(path, archive, owner, pages);
        } catch (const std::exception&) {
            result = {CbzStatus::Gone, {}};
        }
        QMetaObject::invokeMethod(this, [this, id, bookId, headOnly, reply, result = std::move(result)] {
            if (id != generation_ || !live()) return;
            pending_ = std::max(0, pending_ - 1);
            if (result.first == CbzStatus::TooLarge) return reply(response("413 Payload Too Large"));
            if (result.first != CbzStatus::Ok || result.second.isEmpty()) return reply(response("410 Gone"));
            const QByteArray disp =
                "Content-Disposition: attachment; filename=\"book-" + QByteArray::number(bookId) + ".cbz\"\r\n";
            reply(response("200 OK", "application/vnd.comicbook+zip",
                           result.second, disp, headOnly, result.second.size()));
        }, Qt::QueuedConnection);
    });
}

}  // namespace mma::core
