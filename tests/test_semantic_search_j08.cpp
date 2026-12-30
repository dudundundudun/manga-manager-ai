#include "core/online.hpp"
#include "core/scanner.hpp"
#include "core/search.hpp"
#include "core/search_index.hpp"
#include "core/semantic_search.hpp"
#include "core/smart_vision.hpp"
#include "core/storage.hpp"
#include "core/tag_synonyms.hpp"
#include "core/win_paths.hpp"
#include "core/zip_writer.hpp"
#include "ui/library_view.hpp"
#include "ui/main_window.hpp"
#include "ui/settings_dialog.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QTemporaryDir>
#include <QtTest>

using namespace mma::core;

namespace {

QByteArray readBytes(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return f.readAll();
}

void writeSimpleWork(const QString& folder, int pageCount) {
    QVERIFY(QDir().mkpath(folder));
    QImage img(48, 64, QImage::Format_RGB32);
    img.fill(Qt::gray);
    for (int i = 1; i <= pageCount; ++i) {
        QVERIFY(img.save(winJoinPath(folder, QStringLiteral("%1.png").arg(i, 2, 10, QLatin1Char('0')))));
    }
}

void installSmartVisionAndQwen3Assets(const QString& moduleDir,
                                      const QString& tempDir,
                                      const QByteArray& mockOrtBytes,
                                      const QByteArray& onnxBytes = "QWEN3_EMBEDDING_06B_V1") {
    const QString zipPath = winJoinPath(tempDir, QStringLiteral("sv_j08_%1.zip").arg(mma::diag::newId()));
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
            {QStringLiteral("sha256"), sha256BytesHex(mockOrtBytes)},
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

    const QString modelDir = qwen3EmbeddingModelDir(moduleDir);
    QVERIFY(QDir().mkpath(modelDir));
    QFile onnx(winJoinPath(modelDir, QStringLiteral("model.onnx")));
    QVERIFY(onnx.open(QIODevice::WriteOnly | QIODevice::Truncate));
    onnx.write(onnxBytes);
    onnx.close();

    QFile tok(winJoinPath(modelDir, QStringLiteral("tokenizer.json")));
    QVERIFY(tok.open(QIODevice::WriteOnly | QIODevice::Truncate));
    tok.write(R"({"version":"1.0","model":{"type":"BPE"}})");
    tok.close();
}

// Deterministic offline Russian/English semantic embedder mapping themes onto a 4D concept space:
// [0]=school/warm/friendship, [1]=rain/autumn, [2]=magic/spells, [3]=horror/dark/cellar.
std::vector<float> mockRussianSemanticEmbed(const QString& text, bool isQuery, int* callCounter = nullptr) {
    if (callCounter) ++(*callCounter);
    if (isQuery) {
        Q_ASSERT(text.startsWith(QStringLiteral("Instruct:")));
    }
    const QString low = text.toLower();
    float school = 0.0f;
    float rain = 0.0f;
    float magic = 0.0f;
    float horror = 0.0f;

    if (low.contains(QStringLiteral("школ")) || low.contains(QStringLiteral("school")) ||
        low.contains(QStringLiteral("уютн")) || low.contains(QStringLiteral("тёпл")) ||
        low.contains(QStringLiteral("дружб")) || low.contains(QStringLiteral("warm"))) {
        school += 1.0f;
    }
    if (low.contains(QStringLiteral("дожд")) || low.contains(QStringLiteral("ливн")) ||
        low.contains(QStringLiteral("rain")) || low.contains(QStringLiteral("осенн"))) {
        rain += 1.0f;
    }
    if (low.contains(QStringLiteral("маги")) || low.contains(QStringLiteral("заклинан")) ||
        low.contains(QStringLiteral("magic"))) {
        magic += 1.0f;
    }
    if (low.contains(QStringLiteral("хоррор")) || low.contains(QStringLiteral("ужас")) ||
        low.contains(QStringLiteral("horror")) || low.contains(QStringLiteral("мрачн")) ||
        low.contains(QStringLiteral("подземел"))) {
        horror += 1.0f;
    }
    if (school == 0.0f && rain == 0.0f && magic == 0.0f && horror == 0.0f) {
        return {0.01f, 0.01f, 0.01f, 0.01f};
    }
    return {school, rain, magic, horror};
}

}  // namespace

