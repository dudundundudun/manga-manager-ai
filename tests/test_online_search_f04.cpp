#include "core/online.hpp"
#include "core/scanner.hpp"
#include "core/win_paths.hpp"
#include "core/zip_writer.hpp"
#include "ui/settings_dialog.hpp"

#include <QColor>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>
#include <QUrl>
#include <QtTest/QtTest>

#include <vector>

using namespace mma;

class TestOnlineSearchF04 final : public QObject {
    Q_OBJECT

private slots:
    void ehentai_search_and_author_extraction() {
        // Direct port of test_online.OnlineCoreTest.test_ehentai_search_and_author_extraction
        std::vector<core::HttpRequest> seen;
        const QByteArray searchHtml = "<a href=\"https://e-hentai.org/g/123456/abcdef1234/\">Hit</a>";
        const QByteArray apiJson =
            "{\"gmetadata\":[{\"gid\":123456,\"token\":\"abcdef1234\","
            "\"title\":\"[Circle X (Artist Y)] Sample &amp; Story [English]\","
            "\"title_jpn\":\"[サークルX (作者Y)] サンプル物語\","
            "\"posted\":\"1735689600\",\"filecount\":\"34\","
            "\"tags\":[\"group:circle x\",\"artist:artist y\",\"language:english\",\"female:elf\"]}]}";

        core::ScopedHttpTransport mock([&](const core::HttpRequest& req, const core::OnlineCancelCheck&) {
            seen.push_back(req);
            core::HttpResponse r;
            r.statusCode = 200;
            r.body = (seen.size() == 1) ? searchHtml : apiJson;
            return r;
        });

        const auto hits = core::searchEHentai(QStringLiteral("Sample Story"));
        QCOMPARE(seen.size(), std::size_t{2});
        QVERIFY(seen[0].url.contains(QStringLiteral("e-hentai.org/?f_search=Sample+Story")));
        QCOMPARE(seen[1].url, QStringLiteral("https://api.e-hentai.org/api.php"));
        QVERIFY(!seen[0].headers.contains(QStringLiteral("Cookie")));
        QVERIFY(!seen[1].headers.contains(QStringLiteral("Cookie")));

        QCOMPARE(hits.size(), std::size_t{1});
        QCOMPARE(hits[0].source, QStringLiteral("E-Hentai"));
        QCOMPARE(hits[0].title, QStringLiteral("[Circle X (Artist Y)] Sample & Story [English]"));
        QCOMPARE(hits[0].author, QStringLiteral("Circle X (Artist Y)"));
        QCOMPARE(hits[0].titleJp, QStringLiteral("[サークルX (作者Y)] サンプル物語"));
        QCOMPARE(hits[0].pages, 34);
        QCOMPARE(hits[0].date, QStringLiteral("2025-01-01"));
        QVERIFY(hits[0].tags.contains(QStringLiteral("elf")));
    }

