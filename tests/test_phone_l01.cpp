#include "core/builder.hpp"
#include "core/diagnostics.hpp"
#include "core/json_codec.hpp"
#include "core/phone_qr.hpp"
#include "core/phone_session.hpp"
#include "core/phone_transport.hpp"
#include "core/planner.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"
#include "ui/main_window.hpp"
#include "ui/phone_dialog.hpp"
#include "ui/ready_view.hpp"

#include <QColor>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

#include <memory>

namespace {

using namespace mma::core;
using namespace mma::ui;

struct FakeTransportState {
    QList<PhoneNetwork> available;
    quint16 nextPort = 49152;
    int networksCalls = 0;
    int listenCalls = 0;
    int stopCalls = 0;
    bool listening = false;
    PhoneNetwork boundNetwork;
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

    QList<PhoneNetwork> networks() const override {
        ++state_->networksCalls;
        return state_->available;
    }

    quint16 listen(const PhoneNetwork& network, Handler handler) override {
        ++state_->listenCalls;
        if (!handler || !isPhoneNetwork(network) || !state_->available.contains(network)) {
            return 0;
        }
        state_->listening = true;
        state_->boundNetwork = network;
        state_->handler = std::move(handler);
        return state_->nextPort;
    }

    void stop() override {
        ++state_->stopCalls;
        state_->listening = false;
        state_->handler = {};
        state_->boundNetwork = {};
    }

private:
    std::shared_ptr<FakeTransportState> state_;
};

void saveColoredPng(const QString& path, const QColor& color, const QString& secretComment = {}) {
    QImage img(48, 64, QImage::Format_RGB32);
    img.fill(color);
    if (!secretComment.isEmpty()) {
        img.setText(QStringLiteral("Comment"), secretComment);
    }
    QVERIFY(img.save(path, "PNG"));
}

JsonObject publishSampleBook(Store& store,
                             const QString& srcRoot,
                             const QString& targetRoot,
                             const QString& folderName,
                             const QString& author,
                             const QString& title,
                             const QColor& page1Color,
                             const QColor& page2Color,
                             const QString& archiveExt,
                             bool archiveOnly,
                             const QString& secretComment = {}) {
    const QString chDir = winJoinPath(srcRoot, folderName);
    QDir().mkpath(chDir);
    saveColoredPng(winJoinPath(chDir, QStringLiteral("001.png")), page1Color, secretComment);
    saveColoredPng(winJoinPath(chDir, QStringLiteral("002.png")), page2Color, secretComment);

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

    Series s = customSeries(title, author, {matched});

    PlanOptions planOpts;
    planOpts.archive = archiveExt;
    planOpts.archiveOnly = archiveOnly;
    planOpts.authorFolder = author;
    planOpts.minDigits = 3;
    JsonObject plan = makePlan(s, {srcRoot}, targetRoot, title, planOpts);
    return publish(store, plan);
}

QByteArray httpGet(const QByteArray& host, const QByteArray& target, const QByteArray& extra = {}) {
    return "GET " + target + " HTTP/1.1\r\nHost: " + host + "\r\n" + extra + "\r\n";
}

QByteArray httpPost(const QByteArray& host, const QByteArray& target, const QByteArray& extra = {}) {
    return "POST " + target + " HTTP/1.1\r\nHost: " + host + "\r\n" + extra + "\r\n";
}

QByteArray responseHead(const QByteArray& raw) {
    const auto split = raw.indexOf("\r\n\r\n");
    return split >= 0 ? raw.left(split) : raw;
}

QByteArray responseBody(const QByteArray& raw) {
    const auto split = raw.indexOf("\r\n\r\n");
    return split >= 0 ? raw.mid(split + 4) : QByteArray{};
}

}  // namespace

