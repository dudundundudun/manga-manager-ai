#include "core/builder.hpp"
#include "core/json_codec.hpp"
#include "core/phone_session.hpp"
#include "core/phone_transport.hpp"
#include "core/planner.hpp"
#include "core/reading_state.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"
#include "ui/main_window.hpp"
#include "ui/phone_dialog.hpp"
#include "ui/viewer.hpp"

#include <QColor>
#include <QDir>
#include <QEventLoop>
#include <QImage>
#include <QTemporaryDir>
#include <QTimer>
#include <QXmlStreamReader>
#include <QtTest>

#include <memory>
#include <vector>

namespace {

using namespace mma::core;
using namespace mma::ui;

struct FakeTransportState {
    QList<PhoneNetwork> available;
    quint16 nextPort = 49300;
    bool listening = false;
    PhoneTransport::Handler handler;

    QByteArray request(const QHostAddress& peer, const QByteArray& rawHttp, int timeoutMs = 5000) {
        if (!listening || !handler) return {};
        QByteArray out;
        bool replied = false;
        QEventLoop loop;
        QTimer guard;
        guard.setSingleShot(true);
        QObject::connect(&guard, &QTimer::timeout, &loop, &QEventLoop::quit);
        guard.start(timeoutMs);
        handler(peer, rawHttp, [&](QByteArray response) {
            out = std::move(response);
            replied = true;
            if (loop.isRunning()) loop.quit();
        });
        if (!replied) {
            loop.exec();
        }
        return out;
    }
};

class FakePhoneTransport final : public PhoneTransport {
public:
    explicit FakePhoneTransport(std::shared_ptr<FakeTransportState> state) : state_(std::move(state)) {}

    QList<PhoneNetwork> networks() const override { return state_->available; }

    quint16 listen(const PhoneNetwork& network, Handler handler) override {
        if (!handler || !isPhoneNetwork(network) || !state_->available.contains(network)) return 0;
        state_->listening = true;
        state_->handler = std::move(handler);
        return state_->nextPort;
    }

    void stop() override {
        state_->listening = false;
        state_->handler = {};
    }

private:
    std::shared_ptr<FakeTransportState> state_;
};

void savePng(const QString& path, const QColor& color) {
    QImage img(48, 64, QImage::Format_RGB32);
    img.fill(color);
    QVERIFY(img.save(path, "PNG"));
}

JsonObject publishBook(Store& store,
                       const QString& srcRoot,
                       const QString& targetRoot,
                       const QString& folderName,
                       const QString& author,
                       const QString& title,
                       const std::vector<QColor>& pageColors,
                       const QString& archiveExt = {},
                       bool archiveOnly = false,
                       const QString& sidOverride = {},
                       const std::optional<JsonObject>& activeOld = std::nullopt) {
    const QString chDir = winJoinPath(srcRoot, folderName);
    QDir(chDir).removeRecursively();
    QDir().mkpath(chDir);
    for (std::size_t i = 0; i < pageColors.size(); ++i) {
        savePng(winJoinPath(chDir, QStringLiteral("%1.png").arg(static_cast<int>(i + 1), 3, 10, QLatin1Char('0'))),
                pageColors[i]);
    }

    ScanOptions scanOpts;
    scanOpts.target = targetRoot;
    scanOpts.fast = false;
    const ScanReport rep = scanLibrary({srcRoot}, scanOpts);

    Item matched;
    bool found = false;
    for (const Item& it : rep.items) {
        if (winPathsEqual(it.path, chDir)) {
            matched = it;
            found = true;
            break;
        }
    }
    if (!found) return {};

    Series s = customSeries(title, author, {matched}, sidOverride, activeOld);
    PlanOptions planOpts;
    planOpts.archive = archiveExt;
    planOpts.archiveOnly = archiveOnly;
    planOpts.authorFolder = author;
    planOpts.minDigits = 3;
    JsonObject plan = makePlan(s, {srcRoot}, targetRoot, title, planOpts);
    return publish(store, plan);
}

QByteArray httpReq(const QByteArray& verb,
                   const QByteArray& host,
                   const QByteArray& target,
                   const QByteArray& extra = {}) {
    return verb + " " + target + " HTTP/1.1\r\nHost: " + host + "\r\n" + extra + "\r\n";
}

QByteArray headOf(const QByteArray& raw) {
    const auto split = raw.indexOf("\r\n\r\n");
    return split >= 0 ? raw.left(split) : raw;
}

QByteArray bodyOf(const QByteArray& raw) {
    const auto split = raw.indexOf("\r\n\r\n");
    return split >= 0 ? raw.mid(split + 4) : QByteArray{};
}

QByteArray basicHeader(const QByteArray& user, const QByteArray& pass) {
    return "Authorization: Basic " + (user + ':' + pass).toBase64() + "\r\n";
}

QByteArray pairBrowser(FakeTransportState& state,
                       const PhoneSession& session,
                       const QHostAddress& phone,
                       const QByteArray& host) {
    const QByteArray inv = session.invitation();
    const QByteArray code = inv.mid(inv.indexOf("/#") + 2);
    const QByteArray res = state.request(
        phone, httpReq("POST", host, "/pair", "Authorization: Bearer " + code + "\r\n"));
    const auto parsed = parseJson(bodyOf(res));
    if (!parsed || !parsed->isObject()) return {};
    return "Authorization: Bearer " + parsed->asObject().value(QStringLiteral("key")).toString().toLatin1() + "\r\n";
}

}  // namespace

