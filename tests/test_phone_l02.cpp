#include "core/builder.hpp"
#include "core/json_codec.hpp"
#include "core/phone_opds.hpp"
#include "core/phone_session.hpp"
#include "core/phone_transport.hpp"
#include "core/planner.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"
#include "core/zip_reader.hpp"
#include "ui/main_window.hpp"
#include "ui/phone_dialog.hpp"

#include <QColor>
#include <QDir>
#include <QEventLoop>
#include <QFile>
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
    quint16 nextPort = 49200;
    int networksCalls = 0;
    int listenCalls = 0;
    int stopCalls = 0;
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

    QList<PhoneNetwork> networks() const override {
        ++state_->networksCalls;
        return state_->available;
    }

    quint16 listen(const PhoneNetwork& network, Handler handler) override {
        ++state_->listenCalls;
        if (!handler || !isPhoneNetwork(network) || !state_->available.contains(network)) return 0;
        state_->listening = true;
        state_->handler = std::move(handler);
        return state_->nextPort;
    }

    void stop() override {
        ++state_->stopCalls;
        state_->listening = false;
        state_->handler = {};
    }

private:
    std::shared_ptr<FakeTransportState> state_;
};

void savePng(const QString& path, const QSize& sz, const QColor& color, const QString& comment = {}) {
    QImage img(sz, QImage::Format_RGB32);
    img.fill(color);
    if (!comment.isEmpty()) {
        img.setText(QStringLiteral("Comment"), comment);
    }
    QVERIFY(img.save(path, "PNG"));
}

struct ChapterSpec {
    QString folderName;
    std::vector<std::pair<QSize, QColor>> pages;
};

JsonObject publishWork(Store& store,
                       const QString& srcRoot,
                       const QString& targetRoot,
                       const QString& author,
                       const QString& title,
                       const std::vector<ChapterSpec>& chapters,
                       const QString& archiveExt,
                       bool archiveOnly,
                       const QString& comment = {}) {
    QStringList chapterDirs;
    for (const auto& ch : chapters) {
        const QString chDir = winJoinPath(srcRoot, ch.folderName);
        QDir().mkpath(chDir);
        for (std::size_t i = 0; i < ch.pages.size(); ++i) {
            savePng(winJoinPath(chDir, QStringLiteral("%1.png").arg(static_cast<int>(i + 1), 3, 10, QLatin1Char('0'))),
                    ch.pages[i].first, ch.pages[i].second, comment);
        }
        chapterDirs.append(chDir);
    }

    ScanOptions scanOpts;
    scanOpts.target = targetRoot;
    scanOpts.fast = false;
    const ScanReport rep = scanLibrary({srcRoot}, scanOpts);

    std::vector<Item> items;
    for (const QString& dir : chapterDirs) {
        for (const Item& it : rep.items) {
            if (winPathsEqual(it.path, dir)) {
                items.push_back(it);
                break;
            }
        }
    }
    if (items.size() != chapters.size()) return {};

    Series s = customSeries(title, author, items);
    PlanOptions planOpts;
    planOpts.archive = archiveExt;
    planOpts.archiveOnly = archiveOnly;
    planOpts.authorFolder = QStringLiteral("AuthorOut");
    planOpts.minDigits = 3;
    QString safeOut = title;
    for (QChar ch : QStringLiteral("<>:\"/\\|?*")) safeOut.replace(ch, QLatin1Char('_'));
    JsonObject plan = makePlan(s, {srcRoot}, targetRoot, safeOut, planOpts);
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

struct ParsedOpdsEntry {
    QString id;
    QString title;
    QString author;
    QString imageHref;
    QString thumbHref;
    QString pseHref;
    int pseCount = 0;
    QString acqHref;
    QString acqType;
};

}  // namespace

class TestPhoneL02 : public QObject {
    Q_OBJECT

private slots:
    void browser_reader_selected_works_covers_chapters_and_isolation() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString src1 = tmp.filePath(QStringLiteral("src1"));
        const QString src2 = tmp.filePath(QStringLiteral("src2"));
        const QString src3 = tmp.filePath(QStringLiteral("src3"));
        const QString targetDir = tmp.filePath(QStringLiteral("ready"));
        const QString dbPath = tmp.filePath(QStringLiteral("profile/manga_manager_ai.db"));
        QDir().mkpath(src1);
        QDir().mkpath(src2);
        QDir().mkpath(src3);
        QDir().mkpath(targetDir);
        QDir().mkpath(winParentPath(dbPath));

