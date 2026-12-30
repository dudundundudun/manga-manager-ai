#pragma once

#include "core/ai_models.hpp"
#include "core/authors.hpp"
#include "core/catalog.hpp"
#include "core/json_codec.hpp"
#include "core/local_ai.hpp"
#include "core/models.hpp"
#include "core/planner.hpp"
#include "core/storage.hpp"

#include <QMap>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>
#include <vector>

namespace mma::core {

struct ResearchCandidate {
    Item item;
    QString title;
    QString author;
    QString reason;

    bool operator==(const ResearchCandidate& other) const = default;
};

struct ResearchResult {
    Catalog catalog;
    std::vector<std::vector<ResearchCandidate>> rows;
    QString modelName;
    QString engine;
    int considered = 0;
    int requests = 0;
    int cached = 0;
    QString failure;
    int unmatched = 0;
    int unanswered = 0;
    int rejected = 0;
    QMap<QString, int> proposed;

    int found() const noexcept;

    /// Build a `story` decision JSON object from user choices aligned with `rows`.
    /// Validates length, membership, offline/conflicts, no duplicate UID or digest, and >= 2 items.
    /// Throws mma::diag::AppError(..., "ValueError") on invalid selection.
    JsonObject buildStory(const std::vector<std::optional<ResearchCandidate>>& choices) const;
};

/// Filter items eligible for TOC verification (excludes hidden series, other stories, split/stale/offline/conflicts).
std::vector<Item> availableForResearch(const std::vector<Item>& items,
                                       const std::vector<Series>& series,
                                       const DecisionsMap& decisions,
                                       const QString& sid);

/// Strip convention tags & curly-brace translator tags to describe a candidate title cleanly.
ResearchCandidate describeCandidate(const Item& item);

/// Guard against paths, URLs, control chars, or excessively long titles (>400 chars).
bool safeResearchTitle(const QString& title);

/// Return catalog-compatible candidates (filters out conflicts, offline, bare numeric folders, and foreign authors).
std::vector<ResearchCandidate> compatibleCandidates(const std::vector<Item>& items,
                                                    const Catalog& catalog);

/// Deterministic opaque batches (A..X, max 24 titles / 2600 UTF-8 bytes) for catalog matching.
std::vector<QMap<QString, int>> catalogBatches(const Catalog& catalog);

/// Disambiguate e.g. 'Sea' vs 'Sea 2' only when a corroborated local title pair exists.
int suffixPosition(const QStringList& titles,
                   int proposed,
                   const QString& query,
                   const QStringList& localTitles);

/// Return explicit chapter/volume number (ignoring scanner's neighbor-inferred chapter guesses).
QString explicitNumber(const Item& item, const QString& unit);

/// Match local library items against a numbered Catalog without AI (exact titles + exact series&number).
ResearchResult investigateOffline(const std::vector<Item>& items,
                                  const Catalog& catalog,
                                  const std::function<void(int, int, const QString&)>& progress = {},
                                  const std::function<void()>& check = {});

/// Match local library items against a numbered Catalog with an optional LocalModel (model-specific SQLite cache,
/// anonymous title re-verification, safe-title guard, cancellation, and zero plan mutation on model failure).
ResearchResult investigateWithModel(const std::vector<Item>& items,
                                    const Catalog& catalog,
                                    const std::optional<LocalModel>& model,
                                    Store* store = nullptr,
                                    const std::function<void(int, int, const QString&)>& progress = {},
                                    const std::function<void()>& check = {},
                                    const LocalSessionOptions& sessionOpts = {});

}  // namespace mma::core
