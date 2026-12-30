#include "ui/library_view.hpp"

#include "core/authors.hpp"
#include "core/parser.hpp"
#include "core/win_paths.hpp"
#include "ui/main_window.hpp"
#include "ui/miko_dialog.hpp"
#include "ui/vision_identity.hpp"
#include "ui/analysis_queue.hpp"
#include "ui/style.hpp"

#include <QAbstractItemView>
#include <QColor>
#include <QDateTime>
#include <QDrag>
#include <QFileInfo>
#include <QFont>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QListView>
#include <QMenu>
#include <QMimeData>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QScrollBar>
#include <QShortcut>
#include <QSize>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QVBoxLayout>

#include <algorithm>

namespace mma::ui {

namespace {

constexpr int kCardW = 216;
constexpr int kCardH = 360;
constexpr int kCardOuterMargin = 4;
constexpr int kCardInnerPad = 9;
constexpr int kCoverW = kCardW - 2 * kCardInnerPad;  // 198
constexpr int kCoverH = 212;
constexpr int kTitleTopGap = 8;
constexpr int kTitleH = 98;  // 6 wrapped lines at 12px DemiBold (~190 chars)

constexpr int kRoleIndex = kCardRoleIndex;
constexpr int kRoleInReady = kCardRoleInReady;
constexpr int kRoleAuthorDisplay = kCardRoleAuthorDisplay;
constexpr int kRoleProgress = kCardRoleProgress;
constexpr int kRoleFavorite = kCardRoleFavorite;
constexpr int kRoleBookmarkCount = kCardRoleBookmarkCount;
constexpr int kRoleStackKey = kCardRoleStackKey;
constexpr int kRoleStackCount = kCardRoleStackCount;
constexpr int kRoleStackLanguages = kCardRoleStackLanguages;
constexpr int kRoleStackPinned = kCardRoleStackPinned;
constexpr int kRoleStackReason = kCardRoleStackReason;
constexpr int kRoleReleaseDate = kCardRoleReleaseDate;
constexpr int kRoleChronoSource = kCardRoleChronoSource;

bool containsStandaloneToken(QStringView haystack, QStringView needle) {
    if (needle.isEmpty() || haystack.size() < needle.size()) {
        return false;
    }
    const bool numericToken = needle.front().isDigit();
    qsizetype pos = 0;
    while (pos <= haystack.size() - needle.size()) {
        const qsizetype found = haystack.indexOf(needle, pos, Qt::CaseInsensitive);
        if (found < 0) {
            return false;
        }
        const bool leftOk = (found == 0) ||
                            (numericToken ? !haystack[found - 1].isDigit()
                                          : !haystack[found - 1].isLetterOrNumber());
        const qsizetype after = found + needle.size();
        const bool rightOk = (after >= haystack.size()) ||
                             (numericToken ? !haystack[after].isDigit()
                                           : !haystack[after].isLetterOrNumber());
        if (leftOk && rightOk) {
            return true;
        }
        pos = found + 1;
    }
    return false;
}

class CoverCardDelegate final : public QStyledItemDelegate {
public:
    explicit CoverCardDelegate(const std::vector<core::Item>* itemsPtr, QObject* parent = nullptr)
        : QStyledItemDelegate(parent), itemsPtr_(itemsPtr) {}

    QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override {
        return QSize(kCardW + 2 * kCardOuterMargin, kCardH + 2 * kCardOuterMargin);
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        if (itemsPtr_ == nullptr) return;
        const int idx = index.data(kRoleIndex).toInt();
        if (idx < 0 || static_cast<std::size_t>(idx) >= itemsPtr_->size()) return;

        const core::Item& item = (*itemsPtr_)[static_cast<std::size_t>(idx)];
        const bool inReady = index.data(kRoleInReady).toBool();
        const QString authorDisplay = index.data(kRoleAuthorDisplay).toString();
        const double progress = index.data(kRoleProgress).toDouble();
        const bool isFavorite = index.data(kRoleFavorite).toBool();
        const int stackCount = index.data(kRoleStackCount).toInt();
        const QString stackLangs = index.data(kRoleStackLanguages).toString();
        const bool stackPinned = index.data(kRoleStackPinned).toBool();
        const QString releaseDate = index.data(kRoleReleaseDate).toString();

        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        painter->setRenderHint(QPainter::SmoothPixmapTransform, true);

        const QRect rect =
            option.rect.adjusted(kCardOuterMargin, kCardOuterMargin, -kCardOuterMargin, -kCardOuterMargin);
        const bool selected = (option.state & QStyle::State_Selected) != 0;
        const bool hover = (option.state & QStyle::State_MouseOver) != 0;

        const QColor bg(selected ? "#24203a" : (hover ? kColorCardHover : kColorCard));
        const QColor border(selected ? kColorPurple : (hover ? "#3a425c" : kColorBorder));
        painter->setBrush(bg);
        painter->setPen(QPen(border, selected ? 1.5 : 1.0));
        painter->drawRoundedRect(rect, 12, 12);

        const QRect covRect(rect.left() + kCardInnerPad, rect.top() + kCardInnerPad, kCoverW, kCoverH);
        QPainterPath clip;
        clip.addRoundedRect(covRect, 8, 8);
        painter->save();
        painter->setClipPath(clip);
        painter->fillRect(covRect, QColor("#0d0f15"));
        const QPixmap pix = loadCoverPixmap(item, kCoverW, kCoverH);
        if (pix.isNull()) {
            painter->setPen(QColor(kColorMuted));
            painter->drawText(covRect, Qt::AlignCenter, QStringLiteral("Нет обложки"));
        } else {
            const int x = covRect.left() + (covRect.width() - pix.width()) / 2;
            const int y = covRect.top() + (covRect.height() - pix.height()) / 2;
            painter->drawPixmap(x, y, pix);
        }

        // Reading progress bar along bottom edge of cover (D08)
        if (progress > 0.0) {
            constexpr int kBarH = 5;
            const QRect track(covRect.left(), covRect.bottom() - kBarH + 1, covRect.width(), kBarH);
            painter->setPen(Qt::NoPen);
            painter->setBrush(QColor(0, 0, 0, 170));
            painter->drawRect(track);
            const int fillW = std::max(4, static_cast<int>(covRect.width() * std::clamp(progress, 0.0, 1.0)));
            const QRect fill(covRect.left(), covRect.bottom() - kBarH + 1, fillW, kBarH);
            painter->setBrush(QColor(progress >= 0.999 ? kColorMint : kColorPurple));
            painter->drawRect(fill);
        }
        painter->restore();

        // Favorite star badge on top-left of cover (D08)
        if (isFavorite) {
            const QRect favRect(covRect.left() + 6, covRect.top() + 6, 22, 20);
            painter->setPen(Qt::NoPen);
            painter->setBrush(QColor(34, 28, 14, 220));
            painter->drawRoundedRect(favRect, 5, 5);
            QFont starFont(QStringLiteral("Segoe UI"));
            starFont.setPixelSize(12);
            starFont.setWeight(QFont::Bold);
            painter->setFont(starFont);
            painter->setPen(QColor(kColorGold));
            painter->drawText(favRect, Qt::AlignCenter, QStringLiteral("★"));
        }

        const int bottomBadgeY = covRect.bottom() - (progress > 0.0 ? 27 : 25);

        // Stacked versions pill on bottom-right of cover (D12)
        int stackPillW = 0;
        if (stackCount > 1) {
            const QString stackText = stackLangs.isEmpty()
                                          ? QStringLiteral("%1 верс.").arg(stackCount)
                                          : QStringLiteral("%1 верс. · %2").arg(stackCount).arg(stackLangs);
            QFont stf(QStringLiteral("Segoe UI"));
            stf.setPixelSize(10);
            stf.setWeight(QFont::DemiBold);
            painter->setFont(stf);
            const QFontMetrics sfm = painter->fontMetrics();
            stackPillW = std::min(covRect.width() - 12, sfm.horizontalAdvance(stackText) + 12);
            const QRect sr(covRect.right() - stackPillW - 5, bottomBadgeY, stackPillW, 20);
            painter->setPen(Qt::NoPen);
            painter->setBrush(QColor(stackPinned ? QStringLiteral("#25362c") : QStringLiteral("#261f42")));
            painter->drawRoundedRect(sr, 5, 5);
            painter->setPen(QColor(stackPinned ? kColorMint : QStringLiteral("#e2d6ff")));
            painter->drawText(sr, Qt::AlignCenter,
                              sfm.elidedText(stackText, Qt::ElideRight, sr.width() - 6));
        }

        // Chapter / volume / part pill on bottom-left of cover so included chapters are visible at a glance
        const QString chapterBadge = formatCardChapterBadge(item);
        if (!chapterBadge.isEmpty()) {
            const int availW = covRect.width() - 12 - (stackPillW > 0 ? stackPillW + 6 : 0);
            if (availW >= 36) {
                QFont cf(QStringLiteral("Segoe UI"));
                cf.setPixelSize(11);
                cf.setWeight(QFont::DemiBold);
                painter->setFont(cf);
                const QFontMetrics cfm = painter->fontMetrics();
                const int cw = std::min(availW, cfm.horizontalAdvance(chapterBadge) + 12);
                const QRect cr(covRect.left() + 6, bottomBadgeY, cw, 20);
                painter->setPen(QPen(QColor(QStringLiteral("#7c67e8")), 1.0));
                painter->setBrush(QColor(19, 23, 36, 232));
                painter->drawRoundedRect(cr, 5, 5);
                painter->setPen(QColor(QStringLiteral("#f3efff")));
                painter->drawText(cr, Qt::AlignCenter,
                                  cfm.elidedText(chapterBadge, Qt::ElideRight, cr.width() - 8));
            }
        }

        struct Badge {
            QString text;
            const char* bg;
            const char* fg;
        };
        std::vector<Badge> badges;
        if (!item.lang.isEmpty()) {
            badges.push_back({item.lang, "#2c2444", "#dfd3ff"});
        }
        if (item.isArchive) {
            const QString fn = core::winFileName(item.path);
            const qsizetype dot = fn.lastIndexOf(QLatin1Char('.'));
            const QString ext = (dot >= 0) ? fn.mid(dot + 1).toUpper() : QStringLiteral("ZIP");
            badges.push_back({ext, "#1f2e3a", "#95d3ff"});
        }
        if (inReady) {
            badges.push_back({QStringLiteral("✓"), "#19362d", kColorMint});
        }

        QFont bf(QStringLiteral("Segoe UI"));
        bf.setPixelSize(11);
        bf.setWeight(QFont::DemiBold);
        painter->setFont(bf);
        const QFontMetrics fm = painter->fontMetrics();
        int bx = covRect.right() - 6;
        const int by = covRect.top() + 6;
        for (const Badge& b : badges) {
            const int bw = fm.horizontalAdvance(b.text) + 12;
            const QRect br(bx - bw, by, bw, 20);
            painter->setPen(Qt::NoPen);
            painter->setBrush(QColor(b.bg));
            painter->drawRoundedRect(br, 5, 5);
            painter->setPen(QColor(b.fg));
            painter->drawText(br, Qt::AlignCenter, b.text);
            bx -= bw + 4;
        }

        QFont tf(QStringLiteral("Segoe UI"));
        tf.setPixelSize(12);
        tf.setWeight(QFont::DemiBold);
        painter->setFont(tf);
        painter->setPen(QColor(kColorText));
        const QString displayTitle = formatCardDisplayTitle(item);
        const QRect titleRect(rect.left() + kCardInnerPad, covRect.bottom() + kTitleTopGap, kCoverW, kTitleH);
        drawWrappedElidedText(painter, titleRect, displayTitle);

        QFont sf(QStringLiteral("Segoe UI"));
        sf.setPixelSize(11);
        painter->setFont(sf);
        painter->setPen(QColor(authorDisplay.isEmpty() ? kColorGold : kColorMuted));
        const QString shortDate = releaseDate.size() >= 7 ? releaseDate.left(7) : releaseDate;
        const QString authLabel = authorDisplay.isEmpty() ? QStringLiteral("Без автора") : authorDisplay;
        const QString sub = shortDate.isEmpty()
                                ? QStringLiteral("%1 стр. · %2").arg(item.pages.size()).arg(authLabel)
                                : QStringLiteral("%1 · %2 стр. · %3").arg(shortDate).arg(item.pages.size()).arg(authLabel);
        const QRect subRect(rect.left() + kCardInnerPad, rect.bottom() - 25, kCoverW, 18);
        painter->drawText(subRect, Qt::AlignLeft | Qt::AlignVCenter,
                          painter->fontMetrics().elidedText(sub, Qt::ElideRight, subRect.width()));
        painter->restore();
    }

private:
    const std::vector<core::Item>* itemsPtr_ = nullptr;
};

}  // namespace

QString formatCardChapterBadge(const core::Item& item) {
    QStringList parts;
    const QString vol = item.volume.trimmed();
    const QString num = item.number.trimmed();
    const QString mk = item.marker.trimmed();
    if (!vol.isEmpty()) {
        parts.append(num.isEmpty() ? QStringLiteral("Том %1").arg(vol) : QStringLiteral("Т.%1").arg(vol));
    }
    if (!num.isEmpty()) {
        parts.append(QStringLiteral("Гл. %1").arg(num));
    }
    if (!mk.isEmpty()) {
        const auto info = core::lookupMarker(mk);
        parts.append((info.has_value() && !info->label.isEmpty()) ? info->label : mk);
    }
    return parts.join(QStringLiteral(" · "));
}

QString formatCardDisplayTitle(const core::Item& item) {
    QString base = item.title.trimmed();
    if (base.isEmpty()) {
        const QString fn = core::winFileName(item.path);
        base = item.isArchive ? core::pathStem(fn) : fn;
    }
    QStringList suffixes;
    const QString vol = item.volume.trimmed();
    const QString num = item.number.trimmed();
    const QString mk = item.marker.trimmed();
    if (!vol.isEmpty() && !containsStandaloneToken(base, vol)) {
        suffixes.append(num.isEmpty() ? QStringLiteral("Том %1").arg(vol) : QStringLiteral("Т.%1").arg(vol));
    }
    if (!num.isEmpty() && !containsStandaloneToken(base, num)) {
        suffixes.append(QStringLiteral("Гл. %1").arg(num));
    }
    if (!mk.isEmpty()) {
        const auto info = core::lookupMarker(mk);
        const QString mkLabel = (info.has_value() && !info->label.isEmpty()) ? info->label : mk;
        if (!containsStandaloneToken(base, mk) && !containsStandaloneToken(base, mkLabel)) {
            suffixes.append(mkLabel);
        }
    }
    if (!suffixes.isEmpty()) {
        base += QStringLiteral(" · ") + suffixes.join(QStringLiteral(" · "));
    }
    return base;
}

AuthorListWidget::AuthorListWidget(QWidget* parent) : QListWidget(parent) {
    setSelectionMode(QAbstractItemView::ExtendedSelection);
    setDragEnabled(true);
    setAcceptDrops(true);
    setDragDropMode(QAbstractItemView::DragDrop);
    setDefaultDropAction(Qt::MoveAction);
    setDropIndicatorShown(false);
    setContextMenuPolicy(Qt::CustomContextMenu);
}

QStringList AuthorListWidget::selectedAuthorKeys() const {
    QStringList out;
    for (QListWidgetItem* it : selectedItems()) {
        const QString ak = it->data(Qt::UserRole).toString();
        if (!ak.isEmpty() && ak != QLatin1String("__all__") && ak != QLatin1String("__none__") &&
            !out.contains(ak)) {
            out.append(ak);
        }
    }
    return out;
}

QStringList AuthorListWidget::parseDraggedAuthorKeys(const QMimeData* mime) const {
    if (mime == nullptr || !mime->hasFormat(QString::fromUtf8(kAuthorKeysMime))) {
        return {};
    }
    const auto parsed = core::parseJson(mime->data(QString::fromUtf8(kAuthorKeysMime)));
    if (!parsed.has_value() || !parsed->isArray()) {
        return {};
    }
    QStringList out;
    for (const auto& el : parsed->asArray()) {
        const QString k = el.toString();
        if (!k.isEmpty() && k != QLatin1String("__all__") && k != QLatin1String("__none__")) {
            out.append(k);
        }
    }
    return out;
}

QString AuthorListWidget::targetKeyAt(const QPoint& pos) const {
    QListWidgetItem* target = itemAt(pos);
    if (target == nullptr) {
        return {};
    }
    const QString tk = target->data(Qt::UserRole).toString();
    if (tk.isEmpty() || tk == QLatin1String("__all__") || tk == QLatin1String("__none__")) {
        return {};
    }
    return tk;
}

void AuthorListWidget::startDrag(Qt::DropActions) {
    QStringList keys = selectedAuthorKeys();
    if (keys.isEmpty()) {
        if (QListWidgetItem* cur = currentItem()) {
            const QString ak = cur->data(Qt::UserRole).toString();
            if (!ak.isEmpty() && ak != QLatin1String("__all__") && ak != QLatin1String("__none__")) {
                keys.append(ak);
            }
        }
    }
    if (keys.isEmpty()) {
        return;
    }
    auto* mime = new QMimeData();
    mime->setData(QString::fromUtf8(kAuthorKeysMime),
                  core::dumpJson(core::JsonValue(core::toJsonArray(keys))).toUtf8());
    auto* drag = new QDrag(this);
    drag->setMimeData(mime);
    drag->exec(Qt::MoveAction);
}

void AuthorListWidget::dragEnterEvent(QDragEnterEvent* event) {
    if (!parseDraggedAuthorKeys(event->mimeData()).isEmpty() ||
        event->mimeData()->hasFormat(QString::fromUtf8(kItemUidsMime))) {
        event->acceptProposedAction();
    } else {
        event->ignore();
    }
}

void AuthorListWidget::dragMoveEvent(QDragMoveEvent* event) {
    const QString tk = targetKeyAt(event->position().toPoint());
    if (tk.isEmpty()) {
        event->ignore();
        return;
    }
    const QStringList draggedAuthors = parseDraggedAuthorKeys(event->mimeData());
    if (!draggedAuthors.isEmpty()) {
        bool hasOther = false;
        for (const QString& k : draggedAuthors) {
            if (k != tk) hasOther = true;
        }
        if (hasOther) {
            event->acceptProposedAction();
        } else {
            event->ignore();
        }
        return;
    }
    if (event->mimeData()->hasFormat(QString::fromUtf8(kItemUidsMime))) {
        event->acceptProposedAction();
        return;
    }
    event->ignore();
}

void AuthorListWidget::dragLeaveEvent(QDragLeaveEvent* event) {
    QListWidget::dragLeaveEvent(event);
}

void AuthorListWidget::dropEvent(QDropEvent* event) {
    const QString tk = targetKeyAt(event->position().toPoint());
    if (tk.isEmpty()) {
        event->ignore();
        return;
    }
    const QStringList draggedAuthors = parseDraggedAuthorKeys(event->mimeData());
    if (!draggedAuthors.isEmpty()) {
        QStringList filtered;
        for (const QString& k : draggedAuthors) {
            if (k != tk) filtered.append(k);
        }
        if (!filtered.isEmpty()) {
            event->acceptProposedAction();
            emit mergeAuthorsDropped(filtered, tk);
            return;
        }
    }
    if (event->mimeData()->hasFormat(QString::fromUtf8(kItemUidsMime))) {
        const auto parsed = core::parseJson(event->mimeData()->data(QString::fromUtf8(kItemUidsMime)));
        if (parsed.has_value() && parsed->isArray()) {
            QStringList uids;
            for (const auto& el : parsed->asArray()) {
                if (!el.toString().isEmpty()) uids.append(el.toString());
            }
            if (!uids.isEmpty()) {
                event->acceptProposedAction();
                emit itemsDroppedOnAuthor(uids, tk);
                return;
            }
        }
    }
    event->ignore();
}

// --- LibraryCardGrid (D15: Shift/Ctrl multi-select + ordered card drag) ---

LibraryCardGrid::LibraryCardGrid(const std::vector<core::Item>* visibleItems, QWidget* parent)
    : QListWidget(parent), visibleItems_(visibleItems) {
    setViewMode(QListView::IconMode);
    setResizeMode(QListView::Adjust);
    setMovement(QListView::Static);
    setUniformItemSizes(true);
    setSelectionMode(QAbstractItemView::ExtendedSelection);
    setDragEnabled(true);
    setDragDropMode(QAbstractItemView::DragOnly);
    setDefaultDropAction(Qt::CopyAction);
    setMouseTracking(true);
    setContextMenuPolicy(Qt::CustomContextMenu);
}

QStringList LibraryCardGrid::selectedUidsInDisplayOrder() const {
    QStringList uids;
    if (visibleItems_ == nullptr) return uids;
    for (int r = 0; r < count(); ++r) {
        QListWidgetItem* li = item(r);
        if (li == nullptr || !li->isSelected()) continue;
        const int idx = li->data(kRoleIndex).toInt();
        if (idx >= 0 && static_cast<std::size_t>(idx) < visibleItems_->size()) {
            const QString uid = (*visibleItems_)[static_cast<std::size_t>(idx)].uid;
            if (!uid.isEmpty() && !uids.contains(uid)) {
                uids.append(uid);
            }
        }
    }
    return uids;
}

QMimeData* LibraryCardGrid::createDragMimeData() const {
    const QStringList uids = selectedUidsInDisplayOrder();
    if (uids.isEmpty()) {
        return nullptr;
    }
    auto* mime = new QMimeData();
    mime->setData(QString::fromUtf8(kItemUidsMime),
                  core::dumpJson(core::JsonValue(core::toJsonArray(uids))).toUtf8());
    return mime;
}

QMimeData* LibraryCardGrid::mimeData(const QList<QListWidgetItem*>& items) const {
    if (visibleItems_ == nullptr || items.isEmpty()) {
        return nullptr;
    }
    std::vector<int> rows;
    rows.reserve(static_cast<std::size_t>(items.size()));
    for (QListWidgetItem* li : items) {
        const int r = row(li);
        if (r >= 0) rows.push_back(r);
    }
    std::sort(rows.begin(), rows.end());
    rows.erase(std::unique(rows.begin(), rows.end()), rows.end());

    QStringList uids;
    for (int r : rows) {
        QListWidgetItem* li = item(r);
        if (li == nullptr) continue;
        const int idx = li->data(kRoleIndex).toInt();
        if (idx >= 0 && static_cast<std::size_t>(idx) < visibleItems_->size()) {
            const QString uid = (*visibleItems_)[static_cast<std::size_t>(idx)].uid;
            if (!uid.isEmpty() && !uids.contains(uid)) {
                uids.append(uid);
            }
        }
    }
    if (uids.isEmpty()) {
        return nullptr;
    }
    auto* mime = new QMimeData();
    mime->setData(QString::fromUtf8(kItemUidsMime),
                  core::dumpJson(core::JsonValue(core::toJsonArray(uids))).toUtf8());
    return mime;
}

void LibraryCardGrid::startDrag(Qt::DropActions) {
    QMimeData* mime = createDragMimeData();
    if (mime == nullptr) {
        return;
    }
    auto* drag = new QDrag(this);
    drag->setMimeData(mime);
    drag->exec(Qt::CopyAction);
}

core::JsonObject LibraryUiState::toJson() const {
    core::JsonObject obj;
    obj.insert(QStringLiteral("author_key"), core::JsonValue(authorKey));
    obj.insert(QStringLiteral("query"), core::JsonValue(query));
    obj.insert(QStringLiteral("sort_by"), core::JsonValue(sortBy));
    obj.insert(QStringLiteral("status"), core::JsonValue(status));
    obj.insert(QStringLiteral("lang"), core::JsonValue(lang));
    obj.insert(QStringLiteral("fmt"), core::JsonValue(fmt));
    obj.insert(QStringLiteral("min_pages"), core::JsonValue(static_cast<qint64>(minPages)));
    obj.insert(QStringLiteral("max_pages"), core::JsonValue(static_cast<qint64>(maxPages)));

    core::JsonArray incArr;
    for (const QString& t : includeTags) incArr.emplace_back(t);
    obj.insert(QStringLiteral("include_tags"), core::JsonValue(std::move(incArr)));

    core::JsonArray excArr;
    for (const QString& t : excludeTags) excArr.emplace_back(t);
    obj.insert(QStringLiteral("exclude_tags"), core::JsonValue(std::move(excArr)));
    obj.insert(QStringLiteral("stack_versions"), core::JsonValue(stackVersions));
    return obj;
}

LibraryUiState LibraryUiState::fromJson(const core::JsonValue& v) {
    LibraryUiState s;
    if (!v.isObject()) return s;
    const core::JsonObject& obj = v.asObject();
    if (const auto* x = obj.find(QStringLiteral("author_key")); x && x->isString()) s.authorKey = x->toString();
    if (const auto* x = obj.find(QStringLiteral("query")); x && x->isString()) s.query = x->toString();
    if (const auto* x = obj.find(QStringLiteral("sort_by")); x && x->isString()) s.sortBy = x->toString();
    if (const auto* x = obj.find(QStringLiteral("status")); x && x->isString()) s.status = x->toString();
    if (const auto* x = obj.find(QStringLiteral("lang")); x && x->isString()) s.lang = x->toString();
    if (const auto* x = obj.find(QStringLiteral("fmt")); x && x->isString()) s.fmt = x->toString();
    if (const auto* x = obj.find(QStringLiteral("min_pages")); x && x->isInteger()) s.minPages = static_cast<int>(x->toInt64(0));
    if (const auto* x = obj.find(QStringLiteral("max_pages")); x && x->isInteger()) s.maxPages = static_cast<int>(x->toInt64(0));
    if (const auto* x = obj.find(QStringLiteral("include_tags")); x && x->isArray()) {
        for (const auto& el : x->asArray()) s.includeTags.append(el.toString());
    }
    if (const auto* x = obj.find(QStringLiteral("exclude_tags")); x && x->isArray()) {
        for (const auto& el : x->asArray()) s.excludeTags.append(el.toString());
    }
    if (const auto* x = obj.find(QStringLiteral("stack_versions")); x && x->isBool()) {
        s.stackVersions = x->toBool(false);
    }
    return s;
}

LibraryView::LibraryView(QWidget* parent) : QWidget(parent) {
    auto* root = new QHBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // --- Left Sidebar: 6 Smart Shelves (D14) + Authors + Dupes/Suggestions/Merge actions ---
    auto* side = new QFrame(this);
    side->setObjectName(QStringLiteral("side"));
    side->setFixedWidth(260);
    auto* sideL = new QVBoxLayout(side);
    sideL->setContentsMargins(12, 12, 12, 12);
    sideL->setSpacing(8);

    sideL->addWidget(makeLabel(QStringLiteral("Полки"), QStringLiteral("section"), false, side));
    shelvesList_ = new QListWidget(side);
    shelvesList_->setObjectName(QStringLiteral("clean"));
    shelvesList_->setSelectionMode(QAbstractItemView::SingleSelection);
    shelvesList_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    shelvesList_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    shelvesList_->setFixedHeight(168);
    sideL->addWidget(shelvesList_);

    auto* sideHeader = new QHBoxLayout();
    sideHeader->addWidget(makeLabel(QStringLiteral("Авторы"), QStringLiteral("section"), false, side));
    sideHeader->addStretch(1);
    dupesBtn_ = makeButton(
        QStringLiteral("Дубли"),
        [this]() { emit requestFindDuplicateAuthors(); },
        QStringLiteral("merge"),
        QStringLiteral("mini"),
        QStringLiteral("Найти похожие имена авторов и объединить дубли"),
        side);
    dupesBtn_->hide();
    sideHeader->addWidget(dupesBtn_);
    sideL->addLayout(sideHeader);

    suggestBtn_ = makeButton(
        QStringLiteral("Подсказки"),
        [this]() { emit requestOpenAuthorSuggestions(); },
        QStringLiteral("sparkle"),
        QStringLiteral("mini"),
        QStringLiteral("Подсказать авторов для работ без автора по названиям в библиотеке"),
        side);
    suggestBtn_->hide();
    sideL->addWidget(suggestBtn_);

    mergeSelBtn_ = makeButton(
        QStringLiteral("Объединить выбранных"),
        [this]() {
            const QStringList keys = selectedAuthorKeys();
            if (keys.size() >= 2) {
                emit requestMergeAuthors(keys, keys.first());
            }
        },
        QStringLiteral("merge"),
        QStringLiteral("primary"),
        {},
        side);
    mergeSelBtn_->hide();
    sideL->addWidget(mergeSelBtn_);

    authorsList_ = new AuthorListWidget(side);
    sideL->addWidget(authorsList_, 1);
    root->addWidget(side);

    // --- Right Area: Search + Filter Panel + Cover Grid ---
    auto* content = new QWidget(this);
    auto* contentL = new QVBoxLayout(content);
    contentL->setContentsMargins(16, 14, 16, 14);
    contentL->setSpacing(10);

    auto* searchRow = new QHBoxLayout();
    searchRow->setSpacing(8);
    searchEdit_ = new QLineEdit(content);
    searchEdit_->setPlaceholderText(QStringLiteral("Поиск по названию, автору или тегу…"));
    searchEdit_->setClearButtonEnabled(true);
    searchCompleterModel_ = new QStringListModel(this);
    searchCompleter_ = new QCompleter(searchCompleterModel_, this);
    searchCompleter_->setCaseSensitivity(Qt::CaseInsensitive);
    searchCompleter_->setFilterMode(Qt::MatchContains);
    searchCompleter_->setCompletionMode(QCompleter::PopupCompletion);
    searchEdit_->setCompleter(searchCompleter_);

    sortCombo_ = new QComboBox(content);
    sortCombo_->addItem(QStringLiteral("По автору"), QStringLiteral("author"));
    sortCombo_->addItem(QStringLiteral("Хронология (по выходу)"), QStringLiteral("chronology"));
    sortCombo_->addItem(QStringLiteral("По названию"), QStringLiteral("title"));
    sortCombo_->addItem(QStringLiteral("Больше страниц"), QStringLiteral("pages_desc"));
    sortCombo_->addItem(QStringLiteral("Меньше страниц"), QStringLiteral("pages_asc"));
    sortCombo_->addItem(QStringLiteral("По размеру"), QStringLiteral("size_desc"));
    sortCombo_->addItem(QStringLiteral("Новые сначала"), QStringLiteral("date_desc"));

    stackVersionsBtn_ = makeButton(
        QStringLiteral("Стек версий"),
        [this]() { setStackVersionsEnabled(stackVersionsBtn_->isChecked()); },
        {},
        QStringLiteral("flat"),
        QStringLiteral("Свернуть разные издания и переводы одной работы в одну карточку"),
        content);
    stackVersionsBtn_->setCheckable(true);
    stackVersionsBtn_->setChecked(false);

    orderCenterBtn_ = makeButton(
        QStringLiteral("Навести порядок"),
        [this]() { emit requestOpenOrderCenter(); },
        QStringLiteral("sparkle"),
        QStringLiteral("flat"),
        QStringLiteral("Центр порядка: похожие авторы, работы без автора, копии, версии и карточки без тегов"),
        content);

    filterToggleBtn_ = makeButton(
        QStringLiteral("Фильтры"),
        [this]() { toggleFilterPanel(); },
        QStringLiteral("filter"),
        {},
        QStringLiteral("Показать или скрыть панель фильтров"),
        content);
    resetBtn_ = makeButton(
        QStringLiteral("Сбросить"),
        [this]() { resetFilters(); },
        QStringLiteral("reset"),
        QStringLiteral("flat"),
        {},
        content);

    semanticToggleBtn_ = makeButton(
        QStringLiteral("По смыслу"),
        {},
        QStringLiteral("sparkle"),
        QStringLiteral("flat"),
        QStringLiteral("Смысловой поиск по-русски (Qwen3-Embedding-0.6B, по выбору; обычный поиск работает независимо)"),
        content);
    semanticToggleBtn_->setCheckable(true);
    semanticToggleBtn_->setChecked(false);
    connect(semanticToggleBtn_, &QPushButton::toggled, this, [this](bool) { applyFilter(); });

    searchRow->addWidget(searchEdit_, 1);
    searchRow->addWidget(semanticToggleBtn_);
    searchRow->addWidget(sortCombo_);
    searchRow->addWidget(stackVersionsBtn_);
    searchRow->addWidget(orderCenterBtn_);
    searchRow->addWidget(filterToggleBtn_);
    searchRow->addWidget(resetBtn_);
    contentL->addLayout(searchRow);

    filterPanel_ = new QFrame(content);
    filterPanel_->setObjectName(QStringLiteral("card"));
    auto* fpL = new QHBoxLayout(filterPanel_);
    fpL->setContentsMargins(12, 10, 12, 10);
    fpL->setSpacing(10);

    statusCombo_ = new QComboBox(filterPanel_);
    statusCombo_->addItem(QStringLiteral("Все статусы"), QStringLiteral("all"));
    statusCombo_->addItem(QStringLiteral("Не собраны"), QStringLiteral("unsorted"));
    statusCombo_->addItem(QStringLiteral("В «Готовых»"), QStringLiteral("ready"));
    statusCombo_->addItem(QStringLiteral("С тегами"), QStringLiteral("tagged"));
    statusCombo_->addItem(QStringLiteral("Без тегов"), QStringLiteral("untagged"));

    langCombo_ = new QComboBox(filterPanel_);
    langCombo_->addItem(QStringLiteral("Любой язык"), QStringLiteral("all"));
    langCombo_->addItem(QStringLiteral("Без языка"), QStringLiteral("__none__"));

    formatCombo_ = new QComboBox(filterPanel_);
    formatCombo_->addItem(QStringLiteral("Любой формат"), QStringLiteral("all"));
    formatCombo_->addItem(QStringLiteral("Папки"), QStringLiteral("folder"));
    formatCombo_->addItem(QStringLiteral("Архивы"), QStringLiteral("archive"));

    minPagesSpin_ = new QSpinBox(filterPanel_);
    minPagesSpin_->setRange(0, 99999);
    minPagesSpin_->setPrefix(QStringLiteral("От "));
    minPagesSpin_->setSuffix(QStringLiteral(" стр."));
    minPagesSpin_->setSpecialValueText(QStringLiteral("От 0 стр."));

    maxPagesSpin_ = new QSpinBox(filterPanel_);
    maxPagesSpin_->setRange(0, 99999);
    maxPagesSpin_->setPrefix(QStringLiteral("До "));
    maxPagesSpin_->setSuffix(QStringLiteral(" стр."));
    maxPagesSpin_->setSpecialValueText(QStringLiteral("До ∞"));

    fpL->addWidget(statusCombo_);
    fpL->addWidget(langCombo_);
    fpL->addWidget(formatCombo_);
    fpL->addWidget(minPagesSpin_);
    fpL->addWidget(maxPagesSpin_);
    fpL->addStretch(1);
    filterPanel_->hide();
    contentL->addWidget(filterPanel_);

    // --- Removable active filter chips bar (D11) ---
    chipsBar_ = new QWidget(content);
    chipsLayout_ = new QHBoxLayout(chipsBar_);
    chipsLayout_->setContentsMargins(0, 0, 0, 0);
    chipsLayout_->setSpacing(6);
    chipsLayout_->addStretch(1);
    chipsBar_->hide();
    contentL->addWidget(chipsBar_);

    auto* summaryRow = new QHBoxLayout();
    summaryRow->setContentsMargins(0, 0, 0, 0);
    summaryRow->setSpacing(10);
    summaryLabel_ = makeLabel(QStringLiteral("Показано: 0"), QStringLiteral("tiny"), false, content);
    chronoStatusLabel_ = makeLabel({}, QStringLiteral("tiny"), false, content);
    chronoStatusLabel_->hide();
    chronoSortBtn_ = makeButton(
        QStringLiteral("Выстроить хронологию"),
        [this]() {
            if (!visibleItems_.empty()) {
                emit requestVerifyLibraryChronology(visibleItems_, currentContextLabel());
            }
        },
        QStringLiteral("sparkle"),
        QStringLiteral("mini"),
        QStringLiteral("Проверить порядок выхода по японским магазинам (DLsite, BookWalker JP, Kobo JP, "
                       "DoujinLabo/FANZA, Melonbooks) и расставить карточки в хронологическом порядке"),
        content);
    chronoSortBtn_->hide();
    chronoCompareBtn_ = makeButton(
        QStringLiteral("Сверка…"),
        [this]() {
            if (!visibleItems_.empty()) {
                emit requestOpenChronologyCompare(visibleItems_, currentContextLabel());
            }
        },
        QStringLiteral("globe"),
        QStringLiteral("flat"),
        QStringLiteral("Открыть подробную таблицу сверки дат и серий по сайтам без отправки в «Сборку»"),
        content);
    chronoCompareBtn_->hide();
    summaryRow->addWidget(summaryLabel_);
    summaryRow->addWidget(chronoStatusLabel_);
    summaryRow->addStretch(1);
    summaryRow->addWidget(chronoSortBtn_);
    summaryRow->addWidget(chronoCompareBtn_);
    contentL->addLayout(summaryRow);

    grid_ = new LibraryCardGrid(&visibleItems_, content);
    grid_->setItemDelegate(new CoverCardDelegate(&visibleItems_, grid_));
    contentL->addWidget(grid_, 1);

    root->addWidget(content, 1);

    // --- Smart shelves sidebar signal (D14) ---
    connect(shelvesList_, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (updatingControls_ || item == nullptr) return;
        const QString sk = item->data(Qt::UserRole).toString();
        if (sk == activeShelfKey_) {
            selectSmartShelf({});
        } else {
            selectSmartShelf(sk);
        }
    });