        Store store(dbPath);
        const QString secretTag = QStringLiteral("SecretPathTag");
        const JsonObject plan1 = publishWork(
            store, src1, targetDir,
            QStringLiteral("Aki"), QStringLiteral("Moon & <Stars>"),
            {
                {QStringLiteral("[Aki] Moon 01"),
                 {{QSize(900, 1200), QColor(200, 30, 40)}, {QSize(64, 96), QColor(30, 190, 60)}}},
                {QStringLiteral("[Aki] Moon 02"),
                 {{QSize(64, 96), QColor(40, 60, 210)}, {QSize(140, 80), QColor(210, 180, 30)}}},
            },
            QString(), false, secretTag);
        const JsonObject plan2 = publishWork(
            store, src2, targetDir,
            QStringLiteral("Ren"), QStringLiteral("夜空の旅"),
            {{QStringLiteral("[Ren] Yozora 01"),
              {{QSize(64, 96), QColor(90, 40, 180)}, {QSize(64, 96), QColor(40, 160, 160)}}}},
            QStringLiteral(".cbz"), true, secretTag);
        const JsonObject plan3 = publishWork(
            store, src3, targetDir,
            QStringLiteral("Kuro"), QStringLiteral("Private Unselected"),
            {{QStringLiteral("[Kuro] Hidden 01"),
              {{QSize(64, 96), QColor(10, 10, 10)}}}},
            QString(), false, secretTag);
        QVERIFY(!plan1.empty());
        QVERIFY(!plan2.empty());
        QVERIFY(!plan3.empty());

        // Remove source folder of archive-only book 2 to verify offline-source reading.
        QVERIFY(QDir(src2).removeRecursively());

        const PhoneNetwork wifi{QStringLiteral("Wi-Fi"), QHostAddress(QStringLiteral("192.168.20.5")), 24, 4};
        const QHostAddress phone(QStringLiteral("192.168.20.44"));
        const QByteArray host = "192.168.20.5:49200";
        auto state = std::make_shared<FakeTransportState>();
        state->available = {wifi};
        qint64 nowMs = 1'700'000'000'000LL;

        PhoneSession session(
            std::make_unique<FakePhoneTransport>(state),
            []() { return true; },
            [&]() { return nowMs; });

        // Share ONLY plan1 and plan2; plan3 stays excluded; OPDS stays OFF by default.
        session.start(std::vector<JsonObject>{plan1, plan2}, wifi, 15);
        QVERIFY(session.active());
        QCOMPARE(session.sharedBookCount(), 2);
        QVERIFY(!session.opdsEnabled());
        QVERIFY(session.opdsUrl().isEmpty());
        QVERIFY(session.opdsPassword().isEmpty());

        // Landing HTML exposes shelf + D08-D10 reader controls (single/spread/webtoon/RTL/zoom/chapters) with zero leaks.
        const QByteArray html = state->request(phone, httpReq("GET", host, "/"));
        QVERIFY(headOf(html).startsWith("HTTP/1.1 200 OK"));
        QVERIFY(html.contains("id=\"shelf\""));
        QVERIFY(html.contains("id=\"mSingle\""));
        QVERIFY(html.contains("id=\"mSpread\""));
        QVERIFY(html.contains("id=\"mWebtoon\""));
        QVERIFY(html.contains("id=\"dirBtn\""));
        QVERIFY(html.contains("id=\"zIn\""));
        QVERIFY(html.contains("id=\"chapterSel\""));
        QVERIFY(html.contains("IntersectionObserver"));
        QVERIFY(!html.contains("Private Unselected"));
        QVERIFY(!html.contains("Moon & <Stars>"));
        QVERIFY(!html.contains("SecretPathTag"));

        // Unauthenticated OPDS returns 401 without Basic challenge when OPDS is disabled.
        const QByteArray opdsOffRes = state->request(phone, httpReq("GET", host, "/opds"));
        QVERIFY(headOf(opdsOffRes).startsWith("HTTP/1.1 401"));
        QVERIFY(!headOf(opdsOffRes).contains("WWW-Authenticate"));

