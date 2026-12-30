#pragma once

#include "core/models.hpp"
#include "core/planner.hpp"
#include "core/relations.hpp"
#include "core/storage.hpp"

#include <QComboBox>
#include <QFrame>
#include <QGraphicsItem>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QHash>
#include <QLabel>
#include <QMap>
#include <QPainterPath>
#include <QPixmap>
#include <QPointF>
#include <QPolygonF>
#include <QPushButton>
#include <QRectF>
#include <QString>
#include <QTimer>
#include <QWidget>

#include <functional>
#include <optional>
#include <vector>

namespace mma::ui {

inline constexpr int kGraphNodeW = 320;
inline constexpr int kGraphNodeH = 116;
inline constexpr int kGraphVGap = 76;
inline constexpr int kGraphHGap = 48;
inline constexpr int kGraphMargin = 34;

class EdgeGraphicsItem;
class LinkDraftGraphicsItem;

enum class LinkVisualState {
    None,
    Source,
    ValidTarget,
    InvalidTarget,
};

/// Interactive card representing a local manga chapter or a missing-chapter placeholder on the vertical graph.
class NodeGraphicsItem : public QGraphicsItem {
public:
    enum { Type = UserType + 101 };
    int type() const override { return Type; }

    NodeGraphicsItem(const core::GraphNode& node,
                     std::function<void()> onMove,
                     std::function<void(const core::GraphNode&)> onDoubleClick);
    ~NodeGraphicsItem() override;

    const core::GraphNode& node() const noexcept { return node_; }
    void setOnMove(std::function<void()> cb) { onMove_ = std::move(cb); }

    void setLinkVisualState(LinkVisualState state, const QString& badgeHint = {});
    LinkVisualState linkVisualState() const noexcept { return linkState_; }
    QString linkBadgeHint() const { return linkBadgeHint_; }
    bool isPointOnLinkPort(const QPointF& localPos) const noexcept;
    QPointF linkPortScenePos() const;

    QRectF boundingRect() const override;
    void paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget = nullptr) override;

    QPointF centerTop() const;
    QPointF centerBottom() const;

    std::vector<EdgeGraphicsItem*> edges;

protected:
    QVariant itemChange(GraphicsItemChange change, const QVariant& value) override;
    void mouseDoubleClickEvent(QGraphicsSceneMouseEvent* event) override;

private:
    core::GraphNode node_;
    std::function<void()> onMove_;
    std::function<void(const core::GraphNode&)> onDoubleClick_;
    QPixmap cover_;
    LinkVisualState linkState_ = LinkVisualState::None;
    QString linkBadgeHint_;
};

/// Live rubber-band directional arrow preview rendered while dragging or keyboard-selecting a new link (F09).
class LinkDraftGraphicsItem : public QGraphicsItem {
public:
    enum { Type = UserType + 103 };
    int type() const override { return Type; }

    LinkDraftGraphicsItem();

    void updateDraft(const QPointF& srcPt,
                     const QPointF& dstPt,
                     const QString& kind,
                     bool hasTarget,
                     bool valid,
                     const QString& labelText);

    QString kind() const { return kind_; }
    bool isValidTarget() const noexcept { return valid_; }
    bool hasTarget() const noexcept { return hasTarget_; }
    QString labelText() const { return labelText_; }
    QPointF startPoint() const noexcept { return p1_; }
    QPointF endPoint() const noexcept { return p2_; }

    QRectF boundingRect() const override;
    void paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget = nullptr) override;

private:
    QPointF p1_;
    QPointF p2_;
    QString kind_ = QStringLiteral("sequel");
    bool hasTarget_ = false;
    bool valid_ = true;
    QString labelText_;
    QPainterPath path_;
    QPolygonF arrow_;
    QRectF labelRect_;
};

/// Directional relation arrow (sequel / extra / alt / related) with readable pill label and outer rails.
class EdgeGraphicsItem : public QGraphicsItem {
public:
    enum { Type = UserType + 102 };
    int type() const override { return Type; }

