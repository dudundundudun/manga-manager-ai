#pragma once

#include <QHash>
#include <QString>
#include <QStringList>

#include <vector>

namespace mma::core {

inline constexpr const char* kTagSynonymsVersion = "1.0.0";

struct TagSynonymConcept {
    QString canonicalEnglish;  ///< Primary canonical English tag (e.g. "full color")
    QStringList englishForms;  ///< Canonical + English alias tags (e.g. {"full color", "color", "colorized"})
    QStringList russianForms;  ///< Russian synonyms / phrases (e.g. {"цветная", "полноцветная", "полный цвет"})
};

/// Normalize Russian/mixed query text (NFKC, casefold, ё->е, punctuation -> space).
QString normalizeSynonymKey(const QString& text);

/// Light inflection stemmer for Russian words (handles common adjective/noun case endings).
QString stemRussianPhrase(const QString& normalizedPhrase);

/// Versioned local offline dictionary mapping Russian manga/doujin/visual terms <-> English tags.
/// Covers >= 500 distinct concepts without external files or Python.
class TagSynonymDictionary {
public:
    TagSynonymDictionary() = default;

    static const TagSynonymDictionary& builtin();

    QString version() const { return QString::fromUtf8(kTagSynonymsVersion); }
    qsizetype conceptCount() const noexcept { return static_cast<qsizetype>(concepts_.size()); }
    const std::vector<TagSynonymConcept>& concepts() const noexcept { return concepts_; }

    /// Map a Russian query word or phrase (including inflected forms) to matching English tags.
    /// Returns empty list if the query does not match any Russian synonym concept.
    QStringList englishTagsForRussian(const QString& query) const;

    /// Reverse lookup: return Russian synonyms associated with an English tag (used for FTS5 indexing in C12).
    QStringList russianSynonymsForEnglish(const QString& englishTag) const;

private:
    void addConcept(const char* englishCsv, const char* russianCsv);
    void buildIndexes();

    std::vector<TagSynonymConcept> concepts_;
    QHash<QString, std::vector<int>> exactRuIndex_;
    QHash<QString, std::vector<int>> stemRuIndex_;
    QHash<QString, std::vector<int>> exactEnIndex_;
};

/// Convenience helper: expand a search tag/term via the built-in Russian synonym dictionary.
/// Always preserves original term semantics when no synonym exists.
QStringList expandRussianTagSynonyms(const QString& term);

}  // namespace mma::core
