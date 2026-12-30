#include "core/ai_models.hpp"
#include "core/json_codec.hpp"
#include "core/online.hpp"
#include "core/scanner.hpp"
#include "core/smart_vision.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"
#include "core/zip_writer.hpp"
#include "ui/main_window.hpp"
#include "ui/settings_dialog.hpp"
#include "ui/viewer.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QtTest>

using namespace mma::core;

namespace {

QByteArray readAllBytes(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return f.readAll();
}

QString createSmartVisionZip(const QString& zipPath,
                             const QByteArray& dllBytes,
                             const QString& version = QStringLiteral("1.20.1"),
                             int abiVersion = kSmartVisionAbiVersion,
                             bool requiresPython = false,
                             const QString& extraRelPath = {},
                             const QString& overrideDllSha = {}) {
    const QByteArray licenseBytes = "ONNX Runtime MIT License (test fixture)\n";
    const QString dllSha = overrideDllSha.isEmpty() ? sha256BytesHex(dllBytes) : overrideDllSha;
    const QString licSha = sha256BytesHex(licenseBytes);

    JsonArray files;
    files.emplace_back(JsonObject{
        {QStringLiteral("path"), QStringLiteral("onnxruntime.dll")},
        {QStringLiteral("sha256"), dllSha},
        {QStringLiteral("size"), qint64(dllBytes.size())},
        {QStringLiteral("required"), true},
    });
    files.emplace_back(JsonObject{
        {QStringLiteral("path"), QStringLiteral("THIRD_PARTY_LICENSES.txt")},
        {QStringLiteral("sha256"), licSha},
        {QStringLiteral("size"), qint64(licenseBytes.size())},
        {QStringLiteral("required"), false},
    });
    if (!extraRelPath.isEmpty()) {
        const QByteArray dummy = "bad";
        files.emplace_back(JsonObject{
            {QStringLiteral("path"), extraRelPath},
            {QStringLiteral("sha256"), sha256BytesHex(dummy)},
            {QStringLiteral("size"), qint64(dummy.size())},
            {QStringLiteral("required"), true},
        });
    }

    const JsonObject manifest{
        {QStringLiteral("schema"), kSmartVisionSchemaVersion},
        {QStringLiteral("module"), QString::fromLatin1(kSmartVisionModuleId)},
        {QStringLiteral("abi_version"), abiVersion},
        {QStringLiteral("version"), version},
        {QStringLiteral("arch"), QStringLiteral("win-x64")},
        {QStringLiteral("runtime"), QStringLiteral("onnxruntime-directml")},
        {QStringLiteral("requires_python"), requiresPython},
        {QStringLiteral("files"), std::move(files)},
    };
    const QByteArray manifestBytes = dumpJsonUtf8(manifest);

    StoredZipWriter writer(zipPath);
    writer.addBytes(QStringLiteral("manifest.json"), manifestBytes);
    writer.addBytes(QStringLiteral("onnxruntime.dll"), dllBytes);
    writer.addBytes(QStringLiteral("THIRD_PARTY_LICENSES.txt"), licenseBytes);
    if (!extraRelPath.isEmpty()) {
        writer.addBytes(extraRelPath, QByteArray("bad"));
    }
    writer.finish();
    return sha256FileHex(zipPath);
}

QProcessEnvironment pythonFreeEnv() {
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    // Strip all user/Python directories from PATH; keep only System32 and Qt6 bin.
    const QString sysRoot = qEnvironmentVariable("SystemRoot", QStringLiteral("C:\\Windows"));
    const QString cleanPath =
        QStringLiteral("%1\\System32;%2").arg(sysRoot, QString::fromUtf8(MMA_QT6_BIN_DIR));
    env.insert(QStringLiteral("PATH"), cleanPath);
    env.remove(QStringLiteral("PYTHONHOME"));
    env.remove(QStringLiteral("PYTHONPATH"));
    env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
    return env;
}

}  // namespace

