#include "core/builder.hpp"
#include "core/json_codec.hpp"
#include "core/mcp_clients.hpp"
#include "core/pdf_export.hpp"
#include "core/phone_session.hpp"
#include "core/phone_transport.hpp"
#include "core/planner.hpp"
#include "core/reading_state.hpp"
#include "core/scanner.hpp"
#include "core/search_index.hpp"
#include "core/semantic_search.hpp"
#include "core/smart_vision.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"
#include "core/zip_writer.hpp"
#include "ui/main_window.hpp"
#include "ui/phone_dialog.hpp"
#include "ui/viewer.hpp"

#include <QColor>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QImage>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

#include <memory>

namespace {

using namespace mma::core;
using namespace mma::ui;

struct FakeNetState {
    QList<PhoneNetwork> available;
    quint16 port = 49400;
    bool listening = false;
    PhoneTransport::Handler handler;

    QByteArray req(const QHostAddress& peer, const QByteArray& raw) {
        if (!listening || !handler) return {};
        QByteArray out;
        bool done = false;
        QEventLoop loop;
        QTimer t;
        t.setSingleShot(true);
        QObject::connect(&t, &QTimer::timeout, &loop, &QEventLoop::quit);
        t.start(4000);
        handler(peer, raw, [&](QByteArray r) {
            out = std::move(r);
            done = true;
            if (loop.isRunning()) loop.quit();
        });
        if (!done) loop.exec();
        return out;
    }
};

class FakeNetTransport final : public PhoneTransport {
public:
    explicit FakeNetTransport(std::shared_ptr<FakeNetState> st) : st_(std::move(st)) {}
    QList<PhoneNetwork> networks() const override { return st_->available; }
    quint16 listen(const PhoneNetwork& n, Handler h) override {
        if (!h || !isPhoneNetwork(n) || !st_->available.contains(n)) return 0;
        st_->listening = true;
        st_->handler = std::move(h);
        return st_->port;
    }
    void stop() override {
        st_->listening = false;
        st_->handler = {};
    }

private:
    std::shared_ptr<FakeNetState> st_;
};

void writePng(const QString& path, const QColor& c) {
    QImage img(48, 64, QImage::Format_RGB32);
    img.fill(c);
    QVERIFY(img.save(path, "PNG"));
}

void writeFileBytes(const QString& path, const QByteArray& data) {
    QDir().mkpath(winParentPath(path));
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(f.write(data), data.size());
}

QString createMockSmartVisionZip(const QString& zipPath, const QString& mockDllPath) {
    QFile df(mockDllPath);
    if (!df.open(QIODevice::ReadOnly)) return {};
    const QByteArray dllBytes = df.readAll();
    const QByteArray licBytes = "ONNX Runtime MIT License (L04 test fixture)\n";

    JsonArray files;
    files.emplace_back(JsonObject{
        {QStringLiteral("path"), QStringLiteral("onnxruntime.dll")},
        {QStringLiteral("sha256"), sha256BytesHex(dllBytes)},
        {QStringLiteral("size"), static_cast<qint64>(dllBytes.size())},
        {QStringLiteral("required"), true},
    });
    files.emplace_back(JsonObject{
        {QStringLiteral("path"), QStringLiteral("THIRD_PARTY_LICENSES.txt")},
        {QStringLiteral("sha256"), sha256BytesHex(licBytes)},
        {QStringLiteral("size"), static_cast<qint64>(licBytes.size())},
        {QStringLiteral("required"), false},
    });
    const JsonObject manifest{
        {QStringLiteral("schema"), kSmartVisionSchemaVersion},
        {QStringLiteral("module"), QString::fromLatin1(kSmartVisionModuleId)},
        {QStringLiteral("abi_version"), kSmartVisionAbiVersion},
        {QStringLiteral("version"), QStringLiteral("1.20.1")},
        {QStringLiteral("arch"), QStringLiteral("win-x64")},
        {QStringLiteral("runtime"), QStringLiteral("onnxruntime-directml")},
        {QStringLiteral("requires_python"), false},
        {QStringLiteral("files"), std::move(files)},
    };
    StoredZipWriter writer(zipPath);
    writer.addBytes(QStringLiteral("manifest.json"), dumpJsonUtf8(manifest));
    writer.addBytes(QStringLiteral("onnxruntime.dll"), dllBytes);
    writer.addBytes(QStringLiteral("THIRD_PARTY_LICENSES.txt"), licBytes);
    writer.finish();
    return sha256FileHex(zipPath);
}

}  // namespace