class TestPhoneL01 : public QObject {
    Q_OBJECT

private slots:
    void network_and_peer_policy() {
        const PhoneNetwork wifi{QStringLiteral("Wi-Fi"), QHostAddress(QStringLiteral("192.168.10.5")), 24, 7};
        const PhoneNetwork lan10{QStringLiteral("Ethernet"), QHostAddress(QStringLiteral("10.1.2.3")), 8, 3};
        const PhoneNetwork lan172{QStringLiteral("HomeLAN"), QHostAddress(QStringLiteral("172.16.4.9")), 12, 4};
        const PhoneNetwork tiny30{QStringLiteral("Mini"), QHostAddress(QStringLiteral("192.168.1.1")), 30, 5};
        QVERIFY(isPhoneNetwork(wifi));
        QVERIFY(isPhoneNetwork(lan10));
        QVERIFY(isPhoneNetwork(lan172));
        QVERIFY(isPhoneNetwork(tiny30));

        // Reject non-RFC1918, loopback, link-local, CGNAT, public, IPv6, bad prefix, network/broadcast, bad iface.
        QVERIFY(!isPhoneNetwork({QStringLiteral("Loopback"), QHostAddress(QStringLiteral("127.0.0.1")), 8, 1}));
        QVERIFY(!isPhoneNetwork({QStringLiteral("APIPA"), QHostAddress(QStringLiteral("169.254.1.5")), 16, 2}));
        QVERIFY(!isPhoneNetwork({QStringLiteral("CGNAT"), QHostAddress(QStringLiteral("100.64.0.5")), 10, 2}));
        QVERIFY(!isPhoneNetwork({QStringLiteral("Public"), QHostAddress(QStringLiteral("8.8.8.8")), 24, 2}));
        QVERIFY(!isPhoneNetwork({QStringLiteral("Out172"), QHostAddress(QStringLiteral("172.32.0.1")), 16, 2}));
        QVERIFY(!isPhoneNetwork({QStringLiteral("IPv6"), QHostAddress(QStringLiteral("::1")), 128, 2}));
        QVERIFY(!isPhoneNetwork({QStringLiteral("NoIface"), QHostAddress(QStringLiteral("192.168.10.5")), 24, 0}));
        QVERIFY(!isPhoneNetwork({QStringLiteral("NetAddr"), QHostAddress(QStringLiteral("192.168.10.0")), 24, 7}));
        QVERIFY(!isPhoneNetwork({QStringLiteral("Bcast"), QHostAddress(QStringLiteral("192.168.10.255")), 24, 7}));
        QVERIFY(!isPhoneNetwork({QStringLiteral("P31"), QHostAddress(QStringLiteral("192.168.10.1")), 31, 7}));
        QVERIFY(!isPhoneNetwork({QStringLiteral("P32"), QHostAddress(QStringLiteral("192.168.10.1")), 32, 7}));
        QVERIFY(!isPhoneNetwork({QStringLiteral("Wide192"), QHostAddress(QStringLiteral("192.168.10.5")), 15, 7}));
        QVERIFY(!isPhoneNetwork({QStringLiteral("Wide172"), QHostAddress(QStringLiteral("172.16.4.9")), 11, 7}));
        QVERIFY(!isPhoneNetwork({QStringLiteral("Wide10"), QHostAddress(QStringLiteral("10.1.2.3")), 7, 7}));

        // Peer checks: same subnet usable host, never self, never outside subnet or network/broadcast.
        QVERIFY(phonePeerAllowed(wifi, QHostAddress(QStringLiteral("192.168.10.42"))));
        QVERIFY(!phonePeerAllowed(wifi, QHostAddress(QStringLiteral("192.168.10.5"))));
        QVERIFY(!phonePeerAllowed(wifi, QHostAddress(QStringLiteral("192.168.11.42"))));
        QVERIFY(!phonePeerAllowed(wifi, QHostAddress(QStringLiteral("192.168.10.0"))));
        QVERIFY(!phonePeerAllowed(wifi, QHostAddress(QStringLiteral("192.168.10.255"))));
        QVERIFY(!phonePeerAllowed(wifi, QHostAddress(QStringLiteral("127.0.0.1"))));
        QVERIFY(!phonePeerAllowed(wifi, QHostAddress(QStringLiteral("::ffff:192.168.10.42"))));
    }

    void session_auth_pairing_pages_isolation_expiry_and_revoke() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString srcDirA = tmp.filePath(QStringLiteral("src_a"));
        const QString srcDirB = tmp.filePath(QStringLiteral("src_b"));
        const QString targetDir = tmp.filePath(QStringLiteral("ready"));
        const QString dbPath = tmp.filePath(QStringLiteral("profile/manga_manager_ai.db"));
        QDir().mkpath(srcDirA);
        QDir().mkpath(srcDirB);
        QDir().mkpath(targetDir);
        QDir().mkpath(winParentPath(dbPath));

