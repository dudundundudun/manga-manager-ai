#include "core/diagnostics.hpp"
#include "core/local_ai.hpp"
#include "core/mcp_clients.hpp"
#include "core/mcp_server.hpp"
#include "core/profile_lock.hpp"
#include "core/smart_vision.hpp"
#include "core/version.hpp"
#include "ui/main_window.hpp"
#include "ui/smoke.hpp"
#include "ui/style.hpp"

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QMessageBox>
#include <QStandardPaths>
#include <QStringList>

#include <cstdio>
#include <cstring>
#include <memory>

int main(int argc, char* argv[]) {
    // Headless CLI modes (`--mcp`, `--self-test-model`, `--self-test-7b`, `--self-test-35b`)
    // run without Qt Widgets / QPA display.
    bool mcpMode = false;
    bool modelTestDefault = false;
    bool modelTest7b = false;
    bool modelTest35b = false;
    bool smartVisionCli = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--mcp") == 0) {
            mcpMode = true;
        } else if (std::strcmp(argv[i], "--self-test-model") == 0) {
            modelTestDefault = true;
        } else if (std::strcmp(argv[i], "--self-test-7b") == 0) {
            modelTest7b = true;
        } else if (std::strcmp(argv[i], "--self-test-35b") == 0) {
            modelTest35b = true;
        } else if (std::strcmp(argv[i], "--smart-vision-status") == 0 ||
                   std::strcmp(argv[i], "--install-smart-vision") == 0 ||
                   std::strcmp(argv[i], "--uninstall-smart-vision") == 0) {
            smartVisionCli = true;
        }
    }

    if (smartVisionCli) {
        QCoreApplication coreApp(argc, argv);
        coreApp.setApplicationName(QString::fromUtf8(mma::kAppName));
        coreApp.setApplicationVersion(mma::appDisplayVersion(false));
        QString outText;
        QString errText;
        const auto code = mma::core::handleSmartVisionCliArgs(coreApp.arguments(), &outText, &errText);
        if (!outText.isEmpty()) {
            const QByteArray utf8 = outText.toUtf8();
            std::fwrite(utf8.constData(), 1, static_cast<std::size_t>(utf8.size()), stdout);
            std::fputc('\n', stdout);
            std::fflush(stdout);
        }
        if (!errText.isEmpty()) {
            const QByteArray utf8 = errText.toUtf8();
            std::fwrite(utf8.constData(), 1, static_cast<std::size_t>(utf8.size()), stderr);
            std::fputc('\n', stderr);
            std::fflush(stderr);
        }
        return code.value_or(0);
    }

    if (mcpMode) {
        QCoreApplication coreApp(argc, argv);
        coreApp.setApplicationName(QString::fromUtf8(mma::kAppName));
        coreApp.setApplicationVersion(mma::appDisplayVersion(false));
        return mma::core::serveMcpStdio(mma::core::parseMcpDbArgs(coreApp.arguments()));
    }

    if (modelTestDefault || modelTest7b || modelTest35b) {
        QCoreApplication coreApp(argc, argv);
        coreApp.setApplicationName(QString::fromUtf8(mma::kAppName));
        coreApp.setApplicationVersion(mma::appDisplayVersion(false));
        return mma::core::runLocalModelSelfTest(modelTest7b, modelTest35b);
    }

    QApplication app(argc, argv);
    app.setApplicationName(QString::fromUtf8(mma::kAppName));
    app.setApplicationVersion(mma::appDisplayVersion(false));
    mma::core::applyStagedMcpUpdate();
    mma::ui::applyAppTheme(app);

    const QStringList args = app.arguments();
    const bool preview = args.contains(QStringLiteral("--preview"));
    const bool selfTest = args.contains(QStringLiteral("--self-test"));

    if (selfTest) {
        return mma::ui::runSmokeTest(app, preview);
    }

    // Allow explicit isolated profile directory via `--home <path>`
    QString homeDir;
    const qsizetype homeIdx = args.indexOf(QStringLiteral("--home"));
    if (homeIdx >= 0 && homeIdx + 1 < args.size()) {
        homeDir = args[homeIdx + 1];
    } else {
        const QString base = qEnvironmentVariable("LOCALAPPDATA");
        const QString root = !base.isEmpty()
                                 ? base
                                 : QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        homeDir = QDir(root).filePath(QString::fromUtf8(mma::kAppName));
    }

    std::unique_ptr<mma::core::ProfileLock> lock;
    std::unique_ptr<mma::diag::Session> session;
    if (!homeDir.isEmpty()) {
        QDir().mkpath(homeDir);
        lock = std::make_unique<mma::core::ProfileLock>(homeDir);
        if (!lock->tryAcquire()) {
            QMessageBox::warning(
                nullptr,
                QStringLiteral("Библиотека занята"),
                QStringLiteral("Закройте другой экземпляр Manga Manager AI и повторите запуск."));
            return 1;
        }
        session = std::make_unique<mma::diag::Session>(
            homeDir, mma::appDisplayVersion(preview), QString::fromLatin1(qVersion()));
    }

    mma::ui::MainWindow window(homeDir, preview);
    window.show();
    return app.exec();
}