class TestReleaseL04 : public QObject {
    Q_OBJECT

private slots:
    void full_lifecycle_without_addons_then_enable_disable_and_remove_addons() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString homeDir = tmp.filePath(QStringLiteral("home"));
        const QString srcDir = tmp.filePath(QStringLiteral("library"));
        const QString targetDir = tmp.filePath(QStringLiteral("ready"));
        const QString harvDir = tmp.filePath(QStringLiteral("downloads"));
        const QString pkgDir = tmp.filePath(QStringLiteral("pkg"));
        QDir().mkpath(homeDir);
        QDir().mkpath(srcDir);
        QDir().mkpath(targetDir);
        QDir().mkpath(harvDir);
        QDir().mkpath(pkgDir);

        const QString ch1 = winJoinPath(srcDir, QStringLiteral("[Aki] Full Release 01"));
        QDir().mkpath(ch1);
        writePng(winJoinPath(ch1, QStringLiteral("001.png")), QColor(200, 40, 40));
        writePng(winJoinPath(ch1, QStringLiteral("002.png")), QColor(40, 190, 60));
        writePng(winJoinPath(ch1, QStringLiteral("003.png")), QColor(40, 70, 210));

        const PhoneNetwork wifi{QStringLiteral("Wi-Fi"), QHostAddress(QStringLiteral("192.168.80.10")), 24, 3};
        const QHostAddress phone(QStringLiteral("192.168.80.44"));
        auto netState = std::make_shared<FakeNetState>();
        netState->available = {wifi};
        qint64 nowMs = 1'700'500'000'000LL;

        MainWindow win(homeDir);
        win.setPhoneTransportFactory([netState]() { return std::make_unique<FakeNetTransport>(netState); });
        win.setPhoneClock([&]() { return nowMs; });
        win.openProfile(false);

        const QString moduleDir = smartVisionModuleDir(homeDir);

        // --- Phase 1: Core works cleanly WITHOUT any optional addons enabled ---
        QVERIFY(win.config().harvesterRoots.isEmpty());
        QVERIFY(!probeSmartVisionCapabilities(moduleDir, loadSmartVisionConfig(*win.store())).installed);
        QVERIFY(!loadSemanticSearchConfig(*win.store()).enabled);

        AppConfig cfg = win.config();
        cfg.sources = {srcDir};
        cfg.target = targetDir;
        win.applyConfig(cfg, /*rescanIfSourcesChanged=*/false);

        ScanOptions scanOpts;
        scanOpts.target = targetDir;
        scanOpts.fast = false;
        const ScanReport rep = scanLibrary({srcDir}, scanOpts);
        QCOMPARE(rep.items.size(), std::size_t{1});
        win.store()->saveScan(rep);
        SearchIndex fts(*win.store());
        QVERIFY(fts.rebuild(rep.items).built);
        win.refreshFromStore();

        // Publish in «Только CBZ» mode (K01), export lossless PDF (K02), read without addons (E11).
        Series s = customSeries(QStringLiteral("Full Release"), QStringLiteral("Aki"), rep.items);
        PlanOptions po;
        po.archive = QStringLiteral(".cbz");
        po.archiveOnly = true;
        po.authorFolder = QStringLiteral("Aki");
        po.minDigits = 3;
        const JsonObject plan = publish(*win.store(), makePlan(s, {srcDir}, targetDir, QStringLiteral("Full Release"), po));
        QVERIFY(!plan.empty());
        QVERIFY(isPlanArchiveOnly(plan));
        const QString pdfOut = tmp.filePath(QStringLiteral("FullRelease.pdf"));
        exportPublishedPdf(plan, pdfOut);
        QFile pdfFile(pdfOut);
        QVERIFY(pdfFile.exists() && pdfFile.size() > 500);
        win.refreshFromStore();

        // --- Phase 2: Install and enable addons I, J, L ---
        // Addon I (Harvester watch root enabled)
        cfg = win.config();
        cfg.harvesterRoots = {harvDir};
        win.applyConfig(cfg, false);
        QCOMPARE(win.config().harvesterRoots.size(), 1);

        // Addon J (Install Smart Vision module ZIP with SHA-256 verification + enable Semantic Search)
        const QString mockDllSrc = QString::fromUtf8(MMA_MOCK_ORT_DLL);
        QVERIFY(QFile::exists(mockDllSrc));
        const QString zipPath = winJoinPath(pkgDir, QStringLiteral("smart_vision_l04.zip"));
        const QString zipSha = createMockSmartVisionZip(zipPath, mockDllSrc);
        QCOMPARE(zipSha.size(), 64);

