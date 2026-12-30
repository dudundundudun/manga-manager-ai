#include "core/windows_archive.hpp"

#include "core/diagnostics.hpp"

#include <QLibrary>
#include <QSet>
#include <QtEndian>

#include <zlib.h>

#include <algorithm>
#include <bit>
#include <cstdio>
#include <sys/stat.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace mma::core {
namespace {

struct Entry;
using Read = qint64 (*)(ArchiveHandle*, void*, const void**);
using Seek = qint64 (*)(ArchiveHandle*, void*, qint64, int);
using Hook = int (*)(ArchiveHandle*, void*);

[[noreturn]] void reject(const QString& message) {
    throw diag::AppError(message.toStdString(), "ArchiveError");
}

// Load only the copy shipped with Windows tar.exe. No PATH search, plug-ins,
// subprocess, shell quoting, password prompt or filesystem extraction.
struct Api {
    QLibrary library;

    template<typename F> F bind(const char* name) {
        const auto fn = library.resolve(name);
        if (!fn) reject(QStringLiteral("В системной библиотеке Windows нет функции %1").arg(QString::fromLatin1(name)));
        return std::bit_cast<F>(fn);
    }

    Api() {
        wchar_t dir[MAX_PATH];
        const UINT n = GetSystemDirectoryW(dir, MAX_PATH);
        if (n == 0 || n >= MAX_PATH) reject(QStringLiteral("Не найдена системная папка Windows"));
        library.setFileName(QString::fromWCharArray(dir, n) + "/archiveint.dll");
        if (!library.load()) reject(QStringLiteral("Для чтения RAR и 7z нужна системная библиотека Windows archiveint.dll"));
    }
};

struct Functions : Api {
    using Support = int (*)(ArchiveHandle*);
    // Resolve once, independently: older Windows builds can lack a decoder.
    Support rar = std::bit_cast<Support>(library.resolve("archive_read_support_format_rar"));
    Support rar5 = std::bit_cast<Support>(library.resolve("archive_read_support_format_rar5"));
    Support seven = std::bit_cast<Support>(library.resolve("archive_read_support_format_7zip"));
    ArchiveHandle* (*create)() = bind<decltype(create)>("archive_read_new");
    int (*release)(ArchiveHandle*) = bind<decltype(release)>("archive_read_free");
    int (*setSeek)(ArchiveHandle*, Seek) = bind<decltype(setSeek)>("archive_read_set_seek_callback");
    int (*open)(ArchiveHandle*, void*, Hook, Read, Hook) = bind<decltype(open)>("archive_read_open");
    int (*next)(ArchiveHandle*, Entry**) = bind<decltype(next)>("archive_read_next_header");
    qint64 (*read)(ArchiveHandle*, void*, size_t) = bind<decltype(read)>("archive_read_data");
    const char* (*error)(ArchiveHandle*) = bind<decltype(error)>("archive_error_string");
    const wchar_t* (*name)(Entry*) = bind<decltype(name)>("archive_entry_pathname_w");
    unsigned (*type)(Entry*) = bind<decltype(type)>("archive_entry_filetype");
    int (*encrypted)(Entry*) = bind<decltype(encrypted)>("archive_entry_is_encrypted");
    const wchar_t* (*hardLink)(Entry*) = bind<decltype(hardLink)>("archive_entry_hardlink_w");
    const wchar_t* (*symbolicLink)(Entry*) = bind<decltype(symbolicLink)>("archive_entry_symlink_w");
    int (*hasSize)(Entry*) = bind<decltype(hasSize)>("archive_entry_size_is_set");
    qint64 (*size)(Entry*) = bind<decltype(size)>("archive_entry_size");
};

const Functions& api() {
    static const Functions f;
    return f;
}

QString detectFormat(const QByteArray& head, bool rar) {
    if (!rar) {
        if (!head.startsWith(QByteArray::fromHex("377abcaf271c"))) reject(QStringLiteral("Неверная сигнатура 7z/CB7"));
        return QStringLiteral("7z");
    }
    if (head.startsWith(QByteArray::fromHex("526172211a0700"))) {
        if (head.size() >= 12 && (head[10] & 1)) reject(QStringLiteral("Многотомный RAR не поддерживается"));
        return QStringLiteral("RAR");
    }
    if (!head.startsWith(QByteArray::fromHex("526172211a070100"))) reject(QStringLiteral("Неверная сигнатура RAR/CBR"));

    return QStringLiteral("RAR5");
}

bool safePath(const QString& path) {
    if (path.isEmpty() || path.size() > 4096 || path.contains('\\') || path.contains(':')) return false;
    for (const QChar c : path) if (c.unicode() < 32) return false;
    for (const auto& part : path.split('/')) {
        if (part.isEmpty() || part.endsWith('.') || part.endsWith(' ')) return false;
    }
    return true;
}

quint64 readVint(QByteArrayView bytes, qsizetype& pos) {
    quint64 value = 0;
    for (unsigned shift = 0; shift < 63 && pos < bytes.size(); shift += 7) {
        const auto b = static_cast<quint8>(bytes[pos++]);
        value |= quint64(b & 127) << shift;
        if (!(b & 128)) return value;
    }
    reject(QStringLiteral("Неполный заголовок RAR5"));
}

quint32 updateCrc(quint32 crc, QByteArrayView bytes) {
    return crc32(crc, reinterpret_cast<const Bytef*>(bytes.data()), static_cast<uInt>(bytes.size()));
}

// System libarchive can return a damaged RAR5 Store entry without a CRC
// error. Check the header chain and retain the optional uncompressed CRCs.
void readRar5Headers(QFile& file, QHash<QString, quint32>& checksums, const std::function<void()>& check) {
    qint64 offset = 8; // signature
    const auto size = file.size();
    quint64 nameBytes = 0;
    for (int block = 0; block < 100'002; ++block) {
        if (check) check();
        if (!file.seek(offset)) reject(QStringLiteral("Не удалось прочитать заголовок RAR5"));
        qsizetype pos = 4;
        const auto len = readVint(file.peek(13), pos);
        if (len > 2 * 1024 * 1024) reject(QStringLiteral("Слишком большой заголовок RAR5"));
        const auto bytes = file.read(pos + static_cast<qint64>(len));
        if (bytes.size() != pos + static_cast<qint64>(len) ||
            qFromLittleEndian<quint32>(bytes.constData()) != updateCrc(0, QByteArrayView(bytes).sliced(4)))
            reject(QStringLiteral("Нарушена контрольная сумма заголовка RAR5"));
        const auto vint = [&] { return readVint(bytes, pos); };
        const auto type = vint();
        const auto flags = vint();
        if (type == 4) reject(QStringLiteral("Заголовки RAR5 защищены паролем"));
        if (block == 0 && type != 1) reject(QStringLiteral("Повреждён основной заголовок RAR5"));
        if (flags & 1) vint(); // extra area size
        const quint64 payload = (flags & 2) ? vint() : 0;
        if ((flags & 0x18) || ((type == 1 || type == 5) && (vint() & 1)))
            reject(QStringLiteral("Многотомный RAR5 не поддерживается"));
        if (type == 5) return;
        if (type == 2) {
            const auto fileFlags = vint();
            vint(); // unpacked size, checked by next()
            vint(); // attributes
            if (fileFlags & 2) pos += 4; // mtime
            if (fileFlags & 4) {
                if (pos > bytes.size() - 4) reject(QStringLiteral("В RAR5 отсутствует CRC файла"));
                const auto crc = qFromLittleEndian<quint32>(bytes.constData() + pos);
                pos += 4;
                vint(); // compression
                vint(); // host OS
                const auto nameLength = vint();
                if (nameLength > 16384 || nameLength > static_cast<quint64>(bytes.size() - pos))
                    reject(QStringLiteral("Повреждено имя файла в RAR5"));
                nameBytes += nameLength;
                if (nameBytes > 32 * 1024 * 1024) reject(QStringLiteral("Слишком большой каталог RAR5"));
                const auto name = QString::fromUtf8(bytes.constData() + pos, static_cast<qsizetype>(nameLength));
                if (!safePath(name)) reject(QStringLiteral("Небезопасное имя записи в архиве RAR5"));
                checksums.insert(name, crc);
            }
        }
        if (file.pos() > size || payload > static_cast<quint64>(size - file.pos()))
            reject(QStringLiteral("Оборваны данные RAR5"));
        offset = file.pos() + static_cast<qint64>(payload);
    }
    reject(QStringLiteral("Слишком много записей RAR5"));
}

}  // namespace