class SmartVisionJ05Test : public QObject {
    Q_OBJECT
    QTemporaryDir temp_;
    QByteArray mockOrtBytes_;
    ScanReport scan_;

private slots:
    void initTestCase() {
        QVERIFY(temp_.isValid());
        const QString mockDllPath = QString::fromUtf8(MMA_MOCK_ORT_DLL);
        QVERIFY2(QFileInfo::exists(mockDllPath), qPrintable(mockDllPath));
        mockOrtBytes_ = readAllBytes(mockDllPath);
        QVERIFY(mockOrtBytes_.size() > 1024);

        // Prepare a tiny temporary manga chapter to verify reading is never disrupted.
        const QString libRoot = normalizeWinPath(temp_.filePath(QStringLiteral("Library")));
        const QString chapterDir = winJoinPath(libRoot, QStringLiteral("[Test] Sample Chapter 01"));
        QVERIFY(QDir().mkpath(chapterDir));
        for (int i = 1; i <= 2; ++i) {
            QImage page(80, 120, QImage::Format_RGB32);
            page.fill(i == 1 ? Qt::blue : Qt::green);
            QVERIFY(page.save(winJoinPath(chapterDir, QStringLiteral("%1.png").arg(i))));
        }
        scan_ = scanLibrary({libRoot});
        QCOMPARE(scan_.items.size(), std::size_t{1});
    }

