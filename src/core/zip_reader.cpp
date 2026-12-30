#include "core/zip_reader.hpp"

#include "core/diagnostics.hpp"
#include "core/win_paths.hpp"
#include "core/windows_archive.hpp"

#include <QCryptographicHash>
#include <QFileInfo>
#include <QStringDecoder>

#include <zlib.h>

#include <algorithm>
#include <cstring>

namespace mma::core {

namespace {

constexpr quint32 kSigLocalHeader = 0x04034B50U;
constexpr quint32 kSigCentralDir = 0x02014B50U;
constexpr quint32 kSigEocd = 0x06054B50U;
constexpr quint32 kSigZip64Eocd = 0x06064B50U;
constexpr quint32 kSigZip64Locator = 0x07064B50U;

constexpr quint16 kMethodStored = 0;
constexpr quint16 kMethodDeflate = 8;
constexpr quint64 kMaxCentralDirBytes = 256ULL * 1024 * 1024;
constexpr qsizetype kChunkBytes = 64 * 1024;

quint16 readU16(const uchar* p) noexcept {
    return static_cast<quint16>(p[0]) | (static_cast<quint16>(p[1]) << 8);
}

quint32 readU32(const uchar* p) noexcept {
    return static_cast<quint32>(p[0]) |
           (static_cast<quint32>(p[1]) << 8) |
           (static_cast<quint32>(p[2]) << 16) |
           (static_cast<quint32>(p[3]) << 24);
}

quint64 readU64(const uchar* p) noexcept {
    return static_cast<quint64>(readU32(p)) | (static_cast<quint64>(readU32(p + 4)) << 32);
}

[[noreturn]] void throwBadZip(const QString& detail) {
    throw mma::diag::AppError(detail.toStdString(), "BadZipFile");
}

QString decodeZipName(QByteArrayView rawBytes, quint16 flags) {
    if ((flags & 0x0800U) != 0) {
        return QString::fromUtf8(rawBytes);
    }
    QStringDecoder utf8(QStringDecoder::Utf8, QStringConverter::Flag::Stateless);
    const QString decoded = utf8(rawBytes);
    if (!utf8.hasError()) {
        return decoded;
    }
    return QString::fromLatin1(rawBytes);
}

struct InflateGuard {
    z_stream zs{};
    bool active = false;

