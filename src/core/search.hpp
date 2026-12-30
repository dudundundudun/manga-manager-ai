#pragma once

#include "core/models.hpp"
#include "core/storage.hpp"

#include <QMap>
#include <QPair>
#include <QSet>
#include <QString>
#include <QStringList>

#include <optional>
#include <vector>

namespace mma::core {

/// Return all deduplicated tags for a work: saved work_meta tags + ComicInfo.xml tags + filename auto-tags.
QStringList itemTags(const Item& item, const WorkMeta* meta = nullptr);

struct SmartQuery {
    QStringList terms;
    QStringList excludeTerms;
    QStringList includeTags;
    QStringList excludeTags;
    QString author;
    QString lang;
    QString fmt;  ///< "" | "folder" | "archive"
    std::optional<int> minPages;
    std::optional<int> maxPages;
    std::optional<int> minYear;
    std::optional<int> maxYear;

    bool operator==(const SmartQuery& other) const = default;
};

struct SearchFilter {
    QString query;
    QString authorKey = QStringLiteral("__all__");  ///< "__all__" | "__none__" | canonicalAuthorKey
    QStringList authorKeys;                         ///< multi-selected real author keys
    QString status = QStringLiteral("all");         ///< all | unsorted | ready | tagged | untagged
    QString lang = QStringLiteral("all");           ///< all | __none__ | RU | EN | JA | ...
    QString fmt = QStringLiteral("all");            ///< all | folder | archive
    std::optional<int> minPages;
    std::optional<int> maxPages;
    QStringList includeTags;
    QStringList excludeTags;
    QString sortBy = QStringLiteral("author");      ///< author | chronology | pages_desc | pages_asc | size_desc | date_desc | title
};

struct SearchFacets {
    std::vector<QPair<QString, int>> tags;  ///< (displayName, count) sorted by descending frequency
    QStringList languages;
    int maxPages = 0;
};

/// Parse free-form Russian/English search text + smart inline filters (#tag, -word, стр:20-80, год>=2024, etc.).
SmartQuery parseSmartQuery(const QString& text);

/// Apply visual filters + smart inline query and sort results cleanly (matches core/search.py filter_and_sort).
/// Optional `authorAltNamesMap` (from `buildAuthorAlternateNamesMap`) enables searching authors by both JP and Latin spellings.
/// Optional `chronologyRanks` (from `ChronologyState::ranks`) orders verified items chronologically when `sortBy == "chronology"`.
std::vector<Item> filterAndSort(const std::vector<Item>& items,
                                const SearchFilter& filter,
                                const QMap<QString, WorkMeta>* metaMap = nullptr,
                                const QSet<QString>* readyUids = nullptr,
                                const QMap<QString, QString>* authorDisplayMap = nullptr,
                                const QMap<QString, QStringList>* authorAltNamesMap = nullptr,
                                const QMap<QString, int>* chronologyRanks = nullptr);

/// Summarize popular tags, languages, and max page count across the library.
SearchFacets collectFacets(const std::vector<Item>& items,
                           const QMap<QString, WorkMeta>* metaMap = nullptr,
                           int maxTags = 18);

}  // namespace mma::core