    void rejectsBadChecksumsVersionsPathsAndCorruptBinaries() {
        const QString userRoot = temp_.filePath(QStringLiteral("guard_home"));
        const QString modDir = smartVisionModuleDir(userRoot);

        // 1. Valid package rejected on wrong archive SHA-256.
        const QString goodZip = temp_.filePath(QStringLiteral("good_pkg.zip"));
        const QString goodSha = createSmartVisionZip(goodZip, mockOrtBytes_);
        QVERIFY(!goodSha.isEmpty());

        SmartVisionPackageSpec badShaSpec;
        badShaSpec.source = goodZip;
        badShaSpec.expectedSha256 = QString(64, QLatin1Char('0'));
        const auto badShaRes = installSmartVisionModule(modDir, badShaSpec);
        QVERIFY(!badShaRes.ok);
        QVERIFY(badShaRes.error.contains(QStringLiteral("SHA-256")));
        QVERIFY(!QDir(modDir).exists());

        // 2. Wrong expected version rejected.
        SmartVisionPackageSpec badVerSpec;
        badVerSpec.source = goodZip;
        badVerSpec.expectedSha256 = goodSha;
        badVerSpec.expectedVersion = QStringLiteral("1.19.0");
        const auto badVerRes = installSmartVisionModule(modDir, badVerSpec);
        QVERIFY(!badVerRes.ok);
        QVERIFY(badVerRes.error.contains(QStringLiteral("Версия")));
        QVERIFY(!QDir(modDir).exists());

        // 3. Unsupported manifest version (below 1.17.0) rejected.
        const QString oldVerZip = temp_.filePath(QStringLiteral("old_ver.zip"));
        createSmartVisionZip(oldVerZip, mockOrtBytes_, QStringLiteral("1.16.3"));
        const auto oldRes = installSmartVisionModule(modDir, SmartVisionPackageSpec{oldVerZip});
        QVERIFY(!oldRes.ok);
        QVERIFY(oldRes.error.contains(QStringLiteral("1.16.3")));

        // 4. Module declaring requires_python=true rejected.
        const QString pyZip = temp_.filePath(QStringLiteral("py_req.zip"));
        createSmartVisionZip(pyZip, mockOrtBytes_, QStringLiteral("1.20.1"), kSmartVisionAbiVersion, true);
        const auto pyRes = installSmartVisionModule(modDir, SmartVisionPackageSpec{pyZip});
        QVERIFY(!pyRes.ok);
        QVERIFY(pyRes.error.contains(QStringLiteral("Python")));

        // 5. Zip-Slip relative path traversal rejected.
        const QString slipZip = temp_.filePath(QStringLiteral("slip.zip"));
        createSmartVisionZip(slipZip, mockOrtBytes_, QStringLiteral("1.20.1"), kSmartVisionAbiVersion, false,
                             QStringLiteral("../escape.dll"));
        const auto slipRes = installSmartVisionModule(modDir, SmartVisionPackageSpec{slipZip});
        QVERIFY(!slipRes.ok);
        QVERIFY(slipRes.error.contains(QStringLiteral("Небезопасный путь")));

        // 6. Per-file manifest SHA-256 mismatch rejected.
        const QString badEntryZip = temp_.filePath(QStringLiteral("bad_entry.zip"));
        createSmartVisionZip(badEntryZip, mockOrtBytes_, QStringLiteral("1.20.1"), kSmartVisionAbiVersion, false, {},
                             QString(64, QLatin1Char('f')));
        const auto badEntryRes = installSmartVisionModule(modDir, SmartVisionPackageSpec{badEntryZip});
        QVERIFY(!badEntryRes.ok);
        QVERIFY(badEntryRes.error.contains(QStringLiteral("SHA-256")));

        // 7. Corrupt non-DLL bytes matching manifest SHA-256 rejected by staged LoadLibrary probe.
        const QString corruptZip = temp_.filePath(QStringLiteral("corrupt_dll.zip"));
        createSmartVisionZip(corruptZip, QByteArray("not a valid PE binary"), QStringLiteral("1.20.1"));
        const auto corruptRes = installSmartVisionModule(modDir, SmartVisionPackageSpec{corruptZip});
        QVERIFY(!corruptRes.ok);
        QVERIFY(corruptRes.error.contains(QStringLiteral("onnxruntime.dll")));
        QVERIFY(!QDir(modDir).exists());

        // 8. Remote URL blocked unless allowRemote=true, HTTPS, and expectedSha256 are all set.
        SmartVisionPackageSpec remoteSpec;
        remoteSpec.source = QStringLiteral("https://example.invalid/smart_vision.zip");
        remoteSpec.allowRemote = false;
        QVERIFY(!installSmartVisionModule(modDir, remoteSpec).ok);
        remoteSpec.allowRemote = true;
        remoteSpec.expectedSha256.clear();
        QVERIFY(!installSmartVisionModule(modDir, remoteSpec).ok);
        remoteSpec.source = QStringLiteral("http://example.invalid/smart_vision.zip");
        remoteSpec.expectedSha256 = goodSha;
        QVERIFY(!installSmartVisionModule(modDir, remoteSpec).ok);

        // 9. Remote HTTPS install with mocked transport + valid SHA-256 succeeds cleanly.
        const QByteArray zipBytes = readAllBytes(goodZip);
        ScopedHttpTransport mockNet([&](const HttpRequest& req, const OnlineCancelCheck&) {
            if (req.url == QLatin1String("https://example.invalid/smart_vision.zip")) {
                return HttpResponse{200, zipBytes, {}, false, false};
            }
            return HttpResponse{404, {}, {}, false, false};
        });
        remoteSpec.source = QStringLiteral("https://example.invalid/smart_vision.zip");
        remoteSpec.expectedSha256 = goodSha;
        remoteSpec.expectedVersion = QStringLiteral("1.20.1");
        const auto remoteRes = installSmartVisionModule(modDir, remoteSpec);
        QVERIFY2(remoteRes.ok, qPrintable(remoteRes.error));
        QCOMPARE(remoteRes.version, QStringLiteral("1.20.1"));
        QVERIFY(remoteRes.status.ready);
        QVERIFY(remoteRes.status.onnxRuntimeLoaded);
        QVERIFY(remoteRes.status.directMlEpAvailable);
        QVERIFY(!remoteRes.status.requiresPython);
        QVERIFY(uninstallSmartVisionModule(modDir));
        QVERIFY(!QDir(modDir).exists());

        // 10. Uninstall refuses arbitrary paths not ending in smart_vision.
        QString err;
        QVERIFY(!uninstallSmartVisionModule(userRoot, &err));
        QVERIFY(!err.isEmpty());
    }