        // Pair via one-time QR code.
        const QByteArray inv = session.invitation();
        const QByteArray code = inv.mid(inv.indexOf("/#") + 2);
        const QByteArray pairRes = state->request(
            phone, httpReq("POST", host, "/pair", "Authorization: Bearer " + code + "\r\n"));
        QVERIFY(headOf(pairRes).startsWith("HTTP/1.1 200 OK"));
        const QByteArray key = parseJson(bodyOf(pairRes))->asObject().value(QStringLiteral("key")).toString().toLatin1();
        const QByteArray auth = "Authorization: Bearer " + key + "\r\n";

        // GET /books returns strictly the 2 selected works (never book 3 or disk paths).
        const QByteArray booksRes = state->request(phone, httpReq("GET", host, "/books", auth));
        QVERIFY(headOf(booksRes).startsWith("HTTP/1.1 200 OK"));
        const QByteArray booksBody = bodyOf(booksRes);
        QVERIFY(!booksBody.contains("Private Unselected"));
        QVERIFY(!booksBody.contains("Kuro"));
        QVERIFY(!booksBody.contains(targetDir.toUtf8()));
        QVERIFY(!booksBody.contains(src1.toUtf8()));

        const auto parsedBooks = parseJson(booksBody);
        QVERIFY(parsedBooks.has_value() && parsedBooks->isObject());
        const auto& arr = parsedBooks->asObject().value(QStringLiteral("books")).asArray();
        QCOMPARE(arr.size(), std::size_t{2});
        const auto& b1 = arr[0].asObject();
        QCOMPARE(b1.value(QStringLiteral("id")).toInt64(0), qint64{1});
        QCOMPARE(b1.value(QStringLiteral("title")).toString(), QStringLiteral("Moon & <Stars>"));
        QCOMPARE(b1.value(QStringLiteral("author")).toString(), QStringLiteral("Aki"));
        QCOMPARE(b1.value(QStringLiteral("pages")).toInt64(0), qint64{4});
        QCOMPARE(b1.value(QStringLiteral("cover")).toString(), QStringLiteral("/book/1/cover"));
        const auto& chArr = b1.value(QStringLiteral("chapters")).asArray();
        QCOMPARE(chArr.size(), std::size_t{2});
        QCOMPARE(chArr[0].asObject().value(QStringLiteral("start")).toInt64(0), qint64{1});
        QCOMPARE(chArr[1].asObject().value(QStringLiteral("start")).toInt64(0), qint64{3});

        const auto& b2 = arr[1].asObject();
        QCOMPARE(b2.value(QStringLiteral("id")).toInt64(0), qint64{2});
        QCOMPARE(b2.value(QStringLiteral("title")).toString(), QStringLiteral("夜空の旅"));
        QCOMPARE(b2.value(QStringLiteral("pages")).toInt64(0), qint64{2});

        // Cover thumbnail is downscaled <= 680 px and stripped of PNG text metadata.
        const QByteArray cov1Res = state->request(phone, httpReq("GET", host, "/book/1/cover", auth));
        QVERIFY(headOf(cov1Res).startsWith("HTTP/1.1 200 OK"));
        const QByteArray cov1Bytes = bodyOf(cov1Res);
        QVERIFY(!cov1Bytes.contains("SecretPathTag"));
        QImage cov1;
        QVERIFY(cov1.loadFromData(cov1Bytes, "PNG"));
        QVERIFY(cov1.width() <= 680 && cov1.height() <= 680);
        QVERIFY(cov1.textKeys().isEmpty());
        QCOMPARE(cov1.pixelColor(10, 10), QColor(200, 30, 40));

        // Book 2 cover & page 2 served from archive-only CBZ without source folder.
        const QByteArray b2p2Res = state->request(phone, httpReq("GET", host, "/book/2/page/2", auth));
        QVERIFY(headOf(b2p2Res).startsWith("HTTP/1.1 200 OK"));
        QImage b2p2;
        QVERIFY(b2p2.loadFromData(bodyOf(b2p2Res), "PNG"));
        QCOMPARE(b2p2.pixelColor(10, 10), QColor(40, 160, 160));

