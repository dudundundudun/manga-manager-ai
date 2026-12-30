#include "ui/viewer.hpp"

#include "core/image_analysis.hpp"
#include "core/json_codec.hpp"
#include "core/region.hpp"
#include "core/scanner.hpp"
#include "core/win_paths.hpp"
#include "ui/style.hpp"
#include "ui/page_translate_dialog.hpp"
#include "ui/region_dialog.hpp"

#include <QBuffer>
#include <QCloseEvent>
#include <QEvent>
#include <QHBoxLayout>
#include <QImageReader>
#include <QKeyEvent>
#include <QKeySequence>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QResizeEvent>
#include <QRubberBand>
#include <QScrollBar>
#include <QShortcut>
#include <QSizePolicy>
#include <QStyle>
#include <QToolTip>
#include <QWheelEvent>

#include <algorithm>
#include <array>
#include <cmath>

namespace mma::ui {

namespace {

constexpr std::array<int, 13> kSlideshowPresets = {1, 2, 3, 4, 5, 7, 10, 12, 15, 20, 30, 45, 60};

bool isPresetDelay(int sec) {
    return std::find(kSlideshowPresets.begin(), kSlideshowPresets.end(), sec) != kSlideshowPresets.end();
}

// Retain only the geometry of each displayed frame. The decoded pixels can
// leave the reader cache without losing the transform or the RTL page index.
class PageSurface final : public QLabel {
public:
    struct Area {
        int page;
        QSize decoded, original;
        QRect crop, inComposite;
    };
    QAction* select;
    std::vector<Area> areas;
    QSize composite;

    PageSurface(QWidget* parent, QAction* action) : QLabel(parent), select(action) {
        if (select->isChecked()) setCursor(Qt::CrossCursor);
        connect(select, &QAction::toggled, this, [this](bool active) {
            if (active) setCursor(Qt::CrossCursor);
            else unsetCursor();
            if (band_) band_->hide();
        });
    }

    QImage beginFrame(const LoadedPageFrame& frame, bool cropBorders, bool append = false) {
        if (!append) areas.clear();
        const auto& image = frame.image;
        const auto crop = cropBorders ? computeBorderCropRect(image) : image.rect();
        composite = crop.size();
        areas.push_back({frame.pageIndex, image.size(), frame.originalSize, crop, QRect(QPoint(), composite)});
        return crop == image.rect() ? image : image.copy(crop);
    }

    bool handleSelection(QEvent* event, const std::function<void(int, const QRect&)>& submit) {
        if (!select->isChecked()) return false;
        const auto type = event->type();
        if (type == QEvent::MouseButtonDblClick) return true;
        if (type != QEvent::MouseButtonPress && type != QEvent::MouseMove && type != QEvent::MouseButtonRelease)
            return false;
        auto* pointer = static_cast<QMouseEvent*>(event);
        if (type != QEvent::MouseMove && pointer->button() != Qt::LeftButton) return false;
        const auto pos = pointer->position().toPoint();
        if (type == QEvent::MouseButtonPress) {
            if (pixmap().isNull() || areas.empty()) return true;
            if (!band_) band_ = new QRubberBand(QRubberBand::Rectangle, this);
            anchor_ = pos;
            imageKey_ = pixmap().cacheKey();
            band_->setGeometry(QRect(pos, pos));
            band_->show();
            return true;
        }
        if (!band_ || !band_->isVisible()) return false;
        const auto selection = QRect(anchor_, pos).normalized();
        band_->setGeometry(selection);
        if (type == QEvent::MouseMove) return true;
        band_->hide();
        const auto pix = pixmap();
        if (pix.isNull() || pix.cacheKey() != imageKey_ || selection.width() < 3 || selection.height() < 3)
            return true;
        const auto display = QStyle::alignedRect(layoutDirection(), alignment(),
                                                  pix.deviceIndependentSize().toSize(), contentsRect());
        const auto scaleX = [&](int x) { return qRound(double(x) * display.width() / composite.width()); };
        const auto scaleY = [&](int y) { return qRound(double(y) * display.height() / composite.height()); };
        for (const auto& area : areas) {
            const auto& src = area.inComposite;
            const QRect page(display.left() + scaleX(src.x()), display.top() + scaleY(src.y()),
                             scaleX(src.x() + src.width()) - scaleX(src.x()),
                             scaleY(src.y() + src.height()) - scaleY(src.y()));
            const auto region = core::mapRegion(selection, page, area.crop, area.decoded, area.original);
            if (!region.isEmpty()) {
                select->setChecked(false);
                submit(area.page, region);
                return true;
            }
        }
        QToolTip::showText(mapToGlobal(pos), "Выделите реплику внутри одной страницы.", this);
        return true;
    }
private:
    QPoint anchor_;
    qint64 imageKey_ = 0;
    QRubberBand* band_ = nullptr;
};

}  // namespace

std::vector<SpreadPair> buildRtlSpreads(int pageCount,
                                        bool coverSolo,
                                        const std::function<bool(int)>& isWidePage) {
    std::vector<SpreadPair> spreads;
    if (pageCount <= 0) {
        return spreads;
    }

    auto wide = [&](int idx) -> bool {
        return isWidePage && isWidePage(idx);
    };

    int p = 0;
    if (coverSolo) {
        spreads.push_back(SpreadPair{0, -1});
        p = 1;
    }

    while (p < pageCount) {
        if (wide(p) || (p + 1) >= pageCount || wide(p + 1)) {
            spreads.push_back(SpreadPair{p, -1});
            p += 1;
        } else {
            // RTL reading order: earlier page `p` on the RIGHT, later page `p + 1` on the LEFT.
            spreads.push_back(SpreadPair{p, p + 1});
            p += 2;
        }
    }
    return spreads;
}

int findSpreadIndexForPage(const std::vector<SpreadPair>& spreads, int pageIndex) noexcept {
    for (int i = 0; i < static_cast<int>(spreads.size()); ++i) {
        if (spreads[static_cast<std::size_t>(i)].contains(pageIndex)) {
            return i;
        }
    }
    return 0;
}

QRect computeBorderCropRect(const QImage& image) {
    if (image.isNull() || image.width() < 40 || image.height() < 40) {
        return image.rect();
    }
    const QImage rgb = (image.format() == QImage::Format_RGB32 || image.format() == QImage::Format_ARGB32)
                           ? image
                           : image.convertToFormat(QImage::Format_RGB32);
    const int w = rgb.width();
    const int h = rgb.height();

    auto isNearWhite = [](QRgb px) -> bool {
        const int r = qRed(px);
        const int g = qGreen(px);
        const int b = qBlue(px);
        return r >= 238 && g >= 238 && b >= 238;
    };
    auto isNearBlack = [](QRgb px) -> bool {
        const int r = qRed(px);
        const int g = qGreen(px);
        const int b = qBlue(px);
        return r <= 22 && g <= 22 && b <= 22;
    };

    // Inspect outer perimeter to determine if frame is white or black
    int perimeterTotal = 0;
    int perimeterWhite = 0;
    int perimeterBlack = 0;
    const int stepX = std::max(1, w / 64);
    const int stepY = std::max(1, h / 64);
    const QRgb* topLine = reinterpret_cast<const QRgb*>(rgb.constScanLine(0));
    const QRgb* botLine = reinterpret_cast<const QRgb*>(rgb.constScanLine(h - 1));
    for (int x = 0; x < w; x += stepX) {
        ++perimeterTotal;
        if (isNearWhite(topLine[x])) ++perimeterWhite;
        if (isNearBlack(topLine[x])) ++perimeterBlack;
        ++perimeterTotal;
        if (isNearWhite(botLine[x])) ++perimeterWhite;
        if (isNearBlack(botLine[x])) ++perimeterBlack;
    }
    for (int y = 0; y < h; y += stepY) {
        const QRgb* line = reinterpret_cast<const QRgb*>(rgb.constScanLine(y));
        ++perimeterTotal;
        if (isNearWhite(line[0])) ++perimeterWhite;
        if (isNearBlack(line[0])) ++perimeterBlack;
        ++perimeterTotal;
        if (isNearWhite(line[w - 1])) ++perimeterWhite;
        if (isNearBlack(line[w - 1])) ++perimeterBlack;
    }

    const bool trimWhite = perimeterTotal > 0 && (perimeterWhite * 100 / perimeterTotal) >= 75;
    const bool trimBlack = !trimWhite && perimeterTotal > 0 && (perimeterBlack * 100 / perimeterTotal) >= 75;
    if (!trimWhite && !trimBlack) {
        return rgb.rect();
    }

    auto matchesBorder = [&](QRgb px) -> bool {
        return trimWhite ? isNearWhite(px) : isNearBlack(px);
    };

    auto rowIsBorder = [&](int y) -> bool {
        const QRgb* line = reinterpret_cast<const QRgb*>(rgb.constScanLine(y));
        int sampled = 0;
        int nonBorder = 0;
        const int s = std::max(1, w / 160);
        for (int x = 0; x < w; x += s) {
            ++sampled;
            if (!matchesBorder(line[x])) ++nonBorder;
        }
        return sampled > 0 && (nonBorder * 1000 / sampled) <= 15;
    };

    auto colIsBorder = [&](int x, int y0, int y1) -> bool {
        int sampled = 0;
        int nonBorder = 0;
        const int s = std::max(1, (y1 - y0 + 1) / 160);
        for (int y = y0; y <= y1; y += s) {
            const QRgb* line = reinterpret_cast<const QRgb*>(rgb.constScanLine(y));
            ++sampled;
            if (!matchesBorder(line[x])) ++nonBorder;
        }
        return sampled > 0 && (nonBorder * 1000 / sampled) <= 15;
    };

    const int maxCropY = (h * 45) / 100;
    const int maxCropX = (w * 45) / 100;

    int top = 0;
    while (top < maxCropY && rowIsBorder(top)) ++top;
    int bottom = h - 1;
    while (bottom > h - 1 - maxCropY && bottom > top && rowIsBorder(bottom)) --bottom;

    if (bottom - top < 32) {
        return rgb.rect();
    }

    int left = 0;
    while (left < maxCropX && colIsBorder(left, top, bottom)) ++left;
    int right = w - 1;
    while (right > w - 1 - maxCropX && right > left && colIsBorder(right, top, bottom)) --right;

    // 2px safety padding so artwork edges are never clipped
    top = std::max(0, top - 2);
    bottom = std::min(h - 1, bottom + 2);
    left = std::max(0, left - 2);
    right = std::min(w - 1, right + 2);

    const QRect cropped(left, top, right - left + 1, bottom - top + 1);
    if (cropped.width() < 32 || cropped.height() < 32) {
        return rgb.rect();
    }
    return cropped;
}

QImage applyBorderCrop(const QImage& image) {
    if (image.isNull()) return image;
    const QRect r = computeBorderCropRect(image);
    return (r == image.rect()) ? image : image.copy(r);
}

PageViewer::PageViewer(const core::Item& item, core::Store* store, int startIndex, QWidget* parent)
    : QDialog(parent), item_(item), store_(store) {
    readingState_.uid = item_.uid;
    if (store_ != nullptr && !store_->isClosed() && !item_.uid.isEmpty()) {
        readingState_ = core::loadReadingState(*store_, item_.uid);
    }

    if (item_.pages.empty()) {
        index_ = 0;
    } else if (startIndex < 0) {
        index_ = readingState_.isStarted()
                     ? core::resolvePageIndex(item_, readingState_.pageName, readingState_.pageDigest,
                                              readingState_.pageIndex)
                     : 0;
    } else {
        index_ = std::clamp(startIndex, 0, static_cast<int>(item_.pages.size()) - 1);
    }

    // Load persisted viewer preferences from Store
    int initialDelay = 5;
    bool initialLoop = false;
    if (store_ != nullptr && !store_->isClosed()) {
        if (const auto prefs = store_->get(QStringLiteral("viewer_prefs"));
            prefs.has_value() && prefs->isObject()) {
            const core::JsonObject& obj = prefs->asObject();
            if (const auto* s = obj.find(QStringLiteral("slideshow_sec")); s && s->isInteger()) {
                initialDelay = std::clamp(static_cast<int>(s->toInt64(5)), kSlideshowMinSec, kSlideshowMaxSec);
            }
            if (const auto* l = obj.find(QStringLiteral("slideshow_loop")); l && l->isBool()) {
                initialLoop = l->toBool(false);
            }
            if (const auto* m = obj.find(QStringLiteral("reader_mode")); m && m->isString()) {
                if (m->toString() == QLatin1String("two_page_rtl")) {
                    readerMode_ = ReaderMode::TwoPageRtl;
                } else if (m->toString() == QLatin1String("webtoon_strip")) {
                    readerMode_ = ReaderMode::WebtoonStrip;
                }
            }
            if (const auto* cs = obj.find(QStringLiteral("cover_solo")); cs && cs->isBool()) {
                coverSolo_ = cs->toBool(true);
            }
            if (const auto* ac = obj.find(QStringLiteral("auto_crop")); ac && ac->isBool()) {
                autoCropEnabled_ = ac->toBool(false);
            }
        }
    }

    slideTimer_ = new QTimer(this);
    connect(slideTimer_, &QTimer::timeout, this, &PageViewer::onSlideshowTick);

    setWindowFlags(Qt::Window | Qt::WindowMinimizeButtonHint | Qt::WindowMaximizeButtonHint |
                   Qt::WindowCloseButtonHint);
    setWindowTitle(core::winFileName(item_.path));
    resize(980, 840);
    setMinimumSize(640, 520);

    rootLayout_ = new QVBoxLayout(this);
    rootLayout_->setContentsMargins(18, 14, 18, 14);
    rootLayout_->setSpacing(10);

    // --- Top Bar ---
    topBar_ = new QWidget(this);
    auto* topRow = new QHBoxLayout(topBar_);
    topRow->setContentsMargins(0, 0, 0, 0);
    topRow->setSpacing(8);

    header_ = makeLabel(core::winFileName(item_.path), QStringLiteral("section"), false, topBar_);
    header_->setMinimumWidth(100);
    header_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    header_->setToolTip(item_.path);

    chapterCombo_ = new QComboBox(topBar_);
    chapterCombo_->setMaximumWidth(230);
    chapterCombo_->hide();
    connect(chapterCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (idx >= 0 && static_cast<std::size_t>(idx) < chapters_.size()) {
            go(chapters_[static_cast<std::size_t>(idx)].startPageIndex);
        }
    });

