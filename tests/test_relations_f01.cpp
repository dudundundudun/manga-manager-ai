#include "core/planner.hpp"
#include "core/relations.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"

#include <QColor>
#include <QDir>
#include <QImage>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma::core;

namespace {

void addWorkFolder(const QString& libRoot, const QString& folderName, const QColor& color, int pages = 2) {
    const QString dir = winJoinPath(libRoot, folderName);
    QDir().mkpath(dir);
    for (int i = 1; i <= pages; ++i) {
        QImage img(32, 48, QImage::Format_RGB32);
        img.fill(color);
        QVERIFY(img.save(winJoinPath(dir, QStringLiteral("%1.png").arg(i)), "PNG"));
    }
}

}  // namespace

class TestRelationsF01 final : public QObject {
    Q_OBJECT

private slots:
    void graph_edges_cycles_connected_component_and_chain_extraction() {
        // Direct port of test_relations_mcp.RelationsAndMCPTest.test_graph_edges_cycles_and_chain_extraction
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = winJoinPath(tmp.path(), QStringLiteral("library"));
        const QString dbPath = winJoinPath(tmp.path(), QStringLiteral("profile\\manager.db"));
        QDir().mkpath(lib);
        QDir().mkpath(winParentPath(dbPath));

        addWorkFolder(lib, QStringLiteral("[Mika] Part One"), Qt::red);
        addWorkFolder(lib, QStringLiteral("[Mika] Part Three"), Qt::blue);
        addWorkFolder(lib, QStringLiteral("[Mika] Bonus Omake"), Qt::green);
        addWorkFolder(lib, QStringLiteral("[Mika] Standalone Work"), Qt::yellow);
        addWorkFolder(lib, QStringLiteral("[Other] Unrelated Series"), Qt::cyan);

        const ScanReport scan = scanLibrary({lib});
        Store store(dbPath);
        store.saveScan(scan);
        const std::vector<Item> items = store.items();

        QHash<QString, Item> byTitle;
        for (const Item& it : items) {
            byTitle.insert(it.title, it);
        }
        QVERIFY(byTitle.contains(QStringLiteral("Part One")));
        QVERIFY(byTitle.contains(QStringLiteral("Part Three")));
        QVERIFY(byTitle.contains(QStringLiteral("Bonus")));
        QVERIFY(byTitle.contains(QStringLiteral("Standalone Work")));
        QVERIFY(byTitle.contains(QStringLiteral("Unrelated Series")));

        const Item p1 = byTitle.value(QStringLiteral("Part One"));
        const Item p3 = byTitle.value(QStringLiteral("Part Three"));
        const Item bonus = byTitle.value(QStringLiteral("Bonus"));
        const Item standalone = byTitle.value(QStringLiteral("Standalone Work"));
        const Item unrelated = byTitle.value(QStringLiteral("Unrelated Series"));

        // Verify all 4 edge kinds & localized labels match Python EDGE_KINDS
        QCOMPARE(allEdgeKinds(), QStringList({QStringLiteral("sequel"), QStringLiteral("extra"),
                                              QStringLiteral("alt"), QStringLiteral("related")}));
        QCOMPARE(edgeKindLabel(QStringLiteral("sequel")), QStringLiteral("продолжение"));
        QCOMPARE(edgeKindLabel(QStringLiteral("extra")), QStringLiteral("бонус / экстра"));
        QCOMPARE(edgeKindLabel(QStringLiteral("alt")), QStringLiteral("другая версия"));
        QCOMPARE(edgeKindLabel(QStringLiteral("related")), QStringLiteral("связано"));

        // Persist missing chapter & edges in SQLite
        store.saveMissingNode(QStringLiteral("missing:ch2"),
                              QStringLiteral("Part Two (нет на диске)"),
                              QStringLiteral("Mika"), QStringLiteral("2025-05"),
                              QStringLiteral("Ожидается"));
        store.saveEdge(p1.uid, QStringLiteral("missing:ch2"), QStringLiteral("sequel"),
                       QStringLiteral("Том 1 -> Том 2"));
        store.saveEdge(QStringLiteral("missing:ch2"), p3.uid, QStringLiteral("sequel"),
                       QStringLiteral("Том 2 -> Том 3"));
        store.saveEdge(p3.uid, bonus.uid, QStringLiteral("extra"), QStringLiteral("Бонус"));

        // Build full graph and verify missing node + edges + cycle detection
        const auto series = groupSeries(items, {});
        const RelationGraph graph = buildGraph(items, series, store.listEdges(), store.listMissingNodes());
        QVERIFY(graph.containsNode(QStringLiteral("missing:ch2")));
        QVERIFY(graph.nodes.value(QStringLiteral("missing:ch2")).missing);
        QCOMPARE(graph.nodes.value(QStringLiteral("missing:ch2")).badge, QStringLiteral("Нет на диске"));
        QCOMPARE(graph.nodes.value(QStringLiteral("missing:ch2")).date, QStringLiteral("2025-05"));

        // Self-loop and back-edge create sequel cycles; extra -> p1 does not
        QVERIFY(hasSequelCycle(graph.edges, p1.uid, p1.uid));
        QVERIFY(hasSequelCycle(graph.edges, p3.uid, p1.uid));
        QVERIFY(!hasSequelCycle(graph.edges, bonus.uid, p1.uid));

        // Connected component around p1 contains p1, missing:ch2, p3, bonus — excludes standalone & unrelated
        const RelationGraph comp = filterConnectedComponent(graph, p1.uid);
        QCOMPARE(comp.nodes.size(), 4);
        QVERIFY(comp.containsNode(p1.uid));
        QVERIFY(comp.containsNode(QStringLiteral("missing:ch2")));
        QVERIFY(comp.containsNode(p3.uid));
        QVERIFY(comp.containsNode(bonus.uid));
        QVERIFY(!comp.containsNode(standalone.uid));
        QVERIFY(!comp.containsNode(unrelated.uid));

        // Reading chain follows sequel across missing chapter (omitting missing placeholder) + trailing extra
        const std::vector<Item> chainWithExtra = extractReadingChain(graph, p1.uid, /*includeExtras=*/true);
        QCOMPARE(chainWithExtra.size(), std::size_t{3});
        QCOMPARE(chainWithExtra[0].uid, p1.uid);
        QCOMPARE(chainWithExtra[1].uid, p3.uid);
        QCOMPARE(chainWithExtra[2].uid, bonus.uid);

        const std::vector<Item> chainNoExtra = extractReadingChain(graph, p1.uid, /*includeExtras=*/false);
        QCOMPARE(chainNoExtra.size(), std::size_t{2});
        QCOMPARE(chainNoExtra[0].uid, p1.uid);
        QCOMPARE(chainNoExtra[1].uid, p3.uid);

        // Author filter isolates Mika + connected/matching missing node, hides Other
        const RelationGraph mikaGraph = buildGraph(
            items, series, store.listEdges(), store.listMissingNodes(), canonicalAuthorKey(QStringLiteral("Mika")));
        QVERIFY(mikaGraph.containsNode(p1.uid));
        QVERIFY(mikaGraph.containsNode(QStringLiteral("missing:ch2")));
        QVERIFY(mikaGraph.containsNode(standalone.uid));
        QVERIFY(!mikaGraph.containsNode(unrelated.uid));

        // Persistence across Store reopen + edit/delete edge & missing node
        store.saveEdge(p1.uid, standalone.uid, QStringLiteral("related"), QStringLiteral("Общий мир"));
        store.close();

        Store reopened(dbPath);
        QCOMPARE(reopened.listEdges().size(), std::size_t{4});
        QCOMPARE(reopened.listMissingNodes().size(), std::size_t{1});

        reopened.deleteEdge(p1.uid, standalone.uid, QStringLiteral("related"));
        QCOMPARE(reopened.listEdges().size(), std::size_t{3});
        reopened.deleteMissingNode(QStringLiteral("missing:ch2"));
        QCOMPARE(reopened.listMissingNodes().size(), std::size_t{0});
        // Deleting missing node cascades its incident edges (only p3 -> bonus remains)
        QCOMPARE(reopened.listEdges().size(), std::size_t{1});
        QCOMPARE(reopened.listEdges()[0].kind, QStringLiteral("extra"));
    }

