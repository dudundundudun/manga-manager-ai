#include "core/online.hpp"
#include "core/scanner.hpp"
#include "core/search.hpp"
#include "core/smart_vision.hpp"
#include "core/storage.hpp"
#include "core/wd_tagger.hpp"
#include "core/win_paths.hpp"
#include "core/zip_writer.hpp"
#include "ui/main_window.hpp"
#include "ui/order_center_dialog.hpp"
#include "ui/wd_tagger_dialog.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QTemporaryDir>
#include <QtTest>

using namespace mma::core;

namespace {

QByteArray readFileBytes(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return f.readAll();
}

void installOfflineSmartVisionAndWdAssets(const QString& moduleDir,
                                          const QString& tempZipDir,
                                          const QByteArray& mockOrtBytes) {
    const QString zipPath = winJoinPath(tempZipDir, QStringLiteral("sv_j06_%1.zip").arg(mma::diag::newId()));
    const QString dllSha = sha256BytesHex(mockOrtBytes);
    const JsonObject manifest{
        {QStringLiteral("schema"), kSmartVisionSchemaVersion},
        {QStringLiteral("module"), QString::fromLatin1(kSmartVisionModuleId)},
        {QStringLiteral("abi_version"), kSmartVisionAbiVersion},
        {QStringLiteral("version"), QStringLiteral("1.20.1")},
        {QStringLiteral("arch"), QStringLiteral("win-x64")},
        {QStringLiteral("runtime"), QStringLiteral("onnxruntime-directml")},
        {QStringLiteral("requires_python"), false},
        {QStringLiteral("files"), JsonArray{JsonObject{
            {QStringLiteral("path"), QStringLiteral("onnxruntime.dll")},
            {QStringLiteral("sha256"), dllSha},
            {QStringLiteral("size"), qint64(mockOrtBytes.size())},
            {QStringLiteral("required"), true},
        }}},
    };
    StoredZipWriter writer(zipPath);
    writer.addBytes(QStringLiteral("manifest.json"), dumpJsonUtf8(manifest));
    writer.addBytes(QStringLiteral("onnxruntime.dll"), mockOrtBytes);
    writer.finish();

    SmartVisionPackageSpec spec;
    spec.source = zipPath;
    spec.expectedSha256 = sha256FileHex(zipPath);
    spec.expectedVersion = QStringLiteral("1.20.1");
    const auto res = installSmartVisionModule(moduleDir, spec);
    QVERIFY2(res.ok, qPrintable(res.error));

    // Place local offline WD-Tagger v3 assets under <moduleDir>/models/wd-tagger-v3/
    const QString modelDir = wdTaggerModelDir(moduleDir);
    QVERIFY(QDir().mkpath(modelDir));

    QFile onnx(winJoinPath(modelDir, QStringLiteral("model.onnx")));
    QVERIFY(onnx.open(QIODevice::WriteOnly | QIODevice::Truncate));
    onnx.write("ONNX_LOCAL_TEST_PLACEHOLDER_WD_TAGGER_V3");
    onnx.close();

    QFile csv(winJoinPath(modelDir, QStringLiteral("selected_tags.csv")));
    QVERIFY(csv.open(QIODevice::WriteOnly | QIODevice::Truncate));
    csv.write(
        "tag_id,name,category,count\n"
        "9000,general,9,100000\n"
        "100,full_color,0,50000\n"
        "101,school_uniform,0,42000\n"
        "102,glasses,0,30000\n"
        "103,\"long_hair_(braid)\",0,12000\n"
        "104,любимое,0,9000\n"
        "200,roxy_migurdia,4,15000\n");
    csv.close();
}

}  // namespace