    slideBadge_ = makeLabel({}, QStringLiteral("good"), false, topBar_);
    slideBadge_->hide();
    counter_ = makeLabel({}, QStringLiteral("tag"), false, topBar_);

    modeCombo_ = new QComboBox(topBar_);
    modeCombo_->addItem(QStringLiteral("1 стр."), static_cast<int>(ReaderMode::SinglePage));
    modeCombo_->addItem(QStringLiteral("Разворот (RTL)"), static_cast<int>(ReaderMode::TwoPageRtl));
    modeCombo_->addItem(QStringLiteral("Вебтун (лента)"), static_cast<int>(ReaderMode::WebtoonStrip));
    modeCombo_->setCurrentIndex(modeCombo_->findData(static_cast<int>(readerMode_)));
    modeCombo_->setToolTip(QStringLiteral("Режим чтения: 1 страница, разворот справа налево или лента Вебтун"));
    connect(modeCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        setReaderMode(static_cast<ReaderMode>(modeCombo_->currentData().toInt()));
    });

    coverSoloCheck_ = new QCheckBox(QStringLiteral("Обложка отдельно"), topBar_);
    coverSoloCheck_->setChecked(coverSolo_);
    coverSoloCheck_->setVisible(readerMode_ == ReaderMode::TwoPageRtl);
    connect(coverSoloCheck_, &QCheckBox::toggled, this, [this](bool checked) { setCoverSolo(checked); });

    // View menu («Вид»): reversible border auto-crop (never binds T!) + reading mode quick toggles
    btnViewMenu_ = makeButton(
        QStringLiteral("Вид ▾"),
        {},
        {},
        QStringLiteral("flat"),
        QStringLiteral("Параметры вида: автообрезка белых и чёрных полей (без изменения файла)"),
        topBar_);
    viewMenu_ = new QMenu(btnViewMenu_);
    autoCropAction_ = viewMenu_->addAction(QStringLiteral("Обрезать белые и чёрные поля"));
    autoCropAction_->setCheckable(true);
    autoCropAction_->setChecked(autoCropEnabled_);
    connect(autoCropAction_, &QAction::toggled, this, [this](bool checked) { setAutoCropEnabled(checked); });
    viewMenu_->addSeparator();
    viewMenu_->addAction(QStringLiteral("Одиночная страница"), [this]() { setReaderMode(ReaderMode::SinglePage); });
    viewMenu_->addAction(QStringLiteral("Разворот (справа налево)"),
                         [this]() { setReaderMode(ReaderMode::TwoPageRtl); });
    viewMenu_->addAction(QStringLiteral("Вертикальная лента (Вебтун)"),
                         [this]() { setReaderMode(ReaderMode::WebtoonStrip); });
    btnViewMenu_->setMenu(viewMenu_);

    btnZoomReset_ = makeButton(
        QStringLiteral("100%"),
        [this]() { resetZoom(); },
        {},
        QStringLiteral("flat"),
        QStringLiteral("Сбросить масштаб (Ctrl+0); Ctrl+колесо меняет масштаб"),
        topBar_);

    btnFavorite_ = makeButton(
        QStringLiteral("☆ В избранное"),
        [this]() { toggleFavorite(); },
        {},
        QStringLiteral("flat"),
        QStringLiteral("Добавить работу в избранное или убрать из избранного"),
        topBar_);
    btnBookmark_ = makeButton(
        QStringLiteral("Закладка"),
        [this]() { toggleBookmarkOnCurrentPage(); },
        QStringLiteral("book"),
        QStringLiteral("flat"),
        QStringLiteral("Поставить или снять закладку на текущей странице (B)"),
        topBar_);
    btnBookmarksList_ = makeButton(
        QStringLiteral("Закладки (0)"),
        [this]() { showBookmarksMenu(); },
        {},
        QStringLiteral("flat"),
        QStringLiteral("Перейти к сохранённым закладкам"),
        topBar_);
    btnBookmarksList_->hide();

    btnFullscreen_ = makeButton(
        QStringLiteral("Во весь экран"),
        [this]() { toggleFullscreen(); },
        QStringLiteral("fullscreen"),
        QStringLiteral("flat"),
        QStringLiteral("Открыть / выйти из полноэкранного режима (F11, F или двойной клик)"),
        topBar_);
    btnHideBars_ = makeButton(
        QStringLiteral("Скрыть панели"),
        [this]() { toggleChrome(); },
        {},
        QStringLiteral("flat"),
        QStringLiteral("Скрыть или вернуть верхнюю и нижнюю панели (H)"),
        topBar_);

    topRow->addWidget(header_, 1);
    topRow->addWidget(chapterCombo_);
    topRow->addWidget(slideBadge_);
    topRow->addWidget(counter_);
    topRow->addWidget(modeCombo_);
    topRow->addWidget(coverSoloCheck_);
    topRow->addWidget(btnViewMenu_);
    topRow->addWidget(btnZoomReset_);
    topRow->addWidget(btnFavorite_);
    topRow->addWidget(btnBookmark_);
    topRow->addWidget(btnBookmarksList_);
    topRow->addWidget(btnFullscreen_);
    topRow->addWidget(btnHideBars_);
    rootLayout_->addWidget(topBar_);

    // --- Stacked Reading Area: Page 0 = Single/RTL Canvas, Page 1 = Webtoon Vertical Strip ---
    viewStack_ = new QStackedWidget(this);

    canvasScroll_ = new QScrollArea(viewStack_);
    canvasScroll_->setFrameShape(QFrame::NoFrame);
    canvasScroll_->setAlignment(Qt::AlignCenter);
    canvasScroll_->setWidgetResizable(true);
    canvasScroll_->setStyleSheet(QStringLiteral("QScrollArea { background: #0d0f15; border: none; }"));
    canvasScroll_->viewport()->installEventFilter(this);

    viewMenu_->addSeparator();
    auto* select = viewMenu_->addAction("Перевести выделенную реплику (T)");
    select->setCheckable(true);
    select->setEnabled(store_ && !store_->isClosed() && !item_.pages.empty() && !item_.offline);
    auto* fullPageTranslate = viewMenu_->addAction(QStringLiteral("Перевести страницу целиком…"));
    fullPageTranslate->setEnabled(store_ && !store_->isClosed() && !item_.pages.empty() && !item_.offline);
    connect(fullPageTranslate, &QAction::triggered, this, [this]() {
        if (!closing_ && store_ && !store_->isClosed()) {
            showFullPageTranslateDialog(this, store_, item_, index_);
        }
    });
    connect(select, &QAction::toggled, this, [this](bool active) {
        if (active) {
            if (slideshowActive_) stopSlideshow(false);
            QToolTip::showText(viewStack_->mapToGlobal(QPoint(20, 20)),
                               "Обведите реплику левой кнопкой мыши. Esc — отменить.", viewStack_);
        } else QToolTip::hideText();
    });
    canvas_ = new PageSurface(canvasScroll_, select);
    canvas_->setObjectName(QStringLiteral("picture"));
    canvas_->setAlignment(Qt::AlignCenter);
    canvas_->setMinimumSize(400, 360);
    canvas_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    canvas_->setFocusPolicy(Qt::StrongFocus);
    canvas_->setContextMenuPolicy(Qt::CustomContextMenu);
    canvas_->installEventFilter(this);
    connect(canvas_, &QWidget::customContextMenuRequested, this, &PageViewer::showCanvasContextMenu);
    canvasScroll_->setWidget(canvas_);
    viewStack_->addWidget(canvasScroll_);

    webtoonScroll_ = new QScrollArea(viewStack_);
    webtoonScroll_->setFrameShape(QFrame::NoFrame);
    webtoonScroll_->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
    webtoonScroll_->setWidgetResizable(true);
    webtoonScroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    webtoonScroll_->setStyleSheet(QStringLiteral("QScrollArea { background: #0d0f15; border: none; }"));
    webtoonContainer_ = new QWidget(webtoonScroll_);
    webtoonContainer_->setStyleSheet(QStringLiteral("background: #0d0f15;"));
    webtoonLayout_ = new QVBoxLayout(webtoonContainer_);
    webtoonLayout_->setContentsMargins(12, 8, 12, 16);
    webtoonLayout_->setSpacing(4);
    webtoonLayout_->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
    webtoonScroll_->setWidget(webtoonContainer_);
    connect(webtoonScroll_->verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int) {
        if (!webtoonUpdatingScroll_ && readerMode_ == ReaderMode::WebtoonStrip) {
            updateWebtoonVisiblePages();
        }
    });
    viewStack_->addWidget(webtoonScroll_);
    viewStack_->setCurrentIndex(readerMode_ == ReaderMode::WebtoonStrip ? 1 : 0);

    rootLayout_->addWidget(viewStack_, 1);

    // --- Next Chapter Banner (visible automatically on the last page when a next chapter exists) ---
    nextChapterBanner_ = new QFrame(this);
    nextChapterBanner_->setObjectName(QStringLiteral("card"));
    auto* nextRow = new QHBoxLayout(nextChapterBanner_);
    nextRow->setContentsMargins(14, 8, 14, 8);
    nextRow->setSpacing(10);
    nextChapterLabel_ = makeLabel(QStringLiteral("Конец главы"), QStringLiteral("section"), false, nextChapterBanner_);
    btnNextChapter_ = makeButton(
        QStringLiteral("Следующая глава"),
        [this]() { openNextChapter(); },
        QStringLiteral("right"),
        QStringLiteral("primary"),
        QStringLiteral("Перейти к следующей главе с учётом порядка и пропусков"),
        nextChapterBanner_);
    nextRow->addWidget(nextChapterLabel_, 1);
    nextRow->addWidget(btnNextChapter_);
    nextChapterBanner_->hide();
    rootLayout_->addWidget(nextChapterBanner_);

    // --- Bottom Bar (filename hint + navigation + slideshow controls) ---
    bottomBar_ = new QWidget(this);
    auto* bottomL = new QVBoxLayout(bottomBar_);
    bottomL->setContentsMargins(0, 0, 0, 0);
    bottomL->setSpacing(8);

    fileHint_ = makeLabel({}, QStringLiteral("tiny"), false, bottomBar_);
    fileHint_->setAlignment(Qt::AlignCenter);
    bottomL->addWidget(fileHint_);

    auto* navRow = new QHBoxLayout();
    navRow->setSpacing(8);
    btnFirst_ = makeButton(QStringLiteral("Первая"), [this]() { go(0); }, {}, QStringLiteral("flat"),
                           QStringLiteral("Первая страница (Home)"), bottomBar_);
    btnPrev_ = makeButton(QStringLiteral("Назад"), [this]() { step(-1); }, QStringLiteral("left"), {},
                          QStringLiteral("Предыдущая страница (← / A / Page Up)"), bottomBar_);
    btnNext_ = makeButton(QStringLiteral("Вперёд"), [this]() { step(1); }, QStringLiteral("right"),
                          QStringLiteral("primary"), QStringLiteral("Следующая страница (→ / D / Пробел / Page Down)"),
                          bottomBar_);
    btnLast_ = makeButton(QStringLiteral("Последняя"), [this]() { go(std::max(0, pageCount() - 1)); },
                          {}, QStringLiteral("flat"), QStringLiteral("Последняя страница (End)"), bottomBar_);

    btnSlideshow_ = makeButton(
        QStringLiteral("Слайд-шоу"),
        [this]() { toggleSlideshow(); },
        QStringLiteral("play"),
        {},
        QStringLiteral("Запустить или поставить на паузу слайд-шоу (S)"),
        bottomBar_);
    btnSlideshow_->setEnabled(pageCount() >= 2);

    delayPreset_ = new QComboBox(bottomBar_);
    for (int sec : kSlideshowPresets) {
        delayPreset_->addItem(QStringLiteral("%1 сек").arg(sec), sec);
    }
    delayPreset_->addItem(QStringLiteral("Своё время…"), QStringLiteral("custom"));

    delaySpin_ = new QSpinBox(bottomBar_);
    delaySpin_->setRange(kSlideshowMinSec, kSlideshowMaxSec);
    delaySpin_->setSuffix(QStringLiteral(" сек"));
    delaySpin_->setFixedWidth(88);

    loopCheck_ = new QCheckBox(QStringLiteral("По кругу"), bottomBar_);
    loopCheck_->setChecked(initialLoop);

    if (isPresetDelay(initialDelay)) {
        delayPreset_->setCurrentIndex(delayPreset_->findData(initialDelay));
        delaySpin_->setValue(initialDelay);
        delaySpin_->hide();
    } else {
        delayPreset_->setCurrentIndex(delayPreset_->findData(QStringLiteral("custom")));
        delaySpin_->setValue(initialDelay);
        delaySpin_->show();
    }

    connect(delayPreset_, &QComboBox::currentIndexChanged, this, [this](int) {
        const QVariant presetData = delayPreset_->currentData();
        if (presetData.toString() == QLatin1String("custom")) {
            delaySpin_->show();
            delaySpin_->setFocus();
            delaySpin_->selectAll();
        } else {
            delaySpin_->blockSignals(true);
            delaySpin_->setValue(presetData.toInt());
            delaySpin_->blockSignals(false);
            delaySpin_->hide();
            canvas_->setFocus();
        }
        applyDelayChange();
    });
    connect(delaySpin_, &QSpinBox::valueChanged, this, [this](int) { applyDelayChange(); });
    connect(delaySpin_, &QAbstractSpinBox::editingFinished, this, [this]() { canvas_->setFocus(); });
    connect(loopCheck_, &QCheckBox::toggled, this, [this](bool) { savePrefs(); });

    for (QWidget* ctrl : std::initializer_list<QWidget*>{
             coverSoloCheck_, btnViewMenu_, btnZoomReset_, btnFavorite_, btnBookmark_, btnBookmarksList_,
             btnNextChapter_, btnFullscreen_, btnHideBars_, btnFirst_, btnPrev_, btnNext_, btnLast_,
             btnSlideshow_, loopCheck_}) {
        ctrl->setFocusPolicy(Qt::NoFocus);
    }

    navRow->addWidget(btnFirst_);
    navRow->addWidget(btnPrev_);
    navRow->addWidget(btnNext_);
    navRow->addWidget(btnLast_);
    navRow->addStretch(1);
    navRow->addWidget(btnSlideshow_);
    navRow->addWidget(delayPreset_);
    navRow->addWidget(delaySpin_);
    navRow->addWidget(loopCheck_);
    bottomL->addLayout(navRow);
    rootLayout_->addWidget(bottomBar_);

    // Window-scoped shortcuts (matches Python viewer.py: PageUp/PageDown, F11, F, S, H)
    auto bindShortcut = [this](Qt::Key k, std::function<void()> fn) {
        auto* sc = new QShortcut(QKeySequence(k), this);
        sc->setContext(Qt::WindowShortcut);
        connect(sc, &QShortcut::activated, this, [fn = std::move(fn)]() { fn(); });
    };
    bindShortcut(Qt::Key_PageUp, [this]() { step(-1); });
    bindShortcut(Qt::Key_PageDown, [this]() { step(1); });
    bindShortcut(Qt::Key_F11, [this]() { toggleFullscreen(); });
    bindShortcut(Qt::Key_F, [this]() { toggleFullscreen(); });
    bindShortcut(Qt::Key_S, [this]() { toggleSlideshow(); });
    bindShortcut(Qt::Key_H, [this]() { toggleChrome(); });
    bindShortcut(Qt::Key_B, [this]() { toggleBookmarkOnCurrentPage(); });
    bindShortcut(Qt::Key_T, [select]() { select->trigger(); });

    session_ = std::make_unique<ReaderSession>(item_, ReaderSession::kDefaultMaxCacheBytes,
                                               ReaderSession::kDefaultMaxCacheEntries, this);
    connect(session_.get(), &ReaderSession::pageReady, this,
            [this](const LoadedPageFrame& frame) { deliverFrame(frame); });

    canvas_->setFocus();
    renderCurrentPage(false);
}