class SemanticSearchJ08Test : public QObject {
    Q_OBJECT
    QTemporaryDir temp_;
    QByteArray mockOrtBytes_;
    ScanReport scan_;
    QString uidRainRu_;
    QString uidRainEn_;
    QString uidHorrorRu_;
    QString uidMagicRu_;

private slots:
    void initTestCase() {
        QVERIFY(temp_.isValid());
        const QString mockDllPath = QString::fromUtf8(MMA_MOCK_ORT_DLL);
        QVERIFY2(QFileInfo::exists(mockDllPath), qPrintable(mockDllPath));
        mockOrtBytes_ = readBytes(mockDllPath);
        QVERIFY(mockOrtBytes_.size() > 1024);

        const QString libRoot = normalizeWinPath(temp_.filePath(QStringLiteral("SemLib")));
        writeSimpleWork(winJoinPath(libRoot, QStringLiteral("[Aki] Rain Bell [RU]")), 32);
        writeSimpleWork(winJoinPath(libRoot, QStringLiteral("[Aki] Rain Bell [EN]")), 30);
        writeSimpleWork(winJoinPath(libRoot, QStringLiteral("[Kuro] Dark Cellar [RU]")), 12);
        writeSimpleWork(winJoinPath(libRoot, QStringLiteral("[Sora] Autumn Spells [RU]")), 42);

        scan_ = scanLibrary({libRoot});
        QCOMPARE(scan_.items.size(), std::size_t{4});
        for (const Item& it : scan_.items) {
            if (it.path.contains(QStringLiteral("Rain Bell [RU]"))) uidRainRu_ = it.uid;
            else if (it.path.contains(QStringLiteral("Rain Bell [EN]"))) uidRainEn_ = it.uid;
            else if (it.path.contains(QStringLiteral("Dark Cellar"))) uidHorrorRu_ = it.uid;
            else if (it.path.contains(QStringLiteral("Autumn Spells"))) uidMagicRu_ = it.uid;
        }
        QVERIFY(!uidRainRu_.isEmpty() && !uidRainEn_.isEmpty() && !uidHorrorRu_.isEmpty() && !uidMagicRu_.isEmpty());
    }

    void populateRichMeta(Store& store) {
        WorkMetaPatch p1;
        p1.note = QStringLiteral("Тёплая история про школу, осенний ливень и дружбу");
        p1.tagsList = QStringList{QStringLiteral("school uniform"), QStringLiteral("full color")};
        store.saveWorkMeta(uidRainRu_, p1);

        WorkMetaPatch p2;
        p2.note = QStringLiteral("Warm school story in autumn rain");
        p2.tagsList = QStringList{QStringLiteral("school uniform"), QStringLiteral("full color")};
        store.saveWorkMeta(uidRainEn_, p2);

        WorkMetaPatch p3;
        p3.note = QStringLiteral("Мрачный хоррор в старом подземелье");
        p3.tagsList = QStringList{QStringLiteral("horror"), QStringLiteral("monochrome")};
        store.saveWorkMeta(uidHorrorRu_, p3);

        WorkMetaPatch p4;
        p4.note = QStringLiteral("Школьная магия, заклинания и тёплый дождь");
        p4.tagsList = QStringList{QStringLiteral("magic"), QStringLiteral("full color")};
        store.saveWorkMeta(uidMagicRu_, p4);
    }