    // --- Author sidebar signals (multi-select, drag-drop, context menu) ---
    connect(authorsList_, &QListWidget::itemSelectionChanged, this, [this]() {
        if (updatingControls_) return;
        selectedAuthorKeys_ = authorsList_->selectedAuthorKeys();
        if (selectedAuthorKeys_.size() == 1) {
            currentAuthorKey_ = selectedAuthorKeys_.first();
        } else if (selectedAuthorKeys_.isEmpty()) {
            const auto sel = authorsList_->selectedItems();
            if (!sel.isEmpty()) {
                currentAuthorKey_ = sel.first()->data(Qt::UserRole).toString();
            } else if (auto* cur = authorsList_->currentItem()) {
                currentAuthorKey_ = cur->data(Qt::UserRole).toString();
            }
        }
        updateAuthorActionButtons();
        applyFilter();
        emit uiStateChanged();
    });
    connect(authorsList_, &QListWidget::currentRowChanged, this, [this](int row) {
        if (updatingControls_ || row < 0) return;
        if (selectedAuthorKeys_.size() >= 2) return;
        if (QListWidgetItem* it = authorsList_->item(row)) {
            currentAuthorKey_ = it->data(Qt::UserRole).toString();
            applyFilter();
            emit uiStateChanged();
        }
    });
    connect(authorsList_, &AuthorListWidget::mergeAuthorsDropped, this,
            [this](const QStringList& draggedKeys, const QString& targetKey) {
                QStringList all = draggedKeys;
                if (!all.contains(targetKey)) all.append(targetKey);
                emit requestMergeAuthors(all, targetKey);
            });
    connect(authorsList_, &AuthorListWidget::itemsDroppedOnAuthor, this,
            [this](const QStringList& uids, const QString& targetAuthorKey) {
                QSet<QString> uidSet(uids.begin(), uids.end());
                std::vector<core::Item> matched;
                for (const core::Item& it : allItems_) {
                    if (uidSet.contains(it.uid)) matched.push_back(it);
                }
                if (!matched.empty()) {
                    emit requestReassignItemsAuthor(matched, targetAuthorKey);
                }
            });
    connect(authorsList_, &QWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        QListWidgetItem* li = authorsList_->itemAt(pos);
        if (li == nullptr) return;
        const QString ak = li->data(Qt::UserRole).toString();
        if (ak.isEmpty() || ak == QLatin1String("__all__") || ak == QLatin1String("__none__")) return;
        const QString disp = authorDisplayMap_.value(ak, ak);
        QStringList keys = selectedAuthorKeys();
        if (keys.isEmpty() || !keys.contains(ak)) keys = {ak};

        QMenu menu(this);
        menu.addAction(svgIcon(QStringLiteral("sparkle")),
                       QStringLiteral("Выстроить хронологию «%1» (яп. магазины)").arg(disp),
                       [this, ak, disp]() {
                           std::vector<core::Item> authorItems;
                           for (const core::Item& it : allItems_) {
                               if (!it.author.isEmpty() && core::canonicalAuthorKey(it.author) == ak) {
                                   authorItems.push_back(it);
                               }
                           }
                           if (!authorItems.empty()) {
                               emit requestVerifyLibraryChronology(authorItems, disp);
                           }
                       });
        menu.addAction(svgIcon(QStringLiteral("grid")),
                       QStringLiteral("Показать «%1» в «Связи»").arg(disp),
                       [this, ak]() { emit requestShowAuthorInGraph(ak); });
        menu.addSeparator();
        menu.addAction(
            keys.size() > 1 ? QStringLiteral("Объединить выбранных авторов (%1)…").arg(keys.size())
                            : QStringLiteral("Переименовать / объединить «%1»…").arg(disp),
            [this, keys, ak]() { emit requestMergeAuthors(keys, ak); });
        menu.addAction(QStringLiteral("Разделить объединённых авторов…"),
                       [this, ak, disp]() { emit requestUnmergeAuthor(ak, disp); });
        menu.exec(authorsList_->viewport()->mapToGlobal(pos));
    });

    // --- Search & Filter signals ---
    connect(searchEdit_, &QLineEdit::textChanged, this, [this]() {
        if (updatingControls_) return;
        applyFilter();
        emit uiStateChanged();
    });
    connect(sortCombo_, &QComboBox::currentIndexChanged, this, [this]() {
        if (updatingControls_) return;
        applyFilter();
        emit uiStateChanged();
    });
    connect(statusCombo_, &QComboBox::currentIndexChanged, this, [this]() {
        if (updatingControls_) return;
        applyFilter();
        emit uiStateChanged();
    });
    connect(langCombo_, &QComboBox::currentIndexChanged, this, [this]() {
        if (updatingControls_) return;
        applyFilter();
        emit uiStateChanged();
    });
    connect(formatCombo_, &QComboBox::currentIndexChanged, this, [this]() {
        if (updatingControls_) return;
        applyFilter();
        emit uiStateChanged();
    });
    connect(minPagesSpin_, &QSpinBox::valueChanged, this, [this]() {
        if (updatingControls_) return;
        applyFilter();
        emit uiStateChanged();
    });
    connect(maxPagesSpin_, &QSpinBox::valueChanged, this, [this]() {
        if (updatingControls_) return;
        applyFilter();
        emit uiStateChanged();
    });

    connect(grid_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) {
        if (item == nullptr) return;
        const QString stackKey = item->data(kRoleStackKey).toString();
        if (!stackKey.isEmpty() && item->data(kRoleStackCount).toInt() > 1) {
            emit requestOpenVersionStack(stackKey);
            return;
        }
        const int idx = item->data(kRoleIndex).toInt();
        if (idx >= 0 && static_cast<std::size_t>(idx) < visibleItems_.size()) {
            emit requestOpenReader(visibleItems_[static_cast<std::size_t>(idx)]);
        }
    });
    connect(grid_, &QWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        const auto sel = selectedItems();
        if (sel.empty()) return;
        auto menu = buildCardContextMenu(sel, this);
        if (menu) {
            menu->exec(grid_->viewport()->mapToGlobal(pos));
        }
    });

    auto* delShortcut = new QShortcut(QKeySequence(Qt::Key_Delete), grid_);
    delShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(delShortcut, &QShortcut::activated, this, [this]() {
        const auto sel = selectedItems();
        if (!sel.empty()) {
            emit requestDeleteItems(sel);
        }
    });
}

