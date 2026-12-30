#include "core/image_analysis.hpp"
#include "core/scanner.hpp"
#include "core/storage.hpp"
#include "core/visual_similarity.hpp"
#include "core/win_paths.hpp"

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QPainter>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <cmath>
#include <zlib.h>

using namespace mma::core;

namespace {

// Deterministic rich artwork pattern (distinct per seed) so dHash/pHash discriminate scenes accurately
// while staying stable across resize, JPEG recompression, and brightness/text overlay differences!
QImage drawMangaScene(int w, int h, int seed, bool translatedBubble = false, int brightnessShift = 0) {
    QImage img(w, h, QImage::Format_RGB32);
    img.fill(qRgb(242, 242, 242));

    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing, true);

    const auto clamp8 = [](int v) { return std::clamp(v, 0, 255); };

    if (seed == 0) {
        // Scene 0: strong diagonal dark panels + top-left circle + bottom-right block
        p.fillRect(0, 0, w, h / 3, QColor(clamp8(40 + brightnessShift), clamp8(50 + brightnessShift), clamp8(70 + brightnessShift)));
        p.setBrush(QColor(clamp8(210 + brightnessShift), clamp8(120 + brightnessShift), clamp8(80 + brightnessShift)));
        p.setPen(Qt::NoPen);
        p.drawEllipse(w / 8, h / 6, w / 2, h / 3);
        p.fillRect(w / 2, h * 2 / 3, w / 2, h / 3, QColor(clamp8(25 + brightnessShift), clamp8(25 + brightnessShift), clamp8(30 + brightnessShift)));
    } else if (seed == 1) {
        // Scene 1: vertical split right-dark + center horizontal band + top-right bright wedge
        p.fillRect(w / 2, 0, w / 2, h, QColor(clamp8(35 + brightnessShift), clamp8(35 + brightnessShift), clamp8(40 + brightnessShift)));
        p.fillRect(0, h / 3, w, h / 4, QColor(clamp8(90 + brightnessShift), clamp8(90 + brightnessShift), clamp8(95 + brightnessShift)));
        p.setBrush(QColor(clamp8(230 + brightnessShift), clamp8(230 + brightnessShift), clamp8(230 + brightnessShift)));
        p.drawRect(w * 2 / 3, h / 10, w / 4, h / 5);
    } else if (seed == 2) {
        // Scene 2: bottom-left triangle + upper-right dark ellipse + top bar
        p.fillRect(0, 0, w, h / 8, QColor(clamp8(20 + brightnessShift), clamp8(20 + brightnessShift), clamp8(20 + brightnessShift)));
        p.setBrush(QColor(clamp8(45 + brightnessShift), clamp8(45 + brightnessShift), clamp8(50 + brightnessShift)));
        p.setPen(Qt::NoPen);
        p.drawEllipse(w * 2 / 5, h / 5, w / 2, h / 2);
        QPolygon tri;
        tri << QPoint(0, h) << QPoint(w * 3 / 5, h) << QPoint(0, h / 2);
        p.setBrush(QColor(clamp8(120 + brightnessShift), clamp8(120 + brightnessShift), clamp8(125 + brightnessShift)));
        p.drawPolygon(tri);
    } else if (seed == 3) {
        // Scene 3: checkerboard-like 4 distinct quadrants with opposite polarity
        p.fillRect(0, 0, w / 2, h / 2, QColor(clamp8(220 + brightnessShift), clamp8(220 + brightnessShift), clamp8(220 + brightnessShift)));
        p.fillRect(w / 2, 0, w / 2, h / 2, QColor(clamp8(30 + brightnessShift), clamp8(30 + brightnessShift), clamp8(35 + brightnessShift)));
        p.fillRect(0, h / 2, w / 2, h / 2, QColor(clamp8(45 + brightnessShift), clamp8(45 + brightnessShift), clamp8(50 + brightnessShift)));
        p.fillRect(w / 2, h / 2, w / 2, h / 2, QColor(clamp8(235 + brightnessShift), clamp8(235 + brightnessShift), clamp8(235 + brightnessShift)));
    } else {
        // Completely unrelated scenes (seed >= 10)
        p.fillRect(0, h / 2, w, h / 2, QColor(30, 140, 210));
        p.setBrush(QColor(240, 200, 40));
        p.drawRect(w / 6, h / 6, w * 2 / 3, h / 6);
        if (seed == 11) {
            p.fillRect(0, 0, w / 3, h, QColor(15, 15, 15));
        } else if (seed == 12) {
            p.fillRect(w / 4, h / 4, w / 2, h / 2, QColor(15, 15, 15));
        } else if (seed == 13) {
            p.fillRect(0, h * 3 / 4, w, h / 4, QColor(15, 15, 15));
            p.fillRect(w * 2 / 3, 0, w / 3, h / 2, QColor(20, 20, 20));
        }
    }