        SmartVisionPackageSpec spec;
        spec.source = zipPath;
        spec.expectedVersion = QStringLiteral("1.20.1");
        spec.expectedSha256 = zipSha;
        spec.allowRemote = false;
        spec.verifyLoad = true;
        const SmartVisionInstallResult instRes = installSmartVisionModule(moduleDir, spec);
        QVERIFY2(instRes.ok, qPrintable(instRes.error));

        SmartVisionConfig svCfg = loadSmartVisionConfig(*win.store());
        svCfg.enabled = true;
        saveSmartVisionConfig(*win.store(), svCfg);
        QVERIFY(probeSmartVisionCapabilities(moduleDir, svCfg).ready);

        const QString qwenDir = qwen3EmbeddingModelDir(moduleDir);
        writeFileBytes(winJoinPath(qwenDir, QStringLiteral("model.onnx")), QByteArray("MOCK_QWEN3_ONNX"));
        writeFileBytes(winJoinPath(qwenDir, QStringLiteral("tokenizer.json")), QByteArray("{\"mock\":true}"));

        SemanticSearchConfig semCfg = loadSemanticSearchConfig(*win.store());
        semCfg.enabled = true;
        saveSemanticSearchConfig(*win.store(), semCfg);
        const TextEmbedFn fakeEmbed = [](const QString& text, bool, const std::function<void()>&) -> std::vector<float> {
            return {text.contains(QStringLiteral("Release"), Qt::CaseInsensitive) ? 1.0f : 0.2f, 0.5f, 0.1f, 0.0f};
        };
        const SemanticIndexStats semStats = win.buildSemanticIndex(true, fakeEmbed);
        QVERIFY2(semStats.ok, qPrintable(semStats.error));
        QCOMPARE(semStats.totalItems, 1);

        // Addon L (Phone Wi-Fi + QR + OPDS + Progress sync back to PC)
        const QString sid = plan.value(QStringLiteral("series")).toString();
        const QByteArray rev = plan.value(QStringLiteral("seal")).toString().left(16).toLatin1();
        const QString readUid = readyCollectionReadingUid(sid);
        {
            auto dlg = win.createPhoneDialog(plan);
            QVERIFY(dlg != nullptr);
            dlg->networkCombo()->setCurrentIndex(0);
            dlg->opdsCheck()->setChecked(true);
            QVERIFY(dlg->startSharing());
            const QByteArray inv = dlg->session().invitation();
            const QByteArray code = inv.mid(inv.indexOf("/#") + 2);
            const QByteArray host = "192.168.80.10:49400";
            const QByteArray pairRes = netState->req(
                phone, "POST /pair HTTP/1.1\r\nHost: " + host + "\r\nAuthorization: Bearer " + code + "\r\n\r\n");
            const auto pairSplit = pairRes.indexOf("\r\n\r\n");
            QVERIFY(pairSplit > 0);
            const QByteArray key = parseJson(pairRes.mid(pairSplit + 4))->asObject()
                                       .value(QStringLiteral("key")).toString().toLatin1();
            const QByteArray syncRes = netState->req(
                phone, "POST /book/1/progress/2/" + rev + "/0 HTTP/1.1\r\nHost: " + host +
                           "\r\nAuthorization: Bearer " + key + "\r\n\r\n");
            QVERIFY(syncRes.startsWith("HTTP/1.1 200 OK"));
            dlg->revokeSharing();
            QVERIFY(!dlg->session().active());
        }
        QCOMPARE(win.readingStates().value(readUid).pageIndex, 1);

        // --- Phase 3: Disable and remove ALL addons; verify core reading & library remain 100% intact ---
        cfg = win.config();
        cfg.harvesterRoots.clear();
        win.applyConfig(cfg, false);

        QVERIFY(win.deleteSemanticIndex());
        semCfg.enabled = false;
        saveSemanticSearchConfig(*win.store(), semCfg);

        svCfg.enabled = false;
        saveSmartVisionConfig(*win.store(), svCfg);
        QString unErr;
        QVERIFY2(uninstallSmartVisionModule(moduleDir, &unErr), qPrintable(unErr));
        QVERIFY(!probeSmartVisionCapabilities(moduleDir, svCfg).installed);