std::unique_ptr<QMenu> LibraryView::buildCardContextMenu(const std::vector<core::Item>& selection, QWidget* parent) {
    if (selection.empty()) {
        return nullptr;
    }
    const core::Item first = selection.front();
    const bool single = (selection.size() == 1);
    const bool isFav = readingStates_.value(first.uid).favorite;

    auto menu = std::make_unique<QMenu>(parent ? parent : this);

    // 7-8 core top-level commands; rare actions grouped under «Ещё» (D11)
    menu->addAction(
        svgIcon(QStringLiteral("eye")),
        single ? QStringLiteral("Читать") : QStringLiteral("Читать первую"),
        [this, first]() { emit requestOpenReader(first); });

    menu->addAction(
        svgIcon(QStringLiteral("build")),
        single ? QStringLiteral("В сборку") : QStringLiteral("В сборку (%1)").arg(selection.size()),
        [this, selection]() { emit sendToBuilder(selection); });

    menu->addAction(
        svgIcon(QStringLiteral("edit")),
        QStringLiteral("Изменить данные…"),
        [this, first]() { emit requestEditItem(first); });

    menu->addAction(
        svgIcon(QStringLiteral("sparkle")),
        QStringLiteral("Найти автора и теги"),
        [this, selection]() { emit requestFindAuthorAndTags(selection); });

    menu->addAction(
        svgIcon(QStringLiteral("merge")),
        QStringLiteral("Назначить автора…"),
        [this, selection]() { emit requestReassignItemsAuthor(selection, QString()); });

    menu->addAction(
        isFav ? QStringLiteral("Убрать из избранного") : QStringLiteral("В избранное"),
        [this, selection]() {
            for (const auto& it : selection) {
                emit requestToggleFavorite(it.uid);
            }
        });

    menu->addAction(
        svgIcon(QStringLiteral("graph")),
        QStringLiteral("Показать связи"),
        [this, first]() { emit requestShowRelations(first); });

    QMenu* moreMenu = menu->addMenu(QStringLiteral("Ещё"));
    moreMenu->addAction(QStringLiteral("Очередь анализа…"), this, [this, selection]() {
        if (auto* host = qobject_cast<MainWindow*>(window())) showAnalysisQueue(*host, selection);
    });
    if (single) {
        auto* similarStyle = moreMenu->addAction(
            svgIcon(QStringLiteral("sparkle")),
            QStringLiteral("Найти похожую рисовку…"),
            [this, first]() { emit requestFindSimilarStyle(first); });
        similarStyle->setEnabled(!first.offline && !first.pages.empty());
        auto* cover = moreMenu->addAction(QStringLiteral("Распознать обложку и выходные данные…"), this, [this, first]() {
            if (auto* host = qobject_cast<MainWindow*>(window())) showCoverIdentity(*host, first, host);
        });
        cover->setEnabled(!first.offline && !first.pages.empty());
        moreMenu->addAction(QStringLiteral("Передать на перевод"), this, [this, first]() {
            if (auto* host = qobject_cast<MainWindow*>(window())) {
                showMikoDialog(*host, first, host);
            }
        });
    }
    moreMenu->addAction(svgIcon(QStringLiteral("folder")), QStringLiteral("Показать в Проводнике"),
                        [this, first]() { emit requestRevealItem(first); });
    if (single) {
        moreMenu->addAction(svgIcon(QStringLiteral("edit")), QStringLiteral("Переименовать папку/файл…"),
                            [this, first]() { emit requestRenameItem(first); });
    }
    moreMenu->addAction(
        svgIcon(QStringLiteral("trash"), QString::fromUtf8(kColorDanger)),
        single ? QStringLiteral("Удалить в Корзину…")
               : QStringLiteral("Удалить выбранные (%1) в Корзину…").arg(selection.size()),
        [this, selection]() { emit requestDeleteItems(selection); });
    moreMenu->addSeparator();
    moreMenu->addAction(QStringLiteral("Отфильтровать по этому автору"), [this, first]() {
        selectAuthorKey(first.author.isEmpty() ? QStringLiteral("__none__")
                                               : core::canonicalAuthorKey(first.author));
    });
    if (!first.lang.isEmpty()) {
        moreMenu->addAction(QStringLiteral("Показать только язык %1").arg(first.lang), [this, lang = first.lang]() {
            const int idx = langCombo_->findData(lang);
            if (idx >= 0) langCombo_->setCurrentIndex(idx);
        });
    }
    moreMenu->addAction(QStringLiteral("Сбросить фильтры"), [this]() { resetFilters(); });

    return menu;
}

