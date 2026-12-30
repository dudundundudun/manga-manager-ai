#include "ui/style.hpp"

#include "core/image_analysis.hpp"

#include <QByteArray>
#include <QFontMetrics>
#include <QHash>
#include <QPainter>
#include <QPair>
#include <QPixmap>
#include <QStyleFactory>
#include <QSvgRenderer>
#include <QTextLayout>
#include <QTextOption>

#include <algorithm>
#include <list>

namespace mma::ui {
namespace {

constexpr const char* kLogoSvg = R"SVG(<svg width="96" height="96" viewBox="0 0 96 96" xmlns="http://www.w3.org/2000/svg">
<rect x="2" y="2" width="92" height="92" rx="24" fill="#9f85ff"/>
<path d="M17 25L40 31L48 42L56 31L79 25V68L55 74L48 79L41 74L17 68Z" fill="#181329"/>
<path d="M25 35L38 39L48 55L58 39L71 35V60L58 64L48 70L38 64L25 60Z" fill="#ede8ff"/>
<path d="M48 54V71M25 35L38 39V64M71 35L58 39V64" stroke="#181329" stroke-width="4" fill="none"/>
</svg>)SVG";

QPixmap renderSvg(const QByteArray& svgData, int size = 32) {
    QSvgRenderer renderer(svgData);
    if (!renderer.isValid()) {
        return {};
    }
    QPixmap pix(size, size);
    pix.fill(Qt::transparent);
    QPainter painter(&pix);
    renderer.render(&painter);
    return pix;
}

const QHash<QString, QString>& iconPaths() {
    static const QHash<QString, QString> paths = {
        {QStringLiteral("folder"), QStringLiteral("M3 19V5H10L12 8H21V19Z M3 11H21")},
        {QStringLiteral("scan"), QStringLiteral("M4 4V10H10M4 10A8 8 0 1 1 6 17.5")},
        {QStringLiteral("search"), QStringLiteral("M17 10A7 7 0 1 1 3 10A7 7 0 1 1 17 10M15.5 15.5L21 21")},
        {QStringLiteral("build"), QStringLiteral("M3 8L12 3L21 8V17L12 22L3 17Z M3 8L12 13L21 8M12 13V22")},
        {QStringLiteral("book"), QStringLiteral("M12 6Q7 3 2 5V19Q7 17 12 20Q17 17 22 19V5Q17 3 12 6V20")},
        {QStringLiteral("list"), QStringLiteral("M8 6H21M8 12H21M8 18H21M3 6H4M3 12H4M3 18H4")},
        {QStringLiteral("grid"), QStringLiteral("M3 3H10V10H3ZM14 3H21V10H14ZM3 14H10V21H3ZM14 14H21V21H14Z")},
        {QStringLiteral("edit"), QStringLiteral("M4 16L16 4L20 8L8 20L3 21Z M14 6L18 10")},
        {QStringLiteral("up"), QStringLiteral("M5 15L12 8L19 15")},
        {QStringLiteral("down"), QStringLiteral("M5 9L12 16L19 9")},
        {QStringLiteral("left"), QStringLiteral("M15 5L8 12L15 19")},
        {QStringLiteral("right"), QStringLiteral("M9 5L16 12L9 19")},
        {QStringLiteral("open"), QStringLiteral("M10 5H4V20H19V14 M14 4H20V10 M20 4L10 14")},
        {QStringLiteral("reset"), QStringLiteral("M4 4V10H10M4 10A8.5 8.5 0 1 1 5 17")},
        {QStringLiteral("more"), QStringLiteral("M4 12H5M11.5 12H12.5M19 12H20")},
        {QStringLiteral("add"), QStringLiteral("M4 12H20M12 4V20")},
        {QStringLiteral("close"), QStringLiteral("M5 5L19 19M5 19L19 5")},
        {QStringLiteral("settings"), QStringLiteral("M3 7H7M11 7H21M3 17H13M17 17H21M11 7A2 2 0 1 1 7 7A2 2 0 1 1 11 7M17 17A2 2 0 1 1 13 17A2 2 0 1 1 17 17")},
        {QStringLiteral("check"), QStringLiteral("M4 12L9 17L20 6")},
        {QStringLiteral("compare"), QStringLiteral("M2 5H9V19H2ZM15 5H22V19H15Z")},
        {QStringLiteral("eye"), QStringLiteral("M2 12C5 6.5 19 6.5 22 12C19 17.5 5 17.5 2 12ZM12 9A3 3 0 1 1 12 15A3 3 0 1 1 12 9Z")},
        {QStringLiteral("globe"), QStringLiteral("M12 2A10 10 0 1 1 12 22A10 10 0 1 1 12 2ZM2 12H22M12 2C15 6 15 18 12 22C9 18 9 6 12 2Z")},
        {QStringLiteral("sparkle"), QStringLiteral("M12 2L14.5 9.5L22 12L14.5 14.5L12 22L9.5 14.5L2 12L9.5 9.5Z")},
        {QStringLiteral("trash"), QStringLiteral("M4 7H20M9 7V4H15V7M6 7L7 20H17L18 7")},
        {QStringLiteral("user"), QStringLiteral("M12 12A4 4 0 1 0 12 4A4 4 0 1 0 12 12ZM4 20C4 16.5 7.5 14.5 12 14.5C16.5 14.5 20 16.5 20 20")},
        {QStringLiteral("filter"), QStringLiteral("M3 5H21L14 13V19L10 21V13L3 5Z")},
        {QStringLiteral("tag"), QStringLiteral("M3 11V4H10L20 14L13 21L3 11ZM7.5 7.5H7.51")},
        {QStringLiteral("graph"), QStringLiteral("M6 6A2.5 2.5 0 1 0 6 1A2.5 2.5 0 1 0 6 6ZM6 23A2.5 2.5 0 1 0 6 18A2.5 2.5 0 1 0 6 23ZM18 14.5A2.5 2.5 0 1 0 18 9.5A2.5 2.5 0 1 0 18 14.5ZM6 6V18M8.3 4.8L15.7 10.7M8.3 19.2L15.7 13.3")},
        {QStringLiteral("fullscreen"), QStringLiteral("M4 9V4H9M15 4H20V9M20 15V20H15M9 20H4V15")},
        {QStringLiteral("exit_fullscreen"), QStringLiteral("M9 4V9H4M20 9H15V4M15 20V15H20M4 15H9V20")},
        {QStringLiteral("play"), QStringLiteral("M7 5L19 12L7 19Z")},
        {QStringLiteral("pause"), QStringLiteral("M7 5H10V19H7ZM14 5H17V19H14Z")},
        {QStringLiteral("merge"), QStringLiteral("M6 4V9C6 12 9 13 12 13M18 4V9C18 12 15 13 12 13M12 13V20M9 17L12 20L15 17")},
        {QStringLiteral("unlink"), QStringLiteral("M8 12H4M20 12H16M10 7L7 4M14 17L17 20M14 7L17 4M10 17L7 20")},
    };
    return paths;
}

}  // namespace

