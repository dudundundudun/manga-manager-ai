#include "core/local_ai.hpp"
#include "core/miko_client.hpp"
#include "core/page_translate.hpp"
#include "core/scanner.hpp"
#include "core/smart_vision.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"
#include "core/zip_writer.hpp"
#include "ui/page_translate_dialog.hpp"
#include "ui/viewer.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QMenu>
#include <QPainter>
#include <QTemporaryDir>
#include <QtTest>

#include <algorithm>
#include <array>

using namespace mma::core;

namespace {

QByteArray readAllFile(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return f.readAll();
}

void installJ05AndFullPageModels(const QString& moduleDir,
                                 const QString& tempDir,
                                 const QByteArray& mockOrtBytes) {
    const QString zipPath = winJoinPath(tempDir, QStringLiteral("sv_j09_%1.zip").arg(mma::diag::newId()));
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

    const QString ctdDir = comicTextDetectorModelDir(moduleDir);
    QVERIFY(QDir().mkpath(ctdDir));
    QFile ctd(winJoinPath(ctdDir, QStringLiteral("model.onnx")));
    QVERIFY(ctd.open(QIODevice::WriteOnly | QIODevice::Truncate));
    ctd.write("COMIC_TEXT_DETECTOR_ONNX_FIXTURE");
    ctd.close();

    const QString ocrDir = mangaOcrModelDir(moduleDir);
    QVERIFY(QDir().mkpath(ocrDir));
    QFile ocrModel(winJoinPath(ocrDir, QStringLiteral("model.onnx")));
    QVERIFY(ocrModel.open(QIODevice::WriteOnly | QIODevice::Truncate));
    ocrModel.write("MANGA_OCR_ONNX_FIXTURE");
    ocrModel.close();

    QFile vocab(winJoinPath(ocrDir, QStringLiteral("vocab.txt")));
    QVERIFY(vocab.open(QIODevice::WriteOnly | QIODevice::Truncate));
    vocab.write("[PAD]\n[UNK]\n雨\n空\n海\n");
    vocab.close();
}

QImage makeFourBubblePage(int w = 800, int h = 1100) {
    QImage img(w, h, QImage::Format_RGB32);
    img.fill(QColor(215, 225, 240));
    QPainter p(&img);
    p.fillRect(20, 20, w - 40, h - 40, QColor(180, 195, 215));
    // Distinctive colored fills inside 4 bubble zones so mock OCR can identify each crop cleanly.
    p.fillRect(520, 60, 200, 180, QColor(240, 230, 200));   // Top-Right (RTL #1)
    p.fillRect(80, 85, 200, 180, QColor(200, 240, 210));    // Top-Left (RTL #2)
    p.fillRect(500, 560, 200, 180, QColor(240, 200, 230));  // Bottom-Right (RTL #3)
    p.fillRect(90, 590, 200, 180, QColor(200, 215, 245));   // Bottom-Left (RTL #4)
    return img;
}

}  // namespace

class PageTranslateJ09Test : public QObject {
    Q_OBJECT
    QTemporaryDir temp_;
    QByteArray mockOrtBytes_;
    ScanReport scan_;
    QString pagePath_;
    QString originalFileSha_;

private slots:
    void initTestCase() {
        QVERIFY(temp_.isValid());
        const QString mockDllPath = QString::fromUtf8(MMA_MOCK_ORT_DLL);
        QVERIFY2(QFileInfo::exists(mockDllPath), qPrintable(mockDllPath));
        mockOrtBytes_ = readAllFile(mockDllPath);
        QVERIFY(mockOrtBytes_.size() > 1024);

        const QString libRoot = normalizeWinPath(temp_.filePath(QStringLiteral("PageLib")));
        const QString ch = winJoinPath(libRoot, QStringLiteral("[Test] Speech Bubbles 01"));
        QVERIFY(QDir().mkpath(ch));
        pagePath_ = winJoinPath(ch, QStringLiteral("01.png"));
        QVERIFY(makeFourBubblePage().save(pagePath_));
        originalFileSha_ = sha256FileHex(pagePath_);

        scan_ = scanLibrary({libRoot});
        QCOMPARE(scan_.items.size(), std::size_t{1});
    }

