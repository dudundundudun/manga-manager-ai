#include "core/zip_writer.hpp"

#include "core/diagnostics.hpp"
#include "core/win_paths.hpp"

#include <QByteArray>
#include <QFile>

#include <zlib.h>

#include <algorithm>
#include <cstring>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace mma::core {

namespace {

constexpr quint32 kSigLocalHeader = 0x04034B50U;
constexpr quint32 kSigCentralDir = 0x02014B50U;
constexpr quint32 kSigEocd = 0x06054B50U;
constexpr quint32 kSigZip64Eocd = 0x06064B50U;
constexpr quint32 kSigZip64Locator = 0x07064B50U;

constexpr quint16 kFlagUtf8 = 0x0800U;
constexpr quint16 kMethodStored = 0U;
constexpr quint16 kDosTimeZero = 0x0000U;
constexpr quint16 kDosDate1980 = 0x0021U;  // 1980-01-01 (standard ZIP epoch)

constexpr quint64 kZip64SizeThreshold = 0x7FFFFFFFULL;    // Matches Python force_zip64=size >= 2**31 - 1
constexpr quint64 kZip64OffsetLimit = 0xFFFFFFFFULL;
constexpr std::size_t kZip64CountLimit = 0xFFFFU;
constexpr qsizetype kStreamChunkBytes = 1024 * 1024;

void appendU16(QByteArray& out, quint16 v) {
    out.append(static_cast<char>(v & 0xFFU));
    out.append(static_cast<char>((v >> 8) & 0xFFU));
}

void appendU32(QByteArray& out, quint32 v) {
    out.append(static_cast<char>(v & 0xFFU));
    out.append(static_cast<char>((v >> 8) & 0xFFU));
    out.append(static_cast<char>((v >> 16) & 0xFFU));
    out.append(static_cast<char>((v >> 24) & 0xFFU));
}

void appendU64(QByteArray& out, quint64 v) {
    appendU32(out, static_cast<quint32>(v & 0xFFFFFFFFULL));
    appendU32(out, static_cast<quint32>((v >> 32) & 0xFFFFFFFFULL));
}

#ifdef Q_OS_WIN
QString winErrorTextLocal(DWORD code) {
    wchar_t* buf = nullptr;
    const DWORD len = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, 0, reinterpret_cast<LPWSTR>(&buf), 0, nullptr);
    QString msg = (len > 0 && buf != nullptr) ? QString::fromWCharArray(buf, static_cast<int>(len)).trimmed()
                                              : QStringLiteral("Win32 error %1").arg(code);
    if (buf != nullptr) {
        LocalFree(buf);
    }
    return msg;
}
#endif

}  // namespace

StoredZipWriter::StoredZipWriter(const QString& archivePath)
    : path_(normalizeWinPath(archivePath)) {
#ifdef Q_OS_WIN
    const std::wstring wide = toWinLongPath(path_).toStdWString();
    HANDLE h = CreateFileW(
        wide.c_str(),
        GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_DELETE,
        nullptr,
        CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        throw mma::diag::AppError(winErrorTextLocal(err).toStdString(), "OSError");
    }
    handle_ = static_cast<void*>(h);
#else
    throw mma::diag::AppError("Unsupported platform", "OSError");
#endif
}

StoredZipWriter::~StoredZipWriter() {
    close();
}

void StoredZipWriter::close() noexcept {
#ifdef Q_OS_WIN
    if (handle_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(handle_));
        handle_ = nullptr;
    }
#endif
}

void StoredZipWriter::ensureOpen() const {
    if (handle_ == nullptr || finished_) {
        throw mma::diag::AppError("Архив уже закрыт", "ValueError");
    }
}

void StoredZipWriter::writeRaw(const void* data, qsizetype len) {
    ensureOpen();
#ifdef Q_OS_WIN
    const auto* ptr = static_cast<const char*>(data);
    qsizetype offset = 0;
    while (offset < len) {
        const DWORD chunk = static_cast<DWORD>(std::min<qsizetype>(len - offset, 16 * 1024 * 1024));
        DWORD written = 0;
        if (!WriteFile(static_cast<HANDLE>(handle_), ptr + offset, chunk, &written, nullptr) || written == 0) {
            const DWORD err = GetLastError();
            throw mma::diag::AppError(winErrorTextLocal(err).toStdString(), "OSError");
        }
        offset += static_cast<qsizetype>(written);
        pos_ += static_cast<quint64>(written);
    }
#else
    Q_UNUSED(data);
    Q_UNUSED(len);
#endif
}

