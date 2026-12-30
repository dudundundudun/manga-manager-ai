#include "core/online.hpp"
#include "core/order_verify.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"
#include "ui/main_window.hpp"
#include "ui/order_dialog.hpp"

#include <QApplication>
#include <QDir>
#include <QImage>
#include <QSet>
#include <QTemporaryDir>
#include <QUrl>
#include <QtTest/QtTest>

#include <vector>

using namespace mma::core;
using namespace mma::ui;

namespace {

void writeColorPng(const QString& path, const QColor& color) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QImage img(24, 32, QImage::Format_RGB32);
    img.fill(color);
    QVERIFY(img.save(path, "PNG"));
}

void addChapterFolder(const QString& root, const QString& folderName, const QColor& color) {
    const QString dir = QDir(root).filePath(folderName);
    writeColorPng(QDir(dir).filePath(QStringLiteral("001.png")), color);
    writeColorPng(QDir(dir).filePath(QStringLiteral("002.png")), color.darker(115));
}

}  // namespace

class TestOrderVerifyF07 final : public QObject {
    Q_OBJECT

private slots:
    void event_date_and_jp_title_cleaning() {
        // Exact parity with Python test_order_verify.test_event_date_and_jp_title_cleaning
        const auto c86 = extractEventDate(QStringLiteral("(C86) [AquaDrop] Oyasumi Sex am2_00"));
        QCOMPARE(c86.first, QStringLiteral("2014-08"));
        QCOMPARE(c86.second, QStringLiteral("C86"));

        const auto comitia = extractEventDate(QStringLiteral("(COMITIA108) [AquaDrop] Oyasumi Sex"));
        QCOMPARE(comitia.first, QStringLiteral("2014-05"));
        QCOMPARE(comitia.second, QStringLiteral("COMITIA108"));

        const auto c104 = extractEventDate(QStringLiteral("(C104) [Circle] Title"));
        QCOMPARE(c104.first, QStringLiteral("2024-08"));
        QCOMPARE(c104.second, QStringLiteral("C104"));

        const auto c98 = extractEventDate(QStringLiteral("(C98) [Circle] Title"));
        QCOMPARE(c98.first, QStringLiteral("2020-05"));
        QCOMPARE(c98.second, QStringLiteral("C98"));

        const auto comic1 = extractEventDate(QStringLiteral("(COMIC1\u260615) [Circle] Spring Story"));
        QCOMPARE(comic1.first, QStringLiteral("2021-04"));
        QCOMPARE(comic1.second, QStringLiteral("COMIC1\u260615"));

        const auto expDate = extractEventDate(QStringLiteral("Story (2023-11-05)"));
        QCOMPARE(expDate.first, QStringLiteral("2023-11-05"));

        const QString cleaned = extractCleanJpTitle(
            QStringLiteral("(C86) [\u30a2\u30af\u30a2\u30c9\u30ed\u30c3\u30d7 (\u307f\u304b\u307f\u30df\u30ab)] "
                           "\u304a\u3084\u3059\u307f\u30bb\u30c3\u30af\u30b9 am2_00 [\u4e2d\u56fd\u7ffb\u8a33]"));
        QCOMPARE(cleaned, QStringLiteral("\u304a\u3084\u3059\u307f\u30bb\u30c3\u30af\u30b9 am2_00"));
    }

    void multisite_verify_detects_conflicts_and_prefers_official_order() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString libDir = tmp.filePath(QStringLiteral("lib"));
        const QString dbPath = tmp.filePath(QStringLiteral("state.db"));

