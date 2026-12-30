#pragma once

#include "core/parser.hpp"

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <optional>

namespace mma::core {

inline constexpr qsizetype kXmlLimitBytes = 1024 * 1024;  // 1 MiB

enum class XmlMetadataKind {
    Unknown,
    Gallery,
    SeriesChapter,
};

struct ComicInfo {
    bool valid = false;
    QString series;
    QString title;
    QString writer;
    QString translator;
    QString number;
    QString volume;
    QString count;
    QString pageCount;
    QString languageIso;
    QStringList urls;
    QString tags;
    QString genre;
    QString characters;
    QString summary;
    QString scanInformation;
    QString alternateSeries;
    QString notes;

    /// Convert to Python-compatible JSON dict (keys match ComicInfo.xml tags + "urls").
    QJsonObject toJson() const;
    static ComicInfo fromJson(const QJsonObject& obj);

    bool operator==(const ComicInfo& other) const = default;
};

struct XmlReadResult {
    ComicInfo info;
    QStringList warnings;
};

/// Read and validate ComicInfo.xml from raw bytes (rejects empty, >1 MiB, DTD/entities, bad root/XML).
XmlReadResult readXmlBytes(const QByteArray& data, const QString& sourceRef = {});

/// Read ComicInfo.xml from a file path (empty path returns empty info with no warnings).
XmlReadResult readXmlFile(const QString& filePath);

/// Serialize ComicInfo metadata into UTF-8 ComicInfo.xml bytes (no DTD, clean escaping, round-trips via readXmlBytes).
QByteArray buildComicInfoXml(const ComicInfo& info);

/// Check whether an XML <Series> value is a generic placeholder (e.g. "original", "doujinshi").
bool isGenericXmlSeries(const QString& value);

/// Classify ComicInfo.xml as Gallery (Series = fandom/parody), SeriesChapter (e.g. MangaDex), or Unknown.
XmlMetadataKind classifyXmlMetadata(const ComicInfo& info);

/// Extract a scanlation/translator group name from ScanInformation if present (ignoring tool banners).
QString extractTranslatorFromScanInfo(const QString& scanInfo, XmlMetadataKind kind);

/// Optional manual user edit (from decisions["edit"]) that always takes highest priority over XML & filename.
struct ManualMetadataOverride {
    std::optional<QString> title;
    std::optional<QString> author;
    std::optional<QString> number;
    std::optional<QString> volume;
    std::optional<QString> lang;
    std::optional<QString> translator;
    std::optional<QString> marker;
};

/// Result of merging filename parsing, ComicInfo.xml, page count, and optional manual edits.
struct ResolvedMetadata {
    XmlMetadataKind xmlKind = XmlMetadataKind::Unknown;
    QString title;
    QString seriesName;       ///< Real series name (populated for SeriesChapter / MangaDex)
    QString chapterTitle;     ///< Chapter subtitle (<Title> for SeriesChapter)
    QString fandom;           ///< Fandom/parody from gallery <Series> (never overwrites work title)
    QString alternateSeries;  ///< From <AlternateSeries>
    QString scanInformation;  ///< From <ScanInformation>
    QString notes;            ///< From <Notes>
    QString author;
    QString number;
    QString volume;
    QString lang;
    QString marker;
    QString translator;
    QStringList codes;        ///< Combined RJ codes from filename + XML values/URLs
    QStringList warnings;
    QStringList conflicts;
};

/// Resolve final item metadata honoring B03 separation (gallery vs series) and manual-edit priority.
ResolvedMetadata resolveMetadata(const Parsed& parsed,
                                 const ComicInfo& xml,
                                 qsizetype actualPageCount,
                                 const QString& fallbackTitle,
                                 const QString& fallbackAuthor,
                                 const QString& fallbackVolume,
                                 const QString& fallbackTranslator,
                                 const QString& rawName,
                                 const ManualMetadataOverride* manual = nullptr);

}  // namespace mma::core
