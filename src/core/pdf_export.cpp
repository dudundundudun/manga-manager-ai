#include "core/pdf_export.hpp"

#include "core/diagnostics.hpp"
#include "core/reading_state.hpp"
#include "core/zip_reader.hpp"

#include <QBuffer>
#include <QColorSpace>
#include <QCryptographicHash>
#include <QFile>
#include <QImageReader>
#include <QUuid>
#include <QtEndian>

#include <algorithm>
#include <memory>

namespace mma::core {
namespace {

using diag::AppError;

[[noreturn]] void fail(const QString& message) {
    throw AppError(message.toStdString(), "ValueError");
}

QByteArray number(qint64 value) {
    return QByteArray::number(value);
}

QByteArray deflateBytes(const QByteArray& pixels) {
    // qCompress prefixes the zlib stream with a Qt-specific 32-bit length.
    QByteArray bytes = qCompress(pixels);
    if (bytes.size() <= 4) throw AppError("Не удалось сжать страницу PDF", "OSError");
    return bytes.sliced(4);
}

struct Raster {
    int bits = 8;
    bool gray = false;
    QByteArray filter = "/FlateDecode";
    QByteArray data;
    QByteArray alpha;
};

// A non-interlaced grayscale or truecolor PNG already contains a PDF-compatible
// Flate stream. Keep every scanline filter and concatenate the IDAT payloads.
bool usePngStream(const QByteArray& bytes, Raster& raster, const QString& label) {
    if (bytes.size() < 33) return false;
    const int type = bytes[25];
    bool direct = (type == 0 || type == 2) && bytes[28] == 0;
    for (qsizetype pos = 8; pos <= bytes.size() - 12; ) {
        const qsizetype len = qFromBigEndian<quint32>(bytes.constData() + pos);
        if (len > bytes.size() - pos - 12) break;
        const QByteArrayView tag(bytes.constData() + pos + 4, 4);
        if (tag == "acTL") fail(QStringLiteral("PDF не поддерживает анимацию APNG • %1").arg(label));
        if (tag == "tRNS") direct = false;
        if (tag == "IDAT" && direct) raster.data.append(bytes.constData() + pos + 8, len);
        if (tag == "IEND") {
            if (!direct) return false;
            if (raster.data.isEmpty()) break;
            raster.gray = type == 0;
            raster.bits = bytes[24];
            raster.filter += " /DecodeParms << /Predictor 15 /Colors " + number(raster.gray ? 1 : 3)
                + " /BitsPerComponent " + number(raster.bits)
                + " /Columns " + number(qFromBigEndian<quint32>(bytes.constData() + 16)) + " >>";
            return true;
        }
        pos += 12 + len;
    }
    fail(QStringLiteral("Повреждён PNG • %1").arg(label));
}

// PDF stores straight color and opacity in separate streams. Strip Qt row
// padding, keep 16-bit samples in network byte order, and never flatten alpha.
Raster encodePixels(QImage image, const CancelCheck& check) {
    Raster raster;
    const bool alpha = image.hasAlphaChannel();
    const bool wide = image.depth() > 32 || image.format() == QImage::Format_Grayscale16;
    raster.bits = wide ? 16 : 8;
    const int width = image.width();
    const int height = image.height();
    const int sample = wide ? 2 : 1;
    QByteArray rgb(qsizetype(width) * height * 3 * sample, Qt::Uninitialized);
    QByteArray mask(alpha ? qsizetype(width) * height * sample : 0, Qt::Uninitialized);
    image.convertTo(wide ? QImage::Format_RGBA64 : QImage::Format_RGBA8888);
    if (image.isNull()) throw AppError("Не удалось преобразовать страницу PDF", "OSError");
    auto* color = reinterpret_cast<uchar*>(rgb.data());
    auto* opacity = reinterpret_cast<uchar*>(mask.data());
    for (int y = 0; y < height; ++y) {
        if (check && y % 128 == 0) check();
        const uchar* row = image.constScanLine(y);
        for (int x = 0; x < width; ++x) {
            if (wide) {
                const QRgba64 pixel = reinterpret_cast<const QRgba64*>(row)[x];
                qToBigEndian(pixel.red(), color);
                qToBigEndian(pixel.green(), color + 2);
                qToBigEndian(pixel.blue(), color + 4);
                color += 6;
                if (alpha) {
                    qToBigEndian(pixel.alpha(), opacity);
                    opacity += 2;
                }
            } else {
                *color++ = row[4 * x];
                *color++ = row[4 * x + 1];
                *color++ = row[4 * x + 2];
                if (alpha) *opacity++ = row[4 * x + 3];
            }
        }
    }
    image = {};
    raster.data = deflateBytes(rgb);
    if (alpha) raster.alpha = deflateBytes(mask);
    return raster;
}

struct PdfImage {
    QSize size;
    QImageIOHandler::Transformations orientation;
    Raster raster;
    QByteArray profile;
};

PdfImage readImage(const QByteArray& bytes, const QString& label, const CancelCheck& check) {
    QBuffer buffer;
    buffer.setData(bytes);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer);
    reader.setDecideFormatFromContent(true);
    reader.setAutoTransform(false);
    const QByteArray format = reader.format().toLower();
    if (format.isEmpty()) fail(QStringLiteral("Повреждённая или неподдерживаемая страница PDF • %1").arg(label));
    if (reader.supportsAnimation() && reader.imageCount() != 1) {
        fail(QStringLiteral("PDF не поддерживает анимацию %1 • %2").arg(QString::fromLatin1(format), label));
    }