    EdgeGraphicsItem(const core::GraphEdge& edge, NodeGraphicsItem* srcItem, NodeGraphicsItem* dstItem);
    ~EdgeGraphicsItem() override;

    void detachNode(NodeGraphicsItem* node) noexcept;
    void detachAll() noexcept;

    const core::GraphEdge& edge() const noexcept { return edge_; }
    NodeGraphicsItem* srcItem() const noexcept { return srcItem_; }
    NodeGraphicsItem* dstItem() const noexcept { return dstItem_; }

    void setRail(double rail) { rail_ = rail; }
    void syncGeometry();

    QRectF boundingRect() const override;
    QPainterPath shape() const override;
    void paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget = nullptr) override;

private:
    core::GraphEdge edge_;
    NodeGraphicsItem* srcItem_ = nullptr;
    NodeGraphicsItem* dstItem_ = nullptr;
    QPointF p1_;
    QPointF p2_;
    QPainterPath path_;
    QPolygonF arrow_;
    QRectF labelRect_;
    double rail_ = 0.0;
};

/// Scrollable, zoomable vertical canvas supporting wheel, arrows, PgUp/PgDn, Home/End, Ctrl+wheel, Ctrl+0,
/// plus mouse drag-to-link and keyboard link-creation gestures (F09).
class GraphCanvas : public QGraphicsView {
    Q_OBJECT

public:
    explicit GraphCanvas(QGraphicsScene* scene, QWidget* parent = nullptr);

    void zoom(std::optional<double> factor = std::nullopt, bool anchorUnderMouse = false);
    void navigate(int key);

    void setLinkModeActive(bool active);
    bool isLinkModeActive() const noexcept { return linkModeActive_; }
    bool isDraggingLink() const noexcept { return draggingLink_; }
    void resetLinkDragInteraction();

signals:
    void contextRequested(QGraphicsItem* item, const QPoint& globalPos);
    void widthChanged();
    void zoomChanged(double scale);
    void linkDragStartRequested(NodeGraphicsItem* sourceNode, const QPointF& scenePos);
    void linkDragMoveRequested(const QPointF& scenePos, NodeGraphicsItem* hoveredNode);
    void linkDragFinishRequested(const QPointF& scenePos, NodeGraphicsItem* targetNode);
    void linkKeyboardStartRequested();
    void linkKeyboardCycleTarget(int delta);
    void linkKeyboardSelectKind(const QString& kind);
    void linkKeyboardConfirmRequested();
    void linkCancelRequested();

protected:
    void resizeEvent(QResizeEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    bool focusNextPrevChild(bool next) override;

private:
    NodeGraphicsItem* nodeAtViewportPos(const QPoint& vpPos) const;

    bool linkModeActive_ = false;
    bool draggingLink_ = false;
};

/// Layer each connected component top-to-bottom, wrapping wide levels into at most `columns` cards per row.
QHash<QString, QPointF> computeGraphLayout(const core::RelationGraph& graph, int columns = 3);

/// Visual AniDB-style vertical Relation Graph tab («Связи», F02).
class GraphView : public QWidget {
    Q_OBJECT

public:
    explicit GraphView(QWidget* parent = nullptr);
    ~GraphView() override;

    void setData(const std::vector<core::Item>& items,
                 const std::vector<core::Series>& seriesList,
                 const std::vector<core::RelationEdge>& savedEdges,
                 const std::vector<core::MissingNode>& missingNodes,
                 int pendingProposals = 0);

    void selectAuthorKey(const QString& authorKey);
    void focusItem(const core::Item& item);
    void toggleFocusScope();
    void clearItemFocus();

    void showProposalPreview(const core::ExternalProposal& proposal);
    void clearProposalPreview();
    bool hasProposalPreview() const noexcept { return previewProposal_.has_value(); }
    void acceptProposal();
    void rejectProposal();