        // Unselected work #3, invalid indices, and disabled OPDS all return 404.
        for (const QByteArray& bad : {
                 QByteArray("/book/3/cover"), QByteArray("/book/3/page/1"),
                 QByteArray("/book/0/cover"), QByteArray("/book/1/page/0"),
                 QByteArray("/book/1/page/5"), QByteArray("/opds"), QByteArray("/opds/books")}) {
            QVERIFY2(headOf(state->request(phone, httpReq("GET", host, bad, auth))).startsWith("HTTP/1.1 404"),
                     bad.constData());
        }
    }

    void opds_catalog_pse_cbz_basic_auth_xml_and_revocation() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString src1 = tmp.filePath(QStringLiteral("src1"));
        const QString src2 = tmp.filePath(QStringLiteral("src2"));
        const QString src3 = tmp.filePath(QStringLiteral("src3"));
        const QString targetDir = tmp.filePath(QStringLiteral("ready"));
        const QString dbPath = tmp.filePath(QStringLiteral("profile/manga_manager_ai.db"));
        QDir().mkpath(src1);
        QDir().mkpath(src2);
        QDir().mkpath(src3);
        QDir().mkpath(targetDir);
        QDir().mkpath(winParentPath(dbPath));

        Store store(dbPath);
        const QString secretTag = QStringLiteral("SecretOpdsTag");
        const JsonObject plan1 = publishWork(
            store, src1, targetDir,
            QStringLiteral("Aki & Co"), QStringLiteral("Moon & <Stars> \"Vol 1\""),
            {{QStringLiteral("[Aki] Moon 01"),
              {{QSize(800, 1000), QColor(200, 40, 50)},
               {QSize(64, 96), QColor(40, 190, 70)},
               {QSize(64, 96), QColor(50, 70, 210)},
               {QSize(64, 96), QColor(220, 180, 40)}}}},
            QString(), false, secretTag);
        const JsonObject plan2 = publishWork(
            store, src2, targetDir,
            QStringLiteral("Ren"), QStringLiteral("夜空の旅"),
            {{QStringLiteral("[Ren] Yozora 01"),
              {{QSize(64, 96), QColor(110, 50, 190)}, {QSize(64, 96), QColor(50, 170, 170)}}}},
            QStringLiteral(".cbz"), true, secretTag);
        const JsonObject plan3 = publishWork(
            store, src3, targetDir,
            QStringLiteral("Kuro"), QStringLiteral("Excluded Work"),
            {{QStringLiteral("[Kuro] Excluded 01"), {{QSize(64, 96), QColor(20, 20, 20)}}}},
            QString(), false, secretTag);
        QVERIFY(QDir(src2).removeRecursively());

        const PhoneNetwork wifi{QStringLiteral("Wi-Fi"), QHostAddress(QStringLiteral("192.168.30.5")), 24, 5};
        const QHostAddress tablet1(QStringLiteral("192.168.30.77"));
        const QHostAddress tablet2(QStringLiteral("192.168.30.78"));
        const QByteArray host = "192.168.30.5:49200";
        auto state = std::make_shared<FakeTransportState>();
        state->available = {wifi};
        qint64 nowMs = 1'700'000'000'000LL;

        PhoneSession session(
            std::make_unique<FakePhoneTransport>(state),
            []() { return true; },
            [&]() { return nowMs; });

        PhoneSessionOptions opts;
        opts.enableOpds = true;
        session.start(std::vector<JsonObject>{plan1, plan2}, wifi, 15, opts);
        QVERIFY(session.opdsEnabled());
        QCOMPARE(session.opdsUrl(), QByteArray("http://192.168.30.5:49200/opds"));
        QCOMPARE(session.opdsUsername(), QByteArray("reader"));
        const QByteArray opdsPass = session.opdsPassword();
        QCOMPARE(opdsPass.size(), 32);

        // 1) Basic Auth challenge on unauthenticated / bad credentials.
        const QByteArray unauth = state->request(tablet1, httpReq("GET", host, "/opds"));
        QVERIFY(headOf(unauth).startsWith("HTTP/1.1 401"));
        QVERIFY(headOf(unauth).contains("WWW-Authenticate: Basic realm=\"Manga Manager AI\""));

        const QByteArray wrongAuth = state->request(
            tablet1, httpReq("GET", host, "/opds", basicHeader("reader", "wrong-password")));
        QVERIFY(headOf(wrongAuth).startsWith("HTTP/1.1 401"));

        const QByteArray goodAuth = basicHeader("reader", opdsPass);

        // 2) OPDS 1.2 root navigation feed parses cleanly via QXmlStreamReader.
        const QByteArray rootRes = state->request(tablet1, httpReq("GET", host, "/opds", goodAuth));
        QVERIFY(headOf(rootRes).startsWith("HTTP/1.1 200 OK"));
        QVERIFY(headOf(rootRes).contains("application/atom+xml;profile=opds-catalog;kind=navigation"));
        const QByteArray rootXml = bodyOf(rootRes);
        QVERIFY(!rootXml.contains("Excluded Work"));
        QVERIFY(!rootXml.contains(targetDir.toUtf8()));
        {
            QXmlStreamReader xml(rootXml);
            bool foundSubsection = false;
            while (!xml.atEnd()) {
                xml.readNext();
                if (xml.isStartElement() && xml.name() == u"link" &&
                    xml.attributes().value(u"rel") == u"subsection" &&
                    xml.attributes().value(u"href") == u"/opds/books") {
                    foundSubsection = true;
                }
            }
            QVERIFY(!xml.hasError());
            QVERIFY(foundSubsection);
        }

        // Second device IP cannot reuse tablet1's OPDS Basic credentials.
        QVERIFY(headOf(state->request(tablet2, httpReq("GET", host, "/opds/books", goodAuth)))
                    .startsWith("HTTP/1.1 401"));

        // 3) OPDS 1.2 acquisition feed + OPDS-PSE 1.1 streaming metadata strictly for selected books.
        const QByteArray booksRes = state->request(tablet1, httpReq("GET", host, "/opds/books", goodAuth));
        QVERIFY(headOf(booksRes).startsWith("HTTP/1.1 200 OK"));
        QVERIFY(headOf(booksRes).contains("application/atom+xml;profile=opds-catalog;kind=acquisition"));
        const QByteArray booksXml = bodyOf(booksRes);
        QVERIFY(!booksXml.contains("Excluded Work"));
        QVERIFY(!booksXml.contains("Kuro"));
        QVERIFY(!booksXml.contains(targetDir.toUtf8()));

        std::vector<ParsedOpdsEntry> entries;
        {
            QXmlStreamReader xml(booksXml);
            ParsedOpdsEntry cur;
            bool inEntry = false;
            bool inAuthor = false;
            while (!xml.atEnd()) {
                xml.readNext();
                if (xml.isStartElement()) {
                    if (xml.name() == u"entry") {
                        inEntry = true;
                        cur = {};
                    } else if (inEntry && xml.name() == u"id") {
                        cur.id = xml.readElementText();
                    } else if (inEntry && xml.name() == u"title") {
                        cur.title = xml.readElementText();
                    } else if (inEntry && xml.name() == u"author") {
                        inAuthor = true;
                    } else if (inEntry && inAuthor && xml.name() == u"name") {
                        cur.author = xml.readElementText();
                    } else if (inEntry && xml.name() == u"link") {
                        const auto attrs = xml.attributes();
                        const QString rel = attrs.value(u"rel").toString();
                        const QString href = attrs.value(u"href").toString();
                        if (rel == u"http://opds-spec.org/image") cur.imageHref = href;
                        else if (rel == u"http://opds-spec.org/image/thumbnail") cur.thumbHref = href;
                        else if (rel == u"http://vaemendis.net/opds-pse/stream") {
                            cur.pseHref = href;
                            cur.pseCount = attrs.value(u"http://vaemendis.net/opds-pse/ns", u"count").toInt();
                        } else if (rel == u"http://opds-spec.org/acquisition") {
                            cur.acqHref = href;
                            cur.acqType = attrs.value(u"type").toString();
                        }
                    }
                } else if (xml.isEndElement()) {
                    if (xml.name() == u"author") inAuthor = false;
                    else if (xml.name() == u"entry") {
                        entries.push_back(cur);
                        inEntry = false;
                    }
                }
            }
            QVERIFY2(!xml.hasError(), qPrintable(xml.errorString()));
        }

        QCOMPARE(entries.size(), std::size_t{2});
        QCOMPARE(entries[0].title, QStringLiteral("Moon & <Stars> \"Vol 1\""));
        QCOMPARE(entries[0].author, QStringLiteral("Aki & Co"));
        QCOMPARE(entries[0].imageHref, QStringLiteral("/opds/book/1/cover"));
        QCOMPARE(entries[0].thumbHref, QStringLiteral("/opds/book/1/cover"));
        QCOMPARE(entries[0].pseHref, QStringLiteral("/opds/book/1/page/{pageNumber}"));
        QCOMPARE(entries[0].pseCount, 4);
        QCOMPARE(entries[0].acqHref, QStringLiteral("/opds/book/1/download.cbz"));
        QCOMPARE(entries[0].acqType, QStringLiteral("application/vnd.comicbook+zip"));

        QCOMPARE(entries[1].title, QStringLiteral("夜空の旅"));
        QCOMPARE(entries[1].pseCount, 2);
        QCOMPARE(entries[1].acqHref, QStringLiteral("/opds/book/2/download.cbz"));

        // 4) OPDS cover & OPDS-PSE 0-based page streaming (0..N-1).
        const QByteArray opdsCov = state->request(tablet1, httpReq("GET", host, "/opds/book/1/cover", goodAuth));
        QVERIFY(headOf(opdsCov).startsWith("HTTP/1.1 200 OK"));
        QVERIFY(!bodyOf(opdsCov).contains("SecretOpdsTag"));
        QImage opdsCovImg;
        QVERIFY(opdsCovImg.loadFromData(bodyOf(opdsCov), "PNG"));
        QVERIFY(opdsCovImg.width() <= 680 && opdsCovImg.height() <= 680);

        const QByteArray pse0 = state->request(tablet1, httpReq("GET", host, "/opds/book/1/page/0", goodAuth));
        QVERIFY(headOf(pse0).startsWith("HTTP/1.1 200 OK"));
        QImage pse0Img;
        QVERIFY(pse0Img.loadFromData(bodyOf(pse0), "PNG"));
        QCOMPARE(pse0Img.pixelColor(10, 10), QColor(200, 40, 50));

        const QByteArray pse3 = state->request(tablet1, httpReq("GET", host, "/opds/book/1/page/3", goodAuth));
        QVERIFY(headOf(pse3).startsWith("HTTP/1.1 200 OK"));
        QImage pse3Img;
        QVERIFY(pse3Img.loadFromData(bodyOf(pse3), "PNG"));
        QCOMPARE(pse3Img.pixelColor(10, 10), QColor(220, 180, 40));

        for (const QByteArray& badPse : {
                 QByteArray("/opds/book/1/page/4"), QByteArray("/opds/book/1/page/-1"),
                 QByteArray("/opds/book/1/page/00"), QByteArray("/opds/book/3/page/0"),
                 QByteArray("/opds/book/3/download.cbz")}) {
            QVERIFY2(headOf(state->request(tablet1, httpReq("GET", host, badPse, goodAuth))).startsWith("HTTP/1.1 404"),
                     badPse.constData());
        }

        // 5) HEAD + GET /opds/book/1/download.cbz produces a clean verified CBZ readable by ZipReader.
        const QByteArray headCbz = state->request(tablet1, httpReq("HEAD", host, "/opds/book/1/download.cbz", goodAuth));
        QVERIFY(headOf(headCbz).startsWith("HTTP/1.1 200 OK"));
        QVERIFY(headOf(headCbz).contains("Content-Type: application/vnd.comicbook+zip"));
        QVERIFY(headOf(headCbz).contains("filename=\"book-1.cbz\""));
        QVERIFY(bodyOf(headCbz).isEmpty());

        const QByteArray getCbz = state->request(tablet1, httpReq("GET", host, "/opds/book/1/download.cbz", goodAuth));
        QVERIFY(headOf(getCbz).startsWith("HTTP/1.1 200 OK"));
        const QByteArray cbzBytes = bodyOf(getCbz);
        QVERIFY(!cbzBytes.isEmpty());
        QVERIFY(headOf(headCbz).contains("Content-Length: " + QByteArray::number(cbzBytes.size())));
        QVERIFY(!cbzBytes.contains("SecretOpdsTag"));
        QVERIFY(!cbzBytes.contains(targetDir.toUtf8()));

        const QString cbzOutPath = tmp.filePath(QStringLiteral("downloaded_book1.cbz"));
        {
            QFile f(cbzOutPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            QCOMPARE(f.write(cbzBytes), cbzBytes.size());
        }
        {
            ZipReader zr(cbzOutPath);
            QStringList names;
            for (const auto& e : zr.entries()) names.append(e.name);
            QCOMPARE(names, (QStringList{QStringLiteral("001.png"), QStringLiteral("002.png"),
                                         QStringLiteral("003.png"), QStringLiteral("004.png")}));
            QImage zp1;
            QVERIFY(zp1.loadFromData(zr.readEntryBytes(QStringLiteral("001.png")), "PNG"));
            QCOMPARE(zp1.pixelColor(10, 10), QColor(200, 40, 50));
            QVERIFY(zp1.textKeys().isEmpty());
        }

        // Archive-only book 2 CBZ acquisition works even with sources deleted.
        const QByteArray cbz2Res = state->request(tablet1, httpReq("GET", host, "/opds/book/2/download.cbz", goodAuth));
        QVERIFY(headOf(cbz2Res).startsWith("HTTP/1.1 200 OK"));
        QVERIFY(!bodyOf(cbz2Res).isEmpty());

        // 6) On-disk tamper breaks CBZ & PSE delivery with 410 Gone.
        savePng(winJoinPath(planPublishedPath(plan1), QStringLiteral("001.png")), QSize(32, 32), QColor(0, 0, 0));
        QVERIFY(headOf(state->request(tablet1, httpReq("GET", host, "/opds/book/1/page/0", goodAuth)))
                    .startsWith("HTTP/1.1 410 Gone"));
        QVERIFY(headOf(state->request(tablet1, httpReq("GET", host, "/opds/book/1/download.cbz", goodAuth)))
                    .startsWith("HTTP/1.1 410 Gone"));

        // 7) Expiry revokes OPDS and clears session password immediately.
        nowMs += 15LL * 60 * 1000 + 1000;
        QVERIFY(state->request(tablet1, httpReq("GET", host, "/opds", goodAuth), 100).isEmpty());
        QVERIFY(!session.active());
        QVERIFY(!session.opdsEnabled());
        QVERIFY(session.opdsPassword().isEmpty());
        QVERIFY(session.opdsUrl().isEmpty());
    }

    void ui_selected_works_explicit_full_collection_and_opds_toggle() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString homeDir = tmp.filePath(QStringLiteral("home"));
        const QString src1 = tmp.filePath(QStringLiteral("src1"));
        const QString src2 = tmp.filePath(QStringLiteral("src2"));
        const QString src3 = tmp.filePath(QStringLiteral("src3"));
        const QString targetDir = tmp.filePath(QStringLiteral("ready"));
        QDir().mkpath(homeDir);
        QDir().mkpath(src1);
        QDir().mkpath(src2);
        QDir().mkpath(src3);
        QDir().mkpath(targetDir);

        const PhoneNetwork wifi{QStringLiteral("Wi-Fi"), QHostAddress(QStringLiteral("192.168.60.10")), 24, 6};
        auto state = std::make_shared<FakeTransportState>();
        state->available = {wifi};
        qint64 nowMs = 9'000'000;

        MainWindow win(homeDir);
        win.setPhoneTransportFactory([state]() { return std::make_unique<FakePhoneTransport>(state); });
        win.setPhoneClock([&]() { return nowMs; });
        win.openProfile(false);

        AppConfig cfg = win.config();
        cfg.sources = {src1, src2, src3};
        cfg.target = targetDir;
        win.applyConfig(cfg, false);

        const JsonObject planA = publishWork(
            *win.store(), src1, targetDir, QStringLiteral("Aki"), QStringLiteral("Book A"),
            {{QStringLiteral("[Aki] Book A 01"), {{QSize(48, 64), QColor(200, 40, 40)}}}}, QString(), false);
        const JsonObject planB = publishWork(
            *win.store(), src2, targetDir, QStringLiteral("Beni"), QStringLiteral("Book B"),
            {{QStringLiteral("[Beni] Book B 01"), {{QSize(48, 64), QColor(40, 200, 40)}}}}, QStringLiteral(".cbz"), true);
        const JsonObject planC = publishWork(
            *win.store(), src3, targetDir, QStringLiteral("Chio"), QStringLiteral("Book C"),
            {{QStringLiteral("[Chio] Book C 01"), {{QSize(48, 64), QColor(40, 40, 200)}}}}, QString(), false);
        win.refreshFromStore();

        auto dlg = win.createPhoneDialog(planA);
        QVERIFY(dlg != nullptr);
        dlg->show();
        QTest::qWait(15);

        // Defaults: single selected collection, OPDS off, full-collection confirm unchecked.
        QCOMPARE(dlg->scopeCombo()->currentData().toString(), QStringLiteral("single"));
        QVERIFY(!dlg->opdsCheck()->isChecked());
        QVERIFY(!dlg->publishAllConfirmCheck()->isChecked());
        QVERIFY(dlg->publishAllConfirmCheck()->isHidden());
        QVERIFY(dlg->opdsInfoLabel()->isHidden());

        dlg->networkCombo()->setCurrentIndex(0);

        // Multi-work selection: only planA checked by default; check planB (2 of 3).
        dlg->scopeCombo()->setCurrentIndex(dlg->scopeCombo()->findData(QStringLiteral("selected")));
        QCOMPARE(dlg->worksList()->count(), 3);
        int initiallyChecked = 0;
        for (int i = 0; i < dlg->worksList()->count(); ++i) {
            if (dlg->worksList()->item(i)->checkState() == Qt::Checked) ++initiallyChecked;
        }
        QCOMPARE(initiallyChecked, 1);
        for (int i = 0; i < dlg->worksList()->count(); ++i) {
            if (dlg->worksList()->item(i)->data(Qt::UserRole).toString() ==
                planB.value(QStringLiteral("series")).toString()) {
                dlg->worksList()->item(i)->setCheckState(Qt::Checked);
            }
        }
        QVERIFY(dlg->startSharing());
        QCOMPARE(dlg->session().sharedBookCount(), 2);
        QVERIFY(!dlg->session().opdsEnabled());
        QVERIFY(dlg->opdsInfoLabel()->isHidden());

        // Forgetting one of the shared works (planB) revokes the multi-work session immediately.
        QVERIFY(win.forgetReadyPlan(planB));
        QVERIFY(!dlg->session().active());

        // Full-collection mode requires explicit confirmation checkbox!
        dlg->scopeCombo()->setCurrentIndex(dlg->scopeCombo()->findData(QStringLiteral("all")));
        QVERIFY(!dlg->publishAllConfirmCheck()->isHidden());
        QVERIFY(!dlg->publishAllConfirmCheck()->isChecked());
        QVERIFY(!dlg->startButton()->isEnabled());
        QVERIFY(!dlg->startSharing());
        QVERIFY(!dlg->session().active());

        // Explicitly confirm full collection AND enable OPDS.
        dlg->publishAllConfirmCheck()->setChecked(true);
        dlg->opdsCheck()->setChecked(true);
        QVERIFY(dlg->startButton()->isEnabled());
        QVERIFY(dlg->startSharing());
        QCOMPARE(dlg->session().sharedBookCount(), 2);  // planA + planC remain active
        QVERIFY(dlg->session().opdsEnabled());
        QVERIFY(!dlg->opdsInfoLabel()->isHidden());
        QVERIFY(dlg->opdsInfoLabel()->text().contains(QStringLiteral("/opds")));
        QVERIFY(dlg->opdsInfoLabel()->text().contains(QStringLiteral("Panels")));
        QVERIFY(dlg->opdsInfoLabel()->text().contains(QStringLiteral("Mihon")));

        // Revoking clears OPDS password & hides panel immediately.
        dlg->stopButton()->click();
        QVERIFY(!dlg->session().active());
        QVERIFY(dlg->opdsInfoLabel()->isHidden());
        QVERIFY(dlg->opdsInfoLabel()->text().isEmpty());

        dlg->close();
        win.close();
    }
};

QTEST_MAIN(TestPhoneL02)
#include "test_phone_l02.moc"
