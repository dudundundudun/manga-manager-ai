#include "core/json_codec.hpp"
#include "core/mcp_server.hpp"
#include "core/relations.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "ui/ai_dialog.hpp"
#include "ui/builder_view.hpp"
#include "ui/external_ai_dialog.hpp"
#include "ui/graph_view.hpp"
#include "ui/main_window.hpp"

#include <QDir>
#include <QFile>
#include <QImage>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

#ifndef MMA_MCP_EXE
#error "MMA_MCP_EXE must be defined by CMake"
#endif

namespace {

using namespace mma::core;
using namespace mma::ui;

void makePng(const QString& path, int w = 16, int h = 24) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QImage img(w, h, QImage::Format_RGB32);
    img.fill(Qt::white);
    QVERIFY(img.save(path, "PNG"));
}

void makeMangaFolder(const QString& root, const QString& folderName, int pageCount) {
    const QString dir = QDir(root).filePath(folderName);
    QDir().mkpath(dir);
    for (int i = 1; i <= pageCount; ++i) {
        makePng(QDir(dir).filePath(QStringLiteral("%1.png").arg(i, 3, 10, QLatin1Char('0'))));
    }
}

JsonObject callToolViaLiveMcpProcess(const QString& dbPath,
                                     const QString& toolName,
                                     const JsonObject& args,
                                     bool* outIsError = nullptr) {
    QProcess proc;
    proc.setProcessChannelMode(QProcess::SeparateChannels);
    proc.start(QString::fromUtf8(MMA_MCP_EXE), {QStringLiteral("--db"), dbPath});
    if (!proc.waitForStarted(5000)) {
        return {};
    }

    JsonObject initReq;
    initReq.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
    initReq.insert(QStringLiteral("id"), 1);
    initReq.insert(QStringLiteral("method"), QStringLiteral("initialize"));
    initReq.insert(QStringLiteral("params"), JsonObject{});

    JsonObject callParams;
    callParams.insert(QStringLiteral("name"), toolName);
    callParams.insert(QStringLiteral("arguments"), args);

    JsonObject callReq;
    callReq.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
    callReq.insert(QStringLiteral("id"), 2);
    callReq.insert(QStringLiteral("method"), QStringLiteral("tools/call"));
    callReq.insert(QStringLiteral("params"), std::move(callParams));

    QByteArray payload;
    payload.append(dumpJsonUtf8(JsonValue(initReq)));
    payload.append('\n');
    payload.append(dumpJsonUtf8(JsonValue(callReq)));
    payload.append('\n');

    proc.write(payload);
    proc.closeWriteChannel();
    if (!proc.waitForFinished(10000)) {
        proc.kill();
        return {};
    }

    const QList<QByteArray> lines = proc.readAllStandardOutput().split('\n');
    for (const QByteArray& rawLine : lines) {
        const QByteArray trimmed = rawLine.trimmed();
        if (trimmed.isEmpty()) continue;
        const auto parsed = parseJson(trimmed);
        if (!parsed.has_value() || !parsed->isObject()) continue;
        const JsonObject& obj = parsed->asObject();
        if (obj.value(QStringLiteral("id")).toInt64(0) != 2) continue;
        const JsonObject result = obj.value(QStringLiteral("result")).asObject();
        if (outIsError) {
            *outIsError = result.value(QStringLiteral("isError")).toBool(false);
        }
        const JsonArray content = result.value(QStringLiteral("content")).asArray();
        if (!content.empty() && content.front().isObject()) {
            const QString text = content.front().asObject().value(QStringLiteral("text")).toString();
            const auto inner = parseJson(text);
            if (inner.has_value() && inner->isObject()) {
                return inner->asObject();
            }
            JsonObject fallback;
            fallback.insert(QStringLiteral("raw_text"), text);
            return fallback;
        }
    }
    return {};
}

}  // namespace

class TestMcpToolsG10 : public QObject {
    Q_OBJECT

private slots:
    void list_authors_list_works_filters_get_and_propose_relations_roundtrip() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString libDir = tmp.filePath(QStringLiteral("lib"));
        const QString dbPath = tmp.filePath(QStringLiteral("index.db"));

        makeMangaFolder(libDir, QStringLiteral("[Alpha] Moon Saga 1 [RUS]"), 2);
        makeMangaFolder(libDir, QStringLiteral("[Alpha] Moon Saga 2 [ENG]"), 5);
        makeMangaFolder(libDir, QStringLiteral("Mystery Story [Full Color]"), 4);

        const ScanReport report = scanLibrary({libDir});
        QCOMPARE(report.items.size(), static_cast<std::size_t>(3));

