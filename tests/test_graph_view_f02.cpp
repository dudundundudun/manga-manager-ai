#include "core/relations.hpp"
#include "ui/graph_view.hpp"
#include "ui/main_window.hpp"
#include "ui/style.hpp"

#include <QApplication>
#include <QDir>
#include <QFontDatabase>
#include <QPoint>
#include <QPointF>
#include <QRectF>
#include <QScrollBar>
#include <QTemporaryDir>
#include <QWheelEvent>
#include <QtTest/QtTest>

#include <cmath>
#include <vector>

using namespace mma;

namespace {

core::RelationGraph makeChain(const QString& kind = QStringLiteral("sequel"), int count = 90) {
    core::RelationGraph g;
    for (int i = 1; i <= count; ++i) {
        core::GraphNode n;
        n.id = QString::number(i);
        n.title = QStringLiteral("Глава %1").arg(i);
        n.missing = true;
        n.badge = QStringLiteral("Нет на диске");
        g.insertNode(std::move(n));
    }
    for (int i = 1; i < count; ++i) {
        g.edges.push_back(core::GraphEdge{QString::number(i), QString::number(i + 1), kind});
    }
    return g;
}

QHash<QString, QPointF> checkLayoutNoOverlap(const core::RelationGraph& graph, int columns = 3) {
    const QHash<QString, QPointF> positions = ui::computeGraphLayout(graph, columns);
    if (positions.size() != graph.nodes.size()) {
        qFatal("Layout position count mismatch");
    }
    std::vector<QPair<QString, QRectF>> cards;
    cards.reserve(static_cast<std::size_t>(graph.nodes.size()));
    for (auto it = graph.nodes.constBegin(); it != graph.nodes.constEnd(); ++it) {
        ui::NodeGraphicsItem item(it.value(), {}, {});
        cards.emplace_back(it.key(), item.boundingRect().translated(positions.value(it.key())));
    }
    for (std::size_t i = 0; i < cards.size(); ++i) {
        for (std::size_t j = i + 1; j < cards.size(); ++j) {
            if (cards[i].second.intersects(cards[j].second)) {
                qFatal("Overlap between cards %s and %s",
                       qPrintable(cards[i].first), qPrintable(cards[j].first));
            }
        }
    }
    return positions;
}

std::vector<core::RelationEdge> toSavedEdges(const std::vector<core::GraphEdge>& edges) {
    std::vector<core::RelationEdge> out;
    out.reserve(edges.size());
    for (const auto& e : edges) {
        out.push_back(core::RelationEdge{e.src, e.dst, e.kind, e.note, e.origin, {}});
    }
    return out;
}

std::vector<core::MissingNode> toMissingNodes(const core::RelationGraph& graph) {
    std::vector<core::MissingNode> out;
    out.reserve(static_cast<std::size_t>(graph.nodes.size()));
    for (const QString& id : graph.nodeOrder) {
        const auto& n = graph.nodes.value(id);
        out.push_back(core::MissingNode{n.id, n.title, n.author, n.date, n.note});
    }
    return out;
}

}  // namespace

