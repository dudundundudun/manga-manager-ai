#pragma once

#include "core/authors.hpp"
#include "core/models.hpp"
#include "core/storage.hpp"

#include <QHash>
#include <QMap>
#include <QString>
#include <QStringList>

#include <vector>

namespace mma::core {

/// Returns true if text contains Hiragana, Katakana, or CJK Unified Ideographs.
bool containsJapaneseScript(const QString& text);

/// Returns true if text contains basic Latin letters [A-Za-z].
bool containsLatinScript(const QString& text);

/// Convert Hiragana / Katakana (including fullwidth/halfwidth) to Hepburn Romaji.
QString kanaToRomaji(const QString& text);

/// Normalize Romaji text for phonetic comparison (handles Hepburn/Kunrei/long vowels/punctuation).
QString normalizeRomajiPhonetic(const QString& romaji);

/// Creator metadata extracted from a Japanese title prefix such as
/// `(C104) [真・聖堂☆本舗 (聖☆司)] 作品タイトル` or `[春風さくら] 作品`.
struct JpTitleCreatorInfo {
    QString rawCreator;
    QString circle;
    QString artist;
    QStringList artists;
    QString cleanTitle;
    bool multipleArtists = false;

    bool hasCreator() const noexcept { return !artist.isEmpty() || !circle.isEmpty(); }
    bool operator==(const JpTitleCreatorInfo& other) const = default;
};

/// Parse leading `[Circle (Artist)]` / `【Circle（Artist）】` / `[Artist]` prefix from `title_jp`.
JpTitleCreatorInfo extractJpCreatorFromTitle(const QString& titleJp);

/// Optional local offline dictionary of Japanese kanji readings -> Romaji variants (pure C++, zero Python).
class KanjiReadingDict {
public:
    KanjiReadingDict() = default;

    /// Built-in compact offline dictionary of common manga/doujin author & circle kanji readings.
    static const KanjiReadingDict& builtin();

    /// Add one kanji word/character with one or more Romaji readings.
    void addReading(const QString& jp, const QStringList& romajiVariants);

    /// Load extra readings from UTF-8 text (`kanji\tromaji1,romaji2` per line; `#` comments ignored).
    int loadFromText(const QString& text);

    /// Load extra readings from a local TSV/text file (returns number of entries loaded, or -1 on error).
    int loadFromFile(const QString& filePath, QString* errorOut = nullptr);

    /// Generate candidate Romaji transliterations for a Japanese author/circle string.
    /// Combines longest-match kanji readings with Hepburn kana->romaji conversion.
    QStringList romajiCandidates(const QString& jpText, int maxCandidates = 24) const;

    qsizetype entryCount() const noexcept { return entries_.size(); }

private:
    QHash<QString, QStringList> entries_;
    qsizetype maxKeyLen_ = 1;
};

struct JpAuthorEvidence {
    QString uid;
    QString path;
    QString title;
    QString titleJp;
    QString extractedCircle;
    QString extractedArtist;
    QString reason;

    bool operator==(const JpAuthorEvidence& other) const = default;
};

struct JpLatinAuthorPair {
    QString jpKey;            ///< canonicalAuthorKey of the JP author group (or JP artist key)
    QString jpName;           ///< Japanese display name (e.g. "真・聖堂☆本舗 (聖☆司)" or "聖☆司")
    QString jpCircle;
    QString jpArtist;
    QString latinKey;         ///< canonicalAuthorKey of the Latin author group
    QString latinName;        ///< Latin display name (e.g. "Shin Seidou Honpo (Hijiri Tsukasa)")
    QString latinCircle;
    QString latinArtist;
    QString suggestedTarget;  ///< Recommended canonical display target
    QString matchKind;        ///< "shared_work" | "kanji_reading" | "kana_romaji"
    QString confidence;       ///< "high" | "medium"
    QString reason;           ///< Human-readable explanation in Russian
    int jpItemCount = 0;
    int latinItemCount = 0;
    std::vector<JpAuthorEvidence> evidence;

    bool operator==(const JpLatinAuthorPair& other) const = default;
};

struct JpAuthorPairOptions {
    const KanjiReadingDict* readingDict = nullptr;  ///< Optional; defaults to KanjiReadingDict::builtin() when allowReadingDict is true
    bool allowReadingDict = true;                   ///< Enable optional local offline kanji/kana reading matching
    bool includeTitleJpOnlyPairs = true;            ///< Also suggest pairs discovered solely from `title_jp` on Latin works
};

/// Suggest JP <-> Latin author pairs using `title_jp` evidence and optional offline kana/kanji readings.
/// Guardrail: never merges distinct artists sharing the same circle.
std::vector<JpLatinAuthorPair> suggestJpLatinAuthorPairs(
    const std::vector<Item>& effectiveItems,
    const QMap<QString, WorkMeta>& metaMap,
    const QMap<QString, QString>* displayMap = nullptr,
    const JpAuthorPairOptions& options = {});

struct JpAuthorPairConfirmation {
    QString targetName;
    QStringList writtenAliasSubjects;
    QMap<QString, JsonValue> previousAliasValues;
    int affectedItems = 0;
};

/// Confirm a suggested JP <-> Latin author pair, saving reversible alias decisions into Store.
JpAuthorPairConfirmation confirmJpLatinAuthorPair(
    Store& store,
    const std::vector<Item>& rawItems,
    const DecisionsMap& decisions,
    const JpLatinAuthorPair& pair,
    const QString& preferredTarget = {});

/// Undo a previously confirmed JP <-> Latin author pair cleanly (even after DB restart).
int undoJpLatinAuthorPair(Store& store, const JpAuthorPairConfirmation& confirmation);

/// Build map `canonicalAuthorKey(effectiveAuthor) -> all alternate spellings (aliases + extracted title_jp creators)`
/// so search matches works by BOTH Japanese and Latin author names.
QMap<QString, QStringList> buildAuthorAlternateNamesMap(
    const DecisionsMap& decisions,
    const std::vector<Item>* effectiveItems = nullptr,
    const QMap<QString, WorkMeta>* metaMap = nullptr);

}  // namespace mma::core