        // Core reading in PageViewer resumes at synced page 2 (index 1) even with sources removed & addons gone!
        QVERIFY(QDir(srcDir).removeRecursively());
        {
            auto pv = win.createReadyPlanViewer(plan);
            QVERIFY(pv != nullptr);
            QCOMPARE(pv->currentIndex(), 1);
            QCOMPARE(pv->pageCount(), 3);
        }
        QCOMPARE(win.store()->schemaVersion(), 1);

        // Backup & rollback compatibility check (exportBackup preserves user_version=1 & synced progress).
        const QString backupDb = tmp.filePath(QStringLiteral("backup_before_update.db"));
        win.store()->exportBackup(backupDb);
        {
            Store bk(backupDb);
            QCOMPARE(bk.schemaVersion(), 1);
            QCOMPARE(loadReadingState(bk, readUid).pageIndex, 1);
            QCOMPARE(bk.active().size(), 1);
        }

        win.close();
    }

    void staged_mcp_update_and_clean_native_cli_checks() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString fakeDist = tmp.filePath(QStringLiteral("dist"));
        QDir().mkpath(fakeDist);

        // 1) Staged MCP update: manga-manager-mcp-new.exe replaces manga-manager-mcp.exe cleanly.
        const QString oldMcp = winJoinPath(fakeDist, QStringLiteral("manga-manager-mcp.exe"));
        const QString newMcp = winJoinPath(fakeDist, QStringLiteral("manga-manager-mcp-new.exe"));
        writeFileBytes(oldMcp, QByteArray("OLD_MCP_V1"));
        writeFileBytes(newMcp, QByteArray("NEW_MCP_V2"));
        QVERIFY(applyStagedMcpUpdate(fakeDist));
        QVERIFY(!QFile::exists(newMcp));
        {
            QFile f(oldMcp);
            QVERIFY(f.open(QIODevice::ReadOnly));
            QCOMPARE(f.readAll(), QByteArray("NEW_MCP_V2"));
        }

        // 2) Live CLI self-tests on native build executables with isolated HOME/MODEL_HOME.
        const QString appExe = QString::fromUtf8(MMA_APP_EXE);
        const QString mcpExe = QString::fromUtf8(MMA_MCP_EXE);
        QVERIFY(QFile::exists(appExe));
        QVERIFY(QFile::exists(mcpExe));

        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("PATH"),
                   QString::fromUtf8(MMA_QT6_BIN_DIR) + QLatin1Char(';') + env.value(QStringLiteral("PATH")));
        env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
        env.insert(QStringLiteral("USERPROFILE"), tmp.filePath(QStringLiteral("iso_home")));
        env.insert(QStringLiteral("LOCALAPPDATA"), tmp.filePath(QStringLiteral("iso_local")));
        env.insert(QStringLiteral("MMA_MODEL_HOME"), tmp.filePath(QStringLiteral("iso_models")));

        // --preview --self-test -> 0
        {
            QProcess p;
            p.setProcessEnvironment(env);
            p.start(appExe, {QStringLiteral("--preview"), QStringLiteral("--self-test")});
            QVERIFY(p.waitForFinished(30000));
            QCOMPARE(p.exitCode(), 0);
        }

        // --self-test-model on empty isolated model dir -> clean exit 10 (no weights touched!)
        {
            QProcess p;
            p.setProcessEnvironment(env);
            p.start(appExe, {QStringLiteral("--self-test-model")});
            QVERIFY(p.waitForFinished(30000));
            QCOMPARE(p.exitCode(), 10);
        }

        // manga-manager-mcp.exe JSON-RPC initialize + tools/list -> 0 with all 6 tools
        {
            QProcess p;
            p.setProcessEnvironment(env);
            p.start(mcpExe, {QStringLiteral("--db"), tmp.filePath(QStringLiteral("mcp_test.db"))});
            QVERIFY(p.waitForStarted(10000));
            p.write("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\"}\n");
            p.write("{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/list\"}\n");
            p.closeWriteChannel();
            QVERIFY(p.waitForFinished(15000));
            QCOMPARE(p.exitCode(), 0);
            const QByteArray out = p.readAllStandardOutput();
            QVERIFY(out.contains("manga-manager-ai"));
            QVERIFY(out.contains("get_builder_queue"));
            QVERIFY(out.contains("propose_relations"));
        }
    }
};

QTEST_MAIN(TestReleaseL04)
#include "test_release_l04.moc"
