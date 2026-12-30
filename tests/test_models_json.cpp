#include "core/json_codec.hpp"
#include "core/models.hpp"

#include <QCryptographicHash>
#include <QtTest/QtTest>

#include <limits>

using namespace mma::core;

class ModelsJsonTest : public QObject {
    Q_OBJECT

private slots:
    void both_json_modes_and_64bit_integers() {
        // Large 64-bit integers beyond IEEE-754 double 53-bit precision
        const qint64 mtimeNs = 1767000000123456789LL;
        const quint64 devId = 3984588801ULL;
        const quint64 ino64 = 18014398509481985ULL;
        const quint64 maxU64 = std::numeric_limits<quint64>::max();  // 18446744073709551615

        JsonObject obj;
        obj.insert(QStringLiteral("z"), QStringLiteral("日本語"));
        obj.insert(QStringLiteral("a"), mtimeNs);
        obj.insert(QStringLiteral("dev"), devId);
        obj.insert(QStringLiteral("ino"), ino64);
        obj.insert(QStringLiteral("max_u64"), maxU64);
        obj.insert(QStringLiteral("ru"), QStringLiteral("После дождя"));

        // Mode 1: canonical compact UTF-8 sorted keys (storage.dump)
        const QByteArray compact = dumpJsonUtf8(JsonValue(obj));
        QVERIFY(compact.contains("1767000000123456789"));
        QVERIFY(compact.contains("18014398509481985"));
        QVERIFY(compact.contains("18446744073709551615"));
        QVERIFY(compact.contains(QByteArray("После дождя")));
        QVERIFY(compact.contains(QByteArray("日本語")));
        // Keys sorted: "a" before "dev" before "ino" before "max_u64" before "ru" before "z"
        QVERIFY(compact.indexOf("\"a\":") < compact.indexOf("\"dev\":"));
        QVERIFY(compact.indexOf("\"dev\":") < compact.indexOf("\"ino\":"));
        QVERIFY(compact.indexOf("\"ru\":") < compact.indexOf("\"z\":"));

        // Lossless parse roundtrip preserves every exact bit of 64-bit signed & unsigned integers
        QString err;
        const auto parsed = parseJson(compact, &err);
        QVERIFY2(parsed.has_value(), qPrintable(err));
        QCOMPARE(parsed->asObject().value(QStringLiteral("a")).toInt64(), mtimeNs);
        QCOMPARE(parsed->asObject().value(QStringLiteral("dev")).toUInt64(), devId);
        QCOMPARE(parsed->asObject().value(QStringLiteral("ino")).toUInt64(), ino64);
        QCOMPARE(parsed->asObject().value(QStringLiteral("max_u64")).toUInt64(), maxU64);
        QCOMPARE(parsed->asObject().value(QStringLiteral("ru")).toString(), QStringLiteral("После дождя"));
        QCOMPARE(parsed->asObject().value(QStringLiteral("z")).toString(), QStringLiteral("日本語"));

        // Mode 2: Python default json.dumps(obj) (ensure_ascii=True, ", ", ": ", insertion order)
        JsonObject inner;
        inner.insert(QStringLiteral("b"), 1);
        inner.insert(QStringLiteral("a"), 2);
        JsonArray pyTuple;
        pyTuple.emplace_back(QStringLiteral("после дождя"));
        pyTuple.emplace_back(QStringLiteral("日本語"));
        pyTuple.emplace_back(QString::fromUtf8("\xF0\x9F\x8E\x89"));  // 🎉 U+1F389
        pyTuple.emplace_back(mtimeNs);
        pyTuple.emplace_back(std::move(inner));

        // Exact string captured from Python 1.8.0 json.dumps(...)
        const QByteArray expectedPyDef =
            R"(["\u043f\u043e\u0441\u043b\u0435 \u0434\u043e\u0436\u0434\u044f", "\u65e5\u672c\u8a9e", "\ud83c\udf89", 1767000000123456789, {"b": 1, "a": 2}])";
        QCOMPARE(dumpPythonDefaultJsonUtf8(JsonValue(pyTuple)), expectedPyDef);
    }

