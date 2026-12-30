#pragma once

#include <QByteArray>
#include <QFile>
#include <QHash>
#include <QString>

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace mma::core {

struct ZipEntryInfo {
    QString name;
    quint16 method = 0;
    quint16 flags = 0;
    quint32 crc = 0;
    quint64 compressedSize = 0;
    quint64 uncompressedSize = 0;
    quint64 localHeaderOffset = 0;

    bool isDirectory() const noexcept { return name.endsWith(QLatin1Char('/')); }
    bool isEncrypted() const noexcept { return (flags & 0x0001U) != 0; }
};

class WindowsArchive;

/// One file handle per session. ZIP/CBZ uses zlib, RAR/CBR and 7z/CB7 use the
/// Windows archive library. All formats share the bounded streaming API.
class ArchiveReader {
public:
    explicit ArchiveReader(const QString& archivePath, const std::function<void()>& check = {});
    ~ArchiveReader();

    ArchiveReader(const ArchiveReader&) = delete;
    ArchiveReader& operator=(const ArchiveReader&) = delete;

    const std::vector<ZipEntryInfo>& entries() const noexcept { return entries_; }
    const ZipEntryInfo* findEntry(const QString& name) const noexcept;

    /// Read full entry bytes into memory with strict size + CRC-32 verification.
    QByteArray readEntryBytes(const QString& name,
                              quint64 maxBytes = 256ULL * 1024 * 1024,
                              const std::function<void()>& check = {});

    /// Read up to `maxBytes` uncompressed bytes (e.g., XML_LIMIT + 1) without failing on truncation.
    QByteArray readEntryPrefix(const QString& name,
                               quint64 maxBytes,
                               const std::function<void()>& check = {});

    /// Stream-decompress entry into `sink` while verifying exact size and CRC-32.
    void extractEntry(const QString& name,
                      const std::function<void(QByteArrayView)>& sink,
                      const std::function<void()>& check = {},
                      quint64 maxBytes = 1024ULL * 1024 * 1024);

    /// Stream-decompress entry and return lowercase SHA-256 hex while verifying exact size and CRC-32.
    QString hashEntrySha256(const QString& name, const std::function<void()>& check = {});

private:
    const ZipEntryInfo& requireEntry(const QString& name) const;
    void parseCentralDirectory();
    void streamEntry(const ZipEntryInfo& entry,
                     quint64 maxBytes,
                     bool allowTruncate,
                     const std::function<void(QByteArrayView)>& sink,
                     const std::function<void()>& check);

    QString path_;
    QFile file_;
    std::unique_ptr<WindowsArchive> native_;
    quint64 fileSize_ = 0;
    std::vector<ZipEntryInfo> entries_;
    QHash<QString, std::size_t> indexByName_;
};

using ZipReader = ArchiveReader;

}  // namespace mma::core
