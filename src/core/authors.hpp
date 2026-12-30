#pragma once

#include "core/json_codec.hpp"
#include "core/models.hpp"
#include "core/storage.hpp"

#include <QMap>
#include <QPair>
#include <QString>
#include <QStringList>

#include <vector>

namespace mma::core {

using DecisionsMap = QMap<QPair<QString, QString>, JsonValue>;

struct MergeAuthorsResult {
    int affectedItems = 0;
    int aliasesWritten = 0;
};

struct AuthorAliasEntry {
    QString subject;
    QString label;
    QString target;

    bool operator==(const AuthorAliasEntry& other) const = default;
};

struct DuplicateAuthorPair {
    QString keyA;
    QString nameA;
    int countA = 0;
    QString keyB;
    QString nameB;
    int countB = 0;
    QString suggestedName;
    QString reason;
    QString confidence;  ///< "high" | "medium"

    bool operator==(const DuplicateAuthorPair& other) const = default;
};

struct TitleAuthorSuggestion {
    Item item;
    QString authorKey;
    QString authorName;
    QString confidence;  ///< "exact" | "probable"
    QString matchedTitle;
    int matchedCount = 0;
    QString reason;
};

/// Apply saved `edit` field dictionary onto an Item copy (helper shared by authors & planner).
void applyEditFields(Item& item, const JsonObject& fields);

/// Pick the cleanest human-readable display name among variants sharing one canonical key.
QString preferredAuthorDisplay(const QStringList& variants);

/// Map canonicalAuthorKey -> preferred display name for a list of items.
QMap<QString, QString> buildAuthorDisplayMap(const std::vector<Item>& items);

/// Follow saved ('alias', ...) decisions safely across raw keys, canonical keys, and chains.
QString resolveAuthorAlias(const QString& author, const DecisionsMap& decisions);

/// Apply user manual edits & chained author aliases to scanned items for display.
std::vector<Item> applyEffectiveItems(const std::vector<Item>& items, const DecisionsMap& decisions);

/// Match a newly found online/AI author to an existing library author format if equivalent.
QString matchExistingAuthor(const QString& candidate, const QMap<QString, QString>& existingDisplayMap);

/// Persistently merge/rename one or more author groups (by canonical key) into targetName.
MergeAuthorsResult mergeAuthorsInStore(Store& store,
                                       const std::vector<Item>& rawItems,
                                       const DecisionsMap& decisions,
                                       const QStringList& sourceKeys,
                                       const QString& targetName);

/// Return saved alias entries that currently point to this author group (for viewing/unmerging).
std::vector<AuthorAliasEntry> aliasesForAuthor(const QString& authorKey,
                                               const QString& displayName,
                                               const Store& store);

/// Remove selected ('alias', subject) entries so merged authors split back cleanly.
int unmergeAuthorAliases(Store& store, const QStringList& subjects);

/// Detect likely duplicate author entries (typos, spacing, collab suffixes, same circle).
std::vector<DuplicateAuthorPair> findDuplicateAuthorCandidates(
    const std::vector<Item>& items,
    const QMap<QString, QString>* displayMap = nullptr);

/// Strip magazine tags, chapter/volume numbers, and side-story markers to get core series title.
QString baseSeriesTitle(const QString& title);

/// Match unassigned items against titles of already-assigned works in the same library.
/// Never inspects author names during keyword matching (titles only).
std::vector<TitleAuthorSuggestion> suggestAuthorsFromLibrary(
    const std::vector<Item>& items,
    const QMap<QString, QString>* displayMap = nullptr);

}  // namespace mma::core
