#include "core/builder.hpp"
#include "core/diagnostics.hpp"
#include "core/metadata.hpp"
#include "core/planner.hpp"
#include "core/reading_state.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"
#include "core/zip_reader.hpp"
#include "ui/main_window.hpp"

#include <QApplication>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QMap>
#include <QPainter>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma;

namespace {

void writeDistinctPng(const QString& path, const QColor& bg, int seed) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QImage img(48, 64, QImage::Format_RGB32);
    img.fill(bg);
    QPainter p(&img);
    p.setBrush(QColor((seed * 53) % 255, (seed * 97) % 255, 180));
    p.drawRect(6 + (seed % 10), 8, 24, 36);
    p.end();
    QVERIFY2(img.save(path, "PNG"), qPrintable(path));
}

void writeUtf8File(const QString& path, const QByteArray& bytes) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Truncate), qPrintable(path));
    QCOMPARE(f.write(bytes), bytes.size());
    f.close();
}

QByteArray readAllBytes(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return f.readAll();
}

QMap<QString, QByteArray> snapshotTree(const QString& root) {
    QMap<QString, QByteArray> out;
    const QDir base(root);
    std::function<void(const QString&)> walk = [&](const QString& cur) {
        for (const core::WinDirEntry& e : core::enumerateDirectory(cur)) {
            if (e.isDir()) {
                walk(e.fullPath);
            } else if (e.isRegularFile()) {
                out.insert(base.relativeFilePath(e.fullPath), readAllBytes(e.fullPath));
            }
        }
    };
    if (QDir(root).exists()) {
        walk(root);
    }
    return out;
}

struct SimulatedHardCrash {};

}  // namespace

class TestComicInfoExportE12 final : public QObject {
    Q_OBJECT

private slots:
    void build_comicinfo_xml_roundtrip_escaping_and_actual_page_count() {
        core::ComicInfo src;
        src.valid = true;
        src.series = QStringLiteral("После дождя & Солнце <Special>");
        src.title = QStringLiteral("После дождя & Солнце \"Издание\"");
        src.writer = QStringLiteral("Аки Мори, 鈴木");
        src.translator = QStringLiteral("Moon Team");
        src.number = QStringLiteral("1-3");
        src.volume = QStringLiteral("1");
        src.count = QStringLiteral("3");
        src.pageCount = QStringLiteral("42");
        src.languageIso = QStringLiteral("ru");
        src.urls = {QStringLiteral("https://mangadex.org/title/abc-123"),
                    QStringLiteral("https://e-hentai.org/g/12345/abcdef0123/")};
        src.alternateSeries = QStringLiteral("After Rain");
        src.notes = QStringLiteral("Exported by Manga Manager AI");

        const QByteArray xmlBytes = core::buildComicInfoXml(src);
        QVERIFY(xmlBytes.contains("<ComicInfo>"));
        QVERIFY(xmlBytes.contains("<PageCount>42</PageCount>"));
        QVERIFY(!xmlBytes.contains("<!DOCTYPE"));

        const core::XmlReadResult parsed = core::readXmlBytes(xmlBytes);
        QVERIFY(parsed.warnings.isEmpty());
        QVERIFY(parsed.info.valid);
        QCOMPARE(parsed.info.series, src.series);
        QCOMPARE(parsed.info.title, src.title);
        QCOMPARE(parsed.info.writer, src.writer);
        QCOMPARE(parsed.info.translator, src.translator);
        QCOMPARE(parsed.info.number, src.number);
        QCOMPARE(parsed.info.volume, src.volume);
        QCOMPARE(parsed.info.count, src.count);
        QCOMPARE(parsed.info.pageCount, QStringLiteral("42"));
        QCOMPARE(parsed.info.languageIso, QStringLiteral("ru"));
        QCOMPARE(parsed.info.urls, src.urls);
        QCOMPARE(parsed.info.alternateSeries, src.alternateSeries);
        QCOMPARE(parsed.info.notes, src.notes);
    }

    void publish_cbz_and_zip_with_comicinfo_preserves_originals_page_order_integrity_and_tamper_detection() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = core::winJoinPath(tmp.path(), QStringLiteral("library"));
        const QString out = core::winJoinPath(tmp.path(), QStringLiteral("output"));
        const QString dbPath = core::winJoinPath(tmp.path(), QStringLiteral("profile\\manager.db"));
        QDir().mkpath(lib);
        QDir().mkpath(out);
        QDir().mkpath(core::winParentPath(dbPath));

