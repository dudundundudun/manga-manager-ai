#include "core/authors.hpp"
#include "core/diagnostics.hpp"
#include "core/online.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"
#include "ui/main_window.hpp"
#include "ui/online_dialog.hpp"

#include <QColor>
#include <QDir>
#include <QImage>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <atomic>

using namespace mma;

namespace {

void addWork(const QString& root, const QString& name, const QColor& color) {
    const QString dir = core::winJoinPath(root, name);
    QDir().mkpath(dir);
    QImage img(40, 56, QImage::Format_RGB32);
    img.fill(color);
    QVERIFY(img.save(core::winJoinPath(dir, QStringLiteral("01.png")), "PNG"));
}

}  // namespace

class TestOnlineLibraryF06 final : public QObject {
    Q_OBJECT

private slots:
    void batch_identify_saves_author_meta_snaps_existing_and_protects_manual_decisions() {
        // Mirrors test_online.OnlineCoreTest.test_batch_identify_saves_author_and_meta
        // AND test_author_merge_and_identify::test_online_identify_snaps_to_existing_author_and_flags_conflict
        // AND batch_fetch_tags preserving existing author + merging user tags!
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = core::winJoinPath(tmp.path(), QStringLiteral("lib"));
        const QString dbPath = core::winJoinPath(tmp.path(), QStringLiteral("profile\\manager.db"));
        QDir().mkpath(lib);
        QDir().mkpath(core::winParentPath(dbPath));

        addWork(lib, QStringLiteral("[Lithium no Kojin Circle (Lithium)] Existing Chapter"), Qt::red);
        addWork(lib, QStringLiteral("_The day Tanaka-kun _ Side Story CH 1-4 [English MTL]"), Qt::blue);
        addWork(lib, QStringLiteral("[Wrong Magazine] Real Manga"), Qt::green);
        addWork(lib, QStringLiteral("1"), Qt::gray);
        addWork(lib, QStringLiteral("Manually Edited Story"), Qt::yellow);

        const auto scan = core::scanLibrary({lib});
        core::Store store(dbPath);
        store.saveScan(scan);
        const auto items = store.items();
        const auto existingMap = core::buildAuthorDisplayMap(items);

        core::Item unassigned, wrongAuth, bareNum, manualItem;
        for (const auto& it : items) {
            if (it.path.contains(QStringLiteral("Tanaka-kun"))) unassigned = it;
            else if (it.author == QLatin1String("Wrong Magazine")) wrongAuth = it;
            else if (core::winFileName(it.path) == QLatin1String("1")) bareNum = it;
            else if (it.title == QLatin1String("Manually Edited Story")) manualItem = it;
        }
        QVERIFY(core::cleanLookupQuery(unassigned).contains(QStringLiteral("Tanaka-kun")));
        QVERIFY(core::cleanLookupQuery(bareNum).isEmpty() || core::cleanLookupQuery(bareNum) == QLatin1String("1"));

        // Put an explicit manual decision on manualItem — batchIdentify MUST NOT overwrite it!
        core::JsonObject manFields;
        manFields.insert(QStringLiteral("title"), core::JsonValue(manualItem.title));
        manFields.insert(QStringLiteral("author"), core::JsonValue(QStringLiteral("My Manual Author")));
        core::JsonObject manEdit;
        manEdit.insert(QStringLiteral("digest"), core::JsonValue(manualItem.digest));
        manEdit.insert(QStringLiteral("fields"), core::JsonValue(std::move(manFields)));
        store.decide(QStringLiteral("edit"), manualItem.uid, core::JsonValue(std::move(manEdit)), manualItem.path);
        store.saveWorkMeta(wrongAuth.uid, core::WorkMetaPatch{.tags = QStringLiteral("моя метка")});

        core::BatchIdentifyOptions opts;
        opts.delayMs = 0;
        opts.existingAuthorMap = existingMap;
        opts.itemFinderOverride = [&](const core::Item& it) -> std::optional<core::OnlineHit> {
            if (it.uid == unassigned.uid) {
                core::OnlineHit h;
                h.source = QStringLiteral("E-Hentai");
                h.title = QStringLiteral("Tanaka-kun");
                h.titleJp = QStringLiteral("田中くん");
                h.author = QStringLiteral("Lithium");
                h.date = QStringLiteral("2025-11-01");
                h.url = QStringLiteral("https://e-hentai.org/g/1/abc/");
                h.tags = {QStringLiteral("school")};
                return h;
            }
            if (it.uid == wrongAuth.uid) {
                core::OnlineHit h;
                h.source = QStringLiteral("E-Hentai");
                h.title = QStringLiteral("Real Manga");
                h.titleJp = QStringLiteral("本物漫画");
                h.author = QStringLiteral("ANIM");
                h.tags = {QStringLiteral("elf"), QStringLiteral("full color")};
                return h;
            }
            if (it.uid == manualItem.uid) {
                core::OnlineHit h;
                h.source = QStringLiteral("E-Hentai");
                h.title = QStringLiteral("Manually Edited Story");
                h.author = QStringLiteral("Online Overwrite Attempt");
                h.tags = {QStringLiteral("fantasy")};
                return h;
            }
            return std::nullopt;
        };

        const auto res = core::batchIdentifyItems({unassigned, wrongAuth, bareNum, manualItem}, store, opts);
        QCOMPARE(res.found, 3);
        QCOMPARE(res.skipped, 1);

        const auto decs = store.decisions();
        // 1) Unassigned snapped to existing library author format!
        QVERIFY(decs.contains({QStringLiteral("edit"), unassigned.uid}));
        const QString assignedAuth = decs.value({QStringLiteral("edit"), unassigned.uid})
                                         .asObject().value(QStringLiteral("fields"))
                                         .asObject().value(QStringLiteral("author")).toString();
        QCOMPARE(assignedAuth, QStringLiteral("Lithium no Kojin Circle (Lithium)"));
        QCOMPARE(store.getWorkMeta(unassigned.uid)->titleJp, QStringLiteral("田中くん"));

        // 2) Existing author on wrongAuth was NOT overwritten, returned as suggestion for user confirmation!
        QVERIFY(!decs.contains({QStringLiteral("edit"), wrongAuth.uid}));
        QCOMPARE(res.authorSuggestions.size(), std::size_t{1});
        QCOMPARE(res.authorSuggestions[0].foundAuthor, QStringLiteral("ANIM"));
        // Tags were merged with user's existing tag!
        QCOMPARE(store.getWorkMeta(wrongAuth.uid)->tags, QStringLiteral("моя метка, elf, full color"));

        // 3) Manual edit decision on manualItem remained strictly untouched!
        const QString manualAuth = decs.value({QStringLiteral("edit"), manualItem.uid})
                                       .asObject().value(QStringLiteral("fields"))
                                       .asObject().value(QStringLiteral("author")).toString();
        QCOMPARE(manualAuth, QStringLiteral("My Manual Author"));

        // 4) batchFetchTags mode NEVER overwrites authors even on unassigned items
        addWork(lib, QStringLiteral("Tags Only Target"), Qt::cyan);
        const auto scan2 = core::scanLibrary({lib});
        store.saveScan(scan2);
        core::Item tagsTarget;
        for (const auto& it : store.items()) {
            if (it.title == QLatin1String("Tags Only Target")) tagsTarget = it;
        }
        core::BatchIdentifyOptions tagOpts;
        tagOpts.delayMs = 0;
        tagOpts.itemFinderOverride = [](const core::Item&) -> std::optional<core::OnlineHit> {
            core::OnlineHit h;
            h.source = QStringLiteral("ExHentai");
            h.title = QStringLiteral("Tags Only Target");
            h.author = QStringLiteral("Should Not Apply");
            h.tags = {QStringLiteral("comedy")};
            return h;
        };
        const auto tagRes = core::batchFetchTags({tagsTarget}, store, tagOpts);
        QCOMPARE(tagRes.found, 1);
        QVERIFY(!store.decisions().contains({QStringLiteral("edit"), tagsTarget.uid}));
        QCOMPARE(store.getWorkMeta(tagsTarget.uid)->tags, QStringLiteral("comedy"));
    }