void StoredZipWriter::seekAbsolute(quint64 offset) {
    ensureOpen();
#ifdef Q_OS_WIN
    LARGE_INTEGER li{};
    li.QuadPart = static_cast<LONGLONG>(offset);
    if (!SetFilePointerEx(static_cast<HANDLE>(handle_), li, nullptr, FILE_BEGIN)) {
        const DWORD err = GetLastError();
        throw mma::diag::AppError(winErrorTextLocal(err).toStdString(), "OSError");
    }
    pos_ = offset;
#else
    Q_UNUSED(offset);
#endif
}

quint64 StoredZipWriter::writeLocalHeader(const QByteArray& nameUtf8, quint64 size, bool zip64) {
    if (nameUtf8.size() > 0xFFFF) {
        throw mma::diag::AppError("Слишком длинное имя файла в архиве", "ValueError");
    }
    const quint64 localOffset = pos_;
    QByteArray extra;
    if (zip64) {
        appendU16(extra, 0x0001U);
        appendU16(extra, 16U);
        appendU64(extra, size);  // uncompressed size
        appendU64(extra, size);  // compressed size
    }

    QByteArray header;
    header.reserve(30 + nameUtf8.size() + extra.size());
    appendU32(header, kSigLocalHeader);
    appendU16(header, zip64 ? 45U : 20U);
    appendU16(header, kFlagUtf8);
    appendU16(header, kMethodStored);
    appendU16(header, kDosTimeZero);
    appendU16(header, kDosDate1980);
    appendU32(header, 0U);  // CRC-32 patched once stream completes
    appendU32(header, zip64 ? 0xFFFFFFFFU : static_cast<quint32>(size));
    appendU32(header, zip64 ? 0xFFFFFFFFU : static_cast<quint32>(size));
    appendU16(header, static_cast<quint16>(nameUtf8.size()));
    appendU16(header, static_cast<quint16>(extra.size()));
    header.append(nameUtf8);
    header.append(extra);

    writeRaw(header.constData(), header.size());
    return localOffset;
}

void StoredZipWriter::patchLocalCrc(quint64 localOffset, quint32 crc) {
    const quint64 endPos = pos_;
    QByteArray crcBytes;
    appendU32(crcBytes, crc);
    seekAbsolute(localOffset + 14ULL);
    writeRaw(crcBytes.constData(), crcBytes.size());
    seekAbsolute(endPos);
}

void StoredZipWriter::addBytes(const QString& entryName, QByteArrayView data) {
    ensureOpen();
    const QByteArray nameUtf8 = entryName.toUtf8();
    const quint64 sz = static_cast<quint64>(data.size());
    const bool zip64 = (sz >= kZip64SizeThreshold);
    const quint64 localOffset = writeLocalHeader(nameUtf8, sz, zip64);

    uLong crc = crc32(0L, Z_NULL, 0);
    if (!data.empty()) {
        crc = crc32(crc, reinterpret_cast<const Bytef*>(data.data()), static_cast<uInt>(data.size()));
        writeRaw(data.data(), data.size());
    }
    const quint32 crcVal = static_cast<quint32>(crc);
    patchLocalCrc(localOffset, crcVal);

    records_.push_back(EntryRecord{nameUtf8, crcVal, sz, localOffset, zip64 || (localOffset >= kZip64OffsetLimit)});
}

void StoredZipWriter::addFile(const QString& entryName,
                              const QString& sourceFilePath,
                              const std::function<void()>& check) {
    ensureOpen();
    const QString normSrc = normalizeWinPath(sourceFilePath);
    QFile src(toWinLongPath(normSrc));
    if (!src.open(QIODevice::ReadOnly)) {
        throw mma::diag::AppError(src.errorString().toStdString(), "OSError");
    }
    const qint64 declaredSize = src.size();
    if (declaredSize < 0) {
        throw mma::diag::AppError("Некорректный размер файла для архива", "OSError");
    }

    const QByteArray nameUtf8 = entryName.toUtf8();
    const quint64 sz = static_cast<quint64>(declaredSize);
    const bool zip64 = (sz >= kZip64SizeThreshold);
    const quint64 localOffset = writeLocalHeader(nameUtf8, sz, zip64);

    QByteArray buf;
    buf.resize(kStreamChunkBytes);
    uLong crc = crc32(0L, Z_NULL, 0);
    quint64 copied = 0;

    while (true) {
        if (check) {
            check();
        }
        const qint64 n = src.read(buf.data(), buf.size());
        if (n < 0) {
            throw mma::diag::AppError(src.errorString().toStdString(), "OSError");
        }
        if (n == 0) {
            break;
        }
        crc = crc32(crc, reinterpret_cast<const Bytef*>(buf.constData()), static_cast<uInt>(n));
        writeRaw(buf.constData(), static_cast<qsizetype>(n));
        copied += static_cast<quint64>(n);
    }

    if (copied != sz) {
        throw mma::diag::AppError("Размер файла изменился во время упаковки", "ValueError");
    }

    const quint32 crcVal = static_cast<quint32>(crc);
    patchLocalCrc(localOffset, crcVal);

    records_.push_back(EntryRecord{nameUtf8, crcVal, sz, localOffset, zip64 || (localOffset >= kZip64OffsetLimit)});
}

