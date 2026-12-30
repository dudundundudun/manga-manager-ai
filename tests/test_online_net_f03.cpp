#include "core/diagnostics.hpp"
#include "core/online.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"
#include "ui/main_window.hpp"
#include "ui/settings_dialog.hpp"

#include <QDir>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <atomic>

using namespace mma;

class TestOnlineNetF03 final : public QObject {
    Q_OBJECT

private slots:
    void site_directory_defaults_url_templates_and_settings_persistence() {
        // Mirrors test_online.OnlineCoreTest.test_site_directory_and_urls
        const auto sites = core::getSites({});
        QVERIFY(sites.size() >= 13);

        auto findSite = [&](const QString& id) -> core::SiteEntry {
            for (const auto& s : sites) {
                if (s.id == id) return s;
            }
            return {};
        };
        const core::SiteEntry dlsite = findSite(QStringLiteral("dlsite"));
        const core::SiteEntry eh = findSite(QStringLiteral("ehentai"));
        const core::SiteEntry saucenao = findSite(QStringLiteral("saucenao"));
        QVERIFY(!dlsite.url.isEmpty());
        QVERIFY(!eh.url.isEmpty());

        // {query_path} uses %20; {query} uses '+'; template without placeholder stays intact
        QVERIFY(core::buildSiteUrl(dlsite.url, QStringLiteral("H na  Fuushuu"))
                    .contains(QStringLiteral("H%20na%20Fuushuu")));
        QVERIFY(core::buildSiteUrl(eh.url, QStringLiteral("My   Manga"))
                    .contains(QStringLiteral("f_search=My+Manga")));
        QCOMPARE(core::buildSiteUrl(saucenao.url, QStringLiteral("Ignored")), saucenao.url);

        // SettingsDialog «Сайты» tab edits, resets, and persists custom site directory in AppConfig
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        ui::AppConfig initCfg;
        ui::SettingsDialog dlg(initCfg, tmp.path(), {}, false, false);
        QVERIFY(dlg.sitesTable() != nullptr);
        QCOMPARE(dlg.sitesTable()->rowCount(), static_cast<int>(core::defaultSites().size()));

        dlg.addSiteRow(QStringLiteral("My Catalog"), QStringLiteral("author"),
                       QStringLiteral("https://catalog.example/?q={query}"));
        QCOMPARE(dlg.sitesTable()->rowCount(), static_cast<int>(core::defaultSites().size()) + 1);
        QVERIFY(dlg.applyAndAccept());
        QCOMPARE(dlg.outcome().config.sites.size(), core::defaultSites().size() + 1);

        // Round-trip through JSON & getSites
        const core::JsonObject cfgJson = dlg.outcome().config.toJson();
        const auto reloaded = core::getSites(cfgJson);
        QCOMPARE(reloaded.size(), core::defaultSites().size() + 1);
        QCOMPARE(reloaded.back().name, QStringLiteral("My Catalog"));
        QCOMPARE(reloaded.back().category, QStringLiteral("author"));

        // Reset restores defaults cleanly
        ui::SettingsDialog dlg2(dlg.outcome().config, tmp.path(), {}, false, false);
        dlg2.resetDefaultSites();
        QCOMPARE(dlg2.sitesTable()->rowCount(), static_cast<int>(core::defaultSites().size()));
    }

