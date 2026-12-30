#include "core/online.hpp"
#include "core/scanner.hpp"
#include "core/smart_vision.hpp"
#include "core/storage.hpp"
#include "core/style_search.hpp"
#include "core/win_paths.hpp"
#include "core/zip_writer.hpp"
#include "ui/library_view.hpp"
#include "ui/main_window.hpp"
#include "ui/style_search_dialog.hpp"

#include <QApplication>
#include <QBuffer>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QMenu>
#include <QPainter>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

#include <cmath>

using namespace mma::core;

namespace {

QByteArray readAll(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return f.readAll();
}

// Draw distinct non-flat manga-style artwork per (workKind, pageIndex) so C10 dHash/pHash
// separates genuinely different works while recognizing recompressed editions of the same work.
QImage drawMangaPage(int workKind, int pageIdx) {
    QImage img(256, 360, QImage::Format_RGB32);
    // Cover (page 0) and back cover (page 5) get an unmistakable bright-red marker for internal-page sampling check.
    if (pageIdx == 0 || pageIdx == 5) {
        img.fill(QColor(250, 10, 10));
        QPainter p(&img);
        p.fillRect(30, 40, 196, 60, QColor(240, 240, 240));
        p.fillRect(40, 140, 176, 150, QColor(20, 20, 40));
        return img;
    }

    // Distinct corner tint encodes style family for deterministic SigLIP 2 mock embeddings,
    // while completely different geometric panel layouts differentiate works in C10 dHash/pHash.
    const QColor styleBg = (workKind == 0) ? QColor(220, 235, 250)  // QueryWork family
                         : (workKind == 1) ? QColor(210, 230, 245)  // CloseStyleWork
                         : (workKind == 2) ? QColor(140, 220, 160)  // MediumStyleWork
                                           : QColor(40, 50, 210);   // FarStyleWork
    img.fill(styleBg);

    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing, false);
    if (workKind == 0) {
        // Horizontal manga panels + left diagonal hatch + bottom-right circle
        p.fillRect(16, 20 + pageIdx * 12, 224, 90, QColor(25, 30, 45));
        p.fillRect(24, 150, 100, 170, QColor(80, 95, 130));
        p.setBrush(QColor(245, 245, 255));
        p.drawEllipse(140, 170 + pageIdx * 10, 85, 85);
    } else if (workKind == 1) {
        // Vertical split + checkerboard top-right + bold bottom bar
        p.fillRect(140, 16, 100, 320, QColor(30, 40, 50));
        for (int r = 0; r < 6; ++r) {
            p.fillRect(16 + (r % 2) * 50, 20 + r * 48, 44, 34, QColor(60, 70, 90));
        }
        p.fillRect(16, 300 - pageIdx * 8, 220, 42, QColor(15, 20, 30));
    } else if (workKind == 2) {
        // Concentric rings + bottom-left triangle
        p.setPen(QPen(QColor(20, 55, 30), 14));
        p.drawEllipse(36, 36 + pageIdx * 8, 184, 184);
        p.drawEllipse(76, 76 + pageIdx * 8, 104, 104);
        p.fillRect(20, 260, 140, 80, QColor(15, 45, 20));
    } else {
        // Thick diagonal bands + stark white inner block (keeps corner tint pixel (0,0) intact)
        p.fillRect(16, 16, 112, 160, QColor(245, 245, 250));
        p.setPen(QPen(QColor(250, 220, 40), 22));
        for (int i = 0; i < 6; ++i) {
            p.drawLine(12, 180 + i * 32, 244, 40 + i * 32 + pageIdx * 6);
        }
    }
    return img;
}

void writeWorkFolder(const QString& dirPath, int workKind, int pageCount = 6) {
    QVERIFY(QDir().mkpath(dirPath));
    for (int i = 0; i < pageCount; ++i) {
        const QImage img = drawMangaPage(workKind, i);
        QVERIFY(img.save(winJoinPath(dirPath, QStringLiteral("%1.png").arg(i + 1, 2, 10, QLatin1Char('0')))));
    }
}

void writeRecompressedCbz(const QString& cbzPath, int workKind, int pageCount = 6) {
    StoredZipWriter writer(cbzPath);
    for (int i = 0; i < pageCount; ++i) {
        const QImage img = drawMangaPage(workKind, i);
        QByteArray jpegBytes;
        QBuffer buf(&jpegBytes);
        QVERIFY(buf.open(QIODevice::WriteOnly));
        QVERIFY(img.save(&buf, "JPEG", 78));
        writer.addBytes(QStringLiteral("%1.jpg").arg(i + 1, 2, 10, QLatin1Char('0')), jpegBytes);
    }
    writer.finish();
}

