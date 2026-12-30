#pragma once

#include "core/catalog.hpp"
#include "core/online.hpp"

#include <QString>

namespace mma::core {

inline constexpr const char* kWikiHost = "en.wikipedia.org";
inline constexpr qint64 kWikiMaxBodyBytes = 5LL * 1024LL * 1024LL;

struct WikiLookup {
    QString name;
    QString authors;
    bool romanized = false;

    /// Build sanitized Wikipedia path `/wiki/List_of_<Title>_chapters`.
    /// Throws mma::diag::AppError(..., "ValueError") on empty, >120 chars, URLs, paths, or control chars.
    QString route() const;

    /// Build full public HTTPS URL (`authors` is NEVER included in the URL).
    QString url() const;
};

/// Parse English Wikipedia HTML wikitable chapter lists (exact port of Python `wiki.ChapterTable`).
/// Throws mma::diag::AppError(..., "ValueError") on gaps, duplicates, conflicts, n>500, or <2 chapters.
Catalog parseWikiChapterHtml(const QString& html, const WikiLookup& query);

/// Fetch and parse a numbered English Wikipedia chapter list (`en.wikipedia.org`).
/// Never transmits `query.authors` over the network.
Catalog fetchWikiCatalog(const WikiLookup& query,
                         const OnlineCancelCheck& check = {},
                         const HttpTransport& transport = {});

}  // namespace mma::core