        QString uidA1;
        QString uidA2;
        QString uidAnon;
        {
            Store store(dbPath);
            store.saveScan(report);
            for (const Item& it : store.items()) {
                if (it.path.contains(QStringLiteral("Moon Saga 1"))) uidA1 = it.uid;
                else if (it.path.contains(QStringLiteral("Moon Saga 2"))) uidA2 = it.uid;
                else uidAnon = it.uid;
            }
            QVERIFY(!uidA1.isEmpty() && !uidA2.isEmpty() && !uidAnon.isEmpty());

            WorkMetaPatch patch;
            patch.titleJp = QStringLiteral("月の物語");
            patch.series = QStringLiteral("Moon Saga");
            patch.releaseDate = QStringLiteral("2024-08-12");
            patch.rjCode = QStringLiteral("RJ01234567");
            patch.tags = QStringLiteral("school, romance");
            store.saveWorkMeta(uidA1, patch);
            store.saveEdge(uidA1, uidA2, QStringLiteral("sequel"), QStringLiteral("existing"), QStringLiteral("user"));
        }

        // 1. list_authors via live manga-manager-mcp.exe
        bool isErr = true;
        const JsonObject authorsRes = callToolViaLiveMcpProcess(dbPath, QStringLiteral("list_authors"), {}, &isErr);
        QVERIFY(!isErr);
        QCOMPARE(authorsRes.value(QStringLiteral("total_works")).toInt64(0), 3);
        const JsonArray authorsArr = authorsRes.value(QStringLiteral("authors")).asArray();
        QCOMPARE(authorsArr.size(), static_cast<std::size_t>(2));
        QCOMPARE(authorsArr[0].asObject().value(QStringLiteral("author")).toString(), QStringLiteral("__none__"));
        QCOMPARE(authorsArr[0].asObject().value(QStringLiteral("count")).toInt64(0), 1);
        QCOMPARE(authorsArr[1].asObject().value(QStringLiteral("author")).toString(), QStringLiteral("Alpha"));
        QCOMPARE(authorsArr[1].asObject().value(QStringLiteral("count")).toInt64(0), 2);

        // 2. list_works with tag, min_pages, max_pages, query, author, only_unassigned, limit
        {
            JsonObject args;
            args.insert(QStringLiteral("tag"), QStringLiteral("romance"));
            const JsonObject tagged = callToolViaLiveMcpProcess(dbPath, QStringLiteral("list_works"), args, &isErr);
            QVERIFY(!isErr);
            QCOMPARE(tagged.value(QStringLiteral("count")).toInt64(0), 1);
            const JsonObject w = tagged.value(QStringLiteral("works")).asArray().front().asObject();
            QCOMPARE(w.value(QStringLiteral("uid")).toString(), uidA1);
            QCOMPARE(w.value(QStringLiteral("rj_code")).toString(), QStringLiteral("RJ01234567"));
            QCOMPARE(w.value(QStringLiteral("title_jp")).toString(), QStringLiteral("月の物語"));
            QVERIFY(toStringList(w.value(QStringLiteral("tags"))).contains(QStringLiteral("romance")));
        }
        {
            JsonObject args;
            args.insert(QStringLiteral("only_unassigned"), true);
            const JsonObject anon = callToolViaLiveMcpProcess(dbPath, QStringLiteral("list_works"), args, &isErr);
            QVERIFY(!isErr);
            QCOMPARE(anon.value(QStringLiteral("count")).toInt64(0), 1);
            QCOMPARE(anon.value(QStringLiteral("works")).asArray().front().asObject().value(QStringLiteral("uid")).toString(),
                     uidAnon);
        }
        {
            JsonObject args;
            args.insert(QStringLiteral("min_pages"), 4);
            args.insert(QStringLiteral("max_pages"), 5);
            const JsonObject ranged = callToolViaLiveMcpProcess(dbPath, QStringLiteral("list_works"), args, &isErr);
            QVERIFY(!isErr);
            QCOMPARE(ranged.value(QStringLiteral("count")).toInt64(0), 2);
        }
        {
            JsonObject args;
            args.insert(QStringLiteral("author"), QStringLiteral("Alpha"));
            args.insert(QStringLiteral("limit"), 1);
            const JsonObject lim = callToolViaLiveMcpProcess(dbPath, QStringLiteral("list_works"), args, &isErr);
            QVERIFY(!isErr);
            QCOMPARE(lim.value(QStringLiteral("count")).toInt64(0), 1);
        }

