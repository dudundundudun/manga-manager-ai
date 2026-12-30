#include "core/diagnostics.hpp"
#include "core/online.hpp"
#include "core/wiki.hpp"

#include <QtTest/QtTest>

#include <vector>

using namespace mma::core;

class TestOnlineCatalogsF05 final : public QObject {
    Q_OBJECT

private slots:
    void dlsite_work_search_sri_chronology_and_empty() {
        // 1) SRI series chronology sorted by release date (mirrors test_dlsite_work_and_series_chronology)
        const QByteArray work1 =
            "[{\"work_name\":\"First Chapter JP\",\"maker_name\":\"TestCircle\","
            "\"creaters\":{\"illust\":[{\"name\":\"TestArtist\"}]},\"series_id\":\"SRI0000123\","
            "\"series_name\":\"Great Series\",\"regist_date\":\"2024-03-10 00:00:00\",\"page_count\":28,"
            "\"work_type\":\"MNG\",\"genres\":[{\"name\":\"Romance\"}]}]";
        const QByteArray work2 =
            "[{\"work_name\":\"Second Chapter JP\",\"maker_name\":\"TestCircle\","
            "\"creaters\":{\"illust\":[{\"name\":\"TestArtist\"}]},\"series_id\":\"SRI0000123\","
            "\"series_name\":\"Great Series\",\"regist_date\":\"2025-01-15 00:00:00\",\"page_count\":40,"
            "\"work_type\":\"MNG\"}]";
        const QByteArray seriesHtml = "<div>RJ01000002</div><div>RJ01000001</div>";

        int step = 0;
        {
            ScopedHttpTransport mock([&](const HttpRequest&, const OnlineCancelCheck&) {
                HttpResponse r;
                r.statusCode = 200;
                if (step == 0) r.body = seriesHtml;
                else if (step == 1) r.body = work2;
                else r.body = work1;
                ++step;
                return r;
            });
            const SeriesListResult res = fetchDlsiteSeries(
                QStringLiteral("https://www.dlsite.com/maniax/works/series/=/series_id/SRI0000123"));
            QCOMPARE(res.source, QStringLiteral("DLsite"));
            QCOMPARE(res.title, QStringLiteral("Great Series"));
            QCOMPARE(res.author, QStringLiteral("TestCircle (TestArtist)"));
            QCOMPARE(res.titles, QStringList({QStringLiteral("First Chapter JP"), QStringLiteral("Second Chapter JP")}));
            QCOMPARE(res.dates, QStringList({QStringLiteral("2024-03-10"), QStringLiteral("2025-01-15")}));
        }

        // 2) Non-comic work_type ("SOU" voice work) filtered when comicOnly=true, and empty search returns []
        {
            const QByteArray voiceWork = "[{\"work_name\":\"Voice Drama\",\"work_type\":\"SOU\"}]";
            ScopedHttpTransport mock([&](const HttpRequest&, const OnlineCancelCheck&) {
                HttpResponse r;
                r.statusCode = 200;
                r.body = voiceWork;
                return r;
            });
            QVERIFY(!fetchDlsiteWork(QStringLiteral("RJ01000099"), /*comicOnly=*/true).has_value());
            QVERIFY(fetchDlsiteWork(QStringLiteral("RJ01000099"), /*comicOnly=*/false).has_value());
        }
        {
            ScopedHttpTransport emptyMock([](const HttpRequest&, const OnlineCancelCheck&) {
                HttpResponse r;
                r.statusCode = 200;
                r.body = "<div class=\"search_result_nothing\">該当する作品はありません</div>";
                return r;
            });
            QVERIFY(searchDlsite(QStringLiteral("Nonexistent Title")).empty());
        }
    }

