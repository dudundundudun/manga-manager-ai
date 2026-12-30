#pragma once

#include "core/diagnostics.hpp"
#include "core/json_codec.hpp"
#include "core/models.hpp"
#include "core/storage.hpp"

#include <QByteArray>
#include <QMap>
#include <QString>
#include <QStringList>

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace mma::core {

inline constexpr const char* kBrowserUserAgent =
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36";
inline constexpr const char* kApiUserAgent =
    "MangaManagerAI/1.8 (+https://github.com/manga-manager-ai)";
inline constexpr int kDefaultFirstTimeoutMs = 5000;
inline constexpr int kDefaultRetryTimeoutMs = 12000;
inline constexpr qint64 kDefaultMaxBodyBytes = 5LL * 1024LL * 1024LL;

/// User-friendly network/access exception with clear VPN hints when a site blocks or times out.
class OnlineError : public mma::diag::AppError {
public:
    explicit OnlineError(const QString& message, const std::string& cause = {})
        : AppError(message.toStdString(), "OnlineError", cause) {}
};

struct SiteEntry {
    QString id;
    QString name;
    QString category;  ///< "author" | "order"
    QString note;
    QString url;

    JsonObject toJson() const;
    static std::optional<SiteEntry> fromJson(const JsonValue& val);
    bool operator==(const SiteEntry& other) const = default;
};

struct OnlineHit {
    QString source;
    QString title;
    QString titleJp;
    QString author;
    QString circle;
    QString artist;
    QString series;
    QString seriesUrl;
    QString date;
    int pages = 0;
    QString url;
    QString rjCode;
    QString coverUrl;
    std::optional<std::uint64_t> coverDHash;
    QStringList altTitles;
    QStringList tags;
    QStringList extra;

    bool operator==(const OnlineHit& other) const = default;
};

struct SeriesListResult {
    QString source;
    QString title;
    QString author;
    QString url;
    QStringList titles;
    QStringList dates;

    bool operator==(const SeriesListResult& other) const = default;
};

struct HttpRequest {
    QString url;
    QString method = QStringLiteral("GET");
    QMap<QString, QString> headers;
    QByteArray body;
    int timeoutMs = kDefaultRetryTimeoutMs;
    qint64 maxBodyBytes = kDefaultMaxBodyBytes;
};

struct HttpResponse {
    int statusCode = 0;
    QByteArray body;
    QString networkError;
    bool timedOut = false;
    bool cancelled = false;
};

using OnlineCancelCheck = std::function<void()>;
using HttpTransport = std::function<HttpResponse(const HttpRequest&, const OnlineCancelCheck&)>;

struct HttpFetchOptions {
    std::optional<JsonValue> jsonBody;
    QByteArray rawBody;
    QString method;
    QMap<QString, QString> headers;
    OnlineCancelCheck check;
    HttpTransport transport;  ///< Optional per-call transport override (falls back to global / Qt Network)
    int firstTimeoutMs = kDefaultFirstTimeoutMs;
    int retryTimeoutMs = kDefaultRetryTimeoutMs;
    int retryDelayMs = 350;
    qint64 maxBodyBytes = kDefaultMaxBodyBytes;
};

/// Built-in 13-site reference directory matching Python `core.online.DEFAULT_SITES`.
const std::vector<SiteEntry>& defaultSites();

/// Load editable site directory from config JSON (falling back to `defaultSites()` if absent/empty).
std::vector<SiteEntry> getSites(const JsonObject& configObj);

/// Build a properly URL-encoded search link from a template containing `{query}` or `{query_path}`.
QString buildSiteUrl(const QString& urlTemplate, const QString& query);

/// Build a plain-Russian VPN error hint matching Python `_vpn_message`.
QString vpnErrorMessage(const QString& siteName, const QString& reason = {});

/// Install or clear a process-wide mock HTTP transport for deterministic offline unit tests.
void setDefaultHttpTransportForTests(HttpTransport transport);

/// RAII guard installing a mock HTTP transport for the current scope.
class ScopedHttpTransport {
public:
    explicit ScopedHttpTransport(HttpTransport transport);
    ~ScopedHttpTransport();
    ScopedHttpTransport(const ScopedHttpTransport&) = delete;
    ScopedHttpTransport& operator=(const ScopedHttpTransport&) = delete;

private:
    HttpTransport previous_;
};

/// Perform a single raw HTTP/HTTPS request using the active transport (test mock or Qt Network).
/// Does not throw on HTTP error status codes; respects cancellation and body limit.
HttpResponse httpExecuteRaw(const HttpRequest& request,
                            const OnlineCancelCheck& check = {});

/// Perform an HTTP/HTTPS request with system proxy/VPN support, timeout, cancel check, retry on
/// transient network failure, 5 MiB body limit, and user-friendly VPN/HTTP error messages.
/// Never logs Cookie / Authorization header values.
QString httpFetch(const QString& url,
                  const QString& siteName,
                  const HttpFetchOptions& options = {});

/// Binary variant returning raw bytes (e.g. for downloading thumbnails in F08).
QByteArray httpFetchBytes(const QString& url,
                          const QString& siteName,
                          const HttpFetchOptions& options = {});

/// Unescape common HTML entities (&amp;, &lt;, &gt;, &quot;, &#39;, &#NNNN;, &#xHHHH;).
QString htmlUnescape(const QString& text);

// --- F04: E-Hentai, ExHentai (cookies), Chaika Archive, and Cover SHA-1 lookup ---

/// Parse ExHentai cookies exported from Cookie-Editor (JSON list/dict, Netscape, or Header String).
QMap<QString, QString> parseExhentaiCookies(const QString& rawText);

/// Return true if both `ipb_member_id` and `ipb_pass_hash` are present and non-empty.
bool hasExhentaiCookies(const QMap<QString, QString>& cookies);

/// Probe whether user-supplied ExHentai cookies open the ExHentai catalog.
QPair<bool, QString> testExhentaiCookies(const QMap<QString, QString>& cookies,
                                         const OnlineCancelCheck& check = {},
                                         const HttpTransport& transport = {});

/// Search E-Hentai HTML + official gdata JSON API.
std::vector<OnlineHit> searchEHentai(const QString& query,
                                     int limit = 8,
                                     const OnlineCancelCheck& check = {},
                                     const HttpTransport& transport = {});

/// Search ExHentai using user cookies (Cookie header is sent STRICTLY to exhentai.org only, never to api.e-hentai.org).
std::vector<OnlineHit> searchExHentai(const QString& query,
                                      const QMap<QString, QString>& cookies,
                                      int limit = 8,
                                      const OnlineCancelCheck& check = {},
                                      const HttpTransport& transport = {});

/// Search Chaika Archive JSON API (`panda.chaika.moe/jsearch/`).
std::vector<OnlineHit> searchChaika(const QString& query,
                                    int limit = 6,
                                    const OnlineCancelCheck& check = {},
                                    const HttpTransport& transport = {});

/// Identify a local folder/archive by SHA-1 hash of its cover image (the image itself is NEVER uploaded).
std::vector<OnlineHit> searchByCoverHash(const Item& item,
                                         int limit = 4,
                                         const QMap<QString, QString>& exhentaiCookies = {},
                                         const OnlineCancelCheck& check = {},
                                         const HttpTransport& transport = {});

// --- F05: Series Catalogs (DLsite RJ/SRI, Kobo JP, MangaUpdates, MangaDex, AniList, BookWalker JP, URL) ---

/// Fetch a single DLsite work by RJ/VJ/BJ product code. Returns std::nullopt if not found or filtered out.
std::optional<OnlineHit> fetchDlsiteWork(const QString& rjCode,
                                         bool comicOnly = false,
                                         const OnlineCancelCheck& check = {},
                                         const HttpTransport& transport = {});

/// Search DLsite Maniax (doujinshi / 18+ comics) by RJ/VJ/BJ code or comic keyword.
std::vector<OnlineHit> searchDlsite(const QString& query,
                                    int limit = 6,
                                    const OnlineCancelCheck& check = {},
                                    const HttpTransport& transport = {});

/// Search DLsite Books (commercial manga / tankobon, BJ codes) by keyword or code.
std::vector<OnlineHit> searchDlsiteBooks(const QString& query,
                                         int limit = 6,
                                         const OnlineCancelCheck& check = {},
                                         const HttpTransport& transport = {});

/// Fetch chronological works list for a DLsite SRI series ID or URL (or RJ work page URL).
SeriesListResult fetchDlsiteSeries(const QString& seriesUrlOrId,
                                   const OnlineCancelCheck& check = {},
                                   const HttpTransport& transport = {});

/// Extract numbered series list (and dates when available) from a Rakuten Kobo JP book/series page.
SeriesListResult fetchKoboSeries(const QString& url,
                                 const OnlineCancelCheck& check = {},
                                 const HttpTransport& transport = {});

/// Search Rakuten Kobo JP storefront catalog (titles, authors, release dates, series links).
std::vector<OnlineHit> searchKoboJp(const QString& query,
                                    int limit = 6,
                                    const OnlineCancelCheck& check = {},
                                    const HttpTransport& transport = {});

/// Search MangaUpdates API v1.
std::vector<OnlineHit> searchMangaUpdates(const QString& query,
                                          int limit = 8,
                                          const OnlineCancelCheck& check = {},
                                          const HttpTransport& transport = {});

/// Fetch full MangaUpdates series details (authors, JP associated title, relations, vote-sorted categories).
OnlineHit fetchMangaUpdatesSeries(const QString& seriesId,
                                  const OnlineCancelCheck& check = {},
                                  const HttpTransport& transport = {});

/// Search MangaDex official REST API.
std::vector<OnlineHit> searchMangaDex(const QString& query,
                                      int limit = 6,
                                      const OnlineCancelCheck& check = {},
                                      const HttpTransport& transport = {});

/// Search AniList official GraphQL API (authors, relations, genres + non-spoiler high-rank tags).
std::vector<OnlineHit> searchAniList(const QString& query,
                                     int limit = 6,
                                     const OnlineCancelCheck& check = {},
                                     const HttpTransport& transport = {});

/// Search BookWalker JP HTML catalog (titles, authors, labels, release dates, series links).
std::vector<OnlineHit> searchBookWalkerJp(const QString& query,
                                          int limit = 6,
                                          const OnlineCancelCheck& check = {},
                                          const HttpTransport& transport = {});

/// Fetch chronological works list & release dates from a BookWalker JP series or product URL.
SeriesListResult fetchBookWalkerSeries(const QString& seriesOrProductUrl,
                                       const OnlineCancelCheck& check = {},
                                       const HttpTransport& transport = {});

/// Search Melonbooks JP catalog (titles, circles/authors, release dates).
std::vector<OnlineHit> searchMelonbooks(const QString& query,
                                        int limit = 6,
                                        const OnlineCancelCheck& check = {},
                                        const HttpTransport& transport = {});

/// Search DoujinLabo (FANZA catalog mirror accessible without JP VPN: titles, circles, release dates).
std::vector<OnlineHit> searchDoujinLabo(const QString& query,
                                        int limit = 6,
                                        const OnlineCancelCheck& check = {},
                                        const HttpTransport& transport = {});

/// Auto-detect catalog from pasted URL (DLsite, BookWalker JP, Rakuten Kobo JP, Wikipedia) and extract chronological titles.
SeriesListResult fetchSeriesFromUrl(const QString& url,
                                    const OnlineCancelCheck& check = {},
                                    const HttpTransport& transport = {});

// --- F06: Smart cascade, candidate verification hook (refined in F08), and batch identify/tags ---

/// Derive a clean search query from a local Item (RJ code, cleaned title, or non-numeric folder name).
QString cleanLookupQuery(const Item& item);

/// Derive a shorter fallback query when a long/subtitled title yields no hits.
QString shortFallbackQuery(const QString& query);

/// Result of pre-ranking & pre-apply verification of an online candidate against a local Item (F06/F08).
struct CandidateVerification {
    bool accepted = true;   ///< True = passed pre-ranking filter (confident or uncertain proposal)
    bool uncertain = false; ///< True = disputed/borderline -> proposal ONLY, never auto-applied!
    double score = 1.0;     ///< Combined relevance score for ranking
    QString reason;
    double titleScore = 0.0;                 ///< Best normalized title similarity (0.0 .. 1.0)
    int authorMatch = 0;                     ///< +1 = matched (incl. JP<->Romaji/aliases), 0 = unknown, -1 = conflict
    int idMatch = 0;                         ///< +1 = exact RJ/ID match, 0 = none, -1 = conflicting RJ/ID
    std::optional<int> coverDHashDist;       ///< Hamming distance (0..64) when cover dHash was compared
};

struct CandidateVerifyOptions {
    const WorkMeta* existingMeta = nullptr;
    const QMap<QString, QStringList>* authorAltNames = nullptr;  ///< Optional C08 alternate author spellings
    std::optional<std::uint64_t> itemCoverDHash;                 ///< Optional precomputed local cover dHash
    bool enableCoverDHash = false;                               ///< Download/compare hit coverUrl dHash via C10
    HttpTransport transport;
    OnlineCancelCheck check;
    int coverMatchMaxDist = 14;     ///< Hamming <= 14 counts as visual confirmation
    int coverMismatchMinDist = 26;  ///< Hamming >= 26 counts as visual mismatch
};

using CandidateVerifier = std::function<CandidateVerification(const Item&, const OnlineHit&)>;

/// Full F08 pre-ranking candidate verification: checks ID/RJ, title similarity, author + JP<->Romaji/alias
/// variants, and optional cover dHash (C10). Borderline/conflicting hits are downgraded to uncertain proposals.
CandidateVerification verifyOnlineCandidate(const Item& item,
                                            const OnlineHit& hit,
                                            const CandidateVerifyOptions& options = {});

/// Default candidate verification hook (delegates to verifyOnlineCandidate with local/offline signals + precomputed dHash).
CandidateVerification defaultVerifyOnlineCandidate(const Item& item, const OnlineHit& hit);

struct IdentifiedCandidate {
    std::optional<OnlineHit> hit;
    CandidateVerification verification;
};

/// Detailed variant returning both confident hits and disputed proposals (with verification reason/scores).
IdentifiedCandidate autoIdentifyItemDetailed(const Item& item,
                                             const QMap<QString, QString>& exhentaiCookies = {},
                                             bool preferTags = false,
                                             const OnlineCancelCheck& check = {},
                                             const HttpTransport& transport = {},
                                             const CandidateVerifier& verifier = {});

/// Smart cascade across all 8/9 sources: stops at the first reliable source returning hits.
std::vector<OnlineHit> searchCascade(const QString& query,
                                     const Item* item = nullptr,
                                     int limit = 6,
                                     const QMap<QString, QString>& exhentaiCookies = {},
                                     const OnlineCancelCheck& check = {},
                                     const HttpTransport& transport = {});

/// Identify the best matching OnlineHit for a local Item across the cascade (0 AI tokens).
std::optional<OnlineHit> autoIdentifyItem(const Item& item,
                                          const QMap<QString, QString>& exhentaiCookies = {},
                                          bool preferTags = false,
                                          const OnlineCancelCheck& check = {},
                                          const HttpTransport& transport = {},
                                          const CandidateVerifier& verifier = {});

struct BatchAuthorSuggestion {
    QString uid;
    QString title;
    QString currentAuthor;
    QString foundAuthor;
    QString source;
    QString url;
    QString reason;
};

struct BatchIdentifyResult {
    int found = 0;
    int skipped = 0;
    bool cancelled = false;
    QStringList errors;
    std::vector<BatchAuthorSuggestion> authorSuggestions;
};

struct BatchIdentifyOptions {
    QMap<QString, QString> exhentaiCookies;
    QString mode = QStringLiteral("identify");  ///< "identify" | "tags"
    int delayMs = 1000;
    QMap<QString, QString> existingAuthorMap;
    std::function<void(int, int, const QString&)> progress;
    OnlineCancelCheck check;
    std::function<void(int, int, int)> onSaved;
    HttpTransport transport;
    CandidateVerifier verifier;  ///< Optional custom pre-apply verifier (defaults to defaultVerifyOnlineCandidate)
    /// Optional test seam overriding per-item lookup without needing raw HTTP fixtures.
    std::function<std::optional<OnlineHit>(const Item&)> itemFinderOverride;
};

/// Autonomous 0-token batch lookup: saves each confirmed hit immediately so cancellation preserves
/// all prior work, never overwrites existing authors or manual edits, and merges tags safely.
BatchIdentifyResult batchIdentifyItems(const std::vector<Item>& items,
                                       Store& store,
                                       const BatchIdentifyOptions& options = {});

/// Convenience wrapper for mode="tags" (merges tags & missing metadata, never touches authors).
BatchIdentifyResult batchFetchTags(const std::vector<Item>& items,
                                   Store& store,
                                   BatchIdentifyOptions options = {});

// --- F08: Read-only re-verification of existing saved online bindings without overwriting ---

struct BindingAuditEntry {
    QString uid;
    QString title;
    QString author;
    QString status;          ///< "ok" | "uncertain" | "mismatch"
    double score = 0.0;
    QString savedRjCode;
    QString savedSourceUrl;
    QString savedTitleJp;
    QString savedSeries;
    std::optional<int> coverDHashDist;
    QString reason;
};

struct BindingAuditReport {
    int checked = 0;
    int okCount = 0;
    int uncertainCount = 0;
    int mismatchCount = 0;
    std::vector<BindingAuditEntry> entries;
};

struct BindingAuditOptions {
    const QMap<QString, QStringList>* authorAltNames = nullptr;
    bool enableCoverDHash = false;
    HttpTransport transport;
    OnlineCancelCheck check;
    /// Optional provider returning a live/cached OnlineHit for a saved binding (if null, audits saved WorkMeta directly).
    std::function<std::optional<OnlineHit>(const Item&, const WorkMeta&)> bindingHitProvider;
};

/// Re-check already saved online bindings in Store WITHOUT overwriting any WorkMeta or decisions.
BindingAuditReport auditExistingOnlineBindings(const std::vector<Item>& items,
                                               const Store& store,
                                               const BindingAuditOptions& options = {});

}  // namespace mma::core
