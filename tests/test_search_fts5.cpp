#include "core/authors.hpp"
#include "core/jp_authors.hpp"
#include "core/search.hpp"
#include "core/search_index.hpp"
#include "core/storage.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <algorithm>
#include <vector>

using namespace mma::core;

namespace {

Item makeWork(const QString& uid,
              const QString& title,
              const QString& author,
              const QString& lang,
              int pageCount,
              bool isArchive = false) {
    Item it;
    it.uid = uid;
    it.root = QStringLiteral("C:/lib");
    it.path = isArchive ? QStringLiteral("C:/lib/%1.cbz").arg(uid) : QStringLiteral("C:/lib/%1").arg(uid);
    it.title = title;
    it.author = author;
    it.lang = lang;
    it.isArchive = isArchive;
    it.digest = QStringLiteral("sha:%1").arg(uid);
    it.pages.reserve(static_cast<std::size_t>(pageCount));
    for (int i = 0; i < pageCount; ++i) {
        Page p;
        p.name = QStringLiteral("%1.png").arg(i + 1, 3, 10, QLatin1Char('0'));
        p.size = 1024;
        it.pages.push_back(std::move(p));
    }
    return it;
}

QStringList uidsOf(const std::vector<Item>& items) {
    QStringList out;
    out.reserve(static_cast<qsizetype>(items.size()));
    for (const Item& it : items) out.append(it.uid);
    return out;
}

double medianOf(std::vector<double> vals) {
    std::sort(vals.begin(), vals.end());
    return vals[vals.size() / 2];
}

}  // namespace

class SearchFts5Test : public QObject {
    Q_OBJECT

private slots:
    void fts5_rebuild_parity_with_linear_search_all_sorts_and_fallback() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dbPath = QDir(tmp.path()).filePath(QStringLiteral("profile.db"));

        Store store(dbPath);
        QCOMPARE(store.schemaVersion(), 1);
        QVERIFY2(SearchIndex::probeFts5Support(store), "Qt 6.8.3 QSQLITE must have FTS5 + trigram enabled");

        const std::vector<Item> items = {
            makeWork(QStringLiteral("w1"), QStringLiteral("After Rain"), QStringLiteral("Aki Mori"), QStringLiteral("RU"), 36),
            makeWork(QStringLiteral("w2"), QStringLiteral("Dark Dungeon [3D]"), QStringLiteral("Hijiri Tsukasa"), QStringLiteral("EN"), 64, true),
            makeWork(QStringLiteral("w3"), QStringLiteral("Hot Spring Holiday"), QStringLiteral("Mika"), QStringLiteral("RU"), 24),
            makeWork(QStringLiteral("w4"), QStringLiteral("Samurai Ink"), QStringLiteral("Mika"), QStringLiteral("JA"), 48),
            makeWork(QStringLiteral("w5"), QStringLiteral("Forest Elves"), QStringLiteral("Aki Mori"), QStringLiteral("EN"), 52),
        };

        QMap<QString, WorkMeta> meta;
        meta[QStringLiteral("w1")].tags = QStringLiteral("full color, romance, schoolgirl");
        meta[QStringLiteral("w1")].titleJp = QStringLiteral("(C104) [月工房 (秋森)] 雨のあと");
        meta[QStringLiteral("w1")].releaseDate = QStringLiteral("2024-08-12");

        meta[QStringLiteral("w2")].tags = QStringLiteral("full color, dungeon, horror, 3d");
        meta[QStringLiteral("w2")].titleJp = QStringLiteral("[真・聖堂☆本舗 (聖☆司)] 暗い迷宮");
        meta[QStringLiteral("w2")].releaseDate = QStringLiteral("2025-01-15");

        meta[QStringLiteral("w3")].tags = QStringLiteral("onsen, slice of life, uncensored");
        meta[QStringLiteral("w3")].releaseDate = QStringLiteral("2024-05-01");

        meta[QStringLiteral("w4")].tags = QStringLiteral("monochrome, samurai, historical");
        meta[QStringLiteral("w4")].releaseDate = QStringLiteral("2022-03-10");

        meta[QStringLiteral("w5")].tags = QStringLiteral("full color, elf, fantasy, digital");
        meta[QStringLiteral("w5")].releaseDate = QStringLiteral("2024-11-20");

        const QMap<QString, QString> disp = buildAuthorDisplayMap(items);
        DecisionsMap dec;
        dec.insert({QStringLiteral("alias"), QStringLiteral("聖☆司")}, JsonValue(QStringLiteral("Hijiri Tsukasa")));
        const QMap<QString, QStringList> altNames = buildAuthorAlternateNamesMap(dec, &items, &meta);

        SearchIndex fts(store);
        QVERIFY(fts.isFts5Available());

        // Rebuild index from source metadata; user_version must stay 1 for Python 1.8.0 compatibility
        const SearchIndexStats st = fts.rebuild(items, &meta, &disp, &altNames);
        QVERIFY(st.built);
        QCOMPARE(st.indexedCount, 5);
        QCOMPARE(store.schemaVersion(), 1);