        // Chapter 1 (2 pages) with gallery ComicInfo.xml containing stale PageCount=99 and fandom "Summer Festival"
        const QString ch1 = core::winJoinPath(lib, QStringLiteral("[Aki Mori] Sea Ch. 1 [RU]"));
        writeDistinctPng(core::winJoinPath(ch1, QStringLiteral("1.png")), Qt::red, 1);
        writeDistinctPng(core::winJoinPath(ch1, QStringLiteral("2.png")), Qt::darkRed, 2);
        writeUtf8File(
            core::winJoinPath(ch1, QStringLiteral("ComicInfo.xml")),
            R"(<?xml version="1.0" encoding="utf-8"?>
<ComicInfo>
  <Series>Summer Festival</Series>
  <Title>Sea</Title>
  <Writer>Aki Mori</Writer>
  <Number>1</Number>
  <PageCount>99</PageCount>
  <LanguageISO>ru</LanguageISO>
  <Web>https://e-hentai.org/g/77777/deadbeef01/</Web>
</ComicInfo>)");

        // Chapter 3 (3 pages)
        const QString ch3 = core::winJoinPath(lib, QStringLiteral("[Aki Mori] Sea Ch. 3 [RU]"));
        writeDistinctPng(core::winJoinPath(ch3, QStringLiteral("1.png")), Qt::blue, 3);
        writeDistinctPng(core::winJoinPath(ch3, QStringLiteral("2.png")), Qt::darkBlue, 4);
        writeDistinctPng(core::winJoinPath(ch3, QStringLiteral("3.png")), Qt::cyan, 5);

        const auto beforeLib = snapshotTree(lib);

        core::Store store(dbPath);
        const core::ScanReport scan = core::scanLibrary({lib});
        store.saveScan(scan);

        const auto active = store.active();
        auto seriesList = core::groupSeries(store.items(), store.decisions(), &active);
        QCOMPARE(seriesList.size(), std::size_t{1});

        // 1) Publish WITH exportComicInfo=true to .cbz
        core::PlanOptions opts;
        opts.archive = QStringLiteral(".cbz");
        opts.appDir = core::winParentPath(dbPath);
        opts.exportComicInfo = true;
        const core::JsonObject plan = core::makePlan(seriesList[0], {lib}, out, QStringLiteral("Sea"), opts);
        QVERIFY(plan.value(QStringLiteral("export_comic_info")).toBool(false));
        QVERIFY(!plan.value(QStringLiteral("comic_info_hash")).toString().isEmpty());

        const core::JsonObject done = core::publish(store, plan);
        const QString dest = done.value(QStringLiteral("dest")).toString();
        const QString cbz = core::archivePath(dest, QStringLiteral(".cbz"));

        // Originals strictly untouched byte-for-byte
        QCOMPARE(snapshotTree(lib), beforeLib);

        // Folder has 5 numbered pages + ComicInfo.xml
        const QString diskXml = core::winJoinPath(dest, QStringLiteral("ComicInfo.xml"));
        QVERIFY(QFile::exists(diskXml));
        QVERIFY(QFile::exists(cbz));

        // Archive preserves exact page reading order FIRST, with ComicInfo.xml appended last
        core::ZipReader zr(cbz);
        QCOMPARE(zr.entries().size(), std::size_t{6});
        QCOMPARE(zr.entries()[0].name, QStringLiteral("0001.png"));
        QCOMPARE(zr.entries()[1].name, QStringLiteral("0002.png"));
        QCOMPARE(zr.entries()[2].name, QStringLiteral("0003.png"));
        QCOMPARE(zr.entries()[3].name, QStringLiteral("0004.png"));
        QCOMPARE(zr.entries()[4].name, QStringLiteral("0005.png"));
        QCOMPARE(zr.entries()[5].name, QStringLiteral("ComicInfo.xml"));

        const QByteArray arcXmlBytes = zr.readEntryBytes(QStringLiteral("ComicInfo.xml"));
        QCOMPARE(arcXmlBytes, readAllBytes(diskXml));