        Store store(dbPath);
        const QString secretMarker = QStringLiteral("SecretVault");
        const JsonObject planA = publishSampleBook(
            store, srcDirA, targetDir,
            QStringLiteral("[Aki] Moon Story 01"), QStringLiteral("Aki"), QStringLiteral("Moon Story"),
            QColor(210, 40, 30), QColor(30, 180, 90),
            QString(), /*archiveOnly=*/false, secretMarker);
        const JsonObject planB = publishSampleBook(
            store, srcDirB, targetDir,
            QStringLiteral("[Ren] Star Archive 01"), QStringLiteral("Ren"), QStringLiteral("Star Archive"),
            QColor(40, 70, 220), QColor(220, 190, 40),
            QStringLiteral(".cbz"), /*archiveOnly=*/true, secretMarker);
        QVERIFY(!planA.empty());
        QVERIFY(!planB.empty());

        // Verify source PNG really contains the tEXt marker so metadata stripping is genuinely tested.
        {
            const QString origPath = winJoinPath(planPublishedPath(planA), QStringLiteral("001.png"));
            QImage origImg(origPath);
            QCOMPARE(origImg.text(QStringLiteral("Comment")), secretMarker);
            QFile origPage(origPath);
            QVERIFY(origPage.open(QIODevice::ReadOnly));
            QVERIFY(origPage.readAll().contains("SecretVault"));
        }

        // Remove Book B source folder completely to verify offline-source archive reading (E11 + L01).
        QVERIFY(QDir(srcDirB).removeRecursively());

        const PhoneNetwork wifi{QStringLiteral("Wi-Fi"), QHostAddress(QStringLiteral("192.168.10.5")), 24, 7};
        const QHostAddress phone1(QStringLiteral("192.168.10.42"));
        const QHostAddress phone2(QStringLiteral("192.168.10.43"));
        const QHostAddress outsider(QStringLiteral("192.168.99.42"));

        auto transportState = std::make_shared<FakeTransportState>();
        transportState->available = {wifi};
        bool allowed = false;
        qint64 nowMs = 1'000'000;

        PhoneSession session(
            std::make_unique<FakePhoneTransport>(transportState),
            [&]() { return allowed; },
            [&]() { return nowMs; });

        // 1) Off by default & guard blocks network enumeration when disabled/offline.
        QVERIFY(!session.active());
        QVERIFY(!session.paired());
        QVERIFY(session.invitation().isEmpty());
        QCOMPARE(session.remainingSeconds(), 0);
        QVERIFY(session.networks().isEmpty());
        QCOMPARE(transportState->networksCalls, 0);
        QCOMPARE(transportState->listenCalls, 0);
        QVERIFY_THROWS_EXCEPTION(mma::diag::AppError, session.start(planA, wifi, 15));

        // 2) Enable access, validate duration/network/seal guardrails.
        allowed = true;
        QCOMPARE(session.networks(), QList<PhoneNetwork>({wifi}));
        QCOMPARE(transportState->networksCalls, 1);

        QVERIFY_THROWS_EXCEPTION(mma::diag::AppError, session.start(planA, wifi, 0));
        QVERIFY_THROWS_EXCEPTION(mma::diag::AppError, session.start(planA, wifi, 61));
        QVERIFY_THROWS_EXCEPTION(
            mma::diag::AppError,
            session.start(planA, PhoneNetwork{QStringLiteral("Loopback"), QHostAddress(QStringLiteral("127.0.0.1")), 8, 1}, 15));
        JsonObject badPlan = planA;
        badPlan.insert(QStringLiteral("title"), QStringLiteral("Tampered"));
        QVERIFY_THROWS_EXCEPTION(mma::diag::AppError, session.start(badPlan, wifi, 15));

        // 3) Start session for Book A (folder), verify invitation & QR.
        session.start(planA, wifi, 15);
        QVERIFY(session.active());
        QVERIFY(!session.paired());
        QCOMPARE(session.remainingSeconds(), 900);
        const QByteArray inv = session.invitation();
        QVERIFY(inv.startsWith("http://192.168.10.5:49152/#"));
        const QByteArray code = inv.mid(inv.indexOf("/#") + 2);
        QCOMPARE(code.size(), 43);
        const QImage qr = phoneQr(inv);
        QCOMPARE(qr.size(), QSize(270, 270));