        // 3. get_relations with author filter
        {
            JsonObject args;
            args.insert(QStringLiteral("author"), QStringLiteral("Alpha"));
            const JsonObject rels = callToolViaLiveMcpProcess(dbPath, QStringLiteral("get_relations"), args, &isErr);
            QVERIFY(!isErr);
            QCOMPARE(rels.value(QStringLiteral("edges")).asArray().size(), static_cast<std::size_t>(1));
        }

        // 4. propose_relations: valid edges + missing node + cycle/self-loop/unknown rejection
        {
            JsonObject args;
            args.insert(QStringLiteral("source"), QStringLiteral("Antigravity"));
            args.insert(QStringLiteral("series_title"), QStringLiteral("Moon Saga"));
            args.insert(QStringLiteral("summary"), QStringLiteral("Verified reading order"));

            JsonArray missing;
            JsonObject m1;
            m1.insert(QStringLiteral("id"), QStringLiteral("M1"));
            m1.insert(QStringLiteral("title"), QStringLiteral("Moon Saga 1.5"));
            m1.insert(QStringLiteral("author"), QStringLiteral("Alpha"));
            missing.push_back(JsonValue(m1));
            args.insert(QStringLiteral("missing"), std::move(missing));

            JsonArray edges;
            auto makeEdge = [](const QString& from, const QString& to, const QString& kind) {
                JsonObject e;
                e.insert(QStringLiteral("from"), from);
                e.insert(QStringLiteral("to"), to);
                e.insert(QStringLiteral("kind"), kind);
                return JsonValue(std::move(e));
            };
            edges.push_back(makeEdge(uidA1, QStringLiteral("M1"), QStringLiteral("sequel")));
            edges.push_back(makeEdge(QStringLiteral("M1"), uidA2, QStringLiteral("sequel")));
            edges.push_back(makeEdge(uidA2, uidA1, QStringLiteral("sequel")));      // cycle -> rejected
            edges.push_back(makeEdge(uidA1, uidA1, QStringLiteral("sequel")));      // self-loop -> rejected
            edges.push_back(makeEdge(uidA1, QStringLiteral("unknown"), QStringLiteral("extra")));  // unknown -> rejected
            edges.push_back(makeEdge(uidA2, uidAnon, QStringLiteral("extra")));
            args.insert(QStringLiteral("edges"), std::move(edges));

            JsonObject authUpd;
            authUpd.insert(uidAnon, QStringLiteral("Alpha"));
            authUpd.insert(QStringLiteral("nonexistent"), QStringLiteral("Ghost"));
            args.insert(QStringLiteral("author_updates"), std::move(authUpd));

            const JsonObject propRes = callToolViaLiveMcpProcess(dbPath, QStringLiteral("propose_relations"), args, &isErr);
            QVERIFY(!isErr);
            QVERIFY(propRes.value(QStringLiteral("saved")).toBool(false));
            QCOMPARE(propRes.value(QStringLiteral("edges_count")).toInt64(0), 3);
            QCOMPARE(propRes.value(QStringLiteral("missing_count")).toInt64(0), 1);
            QCOMPARE(propRes.value(QStringLiteral("author_updates_count")).toInt64(0), 1);
        }

