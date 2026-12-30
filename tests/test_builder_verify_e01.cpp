#include "core/builder.hpp"
#include "core/diagnostics.hpp"
#include "core/planner.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"

#include <QBuffer>
#include <QColor>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <zlib.h>

using namespace mma::core;

namespace {

QByteArray makeImageBytes(const QColor& color, const char* fmt = "PNG", int w = 24, int h = 16) {
    QImage img(w, h, QImage::Format_RGB32);
    img.fill(color);
    QByteArray out;
    QBuffer buf(&out);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, fmt);
    return out;
}

void writeFileBytes(const QString& path, const QByteArray& bytes) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Truncate), qPrintable(path));
    QCOMPARE(f.write(bytes), bytes.size());
}

void writeStoredZip(const QString& zipPath, const QList<QPair<QString, QByteArray>>& entries) {
    QDir().mkpath(QFileInfo(zipPath).absolutePath());
    QFile out(zipPath);
    QVERIFY2(out.open(QIODevice::WriteOnly | QIODevice::Truncate), qPrintable(zipPath));

    QByteArray central;
    QDataStream cdStream(&central, QIODevice::WriteOnly);
    cdStream.setByteOrder(QDataStream::LittleEndian);

    QDataStream fileStream(&out);
    fileStream.setByteOrder(QDataStream::LittleEndian);

    for (const auto& pair : entries) {
        const QByteArray nameUtf8 = pair.first.toUtf8();
        const QByteArray& data = pair.second;
        const quint32 crc = static_cast<quint32>(
            crc32(0L, reinterpret_cast<const Bytef*>(data.constData()), static_cast<uInt>(data.size())));
        const quint32 localOffset = static_cast<quint32>(out.pos());
        const quint32 sz = static_cast<quint32>(data.size());

        fileStream << quint32(0x04034b50) << quint16(20) << quint16(0x0800) << quint16(0)
                   << quint16(0) << quint16(0) << crc << sz << sz
                   << quint16(nameUtf8.size()) << quint16(0);
        out.write(nameUtf8);
        out.write(data);

        cdStream << quint32(0x02014b50) << quint16(20) << quint16(20) << quint16(0x0800)
                 << quint16(0) << quint16(0) << quint16(0) << crc << sz << sz
                 << quint16(nameUtf8.size()) << quint16(0) << quint16(0)
                 << quint16(0) << quint16(0) << quint32(0) << localOffset;
        cdStream.writeRawData(nameUtf8.constData(), static_cast<int>(nameUtf8.size()));
    }

    const quint32 cdOffset = static_cast<quint32>(out.pos());
    out.write(central);
    const quint32 cdSize = static_cast<quint32>(central.size());

    fileStream << quint32(0x06054b50) << quint16(0) << quint16(0)
               << quint16(entries.size()) << quint16(entries.size())
               << cdSize << cdOffset << quint16(0);
    out.close();
}

template <typename Fn>
bool throwsAppErrorTag(Fn&& fn, const char* expectedTag, QString* msgOut = nullptr) {
    try {
        fn();
        return false;
    } catch (const mma::diag::AppError& err) {
        if (msgOut != nullptr) {
            *msgOut = QString::fromUtf8(err.what());
        }
        return err.typeTag() == expectedTag;
    }
}

}  // namespace

class BuilderVerifyE01Test : public QObject {
    Q_OBJECT

private slots:
    void guardrails_bad_names_low_space_existing_archive_and_corrupt_image() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = winJoinPath(tmp.path(), QStringLiteral("library"));
        const QString out = winJoinPath(tmp.path(), QStringLiteral("output"));
        const QString dbPath = winJoinPath(winJoinPath(tmp.path(), QStringLiteral("data")),
                                           QStringLiteral("test.db"));
        QDir().mkpath(lib);
        QDir().mkpath(out);
        Store store(dbPath);