    void optInVersioningIncrementalUpdateAndIndependentDeletion() {
        const QString home = temp_.filePath(QStringLiteral("ver_home"));
        const QString dbPath = winJoinPath(home, QStringLiteral("manga_manager_ai.db"));
        const QString modDir = smartVisionModuleDir(home);
        const QString idxPath = semanticIndexPathForProfile(home);

        int netCalls = 0;
        ScopedHttpTransport noNet([&](const HttpRequest&, const OnlineCancelCheck&) {
            ++netCalls;
            return HttpResponse{500, {}, QStringLiteral("No network"), false, false};
        });

        Store store(dbPath);
        store.saveScan(scan_);
        populateRichMeta(store);

        // 1. Strictly opt-in by default; regular FTS5 / linear search works independently.
        QVERIFY(!loadSemanticSearchConfig(store).enabled);
        QVERIFY(!checkQwen3EmbeddingAvailability(modDir).ready);
        SearchIndex fts(store);
        const auto allMeta = store.allWorkMeta();
        fts.rebuild(scan_.items, &allMeta);

        // 2. Document text includes descriptions, tags, AND C11 Russian synonyms.
        const auto metaRu = store.getWorkMeta(uidRainRu_);
        QVERIFY(metaRu.has_value());
        Item rainRuItem;
        for (const Item& it : scan_.items) if (it.uid == uidRainRu_) rainRuItem = it;
        const QString docText = buildSemanticDocumentText(rainRuItem, &(*metaRu));
        QVERIFY(docText.contains(QStringLiteral("Тёплая история про школу")));
        QVERIFY(docText.contains(QStringLiteral("full color")));
        QVERIFY(docText.contains(QStringLiteral("цветная")));  // C11 Russian synonym expansion

        // 3. Install J05 + Qwen3-Embedding-0.6B offline assets, build versioned index.
        installSmartVisionAndQwen3Assets(modDir, temp_.path(), mockOrtBytes_);
        saveSmartVisionConfig(store, SmartVisionConfig{true, QStringLiteral("auto")});
        saveSemanticSearchConfig(store, SemanticSearchConfig{true, 0.20, 100});

        int embedCalls = 0;
        const TextEmbedFn embed = [&](const QString& txt, bool q, const std::function<void()>&) {
            return mockRussianSemanticEmbed(txt, q, &embedCalls);
        };
        const auto st1 = buildOrUpdateSemanticIndex(store, modDir, idxPath, scan_.items, store.allWorkMeta(),
                                                    nullptr, false, {}, embed);
        QVERIFY2(st1.ok, qPrintable(st1.error));
        QCOMPARE(st1.indexedNew, 4);
        QCOMPARE(embedCalls, 4);

        const auto info1 = inspectSemanticIndex(idxPath, checkQwen3EmbeddingAvailability(modDir).modelFingerprint);
        QVERIFY(info1.exists && info1.valid && !info1.needsRebuild);
        QCOMPARE(info1.indexVersion, kSemanticIndexFormatVersion);
        QCOMPARE(info1.modelId, QString::fromLatin1(kSemanticModelId));
        QCOMPARE(info1.synonymVersion, QString::fromUtf8(kTagSynonymsVersion));
        QCOMPARE(info1.indexedCount, 4);
        QCOMPARE(info1.dimension, 4);

        // 4. Incremental update: modify note on 1 work -> ONLY 1 work recomputed, 3 reused!
        embedCalls = 0;
        WorkMetaPatch upd;
        upd.note = QStringLiteral("Мрачный хоррор и страшное подземелье (обновлено)");
        store.saveWorkMeta(uidHorrorRu_, upd);
        const auto st2 = buildOrUpdateSemanticIndex(store, modDir, idxPath, scan_.items, store.allWorkMeta(),
                                                    nullptr, false, {}, embed);
        QVERIFY(st2.ok);
        QCOMPARE(st2.recomputedStale, 1);
        QCOMPARE(st2.reusedCached, 3);
        QCOMPARE(embedCalls, 1);

        // 5. Model weight upgrade changes modelFingerprint -> inspect flags needsRebuild & rebuild updates all 4.
        {
            QFile onnx(winJoinPath(qwen3EmbeddingModelDir(modDir), QStringLiteral("model.onnx")));
            QVERIFY(onnx.open(QIODevice::WriteOnly | QIODevice::Truncate));
            onnx.write("QWEN3_EMBEDDING_06B_V2_UPGRADED");
            onnx.close();
        }
        const QString newFp = checkQwen3EmbeddingAvailability(modDir).modelFingerprint;
        QVERIFY(inspectSemanticIndex(idxPath, newFp).needsRebuild);
        embedCalls = 0;
        const auto st3 = buildOrUpdateSemanticIndex(store, modDir, idxPath, scan_.items, store.allWorkMeta(),
                                                    nullptr, false, {}, embed);
        QVERIFY(st3.ok);
        QVERIFY(st3.rebuiltFromScratch);
        QCOMPARE(st3.indexedNew, 4);
        QCOMPARE(embedCalls, 4);

        // 6. Delete ONLY semantic index -> refuses arbitrary paths; deletes semantic DB cleanly while main DB & FTS5 stay intact!
        QString badErr;
        QVERIFY(!deleteSemanticIndex(dbPath, &badErr));
        QVERIFY(QFileInfo::exists(dbPath));

        QString delErr;
        QVERIFY2(deleteSemanticIndex(idxPath, &delErr), qPrintable(delErr));
        QVERIFY(!QFileInfo::exists(idxPath));
        QVERIFY(!inspectSemanticIndex(idxPath).exists);
        // Main DB, work_meta, and FTS5 regular search are completely untouched!
        QCOMPARE(store.items().size(), std::size_t{4});
        QVERIFY(store.getWorkMeta(uidRainRu_).has_value());
        SearchFilter regularFlt;
        regularFlt.query = QStringLiteral("цветная");
        const auto freshMeta = store.allWorkMeta();
        const auto ftsRes = fts.search(scan_.items, regularFlt, &freshMeta);
        QCOMPARE(ftsRes.items.size(), std::size_t{3});
        QCOMPARE(netCalls, 0);
    }

