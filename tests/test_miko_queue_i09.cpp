#include "core/diagnostics.hpp"
#include "core/harvester.hpp"
#include "core/miko_queue.hpp"
#include "core/miko_return.hpp"
#include "core/scanner.hpp"
#include "core/zip_writer.hpp"
#include "ui/viewer.hpp"
#include "ui/main_window.hpp"
#include "ui/miko_dialog.hpp"

#include <QBuffer>
#include <QDesktopServices>
#include <QUrl>
#include <atomic>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma::core;

namespace {

QByteArray pageData(Qt::GlobalColor color) {
    QImage page(48, 72, QImage::Format_RGB32);
    page.fill(color);
    QByteArray data;
    QBuffer buffer(&data);
    if (!buffer.open(QIODevice::WriteOnly) || !page.save(&buffer, "PNG")) qFatal("PNG encode failed");
    return data;
}

void writePage(const QString& path, Qt::GlobalColor color) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
    const auto bytes = pageData(color);
    QCOMPARE(file.write(bytes), bytes.size());
}

template<typename Fn>
bool rejected(Fn&& operation) {
    try {
        operation();
    } catch (const mma::diag::AppError&) {
        return true;
    }
    return false;
}

struct QueueStudio {
    MikoCopy copy;
    QString runId = "run-1";
    QString state = "running";
    int done = 0;
    int inspections = 0;
    int recoveries = 0;
    bool busy = false, locked = false;
    QString profile = "local";
    std::vector<JsonObject> starts;
    JsonObject control;

    QString output() const { return copy.folder + "_RU"; }

    JsonObject inspection() const {
        JsonArray pages;
        for (int i = 0; i < 2; ++i) {
            const auto name = copy.filenames.at(i);
            pages.emplace_back(JsonObject{
                {"index", i + 1}, {"filename", name}, {"rel_path", name},
                {"source_path", winJoinPath(copy.folder, name)}, {"dest_path", winJoinPath(output(), name)},
                {"dest_exists", i < done}, {"is_translated", i < done},
                {"source_changed", false}, {"unverified", false}});
        }
        return {{"status", "ok"}, {"source_dir", copy.folder}, {"output_dir", output()}, {"target_lang", "ru"},
                {"total_pages", 2}, {"translated_pages", done}, {"remaining_pages", 2 - done}, {"pages", pages}};
    }

    LoopbackHttpResponse handle(const LoopbackHttpRequest& req) {
        const auto route = req.method + " " + req.path;
        JsonObject response;
        const auto parsed = req.body.isEmpty() ? std::optional<JsonValue>{} : parseJson(req.body);
        const auto request = parsed ? parsed->asObject() : JsonObject{};
        if (route == "GET /health") {
            response = {{"runtime", "rust"}, {"status", "ready"}, {"version", "8.0.0"},
                        {"engines_ready", true}, {"folder_job", JsonObject{{"status", "idle"}}},
                        {"translation_profile", "default"}, {"supported_target_langs", JsonArray{"en", "ru", "romaji"}},
                        {"ocr_capabilities", JsonObject{}}, {"inpaint_backend", "local"}};
            if (locked) {
                response.insert("translation_profile", profile);
                response.insert("local_only_v1", JsonObject{{"lock_id", "lock-1"}, {"model", "a"}, {"scope", "run"},
                                {"model_ready", true}, {"locked", true}, {"outbound", false},
                                {"includes_retries", true}, {"cloud_fallback", false}});
            }
        } else if (route == "POST /translate_folder" || route == "POST /translate_folder_local") {
            starts.push_back(request);
            if (busy) return {409, {}, false, {}};
            if (request.contains(u"recovery_id")) runId = "run-2";
            state = "running";
            response = {{"status", "started"}, {"run_id", runId}, {"source_dir", copy.folder},
                        {"output_dir", output()}, {"target_lang", "ru"}};
            if (route == "POST /translate_folder_local") {
                response.insert("lock_id", "lock-1");
                response.insert("local_only_locked", true);
                response.insert("model", "a");
            }
        } else if (route == "GET /folder_status") {
            response = {{"status", state}, {"source_dir", copy.folder}, {"output_dir", output()},
                        {"target_lang", "ru"}, {"live", JsonObject{{"run_id", runId}, {"local_only_locked", locked}}},
                        {"active_model", "a"}, {"done", done}, {"total", 2}};
        } else if (route == "POST /folder_control") {
            control = request;
            response = {{"status", "stopping"}, {"run_id", runId}};
        } else if (route == "GET /folder_recovery") {
            ++recoveries;
            const JsonObject saved{{"folder_path", copy.folder}, {"target_lang", "ru"}, {"ollama_model", "a"},
                                   {"selected_files", toJsonArray(copy.filenames)}};
            response = {{"run_id", runId}, {"request", saved}, {"done", done}, {"total", 2}};
        } else if (route == "POST /folder_inspect") {
            ++inspections;
            response = inspection();
        } else {
            return {404, {}, false, {}};
        }
        return {200, dumpJsonUtf8(response), false, {}};
    }
};

}  // namespace