    void resetZoom();
    void fitGraph();
    void rebuildScene();

    /// Interactive dialogs & direct programmatic actions (for UI buttons and tests).
    void openAddLinkDialog();
    bool addLinkDirect(const QString& srcId,
                       const QString& dstId,
                       const QString& kind,
                       const QString& note = {},
                       QString* errorOut = nullptr);
    void openAddMissingDialog();
    void deleteSelected();
    void sendChain();

    /// Drag-to-link & keyboard link creation controls (F09).
    void setLinkDragMode(bool enabled);
    void setActiveLinkKind(const QString& kind);
    bool startKeyboardLinkMode(const QString& sourceId = {});
    void cycleKeyboardLinkTarget(int delta);
    bool confirmKeyboardLink();
    void cancelLinkMode(const QString& feedbackMsg = {});

    bool isLinkModeActive() const noexcept { return linkModeArmed_ || !linkSourceId_.isEmpty(); }
    QString activeLinkSourceId() const { return linkSourceId_; }
    QString activeLinkTargetId() const { return linkTargetId_; }
    QString activeLinkKind() const;
    QString lastLinkFeedback() const { return lastLinkFeedback_; }
    core::LinkValidationResult activeLinkValidation() const { return lastLinkValidation_; }
    LinkDraftGraphicsItem* linkDraftItem() const noexcept { return linkDraft_; }

    /// Inspection accessors for GUI tests and MainWindow integration.
    const core::RelationGraph& graph() const noexcept { return graph_; }
    const QHash<QString, NodeGraphicsItem*>& nodeGraphics() const noexcept { return nodeGraphics_; }
    const std::vector<EdgeGraphicsItem*>& edgeGraphics() const noexcept { return edges_; }
    QString currentAuthorKey() const { return currentAuthorKey_; }
    QString focusedUid() const { return focusedUid_; }
    bool isFocusOnlyBranch() const noexcept { return focusOnlyBranch_; }

    QGraphicsScene* scene() const noexcept { return scene_; }
    GraphCanvas* canvas() const noexcept { return canvas_; }
    QComboBox* authorCombo() const noexcept { return authorCombo_; }
    QFrame* focusBanner() const noexcept { return focusBanner_; }
    QLabel* focusLabel() const noexcept { return focusLabel_; }
    QPushButton* focusToggleButton() const noexcept { return btnFocusToggle_; }
    QPushButton* focusClearButton() const noexcept { return btnFocusClear_; }
    QFrame* proposalBanner() const noexcept { return propBanner_; }
    QFrame* linkBanner() const noexcept { return linkBanner_; }
    QLabel* linkStatusLabel() const noexcept { return linkStatusLabel_; }
    QPushButton* dragLinkButton() const noexcept { return btnDragLink_; }
    QComboBox* linkKindCombo() const noexcept { return linkKindCombo_; }
    QPushButton* linkButton() const noexcept { return btnLink_; }
    QPushButton* missingButton() const noexcept { return btnMissing_; }
    QPushButton* deleteButton() const noexcept { return btnDel_; }
    QPushButton* externalAiButton() const noexcept { return btnExtAi_; }
    QPushButton* sendToBuildButton() const noexcept { return btnToBuild_; }
    QPushButton* zoomButton() const noexcept { return zoomButton_; }
    QPushButton* fitButton() const noexcept { return fitButton_; }

signals:
    void sendChainToBuilder(const std::vector<core::Item>& items, const QString& title, const QString& author);
    void openExternalAiRequested(const std::vector<core::Item>& visibleItems,
                                 const std::vector<core::GraphEdge>& edges,
                                 const QString& authorLabel);
    void edgeAdded(const QString& src, const QString& dst, const QString& kind, const QString& note);
    void edgeDeleted(const QString& src, const QString& dst, const QString& kind);
    void missingAdded(const QString& id,
                      const QString& title,
                      const QString& author,
                      const QString& date,
                      const QString& note);
    void missingDeleted(const QString& id);
    void proposalAccepted(const core::ExternalProposal& proposal);
    void proposalRejected();
    void requestOpenReader(const core::Item& item);
    void requestEditItem(const core::Item& item);
    void requestOnlineLookup(const core::Item& item);
    void requestRevealItem(const core::Item& item);
    void requestOpenFolder(const QString& path);
    void requestRenameItem(const core::Item& item);
    void requestDeleteItems(const std::vector<core::Item>& items);

protected:
    void showEvent(QShowEvent* event) override;

private:
    int columnCount() const;
    void updateBounds();
    void onNodeMoved();
    void reflow();
    void startView();
    void onAuthorChanged(int index);
    void showCanvasMenu(QGraphicsItem* hit, const QPoint& globalPos);
    void updateControls();
    void openNodeViewer(const core::GraphNode& node);
    void triggerExternalAi();
    NodeGraphicsItem* selectedNodeItem() const;
    EdgeGraphicsItem* selectedEdgeItem() const;
    void onLinkDragStart(NodeGraphicsItem* sourceNode, const QPointF& scenePos);
    void onLinkDragMove(const QPointF& scenePos, NodeGraphicsItem* hoveredNode);
    void onLinkDragFinish(const QPointF& scenePos, NodeGraphicsItem* targetNode);
    void updateLinkVisuals(const QPointF& cursorScenePos, bool cursorActive);
    void clearLinkVisuals();