    void kobo_series_aria_jsonld_and_empty_error() {
        // 1) JSON-LD ItemList extraction
        const QByteArray koboJsonLd =
            "<html><script type=\"application/ld+json\">"
            "{\"@type\":\"ItemList\",\"itemListElement\":["
            "{\"item\":{\"name\":\"Vol 1 &amp; Start\"}},"
            "{\"item\":{\"name\":\"Vol 2 Finish\"}}"
            "]}</script></html>";
        {
            ScopedHttpTransport mock([&](const HttpRequest&, const OnlineCancelCheck&) {
                HttpResponse r;
                r.statusCode = 200;
                r.body = koboJsonLd;
                return r;
            });
            const SeriesListResult res = fetchKoboSeries(QStringLiteral("https://www.kobo.com/jp/ja/series/sample"));
            QCOMPARE(res.source, QStringLiteral("Rakuten Kobo JP"));
            QCOMPARE(res.titles, QStringList({QStringLiteral("Vol 1 & Start"), QStringLiteral("Vol 2 Finish")}));
        }

        // 2) aria-label + 巻 extraction
        const QByteArray koboAria =
            "<a aria-label=\"Story Two\">x 巻 2</a><a aria-label=\"Story One\">x 巻 1</a>";
        {
            ScopedHttpTransport mock([&](const HttpRequest&, const OnlineCancelCheck&) {
                HttpResponse r;
                r.statusCode = 200;
                r.body = koboAria;
                return r;
            });
            const SeriesListResult res = fetchKoboSeries(QStringLiteral("https://www.kobo.com/jp/ja/series/aria"));
            QCOMPARE(res.titles, QStringList({QStringLiteral("Story One"), QStringLiteral("Story Two")}));
        }

        // 3) Empty Kobo page raises helpful OnlineError
        {
            ScopedHttpTransport emptyMock([](const HttpRequest&, const OnlineCancelCheck&) {
                HttpResponse r;
                r.statusCode = 200;
                r.body = "<html><body>No list here</body></html>";
                return r;
            });
            bool failed = false;
            try {
                (void)fetchKoboSeries(QStringLiteral("https://www.kobo.com/jp/ja/series/empty"));
            } catch (const OnlineError&) {
                failed = true;
            }
            QVERIFY(failed);
        }
    }

    void wikipedia_public_route_chapter_table_and_errors() {
        // Mirrors test_research.ResearchTest.test_wiki_public_route & test_wiki_order_and_errors
        const WikiLookup req{QStringLiteral("Blue & Green"), QStringLiteral("Private"), false};
        QCOMPARE(req.url(), QStringLiteral("https://en.wikipedia.org/wiki/List_of_Blue_%26_Green_chapters"));

        for (const QString& bad : {QString(), QStringLiteral("https://example.org/1"),
                                   QStringLiteral("A#x"), QStringLiteral("foo?x"),
                                   QStringLiteral("D:\\private"), QStringLiteral("../a")}) {
            bool threw = false;
            try {
                (void)WikiLookup{bad, {}, false}.url();
            } catch (const mma::diag::AppError&) {
                threw = true;
            }
            QVERIFY2(threw, qPrintable(bad));
        }

        const QString first = QStringLiteral("<ol start=\"1\"><li>\"Star\"<i lang=\"ja-Latn\">Hoshi</i></li><li>\"Moon\"</li></ol>");
        const QString last = QStringLiteral("<ol start=\"3\"><li>\"Sun &amp; Sea\"</li></ol>");

        std::vector<HttpRequest> lastSeen;
        auto fetchPart = [&](const QString& part, int status = 200) -> Catalog {
            lastSeen.clear();
            const QByteArray html =
                (QStringLiteral("<ol start=\"1\"><li>\"Outside\"</li></ol><table class=\"wikitable\">") +
                 part + QStringLiteral("</table><ol class=\"references\"><li>Notes</li></ol>"))
                    .toUtf8();
            ScopedHttpTransport mock([&](const HttpRequest& r, const OnlineCancelCheck&) {
                lastSeen.push_back(r);
                HttpResponse resp;
                resp.statusCode = status;
                resp.body = html;
                return resp;
            });
            return fetchWikiCatalog(WikiLookup{QStringLiteral("Manga"), QStringLiteral("PrivateAuthor"), true});
        };

        const Catalog cat = fetchPart(last + first);
        QCOMPARE(lastSeen.size(), std::size_t{1});
        // PrivateAuthor MUST NEVER leak into the Wikipedia HTTP request!
        QVERIFY(!lastSeen[0].url.contains(QStringLiteral("PrivateAuthor")));
        QCOMPARE(cat.titles, QStringList({QStringLiteral("Hoshi"), QStringLiteral("Moon"), QStringLiteral("Sun & Sea")}));
        QCOMPARE(cat.unit, QStringLiteral("Глава"));

        // Empty, gap (start="4"), and duplicate conflict must all fail
        QString gapLast = last;
        gapLast.replace(QStringLiteral("start=\"3\""), QStringLiteral("start=\"4\""));
        QString conflictFirst = first;
        conflictFirst.replace(QStringLiteral("Moon"), QStringLiteral("Rain"));
        for (const QString& badPart : {QString(), first + gapLast, first + conflictFirst}) {
            bool threw = false;
            try {
                (void)fetchPart(badPart);
            } catch (const mma::diag::AppError&) {
                threw = true;
            }
            QVERIFY(threw);
        }

        // HTTP error statuses (301, 404, 429, 500)
        for (int st : {301, 404, 429, 500}) {
            bool threw = false;
            try {
                (void)fetchPart(first, st);
            } catch (const mma::diag::AppError&) {
                threw = true;
            }
            QVERIFY(threw);
        }
    }

