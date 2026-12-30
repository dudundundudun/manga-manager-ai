#include "ui/graph_view.hpp"

#include "core/authors.hpp"
#include "core/parser.hpp"
#include "core/win_paths.hpp"
#include "ui/style.hpp"

#include <QColor>
#include <QContextMenuEvent>
#include <QDialog>
#include <QFont>
#include <QFontMetrics>
#include <QFormLayout>
#include <QGraphicsSceneMouseEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPathStroker>
#include <QPen>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSet>
#include <QShowEvent>
#include <QStyle>
#include <QStyleOptionGraphicsItem>
#include <QTextLayout>
#include <QTextOption>
#include <QUuid>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <set>

namespace mma::ui {

namespace {

struct EdgeVisualStyle {
    const char* colorHex;
    Qt::PenStyle penStyle;
    const char* labelUtf8;
};

EdgeVisualStyle edgeStyleForKind(const QString& kind) {
    if (kind == QLatin1String("sequel")) {
        return {"#ff6e84", Qt::SolidLine, "продолжение"};
    }
    if (kind == QLatin1String("extra")) {
        return {kColorGold, Qt::DashLine, "бонус / экстра"};
    }
    if (kind == QLatin1String("alt")) {
        return {kColorMint, Qt::DotLine, "другая версия"};
    }
    return {"#8ba2d0", Qt::DashDotLine, "связано"};
}

QFont graphFont(int pixelSize, bool bold = false) {
    QFont font(QStringLiteral("Segoe UI"));
    font.setPixelSize(pixelSize);
    if (bold) {
        font.setWeight(QFont::DemiBold);
    }
    return font;
}

QString collapseWhitespace(const QString& s) {
    return s.simplified();
}

}  // namespace

// ============================================================================
// NodeGraphicsItem
// ============================================================================

NodeGraphicsItem::NodeGraphicsItem(const core::GraphNode& node,
                                   std::function<void()> onMove,
                                   std::function<void(const core::GraphNode&)> onDoubleClick)
    : node_(node),
      onMove_(std::move(onMove)),
      onDoubleClick_(std::move(onDoubleClick)) {
    if (node_.item.has_value() && !node_.missing) {
        cover_ = loadCoverPixmap(*node_.item, 72, 96);
    }
    setAcceptHoverEvents(true);
    setFlags(QGraphicsItem::ItemIsMovable | QGraphicsItem::ItemIsSelectable |
             QGraphicsItem::ItemSendsGeometryChanges);
    setCacheMode(QGraphicsItem::DeviceCoordinateCache);
    setZValue(2.0);

    QString tip = node_.title + QLatin1Char('\n') +
                  (node_.author.isEmpty() ? QStringLiteral("Без автора") : node_.author);
    tip += node_.missing ? QStringLiteral("\nГлава отсутствует на диске")
                         : QStringLiteral("\n%1 стр.").arg(node_.pages);
    if (!node_.note.isEmpty()) {
        tip += QLatin1Char('\n') + node_.note;
    }
    setToolTip(tip);
}

NodeGraphicsItem::~NodeGraphicsItem() {
    onMove_ = {};
    for (EdgeGraphicsItem* e : edges) {
        if (e != nullptr) {
            e->detachNode(this);
        }
    }
    edges.clear();
}

QRectF NodeGraphicsItem::boundingRect() const {
    return QRectF(-4.0, -4.0, kGraphNodeW + 8.0, kGraphNodeH + 8.0);
}

QPointF NodeGraphicsItem::centerTop() const {
    return scenePos() + QPointF(kGraphNodeW / 2.0, 0.0);
}

QPointF NodeGraphicsItem::centerBottom() const {
    return scenePos() + QPointF(kGraphNodeW / 2.0, static_cast<double>(kGraphNodeH));
}

void NodeGraphicsItem::setLinkVisualState(LinkVisualState state, const QString& badgeHint) {
    if (linkState_ == state && linkBadgeHint_ == badgeHint) {
        return;
    }
    linkState_ = state;
    linkBadgeHint_ = badgeHint;
    update();
}

bool NodeGraphicsItem::isPointOnLinkPort(const QPointF& localPos) const noexcept {
    const QPointF port(kGraphNodeW / 2.0, static_cast<double>(kGraphNodeH) - 3.0);
    const QPointF delta = localPos - port;
    return (delta.x() * delta.x() + delta.y() * delta.y()) <= (13.0 * 13.0);
}

QPointF NodeGraphicsItem::linkPortScenePos() const {
    return scenePos() + QPointF(kGraphNodeW / 2.0, static_cast<double>(kGraphNodeH) - 3.0);
}

QVariant NodeGraphicsItem::itemChange(GraphicsItemChange change, const QVariant& value) {
    if (change == QGraphicsItem::ItemPositionHasChanged) {
        for (EdgeGraphicsItem* e : edges) {
            if (e != nullptr) e->syncGeometry();
        }
        if (onMove_) {
            onMove_();
        }
    } else if (change == QGraphicsItem::ItemSelectedHasChanged) {
        for (EdgeGraphicsItem* e : edges) {
            if (e != nullptr) e->update();
        }
    }
    return QGraphicsItem::itemChange(change, value);
}

void NodeGraphicsItem::mouseDoubleClickEvent(QGraphicsSceneMouseEvent* event) {
    if (onDoubleClick_) {
        onDoubleClick_(node_);
    }
    QGraphicsItem::mouseDoubleClickEvent(event);
}

void NodeGraphicsItem::paint(QPainter* painter,
                             const QStyleOptionGraphicsItem* option,
                             QWidget* /*widget*/) {
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setRenderHint(QPainter::SmoothPixmapTransform);

    const bool selected = isSelected();
    const bool missing = node_.missing;
    const bool hovered = (option != nullptr) && ((option->state & QStyle::State_MouseOver) != 0);

    QColor fill = selected  ? QColor(QStringLiteral("#28223f"))
                  : missing ? QColor(QStringLiteral("#241f1b"))
                  : hovered ? QColor(QStringLiteral("#22273a"))
                            : QColor(QString::fromUtf8(kColorCard));
    QColor outline = missing                  ? QColor(QString::fromUtf8(kColorGold))
                     : (selected || hovered)  ? QColor(QString::fromUtf8(kColorPurple))
                                              : QColor(QStringLiteral("#3a425b"));
    double penWidth = selected ? 2.0 : 1.2;
    Qt::PenStyle penStyle = missing ? Qt::DashLine : Qt::SolidLine;

    if (linkState_ == LinkVisualState::Source) {
        fill = QColor(QStringLiteral("#23274a"));
        outline = QColor(QStringLiteral("#7a9dff"));
        penWidth = 2.6;
        penStyle = Qt::SolidLine;
    } else if (linkState_ == LinkVisualState::ValidTarget) {
        fill = QColor(QStringLiteral("#182f29"));
        outline = QColor(QString::fromUtf8(kColorMint));
        penWidth = 2.6;
        penStyle = Qt::SolidLine;
    } else if (linkState_ == LinkVisualState::InvalidTarget) {
        fill = QColor(QStringLiteral("#331b21"));
        outline = QColor(QStringLiteral("#ff6e7a"));
        penWidth = 2.6;
        penStyle = Qt::DashLine;
    }

    painter->setBrush(fill);
    painter->setPen(QPen(outline, penWidth, penStyle));
    painter->drawRoundedRect(QRectF(0.0, 0.0, kGraphNodeW, kGraphNodeH), 12.0, 12.0);

    // Cover box (72 x 96)
    const QRectF coverRect(10.0, 10.0, 72.0, 96.0);
    QPainterPath clip;
    clip.addRoundedRect(coverRect, 6.0, 6.0);
    painter->save();
    painter->setClipPath(clip);
    painter->fillRect(coverRect, QColor(QStringLiteral("#10131e")));
    if (!cover_.isNull()) {
        const QPointF pt = coverRect.center() - QPointF(cover_.width() / 2.0, cover_.height() / 2.0);
        painter->drawPixmap(pt, cover_);
    } else {
        painter->setFont(graphFont(24, true));
        painter->setPen(QColor(QString::fromUtf8(missing ? kColorGold : kColorMuted)));
        painter->drawText(coverRect, Qt::AlignCenter,
                          missing ? QStringLiteral("?") : QStringLiteral("—"));
    }
    painter->restore();

    // Badge + selection dot + language label
    const double left = 94.0;
    const double width = kGraphNodeW - 106.0;
    painter->setFont(graphFont(12, true));
    const QFontMetrics fm = painter->fontMetrics();
    const QString badgeText =
        fm.elidedText(node_.badge.isEmpty() ? QStringLiteral("Манга") : node_.badge,
                      Qt::ElideRight, static_cast<int>(width - 58.0));
    const QRectF tagRect(left, 10.0, fm.horizontalAdvance(badgeText) + 16.0, 22.0);
    painter->setPen(Qt::NoPen);
    painter->setBrush(QColor(missing ? QStringLiteral("#45321e") : QStringLiteral("#362e56")));
    painter->drawRoundedRect(tagRect, 6.0, 6.0);
    painter->setPen(QColor(missing ? QString::fromUtf8(kColorGold) : QStringLiteral("#d2c3ff")));
    painter->drawText(tagRect, Qt::AlignCenter, badgeText);

    if (selected) {
        painter->setPen(Qt::NoPen);
        painter->setBrush(QColor(QStringLiteral("#ff7088")));
        painter->drawEllipse(QPointF(kGraphNodeW - 18.0, 21.0), 5.0, 5.0);
    }
    if (!node_.lang.isEmpty()) {
        painter->setPen(QColor(QString::fromUtf8(kColorMint)));
        const double langX = kGraphNodeW - (selected ? 76.0 : 58.0);
        painter->drawText(QRectF(langX, 10.0, 46.0, 22.0), Qt::AlignRight | Qt::AlignVCenter,
                          fm.elidedText(node_.lang, Qt::ElideRight, 46));
    }

    // Two-line title with CJK/long-filename wrapping via QTextLayout
    painter->setFont(graphFont(15, true));
    painter->setPen(QColor(QString::fromUtf8(missing ? kColorGold : kColorText)));
    QString title = collapseWhitespace(node_.title);
    if (node_.item.has_value() && !node_.item->number.isEmpty()) {
        const QString suffix = QStringLiteral(" · ") + node_.item->number;
        if (title.endsWith(suffix)) {
            title.chop(suffix.size());
        }
    }
    QTextLayout textLayout(title, painter->font());
    QTextOption textOpt;
    textOpt.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    textLayout.setTextOption(textOpt);
    textLayout.beginLayout();
    QTextLine line = textLayout.createLine();
    if (line.isValid()) {
        line.setLineWidth(width);
        line.draw(painter, QPointF(left, 35.0));
        const QString rest = title.mid(line.textLength()).trimmed();
        if (!rest.isEmpty()) {
            painter->drawText(
                QRectF(left, 56.0, width, 22.0), Qt::AlignVCenter | Qt::AlignLeft,
                painter->fontMetrics().elidedText(rest, Qt::ElideRight, static_cast<int>(width)));
        }
    }
    textLayout.endLayout();

    // Horizontal divider & metadata row
    painter->setPen(QColor(QStringLiteral("#363d52")));
    painter->drawLine(QPointF(left, 83.0), QPointF(kGraphNodeW - 12.0, 83.0));

    painter->setFont(graphFont(13, false));
    painter->setPen(QColor(QStringLiteral("#acb5d0")));
    QStringList details;
    if (!missing) {
        details.append(QStringLiteral("%1 стр.").arg(node_.pages));
    }
    const QString secondDetail = !node_.date.isEmpty() ? node_.date : node_.author;
    if (!secondDetail.isEmpty()) {
        details.append(secondDetail);
    }
    const QString meta = details.join(QStringLiteral("   ·   "));
    painter->drawText(
        QRectF(left, 86.0, width, 23.0), Qt::AlignLeft | Qt::AlignVCenter,
        painter->fontMetrics().elidedText(meta, Qt::ElideRight, static_cast<int>(width)));

    // F09 visual link state pill & interactive bottom connector handle dot (strictly within boundingRect)
    if (linkState_ != LinkVisualState::None) {
        const QString pillText =
            (linkState_ == LinkVisualState::Source)
                ? QStringLiteral("Отсюда →")
            : (linkState_ == LinkVisualState::ValidTarget)
                ? QStringLiteral("✓ Цель")
                : (linkBadgeHint_.isEmpty() ? QStringLiteral("✕ Нельзя") : (QStringLiteral("✕ ") + linkBadgeHint_));
        const QColor pillBg = (linkState_ == LinkVisualState::Source)        ? QColor(QStringLiteral("#2c3866"))
                              : (linkState_ == LinkVisualState::ValidTarget) ? QColor(QStringLiteral("#1f4d3f"))
                                                                             : QColor(QStringLiteral("#56212c"));
        const QColor pillFg = (linkState_ == LinkVisualState::Source)        ? QColor(QStringLiteral("#9ec0ff"))
                              : (linkState_ == LinkVisualState::ValidTarget) ? QColor(QString::fromUtf8(kColorMint))
                                                                             : QColor(QStringLiteral("#ff98a2"));
        painter->setFont(graphFont(11, true));
        const double pw = std::min(150.0, painter->fontMetrics().horizontalAdvance(pillText) + 14.0);
        const QRectF pRect(kGraphNodeW - pw - 10.0, kGraphNodeH - 25.0, pw, 19.0);
        painter->setPen(Qt::NoPen);
        painter->setBrush(pillBg);
        painter->drawRoundedRect(pRect, 6.0, 6.0);
        painter->setPen(pillFg);
        painter->drawText(pRect, Qt::AlignCenter,
                          painter->fontMetrics().elidedText(pillText, Qt::ElideRight, static_cast<int>(pw - 8.0)));
    }
    if (selected || hovered || linkState_ == LinkVisualState::Source) {
        const QPointF port(kGraphNodeW / 2.0, static_cast<double>(kGraphNodeH) - 3.0);
        painter->setPen(QPen(QColor(QStringLiteral("#10131c")), 1.5));
        painter->setBrush(QColor(linkState_ == LinkVisualState::Source ? QStringLiteral("#7a9dff")
                                                                       : QString::fromUtf8(kColorPurple)));
        painter->drawEllipse(port, 5.0, 5.0);
    }

    painter->restore();
}

// ============================================================================
// LinkDraftGraphicsItem (F09 live directional drag/keyboard preview arrow)
// ============================================================================

LinkDraftGraphicsItem::LinkDraftGraphicsItem() {
    setZValue(10.0);
    setAcceptedMouseButtons(Qt::NoButton);
}

void LinkDraftGraphicsItem::updateDraft(const QPointF& srcPt,
                                        const QPointF& dstPt,
                                        const QString& kind,
                                        bool hasTarget,
                                        bool valid,
                                        const QString& labelText) {
    prepareGeometryChange();
    p1_ = srcPt;
    p2_ = dstPt;
    kind_ = kind;
    hasTarget_ = hasTarget;
    valid_ = valid;
    labelText_ = labelText;

    path_ = QPainterPath(p1_);
    const QPointF d = p2_ - p1_;
    const double len = std::hypot(d.x(), d.y());
    if (len > 4.0) {
        const double ctrlOffset = std::min(90.0, std::max(28.0, std::abs(d.y()) * 0.45));
        const double signY = (d.y() >= 0.0) ? 1.0 : -1.0;
        path_.cubicTo(p1_ + QPointF(0.0, signY * ctrlOffset),
                      p2_ - QPointF(0.0, signY * ctrlOffset),
                      p2_);

        const QPointF tangent = path_.pointAtPercent(1.0) - path_.pointAtPercent(0.95);
        const double tLen = std::hypot(tangent.x(), tangent.y());
        const QPointF unit = (tLen > 1e-4) ? (tangent / tLen) : (d / len);
        const QPointF perp(-unit.y(), unit.x());
        arrow_ = QPolygonF({
            p2_,
            p2_ - unit * 13.0 + perp * 6.0,
            p2_ - unit * 13.0 - perp * 6.0,
        });
    } else {
        arrow_.clear();
    }

    const QPointF mid = path_.pointAtPercent(0.5);
    labelRect_ = QRectF(mid.x() - 96.0, mid.y() - 13.0, 192.0, 26.0);
    update();
}

QRectF LinkDraftGraphicsItem::boundingRect() const {
    return path_.boundingRect().adjusted(-18.0, -18.0, 18.0, 18.0).united(labelRect_);
}

void LinkDraftGraphicsItem::paint(QPainter* painter,
                                  const QStyleOptionGraphicsItem* /*option*/,
                                  QWidget* /*widget*/) {
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);