    void exhentai_cookies_import_access_check_and_host_isolation() {
        // 1) Cookie-Editor import: JSON list, JSON dict, Header String, Netscape
        const QString jsonExport = QStringLiteral(
            "[{\"name\":\"igneous\",\"value\":\"ig999\",\"domain\":\".exhentai.org\"},"
            "{\"name\":\"ipb_member_id\",\"value\":\"555111\",\"domain\":\".exhentai.org\"},"
            "{\"name\":\"ipb_pass_hash\",\"value\":\"hashxyz\",\"domain\":\".exhentai.org\"},"
            "{\"name\":\"sk\",\"value\":\"ignored\"}]");
        const QMap<QString, QString> expected = {
            {QStringLiteral("igneous"), QStringLiteral("ig999")},
            {QStringLiteral("ipb_member_id"), QStringLiteral("555111")},
            {QStringLiteral("ipb_pass_hash"), QStringLiteral("hashxyz")},
        };
        QCOMPARE(core::parseExhentaiCookies(jsonExport), expected);
        QCOMPARE(core::parseExhentaiCookies(
                     QStringLiteral("Cookie: igneous=ig999; ipb_member_id=555111; ipb_pass_hash=hashxyz; sk=abc")),
                 expected);
        const QString netscape = QStringLiteral(
            "# Netscape HTTP Cookie File\n"
            ".exhentai.org\tTRUE\t/\tTRUE\t1893456000\tigneous\tig999\n"
            ".exhentai.org\tTRUE\t/\tTRUE\t1893456000\tipb_member_id\t555111\n"
            ".exhentai.org\tTRUE\t/\tTRUE\t1893456000\tipb_pass_hash\thashxyz\n");
        QCOMPARE(core::parseExhentaiCookies(netscape), expected);
        QVERIFY(core::hasExhentaiCookies(expected));
        QVERIFY(!core::hasExhentaiCookies({{QStringLiteral("ipb_member_id"), QStringLiteral("555111")}}));

        // 2) ExHentai search sends Cookie ONLY to exhentai.org — NEVER to api.e-hentai.org!
        std::vector<core::HttpRequest> seen;
        const QByteArray exHtml =
            "<!DOCTYPE html><html><a href=\"https://exhentai.org/g/888/1122334455/\">Ex Hit</a></html>";
        const QByteArray exApi =
            "{\"gmetadata\":[{\"gid\":888,\"token\":\"1122334455\","
            "\"title\":\"[Circle Z (Author Z)] Hidden Gem\","
            "\"title_jpn\":\"隠れた名作\","
            "\"posted\":\"1735689600\",\"filecount\":\"44\","
            "\"tags\":[\"group:circle z\",\"artist:author z\",\"parody:original\",\"female:elf\",\"other:full color\"]}]}";
        {
            core::ScopedHttpTransport mock([&](const core::HttpRequest& req, const core::OnlineCancelCheck&) {
                seen.push_back(req);
                core::HttpResponse r;
                r.statusCode = 200;
                r.body = (seen.size() == 1) ? exHtml : exApi;
                return r;
            });
            const auto hits = core::searchExHentai(QStringLiteral("Hidden Gem"), expected);
            QCOMPARE(seen.size(), std::size_t{2});
            QCOMPARE(QUrl(seen[0].url).host(), QStringLiteral("exhentai.org"));
            QVERIFY(seen[0].headers.value(QStringLiteral("Cookie")).contains(QStringLiteral("ipb_member_id=555111")));
            QVERIFY(seen[0].headers.value(QStringLiteral("Cookie")).contains(QStringLiteral("igneous=ig999")));
            // Strict credential isolation: api.e-hentai.org MUST NOT receive Cookie!
            QCOMPARE(QUrl(seen[1].url).host(), QStringLiteral("api.e-hentai.org"));
            QVERIFY(!seen[1].headers.contains(QStringLiteral("Cookie")));

            QCOMPARE(hits.size(), std::size_t{1});
            QCOMPARE(hits[0].source, QStringLiteral("ExHentai"));
            QVERIFY(hits[0].url.contains(QStringLiteral("exhentai.org/g/888/")));
            QVERIFY(hits[0].tags.contains(QStringLiteral("elf")));
            QVERIFY(hits[0].tags.contains(QStringLiteral("full color")));
        }

        // 3) Sad-panda (non-HTML GIF stub) triggers explicit access error & testExhentaiCookies returns false
        {
            core::ScopedHttpTransport sadPanda([](const core::HttpRequest&, const core::OnlineCancelCheck&) {
                core::HttpResponse r;
                r.statusCode = 200;
                r.body = "GIF89a...sadpanda";
                return r;
            });
            bool rejected = false;
            try {
                (void)core::searchExHentai(QStringLiteral("Hidden Gem"), expected);
            } catch (const core::OnlineError& err) {
                rejected = QString::fromUtf8(err.what()).contains(QStringLiteral("cookie"));
            }
            QVERIFY(rejected);

            const auto probe = core::testExhentaiCookies(expected);
            QVERIFY(!probe.first);
            QVERIFY(probe.second.contains(QStringLiteral("cookie")));
        }

        // 4) SettingsDialog cookie import + AppConfig persistence
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        ui::SettingsDialog dlg(ui::AppConfig{}, tmp.path(), {}, false, false);
        QVERIFY(dlg.importExhentaiCookiesText(jsonExport));
        QCOMPARE(dlg.exMemberEdit()->text(), QStringLiteral("555111"));
        QCOMPARE(dlg.exPassEdit()->text(), QStringLiteral("hashxyz"));
        QCOMPARE(dlg.exIgneousEdit()->text(), QStringLiteral("ig999"));
        QVERIFY(dlg.applyAndAccept());
        QCOMPARE(dlg.outcome().config.exhentaiCookies, expected);

        const ui::AppConfig roundtripped = ui::AppConfig::fromJson(core::JsonValue(dlg.outcome().config.toJson()));
        QCOMPARE(roundtripped.exhentaiCookies, expected);
    }

