#pragma once

#include "StorageTypes.h"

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
};

struct AtomicWriteOptions
{
    int maxSwapRetries = 5;
    int initialRetryDelayMs = 20;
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

// Removes abandoned deejAi temporary files matching `isOwnedTempFileName` in `dir`.
// Never deletes user files, subdirectories, symlinks, or unrelated temp files.
void cleanupAbandonedTempFiles(const std::filesystem::path &dir, std::string_view targetFileName);

// Atomically writes `content` to `targetPath`:
//   1. Creates a uniquely named temporary file in the same directory.
//   2. Writes all bytes and verifies the written byte count.
//   3. Flushes file data/metadata to durable storage and closes the handle.
//   4. Verifies the closed temporary file size matches `content.size()`.
//   5. Atomically replaces `targetPath` (MoveFileExW on Windows, rename + dir fsync on POSIX),
//      retrying briefly on transient sharing/lock errors.
// On any failure, the temporary file is removed and any existing `targetPath` is left intact.
OperationResult atomicWriteFile(const std::filesystem::path &targetPath, std::string_view content,
                                const AtomicWriteOptions &options = {});

// Reads a regular file into memory, enforcing `maxBytes` before and during reading.
ReadFileResult readFileBounded(const std::filesystem::path &path, std::uint64_t maxBytes);
} // namespace deejai::storage