        // Exact real-world scenario from Python test_multisite_verify_detects_conflicts_and_prefers_official_order:
        // 1) Oyasumi Sex am2_00 (C86 = 2014-08) came AFTER Oyasumi Sex (COMITIA108 = 2014-05),
        //    yet E-Hentai upload dates are REVERSED!
        // 2) Imouto to AV Miru 2 comes alphabetically before Imouto to AV Miru.
        // 3) A Soushuuhen compilation in Chinese is mixed in!
        const QString nC86 = QStringLiteral("(C86) [AquaDrop (Mikami Mika)] Oyasumi Sex am2_00 [English]");
        const QString nComitia = QStringLiteral("(COMITIA108) [AquaDrop (Mikami Mika)] Oyasumi Sex [English]");
        const QString nAv2 = QStringLiteral("[AquaDrop (Mikami Mika)] Imouto to AV Miru 2 LoveHo Date Hen [English]");
        const QString nAv1 = QStringLiteral("[AquaDrop (Mikami Mika)] Imouto to AV Miru [English]");
        const QString nComp = QStringLiteral("[AquaDrop (Mikami Mika)] Odekake Sex Soushuuhen [Chinese]");

        addChapterFolder(libDir, nC86, Qt::red);
        addChapterFolder(libDir, nComitia, Qt::blue);
        addChapterFolder(libDir, nAv2, Qt::green);
        addChapterFolder(libDir, nAv1, Qt::magenta);
        addChapterFolder(libDir, nComp, Qt::yellow);

        const ScanReport scanned = scanLibrary({libDir});
        QCOMPARE(scanned.items.size(), static_cast<std::size_t>(5));
        QHash<QString, Item> byName;
        for (const Item& it : scanned.items) {
            byName.insert(winFileName(it.path), it);
        }