class WdTaggerJ06Test : public QObject {
    Q_OBJECT
    QTemporaryDir temp_;
    QByteArray mockOrtBytes_;
    ScanReport scan_;

private slots:
    void initTestCase() {
        QVERIFY(temp_.isValid());
        const QString mockDllPath = QString::fromUtf8(MMA_MOCK_ORT_DLL);
        QVERIFY2(QFileInfo::exists(mockDllPath), qPrintable(mockDllPath));
        mockOrtBytes_ = readFileBytes(mockDllPath);
        QVERIFY(mockOrtBytes_.size() > 1024);

        const QString libRoot = normalizeWinPath(temp_.filePath(QStringLiteral("Library")));
        for (const QString& title : {QStringLiteral("Color Classroom"), QStringLiteral("Evening Library")}) {
            const QString ch = winJoinPath(libRoot, title);
            QVERIFY(QDir().mkpath(ch));
            for (int p = 1; p <= 2; ++p) {
                QImage img(160, 80, QImage::Format_RGB32);
                img.fill(title == QLatin1String("Color Classroom") ? QColor(200, 40, 20) : QColor(30, 80, 190));
                QVERIFY(img.save(winJoinPath(ch, QStringLiteral("%1.png").arg(p))));
            }
        }
        scan_ = scanLibrary({libRoot});
        QCOMPARE(scan_.items.size(), std::size_t{2});
    }

    void csvParsingPreprocessAndOfflineEnforcement() {
        const QString home = temp_.filePath(QStringLiteral("offline_home"));
        const QString modDir = smartVisionModuleDir(home);
        Store store(winJoinPath(home, QStringLiteral("index.db")));
        store.saveScan(scan_);
        store.set(QStringLiteral("config"), JsonObject{{QStringLiteral("offline_only"), true}});

        // Fail test immediately if any network call is ever attempted.
        int networkCalls = 0;
        ScopedHttpTransport noNet([&](const HttpRequest&, const OnlineCancelCheck&) {
            ++networkCalls;
            return HttpResponse{500, {}, QStringLiteral("Network must not be used"), false, false};
        });

        // 1. Before J05 install, WD-Tagger reports unavailable cleanly (no crash, no network).
        const auto notReady = checkWdTaggerAvailability(modDir, SmartVisionConfig{true, QStringLiteral("auto")});
        QVERIFY(!notReady.ready);
        QVERIFY(!notReady.reason.isEmpty());
        const auto preRun = suggestWdTagsForItems(store, modDir, scan_.items);
        QVERIFY(!preRun.ok);
        QCOMPARE(networkCalls, 0);

        // 2. Install J05 module + offline WD-Tagger assets; verify disabled state still blocks execution.
        installOfflineSmartVisionAndWdAssets(modDir, temp_.path(), mockOrtBytes_);
        saveSmartVisionConfig(store, SmartVisionConfig{false, QStringLiteral("auto")});
        QVERIFY(!suggestWdTagsForItems(store, modDir, scan_.items).ok);

        // 3. Enable Smart Vision -> offline readiness passes with zero network calls.
        saveSmartVisionConfig(store, SmartVisionConfig{true, QStringLiteral("auto")});
        const auto avail = checkWdTaggerAvailability(modDir, loadSmartVisionConfig(store));
        QVERIFY2(avail.ready, qPrintable(avail.reason));
        QCOMPARE(avail.tagCount, 7);

        // 4. Verify CSV normalization (underscores -> spaces, quoted CSV fields parsed).
        const auto defs = parseWdSelectedTagsCsv(avail.tagsCsvPath);
        QCOMPARE(defs.size(), std::size_t{7});
        QCOMPARE(defs[1].normalizedName, QStringLiteral("full color"));
        QCOMPARE(defs[2].normalizedName, QStringLiteral("school uniform"));
        QCOMPARE(defs[4].normalizedName, QStringLiteral("long hair (braid)"));
        QCOMPARE(defs[6].category, 4);

        // 5. Verify 448x448 BGR float32 preprocessing with white square padding on 160x80 landscape image.
        QImage landscape(160, 80, QImage::Format_RGB32);
        landscape.fill(QColor(200, 40, 20));  // R=200, G=40, B=20
        const std::vector<float> tensor = preprocessWdTaggerImage(landscape, kWdTaggerInputSize);
        QCOMPARE(tensor.size(), std::size_t{448U * 448U * 3U});
        // Top-left corner (0, 0) lies in white padding -> BGR = (255, 255, 255)
        QCOMPARE(tensor[0], 255.0f);
        QCOMPARE(tensor[1], 255.0f);
        QCOMPARE(tensor[2], 255.0f);
        // Center pixel (224, 224) lies inside the image -> BGR = (20, 40, 200)
        const std::size_t center = (224U * 448U + 224U) * 3U;
        QCOMPARE(tensor[center + 0], 20.0f);
        QCOMPARE(tensor[center + 1], 40.0f);
        QCOMPARE(tensor[center + 2], 200.0f);
        QCOMPARE(networkCalls, 0);
    }