    const EdgeVisualStyle st = edgeStyleForKind(kind_);
    const QColor color = (hasTarget_ && !valid_)
                             ? QColor(QStringLiteral("#ff6e7a"))
                             : QColor(QString::fromUtf8(st.colorHex));
    const Qt::PenStyle penStyle = (hasTarget_ && !valid_) ? Qt::DashLine : st.penStyle;

    painter->setPen(QPen(color, 3.0, penStyle, Qt::RoundCap, Qt::RoundJoin));
    painter->drawPath(path_);

    if (!arrow_.isEmpty()) {
        painter->setPen(Qt::NoPen);
        painter->setBrush(color);
        painter->drawPolygon(arrow_);
    }

    if (!labelText_.isEmpty()) {
        painter->setFont(graphFont(12, true));
        const double w = std::max(72.0, painter->fontMetrics().horizontalAdvance(labelText_) + 20.0);
        QRectF pill(0.0, 0.0, w, 24.0);
        pill.moveCenter(labelRect_.center());
        painter->setBrush(QColor((hasTarget_ && !valid_) ? QStringLiteral("#3a1920") : QStringLiteral("#151a28")));
        painter->setPen(QPen(color, 1.4));
        painter->drawRoundedRect(pill, 11.0, 11.0);
        painter->setPen(color);
        painter->drawText(pill, Qt::AlignCenter, labelText_);
    }

    painter->restore();
}

// ============================================================================
// EdgeGraphicsItem
// ============================================================================

EdgeGraphicsItem::EdgeGraphicsItem(const core::GraphEdge& edge,
                                   NodeGraphicsItem* srcItem,
                                   NodeGraphicsItem* dstItem)
    : edge_(edge), srcItem_(srcItem), dstItem_(dstItem) {
    setFlag(QGraphicsItem::ItemIsSelectable, true);
    setZValue(1.0);
    const EdgeVisualStyle st = edgeStyleForKind(edge_.kind);
    QString tip = QString::fromUtf8(st.labelUtf8);
    if (!edge_.note.isEmpty()) {
        tip += QStringLiteral(" · ") + edge_.note;
    }
    setToolTip(tip);
    if (srcItem_ != nullptr) srcItem_->edges.push_back(this);
    if (dstItem_ != nullptr) dstItem_->edges.push_back(this);
    syncGeometry();
}

EdgeGraphicsItem::~EdgeGraphicsItem() {
    auto removeSelf = [this](NodeGraphicsItem* n) {
        if (n == nullptr) return;
        n->edges.erase(std::remove(n->edges.begin(), n->edges.end(), this), n->edges.end());
    };
    removeSelf(srcItem_);
    removeSelf(dstItem_);
    srcItem_ = nullptr;
    dstItem_ = nullptr;
}

void EdgeGraphicsItem::detachNode(NodeGraphicsItem* node) noexcept {
    if (srcItem_ == node) srcItem_ = nullptr;
    if (dstItem_ == node) dstItem_ = nullptr;
}

void EdgeGraphicsItem::detachAll() noexcept {
    srcItem_ = nullptr;
    dstItem_ = nullptr;
}

void EdgeGraphicsItem::syncGeometry() {
    if (srcItem_ == nullptr || dstItem_ == nullptr) return;
    prepareGeometryChange();

    const bool down = dstItem_->y() > srcItem_->y();
    p1_ = down ? srcItem_->centerBottom() : srcItem_->centerTop();
    p2_ = down ? dstItem_->centerTop() : dstItem_->centerBottom();
    const double x1 = p1_.x();
    const double y1 = p1_.y();
    const double x2 = p2_.x();
    const double y2 = p2_.y();
    const double gap = y2 - y1;

    path_ = QPainterPath(p1_);
    if (std::abs(gap) > kGraphVGap + 1.0 || !down) {
        // Route multi-row edges or upward return edges around intermediate rows via outer rail
        const double side = (x2 >= 0.0) ? 1.0 : -1.0;
        const double rail = side * std::max({std::abs(x1) + kGraphNodeW / 2.0 + 20.0,
                                             std::abs(x2) + kGraphNodeW / 2.0 + 20.0,
                                             rail_});
        const double turn = down ? 17.0 : -17.0;
        path_.lineTo(x1, y1 + turn);
        path_.lineTo(rail, y1 + turn);
        path_.lineTo(rail, y2 - 3.0 * turn);
        path_.lineTo(x2, y2 - 3.0 * turn);
    } else if (std::abs(x1 - x2) > 1.0) {
        path_.cubicTo(x1, y1 + gap * 0.50, x2, y1 + gap * 0.18, x2, y1 + gap * 0.60);
    }
    path_.lineTo(p2_);

    const double direction = down ? 1.0 : -1.0;
    arrow_ = QPolygonF({
        p2_,
        p2_ + QPointF(-5.0, -direction * 10.0),
        p2_ + QPointF(5.0, -direction * 10.0),
    });

    // Separate labels cleanly when multiple incoming links share the same landing point
    std::vector<EdgeGraphicsItem*> incoming;
    for (EdgeGraphicsItem* e : dstItem_->edges) {
        if (e != nullptr && e->dstItem_ == dstItem_) {
            incoming.push_back(e);
        }
    }
    const auto it = std::find(incoming.begin(), incoming.end(), this);
    const int index = (it != incoming.end()) ? static_cast<int>(it - incoming.begin()) : 0;
    const int totalIn = static_cast<int>(incoming.size());

    labelRect_ = QRectF();
    if (totalIn <= 2 || index == 0) {
        const double anchor =
            (totalIn <= 2) ? (x2 + (index - (totalIn - 1) / 2.0) * 134.0) : x2;
        const double y = y2 - direction * (std::abs(x1 - x2) < 1e-6 ? 36.0 : 26.0);
        labelRect_ = QRectF(anchor - 64.0, y - 11.0, 128.0, 22.0);
    }
    update();
}

QRectF EdgeGraphicsItem::boundingRect() const {
    return path_.boundingRect().adjusted(-10.0, -10.0, 10.0, 10.0).united(labelRect_);
}

QPainterPath EdgeGraphicsItem::shape() const {
    QPainterPathStroker stroker;
    stroker.setWidth(14.0);
    QPainterPath area = stroker.createStroke(path_);
    area.setFillRule(Qt::WindingFill);
    if (!labelRect_.isEmpty()) {
        area.addRect(labelRect_);
    }
    return area;
}