        const QString ch1 = winJoinPath(winJoinPath(lib, QStringLiteral("Sea")), QStringLiteral("01"));
        const QString ch3 = winJoinPath(winJoinPath(lib, QStringLiteral("Sea")), QStringLiteral("03"));
        writeFileBytes(winJoinPath(ch1, QStringLiteral("10.JPG")), makeImageBytes(Qt::red, "JPG"));
        writeFileBytes(winJoinPath(ch1, QStringLiteral("2.png")), makeImageBytes(Qt::red, "PNG"));
        writeFileBytes(winJoinPath(ch3, QStringLiteral("1.png")), makeImageBytes(Qt::blue, "PNG"));

        auto loadSeries = [&]() {
            ScanOptions sopts;
            sopts.target = out;
            sopts.previous = store.items();
            const ScanReport rep = scanLibrary({lib}, sopts);
            store.saveScan(rep);
            const auto active = store.active();
            return groupSeries(rep.items, store.decisions(), &active).at(0);
        };

        // Invalid output names (mirrors test_build.Build.test_guardrails)
        const QStringList badNames = {
            QStringLiteral(".."),       QStringLiteral("x/y"),  QStringLiteral("NUL"),
            QStringLiteral("a."),       QStringLiteral("x "),   QStringLiteral("LPT1.jpg"),
            QStringLiteral("a:b"),      QStringLiteral(""),     QStringLiteral(".mma-reserved"),
        };
        for (const QString& bad : badNames) {
            Series s = loadSeries();
            PlanOptions po;
            QVERIFY2(throwsAppErrorTag([&] { (void)makePlan(s, {lib}, out, bad, po); }, "ValueError"),
                     qPrintable(bad));
        }

        // Valid plan sealed cleanly
        Series s = loadSeries();
        PlanOptions po;
        po.archive = QStringLiteral(".cbz");
        const JsonObject plan = makePlan(s, {lib}, out, QStringLiteral("Test"), po);

        // Insufficient disk space blocks pre-write verification
        VerifyOptions lowSpace;
        lowSpace.freeSpace = [](const QString&) { return qint64(0); };
        QString msg;
        QVERIFY(throwsAppErrorTag([&] { (void)revalidatePlanBeforeWrite(store, plan, lowSpace); },
                                  "ValueError", &msg));
        QVERIFY(msg.contains(QStringLiteral("Недостаточно места")));

        // Foreign archive at destination blocks pre-write verification
        writeFileBytes(winJoinPath(out, QStringLiteral("Test.cbz")), QByteArray("mine"));
        QVERIFY(throwsAppErrorTag([&] { (void)revalidatePlanBeforeWrite(store, plan); },
                                  "ValueError", &msg));
        QVERIFY(msg.contains(QStringLiteral("архив уже существует")));
        QFile::remove(winJoinPath(out, QStringLiteral("Test.cbz")));

