#include "ui/smoke.hpp"

#include <QApplication>
#include <QProcess>
#include <QProcessEnvironment>
#include <QtTest/QtTest>

using namespace mma::ui;

class TestSmokeE09 final : public QObject {
    Q_OBJECT

private slots:
    void full_demo_self_test_publishes_first_page_and_closes_log_cleanly() {
        auto* app = qobject_cast<QApplication*>(QCoreApplication::instance());
        QVERIFY(app != nullptr);

        const SmokeTestReport rep = runSmokeTestDetailed(*app, /*preview=*/false);
        QVERIFY2(rep.exitCode == 0, qPrintable(rep.errorMessage));
        QVERIFY(rep.publishedFileExists);
        QVERIFY(rep.logCleanAndClosed);
        QVERIFY(rep.logText.contains(QStringLiteral("Обход завершён")));
        QVERIFY(rep.logText.contains(QStringLiteral("event=session.end")));
        QVERIFY(!rep.logText.contains(QStringLiteral("[ERROR]")));
    }

    void preview_self_test_passes_without_publishing_any_files() {
        auto* app = qobject_cast<QApplication*>(QCoreApplication::instance());
        QVERIFY(app != nullptr);

        const SmokeTestReport rep = runSmokeTestDetailed(*app, /*preview=*/true);
        QVERIFY2(rep.exitCode == 0, qPrintable(rep.errorMessage));
        QVERIFY(!rep.publishedFileExists);
        QVERIFY(rep.targetRemainedEmpty);
        QVERIFY(rep.logCleanAndClosed);
        QVERIFY(rep.logText.contains(QStringLiteral("Обход завершён")));
        QVERIFY(rep.logText.contains(QStringLiteral("event=session.end")));
        QVERIFY(!rep.logText.contains(QStringLiteral("[ERROR]")));
    }

    void native_exe_runs_self_test_and_preview_self_test_offline() {
        const QString exePath = QString::fromUtf8(MMA_APP_EXE);
        QVERIFY2(QFileInfo::exists(exePath), qPrintable(exePath));

        for (const QStringList& args : {QStringList{QStringLiteral("--self-test")},
                                        QStringList{QStringLiteral("--preview"), QStringLiteral("--self-test")}}) {
            QProcess proc;
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
            proc.setProcessEnvironment(env);
            proc.start(exePath, args);
            QVERIFY2(proc.waitForStarted(10000), qPrintable(proc.errorString()));
            QVERIFY2(proc.waitForFinished(30000), qPrintable(args.join(QLatin1Char(' '))));
            QCOMPARE(proc.exitStatus(), QProcess::NormalExit);
            QCOMPARE(proc.exitCode(), 0);
        }
    }
};

QTEST_MAIN(TestSmokeE09)
#include "test_smoke_e09.moc"