void EdgeGraphicsItem::paint(QPainter* painter,
                             const QStyleOptionGraphicsItem* /*option*/,
                             QWidget* /*widget*/) {
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);

    const EdgeVisualStyle st = edgeStyleForKind(edge_.kind);
    QString tint = QString::fromUtf8(st.colorHex);
    if (edge_.origin == QLatin1String("auto") && edge_.kind == QLatin1String("sequel")) {
        tint = QStringLiteral("#b39aff");
    } else if (edge_.origin == QLatin1String("proposal")) {
        tint = QStringLiteral("#4ee2ff");
    }
    const bool active = isSelected() ||
                        (srcItem_ != nullptr && srcItem_->isSelected()) ||
                        (dstItem_ != nullptr && dstItem_->isSelected());
    const QColor color(isSelected() ? QStringLiteral("#ffffff") : tint);

    painter->setPen(QPen(color, active ? 2.6 : 1.8, st.penStyle, Qt::RoundCap, Qt::RoundJoin));
    painter->drawPath(path_);
    painter->setPen(Qt::NoPen);
    painter->setBrush(color);
    painter->drawPolygon(arrow_);

    if (!labelRect_.isEmpty()) {
        const QString text = QString::fromUtf8(st.labelUtf8);
        painter->setFont(graphFont(12, true));
        const double labelW = painter->fontMetrics().horizontalAdvance(text) + 18.0;
        QRectF pill(0.0, 0.0, labelW, 22.0);
        pill.moveCenter(labelRect_.center());
        painter->setBrush(QColor(QStringLiteral("#191e2d")));
        painter->drawRoundedRect(pill, 10.0, 10.0);
        painter->setPen(color);
        painter->drawText(pill, Qt::AlignCenter, text);
    }

    painter->restore();
}

// ============================================================================
// GraphCanvas
// ============================================================================

GraphCanvas::GraphCanvas(QGraphicsScene* scene, QWidget* parent) : QGraphicsView(scene, parent) {
    setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
    setDragMode(QGraphicsView::ScrollHandDrag);
    setFocusPolicy(Qt::StrongFocus);
    viewport()->setMouseTracking(true);
    setAlignment(Qt::AlignHCenter | Qt::AlignTop);
    setViewportUpdateMode(QGraphicsView::BoundingRectViewportUpdate);
    setStyleSheet(QStringLiteral(
        "QGraphicsView { background: #10131c; border: 1px solid #2a3044; border-radius: 12px; }"));
}

void GraphCanvas::resizeEvent(QResizeEvent* event) {
    QGraphicsView::resizeEvent(event);
    if (event != nullptr && event->oldSize().width() != event->size().width()) {
        emit widthChanged();
    }
}

void GraphCanvas::contextMenuEvent(QContextMenuEvent* event) {
    if (event != nullptr) {
        emit contextRequested(itemAt(event->pos()), event->globalPos());
        event->accept();
    }
}

void GraphCanvas::zoom(std::optional<double> factor, bool anchorUnderMouse) {
    const double current = transform().m11();
    if (current <= 0.0) return;
    const double targetScale =
        !factor.has_value()
            ? 1.0
            : std::min(2.5, std::max(std::min(0.35, current), current * (*factor)));
    setTransformationAnchor(anchorUnderMouse ? QGraphicsView::AnchorUnderMouse
                                             : QGraphicsView::AnchorViewCenter);
    const double rel = targetScale / current;
    scale(rel, rel);
    setTransformationAnchor(QGraphicsView::AnchorViewCenter);
    emit zoomChanged(targetScale);
}

void GraphCanvas::wheelEvent(QWheelEvent* event) {
    if (event != nullptr && (event->modifiers() & Qt::ControlModifier)) {
        const int delta = event->angleDelta().y() != 0 ? event->angleDelta().y() : event->pixelDelta().y();
        if (delta != 0) {
            zoom(delta > 0 ? 1.15 : (1.0 / 1.15), /*anchorUnderMouse=*/true);
        }
        event->accept();
        return;
    }
    QGraphicsView::wheelEvent(event);
}

void GraphCanvas::navigate(int key) {
    QScrollBar* bar = verticalScrollBar();
    if (bar == nullptr) return;
    const int page = std::max(1, viewport()->height() - static_cast<int>(std::lround(kGraphNodeH * transform().m11())));
    if (key == Qt::Key_Home) {
        bar->setValue(bar->minimum());
    } else if (key == Qt::Key_End) {
        bar->setValue(bar->maximum());
    } else if (key == Qt::Key_PageDown) {
        bar->setValue(bar->value() + page);
    } else if (key == Qt::Key_PageUp) {
        bar->setValue(bar->value() - page);
    } else if (key == Qt::Key_Down) {
        bar->setValue(bar->value() + 60);
    } else if (key == Qt::Key_Up) {
        bar->setValue(bar->value() - 60);
    }
}

void GraphCanvas::setLinkModeActive(bool active) {
    linkModeActive_ = active;
    if (active) {
        setDragMode(QGraphicsView::NoDrag);
        viewport()->setCursor(Qt::CrossCursor);
    } else {
        draggingLink_ = false;
        setDragMode(QGraphicsView::ScrollHandDrag);
        viewport()->unsetCursor();
    }
}

void GraphCanvas::resetLinkDragInteraction() {
    draggingLink_ = false;
    if (!linkModeActive_) {
        setDragMode(QGraphicsView::ScrollHandDrag);
        viewport()->unsetCursor();
    }
}

NodeGraphicsItem* GraphCanvas::nodeAtViewportPos(const QPoint& vpPos) const {
    const QList<QGraphicsItem*> hits = items(vpPos);
    for (QGraphicsItem* gi : hits) {
        if (auto* n = qgraphicsitem_cast<NodeGraphicsItem*>(gi); n != nullptr) {
            return n;
        }
    }
    return nullptr;
}

void GraphCanvas::mousePressEvent(QMouseEvent* event) {
    if (event != nullptr && event->button() == Qt::LeftButton) {
        NodeGraphicsItem* node = nodeAtViewportPos(event->pos());
        const QPointF sp = mapToScene(event->pos());
        const bool directPortDrag =
            (node != nullptr) &&
            ((event->modifiers() & Qt::ShiftModifier) ||
             node->isPointOnLinkPort(node->mapFromScene(sp)));

        if (linkModeActive_ || directPortDrag) {
            if (node != nullptr) {
                draggingLink_ = true;
                setDragMode(QGraphicsView::NoDrag);
                viewport()->setCursor(Qt::CrossCursor);
                emit linkDragStartRequested(node, sp);
                event->accept();
                return;
            }
            if (linkModeActive_) {
                emit linkCancelRequested();
                event->accept();
                return;
            }
        }
    }
    QGraphicsView::mousePressEvent(event);
}

void GraphCanvas::mouseMoveEvent(QMouseEvent* event) {
    if (event != nullptr && draggingLink_) {
        const QPointF sp = mapToScene(event->pos());
        emit linkDragMoveRequested(sp, nodeAtViewportPos(event->pos()));
        event->accept();
        return;
    }
    QGraphicsView::mouseMoveEvent(event);
}

void GraphCanvas::mouseReleaseEvent(QMouseEvent* event) {
    if (event != nullptr && draggingLink_ && event->button() == Qt::LeftButton) {
        draggingLink_ = false;
        const QPointF sp = mapToScene(event->pos());
        emit linkDragFinishRequested(sp, nodeAtViewportPos(event->pos()));
        event->accept();
        return;
    }
    QGraphicsView::mouseReleaseEvent(event);
}

bool GraphCanvas::focusNextPrevChild(bool next) {
    if (linkModeActive_) {
        return false;  // Keep Tab / Shift+Tab inside GraphCanvas to cycle link targets!
    }
    return QGraphicsView::focusNextPrevChild(next);
}

void GraphCanvas::keyPressEvent(QKeyEvent* event) {
    if (event == nullptr) return;
    const int key = event->key();
    if (key == Qt::Key_Escape && (linkModeActive_ || draggingLink_)) {
        draggingLink_ = false;
        emit linkCancelRequested();
        event->accept();
        return;
    }
    if (linkModeActive_) {
        if (key == Qt::Key_Tab || key == Qt::Key_Right || key == Qt::Key_Down) {
            emit linkKeyboardCycleTarget(+1);
            event->accept();
            return;
        }
        if (key == Qt::Key_Backtab || key == Qt::Key_Left || key == Qt::Key_Up) {
            emit linkKeyboardCycleTarget(-1);
            event->accept();
            return;
        }
        if (key == Qt::Key_1) {
            emit linkKeyboardSelectKind(QStringLiteral("sequel"));
            event->accept();
            return;
        }
        if (key == Qt::Key_2) {
            emit linkKeyboardSelectKind(QStringLiteral("extra"));
            event->accept();
            return;
        }
        if (key == Qt::Key_3) {
            emit linkKeyboardSelectKind(QStringLiteral("alt"));
            event->accept();
            return;
        }
        if (key == Qt::Key_4) {
            emit linkKeyboardSelectKind(QStringLiteral("related"));
            event->accept();
            return;
        }
        if (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Space) {
            emit linkKeyboardConfirmRequested();
            event->accept();
            return;
        }
    }
    if (key == Qt::Key_L && (event->modifiers() == Qt::NoModifier || event->modifiers() == Qt::ControlModifier)) {
        emit linkKeyboardStartRequested();
        event->accept();
        return;
    }
    if ((event->modifiers() & Qt::ControlModifier) &&
        (key == Qt::Key_0 || key == Qt::Key_Plus || key == Qt::Key_Equal || key == Qt::Key_Minus)) {
        if (key == Qt::Key_0) {
            zoom(std::nullopt);
        } else if (key == Qt::Key_Minus) {
            zoom(1.0 / 1.15);
        } else {
            zoom(1.15);
        }
        event->accept();
        return;
    }
    if (key == Qt::Key_PageUp || key == Qt::Key_PageDown || key == Qt::Key_Home ||
        key == Qt::Key_End || key == Qt::Key_Up || key == Qt::Key_Down) {
        navigate(key);
        event->accept();
        return;
    }
    QGraphicsView::keyPressEvent(event);
}

// ============================================================================
// computeGraphLayout (exact vertical layout matching Python _compute_layout)
// ============================================================================