QString appStyleSheet() {
    return QString::fromUtf8(R"QSS(
* { font-family: "Segoe UI"; font-size: 14px; color: #eef0f8; outline: none; }
QWidget { background: transparent; }
QMainWindow, QDialog, QMessageBox, QFrame#base { background: #0f1117; }
QFrame#top { background: #151822; border-bottom: 1px solid #232838; }
QFrame#side { background: #141721; border-right: 1px solid #232838; }
QFrame#bar { background: #151822; border-top: 1px solid #232838; }
QFrame#card, QFrame#sheet { background: #181c28; border: 1px solid #272d3f; border-radius: 14px; }
QFrame#pillbar { background: #0f1117; border: 1px solid #262c3e; border-radius: 10px; }

QLabel#brand { font-size: 17px; font-weight: 700; letter-spacing: -0.2px; }
QLabel#headline { font-size: 23px; font-weight: 700; letter-spacing: -0.3px; }
QLabel#section { font-size: 15px; font-weight: 600; }
QLabel#tiny { font-size: 12px; color: #8f98b2; }
QLabel#muted { color: #959eb8; font-size: 13px; }
QLabel#tag { color: #cbb9ff; background: #2c2444; font-size: 12px; font-weight: 600; padding: 3px 9px; border-radius: 6px; }
QLabel#good { color: #64d8b4; font-size: 13px; font-weight: 600; }
QLabel#warning { color: #f7c77c; background: #2d261e; border: 1px solid #443728; padding: 8px 12px; border-radius: 9px; font-size: 13px; }
QLabel#picture { background: #0d0f15; border-radius: 9px; color: #757f99; }

QPushButton, QComboBox, QLineEdit, QSpinBox {
    background: #202534; border: 1px solid #2e3447; border-radius: 8px; padding: 6px 13px; min-height: 22px;
}
QPushButton { font-weight: 600; }
QPushButton:hover { background: #293044; border-color: #3d4660; }
QPushButton:disabled { color: #616980; background: #191d28; border-color: #242938; }
QPushButton#primary { color: #161128; background: #9f85ff; border-color: #9f85ff; }
QPushButton#primary:hover { background: #b59fff; border-color: #b59fff; }
QPushButton#danger { color: #ef7d8a; background: #2b1a20; border-color: #4c2733; }
QPushButton#danger:hover { background: #3b2029; border-color: #6b3446; }
QPushButton#flat { background: transparent; border-color: transparent; color: #c4cbe0; }
QPushButton#flat:hover { background: #202534; color: #eef0f8; }
QPushButton#mini { padding: 4px 10px; font-size: 12px; min-height: 18px; }
QPushButton#nav { background: transparent; border: none; border-radius: 7px; padding: 6px 16px; color: #959eb8; }
QPushButton#nav:hover { color: #eef0f8; background: #1c2130; }
QPushButton#nav[active="true"] { color: #eef0f8; background: #2c2644; }
QPushButton#chip { background: #24293a; border: 1px solid #353d56; border-radius: 12px; padding: 3px 10px; font-size: 12px; min-height: 16px; }
QPushButton#chip:hover { background: #31384f; }

QProgressBar { background: #1a1f2d; border: 1px solid #262c3e; border-radius: 5px; max-height: 9px; }
QProgressBar::chunk { background: #9f85ff; border-radius: 4px; }
QListWidget, QTreeWidget, QTextEdit, QPlainTextEdit {
    background: #141721; border: 1px solid #232838; border-radius: 10px;
}
QScrollArea { border: none; background: transparent; }
QMenu { background: #1a1f2e; border: 1px solid #2f364b; border-radius: 9px; padding: 4px; }
QMenu::item { padding: 6px 16px; border-radius: 6px; }
QMenu::item:selected { background: #2c2644; }
)QSS");
}

QIcon appLogoIcon() {
    static QIcon cached;
    if (cached.isNull()) {
        cached.addPixmap(renderSvg(QByteArray(kLogoSvg), 32));
        cached.addPixmap(renderSvg(QByteArray(kLogoSvg), 64));
    }
    return cached;
}

QIcon svgIcon(const QString& name, const QString& color) {
    if (name == QLatin1String("logo")) {
        return appLogoIcon();
    }
    static QHash<QPair<QString, QString>, QIcon> cache;
    const QPair<QString, QString> k{name, color};
    const auto cached = cache.constFind(k);
    if (cached != cache.constEnd()) {
        return cached.value();
    }
    const auto it = iconPaths().constFind(name);
    if (it == iconPaths().constEnd()) {
        return {};
    }
    const QString svg = QStringLiteral(
        "<svg width=\"24\" height=\"24\" xmlns=\"http://www.w3.org/2000/svg\">"
        "<path d=\"%1\" stroke=\"%2\" stroke-width=\"1.8\" fill=\"none\" "
        "stroke-linecap=\"round\" stroke-linejoin=\"round\"/></svg>")
                            .arg(it.value(), color);
    QIcon ic(renderSvg(svg.toUtf8(), 24));
    cache.insert(k, ic);
    return ic;
}

QStringList availableIconNames() {
    QStringList names = iconPaths().keys();
    names.append(QStringLiteral("logo"));
    names.sort();
    return names;
}

void applyAppTheme(QApplication& app) {
    app.setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    app.setStyleSheet(appStyleSheet());
    app.setWindowIcon(appLogoIcon());
}

namespace {

constexpr std::size_t kCoverCacheLimit = 450;

struct CoverCacheEntry {
    QString key;
    QPixmap pixmap;
};

struct CoverLruCache {
    std::list<CoverCacheEntry> lru;
    QHash<QString, std::list<CoverCacheEntry>::iterator> map;
};

CoverLruCache& coverCache() {
    static CoverLruCache c;
    return c;
}

}  // namespace

QPixmap loadCoverPixmap(const core::Item& item, int width, int height, int pageIndex) {
    if (item.offline || item.pages.empty() || width <= 0 || height <= 0) {
        return {};
    }
    const int idx = std::clamp(pageIndex, 0, static_cast<int>(item.pages.size()) - 1);
    const core::Page& pg = item.pages[static_cast<std::size_t>(idx)];
    const QString cacheKey = QStringLiteral("%1|%2|%3|%4x%5")
                                 .arg(item.path, pg.name)
                                 .arg(pg.mtime)
                                 .arg(width)
                                 .arg(height);

    auto& cc = coverCache();
    const auto it = cc.map.find(cacheKey);
    if (it != cc.map.end()) {
        cc.lru.splice(cc.lru.begin(), cc.lru, it.value());
        return it.value()->pixmap;
    }

    const core::DecodedPageImage dec = core::decodePageImage(item, idx, std::max(width, height) * 2);
    QPixmap pix;
    if (dec.ok && !dec.image.isNull()) {
        pix = QPixmap::fromImage(dec.image).scaled(
            width, height, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }

    cc.lru.push_front(CoverCacheEntry{cacheKey, pix});
    cc.map.insert(cacheKey, cc.lru.begin());
    while (cc.lru.size() > kCoverCacheLimit) {
        const auto last = std::prev(cc.lru.end());
        cc.map.remove(last->key);
        cc.lru.erase(last);
    }
    return pix;
}

void clearCoverCache() {
    auto& cc = coverCache();
    cc.map.clear();
    cc.lru.clear();
}

QLabel* makeLabel(const QString& text, const QString& roleName, bool wrap, QWidget* parent) {
    auto* w = new QLabel(text, parent);
    w->setTextFormat(Qt::PlainText);
    if (!roleName.isEmpty()) {
        w->setObjectName(roleName);
    }
    w->setWordWrap(wrap);
    return w;
}

QFrame* makeCard(QWidget* parent) {
    auto* f = new QFrame(parent);
    f->setObjectName(QStringLiteral("card"));
    f->setFrameShape(QFrame::NoFrame);
    return f;
}

QPushButton* makeButton(const QString& text,
                        const std::function<void()>& onClick,
                        const QString& glyph,
                        const QString& role,
                        const QString& tip,
                        QWidget* parent) {
    auto* w = new QPushButton(text, parent);
    if (!role.isEmpty()) {
        w->setObjectName(role);
    }
    w->setCursor(Qt::PointingHandCursor);
    w->setAutoDefault(false);
    if (!glyph.isEmpty()) {
        const QString tint = (role == QLatin1String("primary"))
                                 ? QStringLiteral("#161128")
                                 : ((role == QLatin1String("danger")) ? QString::fromUtf8(kColorDanger)
                                                                      : QStringLiteral("#c4cbe0"));
        w->setIcon(svgIcon(glyph, tint));
        w->setIconSize(QSize(17, 17));
    }
    if (!tip.isEmpty()) {
        w->setToolTip(tip);
    }
    if (onClick) {
        QObject::connect(w, &QPushButton::clicked, w, [onClick]() { onClick(); });
    }
    return w;
}

QStringList wrapElidedLines(const QFont& font, int maxWidth, int maxLines, const QString& text) {
    QStringList out;
    if (maxWidth <= 0 || maxLines <= 0) {
        return out;
    }

    QString clean = text;
    clean.replace(QLatin1Char('\r'), QLatin1Char(' '));
    clean.replace(QLatin1Char('\n'), QLatin1Char(' '));
    clean.replace(QLatin1Char('\t'), QLatin1Char(' '));
    clean = clean.simplified();
    if (clean.isEmpty()) {
        return out;
    }

    const QFontMetrics fm(font);
    QTextLayout layout(clean, font);
    QTextOption opt;
    opt.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    layout.setTextOption(opt);
    layout.beginLayout();
    for (int i = 0; i < maxLines; ++i) {
        QTextLine line = layout.createLine();
        if (!line.isValid()) {
            break;
        }
        line.setLineWidth(maxWidth);
        const int start = line.textStart();
        const int len = line.textLength();
        const bool isLast = (i + 1 == maxLines);
        if (isLast && start + len < clean.size()) {
            const QString remaining = clean.mid(start).trimmed();
            out.append(fm.elidedText(remaining, Qt::ElideRight, maxWidth));
            break;
        }
        out.append(clean.mid(start, len).trimmed());
    }
    layout.endLayout();
    return out;
}

int drawWrappedElidedText(QPainter* painter, const QRect& rect, const QString& text) {
    if (painter == nullptr || rect.width() <= 0 || rect.height() <= 0) {
        return 0;
    }
    const QFontMetrics fm = painter->fontMetrics();
    const int lineH = std::max(1, fm.lineSpacing());
    const int maxLines = std::max(1, rect.height() / lineH);
    const QStringList lines = wrapElidedLines(painter->font(), rect.width(), maxLines, text);
    for (int i = 0; i < lines.size(); ++i) {
        const QRect lineRect(rect.left(), rect.top() + i * lineH, rect.width(), lineH);
        painter->drawText(lineRect, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, lines[i]);
    }
    return static_cast<int>(lines.size());
}

}  // namespace mma::ui