    void mikoFirstWhenSupportedAndFallbackWhenMikoLacksBubbleApi() {
        const QString home = temp_.filePath(QStringLiteral("miko_home"));
        const QString modDir = smartVisionModuleDir(home);
        installJ05AndFullPageModels(modDir, temp_.path(), mockOrtBytes_);

        Store store(winJoinPath(home, QStringLiteral("index.db")));
        store.saveScan(scan_);
        saveSmartVisionConfig(store, SmartVisionConfig{true, QStringLiteral("auto")});

        // --- Case A: Miko supports interactive page bubbles -> MUST use Miko first! ---
        int mikoBubbleCalls = 0;
        int localCalls = 0;
        LocalPagePipelineFns localFns;
        localFns.detectBubbles = [&](const QImage&, const std::function<void()>&) {
            ++localCalls;
            return std::vector<QRect>{QRect(520, 60, 200, 180)};
        };
        localFns.ocrBubble = [&](const QImage&, const QString&, const std::function<void()>&) {
            ++localCalls;
            return QStringLiteral("ローカル");
        };
        localFns.translateText = [&](const QString& txt, const QString&, int, int, const std::function<void()>&) {
            ++localCalls;
            return QStringLiteral("Локально: %1").arg(txt);
        };

        {
            ScopedLocalHttpTransport mikoMock([&](const LoopbackHttpRequest& req) -> LoopbackHttpResponse {
                if (req.method == QLatin1String("GET") && req.path == QLatin1String("/health")) {
                    const JsonObject health{
                        {QStringLiteral("runtime"), QStringLiteral("rust")},
                        {QStringLiteral("status"), QStringLiteral("ready")},
                        {QStringLiteral("version"), QStringLiteral("8.1.0")},
                        {QStringLiteral("engines_ready"), true},
                        {QStringLiteral("folder_job"), JsonObject{{QStringLiteral("status"), QStringLiteral("idle")}}},
                        {QStringLiteral("translation_profile"), QStringLiteral("local")},
                        {QStringLiteral("supported_target_langs"), JsonArray{QStringLiteral("en"), QStringLiteral("ru"), QStringLiteral("romaji")}},
                        {QStringLiteral("ocr_capabilities"), JsonObject{{QStringLiteral("page_bubbles"), true}}},
                        {QStringLiteral("inpaint_backend"), QStringLiteral("local")},
                        {QStringLiteral("page_bubbles_v1"), true},
                    };
                    return {200, dumpJsonUtf8(health), false, {}};
                }
                if (req.method == QLatin1String("POST") && req.path == QLatin1String("/translate_page_bubbles")) {
                    ++mikoBubbleCalls;
                    const JsonObject resp{
                        {QStringLiteral("bubbles"), JsonArray{
                            JsonObject{{QStringLiteral("x"), 80}, {QStringLiteral("y"), 85},
                                       {QStringLiteral("w"), 200}, {QStringLiteral("h"), 180},
                                       {QStringLiteral("ocr_text"), QStringLiteral("二番目")},
                                       {QStringLiteral("translated_text"), QStringLiteral("Вторая реплика")}},
                            JsonObject{{QStringLiteral("x"), 520}, {QStringLiteral("y"), 60},
                                       {QStringLiteral("w"), 200}, {QStringLiteral("h"), 180},
                                       {QStringLiteral("ocr_text"), QStringLiteral("一番目")},
                                       {QStringLiteral("translated_text"), QStringLiteral("Первая реплика")}},
                        }},
                    };
                    return {200, dumpJsonUtf8(resp), false, {}};
                }
                return {404, {}, false, {}};
            });

            const auto assess = assessFullPagePipeline(modDir, loadSmartVisionConfig(store), quint16(8000));
            QVERIFY(assess.mikoAvailable);
            QVERIFY(assess.mikoFullPageBubblesSupported);
            QCOMPARE(assess.recommendedBackend, QStringLiteral("miko"));

            FullPageTranslateOptions opts;
            opts.mikoPort = 8000;
            opts.rightToLeft = true;
            const auto res = translatePageFull(store, modDir, scan_.items.front(), 0, opts, localFns);
            QVERIFY2(res.ok, qPrintable(res.error));
            QCOMPARE(res.backendUsed, QStringLiteral("Miko"));
            QCOMPARE(mikoBubbleCalls, 1);
            QCOMPARE(localCalls, 0);
            QCOMPARE(res.bubbles.size(), std::size_t{2});
            // RTL ordering puts right bubble (#1) before left bubble (#2).
            QCOMPARE(res.bubbles[0].order, 1);
            QCOMPARE(res.bubbles[0].translatedText, QStringLiteral("Первая реплика"));
            QCOMPARE(res.bubbles[1].order, 2);
            QCOMPARE(res.bubbles[1].translatedText, QStringLiteral("Вторая реплика"));
        }

        // --- Case B: Miko 8.0.0 lacks page_bubbles_v1 -> transparently falls back to local pipeline! ---
        {
            ScopedLocalHttpTransport miko80Mock([&](const LoopbackHttpRequest& req) -> LoopbackHttpResponse {
                if (req.method == QLatin1String("GET") && req.path == QLatin1String("/health")) {
                    const JsonObject health{
                        {QStringLiteral("runtime"), QStringLiteral("rust")},
                        {QStringLiteral("status"), QStringLiteral("ready")},
                        {QStringLiteral("version"), QStringLiteral("8.0.0")},
                        {QStringLiteral("engines_ready"), true},
                        {QStringLiteral("folder_job"), JsonObject{{QStringLiteral("status"), QStringLiteral("idle")}}},
                        {QStringLiteral("translation_profile"), QStringLiteral("default")},
                        {QStringLiteral("supported_target_langs"), JsonArray{QStringLiteral("en"), QStringLiteral("ru"), QStringLiteral("romaji")}},
                        {QStringLiteral("ocr_capabilities"), JsonObject{}},
                        {QStringLiteral("inpaint_backend"), QStringLiteral("local")},
                    };
                    return {200, dumpJsonUtf8(health), false, {}};
                }
                return {404, {}, false, {}};
            });

            const auto assess = assessFullPagePipeline(modDir, loadSmartVisionConfig(store), quint16(8000));
            QVERIFY(assess.mikoAvailable);
            QVERIFY(!assess.mikoFullPageBubblesSupported);
            QVERIFY(assess.comicTextDetectorReady);
            QVERIFY(assess.mangaOcrReady);

            FullPageTranslateOptions opts;
            opts.mikoPort = 8000;
            opts.forceRefresh = true;
            opts.modelFingerprint = QStringLiteral("local-fallback-test");
            const auto res = translatePageFull(store, modDir, scan_.items.front(), 0, opts, localFns);
            QVERIFY2(res.ok, qPrintable(res.error));
            QCOMPARE(res.backendUsed, QStringLiteral("local_pipeline"));
            QVERIFY(localCalls >= 3);
            QVERIFY(res.notes.join(QLatin1Char(' ')).contains(QStringLiteral("Miko 8.0.0")));
        }
    }