        // Mock HTTP transport simulating E-Hentai (reversed upload dates), DLsite work + SRI official series
        auto mockTransport = [](const HttpRequest& req, const OnlineCancelCheck&) -> HttpResponse {
            HttpResponse resp;
            resp.statusCode = 200;
            const QString decodedUrl = QUrl::fromPercentEncoding(req.url.toUtf8());
            const QString lowerUrl = decodedUrl.toLower();

            // 1) E-Hentai search HTML
            if (lowerUrl.contains(QStringLiteral("e-hentai.org/?f_search="))) {
                if (lowerUrl.contains(QStringLiteral("am2_00"))) {
                    resp.body = "<a href=\"https://e-hentai.org/g/140002/aaaaaaaaaa/\">Oyasumi am2_00</a>";
                } else if (lowerUrl.contains(QStringLiteral("oyasumi"))) {
                    resp.body = "<a href=\"https://e-hentai.org/g/140001/bbbbbbbbbb/\">Oyasumi</a>";
                } else {
                    resp.body = "<div>No hits</div>";
                }
                return resp;
            }
            // 2) E-Hentai gdata API (REVERSED upload dates: am2_00 = 2018-01-10, original = 2019-06-20)
            if (lowerUrl.contains(QStringLiteral("api.e-hentai.org/api.php"))) {
                const QString bodyStr = QString::fromUtf8(req.body);
                if (bodyStr.contains(QStringLiteral("140002"))) {
                    resp.body =
                        "{\"gmetadata\":[{\"gid\":140002,\"token\":\"aaaaaaaaaa\","
                        "\"title\":\"(C86) [AquaDrop (Mikami Mika)] Oyasumi Sex am2_00 [English]\","
                        "\"title_jpn\":\"(C86) [\\u30a2\\u30af\\u30a2\\u30c9\\u30ed\\u30c3\\u30d7] "
                        "\\u304a\\u3084\\u3059\\u307f\\u30bb\\u30c3\\u30af\\u30b9 am2_00\","
                        "\"posted\":\"1515542400\",\"filecount\":\"24\","
                        "\"tags\":[\"group:aquadrop\",\"artist:mikami mika\",\"female:romance\"]}]}";
                } else if (bodyStr.contains(QStringLiteral("140001"))) {
                    resp.body =
                        "{\"gmetadata\":[{\"gid\":140001,\"token\":\"bbbbbbbbbb\","
                        "\"title\":\"(COMITIA108) [AquaDrop (Mikami Mika)] Oyasumi Sex [English]\","
                        "\"title_jpn\":\"(COMITIA108) [\\u30a2\\u30af\\u30a2\\u30c9\\u30ed\\u30c3\\u30d7] "
                        "\\u304a\\u3084\\u3059\\u307f\\u30bb\\u30c3\\u30af\\u30b9\","
                        "\"posted\":\"1560988800\",\"filecount\":\"28\","
                        "\"tags\":[\"group:aquadrop\",\"artist:mikami mika\"]}]}";
                } else {
                    resp.body = "{\"gmetadata\":[]}";
                }
                return resp;
            }
            // 3) Chaika Archive (empty)
            if (lowerUrl.contains(QStringLiteral("chaika.moe"))) {
                resp.body = "{\"galleries\":[]}";
                return resp;
            }
            // 4) DLsite SRI series page (must check BEFORE generic fsr search URL!)
            if (lowerUrl.contains(QStringLiteral("series_id/sri0001"))) {
                resp.body = "<div>RJ140002</div><div>RJ140001</div>";
                return resp;
            }
            // 5) DLsite search HTML
            if (lowerUrl.contains(QStringLiteral("dlsite.com/maniax/fsr/"))) {
                if (lowerUrl.contains(QStringLiteral("am2_00"))) {
                    resp.body = "<div class=\"work_name\"><a href=\"/maniax/work/=/product_id/RJ140002.html\">RJ140002</a></div>";
                } else if (decodedUrl.contains(QStringLiteral("\u304a\u3084\u3059\u307f\u30bb\u30c3\u30af\u30b9"))) {
                    resp.body = "<div class=\"work_name\"><a href=\"/maniax/work/=/product_id/RJ140001.html\">RJ140001</a></div>";
                } else {
                    resp.body = "<div>nothing</div>";
                }
                return resp;
            }
            // 6) DLsite work JSON API
            if (lowerUrl.contains(QStringLiteral("productinfo/ajax")) ||
                lowerUrl.contains(QStringLiteral("product/info/ajax")) ||
                lowerUrl.contains(QStringLiteral("api/=/product.json"))) {
                if (lowerUrl.contains(QStringLiteral("rj140002"))) {
                    resp.body =
                        "[{\"work_name\":\"\\u304a\\u3084\\u3059\\u307f\\u30bb\\u30c3\\u30af\\u30b9 am2_00\","
                        "\"maker_name\":\"\\u30a2\\u30af\\u30a2\\u30c9\\u30ed\\u30c3\\u30d7\","
                        "\"series_id\":\"SRI0001\","
                        "\"series_name\":\"\\u304a\\u3084\\u3059\\u307f\\u30bb\\u30c3\\u30af\\u30b9\","
                        "\"regist_date\":\"2014-08-20 00:00:00\",\"work_type\":\"MNG\"}]";
                } else if (lowerUrl.contains(QStringLiteral("rj140001"))) {
                    resp.body =
                        "[{\"work_name\":\"\\u304a\\u3084\\u3059\\u307f\\u30bb\\u30c3\\u30af\\u30b9\","
                        "\"maker_name\":\"\\u30a2\\u30af\\u30a2\\u30c9\\u30ed\\u30c3\\u30d7\","
                        "\"series_id\":\"SRI0001\","
                        "\"series_name\":\"\\u304a\\u3084\\u3059\\u307f\\u30bb\\u30c3\\u30af\\u30b9\","
                        "\"regist_date\":\"2014-05-10 00:00:00\",\"work_type\":\"MNG\"}]";
                } else {
                    resp.body = "[]";
                }
                return resp;
            }
            // 7) AniList (empty)
            if (lowerUrl.contains(QStringLiteral("anilist.co"))) {
                resp.body = "{\"data\":{\"Page\":{\"media\":[]}}}";
                return resp;
            }
            resp.statusCode = 404;
            return resp;
        };

        Store store(dbPath);
        OrderVerifyOptions opts;
        opts.delayMs = 0;
        opts.transport = mockTransport;
        const OrderReport report = verifyQueueOrder(scanned.items, &store, opts);