    if (translatedBubble) {
        // Small localized speech bubble redraw (simulates RU vs EN typesetting difference)
        p.setBrush(Qt::white);
        p.setPen(Qt::black);
        p.drawEllipse(w * 7 / 10, h * 7 / 10, w / 7, h / 10);
    }
    return img;
}

QByteArray encodeImage(const QImage& img, const char* fmt, int quality = -1) {
    QByteArray out;
    QBuffer buf(&out);
    if (!buf.open(QIODevice::WriteOnly)) qFatal("buffer open failed");
    if (!img.save(&buf, fmt, quality)) qFatal("image save failed");
    return out;
}

void writeBytes(const QString& path, const QByteArray& bytes) {
    if (!QDir().mkpath(winParentPath(path))) qFatal("mkpath failed");
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) qFatal("open failed");
    f.write(bytes);
}

Item makeSyntheticItem(const QString& uid,
                       const QString& path,
                       const QString& title,
                       const QString& lang,
                       int pageCount,
                       const QString& translator = {},
                       const QStringList& warnings = {}) {
    Item it;
    it.uid = uid;
    it.root = QStringLiteral("C:/lib");
    it.path = path;
    it.title = title;
    it.lang = lang;
    it.translator = translator;
    it.warnings = warnings;
    it.digest = QStringLiteral("sha:%1").arg(uid);
    for (int i = 0; i < pageCount; ++i) {
        Page p;
        p.name = QStringLiteral("%1.png").arg(i + 1, 3, 10, QLatin1Char('0'));
        p.size = 50000;
        it.pages.push_back(p);
    }
    return it;
}

}  // namespace

class VisualSimilarityTest : public QObject {
    Q_OBJECT

private slots:
    void dhash_and_phash_detect_resized_recompressed_editions_and_separate_cover_only_and_unrelated() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString lib = normalizeWinPath(QDir(tmp.path()).filePath(QStringLiteral("lib")));