    void auto_series_sequel_and_alt_edges_plus_saved_override_and_proposal_roundtrip() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = winJoinPath(tmp.path(), QStringLiteral("library"));
        const QString dbPath = winJoinPath(tmp.path(), QStringLiteral("profile\\manager.db"));
        QDir().mkpath(lib);
        QDir().mkpath(winParentPath(dbPath));

        addWorkFolder(lib, QStringLiteral("[Aki Mori] Rain Ch. 1 [RU]"), Qt::red, 3);
        addWorkFolder(lib, QStringLiteral("[Aki Mori] Rain Ch. 2 [RU]"), Qt::green, 3);
        addWorkFolder(lib, QStringLiteral("[Aki Mori] Rain Ch. 2 [EN]"), Qt::blue, 3);
        addWorkFolder(lib, QStringLiteral("No Author Bonus"), Qt::gray, 2);

        const ScanReport scan = scanLibrary({lib});
        Store store(dbPath);
        store.saveScan(scan);
        const std::vector<Item> items = store.items();
        const auto series = groupSeries(items, {});

        // Auto edges: Ch 1 -> Ch 2 (sequel, origin=auto) AND Ch 2 main -> Ch 2 alt (alt, origin=auto)
        const RelationGraph autoGraph = buildGraph(items, series, {}, {});
        bool sawAutoSequel = false;
        bool sawAutoAlt = false;
        for (const GraphEdge& e : autoGraph.edges) {
            if (e.kind == QLatin1String("sequel") && e.origin == QLatin1String("auto")) sawAutoSequel = true;
            if (e.kind == QLatin1String("alt") && e.origin == QLatin1String("auto")) sawAutoAlt = true;
        }
        QVERIFY(sawAutoSequel);
        QVERIFY(sawAutoAlt);