    void mangaupdates_search_details_vote_sorted_categories_and_empty() {
        const QByteArray searchJson =
            "{\"results\":[{\"record\":{\"series_id\":42,\"title\":\"Night Story\",\"year\":\"2024\"}}]}";
        const QByteArray detailJson =
            "{\"title\":\"Night Story\",\"authors\":[{\"name\":\"Mika\"}],"
            "\"associated\":[{\"title\":\"夜の物語\"}],"
            "\"related_series\":[{\"relation_type\":\"Sequel\",\"related_series_name\":\"Night Story 2\"}],"
            "\"genres\":[{\"genre\":\"Fantasy\"}],"
            "\"categories\":[{\"category\":\"Time Travel\",\"votes\":40},{\"category\":\"Magic\",\"votes\":120}],"
            "\"year\":\"2024\",\"url\":\"https://www.mangaupdates.com/series/42\"}";

        int step = 0;
        {
            ScopedHttpTransport mock([&](const HttpRequest&, const OnlineCancelCheck&) {
                HttpResponse r;
                r.statusCode = 200;
                r.body = (step++ == 0) ? searchJson : detailJson;
                return r;
            });
            const auto hits = searchMangaUpdates(QStringLiteral("Night Story"));
            QCOMPARE(hits.size(), std::size_t{1});
            QCOMPARE(hits[0].extra, QStringList({QStringLiteral("42")}));

            const OnlineHit detail = fetchMangaUpdatesSeries(QStringLiteral("42"));
            QCOMPARE(detail.author, QStringLiteral("Mika"));
            QCOMPARE(detail.titleJp, QStringLiteral("夜の物語"));
            QVERIFY(detail.extra.contains(QStringLiteral("Sequel: Night Story 2")));
            QCOMPARE(detail.tags.mid(0, 3),
                     QStringList({QStringLiteral("Fantasy"), QStringLiteral("Magic"), QStringLiteral("Time Travel")}));
        }

        // Empty response
        {
            ScopedHttpTransport emptyMock([](const HttpRequest&, const OnlineCancelCheck&) {
                HttpResponse r;
                r.statusCode = 200;
                r.body = "{\"results\":[]}";
                return r;
            });
            QVERIFY(searchMangaUpdates(QStringLiteral("NoMatch")).empty());
        }
    }

    void mangadex_search_alt_titles_authors_tags_and_empty() {
        const QByteArray mdJson =
            "{\"data\":[{\"id\":\"abc-123\","
            "\"attributes\":{\"title\":{\"en\":\"Sample Web Manga\"},"
            "\"altTitles\":[{\"ja\":\"サンプル漫画\"}],\"year\":2025,"
            "\"tags\":[{\"attributes\":{\"name\":{\"en\":\"Comedy\"}}}]},"
            "\"relationships\":[{\"type\":\"author\",\"attributes\":{\"name\":\"Mika Author\"}}]}]}";
        {
            ScopedHttpTransport mock([&](const HttpRequest&, const OnlineCancelCheck&) {
                HttpResponse r;
                r.statusCode = 200;
                r.body = mdJson;
                return r;
            });
            const auto hits = searchMangaDex(QStringLiteral("Sample Web Manga"));
            QCOMPARE(hits.size(), std::size_t{1});
            QCOMPARE(hits[0].source, QStringLiteral("MangaDex"));
            QCOMPARE(hits[0].author, QStringLiteral("Mika Author"));
            QCOMPARE(hits[0].titleJp, QStringLiteral("サンプル漫画"));
            QCOMPARE(hits[0].date, QStringLiteral("2025"));
            QVERIFY(hits[0].tags.contains(QStringLiteral("Comedy")));
        }

        // Empty response
        {
            ScopedHttpTransport emptyMock([](const HttpRequest&, const OnlineCancelCheck&) {
                HttpResponse r;
                r.statusCode = 200;
                r.body = "{\"data\":[]}";
                return r;
            });
            QVERIFY(searchMangaDex(QStringLiteral("EmptyQuery")).empty());
        }
    }