WindowsArchive::WindowsArchive(QFile& file, bool rar) : file_(file), format_(detectFormat(file.peek(128), rar)) {}

WindowsArchive::~WindowsArchive() {
    if (handle_) api().release(handle_);
}

[[noreturn]] void WindowsArchive::fail(const QString& reason) const {
    const auto* error = handle_ ? api().error(handle_) : nullptr;
    const QString detail = QString::fromUtf8(error);
    if (detail.contains("encrypt", Qt::CaseInsensitive) || detail.contains("passphrase", Qt::CaseInsensitive)) {
        reject(QStringLiteral("Архив %1 защищён паролем").arg(format_));
    }
    reject(format_ + QStringLiteral(" • ") + reason + (detail.isEmpty() ? QString() : QStringLiteral(" • ") + detail));
}

void WindowsArchive::rewind() {
    auto& f = api();
    if (handle_) f.release(handle_);
    handle_ = f.create();
    nextIndex_ = 0;
    if (!handle_ || !file_.seek(0)) fail(QStringLiteral("Не удалось открыть архив"));
    const auto decoder = format_ == "7z" ? f.seven : format_ == "RAR5" ? f.rar5 : f.rar;
    if (!decoder || decoder(handle_) != 0) fail(QStringLiteral("Формат не поддерживается этой версией Windows"));
    const auto seek = [](ArchiveHandle*, void* p, qint64 offset, int origin) -> qint64 {
        auto& file = static_cast<WindowsArchive*>(p)->file_;
        const qint64 size = file.size();
        const qint64 base = origin == SEEK_END ? size : origin == SEEK_CUR ? file.pos() : 0;
        if (base < 0 || base > size || offset < -base || offset > size - base) return -1;
        return file.seek(base + offset) ? base + offset : -1;
    };
    const auto read = [](ArchiveHandle*, void* p, const void** data) -> qint64 {
        auto* self = static_cast<WindowsArchive*>(p);
        auto& buffer = self->buffer_;
        *data = buffer.data();
        return self->file_.read(buffer.data(), buffer.size());
    };
    if (f.setSeek(handle_, seek) != 0 || f.open(handle_, this, nullptr, read, nullptr) != 0)
        fail(QStringLiteral("Повреждённый или неподдерживаемый архив"));
}

