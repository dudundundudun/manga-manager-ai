#include "core/authors.hpp"
#include "core/diagnostics.hpp"
#include "core/fileops.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"
#include "ui/main_window.hpp"

#include <QApplication>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QKeyEvent>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma;

namespace {

void writeSolidPng(const QString& path, const QColor& color) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QImage img(24, 16, QImage::Format_RGB32);
    img.fill(color);
    QVERIFY2(img.save(path, "PNG"), qPrintable(path));
}

void writeFileBytes(const QString& path, const QByteArray& bytes) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Truncate), qPrintable(path));
    QCOMPARE(f.write(bytes), bytes.size());
}

}  // namespace

class TestFileOpsE08 final : public QObject {
    Q_OBJECT

private slots:
    void fileops_guardrails_roots_outside_collisions_rename_and_no_permanent_delete_on_error() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = core::winJoinPath(tmp.path(), QStringLiteral("library"));
        QDir().mkpath(lib);

        const QString folder = core::winJoinPath(lib, QStringLiteral("[Aki] Old Name"));
        const QString sibling = core::winJoinPath(lib, QStringLiteral("[Aki] Existing Sibling"));
        writeSolidPng(core::winJoinPath(folder, QStringLiteral("1.png")), Qt::red);
        writeSolidPng(core::winJoinPath(sibling, QStringLiteral("1.png")), Qt::blue);
        const QString archive = core::winJoinPath(lib, QStringLiteral("Sample.cbz"));
        writeFileBytes(archive, QByteArray("PK\x05\x06" + QByteArray(18, '\0')));

        auto expectsFileOpError = [](auto&& fn) {
            try {
                fn();
                return false;
            } catch (const mma::diag::AppError& err) {
                return err.typeTag() == "FileOpError";
            }
        };

        // Reject root itself, parent outside roots, empty roots, and drive root
        QVERIFY(expectsFileOpError([&] { (void)core::validateManagedPath(lib, {lib}); }));
        QVERIFY(expectsFileOpError([&] { (void)core::validateManagedPath(tmp.path(), {lib}); }));
        QVERIFY(expectsFileOpError([&] { (void)core::validateManagedPath(folder, {}); }));
        QVERIFY(expectsFileOpError([&] { (void)core::validateManagedPath(QStringLiteral("C:\\"), {lib}); }));

        // Reject bad Windows names and collisions (matches test_fileops_bg.py)
        for (const QString& bad : {QStringLiteral(""), QStringLiteral(".."), QStringLiteral("bad:name"),
                                   QStringLiteral("a/b"), QStringLiteral("CON"), QStringLiteral("ends."),
                                   QStringLiteral("LPT1.cbz")}) {
            QVERIFY2(expectsFileOpError([&] { (void)core::renamePathOnDisk(folder, bad, {lib}); }),
                     qPrintable(bad));
        }
        QVERIFY(expectsFileOpError([&] {
            (void)core::renamePathOnDisk(folder, QStringLiteral("[Aki] Existing Sibling"), {lib});
        }));

        // Clean rename works and preserves archive extension with keepExt=true
        const QString renamedDir = core::renamePathOnDisk(folder, QStringLiteral("[Aki] New Name"), {lib});
        QVERIFY(QDir(renamedDir).exists());
        QVERIFY(!QDir(folder).exists());

        const QString renamedArc =
            core::renamePathOnDisk(archive, QStringLiteral("Clean Archive"), {lib}, /*keepExt=*/true);
        QCOMPARE(core::winFileName(renamedArc), QStringLiteral("Clean Archive.cbz"));
        QVERIFY(QFile::exists(renamedArc));

        // Explorer reveal hook verifies path exists and receives normalized path
        QString revealed;
        QVERIFY(core::revealInExplorer(renamedDir, [&](const QString& p) {
            revealed = p;
            return true;
        }));
        QCOMPARE(core::winPathKey(revealed), core::winPathKey(renamedDir));
        QVERIFY(!core::revealInExplorer(core::winJoinPath(lib, QStringLiteral("DoesNotExist"))));