        const QByteArray host = "192.168.10.5:49152";

        // 4) Landing page security headers & zero data/path/secret leakage.
        const QByteArray landing = transportState->request(phone1, httpGet(host, "/"));
        QVERIFY(responseHead(landing).startsWith("HTTP/1.1 200 OK"));
        QVERIFY(responseHead(landing).contains("Cache-Control: no-store, private"));
        QVERIFY(responseHead(landing).contains("Referrer-Policy: no-referrer"));
        QVERIFY(responseHead(landing).contains("X-Content-Type-Options: nosniff"));
        QVERIFY(responseHead(landing).contains("Cross-Origin-Resource-Policy: same-origin"));
        QVERIFY(responseHead(landing).contains("Content-Security-Policy:"));
        QVERIFY(!landing.contains(code));
        QVERIFY(!landing.contains("Moon Story"));
        QVERIFY(!landing.contains("Star Archive"));
        QVERIFY(!landing.contains("SecretVault"));

        // 5) Host, Origin, peer subnet, smuggling, and unauthenticated access guards.
        QVERIFY(responseHead(transportState->request(outsider, httpGet(host, "/"))).startsWith("HTTP/1.1 403"));
        QVERIFY(responseHead(transportState->request(phone1, httpGet("evil.local:49152", "/"))).startsWith("HTTP/1.1 403"));
        QVERIFY(responseHead(transportState->request(phone1, httpGet(host, "/", "Origin: http://evil.local\r\n"))).startsWith("HTTP/1.1 403"));
        QVERIFY(responseHead(transportState->request(phone1, httpPost(host, "/pair", "Content-Length: 5\r\n"))).startsWith("HTTP/1.1 403"));
        QVERIFY(responseHead(transportState->request(phone1, httpPost(host, "/pair", "Transfer-Encoding: chunked\r\n"))).startsWith("HTTP/1.1 403"));
        QVERIFY(responseHead(transportState->request(phone1, httpGet(host, "/", "Accept: */*\r\nAccept: text/html\r\n"))).startsWith("HTTP/1.1 403"));

        QVERIFY(responseHead(transportState->request(phone1, httpGet(host, "/page/1"))).startsWith("HTTP/1.1 401"));
        QVERIFY(responseHead(transportState->request(phone1, httpGet(host, "/settings"))).startsWith("HTTP/1.1 401"));
        QVERIFY(responseHead(transportState->request(phone1, httpGet(host, "/?token=" + code))).startsWith("HTTP/1.1 401"));
        QVERIFY(responseHead(transportState->request(
            phone1, httpPost(host, "/pair", "Authorization: Bearer " + QByteArray(43, 'A') + "\r\n"))).startsWith("HTTP/1.1 401"));
        QVERIFY(!session.paired());

        // 6) One-time pairing locks session to phone1 and invalidates QR code immediately.
        const QByteArray pairRes = transportState->request(
            phone1,
            httpPost(host, "/pair",
                     "Origin: http://" + host + "\r\nContent-Length: 0\r\nAuthorization: Bearer " + code + "\r\n"));
        QVERIFY(responseHead(pairRes).startsWith("HTTP/1.1 200 OK"));
        QVERIFY(session.paired());
        QVERIFY(session.invitation().isEmpty());

        const auto pairJson = parseJson(responseBody(pairRes));
        QVERIFY(pairJson.has_value() && pairJson->isObject());
        const JsonObject& pairObj = pairJson->asObject();
        QCOMPARE(pairObj.size(), std::size_t{3});
        const QByteArray key = pairObj.value(QStringLiteral("key")).toString().toLatin1();
        QCOMPARE(key.size(), 43);
        QCOMPARE(pairObj.value(QStringLiteral("pages")).toInt64(0), qint64{2});
        QVERIFY(pairObj.value(QStringLiteral("seconds")).toInt64(0) > 0);
        QVERIFY(!responseBody(pairRes).contains("Moon Story"));
        QVERIFY(!responseBody(pairRes).contains("Aki"));
        QVERIFY(!responseBody(pairRes).contains(targetDir.toUtf8()));

        // Replay of one-time code rejected for both phone1 and phone2.
        QVERIFY(responseHead(transportState->request(
            phone1, httpPost(host, "/pair", "Authorization: Bearer " + code + "\r\n"))).startsWith("HTTP/1.1 401"));
        QVERIFY(responseHead(transportState->request(
            phone2, httpPost(host, "/pair", "Authorization: Bearer " + code + "\r\n"))).startsWith("HTTP/1.1 401"));