    void cancel_mid_batch_preserves_already_saved_and_candidate_verifier_blocks_false_hits() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = core::winJoinPath(tmp.path(), QStringLiteral("lib"));
        const QString dbPath = core::winJoinPath(tmp.path(), QStringLiteral("profile\\manager.db"));
        QDir().mkpath(lib);
        QDir().mkpath(core::winParentPath(dbPath));

        addWork(lib, QStringLiteral("Work Alpha"), Qt::red);
        addWork(lib, QStringLiteral("Work Beta"), Qt::blue);
        addWork(lib, QStringLiteral("Work Gamma"), Qt::green);

        const auto scan = core::scanLibrary({lib});
        core::Store store(dbPath);
        store.saveScan(scan);
        auto items = store.items();
        std::sort(items.begin(), items.end(), [](const core::Item& a, const core::Item& b) {
            return a.title < b.title;
        });

        // 1) Custom CandidateVerifier rejects Work Alpha (blocks false match before apply!)
        // 2) Work Beta is verified and saved immediately
        // 3) Cancel fires BEFORE Work Gamma -> Work Beta MUST remain persisted in SQLite!
        std::atomic<bool> cancelNow{false};
        core::BatchIdentifyOptions opts;
        opts.delayMs = 0;
        opts.check = [&]() {
            if (cancelNow.load()) throw mma::diag::CancelledError();
        };
        opts.verifier = [&](const core::Item& it, const core::OnlineHit&) -> core::CandidateVerification {
            if (it.title == QLatin1String("Work Alpha")) {
                return {false, false, 0.1, QStringLiteral("Ложное совпадение отклонено проверкой F08")};
            }
            return {true, false, 0.95, QStringLiteral("Точное совпадение")};
        };
        opts.itemFinderOverride = [&](const core::Item& it) -> std::optional<core::OnlineHit> {
            core::OnlineHit h;
            h.source = QStringLiteral("MangaUpdates");
            h.title = it.title;
            h.author = QStringLiteral("Author ") + it.title;
            h.tags = {QStringLiteral("verified")};
            return h;
        };
        opts.onSaved = [&](int foundCount, int, int) {
            if (foundCount == 1) {
                cancelNow.store(true);  // Stop right after Work Beta is persisted!
            }
        };