void StoredZipWriter::finish() {
    ensureOpen();
    const quint64 cdStartOffset = pos_;
    QByteArray central;

    for (const EntryRecord& rec : records_) {
        const bool needSize64 = (rec.size >= kZip64SizeThreshold);
        const bool needOffset64 = (rec.localOffset >= kZip64OffsetLimit);
        const bool needZip64 = rec.zip64 || needSize64 || needOffset64;

        QByteArray extra;
        if (needZip64) {
            QByteArray payload;
            if (needSize64) {
                appendU64(payload, rec.size);  // uncompressed
                appendU64(payload, rec.size);  // compressed
            }
            if (needOffset64) {
                appendU64(payload, rec.localOffset);
            }
            if (!payload.isEmpty()) {
                appendU16(extra, 0x0001U);
                appendU16(extra, static_cast<quint16>(payload.size()));
                extra.append(payload);
            }
        }

        appendU32(central, kSigCentralDir);
        appendU16(central, needZip64 ? 45U : 20U);
        appendU16(central, needZip64 ? 45U : 20U);
        appendU16(central, kFlagUtf8);
        appendU16(central, kMethodStored);
        appendU16(central, kDosTimeZero);
        appendU16(central, kDosDate1980);
        appendU32(central, rec.crc);
        appendU32(central, needSize64 ? 0xFFFFFFFFU : static_cast<quint32>(rec.size));
        appendU32(central, needSize64 ? 0xFFFFFFFFU : static_cast<quint32>(rec.size));
        appendU16(central, static_cast<quint16>(rec.nameUtf8.size()));
        appendU16(central, static_cast<quint16>(extra.size()));
        appendU16(central, 0U);  // comment len
        appendU16(central, 0U);  // disk number start
        appendU16(central, 0U);  // internal attrs
        appendU32(central, 0U);  // external attrs
        appendU32(central, needOffset64 ? 0xFFFFFFFFU : static_cast<quint32>(rec.localOffset));
        central.append(rec.nameUtf8);
        central.append(extra);
    }

    if (!central.isEmpty()) {
        writeRaw(central.constData(), central.size());
    }
    const quint64 cdSize = static_cast<quint64>(central.size());
    const quint64 count = static_cast<quint64>(records_.size());

    const bool needZip64Eocd = (count >= kZip64CountLimit) ||
                               (cdSize >= kZip64OffsetLimit) ||
                               (cdStartOffset >= kZip64OffsetLimit);
    if (needZip64Eocd) {
        const quint64 zip64EocdOffset = pos_;
        QByteArray z64;
        appendU32(z64, kSigZip64Eocd);
        appendU64(z64, 44ULL);
        appendU16(z64, 45U);
        appendU16(z64, 45U);
        appendU32(z64, 0U);
        appendU32(z64, 0U);
        appendU64(z64, count);
        appendU64(z64, count);
        appendU64(z64, cdSize);
        appendU64(z64, cdStartOffset);

        appendU32(z64, kSigZip64Locator);
        appendU32(z64, 0U);
        appendU64(z64, zip64EocdOffset);
        appendU32(z64, 1U);
        writeRaw(z64.constData(), z64.size());
    }

    QByteArray eocd;
    appendU32(eocd, kSigEocd);
    appendU16(eocd, 0U);
    appendU16(eocd, 0U);
    appendU16(eocd, count >= kZip64CountLimit ? 0xFFFFU : static_cast<quint16>(count));
    appendU16(eocd, count >= kZip64CountLimit ? 0xFFFFU : static_cast<quint16>(count));
    appendU32(eocd, cdSize >= kZip64OffsetLimit ? 0xFFFFFFFFU : static_cast<quint32>(cdSize));
    appendU32(eocd, cdStartOffset >= kZip64OffsetLimit ? 0xFFFFFFFFU : static_cast<quint32>(cdStartOffset));
    appendU16(eocd, 0U);
    writeRaw(eocd.constData(), eocd.size());

    finished_ = true;
    close();
}

}  // namespace mma::core
