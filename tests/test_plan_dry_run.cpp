#include "core/builder.hpp"
#include "core/diagnostics.hpp"
#include "core/json_codec.hpp"
#include "core/planner.hpp"
#include "core/scanner.hpp"
#include "core/win_paths.hpp"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QMap>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace mma::core;

namespace {

void writeBytes(const QString& path, const QByteArray& bytes) {
    if (!QDir().mkpath(winParentPath(path))) qFatal("mkpath failed");
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) qFatal("open failed");
    f.write(bytes);
}

QMap<QString, QPair<qint64, QString>> treeSnapshot(const QString& rootDir) {
    QMap<QString, QPair<qint64, QString>> snap;
    QDirIterator it(rootDir, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString full = normalizeWinPath(it.next());
        const QString rel = relativePathParts(full, rootDir).join(QLatin1Char('/'));
        const WinFileStat st = lstatWin(full);
        snap.insert(rel, {st.mtimeNs, st.isRegularFile() ? hashFile(full) : QString()});
    }
    return snap;
}

}  // namespace

class PlanDryRunTest : public QObject {
    Q_OBJECT

private slots:
    void catalog_layouts_and_safe_names() {
        // 1. All three catalog layouts (with author & anonymous)
        QCOMPARE(catalogDestination(QStringLiteral("После дождя"), QStringLiteral("Аки Мори"),
                                    QString::fromUtf8(kCatalogAuthorFolder)),
                 (QPair<QString, QString>{QStringLiteral("Аки Мори"), QStringLiteral("После дождя")}));
        QCOMPARE(catalogDestination(QStringLiteral("OneShot Book"), QString(),
                                    QString::fromUtf8(kCatalogAuthorFolder)),
                 (QPair<QString, QString>{QStringLiteral("Без автора"), QStringLiteral("OneShot Book")}));
        QCOMPARE(catalogDestination(QStringLiteral("Book"), QStringLiteral("Mika"),
                                    QString::fromUtf8(kCatalogBracketFlat)),
                 (QPair<QString, QString>{QString(), QStringLiteral("[Mika] Book")}));
        QCOMPARE(catalogDestination(QStringLiteral("После дождя"), QStringLiteral("Аки Мори"),
                                    QString::fromUtf8(kCatalogTitleFlat)),
                 (QPair<QString, QString>{QString(), QStringLiteral("После дождя")}));

        // 2. Safe names & Windows reserved device names
        QCOMPARE(safeName(QStringLiteral("CON")), QStringLiteral("_CON"));
        QCOMPARE(safeName(QStringLiteral("LPT1.jpg")), QStringLiteral("_LPT1.jpg"));
        QCOMPARE(safeName(QStringLiteral("a:b/c*?")), QStringLiteral("a_b_c__"));
        QCOMPARE(safeName(QStringLiteral("trailing. ")), QStringLiteral("trailing"));
        QCOMPARE(safeName(QStringLiteral("   ")), QStringLiteral("_"));
    }