    PdfImage result;
    result.orientation = reader.transformation();
    QImage image;
    try {
        image = decodeVerifiedImage(reader, label);
    } catch (const AppError& e) {
        const auto msg = QStringLiteral("Не удалось экспортировать %1 в PDF. Страница повреждена или формат %2 не поддерживается.")
                             .arg(label, QString::fromLatin1(format));
        throw AppError(msg.toStdString(), "ValueError", e.cause());
    }
    result.size = image.size();
    const QColorSpace space = image.colorSpace();
    Raster& raster = result.raster;
    if (format == "jpeg" || format == "jpg") {
        if (image.format() == QImage::Format_CMYK8888 || space.colorModel() == QColorSpace::ColorModel::Cmyk) {
            fail(QStringLiteral("PDF не поддерживает JPEG в CMYK • %1").arg(label));
        }
        if (!bytes.contains("\xff\xd9")) fail(QStringLiteral("Неполный JPEG • %1").arg(label));
        raster.gray = image.format() == QImage::Format_Grayscale8;
        raster.filter = "/DCTDecode";
        raster.data = bytes;
    } else if (format != "png" || !usePngStream(bytes, raster, label)) {
        raster = encodePixels(std::move(image), check);
    }
    if (space.isValid()) {
        const auto expected = raster.gray ? QColorSpace::ColorModel::Gray : QColorSpace::ColorModel::Rgb;
        if (space.colorModel() == expected) result.profile = space.iccProfile();
    }
    return result;
}

// PDF coordinates start at the lower left. Qt mirrors/flips first, then
// rotates clockwise. Move the image with the CTM, keeping its samples intact.
QByteArray placement(const QByteArray& w, const QByteArray& h, QImageIOHandler::Transformations t) {
    const bool mirror = t.testFlag(QImageIOHandler::TransformationMirror);
    const bool flip = t.testFlag(QImageIOHandler::TransformationFlip);
    const QByteArray zero("0");
    if (t.testFlag(QImageIOHandler::TransformationRotate90)) {
        return "0 " + (mirror ? h : "-" + h) + " " + (flip ? "-" + w : w)
            + " 0 " + (flip ? w : zero) + " " + (mirror ? zero : h);
    }
    return (mirror ? "-" + w : w) + " 0 0 " + (flip ? "-" + h : h)
        + " " + (mirror ? w : zero) + " " + (flip ? h : zero);
}

class PdfWriter {
public:
    explicit PdfWriter(QFile& file) : file_(file) {
        write("%PDF-1.7\n%\xe2\xe3\xcf\xd3\n");
        startObject(); // 1: catalog, with a forward reference to the page tree.
        write("<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");
        offsets_.append(0); // 2: page tree, written after the last page.
    }