    void anilist_graphql_relations_spoiler_rank_filter_and_empty() {
        const QByteArray alJson =
            "{\"data\":{\"Page\":{\"media\":[{\"id\":99,\"siteUrl\":\"https://anilist.co/manga/99\","
            "\"genres\":[\"Adventure\",\"Fantasy\"],"
            "\"tags\":[{\"name\":\"Elf\",\"rank\":92,\"isMediaSpoiler\":false},"
            "{\"name\":\"Secret Ending\",\"rank\":88,\"isMediaSpoiler\":true},"
            "{\"name\":\"Minor Tag\",\"rank\":35,\"isMediaSpoiler\":false}],"
            "\"title\":{\"romaji\":\"Sousou no Frieren\",\"english\":\"Frieren\",\"native\":\"葬送のフリーレン\"},"
            "\"startDate\":{\"year\":2020,\"month\":4,\"day\":28},"
            "\"staff\":{\"edges\":[{\"role\":\"Story\",\"node\":{\"name\":{\"full\":\"Kanehito Yamada\"}}}]},"
            "\"relations\":{\"edges\":[{\"relationType\":\"SIDE_STORY\",\"node\":{\"type\":\"MANGA\",\"title\":{\"romaji\":\"Frieren Anthology\"}}}]}}]}}}";
        {
            ScopedHttpTransport mock([&](const HttpRequest&, const OnlineCancelCheck&) {
                HttpResponse r;
                r.statusCode = 200;
                r.body = alJson;
                return r;
            });
            const auto hits = searchAniList(QStringLiteral("Frieren"));
            QCOMPARE(hits.size(), std::size_t{1});
            QCOMPARE(hits[0].author, QStringLiteral("Kanehito Yamada"));
            QCOMPARE(hits[0].date, QStringLiteral("2020-04-28"));
            QVERIFY(hits[0].extra.contains(QStringLiteral("SIDE_STORY: Frieren Anthology")));
            QVERIFY(hits[0].tags.contains(QStringLiteral("Elf")));
            QVERIFY(hits[0].tags.contains(QStringLiteral("Fantasy")));
            QVERIFY(!hits[0].tags.contains(QStringLiteral("Secret Ending")));
            QVERIFY(!hits[0].tags.contains(QStringLiteral("Minor Tag")));
        }

        // Empty response
        {
            ScopedHttpTransport emptyMock([](const HttpRequest&, const OnlineCancelCheck&) {
                HttpResponse r;
                r.statusCode = 200;
                r.body = "{\"data\":{\"Page\":{\"media\":[]}}}";
                return r;
            });
            QVERIFY(searchAniList(QStringLiteral("Nothing")).empty());
        }
    }

    void bookwalker_jp_html_parsing_and_empty() {
        const QByteArray bwHtml =
            "<h3 class=\"t-o-heading-book-title --heading3\">"
            "<a href=\"https://bookwalker.jp/de1234/\">葬送のフリーレン</a></h3>"
            "<p class=\"t-c-tile-card__info --author\">著：山田鐘人 他</p>"
            "<p class=\"t-c-tile-card__info --label\">少年サンデーコミックス</p>";
        {
            ScopedHttpTransport mock([&](const HttpRequest&, const OnlineCancelCheck&) {
                HttpResponse r;
                r.statusCode = 200;
                r.body = bwHtml;
                return r;
            });
            const auto hits = searchBookWalkerJp(QStringLiteral("葬送のフリーレン"));
            QCOMPARE(hits.size(), std::size_t{1});
            QCOMPARE(hits[0].source, QStringLiteral("BookWalker JP"));
            QCOMPARE(hits[0].author, QStringLiteral("山田鐘人"));
            QCOMPARE(hits[0].series, QStringLiteral("少年サンデーコミックス"));
            QCOMPARE(hits[0].titleJp, QStringLiteral("葬送のフリーレン"));
        }

        // Empty response
        {
            ScopedHttpTransport emptyMock([](const HttpRequest&, const OnlineCancelCheck&) {
                HttpResponse r;
                r.statusCode = 200;
                r.body = "<html><body>No books</body></html>";
                return r;
            });
            QVERIFY(searchBookWalkerJp(QStringLiteral("Empty")).empty());
        }
    }