        // Recycle error MUST NOT fall back to permanent deletion: files remain intact on disk!
        QVERIFY(expectsFileOpError([&] {
            (void)core::moveToTrash({renamedDir}, {lib}, [](const QStringList&) {
                throw mma::diag::AppError("Корзина отключена", "FileOpError");
            });
        }));
        QVERIFY(QDir(renamedDir).exists());
        QVERIFY(QFile::exists(core::winJoinPath(renamedDir, QStringLiteral("1.png"))));
    }

    void rename_preserves_uid_tags_edges_b03_fandom_separation_and_manual_title_after_rescan() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = core::winJoinPath(tmp.path(), QStringLiteral("library"));
        const QString dbPath = core::winJoinPath(core::winJoinPath(tmp.path(), QStringLiteral("data")),
                                                 QStringLiteral("test.db"));
        QDir().mkpath(lib);

        // Folder with gallery ComicInfo.xml where Series = fandom ("Summer Festival")
        const QString workA = core::winJoinPath(lib, QStringLiteral("[Aki] Red Leaves 01"));
        const QString workB = core::winJoinPath(lib, QStringLiteral("[Aki] Red Leaves 02"));
        writeSolidPng(core::winJoinPath(workA, QStringLiteral("1.png")), Qt::red);
        writeFileBytes(core::winJoinPath(workA, QStringLiteral("ComicInfo.xml")),
                       QByteArray("<ComicInfo>"
                                  "<Series>Summer Festival</Series>"
                                  "<Title>Red Leaves 01</Title>"
                                  "<Web>https://e-hentai.org/g/777777/abcdef/</Web>"
                                  "</ComicInfo>"));
        writeSolidPng(core::winJoinPath(workB, QStringLiteral("1.png")), Qt::blue);

        core::Store store(dbPath);
        const core::ScanReport rep1 = core::scanLibrary({lib});
        store.saveScan(rep1);

        auto findByName = [](const std::vector<core::Item>& list, const QString& sub) -> core::Item {
            for (const auto& it : list) {
                if (it.path.contains(sub)) return it;
            }
            return {};
        };

        const core::Item itemA = findByName(rep1.items, QStringLiteral("Red Leaves 01"));
        const core::Item itemB = findByName(rep1.items, QStringLiteral("Red Leaves 02"));
        QVERIFY(!itemA.uid.isEmpty());
        QVERIFY(!itemB.uid.isEmpty());
        // B03 check before rename: gallery fandom "Summer Festival" did NOT overwrite work title
        QCOMPARE(itemA.title, QStringLiteral("Red Leaves 01"));
        QVERIFY(itemA.title != QStringLiteral("Summer Festival"));

        // Attach tags + relation edge + manual title override to itemA
        core::WorkMetaPatch mp;
        mp.tags = QStringLiteral("full color, drama");
        mp.note = QStringLiteral("важная заметка");
        store.saveWorkMeta(itemA.uid, mp);
        store.saveEdge(itemA.uid, itemB.uid, QStringLiteral("sequel"), QStringLiteral("глава 2"));

        // 1. Rename itemA without manual edit -> B03 still protects title from fandom "Summer Festival"
        const core::Item renamed1 =
            core::renameItemInStore(store, itemA, QStringLiteral("[Aki] Autumn Wind 01"), {lib});
        QCOMPARE(renamed1.uid, itemA.uid);
        QCOMPARE(renamed1.title, QStringLiteral("Autumn Wind 01"));
        QVERIFY(renamed1.title != QStringLiteral("Summer Festival"));
        QCOMPARE(store.getWorkMeta(renamed1.uid)->tags, QStringLiteral("full color, drama"));
        QCOMPARE(store.listEdges().size(), std::size_t(1));
        QCOMPARE(store.listEdges()[0].src, itemA.uid);

        // 2. Now save a manual title override and rename again -> manual title survives BOTH rename AND full rescan!
        core::JsonObject fields;
        fields.insert(QStringLiteral("title"), QStringLiteral("Моё ручное название"));
        fields.insert(QStringLiteral("author"), QStringLiteral("Aki"));
        core::JsonObject editVal;
        editVal.insert(QStringLiteral("digest"), renamed1.digest);
        editVal.insert(QStringLiteral("fields"), core::JsonValue(fields));
        store.decide(QStringLiteral("edit"), renamed1.uid, core::JsonValue(editVal), renamed1.path);

        const core::Item renamed2 =
            core::renameItemInStore(store, renamed1, QStringLiteral("[Aki] Winter Snow 01"), {lib});
        QCOMPARE(renamed2.uid, itemA.uid);

        // Full re-index after rename
        core::ScanOptions rescanOpts;
        rescanOpts.previous = store.items();
        const core::ScanReport rep2 = core::scanLibrary({lib}, rescanOpts);
        store.saveScan(rep2);

        const auto eff = core::applyEffectiveItems(store.items(), store.decisions());
        const core::Item afterRescan = findByName(eff, QStringLiteral("Winter Snow 01"));
        QCOMPARE(afterRescan.uid, itemA.uid);
        QCOMPARE(afterRescan.title, QStringLiteral("Моё ручное название"));
        QCOMPARE(store.getWorkMeta(afterRescan.uid)->tags, QStringLiteral("full color, drama"));
        QCOMPARE(store.listEdges().size(), std::size_t(1));
        QCOMPARE(store.listEdges()[0].src, itemA.uid);
        QCOMPARE(store.listEdges()[0].dst, itemB.uid);
    }

    void window_delete_requires_confirmation_uses_recycle_bin_and_updates_builder() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        ui::MainWindow w(tmp.path());
        w.show();
        w.switchDemo();
        QVERIFY(w.startScan());
        QVERIFY(w.waitForTasks(15000));

        const int initialCount = static_cast<int>(w.items().size());
        QVERIFY(initialCount >= 10);
        const core::Item target = w.items().front();

        w.sendToBuilder({target});
        QCOMPARE(w.builderView()->chaptersList()->count(), 1);

        // 1. Cancel confirmation -> nothing deleted, recycle hook never called
        QStringList trashedPaths;
        w.setRecycleHook([&](const QStringList& ps) { trashedPaths.append(ps); });
        w.setDeleteConfirmHook([](const QString&, const QString&) { return false; });
        QVERIFY(!w.deleteLibraryItems({target}));
        QVERIFY(trashedPaths.isEmpty());
        QCOMPARE(static_cast<int>(w.items().size()), initialCount);
        QCOMPARE(w.builderView()->chaptersList()->count(), 1);

        // 2. Recycle error -> nothing removed from Store or Builder
        w.setDeleteConfirmHook([](const QString&, const QString&) { return true; });
        w.setRecycleHook([](const QStringList&) {
            throw mma::diag::AppError("Simulated recycle failure", "FileOpError");
        });
        QString err;
        QVERIFY(!w.deleteLibraryItems({target}, &err));
        QVERIFY(err.contains(QStringLiteral("Simulated recycle failure")));
        QCOMPARE(static_cast<int>(w.items().size()), initialCount);
        QCOMPARE(w.builderView()->chaptersList()->count(), 1);

        // 3. Confirmed delete with mocked Recycle Bin -> removes item from Store and Builder queue!
        w.setRecycleHook([&](const QStringList& ps) { trashedPaths.append(ps); });
        QVERIFY(w.deleteLibraryItems({target}));
        QCOMPARE(trashedPaths.size(), 1);
        QCOMPARE(core::winPathKey(trashedPaths[0]), core::winPathKey(target.path));
        QCOMPARE(static_cast<int>(w.items().size()), initialCount - 1);
        QCOMPARE(w.builderView()->chaptersList()->count(), 0);

        w.close();
    }
};

QTEST_MAIN(TestFileOpsE08)
#include "test_fileops_e08.moc"