        // Diverse queries covering English, Russian synonyms, inflections, CJK, JP alias, short 2-char tags,
        // quotes, exclusions, ranges, and all 6 sort modes
        const QStringList queries = {
            QStringLiteral("цветная"),
            QStringLiteral(R"("полный цвет" -ужасы стр>=30)"),
            QStringLiteral("цветную #эльфийку"),
            QStringLiteral("автор:聖☆司"),
            QStringLiteral("雨のあと"),
            QStringLiteral(R"("горячие источники" "без цензуры" -#цветная)"),
            QStringLiteral("чёрно-белая самурай"),
            QStringLiteral("#3d формат:архив"),
            QStringLiteral("стр>=40 год>=2024"),
            QStringLiteral("forest"),
            QStringLiteral("невозможный_запрос_xyz"),
        };
        const QStringList sorts = {
            QStringLiteral("author"),
            QStringLiteral("pages_desc"),
            QStringLiteral("pages_asc"),
            QStringLiteral("size_desc"),
            QStringLiteral("date_desc"),
            QStringLiteral("title"),
        };

        // Also create a forced-fallback index simulating FTS5 unavailability
        SearchIndex fallbackIdx(store, /*forceFallback=*/true);
        QVERIFY(!fallbackIdx.isFts5Available());

        int ftsHitQueries = 0;
        for (const QString& qText : queries) {
            for (const QString& sortBy : sorts) {
                SearchFilter flt;
                flt.query = qText;
                flt.sortBy = sortBy;

                const auto linear = filterAndSort(items, flt, &meta, nullptr, &disp, &altNames);
                const auto ftsRes = fts.search(items, flt, &meta, nullptr, &disp, &altNames);
                const auto fbRes = fallbackIdx.search(items, flt, &meta, nullptr, &disp, &altNames);

                QCOMPARE(uidsOf(ftsRes.items), uidsOf(linear));
                QCOMPARE(uidsOf(fbRes.items), uidsOf(linear));
                QVERIFY(!fbRes.usedFts5);
                QVERIFY(fbRes.usedFallback);
                if (ftsRes.usedFts5) {
                    ++ftsHitQueries;
                }
            }
        }
        QVERIFY(ftsHitQueries >= 48);  // At least 8 of 11 queries x 6 sorts used FTS5 directly

