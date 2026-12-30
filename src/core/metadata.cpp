#include "core/metadata.hpp"

#include "core/diagnostics.hpp"

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
#include <QUrl>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>

namespace mma::core {

namespace {

const QSet<QString>& supportedFields() {
    static const QSet<QString> fields = {
        QStringLiteral("Series"),
        QStringLiteral("Title"),
        QStringLiteral("Writer"),
        QStringLiteral("Translator"),
        QStringLiteral("Number"),
        QStringLiteral("Volume"),
        QStringLiteral("Count"),
        QStringLiteral("PageCount"),
        QStringLiteral("LanguageISO"),
        QStringLiteral("Web"),
        QStringLiteral("Tags"),
        QStringLiteral("Genre"),
        QStringLiteral("Characters"),
        QStringLiteral("Summary"),
        QStringLiteral("ScanInformation"),
        QStringLiteral("AlternateSeries"),
        QStringLiteral("Notes"),
    };
    return fields;
}

const QSet<QString>& genericXmlSeriesSet() {
    static const QSet<QString> set = {
        QStringLiteral("original"),
        QStringLiteral("doujinshi"),
        QStringLiteral("manga"),
        QStringLiteral("non-h"),
        QStringLiteral("misc"),
        QStringLiteral("other"),
        QStringLiteral("none"),
        QStringLiteral("n/a"),
        QStringLiteral("unknown"),
    };
    return set;
}

const QStringList& galleryHosts() {
    static const QStringList hosts = {
        QStringLiteral("e-hentai.org"),
        QStringLiteral("exhentai.org"),
        QStringLiteral("hitomi.la"),
        QStringLiteral("nhentai.net"),
        QStringLiteral("chaika.moe"),
        QStringLiteral("hentainexus.com"),
        QStringLiteral("fakku.net"),
        QStringLiteral("dlsite.com"),
        QStringLiteral("imhentai.xxx"),
        QStringLiteral("pururin.to"),
        QStringLiteral("tsumino.com"),
        QStringLiteral("ehgt.org"),
    };
    return hosts;
}

const QStringList& seriesHosts() {
    static const QStringList hosts = {
        QStringLiteral("mangadex.org"),
        QStringLiteral("mangaupdates.com"),
        QStringLiteral("anilist.co"),
        QStringLiteral("myanimelist.net"),
        QStringLiteral("bookwalker.jp"),
        QStringLiteral("comic-walker.com"),
        QStringLiteral("mangaplus.shueisha.co.jp"),
        QStringLiteral("dynasty-scans.com"),
        QStringLiteral("bato.to"),
        QStringLiteral("comick.io"),
    };
    return hosts;
}

bool hostMatchesList(const QString& urlStr, const QStringList& hosts) {
    const QUrl url(urlStr);
    const QString host = url.host().toLower();
    if (host.isEmpty()) {
        return false;
    }
    for (const QString& h : hosts) {
        if (host == h || host.endsWith(QLatin1Char('.') + h)) {
            return true;
        }
    }
    return false;
}

void assignField(ComicInfo& info, const QString& name, const QString& value) {
    if (name == QLatin1String("Web")) {
        static const QRegularExpression reUrl(QStringLiteral(R"(https?://[^\s,;]+)"),
                                              QRegularExpression::CaseInsensitiveOption);
        QRegularExpressionMatchIterator it = reUrl.globalMatch(value);
        while (it.hasNext()) {
            info.urls.append(it.next().captured(0));
        }
        return;
    }

    const QString clipped = value.left(1024);
    if (name == QLatin1String("Series")) {
        info.series = clipped;
    } else if (name == QLatin1String("Title")) {
        info.title = clipped;
    } else if (name == QLatin1String("Writer")) {
        info.writer = clipped;
    } else if (name == QLatin1String("Translator")) {
        info.translator = clipped;
    } else if (name == QLatin1String("Number")) {
        info.number = clipped;
    } else if (name == QLatin1String("Volume")) {
        info.volume = clipped;
    } else if (name == QLatin1String("Count")) {
        info.count = clipped;
    } else if (name == QLatin1String("PageCount")) {
        info.pageCount = clipped;
    } else if (name == QLatin1String("LanguageISO")) {
        info.languageIso = clipped;
    } else if (name == QLatin1String("Tags")) {
        info.tags = clipped;
    } else if (name == QLatin1String("Genre")) {
        info.genre = clipped;
    } else if (name == QLatin1String("Characters")) {
        info.characters = clipped;
    } else if (name == QLatin1String("Summary")) {
        info.summary = clipped;
    } else if (name == QLatin1String("ScanInformation")) {
        info.scanInformation = clipped;
    } else if (name == QLatin1String("AlternateSeries")) {
        info.alternateSeries = clipped;
    } else if (name == QLatin1String("Notes")) {
        info.notes = clipped;
    }
}

void collectRjCodes(QStringList& dst, const QString& text) {
    if (text.isEmpty()) {
        return;
    }
    for (const QString& code : findRjCodes(text)) {
        if (!dst.contains(code)) {
            dst.append(code);
        }
    }
}

}  // namespace

QJsonObject ComicInfo::toJson() const {
    if (!valid) {
        return {};
    }
    QJsonObject obj;
    QJsonArray urlArr;
    for (const QString& u : urls) {
        urlArr.append(u);
    }
    obj.insert(QStringLiteral("urls"), urlArr);

    auto put = [&](const QString& k, const QString& v) {
        if (!v.isEmpty()) {
            obj.insert(k, v);
        }
    };
    put(QStringLiteral("Series"), series);
    put(QStringLiteral("Title"), title);
    put(QStringLiteral("Writer"), writer);
    put(QStringLiteral("Translator"), translator);
    put(QStringLiteral("Number"), number);
    put(QStringLiteral("Volume"), volume);
    put(QStringLiteral("Count"), count);
    put(QStringLiteral("PageCount"), pageCount);
    put(QStringLiteral("LanguageISO"), languageIso);
    put(QStringLiteral("Tags"), tags);
    put(QStringLiteral("Genre"), genre);
    put(QStringLiteral("Characters"), characters);
    put(QStringLiteral("Summary"), summary);
    put(QStringLiteral("ScanInformation"), scanInformation);
    put(QStringLiteral("AlternateSeries"), alternateSeries);
    put(QStringLiteral("Notes"), notes);
    return obj;
}

ComicInfo ComicInfo::fromJson(const QJsonObject& obj) {
    ComicInfo info;
    if (obj.isEmpty()) {
        return info;
    }
    info.valid = true;
    for (const QJsonValue& v : obj.value(QStringLiteral("urls")).toArray()) {
        if (v.isString()) {
            info.urls.append(v.toString());
        }
    }
    auto take = [&](const QString& k) { return obj.value(k).toString(); };
    info.series = take(QStringLiteral("Series"));
    info.title = take(QStringLiteral("Title"));
    info.writer = take(QStringLiteral("Writer"));
    info.translator = take(QStringLiteral("Translator"));
    info.number = take(QStringLiteral("Number"));
    info.volume = take(QStringLiteral("Volume"));
    info.count = take(QStringLiteral("Count"));
    info.pageCount = take(QStringLiteral("PageCount"));
    info.languageIso = take(QStringLiteral("LanguageISO"));
    info.tags = take(QStringLiteral("Tags"));
    info.genre = take(QStringLiteral("Genre"));
    info.characters = take(QStringLiteral("Characters"));
    info.summary = take(QStringLiteral("Summary"));
    info.scanInformation = take(QStringLiteral("ScanInformation"));
    info.alternateSeries = take(QStringLiteral("AlternateSeries"));
    info.notes = take(QStringLiteral("Notes"));
    return info;
}

XmlReadResult readXmlBytes(const QByteArray& data, const QString& sourceRef) {
    const QString fallbackWarning =
        QStringLiteral("Не удалось прочитать ComicInfo.xml, использовано имя папки");

    if (data.isEmpty()) {
        return {{}, {fallbackWarning}};
    }
    if (data.size() > kXmlLimitBytes) {
        if (!sourceRef.isEmpty()) {
            mma::diag::warning(QStringLiteral("ComicInfo.xml больше лимита | folder=%1")
                                   .arg(mma::diag::reference(sourceRef)));
        }
        return {{}, {QStringLiteral("ComicInfo.xml больше 1 МБ")}};
    }

    QXmlStreamReader reader(data);
    reader.setEntityExpansionLimit(0);

    ComicInfo info;
    bool sawRoot = false;
    bool failed = false;
    QString failReason;

    while (!reader.atEnd()) {
        const QXmlStreamReader::TokenType tok = reader.readNext();
        if (tok == QXmlStreamReader::DTD) {
            failed = true;
            failReason = QStringLiteral("DTDForbidden");
            break;
        }
        if (tok == QXmlStreamReader::EntityReference) {
            failed = true;
            failReason = QStringLiteral("EntityReferenceForbidden");
            break;
        }
        if (tok == QXmlStreamReader::StartElement) {
            if (!sawRoot) {
                sawRoot = true;
                if (reader.name().compare(QStringView(u"comicinfo"), Qt::CaseInsensitive) != 0) {
                    failed = true;
                    failReason = QStringLiteral("UnexpectedRootTag");
                    break;
                }
            } else {
                const QString fieldName = reader.name().toString();
                if (supportedFields().contains(fieldName)) {
                    const QString text =
                        reader.readElementText(QXmlStreamReader::SkipChildElements).trimmed();
                    if (reader.hasError()) {
                        failed = true;
                        failReason = reader.errorString();
                        break;
                    }
                    if (!text.isEmpty()) {
                        assignField(info, fieldName, text);
                    }
                } else {
                    reader.skipCurrentElement();
                    if (reader.hasError()) {
                        failed = true;
                        failReason = reader.errorString();
                        break;
                    }
                }
            }
        }
    }

    if (failed || !sawRoot || reader.hasError()) {
        if (!sourceRef.isEmpty()) {
            const std::string reasonStr =
                (!failReason.isEmpty() ? failReason : reader.errorString()).toStdString();
            const mma::diag::AppError err(reasonStr.empty() ? "ParseError" : reasonStr, "ParseError");
            mma::diag::fault(QStringLiteral("Не удалось прочитать ComicInfo.xml | folder=%1")
                                 .arg(mma::diag::reference(sourceRef)),
                             err, true);
        }
        return {{}, {fallbackWarning}};
    }

    info.valid = true;
    return {info, {}};
}

XmlReadResult readXmlFile(const QString& filePath) {
    if (filePath.isEmpty()) {
        return {};
    }
    const QFileInfo fi(filePath);
    const QString sourceRef = fi.absolutePath();
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        const mma::diag::AppError err(file.errorString().toStdString(), "OSError");
        mma::diag::fault(QStringLiteral("Не удалось прочитать ComicInfo.xml | folder=%1")
                             .arg(mma::diag::reference(sourceRef)),
                         err, true);
        return {{}, {QStringLiteral("Не удалось прочитать ComicInfo.xml, использовано имя папки")}};
    }
    const QByteArray data = file.read(kXmlLimitBytes + 1);
    return readXmlBytes(data, sourceRef);
}

