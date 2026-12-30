#include "ui/smoke.hpp"

#include "core/builder.hpp"
#include "core/catalog.hpp"
#include "core/diagnostics.hpp"
#include "core/planner.hpp"
#include "core/research.hpp"
#include "core/version.hpp"
#include "core/win_paths.hpp"
#include "ui/main_window.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#include <algorithm>

namespace mma::ui {

namespace {

int runSmokeWindow(QApplication& app, const QString& home, bool preview, SmokeTestReport& report) {
    MainWindow window(home, preview);
    try {
        window.show();
        app.processEvents();

        if (window.windowIcon().pixmap(32, 32).isNull()) {
            report.errorMessage = QStringLiteral("Отсутствует значок окна");
            window.close();
            return 2;
        }

        window.switchDemo();
        if (!window.startScan() || !window.waitForTasks(15000)) {
            report.errorMessage = QStringLiteral("Не удалось просканировать демо-библиотеку");
            window.close();
            return 3;
        }

        if (window.items().size() < 10 || window.libraryView()->gridWidget()->count() < 10) {
            report.errorMessage = QStringLiteral("Недостаточно карточек в демо-библиотеке");
            window.close();
            return 3;
        }

        std::vector<core::Item> chosen;
        for (const core::Item& it : window.items()) {
            if (it.title == QStringLiteral("После дождя") && it.lang == QStringLiteral("RU")) {
                chosen.push_back(it);
            }
        }
        std::sort(chosen.begin(), chosen.end(), [](const core::Item& a, const core::Item& b) {
            return a.number < b.number;
        });
        if (chosen.size() != 3) {
            report.errorMessage = QStringLiteral("Не найдены 3 RU-главы «После дождя»");
            window.close();
            return 4;
        }

        window.sendToBuilder(chosen);
        app.processEvents();
        if (window.builderView()->chaptersList()->count() != 3) {
            report.errorMessage = QStringLiteral("Очередь сборки не заполнилась тремя главами");
            window.close();
            return 5;
        }

        const core::Catalog catalog = core::Catalog::read(
            QStringLiteral("Тест"), {}, {}, QStringLiteral("2. Утро\n1. После дождя"));
        const core::ResearchResult research = core::investigateOffline(window.items(), catalog);
        if (research.rows.empty() || research.rows[0].empty()) {
            report.errorMessage = QStringLiteral("Офлайн-сверка оглавления не нашла первую позицию");
            window.close();
            return 8;
        }

        const QString targetDir = window.config().target;
        if (!preview) {
            core::Series s = core::customSeries(
                QStringLiteral("После дождя"), QStringLiteral("Аки Мори"), chosen);
            const auto [authorSub, folderName] =
                core::catalogDestination(s.title, s.author, QString::fromUtf8(core::kCatalogAuthorFolder));
            core::PlanOptions po;
            po.appDir = core::winParentPath(window.store()->path());
            po.authorFolder = authorSub;
            po.minDigits = 3;
            const core::JsonObject plan = core::makePlan(
                s, window.config().sources, targetDir, folderName, po);
            const core::JsonObject result = core::publish(*window.store(), plan);
            core::checkOutput(result, result.value(QStringLiteral("dest")).toString());

            const QString expectedFirst = core::winJoinPath(
                core::winJoinPath(core::winJoinPath(targetDir, QStringLiteral("Аки Мори")),
                                  QStringLiteral("После дождя")),
                QStringLiteral("001.png"));
            report.publishedFileExists = QFileInfo::exists(expectedFirst) && QFileInfo(expectedFirst).isFile();
            if (!report.publishedFileExists) {
                report.errorMessage = QStringLiteral("Не найден итоговый файл 001.png");
                window.close();
                return 7;
            }
        } else {
            // Preview mode MUST refuse publication and leave target completely empty
            if (window.requestPublish(QStringLiteral("После дождя"))) {
                report.errorMessage = QStringLiteral("Режим --preview разрешил публикацию");
                window.close();
                return 7;
            }
            const QStringList entries =
                QDir(targetDir).entryList(QDir::AllEntries | QDir::NoDotAndDotDot);
            report.targetRemainedEmpty = entries.isEmpty();
            if (!report.targetRemainedEmpty) {
                report.errorMessage = QStringLiteral("В режиме --preview появились файлы в папке цели");
                window.close();
                return 7;
            }
        }

        window.close();
        app.processEvents();
        return 0;
    } catch (const std::exception& exc) {
        report.errorMessage = QString::fromUtf8(exc.what());
        mma::diag::fault(QStringLiteral("Сбой самопроверки"), exc);
        window.close();
        return 9;
    }
}

}  // namespace

SmokeTestReport runSmokeTestDetailed(QApplication& app, bool preview) {
    SmokeTestReport report;
    QTemporaryDir tmp(QDir::tempPath() + QStringLiteral("/mma-test-XXXXXX"));
    if (!tmp.isValid()) {
        report.exitCode = 1;
        report.errorMessage = QStringLiteral("Не удалось создать временную папку самопроверки");
        return report;
    }

    const QString home = core::normalizeWinPath(tmp.path());
    int windowCode = 0;
    {
        mma::diag::Session session(home, appDisplayVersion(preview), QString::fromLatin1(qVersion()));
        windowCode = runSmokeWindow(app, home, preview, report);
    }

    const QString logPath = core::winJoinPath(
        core::winJoinPath(home, QStringLiteral("logs")),
        QString::fromLatin1(mma::diag::kFilename));
    QFile logFile(logPath);
    if (logFile.open(QIODevice::ReadOnly)) {
        report.logText = QString::fromUtf8(logFile.readAll());
    }

    const bool hasScanDone = report.logText.contains(QStringLiteral("Обход завершён"));
    const bool hasSessionEnd = report.logText.contains(QStringLiteral("event=session.end"));
    const bool hasError = report.logText.contains(QStringLiteral("[ERROR]"));
    report.logCleanAndClosed = hasScanDone && hasSessionEnd && !hasError;

    if (!report.logCleanAndClosed) {
        report.exitCode = 6;
        if (report.errorMessage.isEmpty()) {
            report.errorMessage = QStringLiteral("Журнал самопроверки не прошёл проверку чистоты");
        }
        return report;
    }

    report.exitCode = windowCode;
    return report;
}

int runSmokeTest(QApplication& app, bool preview) {
    return runSmokeTestDetailed(app, preview).exitCode;
}

}  // namespace mma::ui