void installSmartVisionAndSiglipAssets(const QString& moduleDir,
                                       const QString& tempDir,
                                       const QByteArray& mockOrtBytes,
                                       const QByteArray& onnxBytes = "SIGLIP2_LOCAL_TEST_V1") {
    const QString zipPath = winJoinPath(tempDir, QStringLiteral("sv_j07_%1.zip").arg(mma::diag::newId()));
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

    const QString modelDir = siglip2ModelDir(moduleDir);
    QVERIFY(QDir().mkpath(modelDir));
    QFile onnx(winJoinPath(modelDir, QStringLiteral("vision_model.onnx")));
    QVERIFY(onnx.open(QIODevice::WriteOnly | QIODevice::Truncate));
    onnx.write(onnxBytes);
    onnx.close();
}

// Deterministic offline mock SigLIP 2 embedder reading corner background pixel from RGB CHW [-1, 1] tensor.
std::vector<float> mockSiglipEmbed(const std::vector<float>& rgbChw, int side, int* callCounter, bool* sawRedCover) {
    if (callCounter) ++(*callCounter);
    const std::size_t plane = static_cast<std::size_t>(side) * static_cast<std::size_t>(side);
    // Top-left pixel (0, 0) in CHW [-1, 1] -> convert back to [0..255]
    const float r = (rgbChw[0U * plane + 0U] + 1.0f) * 127.5f;
    const float g = (rgbChw[1U * plane + 0U] + 1.0f) * 127.5f;
    const float b = (rgbChw[2U * plane + 0U] + 1.0f) * 127.5f;

    if (r > 235.0f && g < 30.0f && b < 30.0f) {
        if (sawRedCover) *sawRedCover = true;
        return {0.0f, 0.0f, 1.0f};
    }
    if (r > 215.0f && b > 246.0f) return {1.00f, 0.00f, 0.0f};  // QueryWork (kind 0)
    if (r > 200.0f && b > 238.0f) return {0.97f, 0.24f, 0.0f};  // CloseStyleWork (kind 1) ~97%
    if (g > 200.0f && b < 180.0f) return {0.65f, 0.76f, 0.0f};  // MediumStyleWork (kind 2) ~65%
    return {0.10f, 0.995f, 0.0f};                               // FarStyleWork (kind 3) ~10%
}

}  // namespace

class StyleSearchJ07Test : public QObject {
    Q_OBJECT
    QTemporaryDir temp_;
    QByteArray mockOrtBytes_;

private slots:
    void initTestCase() {
        QVERIFY(temp_.isValid());
        const QString mockDllPath = QString::fromUtf8(MMA_MOCK_ORT_DLL);
        QVERIFY2(QFileInfo::exists(mockDllPath), qPrintable(mockDllPath));
        mockOrtBytes_ = readAll(mockDllPath);
        QVERIFY(mockOrtBytes_.size() > 1024);
    }

