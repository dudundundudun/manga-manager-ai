#include "core/diagnostics.hpp"
#include "core/models.hpp"
#include "core/scanner.hpp"
#include "core/search.hpp"
#include "core/search_index.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"
#include "core/zip_writer.hpp"
#include "ui/reader_session.hpp"

#include <QApplication>
#include <QBuffer>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QProcess>
#include <QTemporaryDir>
#include <QTimer>

#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#endif

namespace {

using namespace mma::core;
using namespace mma::ui;

double peakWorkingSetMiB() {
#ifdef Q_OS_WIN
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        return static_cast<double>(pmc.PeakWorkingSetSize) / (1024.0 * 1024.0);
    }
#endif
    return 0.0;
}

double currentWorkingSetMiB() {
#ifdef Q_OS_WIN
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        return static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
    }
#endif
    return 0.0;
}

QByteArray makePngBytes(int w, int h, QColor c) {
    QImage img(w, h, QImage::Format_RGB32);
    img.fill(c);
    QByteArray out;
    QBuffer buf(&out);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, "PNG");
    return out;
}

void runScanBenchmark(const QString& libraryDir, const QString& dbPath) {
    Store store(dbPath);

    for (int iter = 1; iter <= 2; ++iter) {
        const auto prev = store.items();
        const auto t0 = std::chrono::steady_clock::now();
        ScanOptions opts;
        opts.previous = prev;
        const ScanReport rep = scanLibrary({libraryDir}, opts);
        store.saveScan(rep);
        const auto t1 = std::chrono::steady_clock::now();
        const double sec = std::chrono::duration<double>(t1 - t0).count();
        std::cout << "CPP_SCAN_ITER_" << iter
                  << " sec=" << sec
                  << " items=" << rep.items.size()
                  << " cached=" << rep.cached
                  << " errors=" << rep.errors.size()
                  << " ws_mib=" << currentWorkingSetMiB()
                  << " peak_mib=" << peakWorkingSetMiB()
                  << std::endl;
    }

    // Cancellation latency (matching tests/benchmark.py: trigger cancel at progress n > 10)
    std::chrono::steady_clock::time_point cancelledAt{};
    bool triggered = false;
    ScanOptions cancelOpts;
    cancelOpts.progress = [&](int n, int, const QString&) {
        if (!triggered && n > 10) {
            triggered = true;
            cancelledAt = std::chrono::steady_clock::now();
        }
    };
    cancelOpts.check = [&]() {
        if (triggered) {
            throw mma::diag::CancelledError();
        }
    };
    try {
        (void)scanLibrary({libraryDir}, cancelOpts);
    } catch (const mma::diag::CancelledError&) {
        const double cancelMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - cancelledAt).count();
        std::cout << "CPP_CANCEL_MS=" << cancelMs << std::endl;
    }

    // UI responsiveness during background scan of the 50,000 PNGs
    QElapsedTimer tickTimer;
    tickTimer.start();
    qint64 lastTick = 0;
    qint64 maxTickGapMs = 0;
    int ticks = 0;
    std::atomic_bool done{false};
    const auto prev2 = store.items();

    std::thread bg([&]() {
        ScanOptions opts;
        opts.previous = prev2;
        (void)scanLibrary({libraryDir}, opts);
        done.store(true);
    });

    while (!done.load()) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        const qint64 now = tickTimer.elapsed();
        if (ticks > 0) {
            const qint64 gap = now - lastTick;
            if (gap > maxTickGapMs) maxTickGapMs = gap;
        }
        lastTick = now;
        ++ticks;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    bg.join();
    std::cout << "CPP_UI_RESPONSIVENESS max_tick_ms=" << maxTickGapMs << " ticks=" << ticks << std::endl;
    store.close();
}

