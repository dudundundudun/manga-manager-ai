#include "core/ai_models.hpp"
#include "core/win_paths.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QTemporaryDir>
#include <QtTest>

using namespace mma::core;

namespace {

void writeBytes(const QString& path, const QByteArray& data) {
    const QFileInfo fi(path);
    QDir().mkpath(fi.absolutePath());
    QFile f(path);
    QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Truncate), qPrintable(path));
    QCOMPARE(f.write(data), qint64(data.size()));
    f.close();
}

}  // namespace

class TestAiModelsG01 : public QObject {
    Q_OBJECT

private slots:
    void profiles_priority_and_separate_fingerprints();
    void both_shards_required_start_from_first_and_in_cache_key();
    void non_chat_gguf_filtering_and_discover_all();
    void manual_selection_and_server_env();
};

void TestAiModelsG01::profiles_priority_and_separate_fingerprints() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString home = normalizeWinPath(tmp.path());
    ScopedModelHomeOverride homeGuard(home);

    const std::vector<std::pair<QString, QByteArray>> files = {
        {QStringLiteral(".lmstudio/models/Qwen-27B-Q4.gguf"), "GGUF qwen35 27b"},
        {QStringLiteral(".lmstudio/models/Qwen4/Qwen4-35B-A3B-Heretic-v3-UD-Q4_K_XL-00001-of-00002.gguf"),
         "GGUF qwen4exp 35b"},
        {QStringLiteral(".lmstudio/models/Qwen4/Qwen4-35B-A3B-Heretic-v3-UD-Q4_K_XL-00002-of-00002.gguf"),
         "GGUF split"},
        {QStringLiteral(".lmstudio/models/Qwen4/Qwen4-35B-A3B-AD-Q4_K_M-00001-of-00002.gguf"),
         "GGUF qwen4exp 35b"},
        {QStringLiteral(".lmstudio/models/Qwen4/Qwen4-35B-A3B-AD-Q4_K_M-00002-of-00002.gguf"),
         "GGUF split"},
        {QStringLiteral(".cache/huggingface/hub/models--test/snapshots/rev/mmproj-Gemma4-26B.gguf"),
         "GGUF gemma4 26b"},
        {QStringLiteral(".cache/huggingface/hub/models--test/snapshots/rev/Gemma4-26B.gguf"),
         "GGUF gemma4 26b"},
        {QStringLiteral(".ollama/models/.studio_links/rev/qwen2.5-7b.gguf"), "GGUF qwen2.5 7b"},
        {QStringLiteral(".unsloth/llama.cpp/build/bin/Release/llama-server.exe"), "GGUF placeholder"},
    };
    for (const auto& [rel, data] : files) {
        writeBytes(home + QLatin1Char('/') + rel, data);
    }

    QCOMPARE(QString::fromLatin1(kDefaultModelProfileKey), QStringLiteral("qwen27"));
    QCOMPARE(static_cast<int>(modelProfiles().size()), 5);
    QCOMPARE(modelProfiles().front().key, QStringLiteral("qwen27"));

    const QMap<QString, QString> paths = discoverModelPaths();
    QCOMPARE(paths.size(), 5);
    for (const auto& prof : modelProfiles()) {
        QVERIFY2(paths.contains(prof.key), qPrintable(prof.key));
    }
    QVERIFY(!QFileInfo(paths.value(QStringLiteral("gemma26"))).fileName().startsWith(QStringLiteral("mmproj")));

    QSet<QString> cacheKeys;
    for (auto it = paths.constBegin(); it != paths.constEnd(); ++it) {
        const LocalModel m{it.key(), it.value()};
        const QString token = m.identityCacheKey();
        QVERIFY(!token.isEmpty());
        cacheKeys.insert(token);
    }
    QCOMPARE(cacheKeys.size(), 5);

    // Ollama legacy resolve/fingerprint matches ollama7 LocalModel identity.
    const LocalModel ollamaModel{QStringLiteral("ollama7"), paths.value(QStringLiteral("ollama7"))};
    QCOMPARE(modelFingerprint(paths.value(QStringLiteral("ollama7"))), ollamaModel.identity());
    QVERIFY(winPathsEqual(discoverOllamaGguf(), paths.value(QStringLiteral("ollama7"))));

    // Replacing model file changes identity / cache key.
    const LocalModel qwen{QStringLiteral("qwen27"), paths.value(QStringLiteral("qwen27"))};
    const JsonValue oldId = qwen.identity();
    const QString oldCache = qwen.identityCacheKey();
    writeBytes(qwen.path, "GGUF Qwen 27B new file with changed size");
    QVERIFY(oldId != qwen.identity());
    QVERIFY(oldCache != qwen.identityCacheKey());

    // Replacing llama-server.exe changes Unsloth identity (but NOT Ollama identity).
    const JsonValue oldIdAfterWeight = qwen.identity();
    const JsonValue oldOllamaId = ollamaModel.identity();
    writeBytes(serverExe(), "updated llama-server binary payload");
    QVERIFY(oldIdAfterWeight != qwen.identity());
    QCOMPARE(oldOllamaId, ollamaModel.identity());

    // Incompatible profile (27B weights given to 7B profile) must raise ModelError.
    bool threwMismatch = false;
    try {
        (void)LocalModel{QStringLiteral("qwen7"), qwen.path}.identity();
    } catch (const ModelError&) {
        threwMismatch = true;
    }
    QVERIFY(threwMismatch);

    // UNC path and relative path must be rejected.
    bool threwUnc = false;
    try {
        (void)LocalModel{QStringLiteral("qwen27"), QStringLiteral("\\\\server\\share\\Qwen-27B.gguf")}.identity();
    } catch (const ModelError&) {
        threwUnc = true;
    }
    QVERIFY(threwUnc);
}