QHash<QString, QPointF> computeGraphLayout(const core::RelationGraph& graph, int columns) {
    const int cols = std::max(1, columns);
    QHash<QString, QSet<QString>> children;
    QHash<QString, QSet<QString>> parents;
    QSet<QString> continuations;

    for (const core::GraphEdge& e : graph.edges) {
        if (graph.containsNode(e.src) && graph.containsNode(e.dst) && e.src != e.dst) {
            children[e.src].insert(e.dst);
            parents[e.dst].insert(e.src);
            if (e.kind == QLatin1String("sequel")) {
                continuations.insert(e.dst);
            }
        }
    }

    QStringList order = graph.nodes.keys();
    std::sort(order.begin(), order.end(), [&](const QString& a, const QString& b) {
        const auto na = core::natural(graph.nodes.value(a).title);
        const auto nb = core::natural(graph.nodes.value(b).title);
        if (na != nb) return na < nb;
        return a < b;
    });

    QHash<QString, int> rank;
    for (int i = 0; i < order.size(); ++i) {
        rank.insert(order[i], i);
    }

    QSet<QString> seen;
    std::vector<QSet<QString>> groups;
    QStringList singles;
    for (const QString& uid : order) {
        if (seen.contains(uid)) continue;
        QSet<QString> grp;
        QStringList pending{uid};
        seen.insert(uid);
        while (!pending.isEmpty()) {
            const QString cur = pending.takeLast();
            grp.insert(cur);
            for (const QString& other : children.value(cur)) {
                if (!seen.contains(other)) {
                    seen.insert(other);
                    pending.append(other);
                }
            }
            for (const QString& other : parents.value(cur)) {
                if (!seen.contains(other)) {
                    seen.insert(other);
                    pending.append(other);
                }
            }
        }
        if (grp.size() == 1) {
            singles.append(uid);
        } else {
            groups.push_back(std::move(grp));
        }
    }

    std::stable_sort(groups.begin(), groups.end(), [](const QSet<QString>& a, const QSet<QString>& b) {
        return a.size() > b.size();
    });

    QHash<QString, QPointF> positions;
    double y = 0.0;
    const double pitch = static_cast<double>(kGraphNodeW + kGraphHGap);

    auto place = [&](const QStringList& level, double spacing) {
        for (int offset = 0; offset < level.size(); offset += cols) {
            const int rowCount = std::min(cols, static_cast<int>(level.size()) - offset);
            for (int col = 0; col < rowCount; ++col) {
                const QString& uid = level[offset + col];
                const double x = (col - (rowCount - 1) / 2.0) * pitch;
                positions.insert(uid, QPointF(x - kGraphNodeW / 2.0, y));
            }
            y += kGraphNodeH + spacing;
        }
    };

    auto positionKey = [&](const QString& uid) -> std::tuple<double, int, int> {
        double sumX = 0.0;
        int cnt = 0;
        for (const QString& p : parents.value(uid)) {
            const auto it = positions.constFind(p);
            if (it != positions.constEnd()) {
                sumX += it->x();
                ++cnt;
            }
        }
        const double avgX = (cnt > 0) ? (sumX / cnt) : 0.0;
        const int notCont = continuations.contains(uid) ? 0 : 1;
        return {avgX, notCont, rank.value(uid, 0)};
    };

    for (const QSet<QString>& grp : groups) {
        QSet<QString> remaining = grp;
        QHash<QString, int> degree;
        QStringList ready;
        for (const QString& uid : grp) {
            const int d = static_cast<int>(parents.value(uid).size());
            degree.insert(uid, d);
            if (d == 0) {
                ready.append(uid);
            }
        }

        while (!remaining.isEmpty()) {
            if (ready.isEmpty()) {
                // Break cycles deterministically by lowest natural rank
                QString bestUid;
                int bestRank = std::numeric_limits<int>::max();
                for (const QString& uid : remaining) {
                    const int r = rank.value(uid, 0);
                    if (r < bestRank) {
                        bestRank = r;
                        bestUid = uid;
                    }
                }
                ready.append(bestUid);
            }
            std::sort(ready.begin(), ready.end(), [&](const QString& a, const QString& b) {
                return positionKey(a) < positionKey(b);
            });
            place(ready, static_cast<double>(kGraphVGap));
            for (const QString& uid : ready) {
                remaining.remove(uid);
            }
            QStringList nextLevel;
            for (const QString& uid : ready) {
                for (const QString& other : children.value(uid)) {
                    if (remaining.contains(other)) {
                        degree[other] -= 1;
                        if (degree.value(other) == 0) {
                            nextLevel.append(other);
                        }
                    }
                }
            }
            ready = std::move(nextLevel);
        }
    }

    if (!singles.isEmpty()) {
        place(singles, 20.0);
    }
    return positions;
}

// ============================================================================
// GraphView
// ============================================================================

GraphView::GraphView(QWidget* parent) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 14, 20, 12);
    layout->setSpacing(10);

    // --- Top toolbar ---
    authorCombo_ = new QComboBox(this);
    authorCombo_->setMinimumWidth(220);
    authorCombo_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    authorCombo_->setMaximumWidth(440);
    connect(authorCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &GraphView::onAuthorChanged);

    btnDragLink_ = makeButton(QStringLiteral("Протянуть стрелку"), [this]() { setLinkDragMode(btnDragLink_->isChecked()); },
                              QStringLiteral("add"), QStringLiteral("flat"),
                              QStringLiteral("Создать связь перетаскиванием стрелки между карточками (клавиша L)"), this);
    btnDragLink_->setCheckable(true);

    linkKindCombo_ = new QComboBox(this);
    linkKindCombo_->setToolTip(QStringLiteral("Тип создаваемой связи (клавиши 1–4 в режиме связи)"));
    for (const QString& code : core::allEdgeKinds()) {
        linkKindCombo_->addItem(core::edgeKindLabel(code), code);
    }
    connect(linkKindCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        if (!linkSourceId_.isEmpty()) {
            updateLinkVisuals(linkCursorScenePos_, !linkKeyboardActive_);
        }
    });

    btnLink_ = makeButton(QStringLiteral("Связать…"), [this]() { openAddLinkDialog(); },
                          QStringLiteral("add"), QStringLiteral("flat"),
                          QStringLiteral("Создать связь через диалог"), this);
    btnMissing_ = makeButton(QStringLiteral("Пропуск"), [this]() { openAddMissingDialog(); },
                             QStringLiteral("edit"), QStringLiteral("flat"),
                             QStringLiteral("Добавить карточку отсутствующей главы (как на AniDB)"), this);
    btnDel_ = makeButton(QStringLiteral("Убрать"), [this]() { deleteSelected(); },
                         QStringLiteral("trash"), QStringLiteral("flat"), {}, this);
    btnExtAi_ = makeButton(QStringLiteral("ИИ и агенты"), [this]() { triggerExternalAi(); },
                           QStringLiteral("sparkle"), {},
                           QStringLiteral("Предложить связи через Antigravity, Codex или Unsloth"), this);
    btnToBuild_ = makeButton(QStringLiteral("Цепочку в Сборку"), [this]() { sendChain(); },
                             QStringLiteral("build"), QStringLiteral("primary"), {}, this);

    auto* toolbar = new QHBoxLayout();
    toolbar->setSpacing(8);
    toolbar->addWidget(authorCombo_, 1);
    toolbar->addWidget(btnDragLink_);
    toolbar->addWidget(linkKindCombo_);
    toolbar->addWidget(btnLink_);
    toolbar->addWidget(btnMissing_);
    toolbar->addWidget(btnDel_);
    toolbar->addStretch(1);
    toolbar->addWidget(btnExtAi_);
    toolbar->addWidget(btnToBuild_);
    layout->addLayout(toolbar);

    // --- Link drag / keyboard mode banner (F09) ---
    linkBanner_ = new QFrame(this);
    linkBanner_->setObjectName(QStringLiteral("card"));
    auto* ll = new QHBoxLayout(linkBanner_);
    ll->setContentsMargins(12, 8, 12, 8);
    ll->setSpacing(10);
    linkStatusLabel_ = makeLabel({}, QStringLiteral("section"), true, linkBanner_);
    linkStatusLabel_->setMinimumWidth(140);
    linkStatusLabel_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    btnLinkCancel_ = makeButton(QStringLiteral("Отмена (Esc)"), [this]() { cancelLinkMode(); },
                                QStringLiteral("close"), QStringLiteral("flat"), {}, linkBanner_);
    ll->addWidget(linkStatusLabel_, 1);
    ll->addWidget(btnLinkCancel_);
    linkBanner_->hide();
    layout->addWidget(linkBanner_);

    // --- Proposal preview banner ---
    propBanner_ = new QFrame(this);
    propBanner_->setObjectName(QStringLiteral("card"));
    auto* pl = new QHBoxLayout(propBanner_);
    pl->setContentsMargins(12, 8, 12, 8);
    pl->setSpacing(10);
    propLabel_ = makeLabel({}, QStringLiteral("good"), true, propBanner_);
    propLabel_->setMinimumWidth(120);
    propLabel_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    pl->addWidget(propLabel_, 1);
    pl->addWidget(makeButton(QStringLiteral("Применить связи"), [this]() { acceptProposal(); },
                             QStringLiteral("check"), QStringLiteral("primary"), {}, propBanner_));
    pl->addWidget(makeButton(QStringLiteral("Отклонить"), [this]() { rejectProposal(); },
                             QStringLiteral("close"), QStringLiteral("flat"), {}, propBanner_));
    propBanner_->hide();
    layout->addWidget(propBanner_);

    // --- Item focus banner ---
    focusBanner_ = new QFrame(this);
    focusBanner_->setObjectName(QStringLiteral("card"));
    auto* fl = new QHBoxLayout(focusBanner_);
    fl->setContentsMargins(12, 8, 12, 8);
    fl->setSpacing(10);
    focusLabel_ = makeLabel({}, QStringLiteral("section"), true, focusBanner_);
    focusLabel_->setMinimumWidth(120);
    focusLabel_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    btnFocusToggle_ = makeButton(QStringLiteral("Все работы автора"), [this]() { toggleFocusScope(); },
                                 QStringLiteral("grid"), QStringLiteral("flat"), {}, focusBanner_);
    btnFocusAi_ = makeButton(QStringLiteral("Найти связи (ИИ / Unsloth)"), [this]() { triggerExternalAi(); },
                             QStringLiteral("sparkle"), QStringLiteral("flat"), {}, focusBanner_);
    btnFocusClear_ = makeButton(QStringLiteral("Сбросить"), [this]() { clearItemFocus(); },
                                QStringLiteral("close"), QStringLiteral("flat"), {}, focusBanner_);
    fl->addWidget(focusLabel_, 1);
    fl->addWidget(btnFocusToggle_);
    fl->addWidget(btnFocusAi_);
    fl->addWidget(btnFocusClear_);
    focusBanner_->hide();
    layout->addWidget(focusBanner_);

    // --- Scene & Canvas ---
    scene_ = new QGraphicsScene(this);
    connect(scene_, &QGraphicsScene::selectionChanged, this, &GraphView::updateControls);
    canvas_ = new GraphCanvas(scene_, this);
    connect(canvas_, &GraphCanvas::contextRequested, this, &GraphView::showCanvasMenu);
    connect(canvas_, &GraphCanvas::linkDragStartRequested, this, &GraphView::onLinkDragStart);
    connect(canvas_, &GraphCanvas::linkDragMoveRequested, this, &GraphView::onLinkDragMove);
    connect(canvas_, &GraphCanvas::linkDragFinishRequested, this, &GraphView::onLinkDragFinish);
    connect(canvas_, &GraphCanvas::linkKeyboardStartRequested, this, [this]() { startKeyboardLinkMode(); });
    connect(canvas_, &GraphCanvas::linkKeyboardCycleTarget, this, &GraphView::cycleKeyboardLinkTarget);
    connect(canvas_, &GraphCanvas::linkKeyboardSelectKind, this, &GraphView::setActiveLinkKind);
    connect(canvas_, &GraphCanvas::linkKeyboardConfirmRequested, this, [this]() { confirmKeyboardLink(); });
    connect(canvas_, &GraphCanvas::linkCancelRequested, this, [this]() { cancelLinkMode(); });
    layout->addWidget(canvas_, 1);

    resizeTimer_ = new QTimer(this);
    resizeTimer_->setSingleShot(true);
    connect(resizeTimer_, &QTimer::timeout, this, &GraphView::reflow);
    connect(canvas_, &GraphCanvas::widthChanged, this, [this]() { resizeTimer_->start(0); });

    // --- Bottom footer bar (navigation, hint, zoom, fit) ---
    hintLbl_ = makeLabel(
        QStringLiteral("Колесо или PgUp / PgDn — прокрутка    ·    Ctrl + колесо — масштаб"),
        QStringLiteral("tiny"), false, this);
    hintLbl_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    hintLbl_->setToolTip(QStringLiteral(
        "Стрелки — прокрутка, Home и End — начало и конец. "
        "Двойной щелчок — читать, правая кнопка — меню, "
        "перетаскивание — переместить карточку или схему."));

    auto* btnUp = makeButton(QStringLiteral("↑"), [this]() { canvas_->navigate(Qt::Key_PageUp); },
                             {}, QStringLiteral("mini"), QStringLiteral("Вверх · Page Up"), this);
    auto* btnDown = makeButton(QStringLiteral("↓"), [this]() { canvas_->navigate(Qt::Key_PageDown); },
                               {}, QStringLiteral("mini"), QStringLiteral("Вниз · Page Down"), this);
    auto* btnMinus = makeButton(QStringLiteral("−"), [this]() { canvas_->zoom(1.0 / 1.15); },
                                {}, QStringLiteral("mini"), QStringLiteral("Уменьшить · Ctrl+−"), this);
    zoomButton_ = makeButton(QStringLiteral("100%"), [this]() { resetZoom(); },
                             {}, QStringLiteral("flat"), QStringLiteral("Обычный размер · Ctrl+0"), this);
    zoomButton_->setMinimumWidth(70);
    auto* btnPlus = makeButton(QStringLiteral("+"), [this]() { canvas_->zoom(1.15); },
                               {}, QStringLiteral("mini"), QStringLiteral("Увеличить · Ctrl++"), this);
    fitButton_ = makeButton(QStringLiteral("Весь граф"), [this]() { fitGraph(); },
                            {}, QStringLiteral("flat"), QStringLiteral("Показать все связи в одном окне"), this);

    connect(canvas_, &GraphCanvas::zoomChanged, this, [this](double scale) {
        zoomButton_->setText(QStringLiteral("%1%").arg(static_cast<int>(std::lround(scale * 100.0))));
    });

    for (QPushButton* b : {btnUp, btnDown, btnMinus, zoomButton_, btnPlus, fitButton_}) {
        b->setFocusPolicy(Qt::TabFocus);
    }

    auto* footer = new QHBoxLayout();
    footer->setSpacing(8);
    footer->addWidget(btnUp);
    footer->addWidget(btnDown);
    footer->addWidget(hintLbl_, 1);
    footer->addWidget(btnMinus);
    footer->addWidget(zoomButton_);
    footer->addWidget(btnPlus);
    footer->addWidget(fitButton_);
    layout->addLayout(footer);

    setFocusProxy(canvas_);
    updateControls();
}