    void identifier_and_seal_match_python_180() {
        // Exact SHA-256 hashes computed with Python 1.8.0 planner.identifier & builder.seal
        QCOMPARE(identifier({QStringLiteral("sea"), QStringLiteral("artist"), QString()}),
                 QStringLiteral("1bc1f1a26fab848c2919c4486a50f44d163535abbb097617c9c26f331001f3b9"));

        QCOMPARE(identifier({QStringLiteral("после дождя"), QStringLiteral("аки мори"), QStringLiteral("日本語")}),
                 QStringLiteral("8b72aeb1ca8613aa2f065138ed942972b55dd9097d7476da02c19b846a1d56e8"));

        JsonArray pageNamesArr;
        pageNamesArr.emplace_back(QStringLiteral("cover.png"));
        pageNamesArr.emplace_back(QStringLiteral("обложка.png"));
        pageNamesArr.emplace_back(QStringLiteral("表紙.jpg"));
        QCOMPARE(identifier({JsonValue(pageNamesArr)}),
                 QStringLiteral("020c4d3a315e1feac80d7f2e838e2b94126d11aab6928497520b74999050ae60"));

        QCOMPARE(identifier({QString::fromUtf8("title \xF0\x9F\x8E\x89"),
                             JsonValue(1767000000123456789LL),
                             JsonValue(true),
                             JsonValue(nullptr)}),
                 QStringLiteral("ce4cb66a758a3f3d1cd105560e783b29a3afd898941a096be5c183d7b1512b4c"));

        // Exact plan seal verification against Python 1.8.0 builder.seal
        JsonObject plan;
        plan.insert(QStringLiteral("id"), QStringLiteral("fixed-plan-001"));
        plan.insert(QStringLiteral("series"),
                    identifier({QStringLiteral("после дождя"), QStringLiteral("аки мори"), QString()}));
        plan.insert(QStringLiteral("title"), QStringLiteral("После дождя"));
        plan.insert(QStringLiteral("author"), QStringLiteral("Аки Мори"));
        plan.insert(QStringLiteral("base"), QString());
        plan.insert(QStringLiteral("dest"), QStringLiteral("C:/Out/Аки Мори/После дождя"));
        plan.insert(QStringLiteral("archive"), QStringLiteral(".cbz"));
        plan.insert(QStringLiteral("min_digits"), 3);
        plan.insert(QStringLiteral("size"), 12345);
        plan.insert(QStringLiteral("total"), 3);
        plan.insert(QStringLiteral("partial"), false);

        JsonObject xmlEmpty;
        xmlEmpty.insert(QStringLiteral("urls"), JsonArray{});
        JsonArray pageTuple{QStringLiteral("cover.png"), 12345, QString(64, QLatin1Char('a')),
                            QStringLiteral("001.png")};
        JsonObject input0;
        input0.insert(QStringLiteral("path"), QStringLiteral("C:/Lib/МАНГА/01"));
        input0.insert(QStringLiteral("is_archive"), false);
        input0.insert(QStringLiteral("xml"), std::move(xmlEmpty));
        input0.insert(QStringLiteral("pages"), JsonArray{JsonValue(std::move(pageTuple))});
        plan.insert(QStringLiteral("inputs"), JsonArray{JsonValue(std::move(input0))});
        plan.insert(QStringLiteral("folder_id"),
                    JsonArray{JsonValue(3984588801ULL), JsonValue(18014398509481985ULL)});

        const JsonObject sealed = sealPlan(plan);
        QCOMPARE(sealed.value(QStringLiteral("seal")).toString(),
                 QStringLiteral("96137c05244f4a4da443f02f68c35f33735936a84c6d42138ce96eef827f5170"));
        // Recomputing seal ignores existing "seal" field
        QCOMPARE(computeSeal(sealed),
                 QStringLiteral("96137c05244f4a4da443f02f68c35f33735936a84c6d42138ce96eef827f5170"));
    }