        // Different phone IP with valid session key rejected.
        const QByteArray authKey = "Authorization: Bearer " + key + "\r\n";
        QVERIFY(responseHead(transportState->request(phone2, httpGet(host, "/page/1", authKey))).startsWith("HTTP/1.1 401"));

        // 7) Valid paired phone reads ONLY pages 1..2 as clean PNG without EXIF/tEXt/paths.
        const QByteArray p1Res = transportState->request(phone1, httpGet(host, "/page/1", authKey));
        QVERIFY(responseHead(p1Res).startsWith("HTTP/1.1 200 OK"));
        QVERIFY(responseHead(p1Res).contains("Content-Type: image/png"));
        const QByteArray p1Body = responseBody(p1Res);
        QVERIFY(!p1Body.contains("SecretVault"));
        QImage p1Img;
        QVERIFY(p1Img.loadFromData(p1Body, "PNG"));
        QVERIFY(p1Img.textKeys().isEmpty());
        QCOMPARE(p1Img.pixelColor(10, 10), QColor(210, 40, 30));

        const QByteArray p2Res = transportState->request(phone1, httpGet(host, "/page/2", authKey));
        QVERIFY(responseHead(p2Res).startsWith("HTTP/1.1 200 OK"));
        QImage p2Img;
        QVERIFY(p2Img.loadFromData(responseBody(p2Res), "PNG"));
        QCOMPARE(p2Img.pixelColor(10, 10), QColor(30, 180, 90));

        // No access to out-of-range pages, non-canonical numbers, path traversal, settings, or other works.
        for (const QByteArray& badTarget : {
                 QByteArray("/page/0"), QByteArray("/page/3"), QByteArray("/page/01"),
                 QByteArray("/page/+1"), QByteArray("/page/../001.png"), QByteArray("/page/1?x=1"),
                 QByteArray("/settings"), QByteArray("/config"), QByteArray("/paths"),
                 QByteArray("/library"), QByteArray("/manga_manager_ai.db")}) {
            QVERIFY2(responseHead(transportState->request(phone1, httpGet(host, badTarget, authKey)))
                         .startsWith("HTTP/1.1 404"),
                     badTarget.constData());
        }

        // 8) Tampering with published page on disk causes 410 Gone without leaking filenames.
        saveColoredPng(winJoinPath(planPublishedPath(planA), QStringLiteral("001.png")), QColor(0, 0, 0));
        const QByteArray tamperRes = transportState->request(phone1, httpGet(host, "/page/1", authKey));
        QVERIFY(responseHead(tamperRes).startsWith("HTTP/1.1 410 Gone"));
        QVERIFY(responseBody(tamperRes).isEmpty());

        // 9) Archive-only (cbz_only) publication with deleted sources works and enforces expiry + revocation.
        session.start(planB, wifi, 10);
        const QByteArray invB = session.invitation();
        const QByteArray codeB = invB.mid(invB.indexOf("/#") + 2);
        const QByteArray pairB = transportState->request(
            phone1, httpPost(host, "/pair", "Authorization: Bearer " + codeB + "\r\n"));
        QVERIFY(responseHead(pairB).startsWith("HTTP/1.1 200 OK"));
        const QByteArray keyB = parseJson(responseBody(pairB))->asObject().value(QStringLiteral("key")).toString().toLatin1();
        const QByteArray authKeyB = "Authorization: Bearer " + keyB + "\r\n";

        const QByteArray bp1 = transportState->request(phone1, httpGet(host, "/page/1", authKeyB));
        QVERIFY(responseHead(bp1).startsWith("HTTP/1.1 200 OK"));
        QImage bp1Img;
        QVERIFY(bp1Img.loadFromData(responseBody(bp1), "PNG"));
        QCOMPARE(bp1Img.pixelColor(10, 10), QColor(40, 70, 220));

        // Expiry via fake clock immediately revokes session and blocks further pages.
        nowMs += 10LL * 60 * 1000 + 1000;
        QCOMPARE(session.remainingSeconds(), 0);
        const QByteArray expiredRes = transportState->request(phone1, httpGet(host, "/page/2", authKeyB), 100);
        QVERIFY(expiredRes.isEmpty());
        QVERIFY(!session.active());
        QVERIFY(!session.paired());