        const core::XmlReadResult parsed = core::readXmlBytes(arcXmlBytes);
        QVERIFY(parsed.warnings.isEmpty());
        QVERIFY(parsed.info.valid);
        QCOMPARE(parsed.info.series, QStringLiteral("Sea"));
        QCOMPARE(parsed.info.title, QStringLiteral("Sea"));
        QCOMPARE(parsed.info.writer, QStringLiteral("Aki Mori"));
        QCOMPARE(parsed.info.languageIso, QStringLiteral("ru"));
        QCOMPARE(parsed.info.number, QStringLiteral("1, 3"));
        QCOMPARE(parsed.info.count, QStringLiteral("2"));
        QCOMPARE(parsed.info.pageCount, QStringLiteral("5"));  // Exact actual PageCount, NOT 99!
        QCOMPARE(parsed.info.alternateSeries, QStringLiteral("Summer Festival"));  // B03 gallery fandom preserved!
        QVERIFY(parsed.info.urls.contains(QStringLiteral("https://e-hentai.org/g/77777/deadbeef01/")));

        // E11 reader cleanly reads published folder AND .cbz ignoring ComicInfo.xml
        QString readErr;
        const auto folderRead = core::buildPublishedReadableItem(done, /*preferArchive=*/false, &readErr);
        QVERIFY2(folderRead.has_value(), qPrintable(readErr));
        QCOMPARE(folderRead->item.pages.size(), std::size_t{5});
        const auto arcRead = core::buildPublishedReadableItem(done, /*preferArchive=*/true, &readErr);
        QVERIFY2(arcRead.has_value(), qPrintable(readErr));
        QCOMPARE(arcRead->item.pages.size(), std::size_t{5});

        // Integrity check passes, detects tampering with ComicInfo.xml, passes again once restored
        core::checkOutput(done, dest);
        writeUtf8File(diskXml, arcXmlBytes + "\n<!-- tampered -->");
        bool tamperedCaught = false;
        try {
            core::checkOutput(done, dest);
        } catch (const mma::diag::AppError&) {
            tamperedCaught = true;
        }
        QVERIFY(tamperedCaught);
        writeUtf8File(diskXml, arcXmlBytes);
        core::checkOutput(done, dest);

        // 2) Verify exportComicInfo=false omits ComicInfo.xml and rejects stray ComicInfo.xml in dest
        store.forget(done.value(QStringLiteral("series")).toString());
        const QString outNoXml = core::winJoinPath(tmp.path(), QStringLiteral("output_no_xml"));
        QDir().mkpath(outNoXml);
        auto series2 = core::groupSeries(store.items(), store.decisions());
        core::PlanOptions optsNoXml;
        optsNoXml.archive = QStringLiteral(".zip");
        optsNoXml.appDir = core::winParentPath(dbPath);
        optsNoXml.exportComicInfo = false;
        const core::JsonObject planNoXml =
            core::makePlan(series2[0], {lib}, outNoXml, QStringLiteral("SeaNoXml"), optsNoXml);
        QVERIFY(planNoXml.find(QStringLiteral("export_comic_info")) == nullptr);
        const core::JsonObject doneNoXml = core::publish(store, planNoXml);
        const QString destNoXml = doneNoXml.value(QStringLiteral("dest")).toString();
        QVERIFY(!QFile::exists(core::winJoinPath(destNoXml, QStringLiteral("ComicInfo.xml"))));
        core::ZipReader zrNoXml(core::archivePath(destNoXml, QStringLiteral(".zip")));
        QCOMPARE(zrNoXml.entries().size(), std::size_t{5});