    void confidenceThresholdProvenanceBatchConfirmRejectAndUndo() {
        const QString home = temp_.filePath(QStringLiteral("batch_home"));
        const QString dbPath = winJoinPath(home, QStringLiteral("index.db"));
        const QString modDir = smartVisionModuleDir(home);
        installOfflineSmartVisionAndWdAssets(modDir, temp_.path(), mockOrtBytes_);

        int networkCalls = 0;
        ScopedHttpTransport noNet([&](const HttpRequest&, const OnlineCancelCheck&) {
            ++networkCalls;
            return HttpResponse{500, {}, QStringLiteral("No network"), false, false};
        });

        const WdInferPageFn mockInfer = [](const std::vector<float>& tensor, int side, const std::function<void()>&) {
            Q_ASSERT(side == kWdTaggerInputSize);
            // Center pixel BGR differentiates the two test works deterministically.
            const std::size_t center = (224U * 448U + 224U) * 3U;
            const bool isRedWork = tensor[center + 2] > 150.0f;
            // Indices match CSV: [0]=rating, [1]=full color, [2]=school uniform, [3]=glasses, [4]=^_^, [5]=любимое, [6]=roxy
            if (isRedWork) {
                return std::vector<float>{0.99f, 0.91f, 0.54f, 0.20f, 0.01f, 0.88f, 0.92f};
            }
            return std::vector<float>{0.99f, 0.42f, 0.86f, 0.79f, 0.01f, 0.02f, 0.10f};
        };

        const Item& work1 = scan_.items[0];
        const Item& work2 = scan_.items[1];

        {
            Store store(dbPath);
            store.saveScan(scan_);
            saveSmartVisionConfig(store, SmartVisionConfig{true, QStringLiteral("auto")});

            // Work 1 already has a manual tag ("любимое") plus rich metadata that must never be clobbered.
            WorkMetaPatch initMeta;
            initMeta.titleJp = QStringLiteral("教室の色");
            initMeta.note = QStringLiteral("Ручная заметка");
            initMeta.tagsList = QStringList{QStringLiteral("любимое")};
            store.saveWorkMeta(work1.uid, initMeta);

            WdTaggerOptions opts;
            opts.generalThreshold = 0.35;
            const auto run = suggestWdTagsForItems(store, modDir, scan_.items, opts, {}, mockInfer);
            QVERIFY2(run.ok, qPrintable(run.error));
            QCOMPARE(networkCalls, 0);

            // Manual tag "любимое" is NOT proposed again; character tag excluded by default.
            for (const auto& s : run.suggestions) {
                QVERIFY(s.tag != QStringLiteral("любимое"));
                QVERIFY(s.category == 0);
                QVERIFY(s.confidence >= 0.35);
                QCOMPARE(s.thresholdUsed, 0.35);
                QVERIFY(s.source.contains(QStringLiteral("WD-Tagger v3")));
                QVERIFY(s.source.contains(QStringLiteral("стр.")));
            }
            // Expected suggestions at 0.35: work1 (full color 0.91, school uniform 0.54), work2 (school uniform 0.86, glasses 0.79, full color 0.42) => 5 total.
            QCOMPARE(run.suggestions.size(), std::size_t{5});

            // Raising threshold to 0.75 keeps only >= 0.75 (3 suggestions) and records new thresholdUsed.
            opts.generalThreshold = 0.75;
            const auto strict = filterWdTagSuggestions(run.allScored, opts);
            QCOMPARE(strict.size(), std::size_t{3});
            for (const auto& s : strict) {
                QCOMPARE(s.thresholdUsed, 0.75);
                QVERIFY(s.confidence >= 0.75);
            }

            // Batch confirm all 5 suggestions across both works.
            std::vector<WdTagBatchDecision> acceptAll;
            for (const auto& s : run.suggestions) {
                acceptAll.push_back(WdTagBatchDecision{s.uid, s.tag, s.confidence, s.thresholdUsed, s.source});
            }
            const auto batchAcc = applyWdTagBatch(store, acceptAll, {});
            QCOMPARE(batchAcc.acceptedCount, 5);
            QVERIFY(!batchAcc.undo.empty());

            // Verify manual tag + non-tag metadata preserved and provenance distinguishes manual vs WD-Tagger.
            const auto meta1 = store.getWorkMeta(work1.uid);
            QVERIFY(meta1.has_value());
            QCOMPARE(meta1->titleJp, QStringLiteral("教室の色"));
            QCOMPARE(meta1->note, QStringLiteral("Ручная заметка"));
            const auto prov1 = itemTagProvenance(store, work1.uid);
            bool sawManual = false, sawWd = false;
            for (const auto& p : prov1) {
                if (p.tag == QStringLiteral("любимое")) {
                    sawManual = p.isManual && p.source == QStringLiteral("Ручной тег");
                }
                if (p.tag == QLatin1String("full color")) {
                    sawWd = !p.isManual && p.source.contains(QStringLiteral("WD-Tagger v3")) && p.confidence > 0.9;
                }
            }
            QVERIFY(sawManual);
            QVERIFY(sawWd);

            // C11 Russian synonym search ("цветная") immediately finds confirmed WD-Tagger "full color" works!
            SearchFilter sf;
            sf.query = QStringLiteral("цветная");
            const auto allMeta = store.allWorkMeta();
            const auto found = filterAndSort(scan_.items, sf, &allMeta);
            QCOMPARE(found.size(), std::size_t{2});

            // Undo batch confirm -> exact restoration of work_meta.tags and provenance!
            undoWdTagBatch(store, batchAcc.undo);
            const auto meta1AfterUndo = store.getWorkMeta(work1.uid);
            QVERIFY(meta1AfterUndo.has_value());
            QCOMPARE(normalizeTags(meta1AfterUndo->tags), QStringList{QStringLiteral("любимое")});
            const auto meta2AfterUndo = store.getWorkMeta(work2.uid);
            QVERIFY(!meta2AfterUndo.has_value() || normalizeTags(meta2AfterUndo->tags).isEmpty());

            // Re-apply batch confirm, then batch reject "school uniform" on both works + attempt to reject manual "любимое".
            (void)applyWdTagBatch(store, acceptAll, {});
            const std::vector<WdTagBatchDecision> rejects = {
                {work1.uid, QStringLiteral("school uniform"), 0.54, 0.35, QStringLiteral("WD-Tagger v3")},
                {work2.uid, QStringLiteral("school uniform"), 0.86, 0.35, QStringLiteral("WD-Tagger v3")},
                {work1.uid, QStringLiteral("любимое"), 0.88, 0.35, QStringLiteral("WD-Tagger v3")},
            };
            const auto batchRej = applyWdTagBatch(store, {}, rejects);
            QCOMPARE(batchRej.rejectedCount, 2);
            QCOMPARE(batchRej.skippedManualCount, 1);  // Manual tag protected!

            // Manual tag still present; rejected tag removed and banned.
            const QStringList tags1 = normalizeTags(store.getWorkMeta(work1.uid)->tags);
            QVERIFY(tags1.contains(QStringLiteral("любимое")));
            QVERIFY(!tags1.contains(QStringLiteral("school uniform")));
            QVERIFY(loadWdTagGovernance(store, work1.uid).bannedTags.contains(QStringLiteral("school uniform")));
            QVERIFY(loadWdTagGovernance(store, work2.uid).bannedTags.contains(QStringLiteral("school uniform")));

            // Undo batch reject -> rejected tags restored and bans cleared, then re-reject to test restart persistence.
            undoWdTagBatch(store, batchRej.undo);
            QVERIFY(normalizeTags(store.getWorkMeta(work1.uid)->tags).contains(QStringLiteral("school uniform")));
            QVERIFY(!loadWdTagGovernance(store, work1.uid).bannedTags.contains(QStringLiteral("school uniform")));
            (void)applyWdTagBatch(store, {}, rejects);
        }

        // Reopen DB: bans and manual tags survive restart, and re-running WD-Tagger never re-suggests banned tags.
        Store reopened(dbPath);
        QVERIFY(loadWdTagGovernance(reopened, work1.uid).bannedTags.contains(QStringLiteral("school uniform")));
        QVERIFY(normalizeTags(reopened.getWorkMeta(work1.uid)->tags).contains(QStringLiteral("любимое")));
        const auto rerun = suggestWdTagsForItems(reopened, modDir, scan_.items, WdTaggerOptions{}, {}, mockInfer);
        QVERIFY(rerun.ok);
        for (const auto& s : rerun.suggestions) {
            QVERIFY(s.tag != QLatin1String("school uniform"));
            QVERIFY(s.tag != QStringLiteral("любимое"));
        }
        QCOMPARE(networkCalls, 0);
    }