GraphView::~GraphView() {
    if (resizeTimer_ != nullptr) {
        resizeTimer_->stop();
    }
    if (scene_ != nullptr) {
        scene_->blockSignals(true);
        linkDraft_ = nullptr;
        for (EdgeGraphicsItem* e : edges_) {
            if (e != nullptr) e->detachAll();
        }
        for (auto it = nodeGraphics_.constBegin(); it != nodeGraphics_.constEnd(); ++it) {
            if (it.value() != nullptr) {
                it.value()->setOnMove({});
                it.value()->edges.clear();
            }
        }
        edges_.clear();
        nodeGraphics_.clear();
        scene_->clear();
    }
}

void GraphView::setData(const std::vector<core::Item>& items,
                        const std::vector<core::Series>& seriesList,
                        const std::vector<core::RelationEdge>& savedEdges,
                        const std::vector<core::MissingNode>& missingNodes,
                        int pendingProposals) {
    allItems_ = items;
    seriesList_ = seriesList;
    savedEdges_ = savedEdges;
    missingNodes_ = missingNodes;
    pendingCount_ = pendingProposals;

    btnExtAi_->setText(pendingProposals > 0
                           ? QStringLiteral("ИИ · новых: %1").arg(pendingProposals)
                           : QStringLiteral("ИИ и агенты"));

    QHash<QString, int> counts;
    int noAuth = 0;
    for (const core::Item& it : allItems_) {
        if (it.author.isEmpty()) {
            ++noAuth;
        } else {
            counts[core::canonicalAuthorKey(it.author)] += 1;
        }
    }
    authorDisplayMap_ = core::buildAuthorDisplayMap(allItems_);

    const QString prev = currentAuthorKey_;
    authorCombo_->blockSignals(true);
    authorCombo_->clear();
    authorCombo_->addItem(QStringLiteral("Все авторы (%1)").arg(allItems_.size()),
                          QStringLiteral("__all__"));
    if (noAuth > 0) {
        authorCombo_->addItem(QStringLiteral("Без автора (%1)").arg(noAuth),
                              QStringLiteral("__none__"));
    }
    QStringList authorKeys = authorDisplayMap_.keys();
    std::sort(authorKeys.begin(), authorKeys.end(), [&](const QString& a, const QString& b) {
        return core::natural(authorDisplayMap_.value(a)) < core::natural(authorDisplayMap_.value(b));
    });
    for (const QString& ak : authorKeys) {
        authorCombo_->addItem(
            QStringLiteral("%1 (%2)").arg(authorDisplayMap_.value(ak)).arg(counts.value(ak)), ak);
    }

    int idx = authorCombo_->findData(prev);
    if (idx < 0) {
        idx = (allItems_.size() > 20 && authorCombo_->count() > 2) ? 2 : 0;
    }
    authorCombo_->setCurrentIndex(idx);
    currentAuthorKey_ = authorCombo_->currentData().toString();
    if (currentAuthorKey_.isEmpty()) currentAuthorKey_ = QStringLiteral("__all__");
    authorCombo_->blockSignals(false);

    rebuildScene();
}

void GraphView::selectAuthorKey(const QString& authorKey) {
    const int idx = authorCombo_->findData(authorKey);
    if (idx >= 0) {
        authorCombo_->setCurrentIndex(idx);
    }
}

void GraphView::focusItem(const core::Item& item) {
    const QString ak =
        item.author.isEmpty() ? QStringLiteral("__none__") : core::canonicalAuthorKey(item.author);
    int idx = authorCombo_->findData(ak);
    if (idx < 0) idx = 0;
    authorCombo_->blockSignals(true);
    authorCombo_->setCurrentIndex(idx);
    currentAuthorKey_ = authorCombo_->currentData().toString();
    if (currentAuthorKey_.isEmpty()) currentAuthorKey_ = QStringLiteral("__all__");
    authorCombo_->blockSignals(false);

    focusedUid_ = item.uid;
    const core::ExternalProposal* propPtr = previewProposal_.has_value() ? &(*previewProposal_) : nullptr;
    const core::RelationGraph fullGraph = core::buildGraph(
        allItems_, seriesList_, savedEdges_, missingNodes_, QStringLiteral("__all__"), propPtr);
    const core::RelationGraph comp = core::filterConnectedComponent(fullGraph, item.uid);
    focusOnlyBranch_ = (comp.nodes.size() > 1);
    viewKey_.clear();  // Explicitly reopening returns camera to focused card
    rebuildScene();
}

void GraphView::toggleFocusScope() {
    if (focusedUid_.isEmpty()) return;
    focusOnlyBranch_ = !focusOnlyBranch_;
    rebuildScene();
}

void GraphView::clearItemFocus() {
    focusedUid_.clear();
    focusOnlyBranch_ = false;
    focusBanner_->hide();
    rebuildScene();
}

void GraphView::showProposalPreview(const core::ExternalProposal& proposal) {
    previewProposal_ = proposal;
    QStringList parts;
    if (!proposal.edges.empty()) parts.append(QStringLiteral("связей: %1").arg(proposal.edges.size()));
    if (!proposal.missing.empty()) parts.append(QStringLiteral("пропусков: %1").arg(proposal.missing.size()));
    if (!proposal.authorUpdates.isEmpty()) {
        parts.append(QStringLiteral("авторов: %1").arg(proposal.authorUpdates.size()));
    }
    const QString summary = proposal.summary.isEmpty() ? QString() : (QStringLiteral(" — ") + proposal.summary);
    propLabel_->setText(QStringLiteral("Предложение (%1): %2%3")
                            .arg(proposal.source, parts.join(QStringLiteral(", ")), summary));
    propBanner_->show();
    rebuildScene();
}

void GraphView::clearProposalPreview() {
    previewProposal_.reset();
    propBanner_->hide();
    rebuildScene();
}

void GraphView::onAuthorChanged(int /*index*/) {
    currentAuthorKey_ = authorCombo_->currentData().toString();
    if (currentAuthorKey_.isEmpty()) currentAuthorKey_ = QStringLiteral("__all__");
    focusedUid_.clear();
    focusOnlyBranch_ = false;
    focusBanner_->hide();
    rebuildScene();
    canvas_->setFocus();
}

void GraphView::rebuildScene() {
    const QPointF oldCenter = canvas_->mapToScene(canvas_->viewport()->rect().center());
    const QString oldKey = viewKey_;
    NodeGraphicsItem* oldSel = selectedNodeItem();
    const QString selectedId = (oldSel != nullptr) ? oldSel->node().id : QString();

    if (resizeTimer_ != nullptr) {
        resizeTimer_->stop();
    }
    clearLinkVisuals();
    linkModeArmed_ = false;
    linkKeyboardActive_ = false;
    linkSourceId_.clear();
    linkTargetId_.clear();
    if (btnDragLink_ != nullptr) {
        btnDragLink_->blockSignals(true);
        btnDragLink_->setChecked(false);
        btnDragLink_->blockSignals(false);
    }
    if (canvas_ != nullptr) {
        canvas_->setLinkModeActive(false);
    }
    scene_->blockSignals(true);
    scene_->clearSelection();
    linkDraft_ = nullptr;
    for (EdgeGraphicsItem* e : edges_) {
        if (e != nullptr) e->detachAll();
    }
    for (auto it = nodeGraphics_.constBegin(); it != nodeGraphics_.constEnd(); ++it) {
        if (it.value() != nullptr) {
            it.value()->setOnMove({});
            it.value()->edges.clear();
        }
    }
    edges_.clear();
    nodeGraphics_.clear();
    scene_->clear();
    scene_->blockSignals(false);

    const core::ExternalProposal* propPtr = previewProposal_.has_value() ? &(*previewProposal_) : nullptr;
    if (!focusedUid_.isEmpty() && focusOnlyBranch_) {
        const core::RelationGraph fullGraph = core::buildGraph(
            allItems_, seriesList_, savedEdges_, missingNodes_, QStringLiteral("__all__"), propPtr);
        const core::RelationGraph comp = core::filterConnectedComponent(fullGraph, focusedUid_);
        if (comp.nodes.size() > 1) {
            graph_ = comp;
        } else {
            focusOnlyBranch_ = false;
            graph_ = core::buildGraph(
                allItems_, seriesList_, savedEdges_, missingNodes_, currentAuthorKey_, propPtr);
        }
    } else {
        graph_ = core::buildGraph(
            allItems_, seriesList_, savedEdges_, missingNodes_, currentAuthorKey_, propPtr);
    }

    QStringList sortedIds = graph_.nodes.keys();
    sortedIds.sort();
    viewKey_ = QStringLiteral("%1|%2|%3|%4|%5")
                   .arg(currentAuthorKey_, focusedUid_)
                   .arg(focusOnlyBranch_ ? 1 : 0)
                   .arg(previewProposal_.has_value() ? previewProposal_->summary : QString())
                   .arg(sortedIds.join(QLatin1Char(',')));
    const bool preserve = (!oldKey.isEmpty() && oldKey == viewKey_);

    manualLayout_ = false;
    columns_ = columnCount();
    const QHash<QString, QPointF> positions = computeGraphLayout(graph_, columns_);

    for (const QString& nid : graph_.nodeOrder) {
        const auto nodeIt = graph_.nodes.constFind(nid);
        if (nodeIt == graph_.nodes.constEnd()) continue;
        auto* gitem = new NodeGraphicsItem(
            nodeIt.value(), {}, [this](const core::GraphNode& n) { openNodeViewer(n); });
        gitem->setPos(positions.value(nid));
        gitem->setOnMove([this]() { onNodeMoved(); });
        scene_->addItem(gitem);
        nodeGraphics_.insert(nid, gitem);
    }

    for (const core::GraphEdge& e : graph_.edges) {
        NodeGraphicsItem* srcG = nodeGraphics_.value(e.src, nullptr);
        NodeGraphicsItem* dstG = nodeGraphics_.value(e.dst, nullptr);
        if (srcG != nullptr && dstG != nullptr) {
            auto* eitem = new EdgeGraphicsItem(e, srcG, dstG);
            edges_.push_back(eitem);
            scene_->addItem(eitem);
        }
    }

    updateBounds();

    if (!focusedUid_.isEmpty() && nodeGraphics_.contains(focusedUid_)) {
        NodeGraphicsItem* targetG = nodeGraphics_.value(focusedUid_);
        targetG->setSelected(true);
        const core::GraphNode& node = targetG->node();
        if (focusOnlyBranch_) {
            focusLabel_->setText(
                QStringLiteral("Связи для «%1»  ·  карточек в ветке: %2")
                    .arg(node.title)
                    .arg(graph_.nodes.size()));
            btnFocusToggle_->setText(QStringLiteral("Показать все работы автора"));
            btnFocusToggle_->show();
            btnFocusAi_->hide();
        } else {
            const core::RelationGraph fullGraph = core::buildGraph(
                allItems_, seriesList_, savedEdges_, missingNodes_, QStringLiteral("__all__"), propPtr);
            const core::RelationGraph comp = core::filterConnectedComponent(fullGraph, focusedUid_);
            if (comp.nodes.size() > 1) {
                focusLabel_->setText(
                    QStringLiteral("Выбрана «%1»  ·  показаны все работы автора (%2)")
                        .arg(node.title)
                        .arg(graph_.nodes.size()));
                btnFocusToggle_->setText(QStringLiteral("Только ветка этой манги"));
                btnFocusToggle_->show();
                btnFocusAi_->hide();
            } else {
                focusLabel_->setText(QStringLiteral(
                    "У «%1» пока нет связей — показаны работы автора. Свяжите вручную или через ИИ / Unsloth.")
                                         .arg(node.title));
                btnFocusToggle_->hide();
                btnFocusAi_->show();
            }
        }
        focusBanner_->show();
    } else {
        if (!focusedUid_.isEmpty()) {
            focusedUid_.clear();
            focusOnlyBranch_ = false;
        }
        focusBanner_->hide();
    }

    if (preserve) {
        if (!selectedId.isEmpty() && nodeGraphics_.contains(selectedId)) {
            scene_->clearSelection();
            nodeGraphics_.value(selectedId)->setSelected(true);
        }
        canvas_->centerOn(oldCenter);
    } else {
        startView();
    }
    updateControls();
}