void LibraryView::setData(const std::vector<core::Item>& items,
                          const QSet<QString>& readyUids,
                          const QMap<QString, core::WorkMeta>& workMeta,
                          const QMap<QString, QStringList>& authorAltNames,
                          const QMap<QString, core::ReadingProgress>& readingStates,
                          const core::DecisionsMap& decisions) {
    allItems_ = items;
    readyUids_ = readyUids;
    workMeta_ = workMeta;
    authorAltNames_ = authorAltNames;
    readingStates_ = readingStates;
    decisions_ = decisions;
    authorDisplayMap_ = core::buildAuthorDisplayMap(allItems_);
    duplicatePairs_ = core::findDuplicateAuthorCandidates(allItems_, &authorDisplayMap_);
    authorSuggestions_ = core::suggestAuthorsFromLibrary(allItems_, &authorDisplayMap_);
    allVersionStacks_ = buildVersionStacks(allItems_, decisions_, &workMeta_);

    rebuildSmartShelves();
    rebuildAuthors();
    rebuildFacets();
    rebuildSearchCompleter();
    updateAuthorActionButtons();
    applyFilter();
}

void LibraryView::setSmartShelfContext(const std::vector<core::Series>& series,
                                       const QSet<QString>& exactCopyUids) {
    series_ = series;
    exactCopyUids_ = exactCopyUids;
    rebuildSmartShelves();
    applyFilter();
}

namespace {

struct SmartShelfDef {
    const char* key;
    const char* label;
};

constexpr SmartShelfDef kSmartShelves[6] = {
    {"continue", "Продолжить чтение"},
    {"favorites", "Избранное"},
    {"new_week", "Новое за неделю"},
    {"dupes_versions", "Дубликаты и версии"},
    {"incomplete_series", "Неполные серии"},
    {"to_sort", "На разбор"},
};

QString smartShelfDisplayName(const QString& key) {
    for (const auto& def : kSmartShelves) {
        if (key == QLatin1String(def.key)) {
            return QString::fromUtf8(def.label);
        }
    }
    return key;
}

}  // namespace