class TestGraphViewF02 final : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        if (!QFontDatabase::families().contains(QStringLiteral("Segoe UI"))) {
            for (const char* f : {"segoeui", "seguisb", "segoeuib"}) {
                QFontDatabase::addApplicationFont(
                    QStringLiteral("C:/Windows/Fonts/%1.ttf").arg(QLatin1String(f)));
            }
        }
        if (auto* app = qobject_cast<QApplication*>(QCoreApplication::instance())) {
            ui::applyAppTheme(*app);
        }
    }

    void long_chains_go_down_in_reading_order_without_overlap() {
        for (const QString& kind : {QStringLiteral("sequel"), QStringLiteral("related"), QStringLiteral("alt")}) {
            const core::RelationGraph graph = makeChain(kind, 90);
            const QHash<QString, QPointF> positions = checkLayoutNoOverlap(graph);
            for (const core::GraphEdge& e : graph.edges) {
                QVERIFY2(positions.value(e.src).y() < positions.value(e.dst).y(),
                         qPrintable(QStringLiteral("%1: %2 -> %3").arg(kind, e.src, e.dst)));
            }
        }
    }

    void branches_cycles_and_isolated_card_do_not_overlap() {
        core::RelationGraph graph;
        const QString ids = QStringLiteral("abcdefghijkl");
        for (QChar ch : ids) {
            core::GraphNode n;
            n.id = QString(ch);
            n.title = QString(ch);
            graph.insertNode(std::move(n));
        }
        graph.edges = {
            {QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("sequel")},
            {QStringLiteral("a"), QStringLiteral("c"), QStringLiteral("sequel")},
            {QStringLiteral("b"), QStringLiteral("d"), QStringLiteral("sequel")},
            {QStringLiteral("c"), QStringLiteral("d"), QStringLiteral("sequel")},
            {QStringLiteral("b"), QStringLiteral("e"), QStringLiteral("extra")},
            {QStringLiteral("e"), QStringLiteral("f"), QStringLiteral("alt")},
            {QStringLiteral("g"), QStringLiteral("h"), QStringLiteral("sequel")},
            {QStringLiteral("h"), QStringLiteral("i"), QStringLiteral("sequel")},
            {QStringLiteral("i"), QStringLiteral("g"), QStringLiteral("sequel")},
            {QStringLiteral("j"), QStringLiteral("k"), QStringLiteral("related")},
            {QStringLiteral("k"), QStringLiteral("j"), QStringLiteral("related")},
        };
        (void)checkLayoutNoOverlap(graph);

        // Sequel stays left of alt in a fork even when alt's title sorts alphabetically earlier ("b" < "c")
        core::RelationGraph fork;
        for (QChar ch : QStringLiteral("abc")) {
            core::GraphNode n;
            n.id = QString(ch);
            n.title = QString(ch);
            fork.insertNode(std::move(n));
        }
        fork.edges = {
            {QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("alt")},
            {QStringLiteral("a"), QStringLiteral("c"), QStringLiteral("sequel")},
        };
        const QHash<QString, QPointF> forkPos = checkLayoutNoOverlap(fork);
        QVERIFY(forkPos.value(QStringLiteral("c")).x() < forkPos.value(QStringLiteral("b")).x());
    }

    void readable_scale_and_keyboard_navigation() {
        const core::RelationGraph graph = makeChain(QStringLiteral("sequel"), 90);
        ui::GraphView view;
        view.resize(1280, 720);
        view.setData({}, {}, toSavedEdges(graph.edges), toMissingNodes(graph));
        view.show();
        QApplication::processEvents();

        ui::GraphCanvas* canvas = view.canvas();
        canvas->setFocus();
        QApplication::processEvents();
        QVERIFY(canvas->transform().m11() >= 0.95);

        QScrollBar* scroll = canvas->verticalScrollBar();
        QVERIFY(scroll->maximum() > scroll->minimum());
        QCOMPARE(scroll->value(), scroll->minimum());

        QTest::keyClick(canvas, Qt::Key_End);
        QCOMPARE(scroll->value(), scroll->maximum());
        QTest::keyClick(canvas, Qt::Key_Home);
        QCOMPARE(scroll->value(), scroll->minimum());
        QTest::keyClick(canvas, Qt::Key_PageDown);
        const int afterDown = scroll->value();
        QVERIFY(afterDown > scroll->minimum());
        QVERIFY(afterDown < scroll->maximum());
        QTest::keyClick(canvas, Qt::Key_PageUp);
        QVERIFY(scroll->value() < afterDown);
        QTest::keyClick(canvas, Qt::Key_Down);
        QVERIFY(scroll->value() > scroll->minimum());
        QTest::keyClick(canvas, Qt::Key_Up);
        QCOMPARE(scroll->value(), scroll->minimum());

        canvas->scale(1.5, 1.5);
        QTest::keyClick(canvas, Qt::Key_0, Qt::ControlModifier);
        QVERIFY(std::abs(canvas->transform().m11() - 1.0) < 0.01);
        view.close();
    }

    void wide_branch_reflows_and_wheel_scrolls_without_zoom() {
        const core::RelationGraph base = makeChain(QStringLiteral("alt"), 90);
        std::vector<core::GraphEdge> starEdges;
        for (int i = 2; i <= 90; ++i) {
            starEdges.push_back(core::GraphEdge{QStringLiteral("1"), QString::number(i), QStringLiteral("alt")});
        }
        ui::GraphView view;
        view.resize(1220, 780);
        view.setData({}, {}, toSavedEdges(starEdges), toMissingNodes(base));
        view.show();
        QApplication::processEvents();

        ui::GraphCanvas* canvas = view.canvas();
        for (int width : {1220, 960, 1600}) {
            view.resize(width, 780);
            QApplication::processEvents();
            QTest::qWait(20);
            QApplication::processEvents();
            QCOMPARE(canvas->horizontalScrollBar()->maximum(), 0);
            QVERIFY(std::abs(canvas->transform().m11() - 1.0) < 0.01);
        }

        auto sendWheel = [&](Qt::KeyboardModifiers mods, int deltaY) {
            QWidget* vp = canvas->viewport();
            const QPointF pos = vp->rect().center();
            QWheelEvent ev(pos, vp->mapToGlobal(pos), QPoint(), QPoint(0, deltaY),
                           Qt::NoButton, mods, Qt::ScrollUpdate, false);
            QApplication::sendEvent(vp, &ev);
        };

        QScrollBar* scroll = canvas->verticalScrollBar();
        const int oldVal = scroll->value();
        sendWheel(Qt::NoModifier, -120);
        QVERIFY(scroll->value() > oldVal);
        QVERIFY(std::abs(canvas->transform().m11() - 1.0) < 0.01);

        sendWheel(Qt::ControlModifier, 120);
        QVERIFY(canvas->transform().m11() > 1.0);

        view.fitGraph();
        QVERIFY(canvas->transform().m11() < 1.0);

        view.zoomButton()->click();
        QVERIFY(std::abs(canvas->transform().m11() - 1.0) < 0.01);
        view.close();
    }

    void window_integration_from_all_three_tabs_edit_links_send_chain_and_visual_snapshot() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString outDir = core::winJoinPath(tmp.path(), QStringLiteral("catalog"));
        QDir().mkpath(outDir);

        ui::MainWindow w(core::winJoinPath(tmp.path(), QStringLiteral("profile")));
        w.resize(1280, 960);
        w.show();
        w.switchDemo();
        QVERIFY(w.startScan());
        QVERIFY(w.waitForTasks(15000));

        // Locate demo chapters of «После дождя» (RU) and bonus «Летние каникулы»
        std::vector<core::Item> rainRu;
        std::optional<core::Item> bonus;
        for (const core::Item& it : w.items()) {
            if (it.title == QStringLiteral("После дождя") && it.lang == QStringLiteral("RU")) {
                rainRu.push_back(it);
            } else if (it.title.contains(QStringLiteral("Летние каникулы"))) {
                bonus = it;
            }
        }
        std::sort(rainRu.begin(), rainRu.end(), [](const core::Item& a, const core::Item& b) {
            return a.number < b.number;
        });
        QCOMPARE(rainRu.size(), std::size_t{3});
        const core::Item rainCh2 = rainRu[1];
        const core::Item rainCh3 = rainRu[2];

        // Add missing chapter 4 + sequel edge + optional bonus edge (matches docs/graph-vertical.png!)
        w.store()->saveMissingNode(QStringLiteral("missing:ch4"),
                                   QStringLiteral("После дождя · Глава 4"),
                                   QStringLiteral("Аки Мори"), QStringLiteral("2027"),
                                   QStringLiteral("Ожидается"));
        w.store()->saveEdge(rainCh3.uid, QStringLiteral("missing:ch4"),
                            QStringLiteral("sequel"), QStringLiteral("Том 3 -> Том 4"));
        if (bonus.has_value()) {
            w.store()->saveEdge(rainCh2.uid, bonus->uid, QStringLiteral("extra"), QStringLiteral("Бонус"));
        }
        w.refreshFromStore();

        // 1) Open focused work from Library (Tab 0 -> Tab 1)
        w.switchTab(0);
        emit w.libraryView()->requestShowRelations(rainCh2);
        QApplication::processEvents();
        QCOMPARE(w.activeTab(), 1);
        QVERIFY(w.graphView()->focusBanner()->isVisible());
        QVERIFY(w.graphView()->isFocusOnlyBranch());
        QVERIFY(w.graphView()->graph().containsNode(rainCh2.uid));
        QVERIFY(w.graphView()->graph().containsNode(QStringLiteral("missing:ch4")));
        QVERIFY(w.graphView()->nodeGraphics().value(rainCh2.uid)->isSelected());
        QVERIFY(std::abs(w.graphView()->canvas()->transform().m11() - 1.0) < 0.01);

        // Unrelated series of the same author («Сад комет») is hidden in focused branch mode!
        bool hasComet = false;
        for (auto it = w.graphView()->graph().nodes.constBegin();
             it != w.graphView()->graph().nodes.constEnd(); ++it) {
            if (it->title.contains(QStringLiteral("Сад комет"))) hasComet = true;
        }
        QVERIFY(!hasComet);

        // Optional visual screenshot export for direct inspection against docs/graph-vertical.png
        const QString shotPath = qEnvironmentVariable("MMA_F02_SHOT");
        if (!shotPath.isEmpty()) {
            QApplication::processEvents();
            w.grab().save(shotPath);
        }

        // Toggle scope -> shows all works of «Аки Мори» including «Сад комет»
        w.graphView()->toggleFocusScope();
        QApplication::processEvents();
        QVERIFY(!w.graphView()->isFocusOnlyBranch());
        for (auto it = w.graphView()->graph().nodes.constBegin();
             it != w.graphView()->graph().nodes.constEnd(); ++it) {
            if (it->title.contains(QStringLiteral("Сад комет"))) hasComet = true;
        }
        QVERIFY(hasComet);
        w.graphView()->clearItemFocus();

        // 2) Show author from Library -> Graph selects that author
        w.switchTab(0);
        const QString akiKey = core::canonicalAuthorKey(QStringLiteral("Аки Мори"));
        emit w.libraryView()->requestShowAuthorInGraph(akiKey);
        QApplication::processEvents();
        QCOMPARE(w.activeTab(), 1);
        QCOMPARE(w.graphView()->currentAuthorKey(), akiKey);

        // 3) Edit links directly on GraphView: reject sequel cycle, add related edge, delete edge
        QString cycleErr;
        QVERIFY(!w.graphView()->addLinkDirect(rainCh3.uid, rainRu[0].uid,
                                              QStringLiteral("sequel"), {}, &cycleErr));
        QVERIFY(cycleErr.contains(QStringLiteral("цикл")));

        QVERIFY(w.graphView()->addLinkDirect(rainRu[0].uid, rainCh3.uid,
                                             QStringLiteral("related"), QStringLiteral("Отсылка")));
        QApplication::processEvents();
        const auto edgesAfterAdd = w.store()->listEdges();
        bool foundRelated = false;
        for (const auto& e : edgesAfterAdd) {
            if (e.src == rainRu[0].uid && e.dst == rainCh3.uid && e.kind == QLatin1String("related")) {
                foundRelated = true;
            }
        }
        QVERIFY(foundRelated);

        // Select the new user edge and delete via deleteButton()
        for (ui::EdgeGraphicsItem* ei : w.graphView()->edgeGraphics()) {
            if (ei->edge().src == rainRu[0].uid && ei->edge().dst == rainCh3.uid &&
                ei->edge().kind == QLatin1String("related")) {
                w.graphView()->scene()->clearSelection();
                ei->setSelected(true);
                break;
            }
        }
        QVERIFY(w.graphView()->deleteButton()->isEnabled());
        w.graphView()->deleteButton()->click();
        QApplication::processEvents();
        foundRelated = false;
        for (const auto& e : w.store()->listEdges()) {
            if (e.src == rainRu[0].uid && e.dst == rainCh3.uid && e.kind == QLatin1String("related")) {
                foundRelated = true;
            }
        }
        QVERIFY(!foundRelated);

        // 4) Send reading chain from Graph straight to Builder (Tab 1 -> Tab 2)
        w.graphView()->scene()->clearSelection();
        w.graphView()->nodeGraphics().value(rainRu[0].uid)->setSelected(true);
        w.graphView()->sendChain();
        QApplication::processEvents();
        QCOMPARE(w.activeTab(), 2);
        QVERIFY(w.builderView()->queuedItems().size() >= 3);

        // 5) Jump from Builder back to Graph (Tab 2 -> Tab 1)
        emit w.builderView()->showItemInGraphRequested(rainCh2);
        QApplication::processEvents();
        QCOMPARE(w.activeTab(), 1);
        QCOMPARE(w.graphView()->focusedUid(), rainCh2.uid);

        // 6) Publish a collection to Ready and jump from Ready to Graph (Tab 3 -> Tab 1)
        w.switchTab(2);
        ui::AppConfig cfg = w.config();
        cfg.target = outDir;
        w.applyConfig(cfg, false);
        w.setBuildConfirmHook([](const core::JsonObject&, const std::optional<core::JsonObject>&) {
            return true;
        });
        w.builderView()->buildButton()->click();
        QVERIFY(w.waitForTasks(15000));
        QCOMPARE(w.activeTab(), 3);
        QCOMPARE(w.readyView()->planCount(), 1);

        const core::JsonObject readyPlan = w.store()->active().first();
        emit w.readyView()->openRelationsRequested(readyPlan);
        QApplication::processEvents();
        QCOMPARE(w.activeTab(), 1);
        QVERIFY(!w.graphView()->focusedUid().isEmpty());

        w.close();
    }
};

QTEST_MAIN(TestGraphViewF02)
#include "test_graph_view_f02.moc"