int GraphView::columnCount() const {
    const int width = canvas_->viewport()->width() - 2 * (kGraphMargin + 30);
    const int raw = (width + kGraphHGap) / (kGraphNodeW + kGraphHGap);
    return std::max(1, std::min(4, raw));
}

void GraphView::updateBounds() {
    double rail = 0.0;
    for (auto it = nodeGraphics_.constBegin(); it != nodeGraphics_.constEnd(); ++it) {
        rail = std::max(rail, std::abs(it.value()->x() + kGraphNodeW / 2.0));
    }
    for (EdgeGraphicsItem* e : edges_) {
        if (e != nullptr) {
            e->setRail(rail + kGraphNodeW / 2.0 + 20.0);
            e->syncGeometry();
        }
    }
    const QRectF rect = scene_->itemsBoundingRect();
    scene_->setSceneRect(rect.adjusted(-kGraphMargin, -kGraphMargin, kGraphMargin, kGraphMargin));
}

void GraphView::onNodeMoved() {
    manualLayout_ = true;
    resizeTimer_->start(80);
}

void GraphView::reflow() {
    if (!isVisible() || nodeGraphics_.isEmpty()) return;
    if (manualLayout_) {
        updateBounds();
        return;
    }
    const int cols = columnCount();
    if (cols == columns_) return;
    columns_ = cols;

    QScrollBar* vbar = canvas_->verticalScrollBar();
    const bool atStart = (vbar != nullptr && vbar->value() == vbar->minimum());
    const QPointF center = canvas_->mapToScene(canvas_->viewport()->rect().center());

    NodeGraphicsItem* anchor = nullptr;
    double bestDist = std::numeric_limits<double>::max();
    for (auto it = nodeGraphics_.constBegin(); it != nodeGraphics_.constEnd(); ++it) {
        const double d = (it.value()->sceneBoundingRect().center() - center).manhattanLength();
        if (d < bestDist) {
            bestDist = d;
            anchor = it.value();
        }
    }
    const QPointF offset = anchor != nullptr ? (anchor->pos() - center) : QPointF();

    const QHash<QString, QPointF> positions = computeGraphLayout(graph_, cols);
    for (auto it = positions.constBegin(); it != positions.constEnd(); ++it) {
        if (NodeGraphicsItem* g = nodeGraphics_.value(it.key(), nullptr); g != nullptr) {
            g->setOnMove({});
            g->setPos(it.value());
            g->setOnMove([this]() { onNodeMoved(); });
        }
    }
    updateBounds();

    if (atStart && focusedUid_.isEmpty()) {
        canvas_->navigate(Qt::Key_Home);
    } else if (anchor != nullptr) {
        canvas_->centerOn(anchor->pos() - offset);
    }
}

void GraphView::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    reflow();
    canvas_->setFocus();
}

void GraphView::startView() {
    canvas_->zoom(std::nullopt);
    if (!focusedUid_.isEmpty() && nodeGraphics_.contains(focusedUid_)) {
        canvas_->centerOn(nodeGraphics_.value(focusedUid_));
    } else {
        canvas_->centerOn(0.0, scene_->sceneRect().top());
        canvas_->navigate(Qt::Key_Home);
    }
}

void GraphView::resetZoom() {
    canvas_->zoom(std::nullopt);
    canvas_->setFocus();
}

void GraphView::fitGraph() {
    canvas_->zoom(std::nullopt);
    const QRectF rect = scene_->sceneRect();
    if (rect.width() > canvas_->viewport()->width() ||
        rect.height() > canvas_->viewport()->height()) {
        canvas_->fitInView(rect, Qt::KeepAspectRatio);
    }
    emit canvas_->zoomChanged(canvas_->transform().m11());
    canvas_->setFocus();
}

NodeGraphicsItem* GraphView::selectedNodeItem() const {
    for (QGraphicsItem* gi : scene_->selectedItems()) {
        if (auto* n = qgraphicsitem_cast<NodeGraphicsItem*>(gi); n != nullptr) {
            return n;
        }
    }
    return nullptr;
}

EdgeGraphicsItem* GraphView::selectedEdgeItem() const {
    for (QGraphicsItem* gi : scene_->selectedItems()) {
        if (auto* e = qgraphicsitem_cast<EdgeGraphicsItem*>(gi); e != nullptr) {
            return e;
        }
    }
    return nullptr;
}

void GraphView::updateControls() {
    const bool canLink = (!focusedUid_.isEmpty() && focusOnlyBranch_)
                             ? (allItems_.size() >= 2)
                             : (graph_.nodes.size() >= 2);
    btnLink_->setEnabled(canLink);
    if (btnDragLink_ != nullptr) {
        btnDragLink_->setEnabled(graph_.nodes.size() >= 2);
    }
    if (linkKindCombo_ != nullptr) {
        linkKindCombo_->setEnabled(graph_.nodes.size() >= 2);
    }

    bool hasLocalNode = false;
    for (auto it = graph_.nodes.constBegin(); it != graph_.nodes.constEnd(); ++it) {
        if (!it->missing) {
            hasLocalNode = true;
            break;
        }
    }
    btnToBuild_->setEnabled(hasLocalNode);

    EdgeGraphicsItem* selEdge = selectedEdgeItem();
    NodeGraphicsItem* selNode = selectedNodeItem();
    const bool canDel = (selEdge != nullptr && selEdge->edge().origin != QLatin1String("auto")) ||
                        (selNode != nullptr && selNode->node().missing);
    btnDel_->setEnabled(canDel);
}

void GraphView::openNodeViewer(const core::GraphNode& node) {
    if (node.item.has_value() && !node.missing) {
        emit requestOpenReader(*node.item);
    }
}

void GraphView::showCanvasMenu(QGraphicsItem* hit, const QPoint& globalPos) {
    QMenu menu(this);
    if (auto* nodeItem = qgraphicsitem_cast<NodeGraphicsItem*>(hit); nodeItem != nullptr) {
        scene_->clearSelection();
        nodeItem->setSelected(true);
        const core::GraphNode node = nodeItem->node();
        if (node.missing) {
            if (graph_.nodes.size() >= 2) {
                menu.addAction(svgIcon(QStringLiteral("add")),
                               QStringLiteral("Связать с другой главой…"),
                               [this]() { openAddLinkDialog(); });
            }
            menu.addAction(svgIcon(QStringLiteral("trash"), QString::fromUtf8(kColorDanger)),
                           QStringLiteral("Удалить пропуск с графа"),
                           [this, id = node.id]() { emit missingDeleted(id); });
        } else if (node.item.has_value()) {
            const core::Item it = *node.item;
            menu.addAction(svgIcon(QStringLiteral("eye")), QStringLiteral("Листать страницы"),
                           [this, node]() { openNodeViewer(node); });
            if (graph_.nodes.size() >= 2 || allItems_.size() >= 2) {
                menu.addAction(svgIcon(QStringLiteral("add")),
                               QStringLiteral("Связать с другой главой…"),
                               [this]() { openAddLinkDialog(); });
            }
            menu.addAction(svgIcon(QStringLiteral("build")),
                           QStringLiteral("Отправить цепочку в Сборку"),
                           [this]() { sendChain(); });
            menu.addSeparator();
            menu.addAction(svgIcon(QStringLiteral("globe")), QStringLiteral("Найти в сети…"),
                           [this, it]() { emit requestOnlineLookup(it); });
            menu.addAction(svgIcon(QStringLiteral("edit")),
                           QStringLiteral("Изменить данные и теги…"),
                           [this, it]() { emit requestEditItem(it); });
            const QString folderPath = it.isArchive ? core::winParentPath(it.path) : it.path;
            menu.addAction(svgIcon(QStringLiteral("folder")), QStringLiteral("Открыть папку"),
                           [this, folderPath]() { emit requestOpenFolder(folderPath); });
            menu.addAction(svgIcon(QStringLiteral("open")), QStringLiteral("Показать в Проводнике"),
                           [this, it]() { emit requestRevealItem(it); });
            if (!it.offline) {
                menu.addAction(svgIcon(QStringLiteral("edit")),
                               QStringLiteral("Переименовать на диске…"),
                               [this, it]() { emit requestRenameItem(it); });
                menu.addSeparator();
                menu.addAction(svgIcon(QStringLiteral("trash"), QString::fromUtf8(kColorDanger)),
                               QStringLiteral("Удалить папку в Корзину…"),
                               [this, it]() { emit requestDeleteItems({it}); });
            }
        }
    } else if (auto* edgeItem = qgraphicsitem_cast<EdgeGraphicsItem*>(hit); edgeItem != nullptr) {
        scene_->clearSelection();
        edgeItem->setSelected(true);
        const core::GraphEdge e = edgeItem->edge();
        if (e.origin != QLatin1String("auto")) {
            menu.addAction(svgIcon(QStringLiteral("trash"), QString::fromUtf8(kColorDanger)),
                           QStringLiteral("Удалить эту связь"),
                           [this, e]() { emit edgeDeleted(e.src, e.dst, e.kind); });
        } else {
            QAction* act = menu.addAction(QStringLiteral("Автоматическая связь серии"));
            act->setEnabled(false);
        }
    } else {
        if (graph_.nodes.size() >= 2) {
            menu.addAction(svgIcon(QStringLiteral("add")), QStringLiteral("Связать главы…"),
                           [this]() { openAddLinkDialog(); });
        }
        menu.addAction(svgIcon(QStringLiteral("edit")),
                       QStringLiteral("Добавить недостающую главу…"),
                       [this]() { openAddMissingDialog(); });
        menu.addAction(svgIcon(QStringLiteral("sparkle")),
                       QStringLiteral("ИИ и агенты (Antigravity / Unsloth)…"),
                       [this]() { triggerExternalAi(); });
        menu.addSeparator();
        menu.addAction(QStringLiteral("Подогнать масштаб"), [this]() { fitGraph(); });
    }
    if (!menu.isEmpty()) {
        menu.exec(globalPos);
    }
}