void LibraryView::rebuildSmartShelves() {
    QSet<QString> continueUids;
    QSet<QString> favUids;
    QSet<QString> newWeekUids;
    QSet<QString> dupesVersionsUids = exactCopyUids_;
    QSet<QString> incompleteUids;
    QSet<QString> toSortUids;

    const qint64 nowSec = QDateTime::currentSecsSinceEpoch();
    constexpr qint64 kWeekSec = 7 * 24 * 60 * 60;

    for (const auto& st : allVersionStacks_) {
        for (const auto& v : st.versions) {
            dupesVersionsUids.insert(v.uid);
        }
    }

    for (const core::Series& s : series_) {
        if (s.hidden || !s.partial) continue;
        for (const core::Slot& sl : s.slotList) {
            if (sl.excluded) continue;
            if (sl.selected.has_value()) {
                incompleteUids.insert(sl.selected->uid);
            } else {
                for (const core::Item& opt : sl.options) {
                    incompleteUids.insert(opt.uid);
                }
            }
        }
    }

    for (const core::Item& it : allItems_) {
        const auto rpIt = readingStates_.constFind(it.uid);
        if (rpIt != readingStates_.constEnd()) {
            if (rpIt->isInProgress()) {
                continueUids.insert(it.uid);
            }
            if (rpIt->favorite) {
                favUids.insert(it.uid);
            }
        }

        // Check if newest page (or folder/archive mtime) is within the last 7 days
        qint64 newestSec = 0;
        for (const core::Page& pg : it.pages) {
            const qint64 pgSec = pg.mtime / 1000000000LL;
            if (pgSec > newestSec) newestSec = pgSec;
        }
        if (newestSec <= 0) {
            const QFileInfo fi(it.path);
            if (fi.exists()) {
                newestSec = fi.lastModified().toSecsSinceEpoch();
            }
        }
        if (newestSec > 0 && (nowSec - newestSec) <= kWeekSec && (nowSec - newestSec) >= -86400) {
            newWeekUids.insert(it.uid);
        }

        const auto mIt = workMeta_.constFind(it.uid);
        const core::WorkMeta* metaPtr = (mIt != workMeta_.constEnd()) ? &mIt.value() : nullptr;
        const bool untagged = core::itemTags(it, metaPtr).isEmpty();
        if (it.author.trimmed().isEmpty() || untagged || !it.conflicts.isEmpty()) {
            toSortUids.insert(it.uid);
        }
    }

    smartShelfMap_.clear();
    smartShelfMap_.insert(QStringLiteral("continue"), continueUids);
    smartShelfMap_.insert(QStringLiteral("favorites"), favUids);
    smartShelfMap_.insert(QStringLiteral("new_week"), newWeekUids);
    smartShelfMap_.insert(QStringLiteral("dupes_versions"), dupesVersionsUids);
    smartShelfMap_.insert(QStringLiteral("incomplete_series"), incompleteUids);
    smartShelfMap_.insert(QStringLiteral("to_sort"), toSortUids);

    if (shelvesList_ == nullptr) return;
    updatingControls_ = true;
    shelvesList_->clear();
    int activeRow = -1;
    for (int i = 0; i < 6; ++i) {
        const QString sk = QString::fromUtf8(kSmartShelves[i].key);
        const QString lbl = QString::fromUtf8(kSmartShelves[i].label);
        const int cnt = smartShelfMap_.value(sk).size();
        auto* li = new QListWidgetItem(QStringLiteral("%1 (%2)").arg(lbl).arg(cnt), shelvesList_);
        li->setData(Qt::UserRole, sk);
        if (sk == activeShelfKey_) {
            activeRow = i;
        }
    }
    if (activeRow >= 0) {
        shelvesList_->setCurrentRow(activeRow);
    } else {
        shelvesList_->clearSelection();
    }
    updatingControls_ = false;
}

void LibraryView::selectSmartShelf(const QString& shelfKey) {
    activeShelfKey_ = shelfKey;
    if (shelvesList_ != nullptr) {
        updatingControls_ = true;
        shelvesList_->clearSelection();
        if (!activeShelfKey_.isEmpty()) {
            for (int i = 0; i < shelvesList_->count(); ++i) {
                if (shelvesList_->item(i)->data(Qt::UserRole).toString() == activeShelfKey_) {
                    shelvesList_->setCurrentRow(i);
                    break;
                }
            }
        }
        updatingControls_ = false;
    }
    applyFilter();
    emit uiStateChanged();
}

int LibraryView::smartShelfCount(const QString& shelfKey) const {
    return smartShelfMap_.value(shelfKey).size();
}

QSet<QString> LibraryView::smartShelfUids(const QString& shelfKey) const {
    return smartShelfMap_.value(shelfKey);
}

void LibraryView::setStackVersionsEnabled(bool enabled) {
    if (stackVersions_ == enabled) {
        return;
    }
    stackVersions_ = enabled;
    if (stackVersionsBtn_ != nullptr) {
        stackVersionsBtn_->blockSignals(true);
        stackVersionsBtn_->setChecked(stackVersions_);
        stackVersionsBtn_->blockSignals(false);
    }
    if (!stackVersions_) {
        expandedStackKeys_.clear();
    }
    applyFilter();
    emit uiStateChanged();
}

void LibraryView::expandVersionStack(const QString& groupKey) {
    if (groupKey.isEmpty()) return;
    expandedStackKeys_.insert(groupKey);
    applyFilter();
}

void LibraryView::collapseAllVersionStacks() {
    expandedStackKeys_.clear();
    applyFilter();
}

std::optional<VersionStackGroup> LibraryView::findVersionStack(const QString& groupKey) const {
    for (const auto& g : visibleVersionStacks_) {
        if (g.groupKey == groupKey) return g;
    }
    for (const auto& g : allVersionStacks_) {
        if (g.groupKey == groupKey) return g;
    }
    return std::nullopt;
}

void LibraryView::setOrderCenterCount(int count) {
    if (orderCenterBtn_ == nullptr) return;
    orderCenterBtn_->setText(
        count > 0 ? QStringLiteral("Навести порядок · %1").arg(count) : QStringLiteral("Порядок ✓"));
}

void LibraryView::setSemanticSearchHook(SemanticSearchHook hook) {
    semanticSearchHook_ = std::move(hook);
}

void LibraryView::setSemanticSearchEnabled(bool enabled) {
    if (semanticToggleBtn_ != nullptr && semanticToggleBtn_->isChecked() != enabled) {
        semanticToggleBtn_->setChecked(enabled);
    }
}

void LibraryView::rebuildSearchCompleter() {
    QSet<QString> authorSet;
    for (auto it = authorDisplayMap_.constBegin(); it != authorDisplayMap_.constEnd(); ++it) {
        if (!it.value().trimmed().isEmpty()) {
            authorSet.insert(it.value().trimmed());
        }
    }
    for (auto it = authorAltNames_.constBegin(); it != authorAltNames_.constEnd(); ++it) {
        for (const QString& alt : it.value()) {
            if (!alt.trimmed().isEmpty()) {
                authorSet.insert(alt.trimmed());
            }
        }
    }
    knownAuthors_ = authorSet.values();
    knownAuthors_.sort(Qt::CaseInsensitive);

    QSet<QString> tagSet;
    for (const core::Item& it : allItems_) {
        const auto mIt = workMeta_.constFind(it.uid);
        const core::WorkMeta* metaPtr = (mIt != workMeta_.constEnd()) ? &mIt.value() : nullptr;
        for (const QString& t : core::itemTags(it, metaPtr)) {
            if (!t.isEmpty()) {
                tagSet.insert(t);
            }
        }
    }
    knownTags_ = tagSet.values();
    knownTags_.sort(Qt::CaseInsensitive);

    QStringList completions = knownAuthors_;
    for (const QString& t : knownTags_) {
        completions.append(QLatin1Char('#') + t);
    }
    completions.removeDuplicates();
    if (searchCompleterModel_ != nullptr) {
        searchCompleterModel_->setStringList(completions);
    }
}

void LibraryView::addIncludeTagFilter(const QString& tag) {
    const QStringList normList = core::normalizeTags(tag);
    if (normList.isEmpty()) return;
    const QString normTag = normList.first();
    if (includeTags_.contains(normTag)) return;
    includeTags_.append(normTag);
    applyFilter();
    emit uiStateChanged();
}

void LibraryView::addExcludeTagFilter(const QString& tag) {
    const QStringList normList = core::normalizeTags(tag);
    if (normList.isEmpty()) return;
    const QString normTag = normList.first();
    if (excludeTags_.contains(normTag)) return;
    excludeTags_.append(normTag);
    applyFilter();
    emit uiStateChanged();
}

void LibraryView::rebuildFilterChips() {
    if (chipsBar_ == nullptr || chipsLayout_ == nullptr) return;

    for (QPushButton* btn : activeFilterChips_) {
        chipsLayout_->removeWidget(btn);
        btn->deleteLater();
    }
    activeFilterChips_.clear();

    auto addChip = [&](const QString& text, std::function<void()> onRemove) {
        auto* chip = makeButton(
            text + QStringLiteral("  ×"),
            std::move(onRemove),
            {},
            QStringLiteral("mini"),
            QStringLiteral("Нажмите, чтобы снять этот фильтр"),
            chipsBar_);
        chipsLayout_->insertWidget(static_cast<int>(activeFilterChips_.size()), chip);
        activeFilterChips_.push_back(chip);
    };

    if (!activeShelfKey_.isEmpty()) {
        addChip(QStringLiteral("Полка: %1").arg(smartShelfDisplayName(activeShelfKey_)), [this]() {
            selectSmartShelf({});
        });
    }

    if (selectedAuthorKeys_.size() >= 2) {
        addChip(QStringLiteral("Авторов: %1").arg(selectedAuthorKeys_.size()), [this]() {
            selectAuthorKey(QStringLiteral("__all__"));
        });
    } else if (currentAuthorKey_ == QLatin1String("__none__")) {
        addChip(QStringLiteral("Автор: Без автора"), [this]() {
            selectAuthorKey(QStringLiteral("__all__"));
        });
    } else if (!currentAuthorKey_.isEmpty() && currentAuthorKey_ != QLatin1String("__all__")) {
        const QString disp = authorDisplayMap_.value(currentAuthorKey_, currentAuthorKey_);
        addChip(QStringLiteral("Автор: %1").arg(disp), [this]() {
            selectAuthorKey(QStringLiteral("__all__"));
        });
    }

    if (statusCombo_->currentData().toString() != QLatin1String("all")) {
        addChip(QStringLiteral("Статус: %1").arg(statusCombo_->currentText()), [this]() {
            statusCombo_->setCurrentIndex(0);
        });
    }
    if (langCombo_->currentData().toString() != QLatin1String("all")) {
        addChip(QStringLiteral("Язык: %1").arg(langCombo_->currentText()), [this]() {
            langCombo_->setCurrentIndex(0);
        });
    }
    if (formatCombo_->currentData().toString() != QLatin1String("all")) {
        addChip(QStringLiteral("Формат: %1").arg(formatCombo_->currentText()), [this]() {
            formatCombo_->setCurrentIndex(0);
        });
    }
    if (minPagesSpin_->value() > 0) {
        addChip(QStringLiteral("От %1 стр.").arg(minPagesSpin_->value()), [this]() {
            minPagesSpin_->setValue(0);
        });
    }
    if (maxPagesSpin_->value() > 0) {
        addChip(QStringLiteral("До %1 стр.").arg(maxPagesSpin_->value()), [this]() {
            maxPagesSpin_->setValue(0);
        });
    }
    for (const QString& t : includeTags_) {
        addChip(QStringLiteral("#%1").arg(t), [this, t]() {
            includeTags_.removeAll(t);
            applyFilter();
            emit uiStateChanged();
        });
    }
    for (const QString& t : excludeTags_) {
        addChip(QStringLiteral("-%1").arg(t), [this, t]() {
            excludeTags_.removeAll(t);
            applyFilter();
            emit uiStateChanged();
        });
    }

    chipsBar_->setVisible(!activeFilterChips_.empty());
}