        // Stray ComicInfo.xml when exportComicInfo=false must fail checkOutput!
        writeUtf8File(core::winJoinPath(destNoXml, QStringLiteral("ComicInfo.xml")), arcXmlBytes);
        bool strayCaught = false;
        try {
            core::checkOutput(doneNoXml, destNoXml);
        } catch (const mma::diag::AppError& e) {
            strayCaught = QString::fromUtf8(e.what()).contains(QStringLiteral("Посторонние файлы"));
        }
        QVERIFY(strayCaught);
    }

    void update_rollback_and_crash_recovery_preserve_comicinfo_transitions() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = core::winJoinPath(tmp.path(), QStringLiteral("library"));
        const QString out = core::winJoinPath(tmp.path(), QStringLiteral("output"));
        const QString dbPath = core::winJoinPath(tmp.path(), QStringLiteral("profile\\manager.db"));
        QDir().mkpath(lib);
        QDir().mkpath(out);
        QDir().mkpath(core::winParentPath(dbPath));

        const QString ch1 = core::winJoinPath(lib, QStringLiteral("[Aki Mori] Wind 01 [RU]"));
        const QString ch3 = core::winJoinPath(lib, QStringLiteral("[Aki Mori] Wind 03 [RU]"));
        writeDistinctPng(core::winJoinPath(ch1, QStringLiteral("1.png")), Qt::red, 11);
        writeDistinctPng(core::winJoinPath(ch1, QStringLiteral("2.png")), Qt::darkRed, 12);
        writeDistinctPng(core::winJoinPath(ch3, QStringLiteral("1.png")), Qt::blue, 13);
        writeDistinctPng(core::winJoinPath(ch3, QStringLiteral("2.png")), Qt::darkBlue, 14);

        core::Store store(dbPath);
        auto scanAndBuild = [&](const QString& ext, bool exportXml) -> core::JsonObject {
            const auto rep = core::scanLibrary({lib});
            store.saveScan(rep);
            const auto active = store.active();
            auto sList = core::groupSeries(store.items(), store.decisions(), &active);
            core::PlanOptions po;
            po.archive = ext;
            po.appDir = core::winParentPath(dbPath);
            po.exportComicInfo = exportXml;
            return core::makePlan(sList[0], {lib}, out, QStringLiteral("Wind"), po);
        };

        // v1: 1+3 (4 pages), .cbz, exportComicInfo=true
        const core::JsonObject v1 = core::publish(store, scanAndBuild(QStringLiteral(".cbz"), true));
        const QString dest = v1.value(QStringLiteral("dest")).toString();

        // Add chapter 2 (3 pages) -> v2: 1+2+3 (7 pages), .zip, exportComicInfo=true
        const QString ch2 = core::winJoinPath(lib, QStringLiteral("[Aki Mori] Wind 02 [RU]"));
        writeDistinctPng(core::winJoinPath(ch2, QStringLiteral("1.png")), Qt::green, 15);
        writeDistinctPng(core::winJoinPath(ch2, QStringLiteral("2.png")), Qt::darkGreen, 16);
        writeDistinctPng(core::winJoinPath(ch2, QStringLiteral("3.png")), Qt::yellow, 17);
        const auto beforeAfterCh2 = snapshotTree(lib);

        const core::JsonObject v2 = core::publish(store, scanAndBuild(QStringLiteral(".zip"), true));
        {
            core::ZipReader zr(core::archivePath(dest, QStringLiteral(".zip")));
            QCOMPARE(zr.entries().size(), std::size_t{8});  // 7 pages + ComicInfo.xml
            const auto xml = core::readXmlBytes(zr.readEntryBytes(QStringLiteral("ComicInfo.xml"))).info;
            QCOMPARE(xml.number, QStringLiteral("1-3"));
            QCOMPARE(xml.pageCount, QStringLiteral("7"));
            QCOMPARE(xml.count, QStringLiteral("3"));
        }

        // Rollback v2 -> rb1 (back to v1): restores ComicInfo.xml (PageCount=4, Number="1, 3") in folder & .cbz!
        const core::JsonObject rb1 = core::publish(store, core::rollbackPlan(store, v2));
        core::checkOutput(rb1, dest);
        {
            core::ZipReader zr(core::archivePath(dest, QStringLiteral(".cbz")));
            QCOMPARE(zr.entries().size(), std::size_t{5});
            const auto xml = core::readXmlBytes(zr.readEntryBytes(QStringLiteral("ComicInfo.xml"))).info;
            QCOMPARE(xml.number, QStringLiteral("1, 3"));
            QCOMPARE(xml.pageCount, QStringLiteral("4"));
        }

        // v3: upgrade rb1 -> 1+2+3 (7 pages) with exportComicInfo OFF (.cbz) -> ComicInfo.xml removed cleanly
        const core::JsonObject v3 = core::publish(store, scanAndBuild(QStringLiteral(".cbz"), false));
        QVERIFY(!QFile::exists(core::winJoinPath(dest, QStringLiteral("ComicInfo.xml"))));
        {
            core::ZipReader zr(core::archivePath(dest, QStringLiteral(".cbz")));
            QCOMPARE(zr.entries().size(), std::size_t{7});
        }
        core::checkOutput(v3, dest);

        // Simulated hard crash mid-move while upgrading v3 -> v4 (with ComicInfo.xml ON)
        const core::JsonObject v4Plan = scanAndBuild(QStringLiteral(".cbz"), true);
        core::PublishOptions crashOpts;
        crashOpts.hook = [](const QString& pt) {
            if (pt == QLatin1String("after 2")) {
                throw SimulatedHardCrash{};
            }
        };
        bool crashed = false;
        try {
            (void)core::publish(store, v4Plan, crashOpts);
        } catch (const SimulatedHardCrash&) {
            crashed = true;
        }
        QVERIFY(crashed);

        // recoverJobs restores v3 cleanly (no ComicInfo.xml, 7 pages intact)
        const QStringList msgs = core::recoverJobs(store);
        QCOMPARE(msgs.size(), 1);
        QVERIFY(msgs[0].contains(QStringLiteral("Незавершённая публикация отменена")));
        QVERIFY(core::recoverJobs(store).isEmpty());
        core::checkOutput(v3, dest);
        QVERIFY(!QFile::exists(core::winJoinPath(dest, QStringLiteral("ComicInfo.xml"))));

        // Rollback v3 -> restores rb1 WITH ComicInfo.xml (PageCount=4, Number="1, 3") in folder & .cbz!
        const core::JsonObject rbWithXml = core::publish(store, core::rollbackPlan(store, v3));
        core::checkOutput(rbWithXml, dest);
        QVERIFY(QFile::exists(core::winJoinPath(dest, QStringLiteral("ComicInfo.xml"))));
        {
            core::ZipReader zr(core::archivePath(dest, QStringLiteral(".cbz")));
            QCOMPARE(zr.entries().size(), std::size_t{5});
            const auto xml = core::readXmlBytes(zr.readEntryBytes(QStringLiteral("ComicInfo.xml"))).info;
            QCOMPARE(xml.number, QStringLiteral("1, 3"));
            QCOMPARE(xml.pageCount, QStringLiteral("4"));
        }

        // Finally, transition OFF -> ON -> rollback back to OFF
        const core::JsonObject vOff = core::publish(store, scanAndBuild(QStringLiteral(".zip"), false));
        QVERIFY(!QFile::exists(core::winJoinPath(dest, QStringLiteral("ComicInfo.xml"))));
        const core::JsonObject vOn = core::publish(store, scanAndBuild(QStringLiteral(".cbz"), true));
        QVERIFY(QFile::exists(core::winJoinPath(dest, QStringLiteral("ComicInfo.xml"))));
        const core::JsonObject rbBackOff = core::publish(store, core::rollbackPlan(store, vOn));
        core::checkOutput(rbBackOff, dest);
        QVERIFY(!QFile::exists(core::winJoinPath(dest, QStringLiteral("ComicInfo.xml"))));
        {
            core::ZipReader zr(core::archivePath(dest, QStringLiteral(".zip")));
            QCOMPARE(zr.entries().size(), std::size_t{7});
        }
        Q_UNUSED(vOff);

        // Source library untouched through every publish, crash recovery, and rollback
        QCOMPARE(snapshotTree(lib), beforeAfterCh2);
    }

    void ui_settings_and_builder_checkbox_toggle_comicinfo_export() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString profile = core::winJoinPath(tmp.path(), QStringLiteral("profile"));
        const QString lib = core::winJoinPath(tmp.path(), QStringLiteral("library"));
        const QString out = core::winJoinPath(tmp.path(), QStringLiteral("output"));
        QDir().mkpath(lib);
        QDir().mkpath(out);

        const QString ch1 = core::winJoinPath(lib, QStringLiteral("[Aki Mori] Rain 01 [RU]"));
        const QString ch2 = core::winJoinPath(lib, QStringLiteral("[Aki Mori] Rain 02 [RU]"));
        writeDistinctPng(core::winJoinPath(ch1, QStringLiteral("1.png")), Qt::magenta, 21);
        writeDistinctPng(core::winJoinPath(ch1, QStringLiteral("2.png")), Qt::darkMagenta, 22);
        writeDistinctPng(core::winJoinPath(ch2, QStringLiteral("1.png")), Qt::gray, 23);

        ui::MainWindow w(profile);
        w.show();

        // Enable ComicInfo.xml export via SettingsDialog and verify persistence
        ui::SettingsDialog dlg(w.config(), profile, w.logFilePath(), false, false);
        QVERIFY(!dlg.exportComicInfoCheck()->isChecked());
        dlg.setSources({lib});
        dlg.setTargetPath(out);
        dlg.setArchiveFormat(QStringLiteral(".cbz"));
        dlg.setExportComicInfo(true);
        QVERIFY(dlg.applyAndAccept());
        QVERIFY(dlg.outcome().config.exportComicInfo);

        w.applyConfig(dlg.outcome().config, true);
        QVERIFY(w.waitForTasks(15000));
        QVERIFY(w.config().exportComicInfo);
        QVERIFY(w.builderView()->exportComicInfoCheck()->isChecked());

        // Queue chapters and verify BuildConfirmDialog shows ComicInfo.xml note
        QVERIFY(w.builderView()->autoAssembleSeriesBySid(w.series()[0].sid));
        QString planErr;
        const auto dryPlan = w.builderView()->buildDryRunPlan(profile, &planErr);
        QVERIFY2(dryPlan.has_value(), qPrintable(planErr));
        QVERIFY(dryPlan->value(QStringLiteral("export_comic_info")).toBool(false));

        ui::BuildConfirmDialog confirmDlg(*dryPlan, std::nullopt, /*dryRunOnly=*/false);
        bool foundXmlNote = false;
        for (QLabel* lbl : confirmDlg.findChildren<QLabel*>()) {
            if (lbl->text().contains(QStringLiteral("ComicInfo.xml")) &&
                lbl->text().contains(QStringLiteral("PageCount: 3"))) {
                foundXmlNote = true;
                break;
            }
        }
        QVERIFY(foundXmlNote);

        // Publish with ComicInfo.xml enabled
        w.setBuildConfirmHook([](const core::JsonObject&, const std::optional<core::JsonObject>&) {
            return true;
        });
        w.builderView()->buildButton()->click();
        QVERIFY(w.waitForTasks(15000));
        QCOMPARE(w.readyView()->planCount(), 1);

        const core::JsonObject publishedV1 = w.store()->active().first();
        const QString cbz = core::archivePath(publishedV1.value(QStringLiteral("dest")).toString(),
                                              QStringLiteral(".cbz"));
        {
            core::ZipReader zr(cbz);
            QCOMPARE(zr.entries().size(), std::size_t{4});  // 3 pages + ComicInfo.xml
            const auto xml = core::readXmlBytes(zr.readEntryBytes(QStringLiteral("ComicInfo.xml"))).info;
            QCOMPARE(xml.series, QStringLiteral("Rain"));
            QCOMPARE(xml.writer, QStringLiteral("Aki Mori"));
            QCOMPARE(xml.number, QStringLiteral("1-2"));
            QCOMPARE(xml.pageCount, QStringLiteral("3"));
        }

        // Edit from Ready -> checkbox stays checked -> uncheck -> republish -> ComicInfo.xml absent!
        QVERIFY(w.editReadyPlan(publishedV1));
        QVERIFY(w.builderView()->exportComicInfoCheck()->isChecked());
        w.builderView()->exportComicInfoCheck()->setChecked(false);
        w.builderView()->buildButton()->click();
        QVERIFY(w.waitForTasks(15000));

        const core::JsonObject publishedV2 = w.store()->active().first();
        const QString cbz2 = core::archivePath(publishedV2.value(QStringLiteral("dest")).toString(),
                                               QStringLiteral(".cbz"));
        core::ZipReader zr2(cbz2);
        QCOMPARE(zr2.entries().size(), std::size_t{3});
        QVERIFY(!QFile::exists(core::winJoinPath(publishedV2.value(QStringLiteral("dest")).toString(),
                                                 QStringLiteral("ComicInfo.xml"))));

        w.close();
    }
};

QTEST_MAIN(TestComicInfoExportE12)
#include "test_comicinfo_export_e12.moc"