bool GraphView::addLinkDirect(const QString& srcId,
                              const QString& dstId,
                              const QString& kind,
                              const QString& note,
                              QString* errorOut) {
    const core::LinkValidationResult ver = core::validateGraphLink(graph_, srcId, dstId, kind);
    if (!ver.valid) {
        lastLinkValidation_ = ver;
        lastLinkFeedback_ = ver.reason;
        if (errorOut != nullptr) *errorOut = ver.reason;
        return false;
    }
    lastLinkValidation_ = ver;
    lastLinkFeedback_ = QStringLiteral("Связь добавлена (%1)").arg(core::edgeKindLabel(kind));
    emit edgeAdded(srcId, dstId, kind, note.trimmed());
    return true;
}

// ============================================================================
// F09: Drag-to-link & keyboard link creation controller
// ============================================================================

QString GraphView::activeLinkKind() const {
    if (linkKindCombo_ == nullptr) return QStringLiteral("sequel");
    const QString k = linkKindCombo_->currentData().toString();
    return core::isValidEdgeKind(k) ? k : QStringLiteral("sequel");
}

void GraphView::setActiveLinkKind(const QString& kind) {
    if (linkKindCombo_ == nullptr || !core::isValidEdgeKind(kind)) return;
    const int idx = linkKindCombo_->findData(kind);
    if (idx >= 0) {
        linkKindCombo_->setCurrentIndex(idx);
    }
    if (!linkSourceId_.isEmpty()) {
        updateLinkVisuals(linkCursorScenePos_, !linkKeyboardActive_);
    }
}

void GraphView::setLinkDragMode(bool enabled) {
    if (enabled && graph_.nodes.size() < 2) {
        if (btnDragLink_ != nullptr) btnDragLink_->setChecked(false);
        return;
    }
    if (!enabled) {
        cancelLinkMode();
        return;
    }
    clearLinkVisuals();
    linkModeArmed_ = true;
    linkKeyboardActive_ = false;
    linkSourceId_.clear();
    linkTargetId_.clear();
    lastLinkFeedback_.clear();
    if (btnDragLink_ != nullptr) {
        btnDragLink_->blockSignals(true);
        btnDragLink_->setChecked(true);
        btnDragLink_->blockSignals(false);
    }
    canvas_->setLinkModeActive(true);
    linkStatusLabel_->setText(
        QStringLiteral("Режим связи (%1): потяните стрелку от одной карточки к другой "
                       "(1–4 — тип, Esc — отмена)")
            .arg(core::edgeKindLabel(activeLinkKind())));
    linkBanner_->show();
    canvas_->setFocus();
}

void GraphView::clearLinkVisuals() {
    for (auto it = nodeGraphics_.constBegin(); it != nodeGraphics_.constEnd(); ++it) {
        if (it.value() != nullptr) {
            it.value()->setLinkVisualState(LinkVisualState::None);
        }
    }
    if (linkDraft_ != nullptr) {
        if (scene_ != nullptr && linkDraft_->scene() == scene_) {
            scene_->removeItem(linkDraft_);
        }
        delete linkDraft_;
        linkDraft_ = nullptr;
    }
}

void GraphView::cancelLinkMode(const QString& feedbackMsg) {
    clearLinkVisuals();
    linkModeArmed_ = false;
    linkKeyboardActive_ = false;
    linkSourceId_.clear();
    linkTargetId_.clear();
    if (btnDragLink_ != nullptr) {
        btnDragLink_->blockSignals(true);
        btnDragLink_->setChecked(false);
        btnDragLink_->blockSignals(false);
    }
    canvas_->setLinkModeActive(false);
    canvas_->resetLinkDragInteraction();
    if (!feedbackMsg.isEmpty()) {
        lastLinkFeedback_ = feedbackMsg;
        linkStatusLabel_->setText(feedbackMsg);
        linkBanner_->show();
    } else {
        lastLinkFeedback_ = QStringLiteral("Создание связи отменено.");
        linkBanner_->hide();
    }
    canvas_->setFocus();
}

void GraphView::updateLinkVisuals(const QPointF& cursorScenePos, bool cursorActive) {
    NodeGraphicsItem* srcG = nodeGraphics_.value(linkSourceId_, nullptr);
    if (srcG == nullptr) {
        return;
    }
    const QString kind = activeLinkKind();
    const QString kindLbl = core::edgeKindLabel(kind);

    for (auto it = nodeGraphics_.constBegin(); it != nodeGraphics_.constEnd(); ++it) {
        if (it.value() != nullptr) {
            it.value()->setLinkVisualState(LinkVisualState::None);
        }
    }
    srcG->setLinkVisualState(LinkVisualState::Source);

    NodeGraphicsItem* dstG = nodeGraphics_.value(linkTargetId_, nullptr);
    const bool hasTarget = (dstG != nullptr);
    core::LinkValidationResult val;
    QString draftLabel = QStringLiteral("→ ") + kindLbl;

    if (hasTarget) {
        val = core::validateGraphLink(graph_, linkSourceId_, linkTargetId_, kind);
        lastLinkValidation_ = val;
        if (val.valid) {
            dstG->setLinkVisualState(LinkVisualState::ValidTarget);
            draftLabel = QStringLiteral("→ ") + kindLbl;
        } else {
            const QString shortBad =
                (val.code == QLatin1String("self_loop"))  ? QStringLiteral("петля")
                : (val.code == QLatin1String("cycle"))    ? QStringLiteral("цикл")
                : (val.code == QLatin1String("duplicate")) ? QStringLiteral("дубликат")
                                                           : QStringLiteral("нельзя");
            if (dstG != srcG) {
                dstG->setLinkVisualState(LinkVisualState::InvalidTarget, shortBad);
            } else {
                srcG->setLinkVisualState(LinkVisualState::InvalidTarget, shortBad);
            }
            draftLabel = QStringLiteral("✕ ") + shortBad;
        }
    } else {
        lastLinkValidation_ = {false, QStringLiteral("no_target"), QStringLiteral("Наведите стрелку на карточку-цель.")};
    }

    QPointF startPt = srcG->centerBottom();
    QPointF endPt = cursorActive ? cursorScenePos : srcG->centerBottom();
    if (hasTarget) {
        if (dstG == srcG) {
            startPt = srcG->centerBottom();
            endPt = cursorActive ? cursorScenePos : (srcG->centerBottom() + QPointF(42.0, 26.0));
        } else {
            const bool down = dstG->y() >= srcG->y();
            startPt = down ? srcG->centerBottom() : srcG->centerTop();
            endPt = down ? dstG->centerTop() : dstG->centerBottom();
        }
    } else if (cursorActive && cursorScenePos.y() < srcG->sceneBoundingRect().center().y()) {
        startPt = srcG->centerTop();
    }

    if (linkDraft_ == nullptr && scene_ != nullptr) {
        linkDraft_ = new LinkDraftGraphicsItem();
        scene_->addItem(linkDraft_);
    }
    if (linkDraft_ != nullptr) {
        linkDraft_->updateDraft(startPt, endPt, kind, hasTarget, val.valid, draftLabel);
    }

    const QString srcTitle = srcG->node().title.left(32);
    if (hasTarget) {
        const QString dstTitle = dstG->node().title.left(32);
        if (val.valid) {
            linkStatusLabel_->setText(
                QStringLiteral("«%1» → «%2»  (%3)  ·  %4")
                    .arg(srcTitle, dstTitle, kindLbl,
                         linkKeyboardActive_
                             ? QStringLiteral("Enter — создать, Tab/стрелки — цель, 1–4 — тип, Esc — отмена")
                             : QStringLiteral("Отпустите для создания связи")));
        } else {
            linkStatusLabel_->setText(
                QStringLiteral("«%1» → «%2»  ·  %3").arg(srcTitle, dstTitle, val.reason));
        }
    } else {
        linkStatusLabel_->setText(
            QStringLiteral("От «%1» (%2): наведите стрелку на целевую карточку (Esc — отмена)")
                .arg(srcTitle, kindLbl));
    }
    linkBanner_->show();
}

void GraphView::onLinkDragStart(NodeGraphicsItem* sourceNode, const QPointF& scenePos) {
    if (sourceNode == nullptr || graph_.nodes.size() < 2) {
        cancelLinkMode();
        return;
    }
    linkModeArmed_ = true;
    linkKeyboardActive_ = false;
    linkSourceId_ = sourceNode->node().id;
    linkTargetId_.clear();
    linkCursorScenePos_ = scenePos;
    lastLinkFeedback_.clear();
    canvas_->setLinkModeActive(true);
    updateLinkVisuals(scenePos, /*cursorActive=*/true);
}

void GraphView::onLinkDragMove(const QPointF& scenePos, NodeGraphicsItem* hoveredNode) {
    if (linkSourceId_.isEmpty()) return;
    linkCursorScenePos_ = scenePos;
    linkTargetId_ = (hoveredNode != nullptr) ? hoveredNode->node().id : QString();
    updateLinkVisuals(scenePos, /*cursorActive=*/true);
}

void GraphView::onLinkDragFinish(const QPointF& scenePos, NodeGraphicsItem* targetNode) {
    if (linkSourceId_.isEmpty()) {
        cancelLinkMode();
        return;
    }
    const QString srcId = linkSourceId_;
    const QString dstId = (targetNode != nullptr) ? targetNode->node().id : QString();
    const QString kind = activeLinkKind();
    Q_UNUSED(scenePos);

    if (dstId.isEmpty()) {
        cancelLinkMode();
        return;
    }

    QString err;
    const bool ok = addLinkDirect(srcId, dstId, kind, {}, &err);
    clearLinkVisuals();
    linkModeArmed_ = false;
    linkKeyboardActive_ = false;
    linkSourceId_.clear();
    linkTargetId_.clear();
    if (btnDragLink_ != nullptr) {
        btnDragLink_->blockSignals(true);
        btnDragLink_->setChecked(false);
        btnDragLink_->blockSignals(false);
    }
    canvas_->setLinkModeActive(false);
    canvas_->resetLinkDragInteraction();

    if (ok) {
        linkBanner_->hide();
    } else {
        lastLinkFeedback_ = err;
        linkStatusLabel_->setText(err);
        linkBanner_->show();
    }
    canvas_->setFocus();
}

bool GraphView::startKeyboardLinkMode(const QString& sourceId) {
    if (graph_.nodes.size() < 2 || graph_.nodeOrder.size() < 2) {
        return false;
    }
    QString src = sourceId;
    if (src.isEmpty() || !nodeGraphics_.contains(src)) {
        if (NodeGraphicsItem* sel = selectedNodeItem(); sel != nullptr) {
            src = sel->node().id;
        } else {
            src = graph_.nodeOrder.first();
        }
    }
    if (!nodeGraphics_.contains(src)) {
        return false;
    }

    linkModeArmed_ = true;
    linkKeyboardActive_ = true;
    linkSourceId_ = src;
    lastLinkFeedback_.clear();

    // Choose initial target: prefer the first valid node for the current kind, else next node in order
    const QString kind = activeLinkKind();
    QString initialTarget;
    for (const QString& cand : graph_.nodeOrder) {
        if (cand != src && core::validateGraphLink(graph_, src, cand, kind).valid) {
            initialTarget = cand;
            break;
        }
    }
    if (initialTarget.isEmpty()) {
        const int idx = static_cast<int>(graph_.nodeOrder.indexOf(src));
        initialTarget = graph_.nodeOrder[(idx + 1) % graph_.nodeOrder.size()];
    }
    linkTargetId_ = initialTarget;

    if (btnDragLink_ != nullptr) {
        btnDragLink_->blockSignals(true);
        btnDragLink_->setChecked(true);
        btnDragLink_->blockSignals(false);
    }
    canvas_->setLinkModeActive(true);
    updateLinkVisuals(QPointF(), /*cursorActive=*/false);
    if (NodeGraphicsItem* dstG = nodeGraphics_.value(linkTargetId_, nullptr); dstG != nullptr) {
        canvas_->ensureVisible(dstG, 40, 40);
    }
    canvas_->setFocus();
    return true;
}