void LibraryView::rebuildAuthors() {
    updatingControls_ = true;
    const QString prevKey = currentAuthorKey_;

    QHash<QString, int> counts;
    int noAuthorCount = 0;
    for (const core::Item& it : allItems_) {
        if (it.author.isEmpty()) {
            ++noAuthorCount;
        } else {
            counts[core::canonicalAuthorKey(it.author)] += 1;
        }
    }

    QStringList authorKeys = counts.keys();
    std::sort(authorKeys.begin(), authorKeys.end(), [&](const QString& a, const QString& b) {
        return core::natural(authorDisplayMap_.value(a, a)) < core::natural(authorDisplayMap_.value(b, b));
    });

    authorsList_->clear();
    auto addEntry = [&](const QString& label, const QString& keyVal) {
        auto* li = new QListWidgetItem(label, authorsList_);
        li->setData(Qt::UserRole, keyVal);
    };

    addEntry(QStringLiteral("Все работы (%1)").arg(allItems_.size()), QStringLiteral("__all__"));
    if (noAuthorCount > 0) {
        addEntry(QStringLiteral("Без автора (%1)").arg(noAuthorCount), QStringLiteral("__none__"));
    }
    for (const QString& ak : authorKeys) {
        addEntry(QStringLiteral("%1 (%2)").arg(authorDisplayMap_.value(ak, ak)).arg(counts.value(ak)), ak);
    }

    int targetRow = 0;
    for (int i = 0; i < authorsList_->count(); ++i) {
        if (authorsList_->item(i)->data(Qt::UserRole).toString() == prevKey) {
            targetRow = i;
            break;
        }
    }
    authorsList_->setCurrentRow(targetRow);
    selectedAuthorKeys_.clear();
    if (authorsList_->item(targetRow) != nullptr) {
        currentAuthorKey_ = authorsList_->item(targetRow)->data(Qt::UserRole).toString();
        if (currentAuthorKey_ != QLatin1String("__all__") && currentAuthorKey_ != QLatin1String("__none__")) {
            selectedAuthorKeys_ = {currentAuthorKey_};
        }
    } else {
        currentAuthorKey_ = QStringLiteral("__all__");
    }
    updatingControls_ = false;
}

void LibraryView::updateAuthorActionButtons() {
    if (!duplicatePairs_.empty()) {
        dupesBtn_->setText(QStringLiteral("Дубли · %1").arg(duplicatePairs_.size()));
        dupesBtn_->show();
    } else {
        dupesBtn_->hide();
    }

    if (!authorSuggestions_.empty()) {
        suggestBtn_->setText(QStringLiteral("Подсказки авторов · %1").arg(authorSuggestions_.size()));
        suggestBtn_->show();
    } else {
        suggestBtn_->hide();
    }

    if (selectedAuthorKeys_.size() >= 2) {
        mergeSelBtn_->setText(QStringLiteral("Объединить выбранных (%1)").arg(selectedAuthorKeys_.size()));
        mergeSelBtn_->show();
    } else {
        mergeSelBtn_->hide();
    }
}

void LibraryView::rebuildFacets() {
    updatingControls_ = true;
    const QString prevLang = langCombo_->currentData().toString();
    const core::SearchFacets facets = core::collectFacets(allItems_, &workMeta_);

    langCombo_->clear();
    langCombo_->addItem(QStringLiteral("Любой язык"), QStringLiteral("all"));
    langCombo_->addItem(QStringLiteral("Без языка"), QStringLiteral("__none__"));
    for (const QString& l : facets.languages) {
        langCombo_->addItem(l, l);
    }
    const int langIdx = langCombo_->findData(prevLang);
    langCombo_->setCurrentIndex(langIdx >= 0 ? langIdx : 0);
    updatingControls_ = false;
}

void LibraryView::applyFilter() {
    core::SearchFilter flt;
    flt.query = searchEdit_->text();
    if (selectedAuthorKeys_.size() >= 2) {
        flt.authorKeys = selectedAuthorKeys_;
    } else {
        flt.authorKey = currentAuthorKey_;
    }
    flt.status = statusCombo_->currentData().toString();
    flt.lang = langCombo_->currentData().toString();
    flt.fmt = formatCombo_->currentData().toString();
    if (minPagesSpin_->value() > 0) flt.minPages = minPagesSpin_->value();
    if (maxPagesSpin_->value() > 0) flt.maxPages = maxPagesSpin_->value();
    flt.includeTags = includeTags_;
    flt.excludeTags = excludeTags_;
    flt.sortBy = sortCombo_->currentData().toString();

    bool usedSemantic = false;
    if (semanticToggleBtn_ != nullptr && semanticToggleBtn_->isChecked() &&
        semanticSearchHook_ && !flt.query.trimmed().isEmpty()) {
        if (auto semItems = semanticSearchHook_(flt, workMeta_, readyUids_, authorDisplayMap_, authorAltNames_);
            semItems.has_value()) {
            visibleItems_ = std::move(*semItems);
            usedSemantic = true;
        }
    }
    if (!usedSemantic) {
        visibleItems_ = core::filterAndSort(
            allItems_, flt, &workMeta_, &readyUids_, &authorDisplayMap_,
            authorAltNames_.isEmpty() ? nullptr : &authorAltNames_,
            chronologyState_.ranks.isEmpty() ? nullptr : &chronologyState_.ranks);
    }

    if (!activeShelfKey_.isEmpty()) {
        const QSet<QString> allowed = smartShelfUids(activeShelfKey_);
        std::vector<core::Item> shelfFiltered;
        shelfFiltered.reserve(visibleItems_.size());
        for (const core::Item& it : visibleItems_) {
            if (allowed.contains(it.uid)) {
                shelfFiltered.push_back(it);
            }
        }
        visibleItems_ = std::move(shelfFiltered);
    }

    visibleVersionStacks_ = buildVersionStacks(visibleItems_, decisions_, &workMeta_);

    QHash<QString, const VersionStackGroup*> stackByRepUid;
    QSet<QString> collapsedNonRepUids;
    if (stackVersions_) {
        for (const auto& g : visibleVersionStacks_) {
            if (expandedStackKeys_.contains(g.groupKey)) {
                continue;
            }
            stackByRepUid.insert(g.representative.uid, &g);
            for (const auto& v : g.versions) {
                if (v.uid != g.representative.uid) {
                    collapsedNonRepUids.insert(v.uid);
                }
            }
        }
    }

    grid_->clear();
    for (int i = 0; i < static_cast<int>(visibleItems_.size()); ++i) {
        const core::Item& it = visibleItems_[static_cast<std::size_t>(i)];
        if (collapsedNonRepUids.contains(it.uid)) {
            continue;
        }
        auto* card = new QListWidgetItem(grid_);
        const QString dispAuth =
            it.author.isEmpty() ? QString()
                                : authorDisplayMap_.value(core::canonicalAuthorKey(it.author), it.author);
        const QString displayTitle = formatCardDisplayTitle(it);
        const QString chapterBadge = formatCardChapterBadge(it);
        const QString rawName = core::winFileName(it.path);
        const auto metaIt = workMeta_.constFind(it.uid);
        const QString relDate = (metaIt != workMeta_.constEnd()) ? metaIt->releaseDate.trimmed() : QString();
        const QString chronoSrc = chronologyState_.sources.value(it.uid);

        QStringList details{displayTitle};
        if (!chapterBadge.isEmpty()) {
            details.append(QStringLiteral("Главы / том  ·  ") + chapterBadge);
        }
        if (!relDate.isEmpty()) {
            details.append(chronoSrc.isEmpty()
                               ? QStringLiteral("Дата выхода  ·  %1").arg(relDate)
                               : QStringLiteral("Дата выхода  ·  %1 (%2)").arg(relDate, chronoSrc));
        }
        if (!rawName.isEmpty() && rawName.compare(displayTitle, Qt::CaseInsensitive) != 0) {
            details.append(QStringLiteral("Файл / папка  ·  ") + rawName);
        }
        QStringList metaBits;
        metaBits.append(QStringLiteral("%1 стр.").arg(it.pages.size()));
        if (!it.lang.isEmpty()) metaBits.append(it.lang);
        metaBits.append(dispAuth.isEmpty() ? QStringLiteral("Без автора") : dispAuth);
        details.append(metaBits.join(QStringLiteral("  ·  ")));

        if (it.xml.contains(QStringLiteral("harvester_id"))) {
            const QString id = it.xml.value(QStringLiteral("harvester_id")).toString();
            const auto info = it.comicInfo();
            if (!id.isEmpty()) details.append(QStringLiteral("Публикация  ·  ") + id);
            if (!info.series.isEmpty()) {
                const bool gallery = id.startsWith(QStringLiteral("gid:")) ||
                    (id.isEmpty() && core::classifyXmlMetadata(info) == core::XmlMetadataKind::Gallery);
                details.append((gallery ? QStringLiteral("Фандом  ·  ") : QStringLiteral("Серия  ·  ")) + info.series);
            }
            if (!it.translator.isEmpty()) details.append(QStringLiteral("Группа перевода  ·  ") + it.translator);
            if (!info.urls.isEmpty()) details.append(QStringLiteral("Web  ·  ") + info.urls.join(QStringLiteral(", ")));
        }
        // XML and filenames are untrusted. Qt tooltips can otherwise render supplied HTML.
        card->setToolTip(QStringLiteral("<div>") +
                         details.join(QLatin1Char('\n')).toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br>")) +
                         QStringLiteral("</div>"));
        card->setData(kRoleIndex, i);
        card->setData(kRoleInReady, readyUids_.contains(it.uid));
        card->setData(kRoleAuthorDisplay, dispAuth);
        card->setData(kRoleReleaseDate, relDate);
        card->setData(kRoleChronoSource, chronoSrc);
        const auto rpIt = readingStates_.constFind(it.uid);
        if (rpIt != readingStates_.constEnd()) {
            card->setData(kRoleProgress, rpIt->progressFraction());
            card->setData(kRoleFavorite, rpIt->favorite);
            card->setData(kRoleBookmarkCount, static_cast<int>(rpIt->bookmarks.size()));
        } else {
            card->setData(kRoleProgress, 0.0);
            card->setData(kRoleFavorite, false);
            card->setData(kRoleBookmarkCount, 0);
        }
        if (const auto stIt = stackByRepUid.constFind(it.uid); stIt != stackByRepUid.constEnd()) {
            const VersionStackGroup* g = stIt.value();
            card->setData(kRoleStackKey, g->groupKey);
            card->setData(kRoleStackCount, static_cast<int>(g->versions.size()));
            card->setData(kRoleStackLanguages, g->languages.join(QStringLiteral("/")));
            card->setData(kRoleStackPinned, g->isPinned);
            card->setData(kRoleStackReason, g->ranking.summary);
        } else {
            card->setData(kRoleStackKey, QString());
            card->setData(kRoleStackCount, 1);
            card->setData(kRoleStackLanguages, QString());
            card->setData(kRoleStackPinned, false);
            card->setData(kRoleStackReason, QString());
        }
    }

    summaryLabel_->setText(
        stackVersions_
            ? QStringLiteral("Показано карточек: %1 (работ: %2 из %3)")
                  .arg(grid_->count())
                  .arg(visibleItems_.size())
                  .arg(allItems_.size())
            : QStringLiteral("Показано: %1 из %2").arg(visibleItems_.size()).arg(allItems_.size()));

    // Author / filtered-view chronology status & 1-click verify buttons (no Builder required!)
    const bool hasMultiple = visibleItems_.size() >= 2;
    const bool isAuthorFocused =
        (!currentAuthorKey_.isEmpty() && currentAuthorKey_ != QLatin1String("__all__") &&
         currentAuthorKey_ != QLatin1String("__none__")) ||
        selectedAuthorKeys_.size() == 1;
    if (chronoSortBtn_ != nullptr && chronoCompareBtn_ != nullptr && chronoStatusLabel_ != nullptr) {
        if (hasMultiple) {
            int verifiedCount = 0;
            for (const core::Item& it : visibleItems_) {
                const bool hasRank = chronologyState_.ranks.value(it.uid, 0) > 0;
                const auto mIt = workMeta_.constFind(it.uid);
                const bool hasDate = (mIt != workMeta_.constEnd() && !mIt->releaseDate.trimmed().isEmpty());
                if (hasRank || hasDate) {
                    ++verifiedCount;
                }
            }
            if (verifiedCount == static_cast<int>(visibleItems_.size())) {
                chronoStatusLabel_->setText(QStringLiteral("· Хронология проверена (%1/%2)")
                                                .arg(verifiedCount)
                                                .arg(visibleItems_.size()));
            } else if (verifiedCount > 0) {
                chronoStatusLabel_->setText(QStringLiteral("· Хронология: %1 из %2")
                                                .arg(verifiedCount)
                                                .arg(visibleItems_.size()));
            } else {
                chronoStatusLabel_->setText(QStringLiteral("· Хронология ещё не проверена"));
            }
            chronoStatusLabel_->show();
            const QString ctx = currentContextLabel();
            chronoSortBtn_->setText(
                (isAuthorFocused && !ctx.isEmpty())
                    ? QStringLiteral("Выстроить хронологию (%1)").arg(ctx.left(24))
                    : QStringLiteral("Выстроить хронологию"));
            chronoSortBtn_->show();
            chronoCompareBtn_->show();
        } else {
            chronoStatusLabel_->hide();
            chronoSortBtn_->hide();
            chronoCompareBtn_->hide();
        }
    }

    updateFilterBadge();
    rebuildFilterChips();
}

