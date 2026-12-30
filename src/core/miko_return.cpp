#include "core/miko_return.hpp"
#include "core/builder.hpp"
#include "core/diagnostics.hpp"
#include "core/scanner.hpp"

#include <QDir>
#include <QTemporaryDir>

namespace mma::core {
namespace {
using Check = std::function<void()>;

void requireMatch(bool ok) {
    if (!ok) throw diag::AppError("Не совпадает папка, язык, состав или состояние страниц Miko. Проверьте главу в редакторе.");
}

bool samePath(const JsonValue& value, const QString& expected) {
    const auto raw = QDir::fromNativeSeparators(stripWinExtendedPrefix(value.toString()));
    return isAbsoluteWinPath(raw) && !raw.split('/').contains("..") && !raw.contains(QChar::Null) &&
           winPathsEqual(raw, expected);
}

void checkNames(const QString& dir, const QStringList& expected, bool strict) {
    QStringList actual;
    for (const auto& file : enumerateDirectory(realDir(dir))) {
        if (!strict && !isPageFile(file.name)) continue;
        requireMatch(file.isRegularFile() && !file.isLink());
        actual.append(file.name);
    }
    actual.sort();
    requireMatch(actual == expected);
}

// Snapshot the verified output. Edits made during a future Miko session must
// not silently replace pages in an already readable edition.
Item saveEdition(const Item& original, const MikoCopy& copy, const QString& lang, const QString& uid,
                 const QString& output, const Check& check) {
    checkNames(output, copy.filenames, false);
    JsonArray hashes;
    qint64 remaining = 4LL << 30;
    for (const auto& name : copy.filenames) {
        const auto file = winJoinPath(output, name);
        const auto st = regularFile(file);
        requireMatch(st.linkCount == 1 && st.size > 0 && st.size <= (256LL << 20) && st.size <= remaining);
        remaining -= st.size;
        hashes.emplace_back(hashFile(file, check));
    }
    const auto parent = realDir(winParentPath(copy.folder));
    const auto dir = winJoinPath(parent, "verified-" + identifier({copy.revision, lang, hashes}));
    if (!tryLstatWin(dir)) {
        QTemporaryDir stage(QDir(parent).filePath(".translated-XXXXXX"));
        if (!stage.isValid()) throw diag::AppError("Не удалось создать копию перевода.");
        const auto temp = realDir(stage.path());
        std::vector<CreatedEntry> created;
        std::size_t index = 0;
        for (const auto& name : copy.filenames) {
            const auto dest = winJoinPath(temp, name);
            copyChecked(winJoinPath(output, name), dest, hashes.at(index++).toString(), check, created);
            checkImageFile(dest, name);
        }
        if (check) check();
        moveObject(temp, dir, fileId(temp));
        stage.setAutoRemove(false);
    }

    checkNames(dir, copy.filenames, true);
    Item result = original;
    result.uid = uid;
    result.root = parent;
    result.path = dir;
    result.isArchive = false;
    result.pages.clear();
    result.lang = lang.toUpper();
    result.translator = "Miko";
    result.xml = {{"miko_original", original.uid}, {"miko_revision", copy.revision}};
    std::size_t index = 0;
    for (const auto& name : copy.filenames) {
        const auto path = winJoinPath(dir, name);
        const auto st = regularFile(path);
        const auto hash = hashes.at(index++).toString();
        requireMatch(st.linkCount == 1 && hashFile(path, check) == hash);
        result.pages.push_back({name, st.size, st.mtimeNs, st.dev, st.ino, hash});
    }
    result.digest = computeItemDigest(result.pages);
    result.warnings = pageWarnings(result.pages);
    return result;
}
}  // namespace

MikoReturn inspectMiko(Store& store, const Item& original, const MikoCopy& copy, const MikoServer& server,
                       const QString& lang, const Check& check) {
    requireMatch(lang == "ru" || lang == "en" || lang == "romaji");
    verifyMikoCopy(original, copy, check);
    const auto output = copy.folder + "_" + lang.toUpper();
    if (tryLstatWin(output)) realDir(output);
    const JsonObject request{{"folder_path", copy.folder}, {"target_lang", lang}, {"summary_only", true}};
    const auto info = mikoRequest(server, "/folder_inspect", request, check).asObject();
    const auto pages = info.value(u"pages").asArray();
    MikoReturn result;
    result.total = int(copy.filenames.size());
    requireMatch(info.value(u"status").toString() == "ok" && samePath(info.value(u"source_dir"), copy.folder) &&
                 samePath(info.value(u"output_dir"), output) && info.value(u"target_lang").toString() == lang &&
                 info.value(u"total_pages").toInt64(-1) == result.total && int(pages.size()) == result.total &&
                 (!info.contains(u"uid") || info.value(u"uid").toString() == copy.uid) &&
                 (!info.contains(u"revision") || info.value(u"revision").toString() == copy.revision));
    for (int i = 0; i < result.total; ++i) {
        if (check) check();
        const auto& row = pages.at(std::size_t(i)).asObject();
        const auto& name = copy.filenames.at(i);
        requireMatch(row.value(u"index").toInt64(-1) == i + 1 && row.value(u"filename").toString() == name &&
                     row.value(u"rel_path").toString() == name &&
                     samePath(row.value(u"source_path"), winJoinPath(copy.folder, name)) &&
                     samePath(row.value(u"dest_path"), winJoinPath(output, name)) &&
                     row.value(u"is_translated").isBool() && row.value(u"dest_exists").isBool());
        if (!row.value(u"is_translated").toBool()) continue;
        requireMatch(row.value(u"dest_exists").toBool() && !row.value(u"source_changed").toBool(true) &&
                     !row.value(u"unverified").toBool(true) &&
                     (!row.contains(u"missing_blocks") || row.value(u"missing_blocks").toInt64(-1) == 0));
        realDir(output);
        const auto st = regularFile(winJoinPath(output, name));
        requireMatch(st.linkCount == 1 && st.size > 0);
        ++result.ready;
    }
    requireMatch(info.value(u"translated_pages").toInt64(-1) == result.ready &&
                 info.value(u"remaining_pages").toInt64(-1) == result.total - result.ready);

    const auto uid = identifier({"miko-edition", original.uid, lang}).left(32);
    if (result.ready == result.total) {
        auto edition = saveEdition(original, copy, lang, uid, output, check);
        verifyMikoCopy(original, copy, check);
        store.updateItemSnapshot(edition);
        result.edition = std::move(edition);
    } else {
        // Withdraw only the index entry. Preserve reader state, user decisions,
        // graph links and every file until the edition is checked again.
        QSqlQuery withdraw(store.database());
        withdraw.prepare("DELETE FROM copies WHERE uid=? AND json_extract(snapshot,'$.xml.miko_original')=?");
        withdraw.addBindValue(uid);
        withdraw.addBindValue(original.uid);
        if (!withdraw.exec()) throw diag::AppError("Не удалось обновить список переводов.");
    }
    return result;
}
}  // namespace mma::core
