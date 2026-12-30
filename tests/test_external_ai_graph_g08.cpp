#include "core/ai_cluster.hpp"
#include "core/relations.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"
#include "ui/external_ai_dialog.hpp"
#include "ui/main_window.hpp"

#include <QApplication>
#include <QDir>
#include <QImage>
#include <QTemporaryDir>
#include <QtTest>

#include <vector>

using namespace mma::core;
using namespace mma::ui;

namespace {

void addManga(const QString& root, const QString& folder, const QColor& color) {
    const QString dir = normalizeWinPath(root + QLatin1Char('/') + folder);
    QVERIFY(QDir().mkpath(dir));
    QImage img(16, 16, QImage::Format_RGB32);
    img.fill(color);
    QVERIFY(img.save(dir + QStringLiteral("/001.png"), "PNG"));
}

}  // namespace

class TestExternalAiGraphG08 : public QObject {
    Q_OBJECT

private slots:
    void manual_json_exchange_preview_reject_and_single_accept();
    void direct_unsloth_call_and_mcp_proposal_preview_apply_once();
};

void TestExternalAiGraphG08::manual_json_exchange_preview_reject_and_single_accept() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString home = normalizeWinPath(tmp.path() + QStringLiteral("/profile"));
    const QString lib = normalizeWinPath(tmp.path() + QStringLiteral("/lib"));
    addManga(lib, QStringLiteral("[Mika] Beginning"), Qt::red);
    addManga(lib, QStringLiteral("Middle Chapter"), Qt::blue);  // missing author!
    addManga(lib, QStringLiteral("[Mika] Ending"), Qt::green);

    MainWindow win(home, false);
    win.show();
    AppConfig cfg;
    cfg.sources = {lib};
    win.applyConfig(cfg, true);
    QVERIFY(win.waitForTasks(10000));
    QCOMPARE(static_cast<int>(win.items().size()), 3);

    auto dlg = win.createExternalAiDialog(win.items(), {}, QStringLiteral("Mika"));
    QVERIFY(dlg != nullptr);
    QVERIFY(dlg->promptText().contains(QStringLiteral("W1")));
    QVERIFY(dlg->promptText().contains(QStringLiteral("Middle Chapter")));

    // Resolve short codes W1..W3 by title
    QMap<QString, QString> codeOf;
    for (auto it = dlg->shortMap().constBegin(); it != dlg->shortMap().constEnd(); ++it) {
        for (const Item& work : win.items()) {
            if (work.uid == it.value()) {
                codeOf.insert(work.title, it.key());
            }
        }
    }
    const QString fakeReply = QStringLiteral(
        "Вот разбор связей:\n```json\n"
        "{\n"
        "  \"series_title\": \"Трилогия Мики\",\n"
        "  \"summary\": \"Сверено по DLsite\",\n"
        "  \"author_updates\": {\"%1\": \"Mika\"},\n"
        "  \"missing\": [{\"id\": \"M1\", \"title\": \"Пролог\", \"date\": \"2024-01\"}],\n"
        "  \"edges\": [\n"
        "    {\"from\": \"M1\", \"to\": \"%2\", \"kind\": \"sequel\"},\n"
        "    {\"from\": \"%2\", \"to\": \"%1\", \"kind\": \"sequel\"},\n"
        "    {\"from\": \"%1\", \"to\": \"%3\", \"kind\": \"sequel\"}\n"
        "  ]\n"
        "}\n```")
        .arg(codeOf.value(QStringLiteral("Middle Chapter")),
             codeOf.value(QStringLiteral("Beginning")),
             codeOf.value(QStringLiteral("Ending")));

    dlg->replyEdit()->setPlainText(fakeReply);
    QVERIFY(dlg->parsePastedReply());
    QVERIFY(dlg->outcome().accepted);
    QCOMPARE(dlg->outcome().proposal.seriesTitle, QStringLiteral("Трилогия Мики"));
    QCOMPARE(static_cast<int>(dlg->outcome().proposal.edges.size()), 3);
    QCOMPARE(static_cast<int>(dlg->outcome().proposal.missing.size()), 1);
    QCOMPARE(dlg->outcome().proposal.authorUpdates.size(), 1);

    // 1) Show preview on GraphView -> REJECT must leave original edges, missing, and authors untouched!
    win.previewExternalProposal(dlg->outcome().proposal);
    QVERIFY(win.graphView()->hasProposalPreview());
    QVERIFY(!win.graphView()->proposalBanner()->isHidden());
    QCOMPARE(static_cast<int>(win.store()->listEdges().size()), 0);
    QCOMPARE(static_cast<int>(win.store()->listMissingNodes().size()), 0);

    win.graphView()->rejectProposal();
    QVERIFY(!win.graphView()->hasProposalPreview());
    QVERIFY(win.graphView()->proposalBanner()->isHidden());
    QCOMPARE(static_cast<int>(win.store()->listEdges().size()), 0);
    QCOMPARE(static_cast<int>(win.store()->listMissingNodes().size()), 0);
    QVERIFY(win.store()->decisions().isEmpty());

    // 2) Show preview again -> ACCEPT mutates edges, missing, and authors ONCE!
    win.previewExternalProposal(dlg->outcome().proposal);
    win.graphView()->acceptProposal();
    QVERIFY(!win.graphView()->hasProposalPreview());
    QCOMPARE(static_cast<int>(win.store()->listEdges().size()), 3);
    QCOMPARE(static_cast<int>(win.store()->listMissingNodes().size()), 1);

    // Verify Middle Chapter now has author "Mika"
    QString middleAuthor;
    for (const Item& it : win.items()) {
        if (it.title == QStringLiteral("Middle Chapter")) {
            middleAuthor = it.author;
        }
    }
    QCOMPARE(middleAuthor, QStringLiteral("Mika"));

    // Calling acceptProposal a second time is strictly a no-op (single application guarantee!)
    win.graphView()->acceptProposal();
    QCOMPARE(static_cast<int>(win.store()->listEdges().size()), 3);
    QCOMPARE(static_cast<int>(win.store()->listMissingNodes().size()), 1);

    win.close();
}