void runSearch10kBenchmark(const QString& dbPath) {
    constexpr int kCount = 10000;
    std::vector<Item> items;
    items.reserve(kCount);
    QMap<QString, WorkMeta> metaMap;
    for (int i = 0; i < kCount; ++i) {
        Item it;
        it.uid = QStringLiteral("u%1").arg(i, 6, 10, QLatin1Char('0'));
        it.author = QStringLiteral("Author_%1").arg(i % 250);
        const bool isStar = (i % 200 == 0);  // 50 selective hits
        const bool isBroad = (i % 2 == 0);   // 5000 broad hits
        it.title = isStar ? QStringLiteral("Starlight Chronicle %1").arg(i)
                          : (isBroad ? QStringLiteral("Moonlight Volume %1").arg(i)
                                     : QStringLiteral("Ordinary Story %1").arg(i));
        it.path = QStringLiteral("C:\\Lib\\[%1] %2").arg(it.author, it.title);
        it.lang = (i % 3 == 0) ? QStringLiteral("RU") : QStringLiteral("EN");
        it.pages.resize(static_cast<std::size_t>(12 + (i % 40)));
        items.push_back(std::move(it));

        WorkMeta wm;
        wm.uid = items.back().uid;
        wm.tags = isBroad ? QStringLiteral("romance, school") : QStringLiteral("action");
        metaMap.insert(wm.uid, std::move(wm));
    }

    Store store(dbPath);
    SearchIndex idx(store);
    const auto tRebuild0 = std::chrono::steady_clock::now();
    const SearchIndexStats st = idx.rebuild(items, &metaMap);
    const double rebuildMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tRebuild0).count();

    auto benchQuery = [&](const QString& label, const QString& q) {
        SearchFilter flt;
        flt.query = q;
        const auto tLin0 = std::chrono::steady_clock::now();
        const auto linRes = filterAndSort(items, flt, &metaMap);
        const double linMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tLin0).count();

        const auto tFts0 = std::chrono::steady_clock::now();
        const auto ftsRes = idx.search(items, flt, &metaMap);
        const double ftsMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tFts0).count();

        const bool exactParity = (linRes.size() == ftsRes.items.size());
        std::cout << "CPP_SEARCH10K_" << label.toStdString()
                  << " hits=" << linRes.size()
                  << " linear_ms=" << linMs
                  << " fts5_ms=" << ftsMs
                  << " used_fts5=" << (ftsRes.usedFts5 ? 1 : 0)
                  << " parity=" << (exactParity ? 1 : 0)
                  << std::endl;
    };

    std::cout << "CPP_SEARCH10K_REBUILD ms=" << rebuildMs << " indexed=" << st.indexedCount << std::endl;
    benchQuery(QStringLiteral("SELECTIVE"), QStringLiteral("Starlight"));
    benchQuery(QStringLiteral("BROAD"), QStringLiteral("Moonlight"));
    benchQuery(QStringLiteral("RU_SYNONYM"), QStringLiteral("#романтика"));
    store.close();
}

void runCbzBenchmark(const QString& cbzPath) {
    constexpr int kPages = 100;
    {
        StoredZipWriter zw(cbzPath);
        for (int i = 1; i <= kPages; ++i) {
            const QColor c((i * 19) % 255, (i * 37) % 255, (i * 53) % 255);
            zw.addBytes(QStringLiteral("%1.png").arg(i, 3, 10, QLatin1Char('0')),
                        makePngBytes(800, 1200, c));
        }
        zw.finish();
    }

    const ScanReport rep = scanLibrary({QFileInfo(cbzPath).absolutePath()});
    if (rep.items.empty()) {
        std::cerr << "CBZ scan returned 0 items!" << std::endl;
        return;
    }
    const Item& item = rep.items.front();

    const auto tOpen0 = std::chrono::steady_clock::now();
    ReaderSession session(item, /*maxCacheBytes=*/64ULL * 1024 * 1024);
    const LoadedPageFrame first = session.loadPageSync(0, 1600);
    const double openMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tOpen0).count();

    constexpr int kFlips = 50;
    const auto tFlip0 = std::chrono::steady_clock::now();
    int loadedOk = first.ok ? 1 : 0;
    for (int i = 1; i < kFlips; ++i) {
        const LoadedPageFrame r = session.loadPageSync(i, 1600);
        if (r.ok) ++loadedOk;
    }
    const double flipTotalMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tFlip0).count();
    const double avgFlipMs = flipTotalMs / static_cast<double>(kFlips - 1);

    std::cout << "CPP_CBZ pages=" << item.pages.size()
              << " open_first_ms=" << openMs
              << " flip49_total_ms=" << flipTotalMs
              << " flip_avg_ms=" << avgFlipMs
              << " ok=" << loadedOk
              << " zip_opens=" << session.archiveOpenCount()
              << " peak_mib=" << peakWorkingSetMiB()
              << std::endl;
}

}  // namespace

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    const QStringList args = app.arguments();

    QString libraryDir;
    QString workDir;
    for (qsizetype i = 1; i < args.size(); ++i) {
        if (args[i] == QStringLiteral("--library") && i + 1 < args.size()) {
            libraryDir = args[++i];
        } else if (args[i] == QStringLiteral("--work") && i + 1 < args.size()) {
            workDir = args[++i];
        }
    }

    QTemporaryDir tmp;
    const QString base = workDir.isEmpty() ? tmp.path() : workDir;
    QDir().mkpath(base);

    if (!libraryDir.isEmpty()) {
        runScanBenchmark(libraryDir, QDir(base).filePath(QStringLiteral("cpp_scan.db")));
    }
    runSearch10kBenchmark(QDir(base).filePath(QStringLiteral("cpp_search10k.db")));
    const QString cbzDir = QDir(base).filePath(QStringLiteral("cbz_test"));
    QDir().mkpath(cbzDir);
    runCbzBenchmark(QDir(cbzDir).filePath(QStringLiteral("[Bench] Sample 100p.cbz")));
    std::cout << "CPP_FINAL_PEAK_MIB=" << peakWorkingSetMiB() << std::endl;
    return 0;
}