    void readingOrderOcrCorrectionInBubbleBoundsAndOriginalUnchanged() {
        const QString home = temp_.filePath(QStringLiteral("local_home"));
        const QString modDir = smartVisionModuleDir(home);
        installJ05AndFullPageModels(modDir, temp_.path(), mockOrtBytes_);

        Store store(winJoinPath(home, QStringLiteral("index.db")));
        store.saveScan(scan_);
        saveSmartVisionConfig(store, SmartVisionConfig{true, QStringLiteral("auto")});

        // 1. Verify BOTH RTL (manga) and LTR reading orders on 4 bubbles in scrambled input order.
        const std::vector<QRect> scrambled = {
            QRect(90, 590, 200, 180),   // Bottom-Left
            QRect(80, 85, 200, 180),    // Top-Left
            QRect(500, 560, 200, 180),  // Bottom-Right
            QRect(520, 60, 200, 180),   // Top-Right
        };
        std::vector<PageSpeechBubble> raw;
        for (const QRect& r : scrambled) {
            PageSpeechBubble b;
            b.box = r;
            raw.push_back(b);
        }
        const auto rtl = sortBubblesInReadingOrder(raw, true);
        QCOMPARE(rtl[0].box, QRect(520, 60, 200, 180));
        QCOMPARE(rtl[1].box, QRect(80, 85, 200, 180));
        QCOMPARE(rtl[2].box, QRect(500, 560, 200, 180));
        QCOMPARE(rtl[3].box, QRect(90, 590, 200, 180));
        for (int i = 0; i < 4; ++i) QCOMPARE(rtl[static_cast<std::size_t>(i)].order, i + 1);

        const auto ltr = sortBubblesInReadingOrder(raw, false);
        QCOMPARE(ltr[0].box, QRect(80, 85, 200, 180));
        QCOMPARE(ltr[1].box, QRect(520, 60, 200, 180));
        QCOMPARE(ltr[2].box, QRect(90, 590, 200, 180));
        QCOMPARE(ltr[3].box, QRect(500, 560, 200, 180));

        // 2. Run full local pipeline, then correct OCR on bubble #2 and re-translate ONLY bubble #2.
        int translateCalls = 0;
        LocalPagePipelineFns fns;
        fns.detectBubbles = [&](const QImage&, const std::function<void()>&) { return scrambled; };
        fns.ocrBubble = [](const QImage& crop, const QString&, const std::function<void()>&) {
            const QColor c = crop.pixelColor(10, 10);
            if (c.red() > 230 && c.green() > 220) return QStringLiteral("おはよう");
            if (c.green() > 230) return QStringLiteral("誤認識テキスト");
            if (c.red() > 230 && c.blue() > 220) return QStringLiteral("雨だね");
            return QStringLiteral("行こう");
        };
        fns.translateText = [&](const QString& txt, const QString&, int, int, const std::function<void()>&) {
            ++translateCalls;
            if (txt == QStringLiteral("おはよう")) return QStringLiteral("Доброе утро!");
            if (txt == QStringLiteral("誤認識テキスト")) return QStringLiteral("Ошибочный OCR");
            if (txt == QStringLiteral("正しいセリフ")) return QStringLiteral("Исправленная реплика!");
            if (txt == QStringLiteral("雨だね")) return QStringLiteral("Пошёл дождь.");
            return QStringLiteral("Пойдём вместе.");
        };

        FullPageTranslateOptions opts;
        opts.rightToLeft = true;
        auto res = translatePageFull(store, modDir, scan_.items.front(), 0, opts, fns);
        QVERIFY2(res.ok, qPrintable(res.error));
        QCOMPARE(res.bubbles.size(), std::size_t{4});
        QCOMPARE(translateCalls, 4);
        QCOMPARE(res.bubbles[0].translatedText, QStringLiteral("Доброе утро!"));
        QCOMPARE(res.bubbles[1].translatedText, QStringLiteral("Ошибочный OCR"));

        // Edit OCR on bubble #2 -> ONLY 1 re-translation call, boxes & order intact!
        translateCalls = 0;
        QString editErr;
        QVERIFY2(editBubbleOcrAndRetranslate(store, scan_.items.front(), 0, opts, res, 1,
                                             QStringLiteral("正しいセリフ"), fns, {}, &editErr),
                 qPrintable(editErr));
        QCOMPARE(translateCalls, 1);
        QVERIFY(res.bubbles[1].ocrEditedByUser);
        QCOMPARE(res.bubbles[1].translatedText, QStringLiteral("Исправленная реплика!"));
        QCOMPARE(res.bubbles[0].translatedText, QStringLiteral("Доброе утро!"));
        QCOMPARE(res.bubbles[1].order, 2);

        // Second call hits SQLite cache and preserves the user's OCR correction!
        const auto cached = translatePageFull(store, modDir, scan_.items.front(), 0, opts, fns);
        QVERIFY(cached.ok && cached.cached);
        QCOMPARE(cached.bubbles[1].translatedText, QStringLiteral("Исправленная реплика!"));
        QVERIFY(cached.bubbles[1].ocrEditedByUser);

        // 3. Render overlay: verify ZERO pixels modified outside bubble rects, and text rendered inside each bubble!
        const QImage origImg(pagePath_);
        QVERIFY(!origImg.isNull());
        const QImage overlaid = renderTranslatedPageOverlay(origImg, cached.bubbles, false);
        QCOMPARE(overlaid.size(), origImg.size());

        std::array<int, 4> changedInside{0, 0, 0, 0};
        int changedOutside = 0;
        for (int y = 0; y < origImg.height(); ++y) {
            const auto* origRow = reinterpret_cast<const QRgb*>(origImg.constScanLine(y));
            const auto* overRow = reinterpret_cast<const QRgb*>(overlaid.constScanLine(y));
            for (int x = 0; x < origImg.width(); ++x) {
                if (origRow[x] == overRow[x]) continue;
                int insideIdx = -1;
                for (int bi = 0; bi < 4; ++bi) {
                    if (cached.bubbles[static_cast<std::size_t>(bi)].box.contains(x, y)) {
                        insideIdx = bi;
                        break;
                    }
                }
                if (insideIdx >= 0) {
                    ++changedInside[static_cast<std::size_t>(insideIdx)];
                } else {
                    ++changedOutside;
                }
            }
        }
        QCOMPARE(changedOutside, 0);
        for (int bi = 0; bi < 4; ++bi) {
            QVERIFY(changedInside[static_cast<std::size_t>(bi)] > 100);
        }
        // Original image file on disk untouched!
        QCOMPARE(sha256FileHex(pagePath_), originalFileSha_);
    }