void TestAiModelsG01::both_shards_required_start_from_first_and_in_cache_key() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString home = normalizeWinPath(tmp.path());
    ScopedModelHomeOverride homeGuard(home);

    const QString firstRel =
        QStringLiteral(".lmstudio/models/Qwen4/Qwen4-35B-A3B-Heretic-v3-UD-Q4_K_XL-00001-of-00002.gguf");
    const QString secondRel =
        QStringLiteral(".lmstudio/models/Qwen4/Qwen4-35B-A3B-Heretic-v3-UD-Q4_K_XL-00002-of-00002.gguf");
    writeBytes(home + QLatin1Char('/') + firstRel, "GGUF qwen4exp 35b");
    writeBytes(home + QLatin1Char('/') + secondRel, "GGUF split");
    writeBytes(home + QStringLiteral("/.unsloth/llama.cpp/build/bin/Release/llama-server.exe"), "placeholder");

    const QMap<QString, QString> paths = discoverModelPaths();
    QVERIFY(paths.contains(QStringLiteral("qwen35")));
    const QString discovered = paths.value(QStringLiteral("qwen35"));
    QVERIFY(QFileInfo(discovered).fileName().contains(QStringLiteral("Heretic-v3-UD-Q4_K_XL-00001")));

    const QStringList shards = weightFiles(discovered);
    QCOMPARE(shards.size(), 2);
    const QString first = shards[0];
    const QString second = shards[1];

    // Selecting shard 2 still starts with shard 1 and produces the exact same identity/cache key!
    const LocalModel fromSecond{QStringLiteral("qwen35"), second};
    const LocalModel fromFirst{QStringLiteral("qwen35"), first};
    QVERIFY(winPathsEqual(fromSecond.firstFile(), first));
    QCOMPARE(fromSecond.identity(), fromFirst.identity());
    QCOMPARE(fromSecond.identityCacheKey(), fromFirst.identityCacheKey());

    // Replacing shard 2 changes the cache key!
    const JsonValue oldId = fromSecond.identity();
    const QString oldKey = fromSecond.identityCacheKey();
    writeBytes(second, "GGUF replaced second shard");
    QVERIFY(oldId != fromSecond.identity());
    QVERIFY(oldKey != fromSecond.identityCacheKey());

    // Corrupted split.no metadata in shard 2 (claims split.no = 0 instead of 1) must fail.
    QByteArray badSplit("GGUFsplit.no");
    badSplit.append("\x02\x00\x00\x00\x00\x00", 6);
    writeBytes(second, badSplit);
    bool threwBadSplit = false;
    try {
        (void)fromSecond.identity();
    } catch (const ModelError&) {
        threwBadSplit = true;
    }
    QVERIFY(threwBadSplit);

    // Deleting shard 2 removes qwen35 from discovery and rejects identity with "2 из 2".
    QVERIFY(QFile::remove(second));
    QVERIFY(!discoverModelPaths().contains(QStringLiteral("qwen35")));
    QString missingMsg;
    try {
        (void)fromSecond.identity();
    } catch (const ModelError& exc) {
        missingMsg = QString::fromUtf8(exc.what());
    }
    QVERIFY2(missingMsg.contains(QStringLiteral("2 из 2")), qPrintable(missingMsg));

    // Invalid shard numbering patterns must raise ModelError.
    for (const QString& badName : {QStringLiteral("a-00000-of-00002.gguf"),
                                   QStringLiteral("a-00002-of-00001.gguf"),
                                   QStringLiteral("a-00001-of-99999.gguf")}) {
        bool threw = false;
        try {
            (void)weightFiles(badName);
        } catch (const ModelError&) {
            threw = true;
        }
        QVERIFY2(threw, qPrintable(badName));
    }

    // Ollama rejects multi-shard GGUF.
    writeBytes(second, "GGUF ok");
    bool threwOllamaSplit = false;
    try {
        (void)LocalModel{QStringLiteral("ollama7"), first}.identity();
    } catch (const ModelError&) {
        threwOllamaSplit = true;
    }
    QVERIFY(threwOllamaSplit);
}