        // Must put COMITIA108 (2014-05) BEFORE C86 am2_00 (2014-08) despite E-Hentai's reversed upload dates!
        QHash<QString, int> pos;
        for (int i = 0; i < report.recommendedUids.size(); ++i) {
            pos.insert(report.recommendedUids[i], i);
        }
        const QString uComitia = byName[nComitia].uid;
        const QString uC86 = byName[nC86].uid;
        const QString uAv1 = byName[nAv1].uid;
        const QString uAv2 = byName[nAv2].uid;

        QVERIFY2(pos[uComitia] < pos[uC86], "COMITIA108 / DLsite #1 must come before C86 / DLsite #2");
        QVERIFY2(pos[uAv1] < pos[uAv2], "Imouto to AV Miru (1) must come before Part 2");

        // Must have DLsite SRI official series order AND E-Hentai upload order showing the discrepancy!
        bool hasDlSeries = false;
        bool hasEhSource = false;
        for (const SourceOrder& so : report.sourceOrders) {
            if (so.sourceId == QLatin1String("dlsite_series")) {
                hasDlSeries = true;
                QVERIFY(so.official);
                QCOMPARE(so.orderedUids, QStringList({uComitia, uC86}));
            }
            if (so.sourceId == QLatin1String("ehentai")) {
                hasEhSource = true;
                QVERIFY(!so.official);
                QCOMPARE(so.orderedUids, QStringList({uC86, uComitia}));
            }
        }
        QVERIFY2(hasDlSeries, "DLsite official SRI series order must be discovered");
        QVERIFY2(hasEhSource, "E-Hentai reversed upload order must be captured separately");

        // Must warn about: source_conflict (DLsite vs E-Hentai), mixed_series (3 families / 5 works),
        // duplicate_or_alt (Soushuuhen compilation + mixed EN/ZH languages)!
        QSet<QString> kinds;
        bool sawCompilationWarn = false;
        bool sawLangWarn = false;
        for (const OrderWarning& w : report.warnings) {
            kinds.insert(w.kind);
            if (w.title.contains(QStringLiteral("Soushuuhen"))) sawCompilationWarn = true;
            if (w.title.contains(QStringLiteral("языки"))) sawLangWarn = true;
        }
        QVERIFY(kinds.contains(QStringLiteral("source_conflict")));
        QVERIFY(kinds.contains(QStringLiteral("duplicate_or_alt")));
        QVERIFY(kinds.contains(QStringLiteral("mixed_series")));
        QVERIFY(sawCompilationWarn);
        QVERIFY(sawLangWarn);
        QVERIFY(!report.conflictUids().isEmpty());
        QVERIFY(report.conflictUids().contains(uComitia));
        QVERIFY(report.conflictUids().contains(uC86));

        // Must also save builder_order_audit into SQLite for MCP/AI inspection
        const auto savedAudit = store.get(QStringLiteral("builder_order_audit"));
        QVERIFY(savedAudit.has_value() && savedAudit->isObject());
        const auto* warnVal = savedAudit->asObject().find(QStringLiteral("warnings"));
        QVERIFY(warnVal != nullptr && warnVal->isArray() && warnVal->asArray().size() >= 3);