    void oneCommandCliInstallStatusUninstallWithoutPython() {
        const QString appExe = QString::fromUtf8(MMA_APP_EXE);
        QVERIFY2(QFileInfo::exists(appExe), qPrintable(appExe));

        const QString cliHome = temp_.filePath(QStringLiteral("cli_user_home"));
        const QString pkgZip = temp_.filePath(QStringLiteral("smart_vision_1.20.1.zip"));
        const QString pkgSha = createSmartVisionZip(pkgZip, mockOrtBytes_);

        // Verify formatted one-command string includes required arguments.
        const QString cmdStr =
            formatSmartVisionInstallCommand(appExe, pkgZip, pkgSha, QStringLiteral("1.20.1"), cliHome);
        QVERIFY(cmdStr.contains(QStringLiteral("--install-smart-vision")));
        QVERIFY(cmdStr.contains(pkgSha));

        const QProcessEnvironment cleanEnv = pythonFreeEnv();

        // 1. One-command install via native EXE with Python stripped from PATH.
        {
            QProcess proc;
            proc.setProcessEnvironment(cleanEnv);
            proc.start(appExe, {QStringLiteral("--install-smart-vision"), pkgZip,
                                QStringLiteral("--sha256"), pkgSha,
                                QStringLiteral("--version"), QStringLiteral("1.20.1"),
                                QStringLiteral("--home"), cliHome});
            QVERIFY(proc.waitForStarted(10000));
            QVERIFY(proc.waitForFinished(15000));
            const QByteArray out = proc.readAllStandardOutput();
            const QByteArray err = proc.readAllStandardError();
            QCOMPARE(proc.exitStatus(), QProcess::NormalExit);
            QVERIFY2(proc.exitCode() == 0, qPrintable(QString::fromUtf8(err)));
            const auto parsed = parseJson(out);
            QVERIFY2(parsed && parsed->isObject(), qPrintable(QString::fromUtf8(out)));
            const auto& obj = parsed->asObject();
            QVERIFY(obj.value(u"ok").toBool());
            QCOMPARE(obj.value(u"version").toString(), QStringLiteral("1.20.1"));
            QCOMPARE(obj.value(u"package_sha256").toString(), pkgSha);
            const auto& st = obj.value(u"status").asObject();
            QVERIFY(st.value(u"ready").toBool());
            QVERIFY(st.value(u"onnx_runtime_loaded").toBool());
            QVERIFY(st.value(u"directml_ep_available").toBool());
            QVERIFY(!st.value(u"requires_python").toBool());
        }

        // 2. One-command status probe confirms ONNX Runtime + Windows DirectML capabilities.
        {
            QProcess proc;
            proc.setProcessEnvironment(cleanEnv);
            proc.start(appExe, {QStringLiteral("--smart-vision-status"), QStringLiteral("--home"), cliHome});
            QVERIFY(proc.waitForFinished(15000));
            QCOMPARE(proc.exitCode(), 0);
            const auto parsed = parseJson(proc.readAllStandardOutput());
            QVERIFY(parsed && parsed->isObject());
            const auto& st = parsed->asObject();
            QVERIFY(st.value(u"installed").toBool());
            QVERIFY(st.value(u"verified").toBool());
            QVERIFY(st.value(u"ready").toBool());
            QCOMPARE(st.value(u"runtime_version").toString(), QStringLiteral("1.20.1"));
            QVERIFY(st.value(u"directml_ep_available").toBool());
            const QString provider = st.value(u"active_provider").toString();
            QVERIFY(provider == QLatin1String("DirectML") || provider == QLatin1String("CPU"));
            if (st.value(u"directml_supported").toBool()) {
                QCOMPARE(provider, QStringLiteral("DirectML"));
                QVERIFY(!st.value(u"gpu_name").toString().isEmpty());
            }
        }

        // 3. One-command uninstall cleanly removes module directory.
        {
            QProcess proc;
            proc.setProcessEnvironment(cleanEnv);
            proc.start(appExe, {QStringLiteral("--uninstall-smart-vision"), QStringLiteral("--home"), cliHome});
            QVERIFY(proc.waitForFinished(15000));
            QCOMPARE(proc.exitCode(), 0);
            QVERIFY(!QDir(smartVisionModuleDir(cliHome)).exists());
        }
    }