    void naturalRussianPhraseRespectsFiltersAndRegularSearchIsIndependent() {
        const QString home = temp_.filePath(QStringLiteral("filter_home"));
        const QString dbPath = winJoinPath(home, QStringLiteral("manga_manager_ai.db"));
        const QString modDir = smartVisionModuleDir(home);
        const QString idxPath = semanticIndexPathForProfile(home);
        installSmartVisionAndQwen3Assets(modDir, temp_.path(), mockOrtBytes_);

        Store store(dbPath);
        store.saveScan(scan_);
        populateRichMeta(store);
        saveSmartVisionConfig(store, SmartVisionConfig{true, QStringLiteral("auto")});
        saveSemanticSearchConfig(store, SemanticSearchConfig{true, 0.30, 50});

        const TextEmbedFn embed = [](const QString& txt, bool q, const std::function<void()>&) {
            return mockRussianSemanticEmbed(txt, q);
        };
        const auto allMeta = store.allWorkMeta();
        QVERIFY(buildOrUpdateSemanticIndex(store, modDir, idxPath, scan_.items, allMeta, nullptr, false, {}, embed).ok);

        // 1. Natural Russian phrase with no literal title substring match finds school+rain works, excludes horror.
        SearchFilter f1;
        f1.query = QStringLiteral("уютная школьная история под дождём");
        const auto r1 = semanticSearchWorks(store, modDir, idxPath, scan_.items, f1, &allMeta, nullptr, nullptr, nullptr, {}, embed);
        QVERIFY2(r1.ok && r1.usedSemantic, qPrintable(r1.error));
        QCOMPARE(r1.hits.size(), std::size_t{3});  // Rain RU, Rain EN, Autumn Spells RU (horror excluded!)
        for (const auto& h : r1.hits) {
            QVERIFY(h.item.uid != uidHorrorRu_);
        }

        // 2. Language filter RU excludes EN edition while keeping RU works ranked by semantic similarity.
        SearchFilter f2 = f1;
        f2.lang = QStringLiteral("RU");
        const auto r2 = semanticSearchWorks(store, modDir, idxPath, scan_.items, f2, &allMeta, nullptr, nullptr, nullptr, {}, embed);
        QVERIFY(r2.ok);
        QCOMPARE(r2.hits.size(), std::size_t{2});
        QCOMPARE(r2.hits[0].item.uid, uidRainRu_);
        QCOMPARE(r2.hits[1].item.uid, uidMagicRu_);

        // 3. Page count filter + inline operators strictly respected alongside natural Russian phrase!
        SearchFilter f3;
        f3.query = QStringLiteral("уютная школьная история под дождём язык:RU стр>=35 -хоррор");
        const auto r3 = semanticSearchWorks(store, modDir, idxPath, scan_.items, f3, &allMeta, nullptr, nullptr, nullptr, {}, embed);
        QVERIFY(r3.ok && r3.usedSemantic);
        QCOMPARE(r3.hits.size(), std::size_t{1});
        QCOMPARE(r3.hits[0].item.uid, uidMagicRu_);

        // 4. Disabling semantic search blocks semanticSearchWorks, while regular filterAndSort stays 100% independent!
        saveSemanticSearchConfig(store, SemanticSearchConfig{false, 0.30, 50});
        const auto blocked = semanticSearchWorks(store, modDir, idxPath, scan_.items, f1, &allMeta, nullptr, nullptr, nullptr, {}, embed);
        QVERIFY(!blocked.ok);

        SearchFilter reg;
        reg.query = QStringLiteral("подземелье");
        const auto regHits = filterAndSort(scan_.items, reg, &allMeta);
        QCOMPARE(regHits.size(), std::size_t{1});
        QCOMPARE(regHits[0].uid, uidHorrorRu_);
    }