    void chaika_archive_search_and_metadata_extraction() {
        std::vector<core::HttpRequest> seen;
        const QByteArray chJson =
            "{\"count\":1,\"galleries\":[{\"id\":73094,"
            "\"title\":\"[Circle Name (Artist Name)] Sample Archive\","
            "\"title_jpn\":\"[サークル] サンプル作品\","
            "\"posted\":1735689600,\"filecount\":32,"
            "\"tags\":[\"group:circle_name\",\"artist:artist_name\",\"female:kitsune\"],"
            "\"url\":\"https://panda.chaika.moe/gallery/73094/\"}]}";
        core::ScopedHttpTransport mock([&](const core::HttpRequest& req, const core::OnlineCancelCheck&) {
            seen.push_back(req);
            core::HttpResponse r;
            r.statusCode = 200;
            r.body = chJson;
            return r;
        });

        const auto hits = core::searchChaika(QStringLiteral("Sample Archive"));
        QCOMPARE(seen.size(), std::size_t{1});
        QVERIFY(seen[0].url.contains(QStringLiteral("panda.chaika.moe/jsearch/")));
        QVERIFY(!seen[0].headers.contains(QStringLiteral("Cookie")));
        QCOMPARE(hits.size(), std::size_t{1});
        QCOMPARE(hits[0].source, QStringLiteral("Chaika"));
        QCOMPARE(hits[0].author, QStringLiteral("Circle Name (Artist Name)"));
        QCOMPARE(hits[0].titleJp, QStringLiteral("[サークル] サンプル作品"));
        QCOMPARE(hits[0].date, QStringLiteral("2025-01-01"));
        QCOMPARE(hits[0].pages, 32);
        QVERIFY(hits[0].tags.contains(QStringLiteral("kitsune")));
    }

    void cover_sha1_hash_lookup_never_uploads_image_and_isolates_cookies() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = core::winJoinPath(tmp.path(), QStringLiteral("lib"));
        const QString workDir = core::winJoinPath(lib, QStringLiteral("1"));
        QDir().mkpath(workDir);
        const QString coverPath = core::winJoinPath(workDir, QStringLiteral("001.png"));
        QImage img(48, 64, QImage::Format_RGB32);
        img.fill(Qt::magenta);
        QVERIFY(img.save(coverPath, "PNG"));

        QFile f(coverPath);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray coverBytes = f.readAll();
        f.close();
        const QString expectedSha1 = QString::fromLatin1(
            QCryptographicHash::hash(coverBytes, QCryptographicHash::Sha1).toHex());

        // Also package a CBZ archive with the exact same cover to verify archive SHA-1 lookup
        const QString cbzPath = core::winJoinPath(lib, QStringLiteral("archive_work.cbz"));
        {
            core::StoredZipWriter zw(cbzPath);
            zw.addFile(QStringLiteral("001.png"), coverPath, {});
            zw.finish();
        }

        const auto scanned = core::scanLibrary({lib}).items;
        QCOMPARE(scanned.size(), std::size_t{2});
        core::Item folderItem, archiveItem;
        for (const auto& it : scanned) {
            if (it.isArchive) archiveItem = it;
            else folderItem = it;
        }

        const QMap<QString, QString> cookies = {
            {QStringLiteral("ipb_member_id"), QStringLiteral("999")},
            {QStringLiteral("ipb_pass_hash"), QStringLiteral("secret")},
            {QStringLiteral("igneous"), QStringLiteral("ig1")},
        };