    void fetch_series_from_url_dispatcher() {
        // Wikipedia URL route
        const QByteArray wikiHtml =
            "<table class=\"wikitable\"><ol start=\"1\"><li>\"One\"</li><li>\"Two\"</li></ol></table>";
        {
            ScopedHttpTransport mock([&](const HttpRequest&, const OnlineCancelCheck&) {
                HttpResponse r;
                r.statusCode = 200;
                r.body = wikiHtml;
                return r;
            });
            const SeriesListResult res = fetchSeriesFromUrl(
                QStringLiteral("https://en.wikipedia.org/wiki/List_of_Sample_Manga_chapters"));
            QCOMPARE(res.source, QStringLiteral("Wikipedia"));
            QCOMPARE(res.titles, QStringList({QStringLiteral("One"), QStringLiteral("Two")}));
        }

        // Unsupported / invalid URLs raise clear OnlineError
        for (const QString& bad : {QStringLiteral("not-a-url"), QStringLiteral("https://unknown.example/series/1")}) {
            bool threw = false;
            try {
                (void)fetchSeriesFromUrl(bad);
            } catch (const OnlineError&) {
                threw = true;
            }
            QVERIFY(threw);
        }
    }

    void japanese_retail_stores_parsers_and_series_dispatch() {
        // 1) BookWalker JP extracts release date + seriesUrl and fetchSeriesFromUrl dispatches bookwalker.jp
        const QByteArray bwSearchHtml =
            QStringLiteral(
                "<h3 class=\"t-o-heading-book-title\"><a href=\"https://bookwalker.jp/de101/\">サンプル 1</a></h3>"
                "<p class=\"t-c-tile-card__info --author\">著：山田</p>"
                "<a href=\"/series/358146/\">シリーズ一覧</a>"
                "<p>配信開始日：2024年5月10日</p>")
                .toUtf8();
        {
            ScopedHttpTransport mock([&](const HttpRequest&, const OnlineCancelCheck&) {
                HttpResponse r;
                r.statusCode = 200;
                r.body = bwSearchHtml;
                return r;
            });
            const auto hits = searchBookWalkerJp(QStringLiteral("サンプル"));
            QCOMPARE(hits.size(), std::size_t{1});
            QCOMPARE(hits[0].date, QStringLiteral("2024-05-10"));
            QCOMPARE(hits[0].seriesUrl, QStringLiteral("https://bookwalker.jp/series/358146/"));
        }

        const QByteArray bwSeriesHtml =
            QStringLiteral(
                "<h1>サンプルシリーズ</h1>"
                "<h3 class=\"t-o-heading-book-title\"><a href=\"https://bookwalker.jp/de102/\">サンプル 2</a></h3>"
                "<p>配信開始日：2024年11月02日</p>"
                "<h3 class=\"t-o-heading-book-title\"><a href=\"https://bookwalker.jp/de101/\">サンプル 1</a></h3>"
                "<p>配信開始日：2024年5月10日</p>")
                .toUtf8();
        {
            ScopedHttpTransport mock([&](const HttpRequest&, const OnlineCancelCheck&) {
                HttpResponse r;
                r.statusCode = 200;
                r.body = bwSeriesHtml;
                return r;
            });
            const SeriesListResult s = fetchSeriesFromUrl(QStringLiteral("https://bookwalker.jp/series/358146/"));
            QCOMPARE(s.source, QStringLiteral("BookWalker JP"));
            QCOMPARE(s.title, QStringLiteral("サンプルシリーズ"));
            QCOMPARE(s.titles, QStringList({QStringLiteral("サンプル 1"), QStringLiteral("サンプル 2")}));
            QCOMPARE(s.dates, QStringList({QStringLiteral("2024-05-10"), QStringLiteral("2024-11-02")}));
        }

        // 2) Rakuten Kobo JP search extracts title, author, date
        const QByteArray koboHtml =
            QStringLiteral(
                "<script type=\"application/ld+json\">"
                "{\"@type\":\"ItemList\",\"itemListElement\":[{"
                "\"item\":{\"name\":\"テスト漫画 1\",\"url\":\"/jp/ja/ebook/test-1\","
                "\"author\":{\"name\":\"黒戸\"},\"datePublished\":\"2024-04-12\"}"
                "}]}</script>")
                .toUtf8();
        {
            ScopedHttpTransport mock([&](const HttpRequest&, const OnlineCancelCheck&) {
                HttpResponse r;
                r.statusCode = 200;
                r.body = koboHtml;
                return r;
            });
            const auto hits = searchKoboJp(QStringLiteral("テスト漫画"));
            QCOMPARE(hits.size(), std::size_t{1});
            QCOMPARE(hits[0].source, QStringLiteral("Rakuten Kobo JP"));
            QCOMPARE(hits[0].author, QStringLiteral("黒戸"));
            QCOMPARE(hits[0].date, QStringLiteral("2024-04-12"));
            QCOMPARE(hits[0].url, QStringLiteral("https://www.kobo.com/jp/ja/ebook/test-1"));
        }

        // 3) Melonbooks search extracts title, circle, release date
        const QByteArray melonHtml =
            QStringLiteral(
                "<div class=\"item\"><a href=\"/detail/detail.php?product_id=123456\">テスト同人誌</a>"
                "<p class=\"circle\">テストサークル</p><p>発売日：2024/08/12</p></div>")
                .toUtf8();
        {
            ScopedHttpTransport mock([&](const HttpRequest&, const OnlineCancelCheck&) {
                HttpResponse r;
                r.statusCode = 200;
                r.body = melonHtml;
                return r;
            });
            const auto hits = searchMelonbooks(QStringLiteral("テスト同人誌"));
            QCOMPARE(hits.size(), std::size_t{1});
            QCOMPARE(hits[0].source, QStringLiteral("Melonbooks"));
            QCOMPARE(hits[0].author, QStringLiteral("テストサークル"));
            QCOMPARE(hits[0].date, QStringLiteral("2024-08-12"));
        }

        // 4) DoujinLabo (FANZA mirror) extracts title, circle, release date
        const QByteArray laboHtml =
            QStringLiteral(
                "<div class=\"card\"><a href=\"/work/d_987654\">テスト作品</a>"
                "<span class=\"circle\">サークルA</span><span>配信開始日 2024-07-03</span></div>")
                .toUtf8();
        {
            ScopedHttpTransport mock([&](const HttpRequest&, const OnlineCancelCheck&) {
                HttpResponse r;
                r.statusCode = 200;
                r.body = laboHtml;
                return r;
            });
            const auto hits = searchDoujinLabo(QStringLiteral("テスト作品"));
            QCOMPARE(hits.size(), std::size_t{1});
            QCOMPARE(hits[0].source, QStringLiteral("DoujinLabo"));
            QCOMPARE(hits[0].author, QStringLiteral("サークルA"));
            QCOMPARE(hits[0].date, QStringLiteral("2024-07-03"));
        }

        // 5) DLsite Books (BJ...) commercial manga search
        {
            ScopedHttpTransport mock([&](const HttpRequest& req, const OnlineCancelCheck&) {
                HttpResponse r;
                r.statusCode = 200;
                if (req.url.contains(QStringLiteral("/books/fsr/"))) {
                    r.body = "<div id=\"search_result_list\"><a href=\"/books/work/=/product_id/BJ01234567.html\">BJ01234567</a></div>";
                } else if (req.url.contains(QStringLiteral("/books/api/=/product.json"))) {
                    r.body =
                        "[{\"work_name\":\"Commercial Manga 1\",\"maker_name\":\"Publisher\",\"work_type\":\"MNG\","
                        "\"regist_date\":\"2024-06-01 00:00:00\",\"series_id\":\"SRI999\",\"series_name\":\"CommSeries\"}]";
                } else {
                    r.statusCode = 404;
                }
                return r;
            });
            const auto hits = searchDlsiteBooks(QStringLiteral("Commercial Manga"));
            QCOMPARE(hits.size(), std::size_t{1});
            QCOMPARE(hits[0].rjCode, QStringLiteral("BJ01234567"));
            QCOMPARE(hits[0].date, QStringLiteral("2024-06-01"));
            QVERIFY(hits[0].seriesUrl.contains(QStringLiteral("/books/works/series/")));
        }
    }
};

QTEST_MAIN(TestOnlineCatalogsF05)
#include "test_online_catalogs_f05.moc"
