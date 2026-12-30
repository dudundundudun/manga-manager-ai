#include "core/relations.hpp"
#include "core/win_paths.hpp"
#include "ui/graph_view.hpp"
#include "ui/main_window.hpp"
#include "ui/style.hpp"

#include <QApplication>
#include <QDir>
#include <QGraphicsView>
#include <QMouseEvent>
#include <QPoint>
#include <QPointF>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <vector>

using namespace mma::core;
using namespace mma::ui;

namespace {

void sendMouseDrag(GraphCanvas* canvas,
                   const QPoint& startVp,
                   const QPoint& midVp,
                   const QPoint& endVp,
                   Qt::KeyboardModifiers mods = Qt::NoModifier) {
    QWidget* vp = canvas->viewport();
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(startVp), QPointF(vp->mapToGlobal(startVp)),
                      Qt::LeftButton, Qt::LeftButton, mods);
    QApplication::sendEvent(vp, &press);
    QApplication::processEvents();

    QMouseEvent move1(QEvent::MouseMove, QPointF(midVp), QPointF(vp->mapToGlobal(midVp)),
                      Qt::NoButton, Qt::LeftButton, mods);
    QApplication::sendEvent(vp, &move1);
    QApplication::processEvents();

    QMouseEvent move2(QEvent::MouseMove, QPointF(endVp), QPointF(vp->mapToGlobal(endVp)),
                      Qt::NoButton, Qt::LeftButton, mods);
    QApplication::sendEvent(vp, &move2);
    QApplication::processEvents();

    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(endVp), QPointF(vp->mapToGlobal(endVp)),
                        Qt::LeftButton, Qt::NoButton, mods);
    QApplication::sendEvent(vp, &release);
    QApplication::processEvents();
}

std::vector<MissingNode> makeThreeNodes() {
    return {
        {QStringLiteral("n1"), QStringLiteral("Chapter 1"), QStringLiteral("Mika"), QStringLiteral("2024"), {}},
        {QStringLiteral("n2"), QStringLiteral("Chapter 2"), QStringLiteral("Mika"), QStringLiteral("2025"), {}},
        {QStringLiteral("n3"), QStringLiteral("Chapter 3"), QStringLiteral("Mika"), QStringLiteral("2026"), {}},
    };
}

}  // namespace