    void internalPageIndexingPreprocessAndStaleRecomputation() {
        const QString libRoot = normalizeWinPath(temp_.filePath(QStringLiteral("StaleLib")));
        const QString workDir = winJoinPath(libRoot, QStringLiteral("[Artist A] Sample Style 01"));
        writeWorkFolder(workDir, 0, 6);

        const QString home = temp_.filePath(QStringLiteral("stale_home"));
        const QString dbPath = winJoinPath(home, QStringLiteral("index.db"));
        const QString modDir = smartVisionModuleDir(home);
        installSmartVisionAndSiglipAssets(modDir, temp_.path(), mockOrtBytes_);

        int networkCalls = 0;
        ScopedHttpTransport noNet([&](const HttpRequest&, const OnlineCancelCheck&) {
            ++networkCalls;
            return HttpResponse{500, {}, QStringLiteral("No network allowed"), false, false};
        });

        // Verify SigLIP 2 3x384x384 RGB CHW [-1, 1] preprocessing.
        QImage sampleImg(64, 64, QImage::Format_RGB32);
        sampleImg.fill(QColor(255, 128, 0));
        const std::vector<float> tensor = preprocessSiglip2Image(sampleImg, kSiglip2InputSize);
        const std::size_t plane = std::size_t{384U * 384U};
        QCOMPARE(tensor.size(), 3U * plane);
        QVERIFY(std::abs(tensor[0U * plane] - 1.0f) < 0.01f);
        QVERIFY(std::abs(tensor[1U * plane] - 0.0f) < 0.02f);
        QVERIFY(std::abs(tensor[2U * plane] + 1.0f) < 0.01f);

        auto scan1 = scanLibrary({libRoot});
        QCOMPARE(scan1.items.size(), std::size_t{1});

        int embedCalls = 0;
        bool sawRedCover = false;
        const SiglipEmbedPageFn embed = [&](const std::vector<float>& t, int s, const std::function<void()>&) {
            return mockSiglipEmbed(t, s, &embedCalls, &sawRedCover);
        };

        // 1. Initial indexing: samples ONLY internal pages (indices 1..4), NEVER red covers (0 or 5)!
        {
            Store store(dbPath);
            store.saveScan(scan1);
            saveSmartVisionConfig(store, SmartVisionConfig{true, QStringLiteral("auto")});
            QString err;
            const auto stats = indexSiglip2Features(store, modDir, scan1.items, {}, {}, embed, &err);
            QVERIFY2(err.isEmpty(), qPrintable(err));
            QCOMPARE(stats.indexedNew, 1);
            QCOMPARE(stats.recomputedStale, 0);
            QCOMPARE(stats.reusedCached, 0);
            QVERIFY(!sawRedCover);
            QCOMPARE(embedCalls, 4);

            const auto feat = loadStyleFeature(store, scan1.items.front().uid);
            QVERIFY(feat.has_value());
            QCOMPARE(feat->sampledPages, (QList<int>{1, 2, 3, 4}));
        }

        // 2. Reopen SQLite with unchanged work: 100% cache hit, zero embed calls!
        embedCalls = 0;
        {
            Store reopened(dbPath);
            QString err;
            const auto stats = indexSiglip2Features(reopened, modDir, scan1.items, {}, {}, embed, &err);
            QVERIFY2(err.isEmpty(), qPrintable(err));
            QCOMPARE(stats.reusedCached, 1);
            QCOMPARE(stats.recomputedStale, 0);
            QCOMPARE(embedCalls, 0);
        }

        // 3. Mutate an internal page on disk and rescan with previous snapshot (same UID, new digest) -> stale recomputed!
        QImage mutated = drawMangaPage(2, 2);
        QVERIFY(mutated.save(winJoinPath(workDir, QStringLiteral("03.png"))));
        ScanOptions rescanOpts;
        rescanOpts.previous = scan1.items;
        const auto scan2 = scanLibrary({libRoot}, rescanOpts);
        QCOMPARE(scan2.items.front().uid, scan1.items.front().uid);
        QVERIFY(scan2.items.front().digest != scan1.items.front().digest);
        {
            Store reopened(dbPath);
            reopened.saveScan(scan2);
            QString err;
            const auto stats = indexSiglip2Features(reopened, modDir, scan2.items, {}, {}, embed, &err);
            QVERIFY2(err.isEmpty(), qPrintable(err));
            QCOMPARE(stats.recomputedStale, 1);
            QCOMPARE(stats.reusedCached, 0);
            QCOMPARE(embedCalls, 4);
        }

        // 4. Upgrade SigLIP 2 ONNX model weights (model fingerprint changes) -> stale feature recomputed!
        embedCalls = 0;
        {
            QFile onnx(winJoinPath(siglip2ModelDir(modDir), QStringLiteral("vision_model.onnx")));
            QVERIFY(onnx.open(QIODevice::WriteOnly | QIODevice::Truncate));
            onnx.write("SIGLIP2_LOCAL_TEST_V2_UPDATED_WEIGHTS");
            onnx.close();

            Store reopened(dbPath);
            QString err;
            const auto stats = indexSiglip2Features(reopened, modDir, scan2.items, {}, {}, embed, &err);
            QVERIFY2(err.isEmpty(), qPrintable(err));
            QCOMPARE(stats.recomputedStale, 1);
            QCOMPARE(stats.reusedCached, 0);
            QCOMPARE(embedCalls, 4);
        }
        QCOMPARE(networkCalls, 0);
    }

