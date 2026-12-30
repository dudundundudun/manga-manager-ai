import os
import unittest
from itertools import combinations, pairwise

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
from PySide6.QtCore import QPoint, Qt
from PySide6.QtGui import QWheelEvent
from PySide6.QtTest import QTest
from PySide6.QtWidgets import QApplication

from manga_manager_ai.core.relations import GraphEdge, GraphNode, RelationGraph
from manga_manager_ai.ui.graph_view import GraphView, NodeGraphicsItem, _compute_layout


def chain(kind="sequel"):
    nodes = {str(i): GraphNode(str(i), f"Глава {i}") for i in range(1, 91)}
    return RelationGraph(nodes, [GraphEdge(a, b, kind) for a, b in pairwise(nodes)])


class GraphNavigationTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.app = QApplication.instance() or QApplication([])

    def check_layout(self, graph):
        positions = _compute_layout(graph)
        self.assertEqual(positions.keys(), graph.nodes.keys())
        cards = {
            uid: NodeGraphicsItem(node, None, None).boundingRect().translated(positions[uid])
            for uid, node in graph.nodes.items()
        }
        for a, b in combinations(cards, 2):
            self.assertFalse(cards[a].intersects(cards[b]), f"Перекрытие карточек {a} и {b}")
        return positions

    def test_long_chains_go_down_in_reading_order(self):
        for kind in ("sequel", "related", "alt"):
            with self.subTest(kind=kind):
                graph = chain(kind)
                positions = self.check_layout(graph)
                for edge in graph.edges:
                    self.assertLess(positions[edge.src].y(), positions[edge.dst].y(), edge)

    def test_branches_cycles_and_isolated_card_do_not_overlap(self):
        nodes = {uid: GraphNode(uid, uid) for uid in "abcdefghijkl"}
        edges = [
            GraphEdge("a", "b"), GraphEdge("a", "c"), GraphEdge("b", "d"), GraphEdge("c", "d"),
            GraphEdge("b", "e", "extra"), GraphEdge("e", "f", "alt"),
            GraphEdge("g", "h"), GraphEdge("h", "i"), GraphEdge("i", "g"),
            GraphEdge("j", "k", "related"), GraphEdge("k", "j", "related"),
        ]
        self.check_layout(RelationGraph(nodes, edges))
        fork = RelationGraph({k: nodes[k] for k in "abc"},
                             [GraphEdge("a", "b", "alt"), GraphEdge("a", "c")])
        positions = self.check_layout(fork)
        self.assertLess(positions["c"].x(), positions["b"].x())

    def test_readable_scale_and_keyboard_navigation(self):
        graph = chain()
        view = GraphView()
        self.addCleanup(view.close)
        view.resize(1280, 720)
        view.set_data([], [], [vars(e) for e in graph.edges], [vars(n) for n in graph.nodes.values()])
        view.show()
        canvas = view.canvas
        canvas.setFocus()
        self.app.processEvents()
        self.assertTrue(canvas.hasFocus())
        self.assertGreaterEqual(canvas.transform().m11(), 0.95)
        scroll = canvas.verticalScrollBar()
        self.assertGreater(scroll.maximum(), scroll.minimum())
        self.assertEqual(scroll.value(), scroll.minimum())

        QTest.keyClick(canvas, Qt.Key_End)
        self.assertEqual(scroll.value(), scroll.maximum())
        QTest.keyClick(canvas, Qt.Key_Home)
        self.assertEqual(scroll.value(), scroll.minimum())
        QTest.keyClick(canvas, Qt.Key_PageDown)
        after_down = scroll.value()
        self.assertGreater(after_down, scroll.minimum())
        self.assertLess(after_down, scroll.maximum())
        QTest.keyClick(canvas, Qt.Key_PageUp)
        self.assertLess(scroll.value(), after_down)
        QTest.keyClick(canvas, Qt.Key_Down)
        self.assertGreater(scroll.value(), scroll.minimum())
        QTest.keyClick(canvas, Qt.Key_Up)
        self.assertEqual(scroll.value(), scroll.minimum())

        canvas.scale(1.5, 1.5)
        QTest.keyClick(canvas, Qt.Key_0, Qt.ControlModifier)
        self.assertAlmostEqual(canvas.transform().m11(), 1.0)

    def test_wide_branch_reflows_and_wheel_scrolls_without_zoom(self):
        graph = chain("alt")
        view = GraphView()
        self.addCleanup(view.close)
        view.resize(1220, 780)
        view.set_data([], [], [vars(GraphEdge("1", k, "alt")) for k in list(graph.nodes)[1:]],
                      [vars(n) for n in graph.nodes.values()])
        view.show()
        canvas = view.canvas
        for width in (1220, 960, 1600):
            view.resize(width, 780)
            self.app.processEvents()
            self.app.processEvents()
            self.assertEqual(canvas.horizontalScrollBar().maximum(), 0)
            self.assertAlmostEqual(canvas.transform().m11(), 1.0)

        def wheel(modifiers, delta):
            vp = canvas.viewport()
            pos = vp.rect().center()
            event = QWheelEvent(pos, vp.mapToGlobal(pos), QPoint(), QPoint(0, delta),
                                Qt.NoButton, modifiers, Qt.ScrollUpdate, False)
            self.app.sendEvent(vp, event)

        scroll = canvas.verticalScrollBar()
        old = scroll.value()
        wheel(Qt.NoModifier, -120)
        self.assertGreater(scroll.value(), old)
        self.assertAlmostEqual(canvas.transform().m11(), 1.0)
        wheel(Qt.ControlModifier, 120)
        self.assertGreater(canvas.transform().m11(), 1.0)
        view.fit_graph()
        self.assertLess(canvas.transform().m11(), 1.0)
        view.zoom_button.click()
        self.assertAlmostEqual(canvas.transform().m11(), 1.0)
