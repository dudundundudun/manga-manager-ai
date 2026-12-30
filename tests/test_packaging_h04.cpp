#include "core/mcp_clients.hpp"
#include "core/win_paths.hpp"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIcon>
#include <QImageReader>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QtTest>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#endif

namespace {

bool copyFileExact(const QString& src, const QString& dst) {
    if (QFileInfo::exists(dst)) {
        QFile::remove(dst);
    }
    return QFile::copy(src, dst);
}

QByteArray readAllBytes(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return {};
    }
    return f.readAll();
}

}  // namespace

class TestPackagingH04 : public QObject {
    Q_OBJECT

private slots:
    void stagedMcpUpdateBlockedWhileLockedThenPromotes();
    void appExeHasNativeIconAndMcpExeHasValidMetadata();
    void mcpUpdaterBatPromotesStagedBinary();
};

void TestPackagingH04::stagedMcpUpdateBlockedWhileLockedThenPromotes() {
    const QString realMcpExe = QString::fromUtf8(MMA_MCP_EXE);
    QVERIFY2(QFileInfo(realMcpExe).isFile(), "Built manga-manager-mcp.exe must exist");

    QTemporaryDir tmp(QDir::tempPath() + QStringLiteral("/mma-h04-stage-XXXXXX"));
    QVERIFY(tmp.isValid());
    const QString dir = mma::core::normalizeWinPath(tmp.path());

    // No staged file -> returns false cleanly
    QVERIFY(!mma::core::applyStagedMcpUpdate(dir));

    // Copy real manga-manager-mcp.exe into isolated temp folder and run it (blocks on stdin)
    // so Windows genuinely locks the executable image on disk.
    const QString curExe = mma::core::winJoinPath(dir, QStringLiteral("manga-manager-mcp.exe"));
    const QString stagedExe = mma::core::winJoinPath(dir, QStringLiteral("manga-manager-mcp-new.exe"));
    QVERIFY(copyFileExact(realMcpExe, curExe));

    // Stage a distinct file (real EXE bytes + harmless trailing marker) to prove atomic replacement
    QByteArray newBytes = readAllBytes(realMcpExe);
    QVERIFY(!newBytes.isEmpty());
    const QByteArray marker("MMA_H04_STAGED_MARKER_V2");
    newBytes.append(marker);
    {
        QFile out(stagedExe);
        QVERIFY(out.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(out.write(newBytes), newBytes.size());
    }

    const QString tempDb = mma::core::winJoinPath(dir, QStringLiteral("temp.db"));
    QProcess lockProc;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("PATH"),
               QString::fromUtf8(MMA_QT6_BIN_DIR) + QLatin1Char(';') +
                   env.value(QStringLiteral("PATH")));
    lockProc.setProcessEnvironment(env);
    lockProc.start(curExe, QStringList{QStringLiteral("--db"), tempDb});
    QVERIFY2(lockProc.waitForStarted(10000), "Temporary MCP process failed to start");

    // Verify it is actually responsive while holding its own EXE image locked
    lockProc.write("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"ping\"}\n");
    QVERIFY2(lockProc.waitForReadyRead(10000), "Running MCP process did not reply to ping");
    const QByteArray pingReply = lockProc.readAllStandardOutput();
    QVERIFY(pingReply.contains("\"id\":1"));

    // While running & locked, applyStagedMcpUpdate MUST return false and preserve BOTH files
    QVERIFY(!mma::core::applyStagedMcpUpdate(dir));
    QVERIFY(QFileInfo(curExe).isFile());
    QVERIFY(QFileInfo(stagedExe).isFile());
    QVERIFY(!readAllBytes(curExe).endsWith(marker));

    // Close stdin so the MCP server exits cleanly and releases the Windows image lock
    lockProc.closeWriteChannel();
    QVERIFY2(lockProc.waitForFinished(10000), "Temporary MCP process did not exit cleanly");
    QCOMPARE(lockProc.exitCode(), 0);

    // Now applyStagedMcpUpdate MUST succeed, replacing curExe with stagedExe and removing -new.exe
    QVERIFY(mma::core::applyStagedMcpUpdate(dir));
    QVERIFY(QFileInfo(curExe).isFile());
    QVERIFY(!QFileInfo::exists(stagedExe));
    QVERIFY(readAllBytes(curExe).endsWith(marker));

    // Subsequent call with no -new.exe returns false cleanly
    QVERIFY(!mma::core::applyStagedMcpUpdate(dir));
}