        // Verify saved proposal & consistent SQLite backup export
        const QString backupDb = tmp.filePath(QStringLiteral("backup.db"));
        {
            Store store(dbPath);
            const auto props = store.listProposals();
            QCOMPARE(props.size(), static_cast<std::size_t>(1));
            QCOMPARE(props.front().source, QStringLiteral("Antigravity"));
            store.exportBackup(backupDb);
        }
        QVERIFY(QFileInfo::exists(backupDb));
        {
            Store restored(backupDb);
            QCOMPARE(restored.items().size(), static_cast<std::size_t>(3));
            QCOMPARE(restored.listProposals().size(), static_cast<std::size_t>(1));
        }
    }

    void concurrent_gui_and_mcp_builder_queue_and_relations_preview_accept_reject_no_autobuild() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString libDir = tmp.filePath(QStringLiteral("library"));
        const QString targetDir = tmp.filePath(QStringLiteral("ready_target"));
        const QString profileDir = tmp.filePath(QStringLiteral("profile"));
        QDir().mkpath(targetDir);
        QDir().mkpath(profileDir);

        makeMangaFolder(libDir, QStringLiteral("[Kuro] Story B"), 2);
        makeMangaFolder(libDir, QStringLiteral("[Kuro] Story A"), 3);
        makeMangaFolder(libDir, QStringLiteral("Bonus Epilogue"), 2);

        const ScanReport report = scanLibrary({libDir});

        // Open live MainWindow on the isolated profile directory (SQLite WAL)!
        MainWindow win(profileDir);
        const QString dbPath = win.activeDbPath();
        QVERIFY(win.store() != nullptr);

        QString uidA;
        QString uidB;
        QString uidBonus;
        win.store()->set(QStringLiteral("sources"), toJsonArray({libDir}));
        win.store()->set(QStringLiteral("target"), targetDir);
        win.store()->saveScan(report);
        for (const Item& it : win.store()->items()) {
            if (it.path.contains(QStringLiteral("Story A"))) uidA = it.uid;
            else if (it.path.contains(QStringLiteral("Story B"))) uidB = it.uid;
            else uidBonus = it.uid;
        }
        // Seed a site audit entry so get_builder_queue exposes it cleanly
        JsonObject audit;
        audit.insert(QStringLiteral("has_conflict"), true);
        audit.insert(QStringLiteral("note"), QStringLiteral("Site A vs Site B mismatch"));
        win.store()->set(QStringLiteral("builder_order_audit"), JsonValue(std::move(audit)));
        win.refreshFromStore();
        QVERIFY(!uidA.isEmpty() && !uidB.isEmpty() && !uidBonus.isEmpty());

        win.show();
        QTest::qWait(30);

        // Queue B then A in GUI Builder (intentionally inverted order)
        const std::vector<Item> allItems = win.store()->items();
        std::vector<Item> initialQueue;
        for (const QString& want : {uidB, uidA}) {
            for (const Item& it : allItems) {
                if (it.uid == want) initialQueue.push_back(it);
            }
        }
        win.sendToBuilder(initialQueue, QStringLiteral("Story Saga"), QStringLiteral("Kuro"), /*replaceQueue=*/true);
        QTest::qWait(20);

        // While GUI stays open on SQLite WAL, external live MCP process reads get_builder_queue
        bool isErr = true;
        const JsonObject queueRes = callToolViaLiveMcpProcess(dbPath, QStringLiteral("get_builder_queue"), {}, &isErr);
        QVERIFY(!isErr);
        QCOMPARE(queueRes.value(QStringLiteral("title")).toString(), QStringLiteral("Story Saga"));
        QCOMPARE(queueRes.value(QStringLiteral("author")).toString(), QStringLiteral("Kuro"));
        QCOMPARE(queueRes.value(QStringLiteral("count")).toInt64(0), 2);
        const JsonArray chs = queueRes.value(QStringLiteral("chapters")).asArray();
        QCOMPARE(chs[0].asObject().value(QStringLiteral("uid")).toString(), uidB);
        QCOMPARE(chs[1].asObject().value(QStringLiteral("uid")).toString(), uidA);
        QVERIFY(queueRes.value(QStringLiteral("latest_site_audit")).asObject().value(QStringLiteral("has_conflict")).toBool(false));

        // Invalid propose_builder_order with unknown UIDs returns isError=true cleanly
        {
            JsonObject badArgs;
            JsonArray groups;
            JsonObject g;
            g.insert(QStringLiteral("title"), QStringLiteral("Ghost"));
            g.insert(QStringLiteral("uids"), toJsonArray({QStringLiteral("bad_uid")}));
            groups.push_back(JsonValue(std::move(g)));
            badArgs.insert(QStringLiteral("groups"), std::move(groups));
            bool badErr = false;
            (void)callToolViaLiveMcpProcess(dbPath, QStringLiteral("propose_builder_order"), badArgs, &badErr);
            QVERIFY(badErr);
        }

        // Valid propose_builder_order from external MCP process while GUI is open
        {
            JsonObject args;
            args.insert(QStringLiteral("source"), QStringLiteral("Codex"));
            args.insert(QStringLiteral("summary"), QStringLiteral("Story A comes before Story B"));
            args.insert(QStringLiteral("warnings"), toJsonArray({QStringLiteral("Checked against DLsite")}));

            JsonArray groups;
            JsonObject g;
            g.insert(QStringLiteral("title"), QStringLiteral("Story Saga Verified"));
            g.insert(QStringLiteral("author"), QStringLiteral("Kuro"));
            g.insert(QStringLiteral("uids"), toJsonArray({uidA, uidB, uidA, QStringLiteral("ignored_uid")}));
            g.insert(QStringLiteral("note"), QStringLiteral("A -> B"));
            groups.push_back(JsonValue(std::move(g)));
            args.insert(QStringLiteral("groups"), std::move(groups));

            const JsonObject propRes = callToolViaLiveMcpProcess(dbPath, QStringLiteral("propose_builder_order"), args, &isErr);
            QVERIFY(!isErr);
            QVERIFY(propRes.value(QStringLiteral("saved")).toBool(false));
            QCOMPARE(propRes.value(QStringLiteral("groups_count")).toInt64(0), 1);
            QCOMPARE(propRes.value(QStringLiteral("chapters_count")).toInt64(0), 2);
        }

        // Target directory must still be completely empty (zero automatic builds!)
        QVERIFY(QDir(targetDir).entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty());

        // Step A: User opens AIDialog, loads MCP proposal, and REJECTS -> queue stays [uidB, uidA]
        {
            auto dlg = win.createAiDialog();
            QVERIFY(dlg->loadMcpBuilderProposals(/*silent=*/false));
            QCOMPARE(dlg->proposals().size(), static_cast<std::size_t>(1));
            QCOMPARE(dlg->proposals().front().items.size(), static_cast<std::size_t>(2));
            QCOMPARE(dlg->proposals().front().items[0].uid, uidA);
            QCOMPARE(dlg->proposals().front().items[1].uid, uidB);
            dlg->reject();
            win.applyAiDialogOutcome(dlg->outcome());
        }
        QCOMPARE(win.builderView()->queuedItems().size(), static_cast<std::size_t>(2));
        QCOMPARE(win.builderView()->queuedItems()[0].uid, uidB);
        QCOMPARE(win.builderView()->queuedItems()[1].uid, uidA);
        QVERIFY(QDir(targetDir).entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty());

        // Step B: User opens AIDialog, loads MCP proposal, and ACCEPTS -> queue reordered to [uidA, uidB], still zero auto-build!
        {
            auto dlg = win.createAiDialog();
            QVERIFY(dlg->loadMcpBuilderProposals(/*silent=*/false));
            QVERIFY(dlg->applySelectedGroup());
            win.applyAiDialogOutcome(dlg->outcome());
        }
        QCOMPARE(win.builderView()->queuedItems().size(), static_cast<std::size_t>(2));
        QCOMPARE(win.builderView()->queuedItems()[0].uid, uidA);
        QCOMPARE(win.builderView()->queuedItems()[1].uid, uidB);
        QVERIFY(QDir(targetDir).entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty());

        // Step C: External MCP process sends propose_relations while GUI is open;
        // GUI previews on GraphView -> reject leaves store unchanged -> accept applies once!
        {
            JsonObject args;
            args.insert(QStringLiteral("source"), QStringLiteral("Codex"));
            args.insert(QStringLiteral("summary"), QStringLiteral("Link A -> B and assign Bonus author"));
            JsonArray edges;
            JsonObject e;
            e.insert(QStringLiteral("from"), uidA);
            e.insert(QStringLiteral("to"), uidB);
            e.insert(QStringLiteral("kind"), QStringLiteral("sequel"));
            edges.push_back(JsonValue(std::move(e)));
            args.insert(QStringLiteral("edges"), std::move(edges));
            JsonObject authUpd;
            authUpd.insert(uidBonus, QStringLiteral("Kuro"));
            args.insert(QStringLiteral("author_updates"), std::move(authUpd));

            const JsonObject propRes = callToolViaLiveMcpProcess(dbPath, QStringLiteral("propose_relations"), args, &isErr);
            QVERIFY(!isErr);
            QVERIFY(propRes.value(QStringLiteral("saved")).toBool(false));
        }

        // Load preview via ExternalAIDialog and reject on GraphView
        {
            ExternalAIDialog extDlg(win.store(), allItems, allItems, {}, QStringLiteral("Kuro"), &win);
            QCOMPARE(extDlg.proposalsList()->count(), 1);
            extDlg.proposalsList()->setCurrentRow(0);
            QVERIFY(extDlg.previewSelectedProposal());
            win.previewExternalProposal(extDlg.outcome().proposal, extDlg.outcome().proposalId);
            QVERIFY(win.graphView()->hasProposalPreview());
            win.graphView()->rejectProposal();
            QCOMPARE(win.store()->listEdges().size(), static_cast<std::size_t>(0));
            QCOMPARE(win.store()->listProposals().size(), static_cast<std::size_t>(1));

            // Now accept proposal -> edge applied & MCP proposal consumed
            win.previewExternalProposal(extDlg.outcome().proposal, extDlg.outcome().proposalId);
            win.graphView()->acceptProposal();
            QCOMPARE(win.store()->listEdges().size(), static_cast<std::size_t>(1));
            QCOMPARE(win.store()->listProposals().size(), static_cast<std::size_t>(0));
        }

        QVERIFY(QDir(targetDir).entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty());
        win.close();
    }
};

QTEST_MAIN(TestMcpToolsG10)
#include "test_mcp_tools_g10.moc"