void LibraryView::setChronologyState(const core::ChronologyState& state) {
    chronologyState_ = state;
    applyFilter();
}

void LibraryView::updateChronologyMetadata(const QMap<QString, core::WorkMeta>& workMeta,
                                           const core::ChronologyState& state) {
    QSet<QString> prevSelUids;
    for (const core::Item& it : selectedItems()) {
        prevSelUids.insert(it.uid);
    }
    const int prevScroll = (grid_ && grid_->verticalScrollBar()) ? grid_->verticalScrollBar()->value() : 0;

    workMeta_ = workMeta;
    chronologyState_ = state;
    applyFilter();

    if (!prevSelUids.isEmpty() && grid_ != nullptr) {
        grid_->blockSignals(true);
        for (int r = 0; r < grid_->count(); ++r) {
            QListWidgetItem* li = grid_->item(r);
            if (li == nullptr) continue;
            const int idx = li->data(kRoleIndex).toInt();
            if (idx >= 0 && static_cast<std::size_t>(idx) < visibleItems_.size() &&
                prevSelUids.contains(visibleItems_[static_cast<std::size_t>(idx)].uid)) {
                li->setSelected(true);
            }
        }
        grid_->blockSignals(false);
    }
    if (grid_ && grid_->verticalScrollBar()) {
        grid_->verticalScrollBar()->setValue(prevScroll);
    }
}

void LibraryView::setSortBy(const QString& sortCode) {
    if (sortCombo_ == nullptr) return;
    const int idx = sortCombo_->findData(sortCode);
    if (idx < 0) return;
    if (sortCombo_->currentIndex() != idx) {
        sortCombo_->setCurrentIndex(idx);
    } else {
        applyFilter();
    }
}

QString LibraryView::currentContextLabel() const {
    if (selectedAuthorKeys_.size() == 1) {
        return authorDisplayMap_.value(selectedAuthorKeys_.first(), selectedAuthorKeys_.first());
    }
    if (!currentAuthorKey_.isEmpty() && currentAuthorKey_ != QLatin1String("__all__") &&
        currentAuthorKey_ != QLatin1String("__none__")) {
        return authorDisplayMap_.value(currentAuthorKey_, currentAuthorKey_);
    }
    return QString();
}

void LibraryView::updateFilterBadge() {
    int activeCount = 0;
    if (statusCombo_->currentData().toString() != QLatin1String("all")) ++activeCount;
    if (langCombo_->currentData().toString() != QLatin1String("all")) ++activeCount;
    if (formatCombo_->currentData().toString() != QLatin1String("all")) ++activeCount;
    if (minPagesSpin_->value() > 0) ++activeCount;
    if (maxPagesSpin_->value() > 0) ++activeCount;
    activeCount += static_cast<int>(includeTags_.size() + excludeTags_.size());

    filterToggleBtn_->setText(
        activeCount > 0 ? QStringLiteral("Фильтры (%1)").arg(activeCount) : QStringLiteral("Фильтры"));
}

void LibraryView::toggleFilterPanel() {
    filterPanel_->setVisible(!filterPanel_->isVisible());
}

void LibraryView::resetFilters() {
    updatingControls_ = true;
    searchEdit_->clear();
    statusCombo_->setCurrentIndex(0);
    langCombo_->setCurrentIndex(0);
    formatCombo_->setCurrentIndex(0);
    minPagesSpin_->setValue(0);
    maxPagesSpin_->setValue(0);
    includeTags_.clear();
    excludeTags_.clear();
    activeShelfKey_.clear();
    if (shelvesList_ != nullptr) {
        shelvesList_->clearSelection();
    }
    currentAuthorKey_ = QStringLiteral("__all__");
    selectedAuthorKeys_.clear();
    if (authorsList_->count() > 0) {
        authorsList_->clearSelection();
        authorsList_->setCurrentRow(0);
    }
    updatingControls_ = false;
    updateAuthorActionButtons();
    applyFilter();
    emit uiStateChanged();
}

LibraryUiState LibraryView::uiState() const {
    LibraryUiState st;
    st.authorKey = currentAuthorKey_;
    st.query = searchEdit_->text();
    st.sortBy = sortCombo_->currentData().toString();
    st.status = statusCombo_->currentData().toString();
    st.lang = langCombo_->currentData().toString();
    st.fmt = formatCombo_->currentData().toString();
    st.minPages = minPagesSpin_->value();
    st.maxPages = maxPagesSpin_->value();
    st.includeTags = includeTags_;
    st.excludeTags = excludeTags_;
    st.stackVersions = stackVersions_;
    return st;
}

void LibraryView::restoreUiState(const LibraryUiState& state) {
    updatingControls_ = true;
    currentAuthorKey_ = state.authorKey.isEmpty() ? QStringLiteral("__all__") : state.authorKey;
    selectedAuthorKeys_.clear();
    if (currentAuthorKey_ != QLatin1String("__all__") && currentAuthorKey_ != QLatin1String("__none__")) {
        selectedAuthorKeys_ = {currentAuthorKey_};
    }
    searchEdit_->setText(state.query);
    if (const int i = sortCombo_->findData(state.sortBy); i >= 0) sortCombo_->setCurrentIndex(i);
    if (const int i = statusCombo_->findData(state.status); i >= 0) statusCombo_->setCurrentIndex(i);
    if (const int i = langCombo_->findData(state.lang); i >= 0) langCombo_->setCurrentIndex(i);
    if (const int i = formatCombo_->findData(state.fmt); i >= 0) formatCombo_->setCurrentIndex(i);
    minPagesSpin_->setValue(std::max(0, state.minPages));
    maxPagesSpin_->setValue(std::max(0, state.maxPages));
    includeTags_ = state.includeTags;
    excludeTags_ = state.excludeTags;
    stackVersions_ = state.stackVersions;
    if (stackVersionsBtn_ != nullptr) {
        stackVersionsBtn_->setChecked(stackVersions_);
    }

    authorsList_->clearSelection();
    for (int i = 0; i < authorsList_->count(); ++i) {
        if (authorsList_->item(i)->data(Qt::UserRole).toString() == currentAuthorKey_) {
            authorsList_->setCurrentRow(i);
            break;
        }
    }
    updatingControls_ = false;
    updateAuthorActionButtons();
    applyFilter();
}

QString LibraryView::selectedAuthorKey() const {
    return currentAuthorKey_;
}

QStringList LibraryView::selectedAuthorKeys() const {
    return selectedAuthorKeys_;
}

void LibraryView::selectAuthorKey(const QString& authorKey) {
    currentAuthorKey_ = authorKey.isEmpty() ? QStringLiteral("__all__") : authorKey;
    selectedAuthorKeys_.clear();
    if (currentAuthorKey_ != QLatin1String("__all__") && currentAuthorKey_ != QLatin1String("__none__")) {
        selectedAuthorKeys_ = {currentAuthorKey_};
    }
    updatingControls_ = true;
    authorsList_->clearSelection();
    for (int i = 0; i < authorsList_->count(); ++i) {
        if (authorsList_->item(i)->data(Qt::UserRole).toString() == currentAuthorKey_) {
            authorsList_->setCurrentRow(i);
            break;
        }
    }
    updatingControls_ = false;
    updateAuthorActionButtons();
    applyFilter();
    emit uiStateChanged();
}

std::vector<core::Item> LibraryView::selectedItems() const {
    std::vector<core::Item> out;
    for (int r = 0; r < grid_->count(); ++r) {
        QListWidgetItem* li = grid_->item(r);
        if (li == nullptr || !li->isSelected()) continue;
        const int idx = li->data(kRoleIndex).toInt();
        if (idx >= 0 && static_cast<std::size_t>(idx) < visibleItems_.size()) {
            out.push_back(visibleItems_[static_cast<std::size_t>(idx)]);
        }
    }
    return out;
}

}  // namespace mma::ui
