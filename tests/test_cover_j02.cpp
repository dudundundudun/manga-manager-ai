#include "core/vision_identity.hpp"
#include "core/authors.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/online.hpp"
#include <QDir>
#include <QTemporaryDir>
#include <QUrl>
#include <QtTest>
#include <algorithm>

using namespace mma::core;

class CoverJ02 : public QObject {
    Q_OBJECT
    QTemporaryDir temp_;
    Item book_;

private slots:
    void initTestCase() {
        QVERIFY(temp_.isValid());
        const auto root = normalizeWinPath(temp_.filePath("Library"));
        const auto chapter = winJoinPath(root, "Rain");
        QVERIFY(QDir().mkpath(chapter));
        for (int i = 1; i <= 5; ++i) {
            QImage image(64, 64, QImage::Format_RGB32);
            image.fill(QColor(i * 40, 10, 15));
            QVERIFY(image.save(winJoinPath(chapter, QString::number(i) + ".png")));
        }
        const auto scan = scanLibrary({root});
        QCOMPARE(scan.items.size(), std::size_t{1});
        book_ = scan.items.front();
    }

    void coverAndColophonStayLocalUntilConfirmed() {
        Store store(temp_.filePath("profile/index.db"));
        store.updateItemSnapshot(book_);
        int requests = 0;
        const HttpTransport http = [&](const HttpRequest&, const OnlineCancelCheck&) {
            ++requests;
            return HttpResponse{200, "<html></html>", {}, false, false};
        };
        ScopedHttpTransport guard(http);
        QList<int> selected;
        const auto hint = readCover(book_, [&](const QImage& page, const QString&, const VisionCheck&) {
            const int index = page.pixelColor(0, 0).red() / 40;
            selected.append(index);
            if (index == 1) return QStringLiteral("{\"title_jp\":\"雨の庭\",\"circle\":\"空\"}");
            if (index == 4) return QStringLiteral("{\"author\":\"山田\"}");
            return QStringLiteral("{\"title_jp\":\"別の本\"}");
        }, false, false, {}, http);
        std::sort(selected.begin(), selected.end());
        QCOMPARE(selected, (QList<int>{1,4,5}));
        QCOMPARE(requests, 0);
        QCOMPARE(hint.titleJp, QStringLiteral("雨の庭"));
        QCOMPARE(hint.circle, QStringLiteral("空"));
        QCOMPARE(hint.author, QStringLiteral("山田"));
        QVERIFY(hint.evidence.join(' ').contains("別の本"));
        QVERIFY(store.decisions().empty());
        QVERIFY(!store.getWorkMeta(book_.uid));
        applyCoverHint(store, book_, hint);
        const auto visible = applyEffectiveItems(store.items(), store.decisions());
        QCOMPARE(visible.front().title, book_.title);
        QVERIFY(visible.front().author.contains(hint.author));
        const auto meta = store.getWorkMeta(book_.uid);
        QVERIFY(meta);
        QCOMPARE(meta->titleJp, hint.titleJp);
        for (const auto& page : book_.pages)
            QCOMPARE(hashFile(winJoinPath(book_.path, page.name)), page.digest);
    }

    void keepManualFieldsAndRequireExplicitReplacement() {
        Store store(temp_.filePath("profile/manual.db"));
        store.updateItemSnapshot(book_);
        const JsonObject fields{{"author","Редактор"}, {"title","Дождь"}, {"translator","Моя группа"}};
        store.decide("edit", book_.uid, JsonValue(JsonObject{{"digest",book_.digest}, {"fields",fields}}));
        WorkMetaPatch patch;
        patch.note = "Сохранить";
        store.saveWorkMeta(book_.uid,patch);
        const CoverHint hint{"雨の庭", {}, "山田", {}};
        auto visible = applyEffectiveItems(store.items(), store.decisions());
        applyCoverHint(store, visible.front(), hint);
        visible = applyEffectiveItems(store.items(), store.decisions());
        QCOMPARE(visible.front().author, QStringLiteral("Редактор"));
        QCOMPARE(visible.front().title, QStringLiteral("Дождь"));
        applyCoverHint(store, visible.front(), hint, true);
        visible = applyEffectiveItems(store.items(), store.decisions());
        QCOMPARE(visible.front().title, hint.titleJp);
        QCOMPARE(visible.front().author, hint.author);
        QCOMPARE(visible.front().translator, QStringLiteral("Моя группа"));
        const auto meta = store.getWorkMeta(book_.uid);
        QVERIFY(meta);
        QCOMPARE(meta->note, QStringLiteral("Сохранить"));
    }

    void catalogConsentIsPerSiteAndNoImageLeavesTheMachine() {
        const VisionAsk ask = [](const QImage&, const QString&, const VisionCheck&) {
            return QStringLiteral("{\"title_jp\":\"雨の庭\"}");
        };
        QList<HttpRequest> requests;
        const HttpTransport http = [&](const HttpRequest& req, const OnlineCancelCheck&) {
            requests.push_back(req);
            return HttpResponse{200, "<html></html>", {}, false, false};
        };
        ScopedHttpTransport guard(http);
        for (bool dlsite : {true, false}) {
            requests.clear();
            readCover(book_, ask, dlsite, !dlsite, {}, http);
            QVERIFY(!requests.isEmpty());
            for (const auto& req : requests) {
                const auto host = QUrl(req.url).host();
                QVERIFY2(host.endsWith(dlsite ? "dlsite.com" : "e-hentai.org"), qPrintable(req.url));
                QVERIFY(!req.body.contains("data:image"));
                QVERIFY(!req.body.contains(book_.path.toUtf8()));
                QVERIFY(!req.url.contains(book_.path));
            }
        }
    }
};

QTEST_GUILESS_MAIN(CoverJ02)
#include "test_cover_j02.moc"