        // Work A: Original high-res PNG (cover=0, internal=1,2,3)
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] Rain Story [JA]/cover.png")),
                   encodeImage(drawMangaScene(1200, 1700, 0), "PNG"));
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] Rain Story [JA]/01.png")),
                   encodeImage(drawMangaScene(1200, 1700, 1), "PNG"));
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] Rain Story [JA]/02.png")),
                   encodeImage(drawMangaScene(1200, 1700, 2), "PNG"));
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] Rain Story [JA]/03.png")),
                   encodeImage(drawMangaScene(1200, 1700, 3), "PNG"));

        // Work B: Resized + JPEG compressed + slightly shifted brightness + speech bubble translation!
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] Rain Story [RU]/cover.jpg")),
                   encodeImage(drawMangaScene(700, 990, 0, true, 10), "JPEG", 78));
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] Rain Story [RU]/01.jpg")),
                   encodeImage(drawMangaScene(700, 990, 1, true, 8), "JPEG", 78));
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] Rain Story [RU]/02.jpg")),
                   encodeImage(drawMangaScene(700, 990, 2, true, -6), "JPEG", 78));
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] Rain Story [RU]/03.jpg")),
                   encodeImage(drawMangaScene(700, 990, 3, true, 6), "JPEG", 78));

        // Work C: SAME cover (0) as Work A, but COMPLETELY DIFFERENT internal pages (11,12,13)!
        // Must be flagged as CoverOnlyCandidate ("low" confidence), NEVER StrongEditionMatch!
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] Sequel Same Cover/cover.png")),
                   encodeImage(drawMangaScene(1000, 1400, 0), "PNG"));
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] Sequel Same Cover/01.png")),
                   encodeImage(drawMangaScene(1000, 1400, 11), "PNG"));
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] Sequel Same Cover/02.png")),
                   encodeImage(drawMangaScene(1000, 1400, 12), "PNG"));
        writeBytes(QDir(lib).filePath(QStringLiteral("[Aki] Sequel Same Cover/03.png")),
                   encodeImage(drawMangaScene(1000, 1400, 13), "PNG"));

        // Work D: Completely unrelated cover & pages -> must produce ZERO similarity pairs with A/B!
        writeBytes(QDir(lib).filePath(QStringLiteral("[Other] Unrelated/cover.png")),
                   encodeImage(drawMangaScene(900, 1200, 11), "PNG"));
        writeBytes(QDir(lib).filePath(QStringLiteral("[Other] Unrelated/01.png")),
                   encodeImage(drawMangaScene(900, 1200, 12), "PNG"));
        writeBytes(QDir(lib).filePath(QStringLiteral("[Other] Unrelated/02.png")),
                   encodeImage(drawMangaScene(900, 1200, 13), "PNG"));

        const auto items = scanLibrary({lib}).items;
        QCOMPARE(items.size(), std::size_t{4});

        QMap<QString, QString> uidByKey;
        for (const Item& it : items) {
            if (it.path.contains(QStringLiteral("[JA]"))) uidByKey.insert(QStringLiteral("A"), it.uid);
            else if (it.path.contains(QStringLiteral("[RU]"))) uidByKey.insert(QStringLiteral("B"), it.uid);
            else if (it.path.contains(QStringLiteral("Sequel"))) uidByKey.insert(QStringLiteral("C"), it.uid);
            else uidByKey.insert(QStringLiteral("D"), it.uid);
        }

        const auto candidates = findSimilarEditionCandidates(items);
        bool sawStrongAB = false;
        bool sawCoverOnlyAC = false;
        bool sawFalseMatchWithD = false;

        for (const SimilarEditionCandidate& c : candidates) {
            const bool isAB = (c.uidA == uidByKey[QStringLiteral("A")] && c.uidB == uidByKey[QStringLiteral("B")]) ||
                              (c.uidA == uidByKey[QStringLiteral("B")] && c.uidB == uidByKey[QStringLiteral("A")]);
            const bool isAC = (c.uidA == uidByKey[QStringLiteral("A")] && c.uidB == uidByKey[QStringLiteral("C")]) ||
                              (c.uidA == uidByKey[QStringLiteral("C")] && c.uidB == uidByKey[QStringLiteral("A")]);
            const bool involvesD = (c.uidA == uidByKey[QStringLiteral("D")] || c.uidB == uidByKey[QStringLiteral("D")]);

            if (isAB) {
                QCOMPARE(c.level, SimilarMatchLevel::StrongEditionMatch);
                QVERIFY(!c.coverOnly);
                QCOMPARE(c.confidence, QStringLiteral("high"));
                QVERIFY(c.matchedInternalPages >= 2);
                sawStrongAB = true;
            }
            if (isAC) {
                QCOMPARE(c.level, SimilarMatchLevel::CoverOnlyCandidate);
                QVERIFY(c.coverOnly);
                QCOMPARE(c.confidence, QStringLiteral("low"));
                sawCoverOnlyAC = true;
            }
            if (involvesD && (c.uidA == uidByKey[QStringLiteral("A")] || c.uidB == uidByKey[QStringLiteral("A")] ||
                              c.uidA == uidByKey[QStringLiteral("B")] || c.uidB == uidByKey[QStringLiteral("B")])) {
                sawFalseMatchWithD = true;
            }
        }
        QVERIFY(sawStrongAB);
        QVERIFY(sawCoverOnlyAC);
        QVERIFY(!sawFalseMatchWithD);
    }

    void best_version_ranking_explains_all_factors_and_respects_manual_choice_priority() {
        // Edition 1: RU Digital Decensored Manual Translation HD complete (ideal winner)
        const Item edBest = makeSyntheticItem(
            QStringLiteral("ed_best"),
            QStringLiteral("C:/lib/[Aki] Story [RU] [Digital] [Decensored] {TeamSunrise}"),
            QStringLiteral("Story"),
            QStringLiteral("RU"),
            28,
            QStringLiteral("TeamSunrise"));

        // Edition 2: RU MTL low-res incomplete `_old_local` (should rank at the bottom!)
        const Item edWorst = makeSyntheticItem(
            QStringLiteral("ed_worst"),
            QStringLiteral("C:/lib/_old_local/[Aki] Story [RU] [MTL] [Scan]"),
            QStringLiteral("Story"),
            QStringLiteral("RU"),
            18,
            QStringLiteral("AutoTL"),
            {QStringLiteral("Пропущены страницы")});

        // Edition 3: EN Digital complete high-res (strong runner-up)
        const Item edEn = makeSyntheticItem(
            QStringLiteral("ed_en"),
            QStringLiteral("C:/lib/[Aki] Story [EN] [Digital]"),
            QStringLiteral("Story"),
            QStringLiteral("EN"),
            28,
            QStringLiteral("GoodGroup"));

        QMap<QString, ScanQualityReport> qualMap;
        {
            ScanQualityReport qBest;
            qBest.readableCount = 4;
            qBest.medianWidth = 1500;
            qBest.medianHeight = 2100;
            qBest.medianShortSide = 1500;
            qBest.lowQuality = false;
            qualMap.insert(edBest.uid, qBest);

            ScanQualityReport qWorst;
            qWorst.readableCount = 4;
            qWorst.medianWidth = 520;
            qWorst.medianHeight = 740;
            qWorst.medianShortSide = 520;
            qWorst.lowQuality = true;
            qualMap.insert(edWorst.uid, qWorst);

            ScanQualityReport qEn;
            qEn.readableCount = 4;
            qEn.medianWidth = 1440;
            qEn.medianHeight = 2048;
            qEn.medianShortSide = 1440;
            qEn.lowQuality = false;
            qualMap.insert(edEn.uid, qEn);
        }

        VersionRankingOptions opts;
        opts.qualityMap = &qualMap;

        // 1. Automatic ranking without manual choice
        const VersionRankingResult autoRes = rankBestVersion({edWorst, edEn, edBest}, opts);
        QVERIFY(!autoRes.manualOverride);
        QCOMPARE(autoRes.recommendedUid, edBest.uid);
        QCOMPARE(autoRes.autoRecommendedUid, edBest.uid);
        QCOMPARE(autoRes.versions.size(), std::size_t{3});
        QCOMPARE(autoRes.versions[0].uid, edBest.uid);
        QCOMPARE(autoRes.versions[1].uid, edEn.uid);
        QCOMPARE(autoRes.versions[2].uid, edWorst.uid);

        // Verify transparent factor flags & human-readable Russian reasons
        QVERIFY(autoRes.versions[0].isDigital);
        QVERIFY(autoRes.versions[0].isDecensored);
        QVERIFY(!autoRes.versions[0].isMtl);
        QVERIFY(!autoRes.versions[0].isOldLocal);
        QVERIFY(!autoRes.versions[0].reasons.isEmpty());

        QVERIFY(autoRes.versions[2].isMtl);
        QVERIFY(autoRes.versions[2].isOldLocal);
        QVERIFY(autoRes.versions[2].isScan);
        QVERIFY(autoRes.versions[0].score > autoRes.versions[1].score);
        QVERIFY(autoRes.versions[1].score > autoRes.versions[2].score);

        // 2. Manual user choice via DecisionsMap ("choice", slotSid) ALWAYS overrides auto score!
        DecisionsMap dec;
        dec.insert({QStringLiteral("choice"), QStringLiteral("slot-1")},
                   JsonValue(toJsonArray({edWorst.uid, edWorst.digest})));
        opts.decisions = &dec;
        opts.slotSid = QStringLiteral("slot-1");

        const VersionRankingResult manualRes = rankBestVersion({edWorst, edEn, edBest}, opts);
        QVERIFY(manualRes.manualOverride);
        QCOMPARE(manualRes.recommendedUid, edWorst.uid);       // Manual wins even though score is lowest!
        QCOMPARE(manualRes.autoRecommendedUid, edBest.uid);    // Auto best still reported transparently
        QCOMPARE(manualRes.versions[0].uid, edWorst.uid);
        QVERIFY(manualRes.versions[0].isRecommended);
        QVERIFY(manualRes.versions[0].isManualChoice);
        QVERIFY(manualRes.versions[0].reasons.first().contains(QStringLiteral("вручную")));
    }
};

QTEST_MAIN(VisualSimilarityTest)
#include "test_visual_similarity.moc"
