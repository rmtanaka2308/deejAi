#pragma once

#include "StorageTypes.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace deejai::storage
{
enum class AtomicWriteStage
{
    Create,
    Write,
    Sync,
    Verify,
    Swap,
    DirSync,
};

enum class ReplaceMode
{
    // Atomically replaces an existing target file (used for normal saves).
    ReplaceExisting,
    // Atomically publishes only if target does not already exist; fails with
    // StorageErrorCode::TargetNotEmpty without overwriting if target appeared
    // concurrently (used for createProject and saveProjectAs).
    FailIfExists,
};

struct AtomicWriteOptions
{
    int maxSwapRetries = 5;
    int initialRetryDelayMs = 20;
    ReplaceMode replaceMode = ReplaceMode::ReplaceExisting;
    // With ReplaceExisting, called right before each attempt to replace the target. Returning an error keeps the
    // target; BusyOrLocked is tried again like a busy target.
    std::function<std::optional<StorageError>()> confirmReplace;
    // Test hook invoked immediately before each stage executes. Returning an error
    // aborts the write at that stage so callers can verify rollback/atomicity.
    std::function<std::optional<StorageError>(AtomicWriteStage, const std::filesystem::path &tempPath)> faultHook;
};

struct ReadFileResult
{
    bool ok = false;
    std::string content;
    std::optional<StorageError> error;

    explicit operator bool() const noexcept
    {
        return ok;
    }
};

// Returns true iff `fileName` matches the exact temporary filename pattern created
// by atomicWriteFile() for `targetFileName`:
//   .<targetFileName>.deejai-<32 lowercase hex>.tmp
bool isOwnedTempFileName(std::string_view fileName, std::string_view targetFileName);

// Returns true iff `fileName` matches the temporary filename pattern for ANY
// valid autosave filename:
//   .autosave-YYYYMMDD-HHMMSS-mmm.json.deejai-<32 lowercase hex>.tmp
bool isOwnedAutosaveTempFileName(std::string_view fileName);

// Returns true iff `fileName` matches the temporary filename pattern used when
// copying media files atomically:
//   .deejai-media-<32 lowercase hex>.tmp
bool isOwnedMediaTempFileName(std::string_view fileName);

// Removes abandoned deejAi temporary files matching `isOwnedTempFileName` in `dir`
// whose age is at least `minAge` (preventing deletion of another writer's active
// temp file during the Swap stage). Never deletes user files, dirs, or symlinks.
void cleanupAbandonedTempFiles(const std::filesystem::path &dir, std::string_view targetFileName,
                               std::chrono::seconds minAge = kDefaultTempCleanupMinAge);

// Same as cleanupAbandonedTempFiles(), matching any abandoned autosave temp file
// in `backupsDir`. Refuses to follow `backupsDir` if it is a symlink or junction.
void cleanupAbandonedAutosaveTempFiles(const std::filesystem::path &backupsDir,
                                       std::chrono::seconds minAge = kDefaultTempCleanupMinAge);

// Removes abandoned deejAi media temporary files matching
// `isOwnedMediaTempFileName` in `dir` whose age is at least `minAge`.
// Never deletes user files, dirs, or symlinks. Refuses to follow `dir` if it
// is a symlink or junction.
void cleanupAbandonedMediaTempFiles(const std::filesystem::path &dir,
                                    std::chrono::seconds minAge = kDefaultTempCleanupMinAge);

// Atomically writes `content` to `targetPath`:
//   1. Creates a uniquely named temporary file in the same directory.
//   2. Writes all bytes and verifies the written byte count.
//   3. Flushes file data/metadata to durable storage and closes the handle.
//   4. Verifies the closed temporary file size matches `content.size()`.
//   5. Atomically publishes `targetPath`:
//      - ReplaceExisting: MoveFileExW(REPLACE_EXISTING | WRITE_THROUGH) on Windows;
//        rename() + parent dir fsync on POSIX (dir fd opened before rename).
//      - FailIfExists: MoveFileExW(WRITE_THROUGH) without REPLACE_EXISTING on Windows;
//        link() + unlink(), or renameat2(RENAME_NOREPLACE), or failure if the FS has neither,
//        + parent dir fsync on POSIX.
// On any failure before swap, the temporary file is removed and any existing
// `targetPath` is left intact. If POSIX parent directory fsync fails *after*
// swap has already succeeded, returns StorageErrorCode::SwapCompletedWithoutDirSync
// so callers can distinguish "not swapped" from "swapped without dir fsync".
OperationResult atomicWriteFile(const std::filesystem::path &targetPath, std::string_view content,
                                const AtomicWriteOptions &options = {});

// Atomically copies `sourcePath` to `targetPath` via `.deejai-media-<32 hex>.tmp`
// in `targetPath.parent_path()`, flushing and verifying the temporary file before
// publishing it with the same retry and replace-mode semantics as atomicWriteFile().
// On any failure before swap, removes the temporary file and never leaves a
// truncated file at `targetPath`.
OperationResult atomicCopyFile(const std::filesystem::path &sourcePath, const std::filesystem::path &targetPath,
                               const AtomicWriteOptions &options = {});

// Reads a regular file into memory, enforcing `maxBytes` before and during reading.
ReadFileResult readFileBounded(const std::filesystem::path &path, std::uint64_t maxBytes);
} // namespace deejai::storage
