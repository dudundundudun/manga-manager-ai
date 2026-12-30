#include "core/builder.hpp"
#include "core/diagnostics.hpp"
#include "core/miko_client.hpp"
#include "core/miko_copy.hpp"
#include "core/miko_return.hpp"
#include "core/scanner.hpp"

#include <QDir>
#include <QImage>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma::core;

namespace {

void savePage(const QString& path, Qt::GlobalColor color) {
    QImage image(32, 40, QImage::Format_RGB32);
    image.fill(color);
    QVERIFY(image.save(path));
}

struct Studio {
    JsonObject result, request;
    int inspections = 0;

    LoopbackHttpResponse handle(const LoopbackHttpRequest& req) {
        if (req.path == "/health" && req.method == "GET") {
            const JsonObject health{{"runtime", "rust"}, {"status", "ready"}, {"version", "8.0.0"},
                                    {"engines_ready", true}, {"folder_job", JsonObject{{"status", "idle"}}},
                                    {"translation_profile", "default"},
                                    {"supported_target_langs", JsonArray{"en", "ru", "romaji"}},
                                    {"ocr_capabilities", JsonObject{}}, {"inpaint_backend", "local"}};
            return {200, dumpJsonUtf8(health), false, {}};
        }
        if (req.path != "/folder_inspect" || req.method != "POST") return {404, {}, false, {}};
        ++inspections;
        const auto data = parseJson(req.body);
        if (!data || !data->isObject()) return {400, {}, false, {}};
        request = data->asObject();
        return {200, dumpJsonUtf8(result), false, {}};
    }
};

JsonObject summary(const MikoCopy& copy, int ready) {
    const auto dest = copy.folder + "_RU";
    const int total = static_cast<int>(copy.filenames.size());
    JsonArray pages;
    for (int i = 0; i < total; ++i) {
        const auto name = copy.filenames.at(i);
        pages.emplace_back(JsonObject{
            {"index", i + 1}, {"filename", name}, {"rel_path", name},
            {"source_path", winJoinPath(copy.folder, name)}, {"dest_path", winJoinPath(dest, name)},
            {"dest_exists", i < ready}, {"is_translated", i < ready},
            {"source_changed", false}, {"unverified", false}});
    }
    return {{"status", "ok"}, {"source_dir", copy.folder}, {"output_dir", dest}, {"target_lang", "ru"},
            {"total_pages", total}, {"translated_pages", ready}, {"remaining_pages", total - ready},
            {"pages", pages}};
}

}  // namespace

class MikoReturnI07Test : public QObject {
    Q_OBJECT
    QTemporaryDir temp_;
    QString root_, workspace_, dest_;
    Item original_;
    MikoCopy copy_;

private slots:
    void init() {
        QVERIFY(temp_.isValid());
        root_ = normalizeWinPath(temp_.filePath(QStringLiteral("Library")));
        workspace_ = normalizeWinPath(temp_.filePath(QString::fromLatin1(QTest::currentTestFunction())));
        const auto chapter = winJoinPath(root_, QStringLiteral("Лето"));
        QVERIFY(QDir().mkpath(chapter));
        QVERIFY(QDir().mkpath(workspace_));
        savePage(winJoinPath(chapter, "2.png"), Qt::red);
        savePage(winJoinPath(chapter, "10.png"), Qt::green);
        const auto scan = scanLibrary({root_});
        QCOMPARE(scan.items.size(), std::size_t{1});
        original_ = scan.items.front();
        copy_ = prepareMikoCopy(original_, workspace_, {root_});
        dest_ = copy_.folder + "_RU";
        QVERIFY(QDir().mkpath(dest_));
    }