PageViewer::~PageViewer() {
    closing_ = true;
    ++renderGeneration_;
    if (slideTimer_) {
        slideTimer_->stop();
    }
    if (session_) {
        session_->advanceMinGeneration(renderGeneration_);
        session_->shutdown();
    }
}

void PageViewer::savePrefs() {
    if (store_ == nullptr || store_->isClosed()) {
        return;
    }
    try {
        core::JsonObject obj;
        obj.insert(QStringLiteral("slideshow_sec"), core::JsonValue(static_cast<qint64>(slideshowDelaySeconds())));
        obj.insert(QStringLiteral("slideshow_loop"), core::JsonValue(loopCheck_->isChecked()));
        QString modeStr = QStringLiteral("single_page");
        if (readerMode_ == ReaderMode::TwoPageRtl) {
            modeStr = QStringLiteral("two_page_rtl");
        } else if (readerMode_ == ReaderMode::WebtoonStrip) {
            modeStr = QStringLiteral("webtoon_strip");
        }
        obj.insert(QStringLiteral("reader_mode"), core::JsonValue(modeStr));
        obj.insert(QStringLiteral("cover_solo"), core::JsonValue(coverSolo_));
        obj.insert(QStringLiteral("auto_crop"), core::JsonValue(autoCropEnabled_));
        store_->set(QStringLiteral("viewer_prefs"), core::JsonValue(std::move(obj)));
    } catch (...) {
    }
}