bool WindowsArchive::next(ZipEntryInfo& entry) {
    auto& f = api();
    Entry* raw = nullptr;
    const int status = f.next(handle_, &raw);
    if (status == 1) return false; // ARCHIVE_EOF
    if (status != 0 || !raw) fail(QStringLiteral("Не удалось прочитать заголовок архива"));
    if (f.encrypted(raw)) reject(QStringLiteral("Архив %1 защищён паролем").arg(format_));
    const unsigned type = f.type(raw);
    if ((type != _S_IFREG && type != _S_IFDIR) || f.hardLink(raw) || f.symbolicLink(raw))
        reject(QStringLiteral("Ссылки и специальные файлы в %1 не поддерживаются").arg(format_));
    QString name = QString::fromWCharArray(f.name(raw));
    if (type == _S_IFDIR && name.endsWith('/')) name.chop(1);
    if (!safePath(name)) reject(QStringLiteral("Небезопасное имя записи в архиве %1").arg(format_));
    if (type == _S_IFDIR) name += '/';
    if (type == _S_IFREG && (!f.hasSize(raw) || f.size(raw) < 0 || f.size(raw) > (1LL << 30)))
        reject(QStringLiteral("Неизвестный размер записи %1 или превышен лимит 1 ГиБ").arg(format_));
    entry.name = name;
    entry.uncompressedSize = type == _S_IFREG ? static_cast<quint64>(f.size(raw)) : 0;
    ++nextIndex_;
    return true;
}

void WindowsArchive::list(std::vector<ZipEntryInfo>& entries, const std::function<void()>& check) {
    if (check) check();
    if (format_ == "RAR5") readRar5Headers(file_, rarCrc_, check);
    rewind();
    QSet<QString> names;
    quint64 total = 0;
    qsizetype nameChars = 0;
    ZipEntryInfo entry;
    while (next(entry)) {
        if (check) check();
        total += entry.uncompressedSize;
        nameChars += entry.name.size();
        if (entries.size() >= 100'000 || nameChars > 16 * 1024 * 1024 || total > (32ULL << 30))
            reject(QStringLiteral("Архив %1 превышает лимит записей или объёма").arg(format_));
        const auto key = entry.name.normalized(QString::NormalizationForm_C).toCaseFolded();
        if (names.contains(key)) reject(QStringLiteral("Повторяющееся имя записи в %1 • %2").arg(format_, entry.name));
        names.insert(key);
        entries.push_back(entry);
    }
    api().release(handle_);
    handle_ = nullptr;
}

void WindowsArchive::stream(std::size_t index, const ZipEntryInfo& expected, quint64 limit, bool prefix,
                            const std::function<void(QByteArrayView)>& sink, const std::function<void()>& check) {
    if (expected.isDirectory()) fail(QStringLiteral("Вместо файла выбрана папка"));
    if (!prefix && expected.uncompressedSize > limit) fail(QStringLiteral("Превышен лимит размера записи"));
    if (!handle_ || index < nextIndex_) rewind();
    ZipEntryInfo current;
    while (nextIndex_ <= index) {
        if (check) check();
        if (!next(current)) fail(QStringLiteral("Запись не найдена"));
    }
    if (current.name != expected.name || current.uncompressedSize != expected.uncompressedSize)
        fail(QStringLiteral("Архив изменился во время чтения"));

    char chunk[64 * 1024];
    quint64 count = 0;
    quint32 crc = 0;
    const auto expectedCrc = rarCrc_.constFind(expected.name);
    while (true) {
        if (check) check();
        if (prefix && count == limit && count < expected.uncompressedSize) return;
        const auto request = prefix && count < limit ? std::min<quint64>(sizeof(chunk), limit - count) : sizeof(chunk);
        const qint64 n = api().read(handle_, chunk, request);
        if (n < 0) fail(QStringLiteral("Повреждены данные или не поддерживается метод сжатия"));
        if (!n) break;
        count += static_cast<quint64>(n);
        if (count > expected.uncompressedSize || count > limit) fail(QStringLiteral("Превышен размер записи"));
        const QByteArrayView data(chunk, n);
        if (expectedCrc != rarCrc_.cend()) crc = updateCrc(crc, data);
        sink(data);
    }
    if (count != expected.uncompressedSize) fail(QStringLiteral("Неполная запись архива"));
    if (expectedCrc != rarCrc_.cend() && crc != *expectedCrc) fail(QStringLiteral("Не совпадает CRC файла"));
}

}  // namespace mma::core