void TestAiModelsG01::non_chat_gguf_filtering_and_discover_all() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString home = normalizeWinPath(tmp.path());
    ScopedModelHomeOverride homeGuard(home);

    const QString snap = home + QStringLiteral("/.cache/huggingface/hub/models--test/snapshots/rev");
    for (const QString& fname : {QStringLiteral("Qwen3-ASR-0.6B-Q8_0.gguf"),
                                 QStringLiteral("whisper-large.gguf"),
                                 QStringLiteral("bge-embed.gguf"),
                                 QStringLiteral("bge-rerank-v2.gguf"),
                                 QStringLiteral("kokoro-tts-v1.gguf"),
                                 QStringLiteral("mmproj-model-f16.gguf"),
                                 QStringLiteral("mtp-head.gguf"),
                                 QStringLiteral("projector-clip.gguf"),
                                 QStringLiteral("Qwen3-14B-Q4.gguf")}) {
        writeBytes(snap + QLatin1Char('/') + fname, "GGUF test");
    }

    const QStringList found = modelFiles();
    QCOMPARE(found.size(), 1);
    QCOMPARE(QFileInfo(found.front()).fileName(), QStringLiteral("Qwen3-14B-Q4.gguf"));

    // Add Qwen 27B preset and check discoverAllGguf prioritizes profile presets before extra GGUFs.
    writeBytes(home + QStringLiteral("/.lmstudio/models/Qwen-27B-Q4.gguf"), "GGUF qwen 27b");
    const auto all = discoverAllGguf();
    QCOMPARE(static_cast<int>(all.size()), 2);
    QCOMPARE(all[0].profileKey, QStringLiteral("qwen27"));
    QVERIFY(all[0].label.contains(QStringLiteral("Qwen 27B")));
    QCOMPARE(all[1].profileKey, QString{});
    QCOMPARE(all[1].label, QStringLiteral("Qwen3-14B-Q4"));
}

void TestAiModelsG01::manual_selection_and_server_env() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString home = normalizeWinPath(tmp.path());
    ScopedModelHomeOverride homeGuard(home);

    const QString qwen27Path = normalizeWinPath(home + QStringLiteral("/.lmstudio/models/Qwen-27B-Q4.gguf"));
    const QString manualGemma = normalizeWinPath(home + QStringLiteral("/custom/Gemma4-26B-Manual.gguf"));
    writeBytes(qwen27Path, "GGUF qwen 27b");
    writeBytes(manualGemma, "GGUF gemma 26b");

    // Default priority is Qwen 27B.
    const LocalModel def = selectLocalModel();
    QCOMPARE(def.key, QStringLiteral("qwen27"));
    QVERIFY(winPathsEqual(def.path, qwen27Path));

    // Manual override for a chosen profile takes precedence over auto-discovery.
    QMap<QString, QString> manualPaths;
    manualPaths.insert(QStringLiteral("gemma26"), manualGemma);
    const LocalModel picked = selectLocalModel(QStringLiteral("gemma26"), manualPaths);
    QCOMPARE(picked.key, QStringLiteral("gemma26"));
    QVERIFY(winPathsEqual(picked.path, manualGemma));

    // serverEnv prepends torch/lib when present without mutating process PATH.
    const QString torchLib = normalizeWinPath(
        home + QStringLiteral("/.unsloth/studio/unsloth_studio/Lib/site-packages/torch/lib"));
    QVERIFY(QDir().mkpath(torchLib));
    const QProcessEnvironment env = serverEnv();
    QVERIFY(env.value(QStringLiteral("PATH")).startsWith(torchLib + QLatin1Char(';')));
}

QTEST_MAIN(TestAiModelsG01)
#include "test_ai_models_g01.moc"
