#pragma once

#include "core/models.hpp"
#include "core/search.hpp"
#include "core/storage.hpp"

#include <QMap>
#include <QSet>
#include <QString>
#include <QStringList>

#include <vector>

namespace mma::core {

struct SearchIndexStats {
    bool fts5Available = false;
    bool built = false;
    int indexedCount = 0;
    double rebuildMs = 0.0;
    QString synonymDictVersion;
};

struct SearchQueryResult {
    std::vector<Item> items;
    bool usedFts5 = false;
    bool usedFallback = false;
    int ftsCandidateCount = 0;
    double elapsedMs = 0.0;
};

/// SQLite FTS5 full-text search index built on top of `Store` without bumping `user_version = 1`
/// (keeps Python 1.8.0 database compatibility intact).
/// Uses FTS5 `trigram` tokenization on Unicode-normalized text for 100% substring/RU/JP recall,
/// and seamlessly falls back to standard `filterAndSort` whenever FTS5 is unavailable.
class SearchIndex {
public:
    explicit SearchIndex(Store& store, bool forceFallback = false);

    /// Runtime probe checking whether the active Qt SQLite driver supports FTS5 + trigram tokenizer.
    static bool probeFts5Support(Store& store);

    bool isFts5Available() const noexcept { return fts5Available_ && !forceFallback_; }
    bool isForceFallback() const noexcept { return forceFallback_; }
    void setForceFallback(bool fallback) noexcept { forceFallback_ = fallback; }

    /// Rebuild `work_search_fts` atomically from source items + WorkMeta + ComicInfo + C11 synonyms + C08 aliases.
    /// Safe no-op (returns `built = false`) when FTS5 is unavailable or forced into fallback mode.
    SearchIndexStats rebuild(const std::vector<Item>& items,
                             const QMap<QString, WorkMeta>* metaMap = nullptr,
                             const QMap<QString, QString>* authorDisplayMap = nullptr,
                             const QMap<QString, QStringList>* authorAltNamesMap = nullptr);

    /// Drop the auxiliary FTS5 table cleanly (e.g. reset / cleanup without touching core tables).
    void clear();

    /// Execute search using SQLite FTS5 candidate narrowing + exact `filterAndSort` verification & sorting,
    /// or clean fallback to `filterAndSort` when FTS5 is unavailable / unbuilt / query has no FTS terms.
    /// Guarantees 100% identical result list and sort order to `filterAndSort`.
    SearchQueryResult search(const std::vector<Item>& items,
                             const SearchFilter& filter,
                             const QMap<QString, WorkMeta>* metaMap = nullptr,
                             const QSet<QString>* readyUids = nullptr,
                             const QMap<QString, QString>* authorDisplayMap = nullptr,
                             const QMap<QString, QStringList>* authorAltNamesMap = nullptr) const;

    SearchIndexStats stats() const noexcept { return stats_; }

private:
    bool ensureFtsTable();

    Store& store_;
    bool fts5Available_ = false;
    bool forceFallback_ = false;
    SearchIndexStats stats_;
};

}  // namespace mma::core
