#pragma once

#include "core/json_codec.hpp"
#include "core/metadata.hpp"
#include "core/models.hpp"
#include "core/planner.hpp"
#include "core/storage.hpp"
#include "core/win_paths.hpp"

#include <QByteArray>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>

class QImage;
class QImageReader;

namespace mma::core {

/// Physical Windows object identity [st_dev, st_ino] matching Python builder.file_id().
struct FileIdentity {
    quint64 dev = 0;
    quint64 ino = 0;

    bool isValid() const noexcept { return ino != 0; }
    JsonArray toJson() const;
    static std::optional<FileIdentity> fromJson(const JsonValue& val);

    bool operator==(const FileIdentity& other) const = default;
};

using ProgressCallback = std::function<void(int, int, const QString&)>;
using CancelCheck = std::function<void()>;
using FreeSpaceProvider = std::function<qint64(const QString&)>;

/// Special UI/config value denoting "Only CBZ archive, no permanent duplicate folder" (K01).
inline constexpr const char* kArchiveModeCbzOnly = "cbz_only";

/// Return true if a sealed build plan uses "Only CBZ" mode (`archive_only: true`).
bool isPlanArchiveOnly(const JsonObject& plan) noexcept;

/// Return the primary published path on disk (`Book.cbz` for archive-only, `Book` folder otherwise).
QString planPublishedPath(const JsonObject& plan);

/// Return true if the rollback backup referenced by `plan["backup"]` exists on disk
/// (either a backup folder or a backup `.cbz`/`.zip` archive).
bool planBackupExists(const JsonObject& plan);

/// Build archive path alongside destination folder (e.g. `C:\Out\Book` + `.cbz` -> `C:\Out\Book.cbz`).
QString archivePath(const QString& dest, const QString& ext);

/// Estimate required free disk space for temporary copy + optional archive (matches builder.required_space).
qint64 requiredSpace(const JsonObject& plan);

/// Query available free bytes on the volume hosting `dirPath`.
qint64 freeDiskSpaceBytes(const QString& dirPath);

/// Return Windows object identity [dev, ino] for a non-link file or folder.
/// Throws mma::diag::AppError(..., "ValueError") on links or zero inode, or "OSError" if missing.
FileIdentity fileId(const QString& path);

/// Verify `path` is a non-link regular file and return its WinFileStat.
WinFileStat regularFile(const QString& path);

/// Decode once using the builder's format whitelist and 90 MP limit.
QImage decodeVerifiedImage(QImageReader& reader, const QString& label);

/// Fully decode image bytes/file using strict format whitelist (JPEG/PNG/BMP/WEBP/GIF) and 90 MP limit.
/// Throws mma::diag::AppError("Страница повреждена или не читается • ...", "ValueError", "builder.check_image: ...") on failure.
void checkImageBytes(const QByteArray& bytes, const QString& label);
void checkImageFile(const QString& filePath, const QString& label = {});

/// Verify cryptographic plan seal matches canonical JSON content of the plan.
void verifyPlanSeal(const JsonObject& plan);

/// Validate destination path, existing files/archives, non-image author folder, and free disk space.
/// Never modifies the filesystem. Throws mma::diag::AppError(..., "ValueError") on guardrail violations.
void checkDestination(const JsonObject& plan,
                      const std::optional<JsonObject>& oldActive = std::nullopt,
                      const FreeSpaceProvider& freeSpace = {});

/// Re-verify all input folders/archives (file lists, ComicInfo.xml, duplicate physical files,
/// sizes, SHA-256 digests, and optionally full image decoding).
void checkSources(const JsonObject& plan,
                  const ProgressCallback& progress = {},
                  const CancelCheck& check = {},
                  bool decode = false);

/// Verify an already published or staged output directory (and optional archive) against its plan.
void checkOutput(const JsonObject& plan,
                 const QString& dest,
                 const CancelCheck& check = {},
                 bool checkIdentity = true);

/// Return true if SQLite `jobs` contains an unfinished job locking `dest` (case-insensitive).
bool hasRunningJobForDestination(const Store& store, const QString& dest);

struct VerifyOptions {
    ProgressCallback progress;
    CancelCheck check;
    FreeSpaceProvider freeSpace;
    bool decode = true;
};

/// Ownership record for an entry created during staging so cancellation/error cleanup
/// removes ONLY files/folders created by this invocation.
struct CreatedEntry {
    QString path;
    FileIdentity owner;
    bool isDir = false;
};

/// Copy a regular file to a brand-new path (`CREATE_NEW`), verify streaming & on-disk SHA-256,
/// and record ownership in `created`. Copies are physically independent (never hardlinked).
void copyChecked(const QString& src,
                 const QString& target,
                 const QString& expectedDigest,
                 const CancelCheck& check,
                 std::vector<CreatedEntry>& created);

/// Remove ONLY files/directories listed in `created` whose current parent realDir and fileId
/// still match the recorded owner, in reverse creation order.
void discardTemporary(const std::vector<CreatedEntry>& created);

struct StagedCopyResult {
    QString stageDir;
    QString newDir;
    FileIdentity folderId;
    std::vector<CreatedEntry> created;
};

/// Stage all planned pages (from folders, ZIP/CBZ archives, or a backup restore folder)
/// into `<dest.parent>/.mma-<plan.id>/new`, verifying exact SHA-256 for every copy and
/// updating `plan["folder_id"]`.
/// When `externalCreated == nullptr`, any error or cancellation cleans up ONLY files created
/// by this call before rethrowing.
StagedCopyResult stagePlanPages(JsonObject& plan,
                                const ProgressCallback& progress = {},
                                const CancelCheck& check = {},
                                std::vector<CreatedEntry>* externalCreated = nullptr);

/// Pack the staged output folder `destDir` into `archivePath(destDir, plan["archive"])`
/// using lossless ZIP_STORED, verify entry order, CRC-32, and SHA-256 of every page,
/// and populate `plan["archive_id"]` and `plan["archive_hash"]`.
/// Refuses to overwrite any existing archive (`CREATE_NEW`).
void writeArchive(JsonObject& plan,
                  const QString& destDir,
                  const ProgressCallback& progress,
                  const CancelCheck& check,
                  std::vector<CreatedEntry>& created);

using PublishHook = std::function<void(const QString&)>;

struct PublishOptions {
    ProgressCallback progress;
    CancelCheck check;
    PublishHook hook;
    FreeSpaceProvider freeSpace;
};

/// Atomically rename `src` to `dst` after verifying both parents are real dirs,
/// `fileId(src) == expected`, and `dst` does not exist.
void moveObject(const QString& src, const QString& dst, const FileIdentity& expected);

/// Revert all recorded moves of a job in reverse order, verify restored active output,
/// and mark the job `'reverted'` in SQLite with a `'rollback'` event.
void revertJob(Store& store, JsonObject& job);

/// Recover any unfinished (`state NOT IN ('done','reverted')`) publication jobs found in `store`.
/// Leaves staging directories on disk for inspection and returns user-facing status messages.
/// Calling `recoverJobs` a second time after successful recovery returns an empty list.
QStringList recoverJobs(Store& store);

/// Create a sealed rollback plan pointing to the backup of `current`'s previous version.
JsonObject rollbackPlan(const Store& store, const JsonObject& current);

/// Execute copy-only verified publication/update/rollback transactionally against SQLite
/// (`jobs`, `events`, `versions`, `active`). Reverts and cleans up temporary files on any
/// `std::exception` (including `CancelledError`).
JsonObject publish(Store& store,
                   const JsonObject& snapshot,
                   const PublishOptions& options = {});

struct BackupEntry {
    QString path;
    qint64 bytes = 0;
};

/// List completed/orphaned `.mma-*` backup folders under `target` (and direct author subfolders),
/// excluding any stage directory belonging to an unfinished job in `store`.
std::vector<BackupEntry> listBackups(const QString& target, const Store* store = nullptr);

struct BackupCleanupResult {
    int removedCount = 0;
    qint64 freedBytes = 0;
};

/// Safely remove completed/orphaned `.mma-*` backup folders under `target`.
BackupCleanupResult cleanupBackups(const QString& target, const Store* store = nullptr);

/// Re-validate a sealed build plan against SQLite, destination, disk space, active output,
/// and all source pages (with full image decoding by default) before writing any output files.
/// Never mutates sources, target, or SQLite.
JsonObject revalidatePlanBeforeWrite(const Store& store,
                                     const JsonObject& snapshot,
                                     const VerifyOptions& options = {});

struct PlanOptions {
    QString archive;          ///< "" | ".cbz" | ".zip"
    bool archiveOnly = false; ///< K01: publish only the .cbz archive without leaving a permanent duplicate folder
    QString appDir;
    QString authorFolder;
    int minDigits = 4;
    bool allowRename = false;
    bool exportComicInfo = false;  ///< E12: write ComicInfo.xml into output dir & archive (off by default)
    QString fixedPlanId;      ///< Optional fixed UUID hex (empty = generate random uuid4 hex)
    CancelCheck check;
    FreeSpaceProvider freeSpace;
};

/// Build ComicInfo metadata for a compiled collection (series, title, authors, languages, chapter numbers, actual PageCount).
ComicInfo buildSeriesComicInfo(const Series& series, int actualPageCount);

/// Create a sealed dry-run build plan without writing or modifying any files in sources or target.
/// Lazily computes SHA-256 page hashes for any selected items scanned in fast (`meta:`) mode.
JsonObject makePlan(Series& series,
                    const QStringList& sources,
                    const QString& target,
                    const QString& name,
                    const PlanOptions& options = {});

}  // namespace mma::core