QByteArray buildComicInfoXml(const ComicInfo& info) {
    QByteArray out;
    QXmlStreamWriter writer(&out);
    writer.setAutoFormatting(true);
    writer.setAutoFormattingIndent(2);
    writer.writeStartDocument(QStringLiteral("1.0"));
    writer.writeStartElement(QStringLiteral("ComicInfo"));

    auto put = [&](const QString& tag, const QString& rawVal) {
        const QString v = rawVal.trimmed();
        if (!v.isEmpty()) {
            writer.writeTextElement(tag, v.left(1024));
        }
    };

    put(QStringLiteral("Series"), info.series);
    put(QStringLiteral("Title"), info.title);
    put(QStringLiteral("Writer"), info.writer);
    put(QStringLiteral("Translator"), info.translator);
    put(QStringLiteral("Number"), info.number);
    put(QStringLiteral("Volume"), info.volume);
    put(QStringLiteral("Count"), info.count);
    put(QStringLiteral("PageCount"), info.pageCount);
    put(QStringLiteral("LanguageISO"), info.languageIso);

    if (!info.urls.isEmpty()) {
        QStringList cleanUrls;
        for (const QString& u : info.urls) {
            const QString t = u.trimmed();
            if (!t.isEmpty() && !cleanUrls.contains(t)) {
                cleanUrls.append(t);
            }
        }
        if (!cleanUrls.isEmpty()) {
            writer.writeTextElement(QStringLiteral("Web"), cleanUrls.join(QLatin1Char(' ')));
        }
    }

    put(QStringLiteral("Tags"), info.tags);
    put(QStringLiteral("Genre"), info.genre);
    put(QStringLiteral("Characters"), info.characters);
    put(QStringLiteral("Summary"), info.summary);
    put(QStringLiteral("ScanInformation"), info.scanInformation);
    put(QStringLiteral("AlternateSeries"), info.alternateSeries);
    put(QStringLiteral("Notes"), info.notes);

    writer.writeEndElement();  // ComicInfo
    writer.writeEndDocument();
    return out;
}

