#include "core/demo.hpp"

#include "core/win_paths.hpp"

#include <QColor>
#include <QDir>
#include <QFile>
#include <QFont>
#include <QImage>
#include <QLinearGradient>
#include <QPainter>
#include <QPolygonF>

#include <cmath>
#include <cstdint>
#include <random>
#include <vector>

namespace mma::core {

namespace {

struct DemoPalette {
    const char* sky;
    const char* light;
    const char* sun;
    const char* land;
};

constexpr DemoPalette kPalettes[5] = {
    {"#221342", "#ee869b", "#ffeeaa", "#291b50"},
    {"#142957", "#57dcca", "#fff3c0", "#15395d"},
    {"#251e58", "#9378f9", "#ffd9bc", "#201646"},
    {"#693459", "#f7b478", "#fff9b7", "#48244b"},
    {"#17263d", "#8bb5cc", "#ffedbb", "#132539"},
};

std::uint64_t hashSeed(const QString& s) {
    std::uint64_t h = 14695981039346656037ULL;
    const QByteArray utf = s.toUtf8();
    for (char c : utf) {
        h ^= static_cast<std::uint8_t>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

QImage renderDemoSheet(int paletteIdx, int chapter, const QString& lang, int page) {
    const DemoPalette& pal = kPalettes[paletteIdx % 5];
    const QColor sky(pal.sky);
    const QColor light(pal.light);
    const QColor sun(pal.sun);
    const QColor land(pal.land);

    QImage img(480, 680, QImage::Format_RGB32);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing, true);

    QLinearGradient grad(0, 0, 0, 680);
    grad.setColorAt(0.0, sky);
    grad.setColorAt(1.0, light);
    p.fillRect(img.rect(), grad);

    std::mt19937_64 rng(hashSeed(QStringLiteral("%1/%2/%3/%4").arg(paletteIdx).arg(chapter).arg(lang).arg(page)));
    std::uniform_int_distribution<int> dx(0, 479);
    std::uniform_int_distribution<int> dy(0, 409);
    std::uniform_int_distribution<int> dr(1, 2);
    p.setPen(Qt::NoPen);
    p.setBrush(sun);
    for (int i = 0; i < 120; ++i) {
        const int x = dx(rng);
        const int y = dy(rng);
        const int r = dr(rng);
        p.drawEllipse(QPoint(x, y), r, r);
    }

    std::uniform_int_distribution<int> sunX(140, 339);
    p.drawEllipse(QPoint(sunX(rng), 320), 86, 86);

    const QColor layerColors[3] = {sky, land, QColor("#10142a")};
    std::uniform_int_distribution<int> jitter(-7, 7);
    for (int layer = 0; layer < 3; ++layer) {
        QPolygonF poly;
        poly << QPointF(0, 680);
        for (int col = 0; col <= 480; col += 12) {
            const double h = 355.0 + layer * 78.0 + 48.0 * std::sin(col / 85.0 + layer * 2.0 + paletteIdx);
            poly << QPointF(col, h + jitter(rng));
        }
        poly << QPointF(480, 680);
        p.setBrush(layerColors[layer]);
        p.drawPolygon(poly);
    }

    QFont headerFont(QStringLiteral("Segoe UI"), 28, QFont::Bold);
    p.setFont(headerFont);
    p.setPen(Qt::white);
    p.drawText(34, 72, QStringLiteral("%1   /   %2").arg(chapter, 2, 10, QLatin1Char('0')).arg(lang));

    QFont footerFont(QStringLiteral("Segoe UI"), 16, QFont::Bold);
    p.setFont(footerFont);
    p.setPen(sun);
    p.drawText(34, 628, QStringLiteral("M M    /    %1").arg(page, 3, 10, QLatin1Char('0')));
    return img;
}

}  // namespace

DemoConfig createDemoLibrary(const QString& baseDir) {
    const QString normBase = normalizeWinPath(baseDir);
    const QString libraryDir = normalizeWinPath(QDir(normBase).filePath(QStringLiteral("library")));
    const QString outputDir = normalizeWinPath(QDir(normBase).filePath(QStringLiteral("result")));

    if (!QDir(libraryDir).exists()) {
        QDir().mkpath(libraryDir);
        struct WorkSpec {
            const char* title;
            const char* author;
            bool isConflictWork;
            std::vector<std::pair<int, const char*>> chapters;
        };
        const std::vector<WorkSpec> specs = {
            {"После дождя", "Аки Мори", false, {{1, "RU"}, {2, "EN"}, {2, "RU"}, {3, "RU"}}},
            {"Сад комет", "Аки Мори", false, {{1, "RU"}, {3, "RU"}}},
            {"Тихая орбита", "Юки Аса", false, {{1, "RU"}, {2, "RU"}, {3, "RU"}, {4, "RU"}}},
            {"Последний поезд", "", true, {{1, "JA"}, {2, "JA"}}},
            {"Северный ветер", "Юки Аса", false, {{1, "RU"}}},
        };

        for (int idx = 0; idx < static_cast<int>(specs.size()); ++idx) {
            const WorkSpec& ws = specs[static_cast<std::size_t>(idx)];
            const QString title = QString::fromUtf8(ws.title);
            const QString author = QString::fromUtf8(ws.author);

            for (const auto& [num, langRaw] : ws.chapters) {
                const QString lang = QString::fromUtf8(langRaw);
                const QString chapDir =
                    QDir(libraryDir).filePath(QStringLiteral("%1/Глава %2 [%3]").arg(title).arg(num).arg(lang));
                QDir().mkpath(chapDir);
                for (int pg = 1; pg <= 3; ++pg) {
                    const QImage img = renderDemoSheet(idx, num, lang, pg);
                    img.save(QDir(chapDir).filePath(QStringLiteral("%1.png").arg(pg)), "PNG");
                }
                if (!ws.isConflictWork) {
                    const QString team = (lang == QLatin1String("EN"))
                                             ? QStringLiteral("Moon Press")
                                             : QStringLiteral("Команда Сова");
                    const QString xml =
                        QStringLiteral("<ComicInfo><Writer>%1</Writer><Translator>%2</Translator></ComicInfo>")
                            .arg(author, team);
                    QFile xf(QDir(chapDir).filePath(QStringLiteral("ComicInfo.xml")));
                    if (xf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                        xf.write(xml.toUtf8());
                    }
                } else if (num == 2) {
                    QFile xf(QDir(chapDir).filePath(QStringLiteral("ComicInfo.xml")));
                    if (xf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                        xf.write("<ComicInfo><Number>3</Number><PageCount>3</PageCount></ComicInfo>");
                    }
                }
            }
        }
    }

    QDir().mkpath(outputDir);
    DemoConfig cfg;
    cfg.sources = {libraryDir};
    cfg.target = outputDir;
    cfg.archive = QStringLiteral(".cbz");
    return cfg;
}

}  // namespace mma::core