    void uiDialogViewerMenuAndLocalMeasurements() {
        const QString home = temp_.filePath(QStringLiteral("ui_j09_home"));
        const QString modDir = smartVisionModuleDir(home);
        installJ05AndFullPageModels(modDir, temp_.path(), mockOrtBytes_);

        Store store(winJoinPath(home, QStringLiteral("index.db")));
        store.saveScan(scan_);
        saveSmartVisionConfig(store, SmartVisionConfig{true, QStringLiteral("auto")});

        // 1. PageViewer menu exposes «Перевести страницу целиком…» while preserving Key_T for J03.
        {
            mma::ui::PageViewer viewer(scan_.items.front(), &store, 0);
            bool foundFullAction = false;
            for (QAction* act : viewer.findChildren<QAction*>()) {
                if (act->text().contains(QStringLiteral("Перевести страницу целиком"))) {
                    foundFullAction = true;
                    QVERIFY(act->isEnabled());
                }
            }
            QVERIFY(foundFullAction);
        }

        // 2. PageTranslateDialog runs full translation, displays ordered bubbles, supports OCR edit & overlay update.
        LocalPagePipelineFns fns;
        fns.detectBubbles = [](const QImage&, const std::function<void()>&) {
            return std::vector<QRect>{QRect(520, 60, 200, 180), QRect(80, 85, 200, 180)};
        };
        fns.ocrBubble = [](const QImage&, const QString&, const std::function<void()>&) {
            return QStringLiteral("テスト");
        };
        fns.translateText = [](const QString& txt, const QString&, int, int, const std::function<void()>&) {
            return txt == QStringLiteral("修正済み") ? QStringLiteral("Исправлено в UI")
                                                      : QStringLiteral("Тестовый перевод");
        };

        mma::ui::PageTranslateDialog dlg(store, modDir, scan_.items.front(), 0, {}, fns);
        QVERIFY(dlg.runFullTranslation());
        QCOMPARE(dlg.bubblesList()->count(), 2);
        QVERIFY(!dlg.renderedOverlayImage().isNull());
        dlg.bubblesList()->setCurrentRow(0);
        dlg.ocrEdit()->setPlainText(QStringLiteral("修正済み"));
        dlg.retranslateBubbleButton()->click();
        QCOMPARE(dlg.translationView()->toPlainText(), QStringLiteral("Исправлено в UI"));

        // 3. Measure real local stage timings on a 1200x1800 PNG page with 8 speech bubbles (5 runs median).
        QImage hiRes = makeFourBubblePage(1200, 1800);
        const QString hiPath = temp_.filePath(QStringLiteral("bench_1200x1800.png"));
        QVERIFY(hiRes.save(hiPath));
        const QByteArray hiBytes = readAllFile(hiPath);

        std::vector<PageSpeechBubble> eightBubbles;
        for (int i = 0; i < 8; ++i) {
            PageSpeechBubble b;
            b.box = QRect(80 + (i % 2) * 580, 70 + (i / 2) * 410, 440, 260);
            b.translatedText = QStringLiteral("Реплика #%1: длинная русская фраза для проверки автоподбора кегля.")
                                   .arg(i + 1);
            eightBubbles.push_back(b);
        }

        std::array<double, 5> decMs{}, sortMs{}, renderMs{};
        for (int r = 0; r < 5; ++r) {
            QElapsedTimer t;
            t.start();
            const auto d = decodeImageBytes(hiBytes, 4096);
            decMs[static_cast<std::size_t>(r)] = static_cast<double>(t.nsecsElapsed()) / 1e6;
            QVERIFY(d.ok);

            t.restart();
            const auto ordered = sortBubblesInReadingOrder(eightBubbles, true);
            sortMs[static_cast<std::size_t>(r)] = static_cast<double>(t.nsecsElapsed()) / 1e6;

            t.restart();
            const QImage ov = renderTranslatedPageOverlay(d.image, ordered, true);
            renderMs[static_cast<std::size_t>(r)] = static_cast<double>(t.nsecsElapsed()) / 1e6;
            QCOMPARE(ov.size(), QSize(1200, 1800));
        }
        std::sort(decMs.begin(), decMs.end());
        std::sort(sortMs.begin(), sortMs.end());
        std::sort(renderMs.begin(), renderMs.end());
        qInfo().noquote() << QStringLiteral(
                                 "J09_BENCH_1200x1800_MEDIAN_MS decode=%1 sort8=%2 render8=%3")
                                 .arg(decMs[2], 0, 'f', 2)
                                 .arg(sortMs[2], 0, 'f', 3)
                                 .arg(renderMs[2], 0, 'f', 2);
    }
};

QTEST_MAIN(PageTranslateJ09Test)
#include "test_page_translate_j09.moc"