class TestPhoneL03 : public QObject {
    Q_OBJECT

private slots:
    void browser_and_pc_sync_by_edition_revision_and_rebuild_resilience() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString srcDir = tmp.filePath(QStringLiteral("src"));
        const QString targetDir = tmp.filePath(QStringLiteral("ready"));
        const QString dbPath = tmp.filePath(QStringLiteral("profile/manga_manager_ai.db"));
        QDir().mkpath(srcDir);
        QDir().mkpath(targetDir);
        QDir().mkpath(winParentPath(dbPath));

        Store store(dbPath);
        const std::vector<QColor> pagesV1{
            QColor(200, 30, 30), QColor(30, 190, 40), QColor(40, 60, 210), QColor(210, 180, 30)};
        const JsonObject planV1 = publishBook(
            store, srcDir, targetDir,
            QStringLiteral("[Aki] Sync Story 01"), QStringLiteral("Aki"), QStringLiteral("Sync Story"),
            pagesV1);
        QVERIFY(!planV1.empty());
        const QString sid = planV1.value(QStringLiteral("series")).toString();
        const QByteArray rev1 = planV1.value(QStringLiteral("seal")).toString().left(16).toLatin1();
        const QString readUid = readyCollectionReadingUid(sid);

        // Seed PC reading state: page 2, favorite=true, bookmark on page 2.
        const auto readableV1 = buildPublishedReadableItem(planV1);
        QVERIFY(readableV1.has_value());
        Item pcItemV1 = readableV1->item;
        pcItemV1.uid = readUid;
        QVERIFY(toggleFavorite(store, readUid));
        QVERIFY(toggleBookmark(store, pcItemV1, 1, QStringLiteral("Сцена 2")));
        const ReadingProgress pcInit = updateReadingPosition(store, pcItemV1, 1);
        QCOMPARE(pcInit.pageIndex, 1);
        QCOMPARE(pcInit.syncRev, qint64{1});

        const PhoneNetwork wifi{QStringLiteral("Wi-Fi"), QHostAddress(QStringLiteral("192.168.70.5")), 24, 3};
        const QHostAddress phone(QStringLiteral("192.168.70.40"));
        const QByteArray host = "192.168.70.5:49300";
        auto state = std::make_shared<FakeTransportState>();
        state->available = {wifi};
        qint64 nowMs = 1'700'100'000'000LL;

        PhoneSession session(
            std::make_unique<FakePhoneTransport>(state),
            []() { return true; },
            [&]() { return nowMs; });
        session.setProgressHooks(makeStorePhoneProgressHooks(store));
        session.start(planV1, wifi, 15);

        // Landing page includes two-device conflict UI & sync endpoint hooks.
        const QByteArray html = state->request(phone, httpReq("GET", host, "/"));
        QVERIFY(html.contains("id=\"conflict\""));
        QVERIFY(html.contains("id=\"usePcBtn\""));
        QVERIFY(html.contains("id=\"keepPhoneBtn\""));
        QVERIFY(html.contains("/progress/"));

        const QByteArray auth = pairBrowser(*state, session, phone, host);
        QVERIFY(!auth.isEmpty());