    void append(const PdfImage& image) {
        const Raster& r = image.raster;
        const QByteArray dimensions = "/Type /XObject /Subtype /Image /Width " + number(image.size.width())
            + " /Height " + number(image.size.height()) + " /BitsPerComponent " + number(r.bits);
        QByteArray color = r.gray ? "/DeviceGray" : "/DeviceRGB";
        if (!image.profile.isEmpty()) {
            const auto profile = stream("/N " + number(r.gray ? 1 : 3) + " /Alternate " + color, image.profile);
            color = "[/ICCBased " + profile + "]";
        }
        QByteArray attributes = dimensions + " /ColorSpace " + color + " /Filter " + r.filter;
        if (!r.alpha.isEmpty()) {
            attributes += " /SMask " + stream(dimensions + " /ColorSpace /DeviceGray /Filter /FlateDecode", r.alpha);
        }
        const auto pixels = stream(attributes, r.data);

        QSize size = image.size;
        if (image.orientation.testFlag(QImageIOHandler::TransformationRotate90)) size.transpose();
        // Scale only the physical page rectangle to fit the PDF 14,400 pt limit.
        const int longest = std::max(size.width(), size.height());
        const auto points = [longest](int pixelsOnAxis) {
            return longest <= 14400 ? number(pixelsOnAxis)
                                    : QByteArray::number(pixelsOnAxis * 14400.0 / longest, 'f', 6);
        };
        const QByteArray w = points(size.width());
        const QByteArray h = points(size.height());
        const auto content = stream({}, "q\n" + placement(w, h, image.orientation) + " cm\n/Im Do\nQ\n");
        kids_ += startObject() + " ";
        write("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 " + w + " " + h
              + "] /Resources << /XObject << /Im " + pixels + " >> >> /Contents " + content + " >>\nendobj\n");
        ++count_;
    }

