#pragma once

#include <QByteArray>
#include <QList>
#include <QPair>
#include <QString>
#include <QtEndian>

namespace k03 {

// Synthetic RAR5 Store with literal UTF-8 paths (including unsafe test names).
// firstVolume leaves the last file split and announces a missing next volume.
inline QByteArray rar5(const QList<QPair<QString, QByteArray>>& entries,
                       bool firstVolume = false, const QByteArray& extra = {}) {
    const auto vint = [](quint64 value) {
        QByteArray bytes;
        do {
            const auto low = value & 0x7f;
            value >>= 7;
            bytes.append(static_cast<char>(low | (value ? 0x80 : 0)));
        } while (value);
        return bytes;
    };
    const auto crc32le = [](const QByteArray& data) {
        quint32 crc = 0xffffffffU;
        for (const char byte : data) {
            crc ^= static_cast<quint8>(byte);
            for (int bit = 0; bit < 8; ++bit)
                crc = (crc >> 1) ^ ((crc & 1U) ? 0xedb88320U : 0U);
        }
        QByteArray bytes(4, Qt::Uninitialized);
        qToLittleEndian<quint32>(~crc, bytes.data());
        return bytes;
    };
    QByteArray archive = QByteArray::fromHex("526172211a070100");
    const auto header = [&](const QByteArray& body) {
        const QByteArray block = vint(body.size()) + body;
        archive += crc32le(block) + block;
    };
    header(vint(1) + vint(0) + vint(firstVolume ? 1 : 0));
    for (qsizetype i = 0; i < entries.size(); ++i) {
        const auto& [path, data] = entries.at(i);
        const QByteArray name = path.toUtf8();
        const bool split = firstVolume && i + 1 == entries.size();
        header(vint(2) + vint((split ? 0x12 : 2) | (extra.isEmpty() ? 0 : 1))
               + (extra.isEmpty() ? QByteArray() : vint(extra.size())) + vint(data.size())
               + vint(4) + vint(data.size() + (split ? 1 : 0))       // CRC present, unpacked size
               + vint(0x20) + crc32le(data)                           // Windows attributes, CRC
               + vint(0) + vint(0) + vint(name.size()) + name + extra); // Store, Windows, path
        archive += data;
    }
    header(vint(5) + vint(4) + vint(firstVolume ? 1 : 0));
    return archive;
}

}  // namespace k03