        // GET /books returns current PC page, edition, revision, sync_rev.
        const QByteArray booksRes = state->request(phone, httpReq("GET", host, "/books", auth));
        QVERIFY(headOf(booksRes).startsWith("HTTP/1.1 200 OK"));
        const JsonObject booksObj = parseJson(bodyOf(booksRes))->asObject();
        const JsonArray booksArr = booksObj.value(QStringLiteral("books")).asArray();
        QCOMPARE(booksArr.size(), std::size_t{1});
        const JsonObject b1 = booksArr[0].asObject();
        QCOMPARE(b1.value(QStringLiteral("edition")).toString(), sid);
        QCOMPARE(b1.value(QStringLiteral("revision")).toString().toLatin1(), rev1);
        QCOMPARE(b1.value(QStringLiteral("sync_supported")).toBool(false), true);
        const JsonObject prog = b1.value(QStringLiteral("progress")).asObject();
        QCOMPARE(prog.value(QStringLiteral("page")).toInt64(0), qint64{2});
        QCOMPARE(prog.value(QStringLiteral("sync_rev")).toInt64(0), qint64{1});

        // Browser advances to page 3 -> synced cleanly to PC SQLite while preserving favorite & bookmarks.
        const QByteArray syncOk = state->request(
            phone, httpReq("POST", host, "/book/1/progress/3/" + rev1 + "/1", auth));
        QVERIFY(headOf(syncOk).startsWith("HTTP/1.1 200 OK"));
        const auto syncJson = parseJson(bodyOf(syncOk))->asObject();
        QCOMPARE(syncJson.value(QStringLiteral("status")).toString(), QStringLiteral("ok"));
        QCOMPARE(syncJson.value(QStringLiteral("page")).toInt64(0), qint64{3});
        QCOMPARE(syncJson.value(QStringLiteral("sync_rev")).toInt64(0), qint64{2});

        const ReadingProgress storedAfter = loadReadingState(store, readUid);
        QCOMPARE(storedAfter.pageIndex, 2);
        QCOMPARE(storedAfter.pageName, QStringLiteral("003.png"));
        QCOMPARE(storedAfter.pageDigest, pcItemV1.pages[2].digest);
        QCOMPARE(storedAfter.syncRev, qint64{2});
        QCOMPARE(storedAfter.favorite, true);
        QCOMPARE(storedAfter.bookmarks.size(), std::size_t{1});
        QCOMPARE(store.schemaVersion(), 1);

        // Wrong revision is rejected with 409 revision_mismatch without touching PC state.
        const QByteArray wrongRev = state->request(
            phone, httpReq("POST", host, "/book/1/progress/4/deadbeef00000000/2", auth));
        QVERIFY(headOf(wrongRev).startsWith("HTTP/1.1 409 Conflict"));
        const auto wrongRevJson = parseJson(bodyOf(wrongRev))->asObject();
        QCOMPARE(wrongRevJson.value(QStringLiteral("status")).toString(), QStringLiteral("revision_mismatch"));
        QCOMPARE(wrongRevJson.value(QStringLiteral("revision")).toString().toLatin1(), rev1);
        QCOMPARE(wrongRevJson.value(QStringLiteral("server_page")).toInt64(0), qint64{3});
        QCOMPARE(loadReadingState(store, readUid).pageIndex, 2);

        // Out-of-range or non-canonical page numbers are rejected with 404.
        for (const QByteArray& bad : {
                 QByteArray("/book/1/progress/0/" + rev1 + "/2"),
                 QByteArray("/book/1/progress/5/" + rev1 + "/2"),
                 QByteArray("/book/1/progress/03/" + rev1 + "/2")}) {
            QVERIFY(headOf(state->request(phone, httpReq("POST", host, bad, auth))).startsWith("HTTP/1.1 404"));
        }

        // Rebuild collection with a new cover prepended -> old page 3 shifts to page 4 (same SHA-256 digest!).
        session.stop();
        const std::vector<QColor> pagesV2{
            QColor(120, 120, 120), QColor(200, 30, 30), QColor(30, 190, 40), QColor(40, 60, 210), QColor(210, 180, 30)};
        const JsonObject planV2 = publishBook(
            store, srcDir, targetDir,
            QStringLiteral("[Aki] Sync Story 01"), QStringLiteral("Aki"), QStringLiteral("Sync Story"),
            pagesV2, QString(), false, sid, planV1);
        QVERIFY(!planV2.empty());
        const QByteArray rev2 = planV2.value(QStringLiteral("seal")).toString().left(16).toLatin1();
        QVERIFY(rev2 != rev1);

