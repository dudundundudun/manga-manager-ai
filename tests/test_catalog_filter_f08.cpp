#include "core/jp_authors.hpp"
#include "core/online.hpp"
#include "core/order_verify.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/visual_similarity.hpp"
#include "core/win_paths.hpp"
#include "ui/online_dialog.hpp"

#include <QBuffer>
#include <QColor>
#include <QDir>
#include <QImage>
#include <QPainter>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <cmath>

using namespace mma::core;
using namespace mma::ui;

namespace {

// Generate distinct structured cover patterns (diagonal gradient + geometric blocks)
// so dHash is resilient to resize/recompression and cleanly separates different covers.
QImage makePatternCover(int styleId, int w = 160, int h = 220) {
    QImage img(w, h, QImage::Format_RGB32);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const double nx = static_cast<double>(x) / static_cast<double>(w);
            const double ny = static_cast<double>(y) / static_cast<double>(h);
            int lum = 128;
            if (styleId == 0) {
                // Left-to-right ramp + dark top-right corner + bright bottom-left square
                lum = static_cast<int>(255.0 * (0.65 * nx + 0.35 * (1.0 - ny)));
                if (nx > 0.55 && ny < 0.45) lum = 20;
                if (nx < 0.40 && ny > 0.60) lum = 245;
            } else {
                // Opposite gradient + bright top-right + dark center vertical band
                lum = static_cast<int>(255.0 * (0.75 * (1.0 - nx) + 0.25 * ny));
                if (nx > 0.35 && nx < 0.65) lum = 15;
                if (nx > 0.72 && ny < 0.35) lum = 250;
            }
            lum = std::clamp(lum, 0, 255);
            img.setPixelColor(x, y, QColor(lum, std::clamp(lum - 10, 0, 255), std::clamp(lum + 15, 0, 255)));
        }
    }
    return img;
}

QByteArray encodePng(const QImage& img) {
    QByteArray out;
    QBuffer buf(&out);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, "PNG");
    return out;
}

void writeChapter(const QString& root, const QString& folder, const QImage& cover) {
    const QString dir = QDir(root).filePath(folder);
    QDir().mkpath(dir);
    QVERIFY(cover.save(QDir(dir).filePath(QStringLiteral("001.png")), "PNG"));
    QVERIFY(cover.save(QDir(dir).filePath(QStringLiteral("002.png")), "PNG"));
}

}  // namespace

class TestCatalogFilterF08 final : public QObject {
    Q_OBJECT

private slots:
    void pre_ranking_rejects_false_mangaupdates_and_catalog_hits() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString libDir = tmp.filePath(QStringLiteral("lib"));
        writeChapter(libDir, QStringLiteral("[Aki Mori] Rainy Afternoon"), makePatternCover(0));

        const ScanReport scan = scanLibrary({libDir});
        QCOMPARE(scan.items.size(), static_cast<std::size_t>(1));
        const Item item = scan.items.front();

        // 1) MangaUpdates returns ONLY an unrelated popular hit -> must be rejected BEFORE ranking!
        {
            HttpTransport mockMuFalse = [](const HttpRequest& req, const OnlineCancelCheck&) -> HttpResponse {
                HttpResponse r;
                r.statusCode = 200;
                if (req.url.contains(QStringLiteral("mangaupdates.com/v1/series/search"))) {
                    r.body =
                        "{\"results\":[{\"record\":{\"series_id\":77777,"
                        "\"title\":\"Galactic Mecha Overlord Chronicles\","
                        "\"year\":\"2021\",\"authors\":[{\"name\":\"Totally Unrelated Author\"}]}}]}";
                    return r;
                }
                if (req.url.contains(QStringLiteral("e-hentai.org"))) {
                    r.body = "<div>no results</div>";
                    return r;
                }
                if (req.url.contains(QStringLiteral("chaika.moe"))) {
                    r.body = "{\"galleries\":[]}";
                    return r;
                }
                if (req.url.contains(QStringLiteral("mangadex.org"))) {
                    r.body = "{\"data\":[]}";
                    return r;
                }
                if (req.url.contains(QStringLiteral("anilist.co"))) {
                    r.body = "{\"data\":{\"Page\":{\"media\":[]}}}";
                    return r;
                }
                if (req.url.contains(QStringLiteral("bookwalker.jp"))) {
                    r.body = "<html><body>empty</body></html>";
                    return r;
                }
                r.statusCode = 404;
                return r;
            };

            const auto found = autoIdentifyItem(item, {}, false, {}, mockMuFalse);
            QVERIFY2(!found.has_value(), "False MangaUpdates hit must be rejected before ranking");

            // Also verify verifyQueueOrder with queryMangaUpdates=true ignores the false hit!
            OrderVerifyOptions ovOpts;
            ovOpts.delayMs = 0;
            ovOpts.transport = mockMuFalse;
            ovOpts.queryMangaUpdates = true;
            const OrderReport rep = verifyQueueOrder({item}, nullptr, ovOpts);
            QVERIFY(!rep.evidence[item.uid].findings.contains(QStringLiteral("mangaupdates")));
        }

