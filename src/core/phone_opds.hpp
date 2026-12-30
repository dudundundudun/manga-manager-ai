#pragma once

#include <QByteArray>
#include <QString>

#include <utility>
#include <vector>

namespace mma::core {

inline constexpr qint64 kMaxOpdsCbzBytes = 128LL * 1024 * 1024;

struct PhoneChapterInfo {
    int index = 0;
    QString label;
    int startPage = 1;  ///< 1-based page index inside the published collection
    int pageCount = 0;
};

struct PhoneBookSummary {
    int id = 0;  ///< 1-based opaque session identifier
    QString seriesId;
    QString revision;
    QString title;
    QString author;
    int pageCount = 0;
    qint64 estimatedBytes = 0;
    int lastReadPage = 0;  ///< 1-based last read page on PC (0 = unread; read-only hint for OPDS-PSE)
    QString lastReadIso;   ///< UTC ISO-8601 timestamp for pse:lastReadDate when lastReadPage > 0
    std::vector<PhoneChapterInfo> chapters;
};

/// OPDS 1.2 Atom root navigation feed (`/opds`) referencing only the selected session works.
QByteArray renderOpdsRootFeed(const std::vector<PhoneBookSummary>& books,
                              const QString& updatedIso);

/// OPDS 1.2 Atom acquisition feed (`/opds/books`) with covers, OPDS-PSE 1.1 streaming links,
/// and CBZ acquisition links strictly for the selected works in this session.
QByteArray renderOpdsBooksFeed(const std::vector<PhoneBookSummary>& books,
                               const QString& updatedIso,
                               qint64 maxCbzBytes = kMaxOpdsCbzBytes);

/// Build a valid Store-mode CBZ archive in memory from verified `(neutralName, bytes)` pairs.
/// Returns empty QByteArray if inputs are empty, invalid, or exceed `maxBytes`.
QByteArray buildCleanMemoryCbz(const std::vector<std::pair<QString, QByteArray>>& entries,
                               qint64 maxBytes = kMaxOpdsCbzBytes);

}  // namespace mma::core