        // __none__ author filter returns only the authorless work
        const RelationGraph noAuthGraph = buildGraph(items, series, {}, {}, QStringLiteral("__none__"));
        QCOMPARE(noAuthGraph.nodes.size(), 1);
        QCOMPARE(noAuthGraph.nodes.first().author, QString());

        // Proposal preview + payload round-trip + applyProposal persistence
        const auto promptRes = buildExternalAiPrompt(items, autoGraph.edges, QStringLiteral("Aki Mori"));
        QVERIFY(promptRes.prompt.contains(QStringLiteral("W1")));
        QVERIFY(promptRes.prompt.contains(QStringLiteral("No Author Bonus")));

        QString ch1Code, bonusCode;
        for (auto it = promptRes.shortMap.constBegin(); it != promptRes.shortMap.constEnd(); ++it) {
            for (const Item& item : items) {
                if (item.uid == it.value()) {
                    if (item.number == QLatin1String("1")) ch1Code = it.key();
                    if (item.author.isEmpty()) bonusCode = it.key();
                }
            }
        }
        QVERIFY(!ch1Code.isEmpty());
        QVERIFY(!bonusCode.isEmpty());

        const QString fakeReply = QStringLiteral(R"(Ответ ИИ:
```json
{
  "series_title": "Rain Full",
  "summary": "Сверено по каталогу",
  "author_updates": {"%1": "Aki Mori"},
  "missing": [{"id": "M1", "title": "Пролог", "date": "2024-01"}],
  "edges": [
    {"from": "M1", "to": "%2", "kind": "sequel"},
    {"from": "%2", "to": "%1", "kind": "extra", "note": "Бонус"},
    {"from": "%2", "to": "M1", "kind": "sequel", "note": "Цикл должен быть отброшен"}
  ]
}
```)").arg(bonusCode, ch1Code);

        const ExternalProposal prop = parseExternalAiReply(fakeReply, items, promptRes.shortMap, QStringLiteral("TestAI"));
        QCOMPARE(prop.seriesTitle, QStringLiteral("Rain Full"));
        QCOMPARE(prop.missing.size(), std::size_t{1});
        // Cycle edge M1 <- ch1 MUST be rejected by parseExternalAiReply!
        QCOMPARE(prop.edges.size(), std::size_t{2});
        QCOMPARE(prop.authorUpdates.size(), 1);

        // Round-trip through JSON payload
        const ExternalProposal rt = ExternalProposal::fromPayload(prop.source, prop.toPayload());
        QCOMPARE(rt.seriesTitle, prop.seriesTitle);
        QCOMPARE(rt.edges.size(), prop.edges.size());
        QCOMPARE(rt.missing.size(), prop.missing.size());

        // Preview graph shows proposal edges with origin="proposal" before saving
        const RelationGraph preview = buildGraph(items, series, store.listEdges(), store.listMissingNodes(), {}, &prop);
        bool sawProposalEdge = false;
        for (const GraphEdge& e : preview.edges) {
            if (e.origin == QLatin1String("proposal")) sawProposalEdge = true;
        }
        QVERIFY(sawProposalEdge);
        QCOMPARE(store.listEdges().size(), std::size_t{0});

        // Apply persists edges, missing node, and edit decision
        applyProposal(store, items, prop);
        QCOMPARE(store.listEdges().size(), std::size_t{2});
        QCOMPARE(store.listMissingNodes().size(), std::size_t{1});
        const auto decs = store.decisions();
        bool hasEdit = false;
        for (auto it = decs.constBegin(); it != decs.constEnd(); ++it) {
            if (it.key().first == QLatin1String("edit")) hasEdit = true;
        }
        QVERIFY(hasEdit);
    }
};

QTEST_MAIN(TestRelationsF01)
#include "test_relations_f01.moc"
