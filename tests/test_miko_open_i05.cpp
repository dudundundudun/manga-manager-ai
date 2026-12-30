#include "core/diagnostics.hpp"
#include "core/local_ai.hpp"
#include "core/miko_client.hpp"
#include "core/scanner.hpp"
#include "ui/main_window.hpp"

#include <QAction>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QMenu>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma::core;
using namespace mma::ui;

namespace {

JsonObject health() {
    return {{"runtime", "rust"}, {"status", "ready"}, {"version", "8.0.0"},
            {"engines_ready", true}, {"folder_job", JsonObject{{"status", "idle"}}},
            {"translation_profile", "default"}, {"supported_target_langs", JsonArray{"en", "ru", "romaji"}},
            {"ocr_capabilities", JsonObject{}}, {"inpaint_backend", "local"}};
}

LoopbackHttpResponse response(const JsonObject& body) {
    return {200, dumpJsonUtf8(body), false, {}};
}

void onlyHealthChecks(const std::vector<LoopbackHttpRequest>& requests) {
    QVERIFY(!requests.empty());
    for (const auto& request : requests) {
        QCOMPARE(request.host, QStringLiteral("127.0.0.1"));
        QCOMPARE(request.path, QStringLiteral("/health"));
        QCOMPARE(request.method, QStringLiteral("GET"));
        QVERIFY(request.body.isEmpty());
    }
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

QAction* findAction(QMenu* menu, const QString& label) {
    if (menu) {
        for (QAction* action : menu->actions()) {
            if (action->text().contains(label)) return action;
        }
    }
    return nullptr;
}

}  // namespace

class MikoOpenI05Test : public QObject {
    Q_OBJECT

private slots:
    void reuseExistingStudioWithoutSendingAFolderOrStartingTranslation() {
        std::vector<LoopbackHttpRequest> requests;
        ScopedLocalHttpTransport transport([&](const LoopbackHttpRequest& request) {
            requests.push_back(request);
            return response(health());
        });
        int launches = 0;
        int allocations = 0;
        const auto server = connectMiko(8000, {}, {}, [&](const ProcessLaunchSpec&) {
            ++launches;
            return false;
        }, [&]() -> quint16 { ++allocations; return 31111; });
        QCOMPARE(server.port, quint16(8000));
        QCOMPARE(server.health.value(QStringLiteral("version")).toString(), QStringLiteral("8.0.0"));
        QCOMPARE(mikoUiUrl(server), QStringLiteral("http://127.0.0.1:8000/ui"));
        QCOMPARE(allocations, 0);
        QCOMPARE(launches, 0);
        onlyHealthChecks(requests);
    }

    void rejectForeignServiceAndIncompleteHealthResponses() {
        std::vector<LoopbackHttpRequest> requests;
        JsonObject current{{"status", "ready"}, {"runtime", "rust"}, {"version", "8.0.0"}};
        ScopedLocalHttpTransport transport([&](const LoopbackHttpRequest& request) {
            requests.push_back(request);
            return response(current);
        });
        QVERIFY(rejected([&] { probeMiko(8000); }));
        current = health();
        current.insert("runtime", "python");
        QVERIFY(rejected([&] { probeMiko(8000); }));
        current = health();
        current.insert("status", "starting");
        QVERIFY(rejected([&] { probeMiko(8000); }));
        current = health();
        current.remove(QStringLiteral("version"));
        QVERIFY(rejected([&] { probeMiko(8000); }));
        onlyHealthChecks(requests);
    }

    void startOnlyTheConfiguredStudioWithAnIndependentPort() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto studio = normalizeWinPath(temp.filePath(QStringLiteral("Студия 日本 (test)")));
        QVERIFY(QDir().mkpath(studio));
        const auto program = winJoinPath(studio, QStringLiteral("miko-studio-rs.exe"));
        QFile placeholder(program);
        QVERIFY(placeholder.open(QIODevice::NewOnly | QIODevice::WriteOnly));
        QCOMPARE(placeholder.write("fake"), 4);
        placeholder.close();
        std::vector<LoopbackHttpRequest> requests;
        std::vector<ProcessLaunchSpec> launches;
        ScopedLocalHttpTransport transport([&](const LoopbackHttpRequest& request) {
            requests.push_back(request);
            if (request.port == 31111 && !launches.empty()) return response(health());
            return LoopbackHttpResponse{0, {}, false, QStringLiteral("Connection refused")};
        });
        const auto server = connectMiko(8000, studio, {}, [&](const ProcessLaunchSpec& spec) {
            launches.push_back(spec);
            return true;
        }, []() -> quint16 { return 31111; });
        QCOMPARE(launches.size(), std::size_t{1});
        QVERIFY(winPathsEqual(launches.front().program, program));
        QCOMPARE(launches.front().args, (QStringList{"--base-dir", studio, "--host", "127.0.0.1",
                                                   "--port", "31111", "--no-browser", "--no-auto-setup"}));
        QCOMPARE(mikoUiUrl(server), QStringLiteral("http://127.0.0.1:31111/ui"));
        onlyHealthChecks(requests);
        QCOMPARE(requests.front().port, quint16(8000));
        QCOMPARE(requests.back().port, quint16(31111));
    }

    void refuseToSendPathsAfterTheServiceChanges() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        bool replaced = false;
        std::vector<LoopbackHttpRequest> requests;
        ScopedLocalHttpTransport transport([&](const LoopbackHttpRequest& request) {
            requests.push_back(request);
            return replaced ? response({{"status", "ready"}, {"service", "MangaTS"}}) : response(health());
        });
        const auto server = probeMiko(8000);
        replaced = true;
        const JsonObject payload{{"folder_path", temp.path()}, {"target_lang", "ru"}, {"summary_only", true}};
        QVERIFY(rejected([&] { mikoRequest(server, "/folder_inspect", payload); }));
        onlyHealthChecks(requests);
    }

    void chapterAndReaderOfferTransferWithoutMakingRequests() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        int requests = 0;
        ScopedLocalHttpTransport transport([&](const LoopbackHttpRequest&) {
            ++requests;
            return response(health());
        });
        const auto library = normalizeWinPath(temp.filePath(QStringLiteral("Library")));
        const auto chapter = winJoinPath(library, "Garden");
        QVERIFY(QDir().mkpath(chapter));
        QImage image(32, 40, QImage::Format_RGB32);
        image.fill(Qt::darkYellow);
        QVERIFY(image.save(winJoinPath(chapter, "1.png")));
        MainWindow window(temp.filePath(QStringLiteral("profile")));
        const auto scan = scanLibrary({library});
        QCOMPARE(scan.items.size(), std::size_t{1});
        window.store()->saveScan(scan);
        window.refreshFromStore();
        const auto label = QStringLiteral("Передать на перевод");
        auto card = window.libraryView()->buildCardContextMenu(scan.items);
        auto* more = findAction(card.get(), QStringLiteral("Ещё"));
        QVERIFY(more);
        QVERIFY(findAction(more->menu(), label));
        auto reader = window.createPageViewer(scan.items.front());
        QVERIFY(reader && reader->viewMenuButton());
        QVERIFY(findAction(reader->viewMenuButton()->menu(), label));
        QCOMPARE(requests, 0);
    }
};

QTEST_MAIN(MikoOpenI05Test)
#include "test_miko_open_i05.moc"
