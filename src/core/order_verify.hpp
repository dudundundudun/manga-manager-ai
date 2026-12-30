#pragma once

#include "core/json_codec.hpp"
#include "core/models.hpp"
#include "core/online.hpp"
#include "core/storage.hpp"

#include <QMap>
#include <QPair>
#include <QSet>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>
#include <vector>

namespace mma::core {

struct SourceMetaInfo {
    QString id;
    QString label;
    int weight = 50;
    bool official = false;
    bool jpStore = false;  ///< True for Japanese retail stores (highest chronology priority)
};

/// Metadata (display label, consensus weight, official & JP store flags) for a known order source ID.
SourceMetaInfo sourceMetaForId(const QString& sourceId);

struct SourceFinding {
    QString sourceId;     ///< dlsite_series | bookwalker_series | kobo_series | dlsite | bookwalker | kobo | melonbooks | doujinlabo | events_titles | anilist | mangaupdates | exhentai | ehentai | chaika
    QString sourceLabel;
    QString date;         ///< YYYY-MM-DD or YYYY-MM or YYYY
    int position = 0;     ///< 1-based position inside an official series list (0 = none)
    QString series;
    QString title;
    QString titleJp;
    QString author;
    QString rjCode;
    QString url;
    QString note;
    QStringList relations;

    bool operator==(const SourceFinding& other) const = default;
};

struct ItemEvidence {
    QString uid;
    QString folderName;
    QString title;
    QString author;
    QString lang;
    int pages = 0;
    QString titleJp;
    QString seriesName;
    QString rjCode;
    QString eventLabel;
    QString eventDate;
    bool isCompilation = false;
    bool isExtra = false;
    QString familyKey;
    std::optional<double> partRank;
    QMap<QString, SourceFinding> findings;

    /// Return `{date, sourceLabel}` from the highest-priority Japanese retail store, or empty pair.
    QPair<QString, QString> bestJpStoreDate() const;
    /// Return true if at least one Japanese retail store provided a date or official series position.
    bool hasJpStoreEvidence() const;
    /// Return `{date, sourceLabel}` from the highest-priority official source (JP stores first), or empty pair.
    QPair<QString, QString> bestOfficialDate() const;
    /// Return `{date, sourceLabel}` preferring JP stores -> official sources -> upload-date sites.
    QPair<QString, QString> bestAnyDate() const;
};

struct SourceOrder {
    QString sourceId;
    QString label;
    int weight = 50;
    bool official = false;
    bool jpStore = false;
    QStringList orderedUids;           ///< Subset of queue items ordered by this source
    QMap<QString, QString> notes;      ///< uid -> short date/position/reason
};

struct OrderWarning {
    QString severity;  ///< "conflict" | "warning" | "info"
    QString kind;      ///< "source_conflict" | "date_mismatch" | "mixed_series" | "duplicate_or_alt" | "missing_coverage"
    QString title;
    QString detail;
    QStringList uids;
};

struct OrderReport {
    std::vector<Item> items;
    QMap<QString, ItemEvidence> evidence;
    std::vector<SourceOrder> sourceOrders;
    QStringList recommendedUids;
    std::vector<OrderWarning> warnings;
    QString seriesTitle;
    QString author;
    QString summary;
    QStringList fetchedSites;

    /// Return items ordered according to `"consensus"` or a specific `sourceId` (unmatched items appended in consensus order).
    std::vector<Item> orderedItems(const QString& sourceId = QStringLiteral("consensus")) const;

    /// UIDs involved in at least one severity=="conflict" warning.
    QSet<QString> conflictUids() const;