int PageViewer::slideshowDelaySeconds() const {
    const QVariant presetData = delayPreset_->currentData();
    if (presetData.typeId() == QMetaType::Int) {
        return std::clamp(presetData.toInt(), kSlideshowMinSec, kSlideshowMaxSec);
    }
    return std::clamp(delaySpin_->value(), kSlideshowMinSec, kSlideshowMaxSec);
}

void PageViewer::setSlideshowDelaySeconds(int seconds) {
    const int sec = std::clamp(seconds, kSlideshowMinSec, kSlideshowMaxSec);
    delayPreset_->blockSignals(true);
    delaySpin_->blockSignals(true);
    const int idx = delayPreset_->findData(sec);
    if (idx >= 0) {
        delayPreset_->setCurrentIndex(idx);
        delaySpin_->setValue(sec);
        delaySpin_->hide();
    } else {
        delayPreset_->setCurrentIndex(delayPreset_->findData(QStringLiteral("custom")));
        delaySpin_->setValue(sec);
        delaySpin_->show();
    }
    delayPreset_->blockSignals(false);
    delaySpin_->blockSignals(false);
    applyDelayChange();
}

void PageViewer::applyDelayChange() {
    savePrefs();
    if (slideshowActive_) {
        const int sec = slideshowDelaySeconds();
        slideTimer_->start(sec * 1000);
        slideBadge_->setText(QStringLiteral("Слайд-шоу · %1 сек").arg(sec));
    }
}

void PageViewer::startSlideshow() {
    if (pageCount() < 2) {
        return;
    }
    const int sec = slideshowDelaySeconds();
    slideshowActive_ = true;
    slideTimer_->start(sec * 1000);
    btnSlideshow_->setText(QStringLiteral("Пауза"));
    btnSlideshow_->setIcon(svgIcon(QStringLiteral("pause"), QStringLiteral("#c4cbe0")));
    slideBadge_->setText(QStringLiteral("Слайд-шоу · %1 сек").arg(sec));
    slideBadge_->show();
}

void PageViewer::stopSlideshow(bool finished) {
    slideshowActive_ = false;
    slideTimer_->stop();
    btnSlideshow_->setText(QStringLiteral("Слайд-шоу"));
    btnSlideshow_->setIcon(svgIcon(QStringLiteral("play"), QStringLiteral("#c4cbe0")));
    if (finished) {
        slideBadge_->setText(QStringLiteral("Слайд-шоу завершено"));
        slideBadge_->show();
    } else {
        slideBadge_->hide();
    }
}

void PageViewer::toggleSlideshow() {
    if (slideshowActive_) {
        stopSlideshow(false);
    } else {
        startSlideshow();
    }
}

void PageViewer::onSlideshowTick() {
    if (!slideshowActive_ || item_.pages.empty()) {
        stopSlideshow(false);
        return;
    }
    if (index_ >= pageCount() - 1) {
        if (loopCheck_->isChecked()) {
            index_ = 0;
            renderCurrentPage(false);
        } else {
            stopSlideshow(true);
        }
        return;
    }
    ++index_;
    renderCurrentPage(false);
}

void PageViewer::toggleFullscreen() {
    if (isFullScreen()) {
        showNormal();
    } else {
        showFullScreen();
    }
    syncFullscreenUi();
    applyScaledPixmap();
}

void PageViewer::syncFullscreenUi() {
    const bool fs = isFullScreen();
    if (fs) {
        rootLayout_->setContentsMargins(6, 6, 6, 6);
        rootLayout_->setSpacing(6);
        btnFullscreen_->setText(QStringLiteral("Обычное окно"));
        btnFullscreen_->setIcon(svgIcon(QStringLiteral("exit_fullscreen"), QStringLiteral("#c4cbe0")));
    } else {
        rootLayout_->setContentsMargins(18, 14, 18, 14);
        rootLayout_->setSpacing(10);
        btnFullscreen_->setText(QStringLiteral("Во весь экран"));
        btnFullscreen_->setIcon(svgIcon(QStringLiteral("fullscreen"), QStringLiteral("#c4cbe0")));
    }
}

void PageViewer::toggleChrome() {
    chromeHidden_ = !chromeHidden_;
    topBar_->setVisible(!chromeHidden_);
    bottomBar_->setVisible(!chromeHidden_);
    syncReadingStateUi();
    applyScaledPixmap();
}

void PageViewer::showCanvasContextMenu(const QPoint& pos) {
    QMenu menu(this);
    menu.addAction(static_cast<PageSurface*>(canvas_)->select);
    menu.addAction(svgIcon(QStringLiteral("right")), QStringLiteral("Следующая страница (Page Down / →)"),
                   [this]() { step(1); });
    menu.addAction(svgIcon(QStringLiteral("left")), QStringLiteral("Предыдущая страница (Page Up / ←)"),
                   [this]() { step(-1); });
    menu.addSeparator();
    if (slideshowActive_) {
        menu.addAction(svgIcon(QStringLiteral("pause")), QStringLiteral("Пауза слайд-шоу (S)"),
                       [this]() { stopSlideshow(false); });
    } else if (pageCount() >= 2) {
        menu.addAction(svgIcon(QStringLiteral("play")),
                       QStringLiteral("Запустить слайд-шоу (%1 сек)").arg(slideshowDelaySeconds()),
                       [this]() { startSlideshow(); });
    }
    menu.addAction(
        svgIcon(isFullScreen() ? QStringLiteral("exit_fullscreen") : QStringLiteral("fullscreen")),
        isFullScreen() ? QStringLiteral("Выйти из полноэкранного режима (Esc / F11)")
                       : QStringLiteral("Во весь экран (F11)"),
        [this]() { toggleFullscreen(); });
    menu.addAction(chromeHidden_ ? QStringLiteral("Показать панели (H)") : QStringLiteral("Скрыть панели (H)"),
                   [this]() { toggleChrome(); });
    menu.addSeparator();
    QAction* cropAct = menu.addAction(QStringLiteral("Обрезать белые и чёрные поля"));
    cropAct->setCheckable(true);
    cropAct->setChecked(autoCropEnabled_);
    connect(cropAct, &QAction::toggled, this, [this](bool checked) { setAutoCropEnabled(checked); });
    menu.exec(canvas_->mapToGlobal(pos));
}

bool PageViewer::eventFilter(QObject* watched, QEvent* event) {
    if (auto* surface = dynamic_cast<PageSurface*>(watched); surface && event &&
        surface->handleSelection(event, [this](int page, const QRect& region) {
            if (!closing_ && store_ && !store_->isClosed()) showRegionDialog(this, store_, item_, page, region);
        })) return true;
    const bool isCanvasTarget =
        (watched == canvas_) || (canvasScroll_ != nullptr && watched == canvasScroll_->viewport());
    if (isCanvasTarget && event != nullptr) {
        if (event->type() == QEvent::MouseButtonDblClick) {
            auto* me = static_cast<QMouseEvent*>(event);
            if (me->button() == Qt::LeftButton) {
                toggleFullscreen();
                return true;
            }
        }
        if (event->type() == QEvent::Wheel) {
            auto* we = static_cast<QWheelEvent*>(event);
            const int dy = we->angleDelta().y();
            if ((we->modifiers() & Qt::ControlModifier) != 0) {
                if (dy > 0) {
                    adjustZoom(kZoomStep);
                } else if (dy < 0) {
                    adjustZoom(-kZoomStep);
                }
                we->accept();
                return true;
            }
            // When zoomed in on single page and vertical scrollbar is active, allow scrolling the page
            if (zoomFactor_ > 1.01 && canvasScroll_ != nullptr &&
                canvasScroll_->verticalScrollBar()->maximum() > 0) {
                return false;
            }
            if (dy > 0) {
                step(-1);
                return true;
            }
            if (dy < 0) {
                step(1);
                return true;
            }
        }
    }
    return QDialog::eventFilter(watched, event);
}