void GraphView::cycleKeyboardLinkTarget(int delta) {
    if (linkSourceId_.isEmpty() || graph_.nodeOrder.isEmpty()) {
        return;
    }
    linkKeyboardActive_ = true;
    const int n = static_cast<int>(graph_.nodeOrder.size());
    int curIdx = static_cast<int>(graph_.nodeOrder.indexOf(linkTargetId_));
    if (curIdx < 0) curIdx = static_cast<int>(graph_.nodeOrder.indexOf(linkSourceId_));
    const int nextIdx = ((curIdx + delta) % n + n) % n;
    linkTargetId_ = graph_.nodeOrder[nextIdx];
    updateLinkVisuals(QPointF(), /*cursorActive=*/false);
    if (NodeGraphicsItem* dstG = nodeGraphics_.value(linkTargetId_, nullptr); dstG != nullptr) {
        canvas_->ensureVisible(dstG, 40, 40);
    }
}

bool GraphView::confirmKeyboardLink() {
    if (linkSourceId_.isEmpty() || linkTargetId_.isEmpty()) {
        return false;
    }
    const QString srcId = linkSourceId_;
    const QString dstId = linkTargetId_;
    const QString kind = activeLinkKind();

    QString err;
    if (!addLinkDirect(srcId, dstId, kind, {}, &err)) {
        // Stay in keyboard mode with clear rejection banner so user can switch target/kind or press Esc
        lastLinkFeedback_ = err;
        linkStatusLabel_->setText(err + QStringLiteral("  (Tab — другая цель, 1–4 — тип, Esc — отмена)"));
        linkBanner_->show();
        return false;
    }

    clearLinkVisuals();
    linkModeArmed_ = false;
    linkKeyboardActive_ = false;
    linkSourceId_.clear();
    linkTargetId_.clear();
    if (btnDragLink_ != nullptr) {
        btnDragLink_->blockSignals(true);
        btnDragLink_->setChecked(false);
        btnDragLink_->blockSignals(false);
    }
    canvas_->setLinkModeActive(false);
    linkBanner_->hide();
    canvas_->setFocus();
    return true;
}

void GraphView::openAddLinkDialog() {
    std::vector<core::GraphNode> nodes;
    if (!focusedUid_.isEmpty() && focusOnlyBranch_) {
        const core::ExternalProposal* propPtr = previewProposal_.has_value() ? &(*previewProposal_) : nullptr;
        const core::RelationGraph authorGraph = core::buildGraph(
            allItems_, seriesList_, savedEdges_, missingNodes_, currentAuthorKey_, propPtr);
        QMap<QString, core::GraphNode> merged = authorGraph.nodes;
        for (auto it = graph_.nodes.constBegin(); it != graph_.nodes.constEnd(); ++it) {
            merged.insert(it.key(), it.value());
        }
        for (auto it = merged.constBegin(); it != merged.constEnd(); ++it) {
            nodes.push_back(it.value());
        }
    } else {
        for (auto it = graph_.nodes.constBegin(); it != graph_.nodes.constEnd(); ++it) {
            nodes.push_back(it.value());
        }
    }
    if (nodes.size() < 2) return;

    std::sort(nodes.begin(), nodes.end(), [](const core::GraphNode& a, const core::GraphNode& b) {
        return core::natural(a.title) < core::natural(b.title);
    });

    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("Добавить связь между главами"));
    dlg.setMinimumWidth(500);
    auto* lay = new QVBoxLayout(&dlg);
    lay->setContentsMargins(20, 18, 20, 18);
    lay->setSpacing(12);
    lay->addWidget(makeLabel(QStringLiteral("Связать две главы"), QStringLiteral("headline"), false, &dlg));

    auto* form = new QFormLayout();
    form->setSpacing(10);
    auto* srcBox = new QComboBox(&dlg);
    auto* dstBox = new QComboBox(&dlg);
    for (const core::GraphNode& n : nodes) {
        const QString cap = n.missing
                                ? QStringLiteral("[Нет на диске] %1").arg(n.title)
                                : QStringLiteral("%1 (%2 стр.)").arg(n.title).arg(n.pages);
        srcBox->addItem(cap, n.id);
        dstBox->addItem(cap, n.id);
    }
    if (NodeGraphicsItem* sel = selectedNodeItem(); sel != nullptr) {
        const int idx = srcBox->findData(sel->node().id);
        if (idx >= 0) {
            srcBox->setCurrentIndex(idx);
            dstBox->setCurrentIndex((idx + 1) % static_cast<int>(nodes.size()));
        }
    } else {
        dstBox->setCurrentIndex(1);
    }

    auto* kindBox = new QComboBox(&dlg);
    for (const QString& code : core::allEdgeKinds()) {
        kindBox->addItem(core::edgeKindLabel(code), code);
    }
    auto* noteEdit = new QLineEdit(&dlg);
    noteEdit->setPlaceholderText(QStringLiteral("Необязательно: например «Том 1 → Том 2»"));

    form->addRow(QStringLiteral("От (предыдущая)"), srcBox);
    form->addRow(QStringLiteral("К (следующая)"), dstBox);
    form->addRow(QStringLiteral("Тип связи"), kindBox);
    form->addRow(QStringLiteral("Пояснение"), noteEdit);
    lay->addLayout(form);

    auto* btns = new QHBoxLayout();
    btns->addStretch(1);
    btns->addWidget(makeButton(QStringLiteral("Отмена"), [&]() { dlg.reject(); }, {}, {}, {}, &dlg));
    btns->addWidget(makeButton(
        QStringLiteral("Связать"),
        [&]() {
            const QString sId = srcBox->currentData().toString();
            const QString dId = dstBox->currentData().toString();
            const QString kind = kindBox->currentData().toString();
            const core::LinkValidationResult ver = core::validateGraphLink(graph_, sId, dId, kind);
            if (!ver.valid) {
                QMessageBox::warning(&dlg, QStringLiteral("Нельзя добавить связь"), ver.reason);
                return;
            }
            dlg.accept();
        },
        QStringLiteral("check"), QStringLiteral("primary"), {}, &dlg));
    lay->addLayout(btns);

    if (dlg.exec() == QDialog::Accepted) {
        emit edgeAdded(srcBox->currentData().toString(), dstBox->currentData().toString(),
                       kindBox->currentData().toString(), noteEdit->text().trimmed());
    }
}

void GraphView::openAddMissingDialog() {
    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("Добавить пропущенную главу"));
    dlg.setMinimumWidth(440);
    auto* lay = new QVBoxLayout(&dlg);
    lay->setContentsMargins(20, 18, 20, 18);
    lay->setSpacing(12);
    lay->addWidget(makeLabel(QStringLiteral("Карточка отсутствующей главы"), QStringLiteral("headline"), false, &dlg));
    lay->addWidget(makeLabel(
        QStringLiteral("Она появится на графе пунктиром — так сразу видно, чего не хватает в серии."),
        QStringLiteral("muted"), true, &dlg));

    auto* form = new QFormLayout();
    auto* titleEdit = new QLineEdit(&dlg);
    titleEdit->setPlaceholderText(QStringLiteral("Например: Глава 2 или Том 5"));
    auto* dateEdit = new QLineEdit(&dlg);
    dateEdit->setPlaceholderText(QStringLiteral("Например: 2025-06 (необязательно)"));
    auto* noteEdit = new QLineEdit(&dlg);
    noteEdit->setPlaceholderText(QStringLiteral("Заметка (необязательно)"));
    form->addRow(QStringLiteral("Название"), titleEdit);
    form->addRow(QStringLiteral("Дата выхода"), dateEdit);
    form->addRow(QStringLiteral("Заметка"), noteEdit);
    lay->addLayout(form);

    auto* btns = new QHBoxLayout();
    btns->addStretch(1);
    btns->addWidget(makeButton(QStringLiteral("Отмена"), [&]() { dlg.reject(); }, {}, {}, {}, &dlg));
    btns->addWidget(makeButton(
        QStringLiteral("Добавить"),
        [&]() {
            if (titleEdit->text().trimmed().isEmpty()) {
                QMessageBox::warning(&dlg, QStringLiteral("Введите название"),
                                     QStringLiteral("Укажите название пропущенной части."));
                return;
            }
            dlg.accept();
        },
        QStringLiteral("add"), QStringLiteral("primary"), {}, &dlg));
    lay->addLayout(btns);

    if (dlg.exec() == QDialog::Accepted) {
        const QString author = authorDisplayMap_.value(currentAuthorKey_);
        const QString id = QStringLiteral("missing:") + QUuid::createUuid().toString(QUuid::Id128).left(8);
        emit missingAdded(id, titleEdit->text().trimmed(), author,
                          dateEdit->text().trimmed(), noteEdit->text().trimmed());
    }
}

void GraphView::deleteSelected() {
    if (EdgeGraphicsItem* selEdge = selectedEdgeItem();
        selEdge != nullptr && selEdge->edge().origin != QLatin1String("auto")) {
        const core::GraphEdge e = selEdge->edge();
        emit edgeDeleted(e.src, e.dst, e.kind);
        return;
    }
    if (NodeGraphicsItem* selNode = selectedNodeItem();
        selNode != nullptr && selNode->node().missing) {
        emit missingDeleted(selNode->node().id);
    }
}

void GraphView::triggerExternalAi() {
    std::vector<core::Item> visible;
    for (const QString& nid : graph_.nodeOrder) {
        const auto it = graph_.nodes.constFind(nid);
        if (it != graph_.nodes.constEnd() && it->item.has_value() && !it->missing) {
            visible.push_back(*it->item);
        }
    }
    emit openExternalAiRequested(visible, graph_.edges, authorDisplayMap_.value(currentAuthorKey_));
}

void GraphView::sendChain() {
    NodeGraphicsItem* sel = selectedNodeItem();
    const QString seedId = (sel != nullptr) ? sel->node().id : QString();
    const std::vector<core::Item> chain = core::extractReadingChain(graph_, seedId, /*includeExtras=*/true);
    if (chain.empty()) {
        QMessageBox::information(this, QStringLiteral("Нет глав для сборки"),
                                 QStringLiteral("В выбранной цепочке нет локальных папок."));
        return;
    }
    const QString title =
        (previewProposal_.has_value() && !previewProposal_->seriesTitle.isEmpty())
            ? previewProposal_->seriesTitle
            : chain.front().title;
    QString author = authorDisplayMap_.value(currentAuthorKey_);
    if (author.isEmpty()) {
        for (const core::Item& it : chain) {
            if (!it.author.isEmpty()) {
                author = it.author;
                break;
            }
        }
    }
    emit sendChainToBuilder(chain, title, author);
}

void GraphView::acceptProposal() {
    if (previewProposal_.has_value()) {
        const core::ExternalProposal prop = *previewProposal_;
        previewProposal_.reset();
        propBanner_->hide();
        emit proposalAccepted(prop);
    }
}

void GraphView::rejectProposal() {
    clearProposalPreview();
    emit proposalRejected();
}

}  // namespace mma::ui