bool isGenericXmlSeries(const QString& value) {
    return genericXmlSeriesSet().contains(key(value));
}

XmlMetadataKind classifyXmlMetadata(const ComicInfo& info) {
    if (!info.valid) {
        return XmlMetadataKind::Unknown;
    }

    bool hasSeriesSignal = false;
    bool hasGallerySignal = false;
    for (const QString& url : info.urls) {
        if (hostMatchesList(url, seriesHosts())) {
            hasSeriesSignal = true;
        }
        if (hostMatchesList(url, galleryHosts())) {
            hasGallerySignal = true;
        }
    }

    const QString metaBlob = casefold(info.notes + QLatin1Char(' ') + info.scanInformation);
    if (metaBlob.contains(QStringLiteral("mangadex")) ||
        metaBlob.contains(QStringLiteral("md:"))) {
        hasSeriesSignal = true;
    }
    if (metaBlob.contains(QStringLiteral("e-hentai")) ||
        metaBlob.contains(QStringLiteral("exhentai")) ||
        metaBlob.contains(QStringLiteral("hitomi")) ||
        metaBlob.contains(QStringLiteral("nhentai")) ||
        metaBlob.contains(QStringLiteral("exmanga harvester"))) {
        hasGallerySignal = true;
    }

    if (hasSeriesSignal) {
        return XmlMetadataKind::SeriesChapter;
    }
    if (hasGallerySignal) {
        return XmlMetadataKind::Gallery;
    }

    const bool hasSeries = !info.series.trimmed().isEmpty() && !isGenericXmlSeries(info.series);
    const bool hasTitle = !info.title.trimmed().isEmpty() && !isGenericXmlSeries(info.title);
    const bool hasChapterAxis = !info.number.trimmed().isEmpty() || !info.volume.trimmed().isEmpty();

    if (hasSeries && hasChapterAxis) {
        return XmlMetadataKind::SeriesChapter;
    }
    if (hasSeries && hasTitle) {
        return XmlMetadataKind::Gallery;
    }
    return XmlMetadataKind::Unknown;
}