void PageViewer::keyPressEvent(QKeyEvent* event) {
    if (event == nullptr) {
        return;
    }
    const int k = event->key();
    auto* select = static_cast<PageSurface*>(canvas_)->select;
    if (k == Qt::Key_T && !event->modifiers() && !event->isAutoRepeat()) {
        select->trigger();
        event->accept();
        return;
    }
    if (k == Qt::Key_Escape) {
        if (select->isChecked()) {
            select->setChecked(false);
            event->accept();
            return;
        }
        if (chromeHidden_) {
            toggleChrome();
            event->accept();
            return;
        }
        if (isFullScreen()) {
            toggleFullscreen();
            event->accept();
            return;
        }
        QDialog::keyPressEvent(event);
        return;
    }
    if (delaySpin_ != nullptr && delaySpin_->hasFocus()) {
        QDialog::keyPressEvent(event);
        return;
    }
    if ((event->modifiers() & Qt::ControlModifier) != 0) {
        if (k == Qt::Key_Plus || k == Qt::Key_Equal) {
            adjustZoom(kZoomStep);
            event->accept();
            return;
        }
        if (k == Qt::Key_Minus) {
            adjustZoom(-kZoomStep);
            event->accept();
            return;
        }
        if (k == Qt::Key_0) {
            resetZoom();
            event->accept();
            return;
        }
    }
    switch (k) {
        case Qt::Key_Right:
        case Qt::Key_PageDown:
        case Qt::Key_Down:
        case Qt::Key_D:
        case Qt::Key_Space:
            step(1);
            event->accept();
            return;
        case Qt::Key_Left:
        case Qt::Key_PageUp:
        case Qt::Key_Up:
        case Qt::Key_A:
        case Qt::Key_Backspace:
            step(-1);
            event->accept();
            return;
        case Qt::Key_Home:
            go(0);
            event->accept();
            return;
        case Qt::Key_End:
            go(std::max(0, pageCount() - 1));
            event->accept();
            return;
        case Qt::Key_F11:
        case Qt::Key_F:
            toggleFullscreen();
            event->accept();
            return;
        case Qt::Key_H:
            toggleChrome();
            event->accept();
            return;
        case Qt::Key_S:
            toggleSlideshow();
            event->accept();
            return;
        case Qt::Key_B:
            toggleBookmarkOnCurrentPage();
            event->accept();
            return;
        default:
            break;
    }
    QDialog::keyPressEvent(event);
}

void PageViewer::changeEvent(QEvent* event) {
    QDialog::changeEvent(event);
    if (event != nullptr && event->type() == QEvent::WindowStateChange) {
        syncFullscreenUi();
        applyScaledPixmap();
    }
}

int PageViewer::currentDecodeSide() const {
    const int side = std::max(canvas_ ? canvas_->width() : 960, canvas_ ? canvas_->height() : 780);
    if (side <= 960) return 1600;
    if (side <= 1440) return 2200;
    return 2800;
}

void PageViewer::go(int pageIndex) {
    if (item_.pages.empty()) {
        return;
    }
    index_ = std::clamp(pageIndex, 0, pageCount() - 1);
    if (slideshowActive_) {
        slideTimer_->start(slideshowDelaySeconds() * 1000);
    }
    renderCurrentPage(false);
}

void PageViewer::step(int delta) {
    if (item_.pages.empty()) {
        return;
    }
    if (readerMode_ == ReaderMode::TwoPageRtl) {
        const auto spreads = computeSpreads();
        if (!spreads.empty()) {
            const int nSpreads = static_cast<int>(spreads.size());
            const int curSp = findSpreadIndexForPage(spreads, index_);
            const int nextSp = ((curSp + delta) % nSpreads + nSpreads) % nSpreads;
            index_ = spreads[static_cast<std::size_t>(nextSp)].rightPage;
            if (slideshowActive_) {
                slideTimer_->start(slideshowDelaySeconds() * 1000);
            }
            renderCurrentPage(false);
            return;
        }
    }
    const int n = pageCount();
    index_ = ((index_ + delta) % n + n) % n;
    if (slideshowActive_) {
        slideTimer_->start(slideshowDelaySeconds() * 1000);
    }
    renderCurrentPage(false);
}

QSize PageViewer::probePageSize(int pageIndex) {
    if (pageIndex < 0 || pageIndex >= pageCount()) {
        return {};
    }
    if (pageSizeCache_.contains(pageIndex)) {
        return pageSizeCache_.value(pageIndex);
    }

    QSize sz;
    const QByteArray bytes = core::readPageBytes(
        item_.path, item_.pages[static_cast<std::size_t>(pageIndex)].name, item_.isArchive);
    if (!bytes.isEmpty()) {
        QBuffer buf;
        buf.setData(bytes);
        buf.open(QIODevice::ReadOnly);
        QImageReader reader(&buf);
        reader.setAutoTransform(true);
        sz = reader.size();
        if (sz.isValid()) {
            const auto t = reader.transformation();
            if (t == QImageIOHandler::TransformationRotate90 ||
                t == QImageIOHandler::TransformationRotate270 ||
                t == QImageIOHandler::TransformationFlipAndRotate90 ||
                t == QImageIOHandler::TransformationMirrorAndRotate90) {
                sz.transpose();
            }
        }
    }
    pageSizeCache_.insert(pageIndex, sz);
    return sz;
}

bool PageViewer::isPageWide(int pageIndex) {
    if (pageIndex < 0 || pageIndex >= pageCount()) {
        return false;
    }
    if (widePageCache_.contains(pageIndex)) {
        return widePageCache_.value(pageIndex);
    }
    const QSize sz = probePageSize(pageIndex);
    const bool wide = (sz.isValid() && sz.height() > 0 &&
                       static_cast<double>(sz.width()) > static_cast<double>(sz.height()) * kWideAspectThreshold);
    widePageCache_.insert(pageIndex, wide);
    return wide;
}

QImage PageViewer::maybeCrop(const QImage& img) const {
    return autoCropEnabled_ ? applyBorderCrop(img) : img;
}

std::vector<SpreadPair> PageViewer::computeSpreads() {
    return buildRtlSpreads(pageCount(), coverSolo_, [this](int p) { return isPageWide(p); });
}

SpreadPair PageViewer::currentSpread() {
    if (item_.pages.empty()) {
        return SpreadPair{-1, -1};
    }
    if (readerMode_ != ReaderMode::TwoPageRtl) {
        return SpreadPair{index_, -1};
    }
    const auto spreads = computeSpreads();
    if (spreads.empty()) {
        return SpreadPair{index_, -1};
    }
    const int spIdx = findSpreadIndexForPage(spreads, index_);
    return spreads[static_cast<std::size_t>(spIdx)];
}

void PageViewer::setReaderMode(ReaderMode mode) {
    if (readerMode_ == mode) {
        return;
    }
    // Preserve exact current page index_ when switching modes!
    const int savedPage = index_;
    if (readerMode_ == ReaderMode::WebtoonStrip) {
        clearWebtoonLoadedPixmaps();
    }
    readerMode_ = mode;
    if (modeCombo_ != nullptr) {
        modeCombo_->blockSignals(true);
        const int idx = modeCombo_->findData(static_cast<int>(readerMode_));
        if (idx >= 0) modeCombo_->setCurrentIndex(idx);
        modeCombo_->blockSignals(false);
    }
    if (coverSoloCheck_ != nullptr) {
        coverSoloCheck_->setVisible(readerMode_ == ReaderMode::TwoPageRtl);
    }
    if (viewStack_ != nullptr) {
        viewStack_->setCurrentIndex(readerMode_ == ReaderMode::WebtoonStrip ? 1 : 0);
    }
    index_ = item_.pages.empty() ? 0 : std::clamp(savedPage, 0, pageCount() - 1);
    savePrefs();
    renderCurrentPage(false);
}

void PageViewer::setAutoCropEnabled(bool enabled) {
    if (autoCropEnabled_ == enabled) {
        return;
    }
    autoCropEnabled_ = enabled;
    syncViewMenuUi();
    savePrefs();
    if (readerMode_ == ReaderMode::WebtoonStrip) {
        clearWebtoonLoadedPixmaps();
        updateWebtoonVisiblePages();
    } else {
        renderCurrentPage(false);
    }
}

void PageViewer::syncViewMenuUi() {
    if (autoCropAction_ != nullptr) {
        autoCropAction_->blockSignals(true);
        autoCropAction_->setChecked(autoCropEnabled_);
        autoCropAction_->blockSignals(false);
    }
}

void PageViewer::setCoverSolo(bool solo) {
    if (coverSolo_ == solo) {
        return;
    }
    coverSolo_ = solo;
    if (coverSoloCheck_ != nullptr) {
        coverSoloCheck_->blockSignals(true);
        coverSoloCheck_->setChecked(coverSolo_);
        coverSoloCheck_->blockSignals(false);
    }
    savePrefs();
    if (readerMode_ == ReaderMode::TwoPageRtl) {
        renderCurrentPage(false);
    }
}

void PageViewer::setZoomFactor(double factor) {
    const double clamped = std::clamp(factor, kZoomMin, kZoomMax);
    if (std::abs(clamped - zoomFactor_) < 0.001) {
        return;
    }
    zoomFactor_ = clamped;
    syncZoomUi();
    applyScaledPixmap();
}

void PageViewer::adjustZoom(double delta) {
    setZoomFactor(zoomFactor_ + delta);
}

void PageViewer::resetZoom() {
    setZoomFactor(1.0);
}

void PageViewer::syncZoomUi() {
    if (btnZoomReset_ != nullptr) {
        btnZoomReset_->setText(QStringLiteral("%1%").arg(static_cast<int>(std::lround(zoomFactor_ * 100.0))));
    }
}

void PageViewer::reloadCurrentPage() {
    renderCurrentPage(false);
}

