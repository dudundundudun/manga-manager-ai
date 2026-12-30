#include "core/diagnostics.hpp"
#include "reference_harness.hpp"

#include <QDir>
#include <QFile>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace {

QString readUtf8(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QString::fromUtf8(f.readAll());
}

}  // namespace

class DiagnosticsTest : public QObject {
    Q_OBJECT

private slots:
    void reference_hash_matches_python_180() {
        QString err;
        const QString snapPath = QDir(QString::fromUtf8(MMA_FIXTURES_DIR))
                                     .filePath(QStringLiteral("reference_snapshot.json"));
        const QJsonObject ref = mma::test::loadReferenceSnapshot(snapPath, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));

        const QJsonObject hashes = ref.value(QStringLiteral("reference_hashes")).toObject();
        QVERIFY(hashes.size() >= 3);
        for (auto it = hashes.constBegin(); it != hashes.constEnd(); ++it) {
            QCOMPARE(mma::diag::reference(it.key()), it.value().toString());
        }
    }

    void detail_and_privacy() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString home = temp.path();
        const QString logFile = QDir(home).filePath(QStringLiteral("logs/manager.log"));
        const QString secretPath = QStringLiteral("D:\\МАНГА\\Private Work\\01");

        {
            mma::diag::Session sess(home, QStringLiteral("1.8.0-test"), QStringLiteral("6.8.3"));
            QVERIFY(mma::diag::available());
            QVERIFY(!mma::diag::isDetailed());
            mma::diag::debug(QStringLiteral("Скрытое отладочное сообщение"));
            QVERIFY(!readUtf8(logFile).contains(QStringLiteral("[DEBUG]")));

            mma::diag::detailed(true);
            QVERIFY(mma::diag::isDetailed());
            {
                mma::diag::OperationScope op(QStringLiteral("test-build"));
                mma::diag::debug(QStringLiteral("Копирование страницы | ref=%1").arg(mma::diag::reference(secretPath)));
                // Even if caller accidentally embeds URLs, cookies, API keys, or paths, sanitizeText scrubs them!
                mma::diag::info(QStringLiteral("Проверка %1 %2 ipb_pass_hash=deadbeef123 igneous=99999 sk-secretkey987654321")
                                    .arg(secretPath, QStringLiteral("https://private.test/?token=xyz")));
            }
        }

        QVERIFY(!mma::diag::isDetailed());
        const QString data = readUtf8(logFile);
        QVERIFY(data.contains(QStringLiteral("session=")));
        QVERIFY(data.contains(QStringLiteral("op=test-build")));
        QVERIFY(data.contains(QStringLiteral("Копирование страницы")));
        QVERIFY(data.contains(QStringLiteral("event=session.end")));

        for (const QString& forbidden : {
                 QStringLiteral("Private Work"),
                 QStringLiteral("private.test"),
                 QStringLiteral("token=xyz"),
                 QStringLiteral("deadbeef123"),
                 QStringLiteral("99999"),
                 QStringLiteral("sk-secretkey987654321"),
                 QStringLiteral("[ERROR]"),
             }) {
            QVERIFY2(!data.contains(forbidden), qPrintable(QStringLiteral("Leaked: ") + forbidden));
        }
    }

    void corrupt_image_chain() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString home = temp.path();
        const QString logFile = QDir(home).filePath(QStringLiteral("logs/manager.log"));
        const QString badPath = QDir(home).filePath(QStringLiteral("Private Work/02/1.png"));

        {
            mma::diag::Session sess(home, QStringLiteral("1.8.0-test"), QStringLiteral("6.8.3"));
            mma::diag::OperationScope op(QStringLiteral("corrupt"));
            mma::diag::detailed(true);
            mma::diag::debug(QStringLiteral("Проверка страницы | page=2"));
            const mma::diag::AppError err(
                (QStringLiteral("Страница повреждена • ") + badPath).toStdString(),
                "ValueError",
                "UnidentifiedImageError");
            mma::diag::fault(QStringLiteral("Ошибка публикации"), err);
            mma::diag::info(QStringLiteral("Исходное состояние восстановлено"));
        }

        const QString data = readUtf8(logFile);
        QVERIFY(data.contains(QStringLiteral("Проверка страницы | page=2")));
        QVERIFY(data.contains(QStringLiteral("Страница повреждена")));
        QVERIFY(data.contains(QStringLiteral("UnidentifiedImageError")));
        QVERIFY(data.contains(QStringLiteral("test_diagnostics.cpp:")));
        QVERIFY(data.contains(QStringLiteral("op=corrupt")));
        QVERIFY(data.indexOf(QStringLiteral("[ERROR]")) < data.indexOf(QStringLiteral("Исходное состояние восстановлено")));
        QVERIFY(!data.contains(QStringLiteral("Private Work")));
    }

    void cancel_not_error() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString home = temp.path();
        const QString logFile = QDir(home).filePath(QStringLiteral("logs/manager.log"));

        {
            mma::diag::Session sess(home, QStringLiteral("1.8.0-test"), QStringLiteral("6.8.3"));
            bool caught = false;
            try {
                mma::diag::guardedRun(sess, []() { throw mma::diag::CancelledError(); });
            } catch (const mma::diag::CancelledError&) {
                caught = true;
            }
            QVERIFY(caught);
        }

        const QString data = readUtf8(logFile);
        QVERIFY(!data.contains(QStringLiteral("[ERROR]")));
        QVERIFY(data.contains(QStringLiteral("прервана")));
    }

    void rotation_and_restart() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString home = temp.path();
        const QString logsDir = QDir(home).filePath(QStringLiteral("logs"));
        const QString logFile = QDir(logsDir).filePath(QStringLiteral("manager.log"));

        {
            mma::diag::Session sess(home, QStringLiteral("1.8.0-test"), QStringLiteral("6.8.3"),
                                    800, mma::diag::kDefaultBackups);
            for (int i = 0; i < 100; ++i) {
                mma::diag::info(QStringLiteral("Проверка ротации %1").arg(i));
            }
        }

        const QStringList files = QDir(logsDir).entryList({QStringLiteral("manager.log*")}, QDir::Files);
        QCOMPARE(files.size(), 1 + mma::diag::kDefaultBackups);
        QVERIFY(readUtf8(logFile).contains(QStringLiteral("Проверка ротации 99")));

        // Clean restart must NOT report an unfinished session.
        {
            mma::diag::Session sess(home, QStringLiteral("1.8.0-test"), QStringLiteral("6.8.3"));
        }
        QVERIFY(!readUtf8(logFile).contains(QStringLiteral("без записи о штатном")));

        // Simulate abrupt crash (tail without event=session.end).
        {
            QFile f(logFile);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Append));
            f.write("Interrupted\n");
        }
        {
            mma::diag::Session sess(home, QStringLiteral("1.8.0-test"), QStringLiteral("6.8.3"));
        }
        QVERIFY(readUtf8(logFile).contains(QStringLiteral("без записи о штатном")));
    }

    void unavailable_sink() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString home = temp.path();
        QFile blocker(QDir(home).filePath(QStringLiteral("logs")));
        QVERIFY(blocker.open(QIODevice::WriteOnly | QIODevice::Truncate));
        blocker.write("not a folder");
        blocker.close();

        {
            mma::diag::Session sess(home, QStringLiteral("1.8.0-test"), QStringLiteral("6.8.3"));
            QVERIFY(!mma::diag::available());
            mma::diag::info(QStringLiteral("Приложение продолжает работать"));
            mma::diag::error(QStringLiteral("Ошибки без доступного диска не роняют приложение"));
        }
    }

    void unhandled_exception() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString home = temp.path();
        const QString logFile = QDir(home).filePath(QStringLiteral("logs/manager.log"));

        bool caught = false;
        try {
            mma::diag::Session sess(home, QStringLiteral("1.8.0-test"), QStringLiteral("6.8.3"));
            mma::diag::guardedRun(sess, []() {
                throw std::runtime_error("https://private.test/?token=xyz");
            });
        } catch (const std::runtime_error&) {
            caught = true;
        }
        QVERIFY(caught);

        const QString data = readUtf8(logFile);
        QVERIFY(data.contains(QStringLiteral("RuntimeError")));
        QVERIFY(data.contains(QStringLiteral("test_diagnostics.cpp:")));
        QVERIFY(!data.contains(QStringLiteral("token")));
        QVERIFY(!data.contains(QStringLiteral("private.test")));
        QVERIFY(!data.contains(QStringLiteral("event=session.end")));
    }
};

QTEST_MAIN(DiagnosticsTest)
#include "test_diagnostics.moc"