QString extractTranslatorFromScanInfo(const QString& scanInfo, XmlMetadataKind kind) {
    const QString cleaned = norm(scanInfo);
    if (cleaned.isEmpty()) {
        return {};
    }

    static const QRegularExpression reLabeled(
        QStringLiteral(
            R"((?:scanlation\s*group|group|translator|team|группа\s*перевода|перевод(?:чик)?)\s*[:=]\s*([^|;\r\n]+))"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    const QRegularExpressionMatch m = reLabeled.match(cleaned);
    if (m.hasMatch()) {
        return m.captured(1).trimmed();
    }

    if (kind == XmlMetadataKind::SeriesChapter) {
        const QString lowered = casefold(cleaned);
        static const QStringList toolBanners = {
            QStringLiteral("harvester"),
            QStringLiteral("gallery-dl"),
            QStringLiteral("hakuneko"),
            QStringLiteral("tachiyomi"),
            QStringLiteral("mihon"),
            QStringLiteral("komga"),
            QStringLiteral("calibre"),
            QStringLiteral("http://"),
            QStringLiteral("https://"),
        };
        for (const QString& banner : toolBanners) {
            if (lowered.contains(banner)) {
                return {};
            }
        }
        return cleaned;
    }
    return {};
}

ResolvedMetadata resolveMetadata(const Parsed& parsed,
                                 const ComicInfo& xml,
                                 qsizetype actualPageCount,
                                 const QString& fallbackTitle,
                                 const QString& fallbackAuthor,
                                 const QString& fallbackVolume,
                                 const QString& fallbackTranslator,
                                 const QString& rawName,
                                 const ManualMetadataOverride* manual) {
    ResolvedMetadata out;
    out.xmlKind = classifyXmlMetadata(xml);
    out.codes = parsed.codes;
    out.alternateSeries = xml.alternateSeries;
    out.scanInformation = xml.scanInformation;
    out.notes = xml.notes;

    // Collect RJ codes from all XML values and URLs (matches scanner.py)
    if (xml.valid) {
        for (const QString& u : xml.urls) {
            collectRjCodes(out.codes, u);
        }
        for (const QString* field : {
                 &xml.series, &xml.title, &xml.writer, &xml.translator, &xml.number, &xml.volume,
                 &xml.count, &xml.pageCount, &xml.languageIso, &xml.tags, &xml.genre,
                 &xml.characters, &xml.summary, &xml.scanInformation, &xml.alternateSeries, &xml.notes,
             }) {
            collectRjCodes(out.codes, *field);
        }
    }

    // Number, volume, PageCount checks (exact Python 1.8.0 wording!)
    const QString xmlNumClean = cleanNumber(xml.number);
    if (!xml.number.isEmpty() && xmlNumClean.isEmpty()) {
        out.conflicts.append(QStringLiteral("Неоднозначный номер XML • %1").arg(xml.number));
    }
    if (!xmlNumClean.isEmpty() && !parsed.number.isEmpty() &&
        numberKey(xmlNumClean) != numberKey(parsed.number)) {
        out.conflicts.append(QStringLiteral("Папка • %1   /   XML • %2").arg(parsed.number, xmlNumClean));
    }
    if (!xml.pageCount.isEmpty() && xml.pageCount != QString::number(actualPageCount)) {
        out.warnings.append(QStringLiteral("XML • %1 стр., на диске • %2")
                                .arg(xml.pageCount)
                                .arg(actualPageCount));
    }
    if (!fallbackVolume.isEmpty() && !xml.volume.isEmpty() && fallbackVolume != xml.volume) {
        out.conflicts.append(QStringLiteral("Том в имени • %1   /   XML • %2")
                                 .arg(fallbackVolume, xml.volume));
    }

    // Title / Series / Fandom separation (B03!)
    const QString xmlSeries = xml.series.trimmed();
    const QString xmlTitle = xml.title.trimmed();
    const bool validXmlSeries = !xmlSeries.isEmpty() && !isGenericXmlSeries(xmlSeries);
    const bool validXmlTitle = !xmlTitle.isEmpty() && !isGenericXmlSeries(xmlTitle);

    if (out.xmlKind == XmlMetadataKind::SeriesChapter) {
        if (validXmlSeries) {
            out.seriesName = xmlSeries;
            out.title = xmlSeries;
        } else if (!fallbackTitle.isEmpty()) {
            out.title = fallbackTitle;
        } else if (validXmlTitle) {
            out.title = xmlTitle;
        } else {
            out.title = rawName;
        }
        if (validXmlTitle && key(xmlTitle) != key(out.title)) {
            out.chapterTitle = xmlTitle;
        }
    } else if (out.xmlKind == XmlMetadataKind::Gallery) {
        if (validXmlSeries) {
            out.fandom = xmlSeries;
        }
        if (!fallbackTitle.isEmpty()) {
            out.title = fallbackTitle;
        } else if (validXmlTitle) {
            out.title = xmlTitle;
        } else if (validXmlSeries) {
            out.title = xmlSeries;
        } else {
            out.title = rawName;
        }
    } else {
        // Unknown XML kind: folder/work title takes priority; Series stays as fandom/hint for unnamed chapters
        if (validXmlSeries) {
            out.fandom = xmlSeries;
        }
        if (!fallbackTitle.isEmpty()) {
            out.title = fallbackTitle;
        } else if (validXmlTitle) {
            out.title = xmlTitle;
        } else if (validXmlSeries) {
            out.title = xmlSeries;
        } else {
            out.title = rawName;
        }
    }

    out.author = cleanAuthorName(!xml.writer.isEmpty() ? xml.writer : fallbackAuthor);
    out.number = !parsed.number.isEmpty() ? parsed.number : xmlNumClean;
    out.volume = !fallbackVolume.isEmpty() ? fallbackVolume : xml.volume;
    out.lang = !xml.languageIso.isEmpty() ? xml.languageIso.toUpper() : parsed.lang;
    out.marker = parsed.marker;

    if (!xml.translator.isEmpty()) {
        out.translator = xml.translator;
    } else if (!parsed.translator.isEmpty()) {
        out.translator = parsed.translator;
    } else {
        const QString scanTranslator = extractTranslatorFromScanInfo(xml.scanInformation, out.xmlKind);
        if (!scanTranslator.isEmpty()) {
            out.translator = scanTranslator;
        } else {
            out.translator = fallbackTranslator;
        }
    }

    // Manual edit ALWAYS has highest priority over both ComicInfo.xml and filename/rename
    if (manual != nullptr) {
        if (manual->title.has_value() && !manual->title->trimmed().isEmpty()) {
            out.title = manual->title->trimmed();
        }
        if (manual->author.has_value()) {
            out.author = cleanAuthorName(*manual->author);
        }
        if (manual->number.has_value()) {
            out.number = manual->number->trimmed();
        }
        if (manual->volume.has_value()) {
            out.volume = manual->volume->trimmed();
        }
        if (manual->lang.has_value()) {
            out.lang = manual->lang->trimmed().toUpper();
        }
        if (manual->translator.has_value()) {
            out.translator = manual->translator->trimmed();
        }
        if (manual->marker.has_value()) {
            out.marker = manual->marker->trimmed();
        }
    }

    return out;
}

}  // namespace mma::core