    void item_dump_digest_and_legacy_without_is_archive() {
        Page p1;
        p1.name = QStringLiteral("cover.png");
        p1.size = 12345;
        p1.mtime = 1767000000123456789LL;
        p1.dev = 3984588801ULL;
        p1.ino = 18014398509481985ULL;
        p1.digest = QString(64, QLatin1Char('a'));

        Page p2;
        p2.name = QStringLiteral("01.png");
        p2.size = 67890;
        p2.mtime = 1767000000987654321LL;
        p2.dev = 3984588801ULL;
        p2.ino = std::numeric_limits<quint64>::max();

        QCOMPARE(computeItemDigest({p1}),
                 QStringLiteral("ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb"));
        QCOMPARE(computeItemDigest({p2}),
                 QStringLiteral("meta:48ff3a70fb912d6072efa1db1e914395cee21d7d5f0e6939bad4c30a8e2ad63d"));

        Item it;
        it.uid = QStringLiteral("0123456789abcdef0123456789abcdef");
        it.root = QStringLiteral("C:/Lib/МАНГА");
        it.path = QStringLiteral("C:/Lib/МАНГА/[Аки Мори] После дождя Глава 1 [RU]");
        it.parsed = parse(QStringLiteral("[Аки Мори] После дождя Глава 1 [RU]"));
        it.xml.insert(QStringLiteral("urls"), toJsonArray({QStringLiteral("https://one.test/a")}));
        it.xml.insert(QStringLiteral("Writer"), QStringLiteral("Аки Мори"));
        it.pages = {p1};
        it.title = QStringLiteral("После дождя");
        it.author = QStringLiteral("Аки Мори");
        it.number = QStringLiteral("1");
        it.lang = QStringLiteral("RU");
        it.digest = computeItemDigest(it.pages);
        it.translator = QStringLiteral("Сова");
        it.isArchive = false;

        // Exact byte-for-byte match with Python 1.8.0 storage.dump(item)
        const QByteArray dumped = dumpJsonUtf8(JsonValue(itemToJson(it)));
        const QString dumpSha = QString::fromLatin1(
            QCryptographicHash::hash(dumped, QCryptographicHash::Sha256).toHex());
        QCOMPARE(dumpSha, QStringLiteral("7916c5621f1792fe0c85219169712790be6a649eb63c76c36f8844aaf7e63347"));

        // Roundtrip Item preserves exact 64-bit dev/ino/mtime
        const auto reloaded = itemFromJsonBytes(dumped);
        QVERIFY(reloaded.has_value());
        QCOMPARE(reloaded->uid, it.uid);
        QCOMPARE(reloaded->root, it.root);
        QCOMPARE(reloaded->path, it.path);
        QCOMPARE(reloaded->parsed.raw, it.parsed.raw);
        QCOMPARE(reloaded->parsed.title, it.parsed.title);
        QCOMPARE(reloaded->parsed.variants, it.parsed.variants);
        QCOMPARE(reloaded->parsed.author, it.parsed.author);
        QCOMPARE(reloaded->parsed.circle, it.parsed.circle);
        QCOMPARE(reloaded->parsed.artist, it.parsed.artist);
        QCOMPARE(reloaded->parsed.tags, it.parsed.tags);
        QCOMPARE(reloaded->parsed.lang, it.parsed.lang);
        QCOMPARE(reloaded->parsed.number, it.parsed.number);
        QCOMPARE(reloaded->parsed.marker, it.parsed.marker);
        QCOMPARE(reloaded->parsed.volume, it.parsed.volume);
        QCOMPARE(reloaded->parsed.codes, it.parsed.codes);
        QCOMPARE(reloaded->parsed.translator, it.parsed.translator);
        QCOMPARE(reloaded->parsed.gid, it.parsed.gid);
        QVERIFY(reloaded->parsed == it.parsed);
        QVERIFY(reloaded->xml == it.xml);
        QCOMPARE(reloaded->pages.size(), it.pages.size());
        QCOMPARE(reloaded->pages[0].name, it.pages[0].name);
        QCOMPARE(reloaded->pages[0].size, it.pages[0].size);
        QCOMPARE(reloaded->pages[0].mtime, it.pages[0].mtime);
        QCOMPARE(reloaded->pages[0].dev, it.pages[0].dev);
        QCOMPARE(reloaded->pages[0].ino, it.pages[0].ino);
        QCOMPARE(reloaded->pages[0].digest, it.pages[0].digest);
        QCOMPARE(reloaded->title, it.title);
        QCOMPARE(reloaded->author, it.author);
        QCOMPARE(reloaded->number, it.number);
        QCOMPARE(reloaded->volume, it.volume);
        QCOMPARE(reloaded->lang, it.lang);
        QCOMPARE(reloaded->marker, it.marker);
        QCOMPARE(reloaded->digest, it.digest);
        QCOMPARE(reloaded->warnings, it.warnings);
        QCOMPARE(reloaded->conflicts, it.conflicts);
        QCOMPARE(reloaded->offline, it.offline);
        QCOMPARE(reloaded->translator, it.translator);
        QCOMPARE(reloaded->releaseSource, it.releaseSource);
        QCOMPARE(reloaded->isArchive, it.isArchive);
        QCOMPARE(*reloaded, it);

        // Legacy Python Item JSON WITHOUT `is_archive` key reads cleanly with isArchive == false
        JsonObject legacyObj = itemToJson(it);
        QVERIFY(legacyObj.remove(QStringLiteral("is_archive")));
        QVERIFY(!legacyObj.contains(QStringLiteral("is_archive")));
        const QByteArray legacyBytes = dumpJsonUtf8(JsonValue(legacyObj));
        const auto legacyItem = itemFromJsonBytes(legacyBytes);
        QVERIFY(legacyItem.has_value());
        QVERIFY(!legacyItem->isArchive);
        QCOMPARE(*legacyItem, it);
    }
};

QTEST_MAIN(ModelsJsonTest)
#include "test_models_json.moc"