void TestPackagingH04::appExeHasNativeIconAndMcpExeHasValidMetadata() {
    const QString projectDir = QString::fromUtf8(QT_TESTCASE_SOURCEDIR);
    const QString icoPath = mma::core::winJoinPath(
        mma::core::winJoinPath(mma::core::winJoinPath(projectDir, QStringLiteral("src")),
                               QStringLiteral("app")),
        QStringLiteral("manga.ico"));
    QVERIFY2(QFileInfo(icoPath).isFile(), "Source src/app/manga.ico must exist");

    QImageReader reader(icoPath);
    QVERIFY2(reader.canRead(), "Qt qico plugin must decode src/app/manga.ico");
    QVERIFY2(reader.imageCount() >= 4, "manga.ico should contain multiple DPI sizes");
    const QIcon icon(icoPath);
    QVERIFY(!icon.pixmap(32, 32).isNull());
    QVERIFY(!icon.pixmap(256, 256).isNull());

    const QString appExe = QString::fromUtf8(MMA_APP_EXE);
    QVERIFY2(QFileInfo(appExe).isFile(), "Built Manga Manager AI.exe must exist");

#ifdef Q_OS_WIN
    const std::wstring appWide = mma::core::normalizeWinPath(appExe).toStdWString();
    HICON largeIcon = nullptr;
    HICON smallIcon = nullptr;
    const UINT extracted = ExtractIconExW(appWide.c_str(), 0, &largeIcon, &smallIcon, 1);
    QVERIFY2(extracted >= 1 && (largeIcon != nullptr || smallIcon != nullptr),
             "Manga Manager AI.exe must contain an embedded Windows icon resource");
    if (largeIcon) DestroyIcon(largeIcon);
    if (smallIcon) DestroyIcon(smallIcon);
#endif
}

void TestPackagingH04::mcpUpdaterBatPromotesStagedBinary() {
    const QString projectDir = QString::fromUtf8(QT_TESTCASE_SOURCEDIR);
    const QString batSrc = mma::core::winJoinPath(
        projectDir, QStringLiteral("Обновить MCP (запустить 1 раз).bat"));
    QVERIFY2(QFileInfo(batSrc).isFile(), "MCP updater BAT must exist");

    QTemporaryDir tmp(QDir::tempPath() + QStringLiteral("/mma-h04-bat-XXXXXX"));
    QVERIFY(tmp.isValid());
    const QString dir = mma::core::normalizeWinPath(tmp.path());

    const QString batDst = mma::core::winJoinPath(dir, QStringLiteral("update_mcp.bat"));
    QVERIFY(copyFileExact(batSrc, batDst));

    const QString curExe = mma::core::winJoinPath(dir, QStringLiteral("manga-manager-mcp.exe"));
    const QString stagedExe = mma::core::winJoinPath(dir, QStringLiteral("manga-manager-mcp-new.exe"));
    {
        QFile f1(curExe);
        QVERIFY(f1.open(QIODevice::WriteOnly));
        f1.write("OLD_BINARY");
        QFile f2(stagedExe);
        QVERIFY(f2.open(QIODevice::WriteOnly));
        f2.write("NEW_BINARY_V2");
    }

    QProcess bat;
    bat.start(QStringLiteral("cmd.exe"), QStringList{QStringLiteral("/c"), batDst, QStringLiteral("--no-pause")});
    QVERIFY2(bat.waitForFinished(10000), "Updater BAT did not finish");
    QCOMPARE(bat.exitCode(), 0);
    QVERIFY(!QFileInfo::exists(stagedExe));
    QCOMPARE(readAllBytes(curExe), QByteArray("NEW_BINARY_V2"));
}

QTEST_MAIN(TestPackagingH04)
#include "test_packaging_h04.moc"