    std::vector<core::Item> allItems_;
    std::vector<core::Series> seriesList_;
    std::vector<core::RelationEdge> savedEdges_;
    std::vector<core::MissingNode> missingNodes_;
    QMap<QString, QString> authorDisplayMap_;
    QString currentAuthorKey_ = QStringLiteral("__all__");

    core::RelationGraph graph_;
    QHash<QString, NodeGraphicsItem*> nodeGraphics_;
    std::vector<EdgeGraphicsItem*> edges_;
    LinkDraftGraphicsItem* linkDraft_ = nullptr;
    bool linkModeArmed_ = false;
    bool linkKeyboardActive_ = false;
    QString linkSourceId_;
    QString linkTargetId_;
    QPointF linkCursorScenePos_;
    QString lastLinkFeedback_;
    core::LinkValidationResult lastLinkValidation_;
    std::optional<core::ExternalProposal> previewProposal_;
    int pendingCount_ = 0;

    QString focusedUid_;
    bool focusOnlyBranch_ = false;
    int columns_ = 0;
    QString viewKey_;
    bool manualLayout_ = false;

    QComboBox* authorCombo_ = nullptr;
    QPushButton* btnDragLink_ = nullptr;
    QComboBox* linkKindCombo_ = nullptr;
    QPushButton* btnLink_ = nullptr;
    QPushButton* btnMissing_ = nullptr;
    QPushButton* btnDel_ = nullptr;
    QPushButton* btnExtAi_ = nullptr;
    QPushButton* btnToBuild_ = nullptr;

    QFrame* linkBanner_ = nullptr;
    QLabel* linkStatusLabel_ = nullptr;
    QPushButton* btnLinkCancel_ = nullptr;

    QFrame* propBanner_ = nullptr;
    QLabel* propLabel_ = nullptr;

    QFrame* focusBanner_ = nullptr;
    QLabel* focusLabel_ = nullptr;
    QPushButton* btnFocusToggle_ = nullptr;
    QPushButton* btnFocusAi_ = nullptr;
    QPushButton* btnFocusClear_ = nullptr;

    QGraphicsScene* scene_ = nullptr;
    GraphCanvas* canvas_ = nullptr;
    QTimer* resizeTimer_ = nullptr;

    QLabel* hintLbl_ = nullptr;
    QPushButton* zoomButton_ = nullptr;
    QPushButton* fitButton_ = nullptr;
};

}  // namespace mma::ui