    void timeout_cancel_vpn_hints_server_errors_and_local_actions_unaffected() {
        // Mirrors test_online.OnlineCoreTest.test_vpn_error_messages + timeout/cancel/404/500/body-limit

        // 1) Network timeout retries once (2 attempts) and produces friendly VPN message
        int timeoutAttempts = 0;
        {
            core::ScopedHttpTransport mock([&](const core::HttpRequest&, const core::OnlineCancelCheck&) {
                ++timeoutAttempts;
                core::HttpResponse r;
                r.timedOut = true;
                r.networkError = QStringLiteral("Operation timed out");
                return r;
            });
            core::HttpFetchOptions opts;
            opts.retryDelayMs = 1;
            bool caught = false;
            try {
                (void)core::httpFetch(QStringLiteral("https://e-hentai.org/?f_search=Test"),
                                      QStringLiteral("E-Hentai"), opts);
            } catch (const core::OnlineError& err) {
                caught = true;
                const QString msg = QString::fromUtf8(err.what());
                QVERIFY(msg.contains(QStringLiteral("VPN")));
                QVERIFY(msg.contains(QStringLiteral("E-Hentai")));
            }
            QVERIFY(caught);
            QCOMPARE(timeoutAttempts, 2);
        }

        // 2) HTTP 403 / 429 / 451 / 503 immediately report VPN hint without retrying
        for (int code : {403, 429, 451, 503}) {
            int calls = 0;
            core::ScopedHttpTransport mock([&](const core::HttpRequest&, const core::OnlineCancelCheck&) {
                ++calls;
                core::HttpResponse r;
                r.statusCode = code;
                return r;
            });
            bool caught = false;
            try {
                (void)core::httpFetch(QStringLiteral("https://e-hentai.org/"), QStringLiteral("E-Hentai"));
            } catch (const core::OnlineError& err) {
                caught = true;
                const QString msg = QString::fromUtf8(err.what());
                QVERIFY(msg.contains(QStringLiteral("VPN")));
                QVERIFY(msg.contains(QString::number(code)));
            }
            QVERIFY(caught);
            QCOMPARE(calls, 1);
        }

        // 3) HTTP 404 reports clear not-found message; HTTP 500 reports server error
        {
            core::ScopedHttpTransport mock([](const core::HttpRequest&, const core::OnlineCancelCheck&) {
                core::HttpResponse r;
                r.statusCode = 404;
                return r;
            });
            bool caught404 = false;
            try {
                (void)core::httpFetch(QStringLiteral("https://www.dlsite.com/none"), QStringLiteral("DLsite"));
            } catch (const core::OnlineError& err) {
                caught404 = QString::fromUtf8(err.what()).contains(QStringLiteral("404"));
            }
            QVERIFY(caught404);
        }
        {
            core::ScopedHttpTransport mock([](const core::HttpRequest&, const core::OnlineCancelCheck&) {
                core::HttpResponse r;
                r.statusCode = 500;
                return r;
            });
            bool caught500 = false;
            try {
                (void)core::httpFetch(QStringLiteral("https://api.example/fail"), QStringLiteral("Catalog"));
            } catch (const core::OnlineError& err) {
                caught500 = QString::fromUtf8(err.what()).contains(QStringLiteral("500"));
            }
            QVERIFY(caught500);
        }

        // 4) Cancellation stops immediately (0 retries) and raises CancelledError
        {
            int calls = 0;
            core::ScopedHttpTransport mock([&](const core::HttpRequest&, const core::OnlineCancelCheck& chk) {
                ++calls;
                if (chk) chk();
                core::HttpResponse r;
                r.statusCode = 200;
                r.body = "ok";
                return r;
            });
            std::atomic<bool> cancelFlag{true};
            core::HttpFetchOptions opts;
            opts.check = [&]() {
                if (cancelFlag.load()) throw mma::diag::CancelledError();
            };
            bool cancelled = false;
            try {
                (void)core::httpFetch(QStringLiteral("https://e-hentai.org/"), QStringLiteral("E-Hentai"), opts);
            } catch (const mma::diag::CancelledError&) {
                cancelled = true;
            }
            QVERIFY(cancelled);
            QCOMPARE(calls, 0);
        }

        // 5) Body size cap (maxBodyBytes) truncates safely and never crashes; local MainWindow operations still work!
        {
            core::ScopedHttpTransport mock([](const core::HttpRequest&, const core::OnlineCancelCheck&) {
                core::HttpResponse r;
                r.statusCode = 200;
                r.body = QByteArray(1024, 'A');
                return r;
            });
            core::HttpFetchOptions opts;
            opts.maxBodyBytes = 128;
            const QString body = core::httpFetch(QStringLiteral("https://example.test/"),
                                                 QStringLiteral("Example"), opts);
            QCOMPARE(body.size(), 128);
        }

        // Verify local app actions (demo scan + Library + Graph) remain 100% functional while network fails!
        {
            core::ScopedHttpTransport alwaysFail([](const core::HttpRequest&, const core::OnlineCancelCheck&) {
                core::HttpResponse r;
                r.timedOut = true;
                return r;
            });
            QTemporaryDir tmp;
            QVERIFY(tmp.isValid());
            ui::MainWindow w(tmp.path());
            w.show();
            w.switchDemo();
            QVERIFY(w.startScan());
            QVERIFY(w.waitForTasks(15000));
            QVERIFY(w.items().size() >= 10);
            w.switchTab(1);
            QVERIFY(!w.graphView()->graph().nodes.isEmpty());
            w.close();
        }
    }
};

QTEST_MAIN(TestOnlineNetF03)
#include "test_online_net_f03.moc"
