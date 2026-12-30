#include "core/json_codec.hpp"
#include "core/mcp_server.hpp"
#include "core/version.hpp"
#include "core/win_paths.hpp"

#include <QFileInfo>
#include <QProcess>
#include <QSet>
#include <QTemporaryDir>
#include <QtTest>

using namespace mma::core;

namespace {

void verifyExecutableStdioProtocol(const QString& program, const QStringList& args) {
    QVERIFY2(QFileInfo(program).isFile(), qPrintable(program));

    QProcess proc;
    proc.setProgram(program);
    proc.setArguments(args);
    proc.start(QIODevice::ReadWrite);
    QVERIFY2(proc.waitForStarted(5000), qPrintable(proc.errorString()));

    // Send a batch of valid requests, notifications (must emit no reply), parse error, and unknown method.
    const QByteArray payload =
        "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{}}\n"
        "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}\n"
        "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"ping\"}\n"
        "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/list\"}\n"
        "{bad-json\n"
        "{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"nonexistent/method\"}\n"
        "{\"jsonrpc\":\"2.0\",\"method\":\"nonexistent/notification\"}\n";

    QCOMPARE(proc.write(payload), qint64(payload.size()));
    QVERIFY(proc.waitForBytesWritten(5000));
    proc.closeWriteChannel();

    QVERIFY2(proc.waitForFinished(10000), "MCP process hung instead of exiting cleanly on stdin EOF");
    QCOMPARE(proc.exitCode(), 0);

    const QByteArray stdoutBytes = proc.readAllStandardOutput();
    const QList<QByteArray> rawLines = stdoutBytes.split('\n');
    QList<QByteArray> lines;
    for (const QByteArray& raw : rawLines) {
        if (!raw.trimmed().isEmpty()) {
            lines.append(raw.trimmed());
        }
    }

    // Strictly 5 JSON-RPC responses (notifications produce 0 stdout lines, and NO extraneous log text!).
    QCOMPARE(lines.size(), 5);

    // 1) initialize
    const auto r1 = parseJson(lines[0]);
    QVERIFY2(r1.has_value() && r1->isObject(), lines[0].constData());
    const JsonObject& o1 = r1->asObject();
    QCOMPARE(o1.value(QStringLiteral("jsonrpc")).toString(), QStringLiteral("2.0"));
    QCOMPARE(o1.value(QStringLiteral("id")).toInt64(), qint64(1));
    const JsonObject res1 = o1.value(QStringLiteral("result")).asObject();
    QCOMPARE(res1.value(QStringLiteral("protocolVersion")).toString(),
             QString::fromLatin1(kMcpProtocolVersion));
    const JsonObject info = res1.value(QStringLiteral("serverInfo")).asObject();
    QCOMPARE(info.value(QStringLiteral("name")).toString(), QStringLiteral("manga-manager-ai"));
    QCOMPARE(info.value(QStringLiteral("version")).toString(), QString::fromUtf8(mma::kAppVersion));

    // 2) ping
    const auto r2 = parseJson(lines[1]);
    QVERIFY(r2.has_value() && r2->isObject());
    QCOMPARE(r2->asObject().value(QStringLiteral("id")).toInt64(), qint64(2));
    QVERIFY(r2->asObject().value(QStringLiteral("result")).isObject());

    // 3) tools/list
    const auto r3 = parseJson(lines[2]);
    QVERIFY(r3.has_value() && r3->isObject());
    QCOMPARE(r3->asObject().value(QStringLiteral("id")).toInt64(), qint64(3));
    const JsonArray tools =
        r3->asObject().value(QStringLiteral("result")).asObject().value(QStringLiteral("tools")).asArray();
    QCOMPARE(static_cast<int>(tools.size()), 6);
    QSet<QString> toolNames;
    for (const JsonValue& tv : tools) {
        toolNames.insert(tv.asObject().value(QStringLiteral("name")).toString());
    }
    const QSet<QString> expectedTools = {
        QStringLiteral("list_authors"),
        QStringLiteral("list_works"),
        QStringLiteral("get_relations"),
        QStringLiteral("propose_relations"),
        QStringLiteral("get_builder_queue"),
        QStringLiteral("propose_builder_order"),
    };
    QCOMPARE(toolNames, expectedTools);

    // 4) Parse error (-32700)
    const auto r4 = parseJson(lines[3]);
    QVERIFY(r4.has_value() && r4->isObject());
    QVERIFY(r4->asObject().value(QStringLiteral("id")).isNull());
    QCOMPARE(r4->asObject().value(QStringLiteral("error")).asObject().value(QStringLiteral("code")).toInt64(),
             qint64(-32700));

    // 5) Method not found (-32601)
    const auto r5 = parseJson(lines[4]);
    QVERIFY(r5.has_value() && r5->isObject());
    QCOMPARE(r5->asObject().value(QStringLiteral("id")).toInt64(), qint64(4));
    QCOMPARE(r5->asObject().value(QStringLiteral("error")).asObject().value(QStringLiteral("code")).toInt64(),
             qint64(-32601));
}

}  // namespace

class TestMcpServerG09 : public QObject {
    Q_OBJECT

private slots:
    void standalone_console_mcp_exe_stdio_protocol();
    void main_gui_exe_with_mcp_flag_stdio_protocol();
    void in_process_rpc_and_db_arg_parsing();
};

void TestMcpServerG09::standalone_console_mcp_exe_stdio_protocol() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString dbPath = normalizeWinPath(tmp.path() + QStringLiteral("/temp_mcp.db"));
    verifyExecutableStdioProtocol(QString::fromUtf8(MMA_MCP_EXE),
                                  {QStringLiteral("--db"), dbPath});
}

void TestMcpServerG09::main_gui_exe_with_mcp_flag_stdio_protocol() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString dbPath = normalizeWinPath(tmp.path() + QStringLiteral("/temp_app_mcp.db"));
    verifyExecutableStdioProtocol(QString::fromUtf8(MMA_APP_EXE),
                                  {QStringLiteral("--mcp"), QStringLiteral("--db"), dbPath});
}

void TestMcpServerG09::in_process_rpc_and_db_arg_parsing() {
    QVERIFY(!handleMcpRpcLine(QStringLiteral("dummy.db"), "   \r\n").has_value());

    const auto unknownCall = handleMcpRpcLine(
        QStringLiteral("dummy.db"),
        "{\"jsonrpc\":\"2.0\",\"id\":9,\"method\":\"tools/call\",\"params\":{\"name\":\"unknown_tool\",\"arguments\":{}}}");
    QVERIFY(unknownCall.has_value());
    const JsonObject obj = parseJson(*unknownCall)->asObject();
    QCOMPARE(obj.value(QStringLiteral("id")).toInt64(), qint64(9));
    QCOMPARE(obj.value(QStringLiteral("result")).asObject().value(QStringLiteral("isError")).toBool(false), true);

    char arg0[] = "manga-manager-mcp.exe";
    char arg1[] = "--db=C:\\temp\\test.db";
    char* argv1[] = {arg0, arg1};
    QCOMPARE(parseMcpDbArg(2, argv1), QStringLiteral("C:\\temp\\test.db"));
}

QTEST_MAIN(TestMcpServerG09)
#include "test_mcp_server_g09.moc"