        const auto res = core::batchIdentifyItems(items, store, opts);
        QVERIFY(res.cancelled);
        QCOMPARE(res.found, 1);
        QCOMPARE(res.skipped, 1);

        // Alpha rejected by verifier, Beta persisted despite cancel, Gamma untouched
        const auto decs = store.decisions();
        QVERIFY(!decs.contains({QStringLiteral("edit"), items[0].uid}));
        QVERIFY(decs.contains({QStringLiteral("edit"), items[1].uid}));
        QVERIFY(!decs.contains({QStringLiteral("edit"), items[2].uid}));
        QCOMPARE(store.getWorkMeta(items[1].uid)->tags, QStringLiteral("verified"));
    }

    void online_dialog_cascade_url_import_pasted_list_and_main_window_integration() {
        // Mirrors test_online.OnlineCoreTest.test_online_dialog_renders_and_applies_local_order
        // + cascade search + URL series import + applying candidate in MainWindow!
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = core::winJoinPath(tmp.path(), QStringLiteral("lib"));
        const QString profile = core::winJoinPath(tmp.path(), QStringLiteral("profile"));
        QDir().mkpath(lib);

        addWork(lib, QStringLiteral("[Mika] Part One"), Qt::red);
        addWork(lib, QStringLiteral("[Mika] Part Two"), Qt::blue);

        ui::MainWindow w(profile);
        w.show();
        ui::AppConfig cfg = w.config();
        cfg.sources = {lib};
        w.applyConfig(cfg, true);
        QVERIFY(w.waitForTasks(15000));
        QCOMPARE(w.items().size(), std::size_t{2});

        // 1) Tab 3: Pasted list -> local match -> loads Builder in exact pasted order!
        {
            auto dlg = w.createOnlineDialog(w.items()[0], /*initialTab=*/1);
            dlg->show();
            QApplication::processEvents();
            dlg->tabs()->setCurrentIndex(2);
            dlg->seriesTitleEdit()->setText(QStringLiteral("Mika Story"));
            dlg->seriesAuthorEdit()->setText(QStringLiteral("Mika"));
            dlg->tocEdit()->setPlainText(QStringLiteral("1. Part Two\n2. Part One"));
            dlg->applyLocalMatch();
            QCOMPARE(dlg->outcome().action, ui::OnlineDialogOutcome::Action::LoadBuilder);
            QCOMPARE(dlg->outcome().items.size(), std::size_t{2});
            QCOMPARE(dlg->outcome().items[0].title, QStringLiteral("Part Two"));
            QCOMPARE(dlg->outcome().items[1].title, QStringLiteral("Part One"));
            QVERIFY(w.applyOnlineOutcome(dlg->outcome(), w.items()[0]));
            QCOMPARE(w.activeTab(), 2);
            QCOMPARE(w.builderView()->queuedItems().size(), std::size_t{2});
            QCOMPARE(w.builderView()->queuedItems()[0].title, QStringLiteral("Part Two"));
            dlg->close();
        }

        // 2) Tab 1: Smart cascade search via mock transport + candidate selection & apply in MainWindow
        {
            const QByteArray ehHtml = "<a href=\"https://e-hentai.org/g/321/abcdef0011/\">Hit</a>";
            const QByteArray ehApi =
                "{\"gmetadata\":[{\"gid\":321,\"token\":\"abcdef0011\","
                "\"title\":\"Part One\",\"title_jpn\":\"第一部\",\"posted\":\"1735689600\","
                "\"filecount\":\"10\",\"tags\":[\"artist:mika\",\"female:magic\"]}]}";
            int callNo = 0;
            core::ScopedHttpTransport mock([&](const core::HttpRequest&, const core::OnlineCancelCheck&) {
                core::HttpResponse r;
                r.statusCode = 200;
                r.body = (callNo++ == 0) ? ehHtml : ehApi;
                return r;
            });

            auto dlg = w.createOnlineDialog(w.items()[0], /*initialTab=*/0);
            dlg->queryEdit()->setText(QStringLiteral("Part One"));
            dlg->runAutoSearch();
            QVERIFY(dlg->waitForNetwork(5000));
            QCOMPARE(dlg->hits().size(), std::size_t{1});
            dlg->applyCurrentHit();
            QCOMPARE(dlg->outcome().action, ui::OnlineDialogOutcome::Action::ApplyMeta);
            QCOMPARE(dlg->outcome().titleJp, QStringLiteral("第一部"));
            QVERIFY(w.applyOnlineOutcome(dlg->outcome(), w.items()[0]));
            QCOMPARE(w.store()->getWorkMeta(w.items()[0].uid)->titleJp, QStringLiteral("第一部"));
            QVERIFY(w.store()->getWorkMeta(w.items()[0].uid)->tags.contains(QStringLiteral("magic")));
            dlg->close();
        }

        // 3) Tab 3: Manual URL import (Wikipedia) fills TOC text cleanly
        {
            const QByteArray wikiHtml =
                "<table class=\"wikitable\"><ol start=\"1\"><li>\"Part Two\"</li><li>\"Part One\"</li></ol></table>";
            core::ScopedHttpTransport mock([&](const core::HttpRequest&, const core::OnlineCancelCheck&) {
                core::HttpResponse r;
                r.statusCode = 200;
                r.body = wikiHtml;
                return r;
            });

            auto dlg = w.createOnlineDialog(std::nullopt, /*initialTab=*/2);
            dlg->urlEdit()->setText(QStringLiteral("https://en.wikipedia.org/wiki/List_of_Mika_chapters"));
            dlg->fetchFromUrl();
            QVERIFY(dlg->waitForNetwork(5000));
            QVERIFY(dlg->tocEdit()->toPlainText().contains(QStringLiteral("1. Part Two")));
            QVERIFY(dlg->tocEdit()->toPlainText().contains(QStringLiteral("2. Part One")));
            dlg->close();
        }

        w.close();
    }
};

QTEST_MAIN(TestOnlineLibraryF06)
#include "test_online_library_f06.moc"