void PageViewer::renderCurrentPage(bool asyncLoad) {
    static_cast<PageSurface*>(canvas_)->areas.clear();
    ++renderGeneration_;
    if (session_) {
        session_->advanceMinGeneration(renderGeneration_);
    }

    if (item_.pages.empty()) {
        counter_->setText(QStringLiteral("0 / 0"));
        fileHint_->setText({});
        canvas_->setPixmap({});
        canvas_->setText(QStringLiteral("В работе нет страниц"));
        lastFrameOk_ = false;
        lastErrorText_ = QStringLiteral("В работе нет страниц");
        return;
    }

    if (readerMode_ == ReaderMode::WebtoonStrip) {
        if (viewStack_ != nullptr) viewStack_->setCurrentIndex(1);
        ensureWebtoonBuilt();
        scrollWebtoonToPage(index_);
        return;
    }

    if (viewStack_ != nullptr) viewStack_->setCurrentIndex(0);

    if (readerMode_ == ReaderMode::TwoPageRtl) {
        renderSpreadPage();
        return;
    }

    const int n = pageCount();
    counter_->setText(QStringLiteral("%1 / %2").arg(index_ + 1).arg(n));
    fileHint_->setText(
        QStringLiteral("%1  ·  ← / → / Page Up / Page Down / колёсико  ·  Ctrl+колесо — масштаб  ·  B — закладка")
            .arg(item_.pages[static_cast<std::size_t>(index_)].name));

    persistReadingPosition();
    syncReadingStateUi();

    const int decodeSide = currentDecodeSide();
    if (asyncLoad) {
        session_->requestPageAsync(index_, decodeSide, renderGeneration_);
    } else {
        const LoadedPageFrame frame = session_->loadPageSync(index_, decodeSide, renderGeneration_);
        deliverFrame(frame);
    }
    session_->prefetchNeighbors(index_, decodeSide, renderGeneration_, 2);
}

void PageViewer::renderSpreadPage() {
    const int n = pageCount();
    const SpreadPair sp = currentSpread();
    const int decodeSide = currentDecodeSide();

    if (!sp.isTwoPage()) {
        counter_->setText(QStringLiteral("%1 / %2").arg(sp.rightPage + 1).arg(n));
        fileHint_->setText(
            QStringLiteral("%1  ·  Разворот (RTL)  ·  ← / → — перелистать  ·  B — закладка")
                .arg(item_.pages[static_cast<std::size_t>(sp.rightPage)].name));
        persistReadingPosition();
        syncReadingStateUi();
        const LoadedPageFrame frame = session_->loadPageSync(sp.rightPage, decodeSide, renderGeneration_);
        if (frame.ok && !frame.image.isNull()) {
            lastFrameOk_ = true;
            lastErrorText_.clear();
            displayedImage_ = static_cast<PageSurface*>(canvas_)->beginFrame(frame, autoCropEnabled_);
            displayedOriginalSize_ = frame.originalSize;
            applyScaledPixmap();
        } else {
            lastFrameOk_ = false;
            lastErrorText_ = frame.error.isEmpty() ? QStringLiteral("Ошибка чтения изображения") : frame.error;
            displayedImage_ = {};
            canvas_->setPixmap({});
            canvas_->setText(QStringLiteral("Не удалось открыть страницу: %1").arg(lastErrorText_));
        }
        session_->prefetchNeighbors(sp.rightPage, decodeSide, renderGeneration_, 2);
        return;
    }

    // Two-page RTL composite: leftPage (p+1) on the LEFT, rightPage (p) on the RIGHT
    counter_->setText(QStringLiteral("%1–%2 / %3").arg(sp.rightPage + 1).arg(sp.leftPage + 1).arg(n));
    fileHint_->setText(
        QStringLiteral("← %1  |  %2 →  ·  Разворот справа налево (RTL)")
            .arg(item_.pages[static_cast<std::size_t>(sp.leftPage)].name,
                 item_.pages[static_cast<std::size_t>(sp.rightPage)].name));

    persistReadingPosition();
    syncReadingStateUi();

    const LoadedPageFrame rightFrame = session_->loadPageSync(sp.rightPage, decodeSide, renderGeneration_);
    const LoadedPageFrame leftFrame = session_->loadPageSync(sp.leftPage, decodeSide, renderGeneration_);
    if (!rightFrame.ok || rightFrame.image.isNull() || !leftFrame.ok || leftFrame.image.isNull()) {
        lastFrameOk_ = false;
        lastErrorText_ = !rightFrame.ok ? rightFrame.error : leftFrame.error;
        displayedImage_ = {};
        canvas_->setPixmap({});
        canvas_->setText(QStringLiteral("Не удалось открыть разворот: %1").arg(lastErrorText_));
        return;
    }

    auto* surface = static_cast<PageSurface*>(canvas_);
    const QImage leftImg = surface->beginFrame(leftFrame, autoCropEnabled_);
    const QImage rightImg = surface->beginFrame(rightFrame, autoCropEnabled_, true);
    const int targetH = std::max(rightImg.height(), leftImg.height());
    const QImage leftScaled = (leftImg.height() == targetH)
                                  ? leftImg
                                  : leftImg.scaledToHeight(targetH, Qt::SmoothTransformation);
    const QImage rightScaled = (rightImg.height() == targetH)
                                   ? rightImg
                                   : rightImg.scaledToHeight(targetH, Qt::SmoothTransformation);

    constexpr int kGutter = 6;
    QImage combined(leftScaled.width() + kGutter + rightScaled.width(), targetH, QImage::Format_RGB32);
    surface->composite = combined.size();
    surface->areas[0].inComposite = leftScaled.rect();
    surface->areas[1].inComposite = rightScaled.rect().translated(leftScaled.width() + kGutter, 0);
    combined.fill(QColor(QStringLiteral("#0d0f15")));
    QPainter painter(&combined);
    painter.drawImage(0, 0, leftScaled);
    painter.drawImage(leftScaled.width() + kGutter, 0, rightScaled);
    painter.end();

    lastFrameOk_ = true;
    lastErrorText_.clear();
    displayedImage_ = std::move(combined);
    displayedOriginalSize_ = displayedImage_.size();
    applyScaledPixmap();
    session_->prefetchNeighbors(sp.leftPage, decodeSide, renderGeneration_, 2);
}

bool PageViewer::deliverFrame(const LoadedPageFrame& frame) {
    if (closing_ || frame.generation != renderGeneration_ || frame.pageIndex != index_) {
        ++staleFramesIgnored_;
        return false;
    }
    if (!frame.ok || frame.image.isNull()) {
        lastFrameOk_ = false;
        lastErrorText_ = frame.error.isEmpty() ? QStringLiteral("Ошибка чтения изображения") : frame.error;
        displayedImage_ = {};
        displayedOriginalSize_ = {};
        canvas_->setPixmap({});
        canvas_->setText(QStringLiteral("Не удалось открыть страницу: %1").arg(lastErrorText_));
        return true;
    }

    lastFrameOk_ = true;
    lastErrorText_.clear();
    displayedImage_ = static_cast<PageSurface*>(canvas_)->beginFrame(frame, autoCropEnabled_);
    displayedOriginalSize_ = frame.originalSize;
    applyScaledPixmap();
    return true;
}

void PageViewer::ensureWebtoonBuilt() {
    if (webtoonBuilt_ || webtoonLayout_ == nullptr) {
        return;
    }
    webtoonSlots_.clear();
    const int n = pageCount();
    webtoonSlots_.reserve(static_cast<std::size_t>(n));
    const int vpW = webtoonScroll_ ? webtoonScroll_->viewport()->width() : 760;
    const int stripW = std::clamp(vpW - 32, 240, 920);
    webtoonLastWidth_ = stripW;

    for (int i = 0; i < n; ++i) {
        const QSize orig = probePageSize(i);
        const int h = (orig.isValid() && orig.width() > 0)
                          ? std::max(120, static_cast<int>(std::lround(
                                              static_cast<double>(stripW) * orig.height() / orig.width())))
                          : static_cast<int>(std::lround(stripW * 1.4));
        auto* slot = new PageSurface(webtoonContainer_, static_cast<PageSurface*>(canvas_)->select);
        slot->installEventFilter(this);
        slot->setAlignment(Qt::AlignCenter);
        slot->setFixedSize(stripW, h);
        slot->setStyleSheet(QStringLiteral("background: #141720; color: #7e87a3;"));
        slot->setText(QStringLiteral("Страница %1").arg(i + 1));
        webtoonLayout_->addWidget(slot, 0, Qt::AlignHCenter);
        webtoonSlots_.push_back(slot);
    }
    webtoonContainer_->adjustSize();
    webtoonBuilt_ = true;
}

void PageViewer::clearWebtoonLoadedPixmaps() {
    for (int p : webtoonLoadedPages_) {
        if (p >= 0 && static_cast<std::size_t>(p) < webtoonSlots_.size()) {
            webtoonSlots_[static_cast<std::size_t>(p)]->setPixmap({});
            webtoonSlots_[static_cast<std::size_t>(p)]->setText(QStringLiteral("Страница %1").arg(p + 1));
        }
    }
    webtoonLoadedPages_.clear();
}

void PageViewer::scrollWebtoonToPage(int pageIndex) {
    if (item_.pages.empty()) return;
    ensureWebtoonBuilt();
    const int target = std::clamp(pageIndex, 0, pageCount() - 1);
    index_ = target;

    int y = 8;
    for (int i = 0; i < target && i < static_cast<int>(webtoonSlots_.size()); ++i) {
        y += webtoonSlots_[static_cast<std::size_t>(i)]->height() + 4;
    }

    webtoonUpdatingScroll_ = true;
    webtoonContainer_->adjustSize();
    if (webtoonScroll_ != nullptr) {
        webtoonScroll_->verticalScrollBar()->setValue(y);
    }
    webtoonUpdatingScroll_ = false;
    updateWebtoonVisiblePages();
}