    void uiLibraryToggleAndSettingsIndexManagement() {
        const QString home = temp_.filePath(QStringLiteral("ui_sem_home"));
        mma::ui::MainWindow window(home, false);
        QVERIFY(window.hasOpenProfile());
        window.store()->saveScan(scan_);
        populateRichMeta(*window.store());

        const QString modDir = smartVisionModuleDir(home);
        const QString idxPath = semanticIndexPathForProfile(home);
        installSmartVisionAndQwen3Assets(modDir, temp_.path(), mockOrtBytes_);
        saveSmartVisionConfig(*window.store(), SmartVisionConfig{true, QStringLiteral("auto")});
        saveSemanticSearchConfig(*window.store(), SemanticSearchConfig{true, 0.30, 50});

        const TextEmbedFn embed = [](const QString& txt, bool q, const std::function<void()>&) {
            return mockRussianSemanticEmbed(txt, q);
        };
        window.setSemanticEmbedFnForTests(embed);
        window.refreshFromStore();

        const auto idxStats = window.buildSemanticIndex(false);
        QVERIFY2(idxStats.ok, qPrintable(idxStats.error));
        QCOMPARE(idxStats.indexedNew, 4);

        auto* lv = window.libraryView();
        QVERIFY(lv != nullptr);
        QVERIFY(lv->semanticToggleButton() != nullptr);
        QVERIFY(!lv->isSemanticSearchEnabled());  // Default OFF (opt-in!)

        // Regular search works with toggle OFF.
        lv->searchEdit()->setText(QStringLiteral("подземелье"));
        QCOMPARE(lv->visibleItems().size(), std::size_t{1});
        QCOMPARE(lv->visibleItems()[0].uid, uidHorrorRu_);

        // Enable semantic toggle + RU filter + natural Russian phrase -> finds RU school+rain works only!
        lv->setSemanticSearchEnabled(true);
        const int ruIdx = lv->langCombo()->findData(QStringLiteral("RU"));
        QVERIFY(ruIdx >= 0);
        lv->langCombo()->setCurrentIndex(ruIdx);
        lv->searchEdit()->setText(QStringLiteral("уютная школьная история под дождём"));
        QCOMPARE(lv->visibleItems().size(), std::size_t{2});
        QCOMPARE(lv->visibleItems()[0].uid, uidRainRu_);
        QCOMPARE(lv->visibleItems()[1].uid, uidMagicRu_);

        // SettingsDialog shows versioned index status inside «Для опытных» (G12 preserved) & deletes index independently.
        {
            auto dlg = window.createSettingsDialog();
            QVERIFY(!dlg->advancedAiToggle()->isChecked());
            QVERIFY(dlg->advancedAiContainer()->isHidden());
            QVERIFY(dlg->semanticSearchEnabledCheck()->isChecked());
            QVERIFY(dlg->semanticIndexStatusLabel()->text().contains(QStringLiteral("Qwen3-Embedding-0.6B")));
            QVERIFY(dlg->deleteSemanticIndexButton()->isEnabled());

            QString err;
            QVERIFY2(dlg->deleteSemanticIndex(&err), qPrintable(err));
            QVERIFY(!QFileInfo::exists(idxPath));
            QVERIFY(!dlg->deleteSemanticIndexButton()->isEnabled());
        }

        // After deleting semantic index, regular search still works cleanly!
        lv->setSemanticSearchEnabled(false);
        lv->langCombo()->setCurrentIndex(0);
        lv->searchEdit()->setText(QStringLiteral("цветная"));
        QCOMPARE(lv->visibleItems().size(), std::size_t{3});
    }
};

QTEST_MAIN(SemanticSearchJ08Test)
#include "test_semantic_search_j08.moc"