        // Verify metadata update + rebuild reflects changes immediately
        meta[QStringLiteral("w4")].tags = QStringLiteral("full color, samurai, historical");
        const SearchIndexStats st2 = fts.rebuild(items, &meta, &disp, &altNames);
        QVERIFY(st2.built);
        SearchFilter fColor;
        fColor.query = QStringLiteral("цветная");
        const auto afterRebuild = fts.search(items, fColor, &meta, nullptr, &disp, &altNames);
        const auto afterLinear = filterAndSort(items, fColor, &meta, nullptr, &disp, &altNames);
        QCOMPARE(uidsOf(afterRebuild.items), uidsOf(afterLinear));
        QCOMPARE(afterRebuild.items.size(), std::size_t{4});
    }

    void benchmark_10000_cards_fts5_vs_linear_and_parity() {
        // Direct benchmark on 10,000 synthetic cards (matching IMPROVEMENTS.md scale: Python took 219.9 ms!)
        constexpr int kCardCount = 10'000;
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dbPath = QDir(tmp.path()).filePath(QStringLiteral("bench_10k.db"));

        std::vector<Item> items;
        items.reserve(kCardCount);
        QMap<QString, WorkMeta> meta;

        const QStringList authors = {
            QStringLiteral("Aki Mori"),       QStringLiteral("Haru Kaze"),
            QStringLiteral("Mika Tanaka"),    QStringLiteral("Hijiri Tsukasa"),
            QStringLiteral("Sora Fujimoto"),  QStringLiteral("Yuki Sato"),
            QStringLiteral("Ren Takahashi"),  QStringLiteral("Hana Suzuki"),
        };
        const QStringList langs = {QStringLiteral("RU"), QStringLiteral("EN"), QStringLiteral("JA")};

        for (int i = 0; i < kCardCount; ++i) {
            Item it;
            it.uid = QStringLiteral("u%1").arg(i, 5, 10, QLatin1Char('0'));
            it.root = QStringLiteral("C:/bench");
            it.path = QStringLiteral("C:/bench/work_%1").arg(i);
            it.title = QStringLiteral("Story Chapter %1").arg(i);
            it.author = authors[i % authors.size()];
            it.lang = langs[i % langs.size()];
            it.isArchive = (i % 4 == 0);
            it.digest = QStringLiteral("meta:%1").arg(i);
            // Lightweight page vector (only 1..5 synthetic entries to avoid huge RAM while exercising sorting)
            const int pg = 1 + (i % 5);
            it.pages.resize(static_cast<std::size_t>(pg));
            for (int p = 0; p < pg; ++p) {
                it.pages[static_cast<std::size_t>(p)].size = 1000 + p;
            }

            WorkMeta wm;
            wm.uid = it.uid;
            QStringList t;
            if (i % 2 == 0) t.append(QStringLiteral("full color"));  // 50% matching "full color" / "цветная" (IMPROVEMENTS.md!)
            else t.append(QStringLiteral("monochrome"));
            if (i % 20 == 0) t.append(QStringLiteral("elf"));
            if (i % 25 == 0) t.append(QStringLiteral("onsen"));
            if (i % 50 == 0) t.append(QStringLiteral("fantasy"));
            if (i % 7 == 0) t.append(QStringLiteral("horror"));
            if (i == 7777) {
                t.append(QStringLiteral("valkyrie"));
                wm.titleJp = QStringLiteral("特別なヴァルキリー物語");
            }
            wm.tags = t.join(QStringLiteral(", "));
            wm.releaseDate = QStringLiteral("%1-06-15").arg(2018 + (i % 8));
            meta.insert(it.uid, std::move(wm));
            items.push_back(std::move(it));
        }

        Store store(dbPath);
        SearchIndex fts(store);
        const SearchIndexStats st = fts.rebuild(items, &meta);
        QVERIFY(st.built);
        QCOMPARE(st.indexedCount, kCardCount);

        auto measureQuery = [&](const QString& label,
                                const QString& queryText,
                                const QString& sortBy,
                                double& ftsMedOut,
                                double& linMedOut) {
            SearchFilter flt;
            flt.query = queryText;
            flt.sortBy = sortBy;

            std::vector<double> ftsTimes;
            std::vector<double> linTimes;
            std::vector<Item> ftsOut;
            std::vector<Item> linOut;

            for (int r = 0; r < 5; ++r) {
                const auto fRes = fts.search(items, flt, &meta);
                QVERIFY(fRes.usedFts5);
                ftsTimes.push_back(fRes.elapsedMs);
                if (r == 0) ftsOut = fRes.items;

                QElapsedTimer tLin;
                tLin.start();
                const auto lRes = filterAndSort(items, flt, &meta);
                linTimes.push_back(static_cast<double>(tLin.nsecsElapsed()) / 1'000'000.0);
                if (r == 0) linOut = lRes;
            }

            QCOMPARE(uidsOf(ftsOut), uidsOf(linOut));
            ftsMedOut = medianOf(ftsTimes);
            linMedOut = medianOf(linTimes);
            qInfo().noquote()
                << QStringLiteral("[BENCH 10k] %1 | hits=%2 | FTS5 median=%3 ms | Linear median=%4 ms")
                       .arg(label)
                       .arg(ftsOut.size())
                       .arg(QString::number(ftsMedOut, 'f', 2))
                       .arg(QString::number(linMedOut, 'f', 2));
        };

        // 1. Needle-in-haystack Russian synonym query (1 hit out of 10,000!)
        double ftsNeedle = 0.0, linNeedle = 0.0;
        measureQuery(QStringLiteral("selective(валькирия)"), QStringLiteral("валькирия"), QStringLiteral("author"),
                     ftsNeedle, linNeedle);
        QVERIFY2(ftsNeedle < 15.0, qPrintable(QStringLiteral("Needle FTS5 too slow: %1 ms").arg(ftsNeedle)));

        // 2. Selective multi-criteria Russian synonym query (~428 hits out of 10,000)
        double ftsMulti = 0.0, linMulti = 0.0;
        measureQuery(QStringLiteral("selective(эльфийка цветная -ужасы)"),
                     QStringLiteral("эльфийка цветная -ужасы"),
                     QStringLiteral("date_desc"),
                     ftsMulti, linMulti);
        QVERIFY2(ftsMulti < 35.0, qPrintable(QStringLiteral("Multi FTS5 too slow: %1 ms").arg(ftsMulti)));

        // 3. Broad query matching 5,000 / 10,000 cards (exact IMPROVEMENTS.md benchmark vs Python 219.9 ms!)
        double ftsBroad = 0.0, linBroad = 0.0;
        measureQuery(QStringLiteral("broad(цветная = 5000/10000)"),
                     QStringLiteral("цветная"),
                     QStringLiteral("author"),
                     ftsBroad, linBroad);
        QVERIFY2(ftsBroad < 150.0, qPrintable(QStringLiteral("Broad FTS5 too slow: %1 ms").arg(ftsBroad)));

        const qint64 dbBytes = QFileInfo(dbPath).size();
        qInfo().noquote()
            << QStringLiteral("[BENCH 10k] rebuild=%1 ms | sqlite_db_size=%2 KB")
                   .arg(QString::number(st.rebuildMs, 'f', 1))
                   .arg(QString::number(static_cast<double>(dbBytes) / 1024.0, 'f', 1));
    }
};

QTEST_MAIN(SearchFts5Test)
#include "test_search_fts5.moc"