void PageViewer::relayoutWebtoonForWidth() {
    if (!webtoonBuilt_ || webtoonSlots_.empty() || webtoonScroll_ == nullptr) {
        return;
    }
    const int vpW = webtoonScroll_->viewport()->width();
    const int stripW = std::clamp(vpW - 32, 240, 920);
    if (std::abs(stripW - webtoonLastWidth_) < 8) {
        return;
    }

    // Capture exact anchor (page index + fractional offset inside that page) BEFORE resizing!
    const int oldScrollY = webtoonScroll_->verticalScrollBar()->value();
    int anchorPage = index_;
    double anchorFrac = 0.0;
    int cursorY = 8;
    for (int i = 0; i < static_cast<int>(webtoonSlots_.size()); ++i) {
        const int h = std::max(1, webtoonSlots_[static_cast<std::size_t>(i)]->height());
        if (oldScrollY <= cursorY + h || i == static_cast<int>(webtoonSlots_.size()) - 1) {
            anchorPage = i;
            anchorFrac = std::clamp(static_cast<double>(oldScrollY - cursorY) / static_cast<double>(h), 0.0, 0.99);
            break;
        }
        cursorY += h + 4;
    }

    webtoonLastWidth_ = stripW;
    webtoonUpdatingScroll_ = true;

    int newScrollY = 8;
    for (int i = 0; i < static_cast<int>(webtoonSlots_.size()); ++i) {
        const QSize orig = probePageSize(i);
        const int newH = (orig.isValid() && orig.width() > 0)
                             ? std::max(120, static_cast<int>(std::lround(
                                                 static_cast<double>(stripW) * orig.height() / orig.width())))
                             : static_cast<int>(std::lround(stripW * 1.4));
        webtoonSlots_[static_cast<std::size_t>(i)]->setFixedSize(stripW, newH);
        if (i < anchorPage) {
            newScrollY += newH + 4;
        } else if (i == anchorPage) {
            newScrollY += static_cast<int>(std::lround(newH * anchorFrac));
        }
    }

    clearWebtoonLoadedPixmaps();
    webtoonContainer_->adjustSize();
    webtoonScroll_->verticalScrollBar()->setValue(newScrollY);
    index_ = anchorPage;
    webtoonUpdatingScroll_ = false;
    updateWebtoonVisiblePages();
}

void PageViewer::updateWebtoonVisiblePages() {
    if (!webtoonBuilt_ || webtoonSlots_.empty() || webtoonScroll_ == nullptr || closing_) {
        return;
    }

    const int n = static_cast<int>(webtoonSlots_.size());
    const int scrollY = webtoonScroll_->verticalScrollBar()->value();
    const int vpH = std::max(240, webtoonScroll_->viewport()->height());
    const int viewTop = scrollY;
    const int viewBottom = scrollY + vpH;

    int firstVis = -1;
    int lastVis = -1;
    int primaryPage = index_;
    const int anchorLine = scrollY + vpH / 4;

    int y = 8;
    for (int i = 0; i < n; ++i) {
        const int h = webtoonSlots_[static_cast<std::size_t>(i)]->height();
        const int top = y;
        const int bot = y + h;
        if (bot >= viewTop && top <= viewBottom) {
            if (firstVis < 0) firstVis = i;
            lastVis = i;
        }
        if (anchorLine >= top && anchorLine <= bot + 4) {
            primaryPage = i;
        }
        y = bot + 4;
    }

    if (firstVis < 0) {
        firstVis = std::clamp(index_, 0, n - 1);
        lastVis = firstVis;
        primaryPage = firstVis;
    }

    constexpr int kNeighborMargin = 2;
    constexpr int kEvictMargin = 4;
    const int loadStart = std::max(0, firstVis - kNeighborMargin);
    const int loadEnd = std::min(n - 1, lastVis + kNeighborMargin);
    const int keepStart = std::max(0, firstVis - kEvictMargin);
    const int keepEnd = std::min(n - 1, lastVis + kEvictMargin);

    // Unload distant slots outside keep window to bound memory
    QSet<int> toEvict;
    for (int p : webtoonLoadedPages_) {
        if (p < keepStart || p > keepEnd) {
            toEvict.insert(p);
        }
    }
    for (int p : toEvict) {
        webtoonSlots_[static_cast<std::size_t>(p)]->setPixmap({});
        webtoonSlots_[static_cast<std::size_t>(p)]->setText(QStringLiteral("Страница %1").arg(p + 1));
        webtoonLoadedPages_.remove(p);
    }

    // Lazily decode ONLY visible slots + ±2 neighbors
    const int decodeSide = currentDecodeSide();
    for (int p = loadStart; p <= loadEnd; ++p) {
        if (webtoonLoadedPages_.contains(p)) {
            continue;
        }
        const LoadedPageFrame frame = session_->loadPageSync(p, decodeSide, renderGeneration_);
        QLabel* slot = webtoonSlots_[static_cast<std::size_t>(p)];
        if (frame.ok && !frame.image.isNull()) {
            const QImage img = static_cast<PageSurface*>(slot)->beginFrame(frame, autoCropEnabled_);
            const QPixmap pix = QPixmap::fromImage(img).scaled(
                slot->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation);
            slot->setText({});
            slot->setPixmap(pix);
            webtoonLoadedPages_.insert(p);
            ++webtoonDecodedCount_;
            if (p == primaryPage) {
                displayedImage_ = img;
                displayedOriginalSize_ = frame.originalSize;
                lastFrameOk_ = true;
            }
        } else {
            slot->setText(QStringLiteral("Ошибка чтения стр. %1").arg(p + 1));
        }
    }

    index_ = std::clamp(primaryPage, 0, n - 1);
    counter_->setText(QStringLiteral("%1 / %2").arg(index_ + 1).arg(n));
    fileHint_->setText(
        QStringLiteral("%1  ·  Вебтун (вертикальная лента)  ·  B — закладка")
            .arg(item_.pages[static_cast<std::size_t>(index_)].name));
    persistReadingPosition();
    syncReadingStateUi();
}

