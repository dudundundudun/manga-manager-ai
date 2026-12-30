#pragma once

#include "core/zip_reader.hpp"

namespace mma::core {

struct ArchiveHandle;

/// Sequential decoder over the ArchiveReader's already open file. Rewind
/// the decoder for backward seeks without reopening a path or extracting files.
class WindowsArchive {
public:
    WindowsArchive(QFile& file, bool rar);
    ~WindowsArchive();
    WindowsArchive(const WindowsArchive&) = delete;
    WindowsArchive& operator=(const WindowsArchive&) = delete;

    void list(std::vector<ZipEntryInfo>& entries, const std::function<void()>& check);
    void stream(std::size_t index, const ZipEntryInfo& expected, quint64 limit, bool prefix,
                const std::function<void(QByteArrayView)>& sink, const std::function<void()>& check);

private:
    void rewind();
    bool next(ZipEntryInfo& entry);
    [[noreturn]] void fail(const QString& reason) const;

    QFile& file_;
    QString format_;
    QHash<QString, quint32> rarCrc_;
    ArchiveHandle* handle_ = nullptr;
    std::size_t nextIndex_ = 0;
    QByteArray buffer_{64 * 1024, Qt::Uninitialized};
};

}  // namespace mma::core