    /// Compact JSON-serializable summary of all multi-site evidence & conflicts for AI / MCP audit.
    JsonObject toAiPayload() const;
};

struct TitleFamilyRank {
    QString familyKey;
    std::optional<double> partRank;
    bool isCompilation = false;
    bool isExtra = false;
};

/// Parse Comiket (C50..C115), COMITIA (60..180), COMIC1 (1..30), YYYY-MM(-DD), or [YYYY] tags.
/// Returns `{YYYY-MM(-DD), eventLabel}` or empty pair.
QPair<QString, QString> extractEventDate(const QString& text);

/// Strip leading event/circle brackets and trailing scanlation tags from a Japanese title.
QString extractCleanJpTitle(const QString& rawJp);

/// Infer story family root key, within-family part rank, compilation flag, and extra flag.
TitleFamilyRank extractTitleFamilyAndRank(const Item& item);

/// Guard against attaching unrelated catalog search results (supports optional F08 CandidateVerifier).
bool isRelevantOrderHit(const Item& item,
                        const OnlineHit& hit,
                        const QString& jpHint = {},
                        const CandidateVerifier& verifier = {});

/// Select the best relevant OnlineHit from a catalog search result list.
std::optional<OnlineHit> pickRelevantOrderHit(const std::vector<OnlineHit>& hits,
                                              const Item& item,
                                              const QString& jpHint = {},
                                              const CandidateVerifier& verifier = {});

/// Find 1-based position of `item` inside a DLsite/Kobo series titles list (0 if not matched).
int matchSeriesPosition(const Item& item,
                        const ItemEvidence& ev,
                        const SeriesListResult& seriesRes);

/// Build baseline local evidence from folder name, event tags, title rank, and stored WorkMeta.
ItemEvidence buildLocalEvidence(const Item& item, const WorkMeta* meta = nullptr);

/// Pure cross-source analysis engine: computes per-source orders, weighted consensus, and Russian warnings.
OrderReport analyzeOrderEvidence(const std::vector<Item>& items,
                                 const QMap<QString, ItemEvidence>& evidenceMap = {},
                                 const QStringList& fetchedSites = {});

struct OrderVerifyOptions {
    QMap<QString, QString> exhentaiCookies;
    int delayMs = 250;
    std::function<void(int, int, const QString&)> progress;
    OnlineCancelCheck check;
    HttpTransport transport;
    CandidateVerifier verifier;       ///< Optional candidate filter (tightened by F08)
    bool queryJpStores = true;        ///< Primary Japanese retail stores (DLsite, BookWalker JP, Kobo JP, DoujinLabo/FANZA, Melonbooks)
    bool queryMangaUpdates = false;   ///< Optional extra commercial catalog fallback
    bool queryBookWalker = true;      ///< Included in Japanese retail store cascade by default
};

/// Live multi-site order verification orchestrator: prioritizes Japanese retail stores
/// (DLsite + Books/SRI series, BookWalker JP + series, Rakuten Kobo JP + series, DoujinLabo/FANZA, Melonbooks)
/// with E-Hentai/ExHentai/Chaika metadata lookup and AniList fallback, saves discovered WorkMeta &
/// `builder_order_audit` into SQLite, and returns an OrderReport without mutating any queue.
OrderReport verifyQueueOrder(const std::vector<Item>& items,
                             Store* store = nullptr,
                             const OrderVerifyOptions& options = {});

/// Persisted per-work chronological ranking & check timestamps stored under `"chronology_state"`.
struct ChronologyState {
    QMap<QString, int> ranks;        ///< uid -> 1-based verified chronological order within author/series
    QMap<QString, QString> sources;  ///< uid -> confirming store/source label (e.g. "DLsite", "BookWalker JP")
    QMap<QString, QString> checked;  ///< uid -> YYYY-MM-DD when last checked online

    JsonObject toJson() const;
    static ChronologyState fromJson(const JsonValue& v);
    bool operator==(const ChronologyState& other) const = default;
};

/// Load persisted chronology state from Store (`"chronology_state"` key).
ChronologyState loadChronologyState(const Store& store);

/// Save persisted chronology state into Store (`"chronology_state"` key).
void saveChronologyState(Store& store, const ChronologyState& state);

/// Merge an OrderReport's verified chronological order (or an explicit UID sequence) into Store's ChronologyState.
ChronologyState recordOrderReportChronology(Store& store,
                                            const OrderReport& report,
                                            const QStringList& explicitOrderedUids = {},
                                            const QString& checkedDateIso = {});

}  // namespace mma::core