class MikoQueueI09Test : public QObject {
    Q_OBJECT
    QUrl opened_;

private slots:
    void captureUrl(const QUrl& url) { opened_ = url; }

    void editorOpensThroughMockWithoutEnqueuing() {
        QTemporaryDir temp;
        const auto root = normalizeWinPath(temp.filePath("library"));
        const auto workspace = normalizeWinPath(temp.filePath("work"));
        QVERIFY(QDir().mkpath(root));
        QVERIFY(QDir().mkpath(workspace));
        writePage(winJoinPath(root, "1.png"), Qt::green);
        const auto item = scanLibrary({root}).items.at(0);
        mma::ui::MainWindow window(temp.filePath("profile"));
        window.store()->set("miko.workspace", workspace);
        QueueStudio studio;
        std::atomic<int> requests = 0;
        ScopedLocalHttpTransport http([&](const auto& req) {
            ++requests;
            return studio.handle(req);
        });
        QDesktopServices::setUrlHandler("http", this, "captureUrl");
        bool offered = false, idle = false;
        QTimer timer;
        connect(&timer, &QTimer::timeout, this, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dialog) return;
            for (auto* button : dialog->findChildren<QPushButton*>()) {
                if (button->text() == "Открыть редактор Miko" && !idle) {
                    idle = requests.load() == 0;
                    if (idle) button->click();
                }
                if (button->text().startsWith("Скопировать путь") && button->isVisible()) {
                    offered = true;
                    dialog->reject();
                    break;
                }
            }
        });
        timer.start(20);
        QTimer::singleShot(5000, &window, [] {
            if (auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget())) dialog->reject();
        });
        mma::ui::showMikoDialog(window, item, &window);
        timer.stop();
        QDesktopServices::unsetUrlHandler("http");
        QVERIFY(idle && offered);
        QCOMPARE(opened_.toString(), QStringLiteral("http://127.0.0.1:8000/ui"));
        QCOMPARE(requests.load(), 1);
        QVERIFY(studio.starts.empty());
        QVERIFY(!savedMikoRun(*window.store(), item.uid, "ru"));
    }

    void busyAndPrivateModeNeverFallBackOrResubmit() {
        QTemporaryDir temp;
        const auto root = normalizeWinPath(temp.filePath("Library"));
        const auto workspace = normalizeWinPath(temp.filePath("Work"));
        QVERIFY(QDir().mkpath(root));
        QVERIFY(QDir().mkpath(workspace));
        writePage(winJoinPath(root, "1.png"), Qt::green);
        writePage(winJoinPath(root, "2.png"), Qt::blue);
        const auto item = scanLibrary({root}).items.at(0);
        QueueStudio studio;
        studio.copy = prepareMikoCopy(item, workspace, {root});
        ScopedLocalHttpTransport http([&](const auto& req) { return studio.handle(req); });
        Store store(temp.filePath("profile/private.db"));
        const auto command = [&](QueueAction action, bool local) {
            return mikoQueue(store, item, studio.copy, probeMiko(8000), "ru", action, "a", local);
        };
        studio.busy = true;
        QCOMPARE(command(QueueAction::Start, false).status, QStringLiteral("waiting"));
        QCOMPARE(command(QueueAction::Refresh, false).status, QStringLiteral("waiting"));
        QCOMPARE(studio.starts.size(), std::size_t{1});
        studio.busy = false;
        studio.state = "idle";
        QCOMPARE(command(QueueAction::Refresh, false).status, QStringLiteral("partial"));
        store.set("config", JsonObject{{"offline_only", true}});
        QVERIFY(rejected([&] { command(QueueAction::Start, false); }));
        QVERIFY(rejected([&] { command(QueueAction::Start, true); }));
        QCOMPARE(studio.starts.size(), std::size_t{1});
        studio.locked = true;
        const auto run = command(QueueAction::Start, true);
        studio.profile = "other";
        QVERIFY(rejected([&] { command(QueueAction::Refresh, true); }));
        QCOMPARE(studio.control.value(u"run_id").toString(), run.id);
        QCOMPARE(studio.starts.size(), std::size_t{2});
    }

    void downloadedChapterToVerifiedTranslationWithStopAndRecovery() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = normalizeWinPath(temp.filePath(QStringLiteral("Downloads")));
        const auto workspace = normalizeWinPath(temp.filePath(QStringLiteral("Копии")));
        const auto db = temp.filePath(QStringLiteral("profile/test.db"));
        QVERIFY(QDir().mkpath(root));
        QVERIFY(QDir().mkpath(workspace));
        const auto archive = winJoinPath(root, "Garden.cbz");
        StoredZipWriter writer(archive);
        writer.addBytes("ComicInfo.xml", "<ComicInfo><Title>Garden</Title><PageCount>2</PageCount>"
                        "<Notes>Downloaded with ExManga Harvester Studio v2.3.0 (GID: 123456)</Notes></ComicInfo>");
        writer.addBytes("10.png", pageData(Qt::green));
        writer.addBytes("2.png", pageData(Qt::red));
        writer.finish();
        const auto originalHash = hashFile(archive);
        QueueStudio editor;
        ScopedLocalHttpTransport transport([&](const auto& req) { return editor.handle(req); });
        const auto server = probeMiko(8000);
        Item original;
        const auto perform = [&](Store& store, QueueAction action, const QString& model = "a") {
            return mikoQueue(store, original, editor.copy, server, "ru", action, model, false);
        };
        {
            Store store(db);
            DownloadMonitor monitor;
            pollDownloads(monitor, store, {root});
            pollDownloads(monitor, store, {root});
            QCOMPARE(store.items().size(), std::size_t{1});
            original = store.items().front();
            QCOMPARE(original.xml.value(u"harvester_id").toString(), QStringLiteral("gid:123456"));
            editor.copy = prepareMikoCopy(original, workspace, {root});
            QCOMPARE(editor.copy.filenames.size(), 2);
            QVERIFY(!savedMikoRun(store, original.uid, "ru"));
            QVERIFY(rejected([&] { perform(store, QueueAction::Start, {}); }));
            QVERIFY(editor.starts.empty());
            const auto run = perform(store, QueueAction::Start);
            QCOMPARE(run.id, QStringLiteral("run-1"));
            QCOMPARE(editor.starts.size(), std::size_t{1});
            const auto start = editor.starts.front();
            QCOMPARE(start.value(u"folder_path").toString(), editor.copy.folder);
            QCOMPARE(start.value(u"target_lang").toString(), QStringLiteral("ru"));
            QCOMPARE(start.value(u"model").toString(), QStringLiteral("a"));
            QVERIFY(start.value(u"skip_existing").toBool());
            QCOMPARE(toStringList(start.value(u"selected_files")), editor.copy.filenames);
            QVERIFY(rejected([&] { perform(store, QueueAction::Start); }));
            QVERIFY(rejected([&] { perform(store, QueueAction::Recover); }));
            QCOMPARE(editor.starts.size(), std::size_t{1});
            QVERIFY(QDir().mkpath(editor.output()));
            writePage(winJoinPath(editor.output(), "0001.png"), Qt::blue);
            editor.done = 1;
            const auto progress = perform(store, QueueAction::Refresh);
            QCOMPARE(progress.done, 1);
            QCOMPARE(progress.total, 2);
            QCOMPARE(store.items().size(), std::size_t{1});
        }
        Store reopened(db);
        const auto saved = savedMikoRun(reopened, original.uid, "ru");
        QVERIFY(saved);
        QCOMPARE(saved->id, QStringLiteral("run-1"));
        QCOMPARE(saved->done, 1);
        QCOMPARE(saved->total, 2);
        QCOMPARE(saved->model, QStringLiteral("a"));
        QVERIFY(!saved->local);
        perform(reopened, QueueAction::Stop);
        QCOMPARE(editor.control.value(u"action").toString(), QStringLiteral("stop"));
        QCOMPARE(editor.control.value(u"run_id").toString(), saved->id);
        editor.state = "stopped";
        perform(reopened, QueueAction::Refresh);
        QCOMPARE(editor.starts.size(), std::size_t{1});
        QCOMPARE(reopened.items().size(), std::size_t{1});
        perform(reopened, QueueAction::Recover);
        QVERIFY(editor.recoveries > 0);
        QCOMPARE(editor.starts.size(), std::size_t{2});
        QCOMPARE(editor.starts.back().value(u"recovery_id").toString(), saved->id);
        writePage(winJoinPath(editor.output(), "0002.png"), Qt::yellow);
        editor.done = 2;
        editor.state = "completed";
        const int previousInspections = editor.inspections;
        const auto complete = perform(reopened, QueueAction::Refresh);
        QVERIFY(editor.inspections > previousInspections);
        QCOMPARE(complete.status, QStringLiteral("verified"));
        QVERIFY(complete.result && complete.result->edition);
        QCOMPARE(reopened.items().size(), std::size_t{2});
        const auto& edition = *complete.result->edition;
        QVERIFY(edition.uid != original.uid);
        QCOMPARE(edition.lang, QStringLiteral("RU"));
        mma::ui::PageViewer reader(edition, &reopened);
        reader.show();
        QCOMPARE(reader.pageCount(), 2);
        QTRY_VERIFY_WITH_TIMEOUT(reader.lastPageLoadedOk(), 5000);
        QCOMPARE(reader.displayedImage().pixelColor(1, 1), QColor(Qt::blue));
        reader.go(1);
        QTRY_VERIFY_WITH_TIMEOUT(!reader.displayedImage().isNull() &&
                                 reader.displayedImage().pixelColor(1, 1) == QColor(Qt::yellow), 5000);
        reader.close();
        QCOMPARE(hashFile(archive), originalHash);
        QCOMPARE(editor.starts.size(), std::size_t{2});
    }
};

QTEST_MAIN(MikoQueueI09Test)
#include "test_miko_queue_i09.moc"