    void uiDialogAndOrderCenterIntegration() {
        const QString home = temp_.filePath(QStringLiteral("ui_home"));
        mma::ui::MainWindow window(home, false);
        QVERIFY(window.hasOpenProfile());
        window.store()->saveScan(scan_);

        const QString modDir = smartVisionModuleDir(home);
        installOfflineSmartVisionAndWdAssets(modDir, temp_.path(), mockOrtBytes_);
        saveSmartVisionConfig(*window.store(), SmartVisionConfig{true, QStringLiteral("auto")});

        // Pre-populate one manual tag on work 1; work 2 stays untagged so Order Center Tab 5 lists it.
        WorkMetaPatch p;
        p.tagsList = QStringList{QStringLiteral("моя полка")};
        window.store()->saveWorkMeta(scan_.items[0].uid, p);
        window.refreshFromStore();

        // 1. Order Center (D13) Tab 5 exposes the WD-Tagger button for untagged works.
        auto ocDlg = window.createOrderCenterDialog();
        QVERIFY(ocDlg->wdTaggerButton() != nullptr);
        QVERIFY(ocDlg->wdTaggerButton()->isEnabled());

        // 2. WdTaggerDialog shows threshold, confidence, source, batch confirm, reject, and undo.
        const WdInferPageFn mockInfer = [](const std::vector<float>&, int, const std::function<void()>&) {
            return std::vector<float>{0.99f, 0.90f, 0.55f, 0.25f, 0.01f, 0.01f, 0.05f};
        };
        mma::ui::WdTaggerDialog dlg(*window.store(), modDir, scan_.items, mockInfer, &window);
        QVERIFY(dlg.runSuggestions());
        QCOMPARE(dlg.table()->rowCount(), 4);  // 2 works x (full color 90%, school uniform 55%)
        QVERIFY(dlg.table()->item(0, 2)->text().contains(QStringLiteral("порог 35%")));
        QVERIFY(dlg.table()->item(0, 3)->text().contains(QStringLiteral("WD-Tagger v3")));

        // Raise threshold live -> only 90% tags stay visible.
        dlg.thresholdSpin()->setValue(75.0);
        QCOMPARE(dlg.table()->rowCount(), 2);
        QVERIFY(dlg.table()->item(0, 2)->text().contains(QStringLiteral("порог 75%")));

        // Lower back to 35%, batch confirm via button, verify provenance view and Undo button!
        dlg.thresholdSpin()->setValue(35.0);
        QCOMPARE(dlg.table()->rowCount(), 4);
        dlg.acceptButton()->click();
        QVERIFY(dlg.undoButton()->isEnabled());
        QVERIFY(dlg.provenanceView()->toPlainText().contains(QStringLiteral("моя полка [Ручной тег]")));
        QVERIFY(dlg.provenanceView()->toPlainText().contains(QStringLiteral("WD-Tagger v3")));

        // Undo via button -> tags reverted, manual tag preserved.
        dlg.undoButton()->click();
        QCOMPARE(normalizeTags(window.store()->getWorkMeta(scan_.items[0].uid)->tags),
                 QStringList{QStringLiteral("моя полка")});
        QVERIFY(!dlg.undoButton()->isEnabled());

        // Batch reject via button -> bans shown in provenance view, then Undo clears bans.
        dlg.rejectButton()->click();
        QVERIFY(dlg.provenanceView()->toPlainText().contains(QStringLiteral("запреты:")));
        QVERIFY(dlg.undoButton()->isEnabled());
        dlg.undoButton()->click();
        QVERIFY(loadWdTagGovernance(*window.store(), scan_.items[0].uid).bannedTags.isEmpty());
    }
};

QTEST_MAIN(WdTaggerJ06Test)
#include "test_wd_tagger_j06.moc"