        session.start(planV2, wifi, 15);
        const QByteArray auth2 = pairBrowser(*state, session, phone, host);
        const QByteArray progV2Res = state->request(phone, httpReq("GET", host, "/book/1/progress", auth2));
        QVERIFY(headOf(progV2Res).startsWith("HTTP/1.1 200 OK"));
        const auto progV2 = parseJson(bodyOf(progV2Res))->asObject();
        QCOMPARE(progV2.value(QStringLiteral("revision")).toString().toLatin1(), rev2);
        QCOMPARE(progV2.value(QStringLiteral("page")).toInt64(0), qint64{4});  // Resolved by pageDigest!

        // Stale rev1 rejected against rebuilt rev2.
        const QByteArray staleRev = state->request(
            phone, httpReq("POST", host, "/book/1/progress/5/" + rev1 + "/2", auth2));
        QVERIFY(headOf(staleRev).startsWith("HTTP/1.1 409 Conflict"));
        QCOMPARE(parseJson(bodyOf(staleRev))->asObject().value(QStringLiteral("status")).toString(),
                 QStringLiteral("revision_mismatch"));
    }

    void two_device_conflict_detection_and_both_resolutions() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString srcDir = tmp.filePath(QStringLiteral("src"));
        const QString targetDir = tmp.filePath(QStringLiteral("ready"));
        const QString dbPath = tmp.filePath(QStringLiteral("profile/manga_manager_ai.db"));
        QDir().mkpath(srcDir);
        QDir().mkpath(targetDir);
        QDir().mkpath(winParentPath(dbPath));

        Store store(dbPath);
        const JsonObject plan = publishBook(
            store, srcDir, targetDir,
            QStringLiteral("[Ren] Conflict Book 01"), QStringLiteral("Ren"), QStringLiteral("Conflict Book"),
            {QColor(10, 20, 30), QColor(40, 50, 60), QColor(70, 80, 90),
             QColor(100, 110, 120), QColor(130, 140, 150), QColor(160, 170, 180)});
        const QString sid = plan.value(QStringLiteral("series")).toString();
        const QByteArray rev = plan.value(QStringLiteral("seal")).toString().left(16).toLatin1();
        const QString readUid = readyCollectionReadingUid(sid);

        Item pcItem = buildPublishedReadableItem(plan)->item;
        pcItem.uid = readUid;
        // Start both devices at page 2 (sync_rev = 1).
        QCOMPARE(updateReadingPosition(store, pcItem, 1).syncRev, qint64{1});

        const PhoneNetwork wifi{QStringLiteral("Wi-Fi"), QHostAddress(QStringLiteral("192.168.71.5")), 24, 4};
        const QHostAddress phone(QStringLiteral("192.168.71.41"));
        const QByteArray host = "192.168.71.5:49300";
        auto state = std::make_shared<FakeTransportState>();
        state->available = {wifi};
        qint64 nowMs = 1'700'200'000'000LL;

        PhoneSession session(
            std::make_unique<FakePhoneTransport>(state),
            []() { return true; },
            [&]() { return nowMs; });
        session.setProgressHooks(makeStorePhoneProgressHooks(store));
        session.start(plan, wifi, 15);
        const QByteArray auth = pairBrowser(*state, session, phone, host);

        // PC concurrently moves ahead to page 5 (sync_rev = 2).
        QCOMPARE(updateReadingPosition(store, pcItem, 4).syncRev, qint64{2});

        // Phone (with stale base_sync_rev = 1) tries to report page 3 -> 409 Conflict!
        const QByteArray conflictRes = state->request(
            phone, httpReq("POST", host, "/book/1/progress/3/" + rev + "/1", auth));
        QVERIFY(headOf(conflictRes).startsWith("HTTP/1.1 409 Conflict"));
        const auto cj = parseJson(bodyOf(conflictRes))->asObject();
        QCOMPARE(cj.value(QStringLiteral("status")).toString(), QStringLiteral("conflict"));
        QCOMPARE(cj.value(QStringLiteral("server_page")).toInt64(0), qint64{5});
        QCOMPARE(cj.value(QStringLiteral("client_page")).toInt64(0), qint64{3});
        QCOMPARE(cj.value(QStringLiteral("recommended_page")).toInt64(0), qint64{5});
        QCOMPARE(cj.value(QStringLiteral("sync_rev")).toInt64(0), qint64{2});
        // PC stays safely at page 5!
        QCOMPARE(loadReadingState(store, readUid).pageIndex, 4);

        // Resolution Path A (adopt PC page 5 + sync_rev=2, then advance to page 6).
        const QByteArray resA = state->request(
            phone, httpReq("POST", host, "/book/1/progress/6/" + rev + "/2", auth));
        QVERIFY(headOf(resA).startsWith("HTTP/1.1 200 OK"));
        QCOMPARE(loadReadingState(store, readUid).pageIndex, 5);
        QCOMPARE(loadReadingState(store, readUid).syncRev, qint64{3});

        // Resolution Path B (explicit override via /force): PC moves to page 4 (sync_rev = 4).
        QCOMPARE(updateReadingPosition(store, pcItem, 3).syncRev, qint64{4});
        // Stale /force (with outdated sync_rev = 3) must STILL conflict!
        const QByteArray staleForce = state->request(
            phone, httpReq("POST", host, "/book/1/progress/2/" + rev + "/3/force", auth));
        QVERIFY(headOf(staleForce).startsWith("HTTP/1.1 409 Conflict"));
        QCOMPARE(loadReadingState(store, readUid).pageIndex, 3);

        // Explicit /force echoing latest PC sync_rev = 4 succeeds and moves PC to page 2 (sync_rev = 5).
        const QByteArray forceOk = state->request(
            phone, httpReq("POST", host, "/book/1/progress/2/" + rev + "/4/force", auth));
        QVERIFY(headOf(forceOk).startsWith("HTTP/1.1 200 OK"));
        QCOMPARE(loadReadingState(store, readUid).pageIndex, 1);
        QCOMPARE(loadReadingState(store, readUid).syncRev, qint64{5});

        // Same-page convergence without false conflict: PC moves to page 4 (sync_rev = 6), phone with rev 5 also at 4.
        QCOMPARE(updateReadingPosition(store, pcItem, 3).syncRev, qint64{6});
        const QByteArray samePage = state->request(
            phone, httpReq("POST", host, "/book/1/progress/4/" + rev + "/5", auth));
        QVERIFY(headOf(samePage).startsWith("HTTP/1.1 200 OK"));
        QCOMPARE(parseJson(bodyOf(samePage))->asObject().value(QStringLiteral("sync_rev")).toInt64(0), qint64{6});
    }

    void opds_only_vs_supporting_client_and_live_ui_sync() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString homeDir = tmp.filePath(QStringLiteral("home"));
        const QString srcDir = tmp.filePath(QStringLiteral("src"));
        const QString targetDir = tmp.filePath(QStringLiteral("ready"));
        QDir().mkpath(homeDir);
        QDir().mkpath(srcDir);
        QDir().mkpath(targetDir);

        const PhoneNetwork wifi{QStringLiteral("Wi-Fi"), QHostAddress(QStringLiteral("192.168.72.10")), 24, 5};
        const QHostAddress phone(QStringLiteral("192.168.72.50"));
        const QHostAddress opdsTablet(QStringLiteral("192.168.72.60"));
        const QByteArray host = "192.168.72.10:49300";
        auto state = std::make_shared<FakeTransportState>();
        state->available = {wifi};
        qint64 nowMs = 1'700'300'000'000LL;

        MainWindow win(homeDir);
        win.setPhoneTransportFactory([state]() { return std::make_unique<FakePhoneTransport>(state); });
        win.setPhoneClock([&]() { return nowMs; });
        win.openProfile(false);

        AppConfig cfg = win.config();
        cfg.sources = {srcDir};
        cfg.target = targetDir;
        win.applyConfig(cfg, false);

        const JsonObject plan = publishBook(
            *win.store(), srcDir, targetDir,
            QStringLiteral("[Aki] Live Sync 01"), QStringLiteral("Aki"), QStringLiteral("Live Sync"),
            {QColor(180, 30, 30), QColor(30, 180, 30), QColor(30, 30, 180),
             QColor(180, 180, 30), QColor(180, 30, 180)});
        const QString sid = plan.value(QStringLiteral("series")).toString();
        const QByteArray rev = plan.value(QStringLiteral("seal")).toString().left(16).toLatin1();
        const QString readUid = readyCollectionReadingUid(sid);

        Item pcItem = buildPublishedReadableItem(plan)->item;
        pcItem.uid = readUid;
        updateReadingPosition(*win.store(), pcItem, 1);  // Page 2, sync_rev = 1
        win.refreshFromStore();

        auto dlg = win.createPhoneDialog(plan);
        QVERIFY(dlg != nullptr);
        dlg->show();
        QTest::qWait(15);
        dlg->networkCombo()->setCurrentIndex(0);
        dlg->opdsCheck()->setChecked(true);
        QVERIFY(dlg->startSharing());

        // OPDS info panel explicitly warns that OPDS-only clients do not return progress to PC.
        QVERIFY(dlg->opdsInfoLabel()->text().contains(QStringLiteral("только с OPDS")));
        QVERIFY(dlg->opdsInfoLabel()->text().contains(QStringLiteral("не возвращают прогресс")));

        const QByteArray opdsAuth = basicHeader(dlg->session().opdsUsername(), dlg->session().opdsPassword());

        // 1) OPDS-only client fetches catalog & streams page 3 (0-based index 2).
        const QByteArray booksFeed = state->request(opdsTablet, httpReq("GET", host, "/opds/books", opdsAuth));
        QVERIFY(headOf(booksFeed).startsWith("HTTP/1.1 200 OK"));
        {
            QXmlStreamReader xml(bodyOf(booksFeed));
            int lastRead = 0;
            QString lastReadDate;
            while (!xml.atEnd()) {
                xml.readNext();
                if (xml.isStartElement() && xml.name() == u"link" &&
                    xml.attributes().value(u"rel") == u"http://vaemendis.net/opds-pse/stream") {
                    lastRead = xml.attributes().value(u"http://vaemendis.net/opds-pse/ns", u"lastRead").toInt();
                    lastReadDate = xml.attributes().value(u"http://vaemendis.net/opds-pse/ns", u"lastReadDate").toString();
                }
            }
            QVERIFY(!xml.hasError());
            QCOMPARE(lastRead, 2);
            QVERIFY(!lastReadDate.isEmpty());
        }
        QVERIFY(headOf(state->request(opdsTablet, httpReq("GET", host, "/opds/book/1/page/2", opdsAuth)))
                    .startsWith("HTTP/1.1 200 OK"));

        // Pure OPDS-only client does NOT mutate PC progress and is explicitly flagged in UI!
        QCOMPARE(loadReadingState(*win.store(), readUid).pageIndex, 1);
        QVERIFY(dlg->session().opdsOnlyClientSeen());
        QVERIFY(!dlg->syncStatusLabel()->isHidden());
        QVERIFY(dlg->syncStatusLabel()->text().contains(QStringLiteral("только с OPDS")));
        QVERIFY(dlg->syncStatusLabel()->text().contains(QStringLiteral("не возвращается")));

        // 2) Supporting client pushes progress via /opds/book/1/progress/4/<rev>/1 -> updates PC live!
        const QByteArray opdsSync = state->request(
            opdsTablet, httpReq("POST", host, "/opds/book/1/progress/4/" + rev + "/1", opdsAuth));
        QVERIFY(headOf(opdsSync).startsWith("HTTP/1.1 200 OK"));
        QVERIFY(!dlg->session().opdsOnlyClientSeen());
        QVERIFY(dlg->session().progressSyncSeen());
        QCOMPARE(win.readingStates().value(readUid).pageIndex, 3);  // Page 4 updated live in MainWindow!

        // Opening PC PageViewer for the ready collection resumes directly on page 4 (index 3)!
        {
            auto pv = win.createReadyPlanViewer(plan);
            QVERIFY(pv != nullptr);
            QCOMPARE(pv->currentIndex(), 3);
        }

        // 3) Paired browser returns page 5 -> live UI & Store update!
        const QByteArray browserAuth = pairBrowser(*state, dlg->session(), phone, host);
        const QByteArray browserSync = state->request(
            phone, httpReq("POST", host, "/book/1/progress/5/" + rev + "/2", browserAuth));
        QVERIFY(headOf(browserSync).startsWith("HTTP/1.1 200 OK"));
        QCOMPARE(win.readingStates().value(readUid).pageIndex, 4);  // Page 5
        QVERIFY(dlg->syncStatusLabel()->text().contains(QStringLiteral("стр. 5 / 5")));

        dlg->close();
        win.close();
    }
};

QTEST_MAIN(TestPhoneL03)
#include "test_phone_l03.moc"
