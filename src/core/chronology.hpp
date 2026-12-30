#pragma once

#include "core/models.hpp"

#include <QString>
#include <QStringList>

#include <vector>

namespace mma::core {

struct ChronologyRelease {
    QString date;
    QStringList titles;
};

struct ReadingList {
    QString name;
    QString author;
    QStringList aliases;
    QString source;
    std::vector<ChronologyRelease> releases;
};

/// Canonical alphanumeric string with ū->uu / ō->ou (matches chronology.canonical & parser.canonical_title).
QString canonicalChronologyKey(const QString& text);

/// Built-in offline release-order lists (mirrors core/chronology.py LISTS).
const std::vector<ReadingList>& builtinReadingLists();

/// Suggest an offline release-order slot for an unnumbered work matching both author and title.
/// Never infers a slot from an author alone or overrides an existing marker/number/volume.
Item suggestChronology(const Item& item);

}  // namespace mma::core