        // 2) When MangaUpdates returns a false hit FIRST and a real match SECOND,
        //    pre-ranking discards the false hit and picks the true match!
        {
            HttpTransport mockMuMixed = [](const HttpRequest& req, const OnlineCancelCheck&) -> HttpResponse {
                HttpResponse r;
                r.statusCode = 200;
                if (req.url.contains(QStringLiteral("mangaupdates.com/v1/series/search"))) {
                    r.body =
                        "{\"results\":["
                        "{\"record\":{\"series_id\":10001,\"title\":\"Unrelated Space Opera\","
                        "\"year\":\"2020\",\"authors\":[{\"name\":\"Wrong Writer\"}]}},"
                        "{\"record\":{\"series_id\":10002,\"title\":\"Rainy Afternoon\","
                        "\"year\":\"2024\",\"authors\":[{\"name\":\"Aki Mori\"}]}}"
                        "]}";
                    return r;
                }
                if (req.url.contains(QStringLiteral("mangaupdates.com/v1/series/10002"))) {
                    r.body =
                        "{\"title\":\"Rainy Afternoon\",\"year\":\"2024\","
                        "\"url\":\"https://www.mangaupdates.com/series/10002\","
                        "\"authors\":[{\"name\":\"Aki Mori\"}],"
                        "\"associated\":[{\"title\":\"\\u96e8\\u306e\\u5348\\u5f8c\"}],"
                        "\"genres\":[{\"genre\":\"Slice of Life\"}]}";
                    return r;
                }
                if (req.url.contains(QStringLiteral("e-hentai.org"))) {
                    r.body = "<div>no results</div>";
                    return r;
                }
                if (req.url.contains(QStringLiteral("chaika.moe"))) {
                    r.body = "{\"galleries\":[]}";
                    return r;
                }
                r.statusCode = 404;
                return r;
            };

            const auto found = autoIdentifyItem(item, {}, false, {}, mockMuMixed);
            QVERIFY(found.has_value());
            QCOMPARE(found->source, QStringLiteral("MangaUpdates"));
            QCOMPARE(found->title, QStringLiteral("Rainy Afternoon"));
            QCOMPARE(found->author, QStringLiteral("Aki Mori"));
        }
    }

    void id_rj_code_jp_romaji_author_variants_and_disputed_proposals_only() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString libDir = tmp.filePath(QStringLiteral("lib"));
        const QString dbPath = tmp.filePath(QStringLiteral("state.db"));

        writeChapter(libDir, QStringLiteral("[AquaDrop (Mikami Mika)] Oyasumi Night [RJ123456]"), makePatternCover(0));
        writeChapter(libDir, QStringLiteral("[Aki Mori] After Rain"), makePatternCover(0));
        writeChapter(libDir, QStringLiteral("Partial Mystery"), makePatternCover(0));

        const ScanReport scan = scanLibrary({libDir});
        QCOMPARE(scan.items.size(), static_cast<std::size_t>(3));

        Item rjItem, akiItem, partialItem;
        for (const Item& it : scan.items) {
            if (it.path.contains(QStringLiteral("RJ123456"))) rjItem = it;
            else if (it.path.contains(QStringLiteral("After Rain"))) akiItem = it;
            else partialItem = it;
        }

        // 1) Exact RJ code match -> confident accept (idMatch == +1)
        OnlineHit exactRj;
        exactRj.source = QStringLiteral("DLsite");
        exactRj.rjCode = QStringLiteral("RJ123456");
        exactRj.title = QStringLiteral("\u304a\u3084\u3059\u307f\u30ca\u30a4\u30c8");
        exactRj.author = QStringLiteral("\u30a2\u30af\u30a2\u30c9\u30ed\u30c3\u30d7 (\u307f\u304b\u307f\u30df\u30ab)");
        const CandidateVerification vExactRj = verifyOnlineCandidate(rjItem, exactRj);
        QVERIFY(vExactRj.accepted);
        QVERIFY(!vExactRj.uncertain);
        QCOMPARE(vExactRj.idMatch, 1);

        // 2) Conflicting RJ code -> HARD REJECT even when title and author are identical!
        OnlineHit wrongRj = exactRj;
        wrongRj.rjCode = QStringLiteral("RJ999999");
        wrongRj.title = QStringLiteral("Oyasumi Night");
        wrongRj.author = QStringLiteral("AquaDrop (Mikami Mika)");
        const CandidateVerification vWrongRj = verifyOnlineCandidate(rjItem, wrongRj);
        QVERIFY(!vWrongRj.accepted);
        QCOMPARE(vWrongRj.idMatch, -1);

        // 3) JP <-> Romaji author variant match (kana->romaji via C08) WITHOUT RJ code
        Item noRj = rjItem;
        noRj.parsed.codes.clear();
        noRj.path = QStringLiteral("C:/lib/[AquaDrop (Mikami Mika)] Oyasumi Night");
        QVERIFY(!noRj.author.isEmpty());
        OnlineHit jpAuthHit;
        jpAuthHit.source = QStringLiteral("DLsite");
        jpAuthHit.title = QStringLiteral("Oyasumi Night");
        jpAuthHit.author = QStringLiteral("\u30a2\u30af\u30a2\u30c9\u30ed\u30c3\u30d7 (\u307f\u304b\u307f\u30df\u30ab)");
        const CandidateVerification vJpAuth = verifyOnlineCandidate(noRj, jpAuthHit);
        QVERIFY(vJpAuth.accepted);
        QVERIFY(!vJpAuth.uncertain);
        QCOMPARE(vJpAuth.authorMatch, 1);

        // 4) Custom author alias map matches alternate pen name
        QMap<QString, QStringList> altNames;
        altNames.insert(canonicalAuthorKey(akiItem.author), {QStringLiteral("MoriSensei")});
        OnlineHit aliasHit;
        aliasHit.source = QStringLiteral("MangaUpdates");
        aliasHit.title = QStringLiteral("After Rain");
        aliasHit.author = QStringLiteral("MoriSensei");
        CandidateVerifyOptions aliasOpts;
        aliasOpts.authorAltNames = &altNames;
        const CandidateVerification vAlias = verifyOnlineCandidate(akiItem, aliasHit, aliasOpts);
        QVERIFY(vAlias.accepted);
        QVERIFY(!vAlias.uncertain);
        QCOMPARE(vAlias.authorMatch, 1);

        // 5) Disputed case: exact same title by a DIFFERENT real author -> PROPOSAL ONLY (uncertain == true)!
        OnlineHit diffAuthorSameTitle;
        diffAuthorSameTitle.source = QStringLiteral("MangaUpdates");
        diffAuthorSameTitle.title = QStringLiteral("After Rain");
        diffAuthorSameTitle.author = QStringLiteral("Kenji Sato");
        diffAuthorSameTitle.tags = {QStringLiteral("wrong-tag")};
        const CandidateVerification vDisputed = verifyOnlineCandidate(akiItem, diffAuthorSameTitle);
        QVERIFY(vDisputed.accepted);
        QVERIFY2(vDisputed.uncertain, "Exact title with different real author must be downgraded to proposal only");
        QCOMPARE(vDisputed.authorMatch, -1);

        // Verify batchIdentifyItems does NOT auto-apply disputed proposal (0 writes to Store, goes to suggestions!)
        Store store(dbPath);
        store.saveScan(scan);
        BatchIdentifyOptions bOpts;
        bOpts.delayMs = 0;
        bOpts.itemFinderOverride = [&](const Item& it) -> std::optional<OnlineHit> {
            if (it.uid == akiItem.uid) return diffAuthorSameTitle;
            return std::nullopt;
        };
        const BatchIdentifyResult bRes = batchIdentifyItems({akiItem}, store, bOpts);
        QCOMPARE(bRes.found, 0);
        QCOMPARE(bRes.skipped, 1);
        QCOMPARE(bRes.authorSuggestions.size(), static_cast<std::size_t>(1));
        QCOMPARE(bRes.authorSuggestions.front().foundAuthor, QStringLiteral("Kenji Sato"));
        QVERIFY(!store.getWorkMeta(akiItem.uid).has_value());
        QVERIFY(!store.decisions().contains({QStringLiteral("edit"), akiItem.uid}));

        // 6) Wrong author + partial title -> HARD REJECT
        OnlineHit wrongAuthorPartial;
        wrongAuthorPartial.source = QStringLiteral("MangaUpdates");
        wrongAuthorPartial.title = QStringLiteral("After Rain in Tokyo Summer");
        wrongAuthorPartial.author = QStringLiteral("Kenji Sato");
        const CandidateVerification vHardReject = verifyOnlineCandidate(akiItem, wrongAuthorPartial);
        QVERIFY(!vHardReject.accepted);

        // 7) Partial title without author/cover confirmation -> PROPOSAL ONLY (uncertain == true)
        OnlineHit borderlineHit;
        borderlineHit.source = QStringLiteral("MangaUpdates");
        borderlineHit.title = QStringLiteral("Partial Mystery Chronicles Zero Special");
        const CandidateVerification vBorder = verifyOnlineCandidate(partialItem, borderlineHit);
        QVERIFY(vBorder.accepted);
        QVERIFY(vBorder.uncertain);
    }

    void cover_dhash_signal_confirms_and_rejects_candidates() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString libDir = tmp.filePath(QStringLiteral("lib"));

        const QImage coverA = makePatternCover(0, 180, 250);
        const QImage coverAResized = coverA.scaled(90, 125, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        const QImage coverB = makePatternCover(1, 180, 250);

        // Sanity check that C10 dHash separates coverA vs coverB while matching resized coverA!
        const auto hashA = computeDHash64(coverA);
        const auto hashAResized = computeDHash64(coverAResized);
        const auto hashB = computeDHash64(coverB);
        QVERIFY2(hammingDistance64(hashA, hashAResized) <= 8, "Resized cover must have low dHash distance");
        QVERIFY2(hammingDistance64(hashA, hashB) >= 26, "Distinct cover pattern must have high dHash distance");

        writeChapter(libDir, QStringLiteral("[Aki Mori] Midnight Dream"), coverA);
        const ScanReport scan = scanLibrary({libDir});
        const Item item = scan.items.front();

        const QByteArray sameCoverPng = encodePng(coverAResized);
        const QByteArray diffCoverPng = encodePng(coverB);

        HttpTransport coverTransport = [&](const HttpRequest& req, const OnlineCancelCheck&) -> HttpResponse {
            HttpResponse r;
            r.statusCode = 200;
            if (req.url.contains(QStringLiteral("same.png"))) r.body = sameCoverPng;
            else if (req.url.contains(QStringLiteral("diff.png"))) r.body = diffCoverPng;
            else r.statusCode = 404;
            return r;
        };

        // 1) Translated/different JP title WITH matching author + matching cover dHash -> CONFIDENT ACCEPT!
        OnlineHit jpTranslatedHit;
        jpTranslatedHit.source = QStringLiteral("DLsite");
        jpTranslatedHit.title = QStringLiteral("\u771f\u591c\u4e2d\u306e\u5922");
        jpTranslatedHit.author = QStringLiteral("Aki Mori");
        jpTranslatedHit.coverUrl = QStringLiteral("https://img.example.test/same.png");

        // Without cover dHash, translated title with 0 text overlap is rejected
        const CandidateVerification withoutCover = verifyOnlineCandidate(item, jpTranslatedHit);
        QVERIFY(!withoutCover.accepted);

        // With cover dHash enabled, same cover confirms the hit!
        CandidateVerifyOptions withCoverOpts;
        withCoverOpts.enableCoverDHash = true;
        withCoverOpts.transport = coverTransport;
        const CandidateVerification withSameCover = verifyOnlineCandidate(item, jpTranslatedHit, withCoverOpts);
        QVERIFY(withSameCover.accepted);
        QVERIFY(!withSameCover.uncertain);
        QVERIFY(withSameCover.coverDHashDist.has_value());
        QVERIFY(*withSameCover.coverDHashDist <= 14);

        // 2) Same title text, but completely DIFFERENT cover image -> downgraded to uncertain proposal!
        OnlineHit wrongCoverHit;
        wrongCoverHit.source = QStringLiteral("MangaUpdates");
        wrongCoverHit.title = QStringLiteral("Midnight Dream");
        wrongCoverHit.coverUrl = QStringLiteral("https://img.example.test/diff.png");
        const CandidateVerification withDiffCover = verifyOnlineCandidate(item, wrongCoverHit, withCoverOpts);
        QVERIFY(withDiffCover.accepted);
        QVERIFY2(withDiffCover.uncertain, "Cover dHash mismatch must downgrade hit to uncertain proposal");
        QVERIFY(withDiffCover.coverDHashDist.has_value());
        QVERIFY(*withDiffCover.coverDHashDist >= 26);

        // 3) Weak title match + completely different cover image -> HARD REJECT!
        OnlineHit weakWrongCover;
        weakWrongCover.source = QStringLiteral("MangaUpdates");
        weakWrongCover.title = QStringLiteral("Midnight Dreaming Galaxy Fighters");
        weakWrongCover.coverUrl = QStringLiteral("https://img.example.test/diff.png");
        const CandidateVerification vWeakDiff = verifyOnlineCandidate(item, weakWrongCover, withCoverOpts);
        QVERIFY(!vWeakDiff.accepted);

        // 4) OnlineDialog visually sorts confident hits ahead of uncertain & rejected hits!
        OnlineDialog dlg(AppConfig{}, {item}, item, 0);
        OnlineHit badHit;
        badHit.source = QStringLiteral("MangaUpdates");
        badHit.title = QStringLiteral("Totally Unrelated Story");
        badHit.author = QStringLiteral("Someone Else");

        OnlineHit goodHit;
        goodHit.source = QStringLiteral("MangaUpdates");
        goodHit.title = QStringLiteral("Midnight Dream");
        goodHit.author = QStringLiteral("Aki Mori");

        dlg.showHits({badHit, goodHit});
        QCOMPARE(dlg.hits().size(), static_cast<std::size_t>(2));
        QCOMPARE(dlg.hits()[0].title, QStringLiteral("Midnight Dream"));
        QVERIFY(dlg.resultsList()->item(0)->text().startsWith(QStringLiteral("[\u2713] ")));
        QVERIFY(dlg.resultsList()->item(1)->text().startsWith(QStringLiteral("[\u2715 ")));
    }

    void audit_existing_bindings_rechecks_without_overwriting_store() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString libDir = tmp.filePath(QStringLiteral("lib"));
        const QString dbPath = tmp.filePath(QStringLiteral("state.db"));

        const QImage coverA = makePatternCover(0);
        writeChapter(libDir, QStringLiteral("[RJ100001] [Aki Mori] Good Binding"), coverA);
        writeChapter(libDir, QStringLiteral("[Aki Mori] Disputed Binding"), coverA);
        writeChapter(libDir, QStringLiteral("[RJ200002] [Aki Mori] Poisoned Binding"), coverA);

        const ScanReport scan = scanLibrary({libDir});
        Store store(dbPath);
        store.saveScan(scan);
        const auto items = store.items();
        QCOMPARE(items.size(), static_cast<std::size_t>(3));

        Item goodIt, dispIt, badIt;
        for (const Item& it : items) {
            if (it.path.contains(QStringLiteral("Good Binding"))) goodIt = it;
            else if (it.path.contains(QStringLiteral("Disputed Binding"))) dispIt = it;
            else badIt = it;
        }

        // Pre-populate existing saved WorkMeta bindings in SQLite
        store.saveWorkMeta(goodIt.uid, WorkMetaPatch{
            .titleJp = QStringLiteral("Good Binding"),
            .rjCode = QStringLiteral("RJ100001"),
            .sourceUrl = QStringLiteral("https://www.dlsite.com/maniax/work/=/product_id/RJ100001.html"),
            .tags = QStringLiteral("keep-good-tag"),
        });
        store.saveWorkMeta(dispIt.uid, WorkMetaPatch{
            .series = QStringLiteral("Disputed Binding"),
            .sourceUrl = QStringLiteral("https://www.mangaupdates.com/series/555"),
            .tags = QStringLiteral("keep-disputed-tag"),
        });
        store.saveWorkMeta(badIt.uid, WorkMetaPatch{
            .series = QStringLiteral("Completely Unrelated Space Opera"),
            .rjCode = QStringLiteral("RJ999999"),
            .sourceUrl = QStringLiteral("https://www.dlsite.com/maniax/work/=/product_id/RJ999999.html"),
            .tags = QStringLiteral("keep-bad-tag"),
        });

        // Snapshot all WorkMeta before audit
        const QMap<QString, WorkMeta> beforeMeta = store.allWorkMeta();
        const DecisionsMap beforeDecs = store.decisions();

        BindingAuditOptions auditOpts;
        auditOpts.bindingHitProvider = [&](const Item& it, const WorkMeta& wm) -> std::optional<OnlineHit> {
            OnlineHit h;
            h.source = QStringLiteral("Catalog");
            h.rjCode = wm.rjCode;
            h.url = wm.sourceUrl;
            if (it.uid == goodIt.uid) {
                h.title = QStringLiteral("Good Binding");
                h.author = QStringLiteral("Aki Mori");
                return h;
            }
            if (it.uid == dispIt.uid) {
                h.title = QStringLiteral("Disputed Binding");
                h.author = QStringLiteral("Different Artist");
                return h;
            }
            h.title = QStringLiteral("Completely Unrelated Space Opera");
            h.author = QStringLiteral("Other Author");
            return h;
        };

        // Call strictly read-only audit on `const Store&`!
        const Store& constStore = store;
        const BindingAuditReport report = auditExistingOnlineBindings(items, constStore, auditOpts);

        QCOMPARE(report.checked, 3);
        QCOMPARE(report.okCount, 1);
        QCOMPARE(report.uncertainCount, 1);
        QCOMPARE(report.mismatchCount, 1);

        QMap<QString, QString> statusByUid;
        for (const BindingAuditEntry& e : report.entries) {
            statusByUid.insert(e.uid, e.status);
        }
        QCOMPARE(statusByUid.value(goodIt.uid), QStringLiteral("ok"));
        QCOMPARE(statusByUid.value(dispIt.uid), QStringLiteral("uncertain"));
        QCOMPARE(statusByUid.value(badIt.uid), QStringLiteral("mismatch"));

        // CRITICAL: Store MUST be 100% untouched (zero overwrites)!
        const QMap<QString, WorkMeta> afterMeta = store.allWorkMeta();
        QCOMPARE(afterMeta.size(), beforeMeta.size());
        for (auto it = beforeMeta.constBegin(); it != beforeMeta.constEnd(); ++it) {
            QVERIFY(afterMeta.contains(it.key()));
            QCOMPARE(afterMeta.value(it.key()).rjCode, it.value().rjCode);
            QCOMPARE(afterMeta.value(it.key()).sourceUrl, it.value().sourceUrl);
            QCOMPARE(afterMeta.value(it.key()).series, it.value().series);
            QCOMPARE(afterMeta.value(it.key()).titleJp, it.value().titleJp);
            QCOMPARE(afterMeta.value(it.key()).tags, it.value().tags);
        }
        QCOMPARE(store.decisions().size(), beforeDecs.size());
    }
};

QTEST_MAIN(TestCatalogFilterF08)
#include "test_catalog_filter_f08.moc"