    void number_width_001_0001_and_9999_10000_boundary() {
        // Mirrors test_library.Catalog.test_number_width + 3-digit vs 4-digit min_digits
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));
        writeBytes(QDir(lib).filePath(QStringLiteral("Sea/01/1.png")), QByteArrayLiteral("P1"));
        writeBytes(QDir(lib).filePath(QStringLiteral("Sea/02/1.png")), QByteArrayLiteral("P2"));

        const auto items = scanLibrary({lib}).items;
        auto groups = groupSeries(items, {});
        QCOMPARE(groups.size(), std::size_t{1});
        Series s = groups[0];

        // 3 digits (`001.png`) vs 4 digits (`0001.png`)
        QCOMPARE(pageNames(s, 3).front().outName, QStringLiteral("001.png"));
        QCOMPARE(pageNames(s, 4).front().outName, QStringLiteral("0001.png"));

        // Exact 9999 / 10000 boundary!
        const Page basePage = s.slotList[0].selected->pages.front();
        s.slotList[0].selected->pages.assign(9998, basePage);
        QCOMPARE(s.pageCount(), 9999);
        const auto names9999 = pageNames(s, 4);
        QCOMPARE(names9999.front().outName, QStringLiteral("0001.png"));
        QCOMPARE(names9999.back().outName, QStringLiteral("9999.png"));

        s.slotList[0].selected->pages.push_back(basePage);
        QCOMPARE(s.pageCount(), 10000);
        const auto names10000 = pageNames(s, 4);
        QCOMPARE(names10000.front().outName, QStringLiteral("00001.png"));
        QCOMPARE(names10000.back().outName, QStringLiteral("10000.png"));
    }

    void single_custom_series_mixed_extensions_lazy_hash_and_zero_writes() {
        // Mirrors test_stage1.test_fast_scan_and_lazy_hash_on_build + test_single_custom_series + test_build.test_guardrails
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));
        const QString out = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("out")));
        QVERIFY(QDir().mkpath(out));

        writeBytes(QDir(lib).filePath(QStringLiteral("OneShot Book/10.JPG")), QByteArrayLiteral("JPG_10"));
        writeBytes(QDir(lib).filePath(QStringLiteral("OneShot Book/2.png")), QByteArrayLiteral("PNG_2"));
        writeBytes(QDir(lib).filePath(QStringLiteral("OneShot Book/cover.webp")), QByteArrayLiteral("WEBP_C"));

        const auto libBefore = treeSnapshot(lib);
        const auto outBefore = treeSnapshot(out);

        // Fast scan produces meta: digest (not hashed yet)
        ScanOptions fastOpts;
        fastOpts.target = out;
        fastOpts.fast = true;
        const ScanReport rep = scanLibrary({lib}, fastOpts);
        QCOMPARE(rep.items.size(), std::size_t{1});
        QVERIFY(!rep.items[0].hashed());
        QVERIFY(rep.items[0].digest.startsWith(QStringLiteral("meta:")));

        Series s = customSeries(QStringLiteral("OneShot Book"), QString(), rep.items);
        QVERIFY(s.errors.isEmpty());
        QCOMPARE(s.category, QString::fromUtf8(kCategoryNew));

        // Guardrails: reject bad Windows names and zero free space without writing anything
        for (const QString& badName : {
                 QStringLiteral(".."),
                 QStringLiteral("x/y"),
                 QStringLiteral("NUL"),
                 QStringLiteral("a."),
                 QStringLiteral("x "),
                 QStringLiteral("LPT1.jpg"),
                 QStringLiteral("a:b"),
                 QString(),
                 QStringLiteral(".mma-temp"),
             }) {
            bool threw = false;
            try {
                (void)makePlan(s, {lib}, out, badName);
            } catch (const mma::diag::AppError& exc) {
                threw = (exc.typeTag() == "ValueError");
            }
            QVERIFY2(threw, qPrintable(QStringLiteral("Should reject name: ") + badName));
        }

        {
            PlanOptions zeroSpaceOpts;
            zeroSpaceOpts.freeSpace = [](const QString&) { return qint64{0}; };
            bool threwSpace = false;
            try {
                (void)makePlan(s, {lib}, out, QStringLiteral("OneShot Book"), zeroSpaceOpts);
            } catch (const mma::diag::AppError& exc) {
                threwSpace = QString::fromUtf8(exc.what()).contains(QStringLiteral("Недостаточно места"));
            }
            QVERIFY(threwSpace);
        }

        // Valid dry-run plan with fixed ID, author_folder="Без автора", min_digits=3, archive=".cbz"
        const auto [authorSub, folderName] =
            catalogDestination(s.title, s.author, QString::fromUtf8(kCatalogAuthorFolder));
        QCOMPARE(authorSub, QStringLiteral("Без автора"));
        QCOMPARE(folderName, QStringLiteral("OneShot Book"));

        PlanOptions opts;
        opts.archive = QStringLiteral(".cbz");
        opts.authorFolder = authorSub;
        opts.minDigits = 3;
        opts.fixedPlanId = QStringLiteral("0123456789abcdef0123456789abcdef");

        const JsonObject plan = makePlan(s, {lib}, out, folderName, opts);

        // Selected item is now lazily hashed with real SHA-256!
        QVERIFY(s.selected().front()->hashed());
        QVERIFY(!s.selected().front()->digest.startsWith(QStringLiteral("meta:")));

        // Mixed extensions preserved in exact reading order (cover.webp -> 2.png -> 10.JPG)
        const JsonArray& inputs = plan.value(QStringLiteral("inputs")).asArray();
        QCOMPARE(inputs.size(), std::size_t{1});
        const JsonArray& pages = inputs[0].asObject().value(QStringLiteral("pages")).asArray();
        QCOMPARE(pages.size(), std::size_t{3});
        QCOMPARE(pages[0].asArray()[0].toString(), QStringLiteral("cover.webp"));
        QCOMPARE(pages[0].asArray()[3].toString(), QStringLiteral("001.webp"));
        QCOMPARE(pages[1].asArray()[0].toString(), QStringLiteral("2.png"));
        QCOMPARE(pages[1].asArray()[3].toString(), QStringLiteral("002.png"));
        QCOMPARE(pages[2].asArray()[0].toString(), QStringLiteral("10.JPG"));
        QCOMPARE(pages[2].asArray()[3].toString(), QStringLiteral("003.JPG"));

        // Seal verifies identically
        QCOMPARE(plan.value(QStringLiteral("seal")).toString(), computeSeal(plan));
        QCOMPARE(plan.value(QStringLiteral("seal")).toString().size(), 64);

        // ZERO filesystem changes in BOTH sources and target!
        QCOMPARE(treeSnapshot(lib), libBefore);
        QCOMPARE(treeSnapshot(out), outBefore);
        QVERIFY(outBefore.isEmpty());
    }

    void external_python_plan_seal_parity_hook() {
        // Optional hook for live bit-for-bit Python 1.8.0 make_plan() vs C++ makePlan() seal comparison
        const QString lib = qEnvironmentVariable("MMA_C06_LIB");
        const QString out = qEnvironmentVariable("MMA_C06_OUT");
        const QString dumpPath = qEnvironmentVariable("MMA_C06_DUMP");
        if (lib.isEmpty() || out.isEmpty() || dumpPath.isEmpty()) {
            return;
        }
        ScanOptions sOpts;
        sOpts.target = out;
        sOpts.fast = true;
        const ScanReport rep = scanLibrary({lib}, sOpts);
        auto groups = groupSeries(rep.items, {});
        QCOMPARE(groups.size(), std::size_t{1});

        PlanOptions pOpts;
        pOpts.archive = QStringLiteral(".cbz");
        pOpts.authorFolder = QStringLiteral("Без автора");
        pOpts.minDigits = 3;
        pOpts.fixedPlanId = QStringLiteral("0123456789abcdef0123456789abcdef");
        const JsonObject plan = makePlan(groups[0], {lib}, out, QStringLiteral("Sea"), pOpts);
        writeBytes(dumpPath, dumpJsonUtf8(JsonValue(plan)));
    }
};

QTEST_MAIN(PlanDryRunTest)
#include "test_plan_dry_run.moc"
