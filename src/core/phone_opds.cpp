#include "core/phone_opds.hpp"

#include <QXmlStreamWriter>

#include <zlib.h>

#include <cstdint>

namespace mma::core {
namespace {

constexpr const char* kAtomNs = "http://www.w3.org/2005/Atom";
constexpr const char* kOpdsNs = "http://opds-spec.org/2010/catalog";
constexpr const char* kPseNs = "http://vaemendis.net/opds-pse/ns";

void appendLe16(QByteArray& out, quint16 v) {
    out.append(static_cast<char>(v & 0xffu));
    out.append(static_cast<char>((v >> 8) & 0xffu));
}

void appendLe32(QByteArray& out, quint32 v) {
    out.append(static_cast<char>(v & 0xffu));
    out.append(static_cast<char>((v >> 8) & 0xffu));
    out.append(static_cast<char>((v >> 16) & 0xffu));
    out.append(static_cast<char>((v >> 24) & 0xffu));
}

void writeLink(QXmlStreamWriter& xml,
               const QString& rel,
               const QString& type,
               const QString& href,
               int pseCount = 0,
               int pseLastRead = 0,
               const QString& pseLastReadDate = {}) {
    xml.writeStartElement(QStringLiteral("link"));
    xml.writeAttribute(QStringLiteral("rel"), rel);
    xml.writeAttribute(QStringLiteral("type"), type);
    xml.writeAttribute(QStringLiteral("href"), href);
    if (pseCount > 0) {
        xml.writeAttribute(QString::fromLatin1(kPseNs), QStringLiteral("count"), QString::number(pseCount));
        if (pseLastRead > 0) {
            xml.writeAttribute(QString::fromLatin1(kPseNs), QStringLiteral("lastRead"),
                               QString::number(pseLastRead));
            if (!pseLastReadDate.isEmpty()) {
                xml.writeAttribute(QString::fromLatin1(kPseNs), QStringLiteral("lastReadDate"),
                                   pseLastReadDate);
            }
        }
    }
    xml.writeEndElement();
}

}  // namespace

QByteArray renderOpdsRootFeed(const std::vector<PhoneBookSummary>& books,
                              const QString& updatedIso) {
    QByteArray out;
    QXmlStreamWriter xml(&out);
    xml.setAutoFormatting(false);
    xml.writeStartDocument(QStringLiteral("1.0"));
    xml.writeDefaultNamespace(QString::fromLatin1(kAtomNs));
    xml.writeNamespace(QString::fromLatin1(kOpdsNs), QStringLiteral("opds"));
    xml.writeStartElement(QStringLiteral("feed"));

    xml.writeTextElement(QStringLiteral("id"), QStringLiteral("urn:mma:opds:root"));
    xml.writeTextElement(QStringLiteral("title"), QStringLiteral("Manga Manager AI · Домашний каталог"));
    xml.writeTextElement(QStringLiteral("updated"), updatedIso);
    xml.writeStartElement(QStringLiteral("author"));
    xml.writeTextElement(QStringLiteral("name"), QStringLiteral("Manga Manager AI"));
    xml.writeEndElement();

    const QString navType = QStringLiteral("application/atom+xml;profile=opds-catalog;kind=navigation");
    const QString acqType = QStringLiteral("application/atom+xml;profile=opds-catalog;kind=acquisition");
    writeLink(xml, QStringLiteral("self"), navType, QStringLiteral("/opds"));
    writeLink(xml, QStringLiteral("start"), navType, QStringLiteral("/opds"));

    xml.writeStartElement(QStringLiteral("entry"));
    xml.writeTextElement(QStringLiteral("id"), QStringLiteral("urn:mma:opds:selected"));
    xml.writeTextElement(QStringLiteral("title"),
                         QStringLiteral("Выбранные сборники (%1)").arg(books.size()));
    xml.writeTextElement(QStringLiteral("updated"), updatedIso);
    xml.writeStartElement(QStringLiteral("content"));
    xml.writeAttribute(QStringLiteral("type"), QStringLiteral("text"));
    xml.writeCharacters(QStringLiteral(
        "Только сборники, явно выбранные для этого сеанса чтения. "
        "Обычный OPDS-клиент работает только на чтение и не возвращает прогресс на ПК."));
    xml.writeEndElement();
    writeLink(xml, QStringLiteral("subsection"), acqType, QStringLiteral("/opds/books"));
    xml.writeEndElement();  // entry

    xml.writeEndElement();  // feed
    xml.writeEndDocument();
    return out;
}

QByteArray renderOpdsBooksFeed(const std::vector<PhoneBookSummary>& books,
                               const QString& updatedIso,
                               qint64 maxCbzBytes) {
    QByteArray out;
    QXmlStreamWriter xml(&out);
    xml.setAutoFormatting(false);
    xml.writeStartDocument(QStringLiteral("1.0"));
    xml.writeDefaultNamespace(QString::fromLatin1(kAtomNs));
    xml.writeNamespace(QString::fromLatin1(kOpdsNs), QStringLiteral("opds"));
    xml.writeNamespace(QString::fromLatin1(kPseNs), QStringLiteral("pse"));
    xml.writeStartElement(QStringLiteral("feed"));

    xml.writeTextElement(QStringLiteral("id"), QStringLiteral("urn:mma:opds:books"));
    xml.writeTextElement(QStringLiteral("title"), QStringLiteral("Выбранные сборники"));
    xml.writeTextElement(QStringLiteral("updated"), updatedIso);
    xml.writeStartElement(QStringLiteral("author"));
    xml.writeTextElement(QStringLiteral("name"), QStringLiteral("Manga Manager AI"));
    xml.writeEndElement();

    const QString navType = QStringLiteral("application/atom+xml;profile=opds-catalog;kind=navigation");
    const QString acqType = QStringLiteral("application/atom+xml;profile=opds-catalog;kind=acquisition");
    writeLink(xml, QStringLiteral("self"), acqType, QStringLiteral("/opds/books"));
    writeLink(xml, QStringLiteral("start"), navType, QStringLiteral("/opds"));
    writeLink(xml, QStringLiteral("up"), navType, QStringLiteral("/opds"));

    for (const auto& book : books) {
        xml.writeStartElement(QStringLiteral("entry"));
        xml.writeTextElement(
            QStringLiteral("id"),
            QStringLiteral("urn:mma:edition:%1:%2").arg(book.seriesId, book.revision));
        xml.writeTextElement(QStringLiteral("title"),
                             book.title.isEmpty() ? QStringLiteral("Сборник %1").arg(book.id) : book.title);
        xml.writeTextElement(QStringLiteral("updated"), updatedIso);

        xml.writeStartElement(QStringLiteral("author"));
        xml.writeTextElement(QStringLiteral("name"),
                             book.author.isEmpty() ? QStringLiteral("Без автора") : book.author);
        xml.writeEndElement();

        xml.writeStartElement(QStringLiteral("summary"));
        xml.writeAttribute(QStringLiteral("type"), QStringLiteral("text"));
        xml.writeCharacters(QStringLiteral("Страниц: %1").arg(book.pageCount));
        xml.writeEndElement();

        const QString base = QStringLiteral("/opds/book/%1").arg(book.id);
        writeLink(xml, QStringLiteral("http://opds-spec.org/image"),
                  QStringLiteral("image/png"), base + QStringLiteral("/cover"));
        writeLink(xml, QStringLiteral("http://opds-spec.org/image/thumbnail"),
                  QStringLiteral("image/png"), base + QStringLiteral("/cover"));
        writeLink(xml, QStringLiteral("http://vaemendis.net/opds-pse/stream"),
                  QStringLiteral("image/png"), base + QStringLiteral("/page/{pageNumber}"),
                  book.pageCount, book.lastReadPage, book.lastReadIso);
        if (book.estimatedBytes <= maxCbzBytes) {
            writeLink(xml, QStringLiteral("http://opds-spec.org/acquisition"),
                      QStringLiteral("application/vnd.comicbook+zip"), base + QStringLiteral("/download.cbz"));
        }
        xml.writeEndElement();  // entry
    }

    xml.writeEndElement();  // feed
    xml.writeEndDocument();
    return out;
}

QByteArray buildCleanMemoryCbz(const std::vector<std::pair<QString, QByteArray>>& entries,
                               qint64 maxBytes) {
    if (entries.empty() || entries.size() > 65535 || maxBytes <= 0) {
        return {};
    }

    struct CentralEntry {
        QByteArray name;
        quint32 crc = 0;
        quint32 size = 0;
        quint32 offset = 0;
    };

    QByteArray out;
    std::vector<CentralEntry> central;
    central.reserve(entries.size());

    // Fixed neutral DOS timestamp (2026-01-01 00:00:00) so no local filesystem timestamps leak.
    constexpr quint16 kDosTime = 0x0000;
    constexpr quint16 kDosDate = 0x5c21;
    constexpr quint16 kUtf8Flag = 0x0800;

    for (const auto& [nameStr, data] : entries) {
        const QByteArray name = nameStr.toUtf8();
        if (name.isEmpty() || name.size() > 255 || data.isEmpty() ||
            static_cast<qint64>(data.size()) > maxBytes) {
            return {};
        }
        const qint64 projected = out.size() + 30 + name.size() + data.size() +
                                 static_cast<qint64>(entries.size()) * 128 + 22;
        if (projected > maxBytes) {
            return {};
        }

        const uLong crcVal = crc32(0L, Z_NULL, 0);
        const quint32 crc = static_cast<quint32>(
            crc32(crcVal, reinterpret_cast<const Bytef*>(data.constData()), static_cast<uInt>(data.size())));
        const quint32 size = static_cast<quint32>(data.size());
        const quint32 offset = static_cast<quint32>(out.size());

        // Local file header
        appendLe32(out, 0x04034b50u);
        appendLe16(out, 20);  // version needed 2.0
        appendLe16(out, kUtf8Flag);
        appendLe16(out, 0);   // method 0 = Store
        appendLe16(out, kDosTime);
        appendLe16(out, kDosDate);
        appendLe32(out, crc);
        appendLe32(out, size);
        appendLe32(out, size);
        appendLe16(out, static_cast<quint16>(name.size()));
        appendLe16(out, 0);   // extra length
        out.append(name);
        out.append(data);

        central.push_back(CentralEntry{name, crc, size, offset});
    }

    const quint32 cdOffset = static_cast<quint32>(out.size());
    for (const auto& entry : central) {
        appendLe32(out, 0x02014b50u);
        appendLe16(out, 20);  // version made by
        appendLe16(out, 20);  // version needed
        appendLe16(out, kUtf8Flag);
        appendLe16(out, 0);   // Store
        appendLe16(out, kDosTime);
        appendLe16(out, kDosDate);
        appendLe32(out, entry.crc);
        appendLe32(out, entry.size);
        appendLe32(out, entry.size);
        appendLe16(out, static_cast<quint16>(entry.name.size()));
        appendLe16(out, 0);   // extra
        appendLe16(out, 0);   // comment
        appendLe16(out, 0);   // disk start
        appendLe16(out, 0);   // internal attrs
        appendLe32(out, 0);   // external attrs
        appendLe32(out, entry.offset);
        out.append(entry.name);
    }
    const quint32 cdSize = static_cast<quint32>(out.size()) - cdOffset;

    // End of central directory record
    appendLe32(out, 0x06054b50u);
    appendLe16(out, 0);  // disk number
    appendLe16(out, 0);  // central dir disk
    appendLe16(out, static_cast<quint16>(central.size()));
    appendLe16(out, static_cast<quint16>(central.size()));
    appendLe32(out, cdSize);
    appendLe32(out, cdOffset);
    appendLe16(out, 0);  // comment length

    if (out.size() > maxBytes) {
        return {};
    }
    return out;
}

}  // namespace mma::core