void TestExternalAiGraphG08::direct_unsloth_call_and_mcp_proposal_preview_apply_once() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString home = normalizeWinPath(tmp.path() + QStringLiteral("/profile"));
    const QString lib = normalizeWinPath(tmp.path() + QStringLiteral("/lib"));
    addManga(lib, QStringLiteral("[Mika] Chapter 1"), Qt::red);
    addManga(lib, QStringLiteral("[Mika] Chapter 2"), Qt::blue);
    addManga(lib, QStringLiteral("Unknown Bonus"), Qt::green);

    MainWindow win(home, false);
    win.show();
    AppConfig cfg;
    cfg.sources = {lib};
    win.applyConfig(cfg, true);
    QVERIFY(win.waitForTasks(10000));
    QCOMPARE(static_cast<int>(win.items().size()), 3);

    // 1) Direct Unsloth Studio call via mocked ChatSession
    ScopedChatSessionFactory chatGuard([](const AIEndpoint&, const std::function<void()>&) -> ChatFn {
        return [](const std::vector<ChatMessage>& msgs) -> QString {
            const auto userObj = parseJson(msgs.back().content)->asObject();
            QMap<QString, QString> byFolder;
            for (const JsonValue& wv : userObj.value(QStringLiteral("works")).asArray()) {
                const auto& wo = wv.asObject();
                byFolder.insert(wo.value(QStringLiteral("folder")).toString(),
                                wo.value(QStringLiteral("id")).toString());
            }
            const QString w1 = byFolder.value(QStringLiteral("[Mika] Chapter 1"));
            const QString w2 = byFolder.value(QStringLiteral("[Mika] Chapter 2"));
            const QString wb = byFolder.value(QStringLiteral("Unknown Bonus"));
            return QStringLiteral(
                "{\"series_title\":\"Mika Arc\",\"summary\":\"Unsloth Studio анализ\","
                "\"author_updates\":{\"%1\":\"Mika\"},"
                "\"edges\":["
                "{\"from\":\"%2\",\"to\":\"%3\",\"kind\":\"sequel\"},"
                "{\"from\":\"%3\",\"to\":\"%1\",\"kind\":\"extra\"}"
                "]}")
                .arg(wb, w1, w2);
        };
    });

    {
        auto dlg = win.createExternalAiDialog(win.items(), {}, QStringLiteral("Mika"));
        const int idxUs = dlg->directProviderBox()->findData(QStringLiteral("unsloth_studio"));
        QVERIFY(idxUs >= 0);
        dlg->directProviderBox()->setCurrentIndex(idxUs);
        QCOMPARE(dlg->buildDirectEndpoint().mode, QStringLiteral("unsloth_studio"));

        dlg->runDirectAi();
        dlg->waitForWorker(5000);
        QVERIFY(dlg->outcome().accepted);
        QCOMPARE(dlg->outcome().proposal.source, QStringLiteral("Unsloth Studio"));
        QCOMPARE(static_cast<int>(dlg->outcome().proposal.edges.size()), 2);
        QCOMPARE(dlg->outcome().proposal.authorUpdates.size(), 1);
    }

    // 2) MCP proposal saved in Store -> loaded in Tab 2 -> Preview -> Accept consumes it once!
    ExternalProposal mcpProp;
    mcpProp.source = QStringLiteral("Antigravity");
    mcpProp.seriesTitle = QStringLiteral("Mika MCP");
    mcpProp.summary = QStringLiteral("Предложено через MCP");
    mcpProp.edges.push_back(GraphEdge{win.items()[0].uid, win.items()[1].uid, QStringLiteral("sequel")});
    mcpProp.authorUpdates.insert(win.items()[2].uid, QStringLiteral("Mika"));
    win.store()->saveProposal(QStringLiteral("mcp-prop-1"), mcpProp.source, mcpProp.summary,
                              JsonValue(mcpProp.toPayload()));

    {
        auto dlg = win.createExternalAiDialog(win.items(), {}, QStringLiteral("Mika"));
        // Auto-switches to MCP tab when pending proposals exist!
        QCOMPARE(dlg->tabs()->currentIndex(), 1);
        QVERIFY(dlg->previewMcpButton()->isEnabled());
        QVERIFY(dlg->previewSelectedProposal());
        QVERIFY(dlg->outcome().accepted);
        QCOMPARE(dlg->outcome().proposalId, QStringLiteral("mcp-prop-1"));

        win.previewExternalProposal(dlg->outcome().proposal, dlg->outcome().proposalId);
        win.graphView()->acceptProposal();

        // Consumed proposal is deleted from Store and edges/author applied once!
        QVERIFY(win.store()->listProposals().empty());
        QCOMPARE(static_cast<int>(win.store()->listEdges().size()), 1);
    }

    win.close();
}

QTEST_MAIN(TestExternalAiGraphG08)
#include "test_external_ai_graph_g08.moc"