    void finish() {
        offsets_[2] = file_.pos();
        write("2 0 obj\n<< /Type /Pages /Count " + number(count_) + " /Kids [" + kids_ + "] >>\nendobj\n");
        const qint64 xref = file_.pos();
        if (xref > 9'999'999'999LL) throw AppError("PDF превышает предел 10 ГБ", "ValueError");
        const QByteArray size = number(offsets_.size());
        write("xref\n0 " + size + "\n0000000000 65535 f \n");
        for (qsizetype i = 1; i < offsets_.size(); ++i) {
            write(number(offsets_[i]).rightJustified(10, '0') + " 00000 n \n");
        }
        write("trailer\n<< /Size " + size + " /Root 1 0 R >>\nstartxref\n" + number(xref) + "\n%%EOF\n");
        if (!file_.flush()) throw AppError(file_.errorString().toStdString(), "OSError");
    }

private:
    void write(const QByteArray& data) {
        if (file_.write(data) != data.size()) throw AppError(file_.errorString().toStdString(), "OSError");
    }

    QByteArray startObject() {
        const auto id = number(offsets_.size());
        offsets_.append(file_.pos());
        write(id + " 0 obj\n");
        return id + " 0 R";
    }

    QByteArray stream(const QByteArray& attrs, const QByteArray& data) {
        const auto ref = startObject();
        write("<< " + attrs + " /Length " + number(data.size()) + " >>\nstream\n");
        write(data);
        write("\nendstream\nendobj\n");
        return ref;
    }

    QFile& file_;
    QList<qint64> offsets_{0};
    QByteArray kids_;
    int count_ = 0;
};

void checkTarget(const JsonObject& plan, const QString& target) {
    const QString name = winFileName(target);
    if (!isAbsoluteWinPath(target) || !name.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive)
        || safeName(name.chopped(4)) != name.chopped(4) || name.startsWith(QStringLiteral(".mma-"), Qt::CaseInsensitive)) {
        fail(QStringLiteral("Выберите корректное имя для нового PDF"));
    }
    const QString parent = winParentPath(target);
    if (!winPathsEqual(realDir(parent), parent) || isRelativeTo(target, plan.value(QStringLiteral("dest")).toString())) {
        fail(QStringLiteral("Сохраните PDF вне папки готового сборника"));
    }
    if (const auto* roots = plan.find(QStringLiteral("roots")); roots && roots->isArray()) {
        for (const auto& root : roots->asArray()) {
            if (isRelativeTo(target, root.toString())) fail(QStringLiteral("Сохраните PDF вне папки исходников"));
        }
    }
    if (tryLstatWin(target)) fail(QStringLiteral("Файл уже существует • %1").arg(target));
}

QByteArray verifiedBytes(const Item& item, const Page& page, ZipReader* archive, const CancelCheck& check) {
    constexpr qint64 limit = 256LL * 1024 * 1024;
    if (page.size > limit) fail(QStringLiteral("Страница больше 256 МиБ • %1").arg(page.name));
    if (page.size <= 0 || safeName(page.name) != page.name) fail(QStringLiteral("Некорректная страница • %1").arg(page.name));
    QByteArray bytes;
    if (archive) {
        bytes = archive->readEntryBytes(page.name, static_cast<quint64>(page.size), check);
    } else {
        const auto path = winJoinPath(item.path, page.name);
        if (regularFile(path).size != page.size) fail(QStringLiteral("Страница изменена • %1").arg(page.name));
        QFile file(toWinLongPath(path));
        if (!file.open(QIODevice::ReadOnly)) throw AppError(file.errorString().toStdString(), "OSError");
        bytes = file.read(page.size + 1);
    }
    if (bytes.size() != page.size ||
        QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex() != page.digest.toLatin1()) {
        fail(QStringLiteral("Страница изменена • %1").arg(page.name));
    }
    return bytes;
}

}  // namespace

void exportPublishedPdf(const JsonObject& plan, const QString& target,
                        const ProgressCallback& progress, const CancelCheck& check) {
    if (check) check();
    verifyPlanSeal(plan);
    const QString path = normalizeWinPath(target);
    checkTarget(plan, path);
    checkOutput(plan, plan.value(QStringLiteral("dest")).toString(), check);
    QString error;
    const auto collection = buildPublishedReadableItem(plan, false, &error);
    if (!collection) fail(error);
    const Item& item = collection->item;
    std::unique_ptr<ZipReader> archive;
    if (item.isArchive) archive = std::make_unique<ZipReader>(item.path);

    // Stage beside the destination. moveObject checks both parents and uses
    // MoveFileExW without REPLACE_EXISTING even if another writer wins the race.
    const auto temp = winJoinPath(winParentPath(path), QStringLiteral(".mma-pdf-%1.tmp")
                                  .arg(QUuid::createUuid().toString(QUuid::Id128)));
    QFile output(toWinLongPath(temp));
    if (!output.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
        throw AppError(output.errorString().toStdString(), "OSError");
    }
    const FileIdentity owner = fileId(temp);
    try {
        PdfWriter pdf(output);
        int done = 0;
        for (const Page& page : item.pages) {
            if (check) check();
            const auto data = verifiedBytes(item, page, archive.get(), check);
            pdf.append(readImage(data, page.name, check));
            ++done;
            if (progress) progress(done, static_cast<int>(item.pages.size()), QStringLiteral("Экспорт в PDF"));
        }
        pdf.finish();
        output.close();
        if (check) check();
        moveObject(temp, path, owner);
    } catch (...) {
        output.close();
        discardTemporary({{temp, owner, false}});
        throw;
    }
}

}  // namespace mma::core