    void failureDisableAndUninstallInSettingsNeverDisruptReading() {
        const QString home = temp_.filePath(QStringLiteral("ui_profile_home"));
        const QString pkgZip = temp_.filePath(QStringLiteral("ui_pkg.zip"));
        const QString pkgSha = createSmartVisionZip(pkgZip, mockOrtBytes_);

        mma::ui::MainWindow window(home, false);
        QVERIFY(window.hasOpenProfile());
        window.store()->saveScan(scan_);

        auto verifyReadingWorks = [&]() {
            mma::ui::PageViewer reader(scan_.items.front(), window.store());
            reader.show();
            QCOMPARE(reader.pageCount(), 2);
            QTRY_VERIFY_WITH_TIMEOUT(reader.lastPageLoadedOk(), 5000);
            QCOMPARE(reader.displayedImage().pixelColor(10, 10), QColor(Qt::blue));
            reader.go(1);
            QTRY_VERIFY_WITH_TIMEOUT(!reader.displayedImage().isNull() &&
                                     reader.displayedImage().pixelColor(10, 10) == QColor(Qt::green),
                                     5000);
            reader.close();
        };

        // 1. Reading works before module installation.
        verifyReadingWorks();

        // 2. Install via SettingsDialog, verify G12 expert spoiler stays collapsed by default.
        {
            auto dlg = window.createSettingsDialog();
            QVERIFY(!dlg->advancedAiToggle()->isChecked());
            QVERIFY(dlg->advancedAiContainer()->isHidden());
            QVERIFY(!dlg->smartVisionUninstallButton()->isEnabled());

            SmartVisionPackageSpec spec;
            spec.source = pkgZip;
            spec.expectedSha256 = pkgSha;
            spec.expectedVersion = QStringLiteral("1.20.1");
            const auto res = dlg->installSmartVisionPackage(spec);
            QVERIFY2(res.ok, qPrintable(res.error));
            QVERIFY(dlg->smartVisionEnabledCheck()->isChecked());
            QVERIFY(dlg->smartVisionUninstallButton()->isEnabled());
            QVERIFY(dlg->smartVisionStatusLabel()->text().contains(QStringLiteral("1.20.1")));
        }

        // 3. Tamper installed onnxruntime.dll -> graceful failure, reading unaffected!
        const QString modDir = smartVisionModuleDir(home);
        {
            QFile dll(winJoinPath(modDir, QStringLiteral("onnxruntime.dll")));
            QVERIFY(dll.open(QIODevice::Append));
            dll.write("TAMPERED");
            dll.close();
            const auto brokenStatus =
                probeSmartVisionCapabilities(modDir, loadSmartVisionConfig(*window.store()));
            QVERIFY(brokenStatus.installed);
            QVERIFY(!brokenStatus.verified);
            QVERIFY(!brokenStatus.ready);
            QVERIFY(!brokenStatus.onnxRuntimeLoaded);
            QVERIFY(brokenStatus.error.contains(QStringLiteral("размер")) ||
                    brokenStatus.error.contains(QStringLiteral("SHA-256")));
        }
        verifyReadingWorks();

        // 4. Reinstall cleanly, then disable module -> persists in SQLite, reading unaffected!
        {
            auto dlg = window.createSettingsDialog();
            SmartVisionPackageSpec spec;
            spec.source = pkgZip;
            spec.expectedSha256 = pkgSha;
            QVERIFY(dlg->installSmartVisionPackage(spec).ok);
            dlg->setSmartVisionEnabled(false);
            const auto disabledStatus = dlg->refreshSmartVisionStatus();
            QVERIFY(disabledStatus.installed);
            QVERIFY(disabledStatus.verified);
            QVERIFY(!disabledStatus.enabled);
            QVERIFY(!disabledStatus.ready);
            QVERIFY(!disabledStatus.onnxRuntimeLoaded);
        }
        QVERIFY(!loadSmartVisionConfig(*window.store()).enabled);
        verifyReadingWorks();

        // 5. Uninstall module via SettingsDialog -> cleanly removed, reading unaffected!
        {
            auto dlg = window.createSettingsDialog();
            QString err;
            QVERIFY2(dlg->uninstallSmartVision(&err), qPrintable(err));
            QVERIFY(!QDir(modDir).exists());
            QVERIFY(!dlg->smartVisionEnabledCheck()->isChecked());
            QVERIFY(!dlg->smartVisionUninstallButton()->isEnabled());
        }
        verifyReadingWorks();
    }
};

QTEST_MAIN(SmartVisionJ05Test)
#include "test_smart_vision_j05.moc"