        // Manual revoke & dynamic guard revocation.
        session.start(planB, wifi, 5);
        QVERIFY(session.active());
        const int stopsBefore = transportState->stopCalls;
        session.stop();
        QVERIFY(!session.active());
        QVERIFY(session.invitation().isEmpty());
        QVERIFY(transportState->stopCalls > stopsBefore);

        session.start(planB, wifi, 5);
        QVERIFY(session.active());
        allowed = false;
        const QByteArray blockedRes = transportState->request(phone1, httpGet(host, "/"), 100);
        QVERIFY(blockedRes.isEmpty());
        QVERIFY(!session.active());
    }

    void ui_default_off_explicit_selection_offline_guard_and_revocation() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString homeDir = tmp.filePath(QStringLiteral("home"));
        const QString srcDirA = tmp.filePath(QStringLiteral("src_a"));
        const QString srcDirB = tmp.filePath(QStringLiteral("src_b"));
        const QString targetDir = tmp.filePath(QStringLiteral("ready"));
        QDir().mkpath(homeDir);
        QDir().mkpath(srcDirA);
        QDir().mkpath(srcDirB);
        QDir().mkpath(targetDir);

        const PhoneNetwork wifi{QStringLiteral("Wi-Fi"), QHostAddress(QStringLiteral("192.168.50.10")), 24, 9};
        const QHostAddress phone1(QStringLiteral("192.168.50.88"));
        auto transportState = std::make_shared<FakeTransportState>();
        transportState->available = {wifi};
        qint64 nowMs = 5'000'000;

        MainWindow win(homeDir);
        win.setPhoneTransportFactory([transportState]() {
            return std::make_unique<FakePhoneTransport>(transportState);
        });
        win.setPhoneClock([&]() { return nowMs; });
        win.openProfile(false);

        AppConfig cfg = win.config();
        cfg.sources = {srcDirA, srcDirB};
        cfg.target = targetDir;
        win.applyConfig(cfg, /*rescanIfSourcesChanged=*/false);

        const JsonObject planA = publishSampleBook(
            *win.store(), srcDirA, targetDir,
            QStringLiteral("[Aki] River Tale 01"), QStringLiteral("Aki"), QStringLiteral("River Tale"),
            QColor(180, 50, 90), QColor(50, 140, 180), QString(), false);
        const JsonObject planB = publishSampleBook(
            *win.store(), srcDirB, targetDir,
            QStringLiteral("[Kuro] Sky Tale 01"), QStringLiteral("Kuro"), QStringLiteral("Sky Tale"),
            QColor(90, 160, 40), QColor(140, 80, 200), QStringLiteral(".cbz"), true);
        QVERIFY(!planA.empty());
        QVERIFY(!planB.empty());
        win.refreshFromStore();
        win.switchTab(3);

        // 1) Off by default: opening MainWindow and «Готовые» touches zero networks/sockets.
        QCOMPARE(transportState->networksCalls, 0);
        QCOMPARE(transportState->listenCalls, 0);
        QVERIFY(win.readyView()->phoneButton() != nullptr);
        QVERIFY(win.readyView()->phoneButton()->isEnabled());
        QVERIFY(win.readyView()->phoneButton()->text().contains(QStringLiteral("Читать на телефоне")));

        // 2) Dialog starts OFF, requires explicit network choice, displays QR, clears QR on pair, revokes on stop.
        {
            auto dlg = win.createPhoneDialog(planA);
            QVERIFY(dlg != nullptr);
            dlg->show();
            QTest::qWait(15);

            QVERIFY(!dlg->session().active());
            QVERIFY(dlg->qrLabel()->isHidden());
            QCOMPARE(dlg->bookCombo()->count(), 2);
            QCOMPARE(dlg->bookCombo()->currentData().toString(), planA.value(QStringLiteral("series")).toString());
            QCOMPARE(dlg->networkCombo()->count(), 1);
            QCOMPARE(dlg->networkCombo()->currentIndex(), -1);
            QVERIFY(!dlg->startButton()->isEnabled());
            QVERIFY(!dlg->stopButton()->isEnabled());
            QVERIFY(!dlg->startSharing());
            QVERIFY(!dlg->session().active());

            // Explicit network choice enables start button.
            dlg->networkCombo()->setCurrentIndex(0);
            QVERIFY(dlg->startButton()->isEnabled());
            dlg->startButton()->click();
            QVERIFY(dlg->session().active());
            QVERIFY(!dlg->session().paired());
            QVERIFY(dlg->stopButton()->isEnabled());
            QVERIFY(!dlg->startButton()->isEnabled());
            QVERIFY(!dlg->bookCombo()->isEnabled());
            QVERIFY(!dlg->networkCombo()->isEnabled());
            QVERIFY(!dlg->qrLabel()->isHidden());
            QCOMPARE(dlg->qrLabel()->pixmap().size(), QSize(270, 270));

            const QByteArray inv = dlg->session().invitation();
            const QByteArray code = inv.mid(inv.indexOf("/#") + 2);
            QVERIFY(!dlg->addressLabel()->text().contains(QString::fromLatin1(code)));

            // Pairing clears QR and updates status.
            const QByteArray host = "192.168.50.10:49152";
            const QByteArray pairRes = transportState->request(
                phone1, httpPost(host, "/pair", "Authorization: Bearer " + code + "\r\n"));
            QVERIFY(responseHead(pairRes).startsWith("HTTP/1.1 200 OK"));
            QVERIFY(dlg->session().paired());
            QVERIFY(dlg->qrLabel()->isHidden());
            QVERIFY(dlg->statusLabel()->text().contains(QStringLiteral("Телефон подключён")));

            // Manual revoke immediately stops session and re-enables controls.
            dlg->stopButton()->click();
            QVERIFY(!dlg->session().active());
            QVERIFY(!dlg->stopButton()->isEnabled());
            QVERIFY(dlg->startButton()->isEnabled());

            // Closing dialog revokes active session automatically.
            QVERIFY(dlg->startSharing());
            QVERIFY(dlg->session().active());
            dlg->close();
            QVERIFY(!dlg->session().active());
        }

        // 3) Forgetting the shared collection immediately revokes an active session.
        {
            auto dlg = win.createPhoneDialog(planA);
            dlg->networkCombo()->setCurrentIndex(0);
            QVERIFY(dlg->startSharing());
            QVERIFY(dlg->session().active());
            QVERIFY(win.forgetReadyPlan(planA));
            QVERIFY(!dlg->session().active());
        }

        // 4) G12 «Только офлайн на этом ПК» blocks network enumeration and revokes live sessions.
        {
            AppConfig offCfg = win.config();
            offCfg.offlineOnly = true;
            win.applyConfig(offCfg, false);

            const int callsBefore = transportState->networksCalls;
            auto dlg = win.createPhoneDialog(planB);
            QVERIFY(dlg->isOfflineBlocked());
            QCOMPARE(transportState->networksCalls, callsBefore);
            QCOMPARE(dlg->networkCombo()->count(), 0);
            QVERIFY(!dlg->startButton()->isEnabled());
            QVERIFY(!dlg->startSharing());
            QVERIFY(dlg->statusLabel()->text().contains(QStringLiteral("Только офлайн")));
        }

        {
            AppConfig onCfg = win.config();
            onCfg.offlineOnly = false;
            win.applyConfig(onCfg, false);
            win.store()->set(QStringLiteral("ai_assistant"),
                             JsonValue(JsonObject{{QStringLiteral("access_mode"), QStringLiteral("auto")},
                                                  {QStringLiteral("offline_only"), false}}));

            auto dlg = win.createPhoneDialog(planB);
            dlg->networkCombo()->setCurrentIndex(0);
            QVERIFY(dlg->startSharing());
            QVERIFY(dlg->session().active());

            // Turning on G12 offline_only via ai_assistant + applyConfig revokes immediately.
            win.store()->set(QStringLiteral("ai_assistant"),
                             JsonValue(JsonObject{{QStringLiteral("access_mode"), QStringLiteral("offline_only")},
                                                  {QStringLiteral("offline_only"), true}}));
            AppConfig offCfg = win.config();
            offCfg.offlineOnly = true;
            win.applyConfig(offCfg, false);
            QVERIFY(!dlg->session().active());
            QVERIFY(dlg->isOfflineBlocked());
        }

        win.close();
    }
};

QTEST_MAIN(TestPhoneL01)
#include "test_phone_l01.moc"
