#pragma once

#include <QString>
#include <QStringList>
#include <QStringView>

#include <compare>
#include <optional>
#include <vector>

namespace mma::core {

/// Compare two QStrings by Unicode code point order (matching Python str comparison).
int compareCodePoints(QStringView a, QStringView b) noexcept;

/// Python str.strip(chars) / lstrip / rstrip equivalents.
QString stripChars(QStringView value, QStringView chars);
QString lstripChars(QStringView value, QStringView chars);
QString rstripChars(QStringView value, QStringView chars);

/// Unicode NFKC normalization + strip whitespace (matches parser.norm).
QString norm(const QString& value);

/// Full Unicode casefold (matches Python str.casefold, including ß -> ss).
QString casefold(const QString& value);

/// Canonical search/matching key: collapsed whitespace, casefold, stripped of " ._-".
QString key(const QString& value);

/// Extract file stem matching Python pathlib.PurePath.stem semantics.
QString pathStem(QStringView filename);

/// Natural sort key (matches parser.natural).
struct NaturalKey {
    /// Alternating text (even indices) and canonical decimal integer strings (odd indices).
    std::vector<QString> parts;
    QString raw;

    bool operator==(const NaturalKey& other) const noexcept;
    std::strong_ordering operator<=>(const NaturalKey& other) const noexcept;
};

NaturalKey natural(const QString& name);

/// Page sort key: (dirs natural keys, bucket [0=front cover, 1=page, 2=back/credits], filename natural key).
struct PageSortKey {
    std::vector<NaturalKey> dirs;
    int bucket = 1;
    NaturalKey fileKey;

    bool operator==(const PageSortKey& other) const noexcept;
    std::strong_ordering operator<=>(const PageSortKey& other) const noexcept;
};

PageSortKey pageSortKey(const QString& name);

/// Convenience comparator and sorter for page paths/filenames.
bool pageSortLess(const QString& a, const QString& b);
QStringList sortPageNames(QStringList names);

/// Normalized title key ignoring punctuation and macrons (ū/ō).
QString canonicalTitle(const QString& value);

/// Clean redundant duplicate comma entries like 'armjaw, armjaw' -> 'armjaw'.
QString cleanAuthorName(const QString& author);

/// Return the individual artist from 'Circle (Artist)', 'artist, circle', or 'artist | alias'.
QString extractArtist(const QString& author);

/// Canonical grouping key for an author (unifies '[Circle (Artist)]', '[Artist]', 'artist, circle').
QString canonicalAuthorKey(const QString& author);

/// Python difflib.SequenceMatcher(None, a, b).ratio() equivalent.
double sequenceMatcherRatio(QStringView a, QStringView b);

/// Return true if two titles by the same author are almost certainly the same series.
bool similarTitles(const QString& a, const QString& b);

/// Single numeric chapter/part component (matches parser.component).
struct NumberComponent {
    qint64 first = 0;
    qint64 dotInt = 0;
    QString dotRaw;
    QString letter;

    bool operator==(const NumberComponent& other) const noexcept;
    std::strong_ordering operator<=>(const NumberComponent& other) const noexcept;
};

using NumberKey = std::vector<NumberComponent>;

NumberComponent component(const QString& num);
NumberKey numberKey(const QString& value);

/// Validate and normalize single chapter number or ascending integer range ("1-63", "1.5a").
QString cleanNumber(const QString& text);

/// Marker metadata matching parser.MARKS.
struct MarkerInfo {
    int order = 0;
    QString label;
};

/// Lookup helpers for parser constants (LANG, TECH, MARKS, RJ).
QString lookupLang(const QString& rawTag);
bool isTechTag(const QString& rawTag);
std::optional<MarkerInfo> lookupMarker(const QString& markerKey);
QStringList findRjCodes(const QString& text);

/// Parsed components of a manga folder/archive name (matches parser.Parsed + Harvester gid).
struct Parsed {
    QString raw;
    QString title;
    QStringList variants;
    QString author;
    QString circle;
    QString artist;
    QStringList tags;
    QString lang;
    QString number;
    QString marker;
    QString volume;
    QStringList codes;
    QString translator;
    QString gid;

    bool operator==(const Parsed& other) const = default;
};

/// Parse work folder/archive name (Python 1.8.0 parity + B02 fixes for {Translator},
/// [Chapter 10-30] on both edges, middle Zenpen/Kouhen, and old Harvester numeric [gid]).
Parsed parse(const QString& raw, bool nested = false);

}  // namespace mma::core