    void rankedResultsExcludeCopiesAndContextMenuDialogShowsThumbnails() {
        const QString libRoot = normalizeWinPath(temp_.filePath(QStringLiteral("RankLib")));
        writeWorkFolder(winJoinPath(libRoot, QStringLiteral("[Alpha] Query Work RU")), 0, 6);
        writeWorkFolder(winJoinPath(libRoot, QStringLiteral("[Alpha] Query Work Exact Copy")), 0, 6);
        writeRecompressedCbz(winJoinPath(libRoot, QStringLiteral("[Alpha] Query Work EN Edition.cbz")), 0, 6);
        writeWorkFolder(winJoinPath(libRoot, QStringLiteral("[Beta] Close Style Story")), 1, 6);
        writeWorkFolder(winJoinPath(libRoot, QStringLiteral("[Gamma] Medium Style Story")), 2, 6);
        writeWorkFolder(winJoinPath(libRoot, QStringLiteral("[Delta] Far Style Story")), 3, 6);

        const auto scan = scanLibrary({libRoot});
        QCOMPARE(scan.items.size(), std::size_t{6});

        Item queryItem;
        for (const Item& it : scan.items) {
            if (it.path.contains(QStringLiteral("Query Work RU"))) {
                queryItem = it;
                break;
            }
        }
        QVERIFY(!queryItem.uid.isEmpty());

        const QString home = temp_.filePath(QStringLiteral("rank_ui_home"));
        mma::ui::MainWindow window(home, false);
        QVERIFY(window.hasOpenProfile());
        window.store()->saveScan(scan);

        const QString modDir = smartVisionModuleDir(home);
        installSmartVisionAndSiglipAssets(modDir, temp_.path(), mockOrtBytes_);
        saveSmartVisionConfig(*window.store(), SmartVisionConfig{true, QStringLiteral("auto")});
        window.refreshFromStore();

        const SiglipEmbedPageFn embed = [](const std::vector<float>& t, int s, const std::function<void()>&) {
            return mockSiglipEmbed(t, s, nullptr, nullptr);
        };

        // 1. Core search: excludes self + exact copy + recompressed EN CBZ edition copy; ranks remaining 3 works!
        const auto searchRes = findSimilarStyleWorks(*window.store(), modDir, queryItem, scan.items, {}, {}, embed);
        QVERIFY2(searchRes.ok, qPrintable(searchRes.error));
        QCOMPARE(searchRes.excludedCopiesCount, 2);
        QCOMPARE(searchRes.hits.size(), std::size_t{3});
        QVERIFY(searchRes.hits[0].item.path.contains(QStringLiteral("Close Style Story")));
        QVERIFY(searchRes.hits[1].item.path.contains(QStringLiteral("Medium Style Story")));
        QVERIFY(searchRes.hits[2].item.path.contains(QStringLiteral("Far Style Story")));
        QVERIFY(searchRes.hits[0].similarity > searchRes.hits[1].similarity);
        QVERIFY(searchRes.hits[1].similarity > searchRes.hits[2].similarity);

        // 2. Context menu exposes «Найти похожую рисовку…» inside «Ещё» (keeping D11 7-8 top-level actions intact).
        auto* lv = window.libraryView();
        QVERIFY(lv != nullptr);
        auto menu = lv->buildCardContextMenu({queryItem});
        QVERIFY(menu != nullptr);
        int topLevel = 0;
        QAction* similarAction = nullptr;
        for (QAction* act : menu->actions()) {
            if (act->isSeparator()) continue;
            ++topLevel;
            if (act->menu() && act->text() == QStringLiteral("Ещё")) {
                for (QAction* sub : act->menu()->actions()) {
                    if (sub->text().contains(QStringLiteral("Найти похожую рисовку"))) {
                        similarAction = sub;
                    }
                }
            }
        }
        QVERIFY2(topLevel >= 7 && topLevel <= 8, qPrintable(QString::number(topLevel)));
        QVERIFY(similarAction != nullptr);
        QVERIFY(similarAction->isEnabled());
        QSignalSpy spy(lv, &mma::ui::LibraryView::requestFindSimilarStyle);
        bool openedFromMenu = false;
        QTimer::singleShot(0, &window, [&]() {
            for (QWidget* w : QApplication::topLevelWidgets()) {
                if (auto* d = qobject_cast<QDialog*>(w);
                    d && d->windowTitle().startsWith(QStringLiteral("Похожая рисовка"))) {
                    openedFromMenu = true;
                    d->reject();
                    break;
                }
            }
        });
        similarAction->trigger();
        QCOMPARE(spy.count(), 1);
        QVERIFY(openedFromMenu);

        // 3. StyleSearchDialog displays ranked results with non-null thumbnails and excludes copies.
        mma::ui::StyleSearchDialog dlg(*window.store(), modDir, queryItem, scan.items, embed, &window);
        QVERIFY(dlg.runSearch());
        QCOMPARE(dlg.resultsList()->count(), 3);
        QVERIFY(dlg.statusLabel()->text().contains(QStringLiteral("исключено копий: 2")));
        for (int i = 0; i < 3; ++i) {
            const auto* row = dlg.resultsList()->item(i);
            QVERIFY(row != nullptr);
            QVERIFY(!row->icon().isNull());
            QVERIFY(!row->icon().pixmap(64, 64).isNull());
            QVERIFY(row->text().contains(QStringLiteral("Сходство рисовки:")));
        }
        QVERIFY(dlg.resultsList()->item(0)->text().contains(QStringLiteral("Close Style Story")));
        QVERIFY(dlg.resultsList()->item(1)->text().contains(QStringLiteral("Medium Style Story")));
        QVERIFY(dlg.resultsList()->item(2)->text().contains(QStringLiteral("Far Style Story")));
        QVERIFY(dlg.openButton()->isEnabled());
    }
};

QTEST_MAIN(StyleSearchJ07Test)
#include "test_style_search_j07.moc"