        // 1) Direct E-Hentai hit on folder: GET with f_shash=<sha1>, empty body, ZERO cookies leaked!
        {
            std::vector<core::HttpRequest> seen;
            const QByteArray ehHtml = "<a href=\"https://e-hentai.org/g/777/deadbeef00/\">Cover Match</a>";
            const QByteArray ehApi =
                "{\"gmetadata\":[{\"gid\":777,\"token\":\"deadbeef00\",\"title\":\"Matched By Cover\","
                "\"title_jpn\":\"表紙一致\",\"posted\":\"1735689600\",\"filecount\":\"26\","
                "\"tags\":[\"artist:cover artist\"]}]}";
            core::ScopedHttpTransport mock([&](const core::HttpRequest& req, const core::OnlineCancelCheck&) {
                seen.push_back(req);
                core::HttpResponse r;
                r.statusCode = 200;
                r.body = (seen.size() == 1) ? ehHtml : ehApi;
                return r;
            });

            const auto hits = core::searchByCoverHash(folderItem, 4, cookies);
            QCOMPARE(seen.size(), std::size_t{2});
            QCOMPARE(seen[0].method, QStringLiteral("GET"));
            QVERIFY(seen[0].body.isEmpty());  // Image bytes NEVER uploaded!
            QVERIFY(seen[0].url.contains(QStringLiteral("f_shash=") + expectedSha1));
            QVERIFY(!seen[0].headers.contains(QStringLiteral("Cookie")));
            QVERIFY(!seen[1].headers.contains(QStringLiteral("Cookie")));
            QCOMPARE(hits.size(), std::size_t{1});
            QCOMPARE(hits[0].source, QStringLiteral("E-Hentai (обложка)"));
            QCOMPARE(hits[0].author, QStringLiteral("Cover Artist"));
        }

        // 2) Fallback to ExHentai on archive when E-Hentai has no matches:
        //    Cookie goes ONLY to exhentai.org, NEVER to e-hentai.org or api.e-hentai.org!
        {
            std::vector<core::HttpRequest> seen;
            const QByteArray exHtml =
                "<html><a href=\"https://exhentai.org/g/778/aabbccdd00/\">Ex Cover Match</a></html>";
            const QByteArray exApi =
                "{\"gmetadata\":[{\"gid\":778,\"token\":\"aabbccdd00\",\"title\":\"Archive Ex Match\","
                "\"title_jpn\":\"裏表紙\",\"posted\":\"1735689600\",\"filecount\":\"20\","
                "\"tags\":[\"artist:ex artist\"]}]}";
            core::ScopedHttpTransport mock([&](const core::HttpRequest& req, const core::OnlineCancelCheck&) {
                seen.push_back(req);
                core::HttpResponse r;
                r.statusCode = 200;
                if (seen.size() == 1) r.body = "<html>No hits</html>";
                else if (seen.size() == 2) r.body = exHtml;
                else r.body = exApi;
                return r;
            });

            const auto hits = core::searchByCoverHash(archiveItem, 4, cookies);
            QCOMPARE(seen.size(), std::size_t{3});
            QCOMPARE(QUrl(seen[0].url).host(), QStringLiteral("e-hentai.org"));
            QVERIFY(!seen[0].headers.contains(QStringLiteral("Cookie")));
            QCOMPARE(QUrl(seen[1].url).host(), QStringLiteral("exhentai.org"));
            QVERIFY(seen[1].url.contains(QStringLiteral("f_shash=") + expectedSha1));
            QVERIFY(seen[1].headers.value(QStringLiteral("Cookie")).contains(QStringLiteral("ipb_pass_hash=secret")));
            QCOMPARE(QUrl(seen[2].url).host(), QStringLiteral("api.e-hentai.org"));
            QVERIFY(!seen[2].headers.contains(QStringLiteral("Cookie")));
            QCOMPARE(hits.size(), std::size_t{1});
            QCOMPARE(hits[0].source, QStringLiteral("ExHentai (обложка)"));
            QCOMPARE(hits[0].author, QStringLiteral("Ex Artist"));
        }
    }
};

QTEST_MAIN(TestOnlineSearchF04)
#include "test_online_search_f04.moc"