void PageViewer::applyScaledPixmap() {
    if (displayedImage_.isNull() || canvas_ == nullptr) {
        return;
    }
    const QSize viewportSz =
        (canvasScroll_ != nullptr ? canvasScroll_->viewport()->size() : canvas_->size()).expandedTo(QSize(320, 320));
    const QSize fitSz = displayedImage_.size().scaled(viewportSz, Qt::KeepAspectRatio);

    if (std::abs(zoomFactor_ - 1.0) < 0.001) {
        if (canvasScroll_ != nullptr && !canvasScroll_->widgetResizable()) {
            canvasScroll_->setWidgetResizable(true);
        }
        const QPixmap pix = QPixmap::fromImage(displayedImage_)
                                .scaled(fitSz, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        canvas_->setText({});
        canvas_->setPixmap(pix);
    } else {
        const QSize zoomedSz(
            std::max(32, static_cast<int>(std::lround(fitSz.width() * zoomFactor_))),
            std::max(32, static_cast<int>(std::lround(fitSz.height() * zoomFactor_))));
        const QPixmap pix = QPixmap::fromImage(displayedImage_)
                                .scaled(zoomedSz, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        if (canvasScroll_ != nullptr && canvasScroll_->widgetResizable()) {
            canvasScroll_->setWidgetResizable(false);
        }
        canvas_->setText({});
        canvas_->setPixmap(pix);
        canvas_->resize(pix.size().expandedTo(viewportSz));
    }
}

void PageViewer::resizeEvent(QResizeEvent* event) {
    QDialog::resizeEvent(event);
    if (closing_) return;
    if (readerMode_ == ReaderMode::WebtoonStrip) {
        relayoutWebtoonForWidth();
        return;
    }
    ++renderGeneration_;
    if (session_) {
        session_->advanceMinGeneration(renderGeneration_);
    }
    if (!displayedImage_.isNull()) {
        applyScaledPixmap();
    }
}

void PageViewer::persistReadingPosition() {
    if (store_ == nullptr || store_->isClosed() || item_.uid.isEmpty() || item_.pages.empty()) {
        return;
    }
    try {
        readingState_ = core::updateReadingPosition(*store_, item_, index_);
        emit readingStateChanged(item_.uid);
    } catch (...) {
    }
}

void PageViewer::syncReadingStateUi() {
    if (btnFavorite_ != nullptr) {
        btnFavorite_->setText(readingState_.favorite ? QStringLiteral("★ В избранном")
                                                     : QStringLiteral("☆ В избранное"));
    }
    const bool bookmarked = isCurrentPageBookmarked();
    if (btnBookmark_ != nullptr) {
        btnBookmark_->setText(bookmarked ? QStringLiteral("Убрать закладку") : QStringLiteral("Закладка"));
    }
    if (btnBookmarksList_ != nullptr) {
        const int bmCount = static_cast<int>(readingState_.bookmarks.size());
        btnBookmarksList_->setText(QStringLiteral("Закладки (%1)").arg(bmCount));
        btnBookmarksList_->setVisible(bmCount > 0);
    }
    if (chapterCombo_ != nullptr && !chapters_.empty()) {
        const int chIdx = currentChapterIndex();
        if (chIdx >= 0 && chIdx < chapterCombo_->count() && chapterCombo_->currentIndex() != chIdx) {
            const QSignalBlocker guard(chapterCombo_);
            chapterCombo_->setCurrentIndex(chIdx);
        }
    }
    if (nextChapterBanner_ != nullptr) {
        bool onLastPage = !item_.pages.empty() && index_ >= pageCount() - 1;
        if (!onLastPage && readerMode_ == ReaderMode::TwoPageRtl && !item_.pages.empty()) {
            onLastPage = currentSpread().contains(pageCount() - 1);
        }
        const bool showNext = onLastPage && nextChapter_.has_value() && !chromeHidden_;
        nextChapterBanner_->setVisible(showNext);
        if (nextChapter_.has_value() && nextChapterLabel_ != nullptr) {
            nextChapterLabel_->setText(
                QStringLiteral("Конец главы · Далее: %1").arg(core::winFileName(nextChapter_->path)));
        }
    }
}

void PageViewer::toggleFavorite() {
    if (item_.uid.isEmpty()) return;
    if (store_ != nullptr && !store_->isClosed()) {
        readingState_.favorite = core::toggleFavorite(*store_, item_.uid);
    } else {
        readingState_.favorite = !readingState_.favorite;
    }
    syncReadingStateUi();
    emit readingStateChanged(item_.uid);
}

bool PageViewer::isCurrentPageBookmarked() const {
    return core::findBookmarkIndex(readingState_, item_, index_) >= 0;
}

bool PageViewer::toggleBookmarkOnCurrentPage(const QString& label) {
    if (item_.pages.empty()) {
        return false;
    }
    bool added = false;
    if (store_ != nullptr && !store_->isClosed() && !item_.uid.isEmpty()) {
        added = core::toggleBookmark(*store_, item_, index_, label);
        readingState_ = core::loadReadingState(*store_, item_.uid);
    } else {
        const int existing = core::findBookmarkIndex(readingState_, item_, index_);
        if (existing >= 0) {
            readingState_.bookmarks.erase(readingState_.bookmarks.begin() + existing);
            added = false;
        } else {
            const core::Page& pg = item_.pages[static_cast<std::size_t>(index_)];
            core::BookmarkEntry b;
            b.pageName = pg.name;
            b.pageDigest = pg.digest;
            b.pageIndex = index_;
            b.label = label.isEmpty() ? QStringLiteral("Стр. %1").arg(index_ + 1) : label;
            readingState_.bookmarks.push_back(std::move(b));
            added = true;
        }
    }
    syncReadingStateUi();
    if (!item_.uid.isEmpty()) {
        emit readingStateChanged(item_.uid);
    }
    return added;
}

std::vector<int> PageViewer::resolvedBookmarkPageIndices() const {
    std::vector<int> indices;
    indices.reserve(readingState_.bookmarks.size());
    for (const core::BookmarkEntry& bm : readingState_.bookmarks) {
        indices.push_back(core::resolvePageIndex(item_, bm.pageName, bm.pageDigest, bm.pageIndex));
    }
    return indices;
}

bool PageViewer::jumpToBookmark(int bookmarkIdx) {
    if (bookmarkIdx < 0 || static_cast<std::size_t>(bookmarkIdx) >= readingState_.bookmarks.size()) {
        return false;
    }
    const auto& bm = readingState_.bookmarks[static_cast<std::size_t>(bookmarkIdx)];
    go(core::resolvePageIndex(item_, bm.pageName, bm.pageDigest, bm.pageIndex));
    return true;
}

void PageViewer::showBookmarksMenu() {
    if (readingState_.bookmarks.empty()) return;
    QMenu menu(this);
    for (int i = 0; i < static_cast<int>(readingState_.bookmarks.size()); ++i) {
        const auto& bm = readingState_.bookmarks[static_cast<std::size_t>(i)];
        const int resolved = core::resolvePageIndex(item_, bm.pageName, bm.pageDigest, bm.pageIndex);
        menu.addAction(
            QStringLiteral("Стр. %1 · %2").arg(resolved + 1).arg(bm.label),
            [this, i]() { jumpToBookmark(i); });
    }
    menu.exec(btnBookmarksList_->mapToGlobal(QPoint(0, btnBookmarksList_->height())));
}

void PageViewer::setNextChapter(const std::optional<core::Item>& nextItem) {
    nextChapter_ = nextItem;
    syncReadingStateUi();
}

void PageViewer::setChapterMap(const std::vector<core::PublishedChapterSpan>& chapters) {
    chapters_ = chapters;
    if (chapterCombo_ == nullptr) {
        return;
    }
    const QSignalBlocker guard(chapterCombo_);
    chapterCombo_->clear();
    for (int i = 0; i < static_cast<int>(chapters_.size()); ++i) {
        const auto& sp = chapters_[static_cast<std::size_t>(i)];
        const int firstPg = sp.startPageIndex + 1;
        const int lastPg = sp.startPageIndex + sp.pageCount;
        chapterCombo_->addItem(
            QStringLiteral("Гл. %1 · %2 (%3–%4)").arg(i + 1).arg(sp.label).arg(firstPg).arg(lastPg));
    }
    chapterCombo_->setVisible(!chapters_.empty());
    syncReadingStateUi();
}

int PageViewer::currentChapterIndex() const noexcept {
    return core::findPublishedChapterForPage(chapters_, index_);
}

void PageViewer::openNextChapter() {
    if (!nextChapter_.has_value()) {
        return;
    }
    persistReadingPosition();
    pendingNextChapter_ = nextChapter_;
    emit nextChapterRequested(*nextChapter_);
    accept();
}

void PageViewer::closeEvent(QCloseEvent* event) {
    persistReadingPosition();
    closing_ = true;
    slideshowActive_ = false;
    if (slideTimer_) slideTimer_->stop();
    ++renderGeneration_;
    if (session_) {
        session_->advanceMinGeneration(renderGeneration_);
        session_->shutdown();
    }
    QDialog::closeEvent(event);
}

SeamViewer::SeamViewer(const core::Item& firstItem, const core::Item& secondItem, QWidget* parent)
    : QDialog(parent),
      leftItem_(firstItem),
      rightItem_(secondItem),
      leftIdx_(firstItem.pages.empty() ? 0 : static_cast<int>(firstItem.pages.size()) - 1),
      rightIdx_(0) {
    setWindowTitle(QStringLiteral("Проверка стыка глав"));
    resize(1060, 740);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(18, 16, 18, 16);
    root->setSpacing(12);

    root->addWidget(makeLabel(
        QStringLiteral("Стык глав: последняя страница предыдущей ↔ первая страница следующей"),
        QStringLiteral("section"), true, this));

    auto* cols = new QHBoxLayout();
    cols->setSpacing(14);

    auto buildPane = [&](const QString& titleText,
                         std::function<void(int)> stepper,
                         QLabel*& titleOut,
                         QLabel*& canvasOut,
                         QLabel*& metaOut) {
        auto* card = new QFrame(this);
        card->setObjectName(QStringLiteral("card"));
        auto* vl = new QVBoxLayout(card);
        vl->setContentsMargins(12, 12, 12, 12);
        vl->setSpacing(8);

        titleOut = makeLabel(titleText, QStringLiteral("section"), true, card);
        canvasOut = new QLabel(card);
        canvasOut->setObjectName(QStringLiteral("picture"));
        canvasOut->setAlignment(Qt::AlignCenter);
        canvasOut->setMinimumSize(420, 500);

        metaOut = makeLabel({}, QStringLiteral("tiny"), false, card);
        metaOut->setAlignment(Qt::AlignCenter);

        auto* nav = new QHBoxLayout();
        nav->addWidget(makeButton({}, [stepper]() { stepper(-1); }, QStringLiteral("left"), QStringLiteral("mini"), {}, card));
        nav->addStretch(1);
        nav->addWidget(metaOut);
        nav->addStretch(1);
        nav->addWidget(makeButton({}, [stepper]() { stepper(1); }, QStringLiteral("right"), QStringLiteral("mini"), {}, card));

        vl->addWidget(titleOut);
        vl->addWidget(canvasOut, 1);
        vl->addLayout(nav);
        cols->addWidget(card, 1);
    };

    buildPane(QStringLiteral("Конец: %1").arg(core::winFileName(leftItem_.path)),
              [this](int d) { stepLeft(d); }, leftTitle_, leftCanvas_, leftMeta_);
    buildPane(QStringLiteral("Начало: %1").arg(core::winFileName(rightItem_.path)),
              [this](int d) { stepRight(d); }, rightTitle_, rightCanvas_, rightMeta_);
    root->addLayout(cols, 1);

    auto* footer = new QHBoxLayout();
    footer->addStretch(1);
    footer->addWidget(makeButton(QStringLiteral("Закрыть"), [this]() { accept(); },
                                 QStringLiteral("check"), QStringLiteral("primary"), {}, this));
    root->addLayout(footer);

    renderBoth();
}

void SeamViewer::stepLeft(int delta) {
    if (leftItem_.pages.empty()) return;
    const int n = static_cast<int>(leftItem_.pages.size());
    leftIdx_ = ((leftIdx_ + delta) % n + n) % n;
    renderBoth();
}

void SeamViewer::stepRight(int delta) {
    if (rightItem_.pages.empty()) return;
    const int n = static_cast<int>(rightItem_.pages.size());
    rightIdx_ = ((rightIdx_ + delta) % n + n) % n;
    renderBoth();
}

void SeamViewer::renderBoth() {
    auto renderOne = [](const core::Item& it, int idx, QLabel* canvas, QLabel* meta, bool& loadedFlag) {
        if (it.pages.empty()) {
            loadedFlag = false;
            canvas->setText(QStringLiteral("Нет страниц"));
            meta->setText(QStringLiteral("—"));
            return;
        }
        const core::DecodedPageImage dec = core::decodePageImage(it, idx, 960);
        if (dec.ok && !dec.image.isNull()) {
            loadedFlag = true;
            canvas->setText({});
            canvas->setPixmap(QPixmap::fromImage(dec.image).scaled(
                440, 540, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        } else {
            loadedFlag = false;
            canvas->setPixmap({});
            canvas->setText(QStringLiteral("Не удалось загрузить страницу: %1").arg(dec.error));
        }
        meta->setText(QStringLiteral("Стр. %1 / %2 · %3")
                          .arg(idx + 1)
                          .arg(it.pages.size())
                          .arg(it.pages[static_cast<std::size_t>(idx)].name));
    };

    renderOne(leftItem_, leftIdx_, leftCanvas_, leftMeta_, leftLoaded_);
    renderOne(rightItem_, rightIdx_, rightCanvas_, rightMeta_, rightLoaded_);
}

}  // namespace mma::ui