    void onlyCompleteTranslationIsReadableAndBuildable() {
        Store store(temp_.filePath(QStringLiteral("profile/reading.db")));
        store.updateItemSnapshot(original_);
        Studio editor;
        ScopedLocalHttpTransport transport([&](const auto& req) { return editor.handle(req); });
        const auto server = probeMiko(8000);
        const auto first = winJoinPath(dest_, "0001.png");
        const auto second = winJoinPath(dest_, "0002.png");
        savePage(first, Qt::blue);
        editor.result = summary(copy_, 1);
        const auto partial = inspectMiko(store, original_, copy_, server, "ru");
        QCOMPARE(editor.request.value(u"folder_path").toString(), copy_.folder);
        QCOMPARE(editor.request.value(u"target_lang").toString(), QStringLiteral("ru"));
        QVERIFY(editor.request.value(u"summary_only").toBool());
        QCOMPARE(partial.ready, 1);
        QCOMPARE(partial.total, 2);
        QVERIFY(!partial.edition);
        QCOMPARE(store.items().size(), std::size_t{1});

        savePage(second, Qt::yellow);
        editor.result = summary(copy_, 2);
        const auto full = inspectMiko(store, original_, copy_, server, "ru");
        QCOMPARE(full.ready, 2);
        QVERIFY(full.edition);
        const auto& edition = *full.edition;
        QVERIFY(!edition.uid.isEmpty() && edition.uid != original_.uid);
        QCOMPARE(edition.xml.value(u"miko_original").toString(), original_.uid);
        QCOMPARE(edition.lang, QStringLiteral("RU"));
        QVERIFY(!edition.offline && !edition.isArchive);
        QCOMPARE(edition.pages.size(), std::size_t{2});
        QCOMPARE(readPageBytes(edition.path, edition.pages.at(0).name), readPageBytes(dest_, "0001.png"));
        QCOMPARE(readPageBytes(edition.path, edition.pages.at(1).name), readPageBytes(dest_, "0002.png"));
        const auto out = normalizeWinPath(temp_.filePath(QStringLiteral("Output")));
        QVERIFY(QDir().mkpath(out));
        auto series = customSeries("Book", "Aki", {edition});
        checkSources(makePlan(series, {edition.root}, out, "Book"), {}, {}, true);

        const auto again = inspectMiko(store, original_, copy_, server, "ru");
        QVERIFY(again.edition);
        QCOMPARE(again.edition->uid, edition.uid);
        QCOMPARE(store.items().size(), std::size_t{2});
        QCOMPARE(editor.inspections, 3);
        const auto verified = hashFile(winJoinPath(edition.path, "0001.png"));
        savePage(first, Qt::magenta);
        QCOMPARE(hashFile(winJoinPath(edition.path, "0001.png")), verified);
        ScanOptions opts;
        opts.previous = store.items();
        store.saveScan(scanLibrary({root_}, opts));
        QCOMPARE(store.items().size(), std::size_t{2});
        editor.result = summary(copy_, 1);
        QVERIFY(!inspectMiko(store, original_, copy_, server, "ru").edition);
        QCOMPARE(store.items().size(), std::size_t{1});
        for (const auto& page : original_.pages)
            QCOMPARE(hashFile(winJoinPath(original_.path, page.name)), page.digest);
    }

    void rejectUnrelatedFolderWrongLanguagePageOrderAndRevision() {
        Store store(temp_.filePath(QStringLiteral("profile/rejections.db")));
        store.updateItemSnapshot(original_);
        savePage(winJoinPath(dest_, "0001.png"), Qt::blue);
        savePage(winJoinPath(dest_, "0002.png"), Qt::yellow);
        Studio editor;
        ScopedLocalHttpTransport transport([&](const auto& req) { return editor.handle(req); });
        const auto server = probeMiko(8000);
        const auto rejected = [&](const MikoCopy& copy) {
            try {
                inspectMiko(store, original_, copy, server, "ru");
            } catch (const mma::diag::AppError&) {
                return true;
            }
            return false;
        };
        const auto good = summary(copy_, 2);
        const JsonObject mismatches{{"target_lang", "en"}, {"source_dir", original_.path},
                                    {"output_dir", original_.path}, {"total_pages", 3}};
        for (const auto& [key, value] : mismatches.entries()) {
            editor.result = good;
            editor.result.insert(key, value);
            QVERIFY2(rejected(copy_), qPrintable(key));
        }
        editor.result = good;
        auto pages = good.value(u"pages").asArray();
        std::swap(pages.front(), pages.back());
        editor.result.insert("pages", pages);
        QVERIFY(rejected(copy_));
        const JsonObject paths{{"source_path", winJoinPath(original_.path, "2.png")},
                               {"dest_path", winJoinPath(copy_.folder, "0001.png")},
                               {"unverified", true}, {"source_changed", true}, {"missing_blocks", 1}};
        for (const auto& [key, value] : paths.entries()) {
            pages = good.value(u"pages").asArray();
            auto row = pages.front().asObject();
            row.insert(key, value);
            pages.front() = row;
            editor.result.insert("pages", pages);
            QVERIFY2(rejected(copy_), qPrintable(key));
        }
        editor.result = good;
        auto stale = copy_;
        stale.revision = QStringLiteral("old");
        QVERIFY(rejected(stale));
        QCOMPARE(store.items().size(), std::size_t{1});
    }
};

QTEST_GUILESS_MAIN(MikoReturnI07Test)
#include "test_miko_return_i07.moc"
