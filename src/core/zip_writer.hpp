#pragma once

#include <QByteArrayView>
#include <QString>

#include <cstdint>
#include <functional>
#include <vector>

namespace mma::core {

/// Streaming ZIP_STORED writer (UTF-8 filenames, CRC-32 via zlib, automatic ZIP64).
/// Always creates the archive exclusively (never overwrites an existing file).
class StoredZipWriter {
public:
    /// Create a brand-new archive file (`CREATE_NEW` on Windows).
    /// Throws mma::diag::AppError(..., "OSError") if the file already exists or cannot be created.
    explicit StoredZipWriter(const QString& archivePath);
    ~StoredZipWriter();

    StoredZipWriter(const StoredZipWriter&) = delete;
    StoredZipWriter& operator=(const StoredZipWriter&) = delete;

    /// Add a file from disk into the archive as `entryName` (method=ZIP_STORED, exact CRC-32).
    void addFile(const QString& entryName,
                 const QString& sourceFilePath,
                 const std::function<void()>& check = {});

    /// Add an in-memory buffer as `entryName` (method=ZIP_STORED, exact CRC-32).
    void addBytes(const QString& entryName, QByteArrayView data);

    /// Write Central Directory + EOCD (and ZIP64 EOCD/Locator if required) and close file.
    void finish();

    /// Close underlying handle immediately (used on error/abort before cleanup).
    void close() noexcept;

private:
    struct EntryRecord {
        QByteArray nameUtf8;
        quint32 crc = 0;
        quint64 size = 0;
        quint64 localOffset = 0;
        bool zip64 = false;
    };

    void ensureOpen() const;
    void writeRaw(const void* data, qsizetype len);
    void seekAbsolute(quint64 offset);
    quint64 writeLocalHeader(const QByteArray& nameUtf8, quint64 size, bool zip64);
    void patchLocalCrc(quint64 localOffset, quint32 crc);

    QString path_;
    void* handle_ = nullptr;  ///< Win32 HANDLE (INVALID_HANDLE_VALUE stored as nullptr)
    quint64 pos_ = 0;
    bool finished_ = false;
    std::vector<EntryRecord> records_;
};

}  // namespace mma::core