    ~InflateGuard() {
        if (active) {
            inflateEnd(&zs);
        }
    }
};

}  // namespace

ArchiveReader::ArchiveReader(const QString& archivePath, const std::function<void()>& check)
    : path_(archivePath), file_(toWinLongPath(archivePath)) {
    if (!file_.open(QIODevice::ReadOnly)) {
        throw mma::diag::AppError(file_.errorString().toStdString(), "OSError");
    }
    const auto suffix = QFileInfo(archivePath).suffix().toLower();
    const bool rar = suffix == "rar" || suffix == "cbr";
    if (rar || suffix == "7z" || suffix == "cb7") {
        native_ = std::make_unique<WindowsArchive>(file_, rar);
        native_->list(entries_, check);
        for (std::size_t i = 0; i < entries_.size(); ++i) indexByName_.insert(entries_[i].name, i);
        return;
    }
    const qint64 sz = file_.size();
    if (sz < 22) {
        throwBadZip(QStringLiteral("Файл слишком мал для ZIP-архива"));
    }
    fileSize_ = static_cast<quint64>(sz);
    parseCentralDirectory();
}

ArchiveReader::~ArchiveReader() = default;

const ZipEntryInfo* ArchiveReader::findEntry(const QString& name) const noexcept {
    const auto it = indexByName_.constFind(name);
    if (it == indexByName_.constEnd()) {
        return nullptr;
    }
    return &entries_[it.value()];
}

void ArchiveReader::parseCentralDirectory() {
    const quint64 tailLen = std::min<quint64>(fileSize_, 65535ULL + 22ULL);
    const quint64 tailStart = fileSize_ - tailLen;
    if (!file_.seek(static_cast<qint64>(tailStart))) {
        throwBadZip(QStringLiteral("Не удалось прочитать конец ZIP-архива"));
    }
    const QByteArray tail = file_.read(static_cast<qint64>(tailLen));
    if (static_cast<quint64>(tail.size()) != tailLen) {
        throwBadZip(QStringLiteral("Неполное чтение конца ZIP-архива"));
    }

    const auto* raw = reinterpret_cast<const uchar*>(tail.constData());
    qint64 eocdRel = -1;
    for (qint64 pos = static_cast<qint64>(tailLen) - 22; pos >= 0; --pos) {
        if (readU32(raw + pos) == kSigEocd) {
            const quint16 commentLen = readU16(raw + pos + 20);
            if (static_cast<quint64>(pos) + 22ULL + commentLen == tailLen) {
                eocdRel = pos;
                break;
            }
        }
    }
    if (eocdRel < 0) {
        throwBadZip(QStringLiteral("Не найдена подпись ZIP-архива (EOCD)"));
    }

    const quint64 eocdAbs = tailStart + static_cast<quint64>(eocdRel);
    quint64 entryCount = readU16(raw + eocdRel + 10);
    quint64 cdSize = readU32(raw + eocdRel + 12);
    quint64 cdOffset = readU32(raw + eocdRel + 16);

    // Handle ZIP64 EOCD Locator if present right before EOCD
    if ((entryCount == 0xFFFFU || cdSize == 0xFFFFFFFFU || cdOffset == 0xFFFFFFFFU) && eocdAbs >= 20) {
        if (file_.seek(static_cast<qint64>(eocdAbs - 20))) {
            const QByteArray loc = file_.read(20);
            if (loc.size() == 20 && readU32(reinterpret_cast<const uchar*>(loc.constData())) == kSigZip64Locator) {
                const quint64 z64Off = readU64(reinterpret_cast<const uchar*>(loc.constData()) + 8);
                if (z64Off + 56ULL <= fileSize_ && file_.seek(static_cast<qint64>(z64Off))) {
                    const QByteArray z64 = file_.read(56);
                    const auto* zp = reinterpret_cast<const uchar*>(z64.constData());
                    if (z64.size() == 56 && readU32(zp) == kSigZip64Eocd) {
                        entryCount = readU64(zp + 32);
                        cdSize = readU64(zp + 40);
                        cdOffset = readU64(zp + 48);
                    }
                }
            }
        }
    }

    if (cdSize > kMaxCentralDirBytes || cdOffset > fileSize_ || cdSize > fileSize_ - cdOffset) {
        throwBadZip(QStringLiteral("Повреждён центральный каталог ZIP-архива"));
    }
    if (!file_.seek(static_cast<qint64>(cdOffset))) {
        throwBadZip(QStringLiteral("Не удалось перейти к каталогу ZIP-архива"));
    }
    const QByteArray cdBuf = file_.read(static_cast<qint64>(cdSize));
    if (static_cast<quint64>(cdBuf.size()) != cdSize) {
        throwBadZip(QStringLiteral("Обрезан центральный каталог ZIP-архива"));
    }

    const auto* cd = reinterpret_cast<const uchar*>(cdBuf.constData());
    quint64 pos = 0;
    entries_.reserve(static_cast<std::size_t>(std::min<quint64>(entryCount, 65536ULL)));

    for (quint64 i = 0; i < entryCount; ++i) {
        if (pos + 46ULL > cdSize) {
            throwBadZip(QStringLiteral("Неполная запись в каталоге ZIP-архива"));
        }
        const uchar* hdr = cd + pos;
        if (readU32(hdr) != kSigCentralDir) {
            throwBadZip(QStringLiteral("Нарушена структура каталога ZIP-архива"));
        }

        const quint16 flags = readU16(hdr + 8);
        const quint16 method = readU16(hdr + 10);
        const quint32 entryCrc = readU32(hdr + 16);
        quint64 compSize = readU32(hdr + 20);
        quint64 uncompSize = readU32(hdr + 24);
        const quint16 nameLen = readU16(hdr + 28);
        const quint16 extraLen = readU16(hdr + 30);
        const quint16 commentLen = readU16(hdr + 32);
        quint64 localOffset = readU32(hdr + 42);

        const quint64 recordTotal = 46ULL + nameLen + extraLen + commentLen;
        if (recordTotal > cdSize - pos) {
            throwBadZip(QStringLiteral("Запись каталога ZIP выходит за пределы буфера"));
        }

        const QByteArrayView rawName(reinterpret_cast<const char*>(hdr + 46), nameLen);
        QString decodedName = decodeZipName(rawName, flags);

        // Parse extra fields (ZIP64 0x0001 & Info-ZIP Unicode Path 0x7075)
        const uchar* extraPtr = hdr + 46 + nameLen;
        quint64 exPos = 0;
        while (exPos + 4ULL <= extraLen) {
            const quint16 headerId = readU16(extraPtr + exPos);
            const quint16 dataSize = readU16(extraPtr + exPos + 2);
            exPos += 4;
            if (dataSize > extraLen - exPos) {
                break;
            }
            const uchar* field = extraPtr + exPos;
            if (headerId == 0x0001U) {
                quint64 zPos = 0;
                if (uncompSize == 0xFFFFFFFFU && zPos + 8 <= dataSize) {
                    uncompSize = readU64(field + zPos);
                    zPos += 8;
                }
                if (compSize == 0xFFFFFFFFU && zPos + 8 <= dataSize) {
                    compSize = readU64(field + zPos);
                    zPos += 8;
                }
                if (localOffset == 0xFFFFFFFFU && zPos + 8 <= dataSize) {
                    localOffset = readU64(field + zPos);
                    zPos += 8;
                }
            } else if (headerId == 0x7075U && dataSize >= 5 && field[0] == 1) {
                const quint32 expectedNameCrc = readU32(field + 1);
                const uLong actualNameCrc = crc32(
                    0L, reinterpret_cast<const Bytef*>(rawName.data()), static_cast<uInt>(rawName.size()));
                if (actualNameCrc == expectedNameCrc) {
                    decodedName = QString::fromUtf8(
                        reinterpret_cast<const char*>(field + 5), static_cast<qsizetype>(dataSize - 5));
                }
            }
            exPos += dataSize;
        }

        ZipEntryInfo info;
        info.name = std::move(decodedName);
        info.method = method;
        info.flags = flags;
        info.crc = entryCrc;
        info.compressedSize = compSize;
        info.uncompressedSize = uncompSize;
        info.localHeaderOffset = localOffset;

        const std::size_t idx = entries_.size();
        indexByName_.insert(info.name, idx);
        entries_.push_back(std::move(info));

        pos += recordTotal;
    }
}

void ArchiveReader::streamEntry(const ZipEntryInfo& entry,
                            quint64 maxBytes,
                            bool allowTruncate,
                            const std::function<void(QByteArrayView)>& sink,
                            const std::function<void()>& check) {
    if (native_) {
        native_->stream(indexByName_.value(entry.name), entry, maxBytes, allowTruncate, sink, check);
        return;
    }
    if (entry.isEncrypted()) {
        throwBadZip(QStringLiteral("Зашифрованный ZIP-архив не поддерживается"));
    }
    if (entry.method != kMethodStored && entry.method != kMethodDeflate) {
        throwBadZip(QStringLiteral("Неподдерживаемый метод сжатия ZIP (%1)").arg(entry.method));
    }
    if (entry.localHeaderOffset > fileSize_ || 30ULL > fileSize_ - entry.localHeaderOffset) {
        throwBadZip(QStringLiteral("Повреждён локальный заголовок ZIP"));
    }
    if (!file_.seek(static_cast<qint64>(entry.localHeaderOffset))) {
        throwBadZip(QStringLiteral("Не удалось перейти к файлу внутри ZIP"));
    }
    const QByteArray lfh = file_.read(30);
    if (lfh.size() != 30) {
        throwBadZip(QStringLiteral("Неполный локальный заголовок ZIP"));
    }
    const auto* lp = reinterpret_cast<const uchar*>(lfh.constData());
    if (readU32(lp) != kSigLocalHeader) {
        throwBadZip(QStringLiteral("Неверная подпись локального заголовка ZIP"));
    }

    const quint16 localNameLen = readU16(lp + 26);
    const quint16 localExtraLen = readU16(lp + 28);
    const quint64 dataOffset = entry.localHeaderOffset + 30ULL + localNameLen + localExtraLen;
    if (dataOffset > fileSize_ || entry.compressedSize > fileSize_ - dataOffset) {
        throwBadZip(QStringLiteral("Данные записи выходят за границы ZIP-архива"));
    }
    if (!file_.seek(static_cast<qint64>(dataOffset))) {
        throwBadZip(QStringLiteral("Не удалось перейти к данным записи ZIP"));
    }

    uLong runningCrc = crc32(0L, Z_NULL, 0);
    quint64 totalOut = 0;

    if (entry.method == kMethodStored) {
        if (entry.compressedSize != entry.uncompressedSize) {
            throwBadZip(QStringLiteral("Несовпадение размера несжатой записи ZIP"));
        }
        if (!allowTruncate && entry.uncompressedSize > maxBytes) {
            throwBadZip(QStringLiteral("Размер записи ZIP превышает лимит"));
        }
        quint64 remaining = allowTruncate ? std::min(entry.uncompressedSize, maxBytes) : entry.uncompressedSize;
        const bool truncated = allowTruncate && entry.uncompressedSize > maxBytes;
        QByteArray buf;
        buf.resize(static_cast<qsizetype>(std::min<quint64>(remaining, static_cast<quint64>(kChunkBytes))));

        while (remaining > 0) {
            if (check) check();
            const qint64 want = static_cast<qint64>(std::min<quint64>(remaining, static_cast<quint64>(buf.size())));
            const qint64 got = file_.read(buf.data(), want);
            if (got <= 0) {
                throwBadZip(QStringLiteral("Неожиданный конец ZIP-архива"));
            }
            runningCrc = crc32(runningCrc, reinterpret_cast<const Bytef*>(buf.constData()),
                               static_cast<uInt>(got));
            sink(QByteArrayView(buf.constData(), static_cast<qsizetype>(got)));
            remaining -= static_cast<quint64>(got);
            totalOut += static_cast<quint64>(got);
        }
        if (!truncated) {
            if (totalOut != entry.uncompressedSize || static_cast<quint32>(runningCrc) != entry.crc) {
                throwBadZip(QStringLiteral("Ошибка контрольной суммы CRC-32 в ZIP"));
            }
        }
        return;
    }

    // DEFLATE via Qt6 bundled zlib 1.3.1 (raw deflate stream: -MAX_WBITS)
    InflateGuard guard;
    if (inflateInit2(&guard.zs, -MAX_WBITS) != Z_OK) {
        throwBadZip(QStringLiteral("Ошибка инициализации zlib inflate"));
    }
    guard.active = true;

    QByteArray inBuf(kChunkBytes, Qt::Uninitialized);
    QByteArray outBuf(kChunkBytes, Qt::Uninitialized);
    quint64 compRemaining = entry.compressedSize;
    bool streamEnd = false;
    bool truncated = false;

    while (!streamEnd) {
        if (check) check();
        if (guard.zs.avail_in == 0 && compRemaining > 0) {
            const qint64 want = static_cast<qint64>(
                std::min<quint64>(compRemaining, static_cast<quint64>(inBuf.size())));
            const qint64 got = file_.read(inBuf.data(), want);
            if (got <= 0) {
                throwBadZip(QStringLiteral("Ошибка чтения сжатого потока ZIP"));
            }
            compRemaining -= static_cast<quint64>(got);
            guard.zs.next_in = reinterpret_cast<Bytef*>(inBuf.data());
            guard.zs.avail_in = static_cast<uInt>(got);
        }

        guard.zs.next_out = reinterpret_cast<Bytef*>(outBuf.data());
        guard.zs.avail_out = static_cast<uInt>(outBuf.size());

        const int flushMode = (compRemaining == 0 && guard.zs.avail_in == 0) ? Z_FINISH : Z_NO_FLUSH;
        const int ret = inflate(&guard.zs, flushMode);
        if (ret == Z_BUF_ERROR && compRemaining == 0 && guard.zs.avail_in == 0) {
            throwBadZip(QStringLiteral("Обрезанный сжатый поток DEFLATE в ZIP"));
        }
        if (ret != Z_OK && ret != Z_STREAM_END && ret != Z_BUF_ERROR) {
            throwBadZip(QStringLiteral("Повреждённый поток DEFLATE в ZIP"));
        }

        const qsizetype produced = static_cast<qsizetype>(outBuf.size() - guard.zs.avail_out);
        if (produced > 0) {
            qsizetype emitLen = produced;
            if (totalOut + static_cast<quint64>(emitLen) > maxBytes) {
                if (!allowTruncate) {
                    throwBadZip(QStringLiteral("Распакованный размер записи ZIP превышает лимит"));
                }
                emitLen = static_cast<qsizetype>(maxBytes - totalOut);
                truncated = true;
            }
            if (emitLen > 0) {
                runningCrc = crc32(runningCrc, reinterpret_cast<const Bytef*>(outBuf.constData()),
                                   static_cast<uInt>(emitLen));
                sink(QByteArrayView(outBuf.constData(), emitLen));
                totalOut += static_cast<quint64>(emitLen);
            }
            if (truncated) {
                return;
            }
        }
        if (totalOut > entry.uncompressedSize) {
            throwBadZip(QStringLiteral("Размер распакованной записи превышает заголовок ZIP"));
        }
        if (ret == Z_STREAM_END) {
            streamEnd = true;
        }
    }

    if (totalOut != entry.uncompressedSize || static_cast<quint32>(runningCrc) != entry.crc) {
        throwBadZip(QStringLiteral("Ошибка контрольной суммы CRC-32 или размера записи ZIP"));
    }
}

const ZipEntryInfo& ArchiveReader::requireEntry(const QString& name) const {
    const ZipEntryInfo* entry = findEntry(name);
    if (!entry) throwBadZip(QStringLiteral("Запись не найдена в архиве • %1").arg(name));
    return *entry;
}

QByteArray ArchiveReader::readEntryBytes(const QString& name,
                                         quint64 maxBytes,
                                         const std::function<void()>& check) {
    const auto& entry = requireEntry(name);
    if (entry.uncompressedSize > maxBytes) throwBadZip(QStringLiteral("Размер записи архива превышает лимит"));
    QByteArray out;
    out.reserve(static_cast<qsizetype>(entry.uncompressedSize));
    streamEntry(entry, maxBytes, /*allowTruncate=*/false,
                [&](QByteArrayView chunk) { out.append(chunk); }, check);
    return out;
}

QByteArray ArchiveReader::readEntryPrefix(const QString& name,
                                          quint64 maxBytes,
                                          const std::function<void()>& check) {
    const auto& entry = requireEntry(name);
    QByteArray out;
    out.reserve(static_cast<qsizetype>(std::min(entry.uncompressedSize, maxBytes)));
    streamEntry(entry, maxBytes, /*allowTruncate=*/true,
                [&](QByteArrayView chunk) { out.append(chunk); }, check);
    return out;
}

void ArchiveReader::extractEntry(const QString& name,
                                 const std::function<void(QByteArrayView)>& sink,
                                 const std::function<void()>& check,
                                 quint64 maxBytes) {
    const auto& entry = requireEntry(name);
    if (entry.uncompressedSize > maxBytes) throwBadZip(QStringLiteral("Размер записи архива превышает лимит"));
    streamEntry(entry, maxBytes, /*allowTruncate=*/false, sink, check);
}

QString ArchiveReader::hashEntrySha256(const QString& name, const std::function<void()>& check) {
    const auto& entry = requireEntry(name);
    QCryptographicHash hasher(QCryptographicHash::Sha256);
    // Allow large pages up to 1 GiB when streaming SHA-256 (O(1) RAM)
    streamEntry(entry, 1024ULL * 1024 * 1024, /*allowTruncate=*/false,
                [&](QByteArrayView chunk) { hasher.addData(chunk); }, check);
    return QString::fromLatin1(hasher.result().toHex());
}

}  // namespace mma::core