class TestGraphLinkDragF09 final : public QObject {
    Q_OBJECT

private slots:
    void drag_arrow_shows_direction_target_kind_creates_edge_and_returns_to_selection() {
        GraphView view;
        view.resize(1200, 820);
        const auto nodes = makeThreeNodes();
        std::vector<RelationEdge> saved;
        view.setData({}, {}, saved, nodes);
        view.show();
        QApplication::processEvents();

        int addedCount = 0;
        QString lastSrc, lastDst, lastKind;
        QObject::connect(&view, &GraphView::edgeAdded, &view,
                         [&](const QString& s, const QString& d, const QString& k, const QString&) {
                             ++addedCount;
                             lastSrc = s;
                             lastDst = d;
                             lastKind = k;
                             saved.push_back(RelationEdge{s, d, k, {}, QStringLiteral("user"), {}});
                             view.setData({}, {}, saved, nodes);
                         });

        GraphCanvas* canvas = view.canvas();
        QCOMPARE(canvas->dragMode(), QGraphicsView::ScrollHandDrag);

        // 1) Arm link-drag mode, choose "extra" kind, drag from n1 -> n2
        view.setActiveLinkKind(QStringLiteral("extra"));
        view.dragLinkButton()->click();
        QVERIFY(view.isLinkModeActive());
        QCOMPARE(canvas->dragMode(), QGraphicsView::NoDrag);

        NodeGraphicsItem* g1 = view.nodeGraphics().value(QStringLiteral("n1"));
        NodeGraphicsItem* g2 = view.nodeGraphics().value(QStringLiteral("n2"));
        QVERIFY(g1 != nullptr && g2 != nullptr);

        const QPoint p1 = canvas->mapFromScene(g1->sceneBoundingRect().center());
        const QPoint p2 = canvas->mapFromScene(g2->sceneBoundingRect().center());
        const QPoint mid((p1.x() + p2.x()) / 2, (p1.y() + p2.y()) / 2);

        // Step-by-step press + hover target to inspect live preview arrow & target highlight before release
        QWidget* vp = canvas->viewport();
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(p1), QPointF(vp->mapToGlobal(p1)),
                          Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(vp, &press);
        QMouseEvent hoverTarget(QEvent::MouseMove, QPointF(p2), QPointF(vp->mapToGlobal(p2)),
                                Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(vp, &hoverTarget);
        QApplication::processEvents();

        QVERIFY2(view.linkDraftItem() != nullptr, "Live directional preview arrow must exist during drag");
        QCOMPARE(view.linkDraftItem()->kind(), QStringLiteral("extra"));
        QVERIFY(view.linkDraftItem()->hasTarget());
        QVERIFY(view.linkDraftItem()->isValidTarget());
        QVERIFY(view.linkDraftItem()->labelText().contains(QStringLiteral("бонус")));
        QCOMPARE(g1->linkVisualState(), LinkVisualState::Source);
        QCOMPARE(g2->linkVisualState(), LinkVisualState::ValidTarget);
        QVERIFY(view.linkBanner()->isVisible());

        // Release on n2 -> creates edge AND cleanly returns to normal selection mode!
        QMouseEvent release(QEvent::MouseButtonRelease, QPointF(p2), QPointF(vp->mapToGlobal(p2)),
                            Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(vp, &release);
        QApplication::processEvents();

        QCOMPARE(addedCount, 1);
        QCOMPARE(lastSrc, QStringLiteral("n1"));
        QCOMPARE(lastDst, QStringLiteral("n2"));
        QCOMPARE(lastKind, QStringLiteral("extra"));
        QVERIFY(!view.isLinkModeActive());
        QVERIFY(!view.dragLinkButton()->isChecked());
        QCOMPARE(canvas->dragMode(), QGraphicsView::ScrollHandDrag);
        QVERIFY(view.linkDraftItem() == nullptr);

        // 2) Direct drag from bottom connector port in NORMAL selection mode (without clicking toolbar button!)
        view.setActiveLinkKind(QStringLiteral("sequel"));
        g1 = view.nodeGraphics().value(QStringLiteral("n1"));
        g2 = view.nodeGraphics().value(QStringLiteral("n2"));
        const QPoint portPt = canvas->mapFromScene(g1->linkPortScenePos());
        const QPoint p2After = canvas->mapFromScene(g2->sceneBoundingRect().center());
        sendMouseDrag(canvas, portPt, mid, p2After);

        QCOMPARE(addedCount, 2);
        QCOMPARE(lastSrc, QStringLiteral("n1"));
        QCOMPARE(lastDst, QStringLiteral("n2"));
        QCOMPARE(lastKind, QStringLiteral("sequel"));
        QVERIFY(!view.isLinkModeActive());
        QCOMPARE(canvas->dragMode(), QGraphicsView::ScrollHandDrag);

        view.close();
    }

    void self_loop_sequel_cycle_duplicate_and_cancel_are_rejected_cleanly() {
        GraphView view;
        view.resize(1200, 820);
        const auto nodes = makeThreeNodes();
        // Existing sequel chain: n1 -> n2 -> n3
        std::vector<RelationEdge> saved = {
            {QStringLiteral("n1"), QStringLiteral("n2"), QStringLiteral("sequel"), {}, QStringLiteral("user"), {}},
            {QStringLiteral("n2"), QStringLiteral("n3"), QStringLiteral("sequel"), {}, QStringLiteral("user"), {}},
        };
        view.setData({}, {}, saved, nodes);
        view.show();
        QApplication::processEvents();

        int addedCount = 0;
        QObject::connect(&view, &GraphView::edgeAdded, &view,
                         [&](const QString&, const QString&, const QString&, const QString&) { ++addedCount; });

        GraphCanvas* canvas = view.canvas();
        NodeGraphicsItem* g1 = view.nodeGraphics().value(QStringLiteral("n1"));
        NodeGraphicsItem* g2 = view.nodeGraphics().value(QStringLiteral("n2"));
        NodeGraphicsItem* g3 = view.nodeGraphics().value(QStringLiteral("n3"));
        const QPoint p1 = canvas->mapFromScene(g1->sceneBoundingRect().center());
        const QPoint p2 = canvas->mapFromScene(g2->sceneBoundingRect().center());
        const QPoint p3 = canvas->mapFromScene(g3->sceneBoundingRect().center());

        // 1) Self-loop n1 -> n1 rejected!
        view.setActiveLinkKind(QStringLiteral("sequel"));
        view.setLinkDragMode(true);
        sendMouseDrag(canvas, p1, p1 + QPoint(20, 20), p1);
        QCOMPARE(addedCount, 0);
        QCOMPARE(view.activeLinkValidation().code, QStringLiteral("self_loop"));
        QVERIFY(view.lastLinkFeedback().contains(QStringLiteral("Петля")));
        QCOMPARE(canvas->dragMode(), QGraphicsView::ScrollHandDrag);

        // 2) Forbidden sequel cycle n3 -> n1 rejected!
        view.setLinkDragMode(true);
        QWidget* vp = canvas->viewport();
        QMouseEvent press3(QEvent::MouseButtonPress, QPointF(p3), QPointF(vp->mapToGlobal(p3)),
                           Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(vp, &press3);
        QMouseEvent hover1(QEvent::MouseMove, QPointF(p1), QPointF(vp->mapToGlobal(p1)),
                           Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(vp, &hover1);
        QApplication::processEvents();

        QVERIFY(view.linkDraftItem() != nullptr);
        QVERIFY(!view.linkDraftItem()->isValidTarget());
        QCOMPARE(g1->linkVisualState(), LinkVisualState::InvalidTarget);
        QCOMPARE(view.activeLinkValidation().code, QStringLiteral("cycle"));

        QMouseEvent rel1(QEvent::MouseButtonRelease, QPointF(p1), QPointF(vp->mapToGlobal(p1)),
                         Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(vp, &rel1);
        QApplication::processEvents();
        QCOMPARE(addedCount, 0);
        QVERIFY(view.lastLinkFeedback().contains(QStringLiteral("цикл")));
        QCOMPARE(canvas->dragMode(), QGraphicsView::ScrollHandDrag);

        // 3) Duplicate edge n1 -> n2 (sequel) rejected!
        view.setLinkDragMode(true);
        sendMouseDrag(canvas, p1, QPoint((p1.x() + p2.x()) / 2, (p1.y() + p2.y()) / 2), p2);
        QCOMPARE(addedCount, 0);
        QCOMPARE(view.activeLinkValidation().code, QStringLiteral("duplicate"));
        QVERIFY(view.lastLinkFeedback().contains(QStringLiteral("Дубликат")));
        QCOMPARE(canvas->dragMode(), QGraphicsView::ScrollHandDrag);

        // 4) Cancel with Escape during active drag restores selection mode cleanly!
        view.setLinkDragMode(true);
        QMouseEvent press1(QEvent::MouseButtonPress, QPointF(p1), QPointF(vp->mapToGlobal(p1)),
                           Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(vp, &press1);
        QApplication::processEvents();
        QVERIFY(view.isLinkModeActive());
        QTest::keyClick(canvas, Qt::Key_Escape);
        QApplication::processEvents();
        QCOMPARE(addedCount, 0);
        QVERIFY(!view.isLinkModeActive());
        QVERIFY(view.linkDraftItem() == nullptr);
        QCOMPARE(canvas->dragMode(), QGraphicsView::ScrollHandDrag);

        // 5) Releasing on empty canvas cancels cleanly without adding edge
        view.setLinkDragMode(true);
        sendMouseDrag(canvas, p1, QPoint(5, 5), QPoint(5, 5));
        QCOMPARE(addedCount, 0);
        QVERIFY(!view.isLinkModeActive());
        QCOMPARE(canvas->dragMode(), QGraphicsView::ScrollHandDrag);

        view.close();
    }

    void keyboard_only_linking_flow_and_persistence_in_main_window() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        MainWindow w(winJoinPath(tmp.path(), QStringLiteral("profile")));
        w.resize(1280, 900);
        w.show();
        w.switchDemo();
        QVERIFY(w.startScan());
        QVERIFY(w.waitForTasks(15000));

        w.switchTab(1);
        GraphView* gv = w.graphView();
        GraphCanvas* canvas = gv->canvas();
        canvas->setFocus();
        QApplication::processEvents();
        QVERIFY(gv->graph().nodeOrder.size() >= 3);

        // Select first node, press 'L' to start keyboard link mode (zero mouse!)
        const QString srcId = gv->graph().nodeOrder[0];
        gv->scene()->clearSelection();
        gv->nodeGraphics().value(srcId)->setSelected(true);
        QApplication::processEvents();

        QTest::keyClick(canvas, Qt::Key_L);
        QApplication::processEvents();
        QVERIFY(gv->isLinkModeActive());
        QCOMPARE(gv->activeLinkSourceId(), srcId);
        QVERIFY(!gv->activeLinkTargetId().isEmpty());
        QVERIFY(gv->linkDraftItem() != nullptr);

        // Switch kind via number keys '4' ("related") -> '3' ("alt") -> '2' ("extra")
        QTest::keyClick(canvas, Qt::Key_4);
        QCOMPARE(gv->activeLinkKind(), QStringLiteral("related"));
        QCOMPARE(gv->linkDraftItem()->kind(), QStringLiteral("related"));
        QTest::keyClick(canvas, Qt::Key_3);
        QCOMPARE(gv->activeLinkKind(), QStringLiteral("alt"));
        QTest::keyClick(canvas, Qt::Key_2);
        QCOMPARE(gv->activeLinkKind(), QStringLiteral("extra"));

        // Cycle targets with Tab until we land on a valid distinct target
        const QString firstTarget = gv->activeLinkTargetId();
        QTest::keyClick(canvas, Qt::Key_Tab);
        QApplication::processEvents();
        QVERIFY(gv->activeLinkTargetId() != firstTarget);

        // Find a valid target (skipping self-loop if Tab landed on srcId)
        for (int guard = 0; guard < gv->graph().nodeOrder.size(); ++guard) {
            if (gv->activeLinkValidation().valid) break;
            QTest::keyClick(canvas, Qt::Key_Tab);
            QApplication::processEvents();
        }
        QVERIFY(gv->activeLinkValidation().valid);
        const QString chosenTarget = gv->activeLinkTargetId();

        // Confirm with Enter -> persists edge in SQLite & returns cleanly to selection mode!
        QTest::keyClick(canvas, Qt::Key_Return);
        QApplication::processEvents();

        QVERIFY(!gv->isLinkModeActive());
        QCOMPARE(canvas->dragMode(), QGraphicsView::ScrollHandDrag);
        bool persisted = false;
        for (const auto& e : w.store()->listEdges()) {
            if (e.src == srcId && e.dst == chosenTarget && e.kind == QLatin1String("extra")) {
                persisted = true;
                break;
            }
        }
        QVERIFY2(persisted, "Keyboard-created link must be persisted to SQLite Store");

        // Pressing L again and confirming the EXACT same (srcId -> chosenTarget, extra) is rejected as duplicate!
        gv->scene()->clearSelection();
        gv->nodeGraphics().value(srcId)->setSelected(true);
        QTest::keyClick(canvas, Qt::Key_L);
        QTest::keyClick(canvas, Qt::Key_2);
        for (int guard = 0; guard < gv->graph().nodeOrder.size(); ++guard) {
            if (gv->activeLinkTargetId() == chosenTarget) break;
            QTest::keyClick(canvas, Qt::Key_Tab);
            QApplication::processEvents();
        }
        QCOMPARE(gv->activeLinkTargetId(), chosenTarget);
        QCOMPARE(gv->activeLinkValidation().code, QStringLiteral("duplicate"));
        const auto edgesBefore = w.store()->listEdges().size();
        QTest::keyClick(canvas, Qt::Key_Return);
        QApplication::processEvents();
        QCOMPARE(w.store()->listEdges().size(), edgesBefore);
        QVERIFY(gv->isLinkModeActive());  // Stays in keyboard mode so user can press Esc or pick another target

        // Escape cancels cleanly and restores ScrollHandDrag
        QTest::keyClick(canvas, Qt::Key_Escape);
        QApplication::processEvents();
        QVERIFY(!gv->isLinkModeActive());
        QCOMPARE(canvas->dragMode(), QGraphicsView::ScrollHandDrag);

        w.close();
    }
};

QTEST_MAIN(TestGraphLinkDragF09)
#include "test_graph_link_drag_f09.moc"