        // Corrupt image detected only on full decode check
        writeFileBytes(winJoinPath(ch1, QStringLiteral("4.png")), QByteArray("not a page"));
        Series sCorrupt = loadSeries();
        PlanOptions poNoArc;
        const JsonObject corruptPlan = makePlan(sCorrupt, {lib}, out, QStringLiteral("Test"), poNoArc);
        // Hash-only check passes because file matches scanned digest, while decode=true rejects it
        checkSources(corruptPlan, {}, {}, false);
        QVERIFY(throwsAppErrorTag([&] { (void)revalidatePlanBeforeWrite(store, corruptPlan); },
                                  "ValueError", &msg));
        QVERIFY(msg.contains(QStringLiteral("Страница повреждена")));
        QVERIFY(!QDir(winJoinPath(out, QStringLiteral("Test"))).exists());
    }

    void detects_page_xml_archive_seal_target_locked_and_stale_changes() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = winJoinPath(tmp.path(), QStringLiteral("library"));
        const QString out = winJoinPath(tmp.path(), QStringLiteral("output"));
        const QString dbPath = winJoinPath(winJoinPath(tmp.path(), QStringLiteral("data")),
                                           QStringLiteral("test.db"));
        QDir().mkpath(lib);
        QDir().mkpath(out);
        Store store(dbPath);

        const QString ch1 = winJoinPath(winJoinPath(lib, QStringLiteral("Rain")), QStringLiteral("01"));
        writeFileBytes(winJoinPath(ch1, QStringLiteral("1.png")), makeImageBytes(Qt::red));
        writeFileBytes(winJoinPath(ch1, QStringLiteral("ComicInfo.xml")),
                       QByteArray("<ComicInfo><Series>Rain</Series><Number>1</Number></ComicInfo>"));
        const QString ch2Arc = winJoinPath(winJoinPath(lib, QStringLiteral("Rain")), QStringLiteral("02.cbz"));
        writeStoredZip(ch2Arc, {
            {QStringLiteral("01.png"), makeImageBytes(Qt::green)},
            {QStringLiteral("ComicInfo.xml"),
             QByteArray("<ComicInfo><Series>Rain</Series><Number>2</Number></ComicInfo>")},
        });

        ScanOptions sopts;
        sopts.target = out;
        const ScanReport rep = scanLibrary({lib}, sopts);
        store.saveScan(rep);
        const auto active = store.active();
        Series s = groupSeries(rep.items, store.decisions(), &active).at(0);

        PlanOptions po;
        po.archive = QStringLiteral(".cbz");
        const JsonObject plan = makePlan(s, {lib}, out, QStringLiteral("Rain"), po);

        // Baseline revalidation passes completely (folder + CBZ + decode)
        const JsonObject verified = revalidatePlanBeforeWrite(store, plan);
        QCOMPARE(verified.value(QStringLiteral("seal")), plan.value(QStringLiteral("seal")));

        // 1. Tampered seal
        JsonObject tampered = plan;
        tampered.insert(QStringLiteral("title"), QStringLiteral("Hacked"));
        QString msg;
        QVERIFY(throwsAppErrorTag([&] { (void)revalidatePlanBeforeWrite(store, tampered); },
                                  "ValueError", &msg));
        QVERIFY(msg.contains(QStringLiteral("План изменён")));

        // 2. Running job locks destination
        const QString destKey = winPathKey(plan.value(QStringLiteral("dest")).toString());
        store.inTransaction([&] {
            QSqlQuery q(store.database());
            q.prepare(QStringLiteral("INSERT INTO jobs(id,destination,details,state) VALUES(?,?,?,'moving')"));
            q.addBindValue(QStringLiteral("lock-job-1"));
            q.addBindValue(destKey);
            q.addBindValue(QStringLiteral("{}"));
            QVERIFY(q.exec());
        });
        QVERIFY(hasRunningJobForDestination(store, plan.value(QStringLiteral("dest")).toString()));
        QVERIFY(throwsAppErrorTag([&] { (void)revalidatePlanBeforeWrite(store, plan); },
                                  "IntegrityError", &msg));
        QVERIFY(msg.contains(QStringLiteral("занята")));
        store.inTransaction([&] {
            QSqlQuery q(store.database());
            QVERIFY(q.exec(QStringLiteral("UPDATE jobs SET state='reverted' WHERE id='lock-job-1'")));
        });

        // 3. Stale plan when active version changes in SQLite
        JsonObject fakeActive = plan;
        fakeActive.insert(QStringLiteral("id"), QStringLiteral("newer-active-id"));
        store.inTransaction([&] {
            QSqlQuery q1(store.database());
            q1.prepare(QStringLiteral("INSERT INTO versions(id,series,plan) VALUES(?,?,?)"));
            q1.addBindValue(QStringLiteral("newer-active-id"));
            q1.addBindValue(plan.value(QStringLiteral("series")).toString());
            q1.addBindValue(dumpJson(JsonValue(fakeActive)));
            QVERIFY(q1.exec());

            QSqlQuery q2(store.database());
            q2.prepare(QStringLiteral("INSERT INTO active(series,destination,version) VALUES(?,?,?)"));
            q2.addBindValue(plan.value(QStringLiteral("series")).toString());
            q2.addBindValue(destKey);
            q2.addBindValue(QStringLiteral("newer-active-id"));
            QVERIFY(q2.exec());
        });
        QVERIFY(throwsAppErrorTag([&] { (void)revalidatePlanBeforeWrite(store, plan); },
                                  "ValueError", &msg));
        QVERIFY(msg.contains(QStringLiteral("Устаревший план")));
        store.forget(plan.value(QStringLiteral("series")).toString());

        // 4. Destination occupied by existing directory before write
        const QString destDir = plan.value(QStringLiteral("dest")).toString();
        QDir().mkpath(destDir);
        QVERIFY(throwsAppErrorTag([&] { (void)revalidatePlanBeforeWrite(store, plan); },
                                  "ValueError", &msg));
        QVERIFY(msg.contains(QStringLiteral("Папка уже существует")));
        QDir().rmdir(destDir);

        // 5. XML changed in source folder
        const QByteArray origXml = QByteArray("<ComicInfo><Series>Rain</Series><Number>1</Number></ComicInfo>");
        writeFileBytes(winJoinPath(ch1, QStringLiteral("ComicInfo.xml")),
                       QByteArray("<ComicInfo><Series>Rain</Series><Number>9</Number></ComicInfo>"));
        QVERIFY(throwsAppErrorTag([&] { (void)revalidatePlanBeforeWrite(store, plan); },
                                  "ValueError", &msg));
        QVERIFY(msg.contains(QStringLiteral("Состав изменился")));
        writeFileBytes(winJoinPath(ch1, QStringLiteral("ComicInfo.xml")), origXml);

        // 6. Archive modified (page content changed)
        writeStoredZip(ch2Arc, {
            {QStringLiteral("01.png"), makeImageBytes(Qt::yellow)},
            {QStringLiteral("ComicInfo.xml"),
             QByteArray("<ComicInfo><Series>Rain</Series><Number>2</Number></ComicInfo>")},
        });
        QVERIFY(throwsAppErrorTag([&] { (void)revalidatePlanBeforeWrite(store, plan); },
                                  "ValueError", &msg));
        QVERIFY(msg.contains(QStringLiteral("Страница изменилась")));

        // 7. Archive XML changed
        writeStoredZip(ch2Arc, {
            {QStringLiteral("01.png"), makeImageBytes(Qt::green)},
            {QStringLiteral("ComicInfo.xml"),
             QByteArray("<ComicInfo><Series>Other</Series><Number>2</Number></ComicInfo>")},
        });
        QVERIFY(throwsAppErrorTag([&] { (void)revalidatePlanBeforeWrite(store, plan); },
                                  "ValueError", &msg));
        QVERIFY(msg.contains(QStringLiteral("Состав архива изменился")));

        // 8. Source folder page modified
        writeStoredZip(ch2Arc, {
            {QStringLiteral("01.png"), makeImageBytes(Qt::green)},
            {QStringLiteral("ComicInfo.xml"),
             QByteArray("<ComicInfo><Series>Rain</Series><Number>2</Number></ComicInfo>")},
        });
        writeFileBytes(winJoinPath(ch1, QStringLiteral("1.png")), QByteArray("corrupt"));
        QVERIFY(throwsAppErrorTag([&] { (void)revalidatePlanBeforeWrite(store, plan); },
                                  "ValueError", &msg));
        QVERIFY(msg.contains(QStringLiteral("Страница изменилась")));
    }

    void check_output_detects_foreign_files_and_modified_pages_and_corrupt_chain_logs_cleanly() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = winJoinPath(tmp.path(), QStringLiteral("library"));
        const QString out = winJoinPath(tmp.path(), QStringLiteral("output"));
        const QString home = winJoinPath(tmp.path(), QStringLiteral("data"));
        const QString dbPath = winJoinPath(home, QStringLiteral("test.db"));
        QDir().mkpath(lib);
        QDir().mkpath(out);
        Store store(dbPath);

        const QString p1 = winJoinPath(winJoinPath(lib, QStringLiteral("Private Work")), QStringLiteral("01"));
        const QString p2 = winJoinPath(winJoinPath(lib, QStringLiteral("Private Work")), QStringLiteral("02"));
        writeFileBytes(winJoinPath(p1, QStringLiteral("1.png")), makeImageBytes(Qt::red));
        writeFileBytes(winJoinPath(p2, QStringLiteral("1.png")), QByteArray("not an image"));

        ScanOptions sopts;
        sopts.target = out;
        const ScanReport rep = scanLibrary({lib}, sopts);
        store.saveScan(rep);
        const auto active = store.active();
        Series s = groupSeries(rep.items, store.decisions(), &active).at(0);
        const JsonObject plan = makePlan(s, {lib}, out, QStringLiteral("PrivateOut"));

        // Verify diagnostic chain on corrupt image (mirrors test_diagnostics.Diagnostics.test_corrupt_image_chain)
        {
            mma::diag::Session sess(home, QStringLiteral("test"), QStringLiteral("test"));
            mma::diag::OperationScope op(QStringLiteral("corrupt"));
            mma::diag::detailed(true);
            try {
                (void)revalidatePlanBeforeWrite(store, plan);
                QFAIL("Expected ValueError on corrupt image");
            } catch (const mma::diag::AppError& exc) {
                mma::diag::fault(QStringLiteral("Сбой публикации до фиксации"), exc);
                mma::diag::info(QStringLiteral("Исходное состояние восстановлено"));
            }
        }
        QFile logFile(winJoinPath(winJoinPath(home, QStringLiteral("logs")), QStringLiteral("manager.log")));
        QVERIFY(logFile.open(QIODevice::ReadOnly));
        const QString logText = QString::fromUtf8(logFile.readAll());
        QVERIFY(logText.contains(QStringLiteral("Проверка страницы | page=2")));
        QVERIFY(logText.contains(QStringLiteral("Страница повреждена")));
        QVERIFY(logText.contains(QStringLiteral("UnidentifiedImageError")));
        QVERIFY(logText.contains(QStringLiteral("builder.check_image:")));
        QVERIFY(logText.contains(QStringLiteral("op=corrupt")));
        QVERIFY(logText.indexOf(QStringLiteral("[ERROR]")) <
                logText.indexOf(QStringLiteral("Исходное состояние восстановлено")));
        QVERIFY(!logText.contains(QStringLiteral("Private Work")));

        // Verify checkOutput catches foreign files without touching them
        const QString dest = winJoinPath(out, QStringLiteral("CheckedOut"));
        QDir().mkpath(dest);
        const QByteArray pageBytes = makeImageBytes(Qt::cyan);
        const QString pagePath = winJoinPath(dest, QStringLiteral("0001.png"));
        writeFileBytes(pagePath, pageBytes);
        const QString pageHash = hashFile(pagePath);

        JsonObject fakePlan;
        fakePlan.insert(QStringLiteral("id"), QStringLiteral("abcdef123456"));
        fakePlan.insert(QStringLiteral("folder_id"), fileId(dest).toJson());
        fakePlan.insert(QStringLiteral("archive"), QString());
        JsonArray pageTuple;
        pageTuple.emplace_back(QStringLiteral("1.png"));
        pageTuple.emplace_back(qint64(pageBytes.size()));
        pageTuple.emplace_back(pageHash);
        pageTuple.emplace_back(QStringLiteral("0001.png"));
        JsonArray srcPages;
        srcPages.emplace_back(std::move(pageTuple));
        JsonObject srcObj;
        srcObj.insert(QStringLiteral("path"), p1);
        srcObj.insert(QStringLiteral("pages"), std::move(srcPages));
        JsonArray inputs;
        inputs.emplace_back(std::move(srcObj));
        fakePlan.insert(QStringLiteral("inputs"), std::move(inputs));

        checkOutput(fakePlan, dest);

        const QString spoiler = winJoinPath(dest, QStringLiteral("mine.txt"));
        writeFileBytes(spoiler, QByteArray("test"));
        QString msg;
        QVERIFY(throwsAppErrorTag([&] { checkOutput(fakePlan, dest); }, "ValueError", &msg));
        QVERIFY(msg.contains(QStringLiteral("Посторонние файлы")));
        QFile sf(spoiler);
        QVERIFY(sf.open(QIODevice::ReadOnly));
        QCOMPARE(sf.readAll(), QByteArray("test"));
    }
};

QTEST_MAIN(BuilderVerifyE01Test)
#include "test_builder_verify_e01.moc"