        // Also test date_mismatch (>=180 days between two official sources) directly via analyzeOrderEvidence
        QMap<QString, ItemEvidence> mismatchEv;
        ItemEvidence ev1 = buildLocalEvidence(byName[nComitia]);
        SourceFinding dlLate;
        dlLate.sourceId = QStringLiteral("dlsite");
        dlLate.sourceLabel = sourceMetaForId(dlLate.sourceId).label;
        dlLate.date = QStringLiteral("2016-09-01");
        ev1.findings.insert(dlLate.sourceId, dlLate);
        mismatchEv.insert(ev1.uid, ev1);
        const OrderReport mismatchRep = analyzeOrderEvidence({byName[nComitia], byName[nC86]}, mismatchEv);
        bool sawDateMismatch = false;
        for (const OrderWarning& w : mismatchRep.warnings) {
            if (w.kind == QLatin1String("date_mismatch")) sawDateMismatch = true;
        }
        QVERIFY2(sawDateMismatch, "Official date difference >= 180 days must raise date_mismatch warning");
    }

    void order_verify_dialog_sources_warnings_and_explicit_user_apply_only() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString homeDir = tmp.filePath(QStringLiteral("home"));
        const QString libDir = tmp.filePath(QStringLiteral("lib"));

        const QString nC86 = QStringLiteral("(C86) [AquaDrop] Oyasumi Sex am2_00 [EN]");
        const QString nComitia = QStringLiteral("(COMITIA108) [AquaDrop] Oyasumi Sex [EN]");
        const QString nComp = QStringLiteral("[AquaDrop] Oyasumi Sex Soushuuhen [ZH]");
        addChapterFolder(libDir, nC86, Qt::red);
        addChapterFolder(libDir, nComitia, Qt::blue);
        addChapterFolder(libDir, nComp, Qt::yellow);

        MainWindow w(homeDir, /*preview=*/false);
        w.show();
        QApplication::processEvents();
        AppConfig cfg = w.config();
        cfg.sources = {libDir};
        w.applyConfig(cfg, true);
        QVERIFY(w.waitForTasks(15000));
        QCOMPARE(w.items().size(), static_cast<std::size_t>(3));

        QHash<QString, Item> byName;
        for (const Item& it : w.items()) {
            byName.insert(winFileName(it.path), it);
        }
        // Deliberately load queue in WRONG order: C86 first, COMITIA108 second, Compilation third
        const std::vector<Item> wrongInitial = {byName[nC86], byName[nComitia], byName[nComp]};
        w.sendToBuilder(wrongInitial, QStringLiteral("Oyasumi"), QStringLiteral("AquaDrop"), true);
        QCOMPARE(w.builderView()->queuedItems().front().uid, byName[nC86].uid);

        // Build synthetic report with conflict between DLsite official (COMITIA108 -> C86) and E-Hentai (C86 -> COMITIA108)
        QMap<QString, ItemEvidence> evMap;
        ItemEvidence eCom = buildLocalEvidence(byName[nComitia]);
        eCom.seriesName = QStringLiteral("Oyasumi Sex");
        eCom.findings.insert(QStringLiteral("dlsite_series"),
                             SourceFinding{QStringLiteral("dlsite_series"), sourceMetaForId(QStringLiteral("dlsite_series")).label,
                                           QStringLiteral("2014-05-10"), 1, QStringLiteral("Oyasumi Sex"), nComitia});
        eCom.findings.insert(QStringLiteral("ehentai"),
                             SourceFinding{QStringLiteral("ehentai"), sourceMetaForId(QStringLiteral("ehentai")).label,
                                           QStringLiteral("2019-06-20"), 0, {}, nComitia});
        evMap.insert(eCom.uid, eCom);

        ItemEvidence eC86 = buildLocalEvidence(byName[nC86]);
        eC86.seriesName = QStringLiteral("Oyasumi Sex");
        eC86.findings.insert(QStringLiteral("dlsite_series"),
                             SourceFinding{QStringLiteral("dlsite_series"), sourceMetaForId(QStringLiteral("dlsite_series")).label,
                                           QStringLiteral("2014-08-20"), 2, QStringLiteral("Oyasumi Sex"), nC86});
        eC86.findings.insert(QStringLiteral("ehentai"),
                             SourceFinding{QStringLiteral("ehentai"), sourceMetaForId(QStringLiteral("ehentai")).label,
                                           QStringLiteral("2018-01-10"), 0, {}, nC86});
        evMap.insert(eC86.uid, eC86);

        evMap.insert(byName[nComp].uid, buildLocalEvidence(byName[nComp]));

        const OrderReport report = analyzeOrderEvidence(wrongInitial, evMap, {QStringLiteral("DLsite"), QStringLiteral("E-Hentai")});

        // 1) Open dialog, inspect warnings & source selector, then REJECT -> Builder queue MUST stay untouched!
        auto dlg1 = w.createOrderVerifyDialog(/*autoStart=*/false);
        QVERIFY(dlg1 != nullptr);
        dlg1->populateReport(report);
        dlg1->show();
        QApplication::processEvents();

        QVERIFY(dlg1->warnCard()->isVisible());
        QVERIFY(dlg1->warnList()->count() >= 2);
        QCOMPARE(dlg1->table()->rowCount(), 3);
        // Default consensus puts COMITIA108 first
        QCOMPARE(dlg1->table()->item(0, 0)->data(Qt::UserRole).toString(), byName[nComitia].uid);

        // Selecting warning row highlights affected rows
        dlg1->warnList()->setCurrentRow(0);
        QApplication::processEvents();
        QVERIFY(!dlg1->table()->selectedItems().isEmpty());

        // Switching sourceCombo to E-Hentai switches preview order to C86 first!
        const int ehIdx = dlg1->sourceCombo()->findData(QStringLiteral("ehentai"));
        QVERIFY(ehIdx >= 0);
        dlg1->sourceCombo()->setCurrentIndex(ehIdx);
        QApplication::processEvents();
        QCOMPARE(dlg1->table()->item(0, 0)->data(Qt::UserRole).toString(), byName[nC86].uid);

        // Closing/rejecting dialog MUST NOT touch Builder queue!
        dlg1->reject();
        QCOMPARE(dlg1->outcome().action, OrderDialogOutcome::Action::None);
        QCOMPARE(w.builderView()->queuedItems().front().uid, byName[nC86].uid);

        // 2) Explicit apply of consensus order reorders Builder queue ONLY after user clicks Apply!
        auto dlg2 = w.createOrderVerifyDialog(/*autoStart=*/false);
        dlg2->populateReport(report);
        dlg2->applyCurrentOrder();
        QCOMPARE(dlg2->outcome().action, OrderDialogOutcome::Action::ApplyOrder);
        QCOMPARE(dlg2->outcome().items.front().uid, byName[nComitia].uid);

        QVERIFY(w.applyOrderVerifyOutcome(dlg2->outcome()));
        QCOMPARE(w.builderView()->queuedItems().front().uid, byName[nComitia].uid);

        // Undo toast restores previous user queue order
        QVERIFY(w.toastBar()->isVisible());
        w.toastBar()->undoButton()->click();
        QCOMPARE(w.builderView()->queuedItems().front().uid, byName[nC86].uid);

        // 3) 1-click AI handoff buttons emit exact AiVerify outcomes (Codex / Antigravity / Unsloth)
        auto dlgCodex = w.createOrderVerifyDialog(/*autoStart=*/false);
        dlgCodex->populateReport(report);
        dlgCodex->aiCodexButton()->click();
        QCOMPARE(dlgCodex->outcome().action, OrderDialogOutcome::Action::AiVerify);
        QCOMPARE(dlgCodex->outcome().provider, QStringLiteral("codex_cli"));
        QVERIFY(dlgCodex->outcome().autoRun);

        auto dlgAgy = w.createOrderVerifyDialog(/*autoStart=*/false);
        dlgAgy->populateReport(report);
        dlgAgy->aiAgyButton()->click();
        QCOMPARE(dlgAgy->outcome().action, OrderDialogOutcome::Action::AiVerify);
        QCOMPARE(dlgAgy->outcome().provider, QStringLiteral("agy_cli"));
        QVERIFY(dlgAgy->outcome().autoRun);

        auto dlgUnsloth = w.createOrderVerifyDialog(/*autoStart=*/false);
        dlgUnsloth->populateReport(report);
        dlgUnsloth->aiUnslothButton()->click();
        QCOMPARE(dlgUnsloth->outcome().action, OrderDialogOutcome::Action::AiVerify);
        QCOMPARE(dlgUnsloth->outcome().provider, QStringLiteral("unsloth"));
        QVERIFY(dlgUnsloth->outcome().autoRun);
    }
};

QTEST_MAIN(TestOrderVerifyF07)
#include "test_order_verify_f07.moc"
