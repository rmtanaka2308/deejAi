#include "AtomicFile.h"

#include "Autosave.h"
#include "PathUtils.h"
#include "ProjectModel.h"

#include <chrono>
#include <limits>
#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace deejai::storage
{
namespace
{
bool isLowerHex(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
}

bool isAllLowerHex32(std::string_view hex)
{
    if (hex.size() != 32)
        return false;
    for (char c : hex)
    {
        if (!isLowerHex(c))
            return false;
    }
    return true;
}

std::string makeHexToken32()
{
    std::string token;
    token.reserve(32);
    for (char c : generateId())
    {
        if (c != '-')
            token.push_back(c);
    }
    return token;
}

std::filesystem::path makeTempPath(const std::filesystem::path &targetPath)
{
    const auto targetName = pathToUtf8(targetPath.filename());
    const auto tempName = "." + targetName + ".deejai-" + makeHexToken32() + ".tmp";
    return targetPath.parent_path() / utf8ToPath(tempName);
}

std::filesystem::path makeMediaTempPath(const std::filesystem::path &targetPath)
{
    const auto tempName = ".deejai-media-" + makeHexToken32() + ".tmp";
    return targetPath.parent_path() / utf8ToPath(tempName);
}

#if defined(_WIN32)
std::string formatWinError(DWORD err)
{
    LPWSTR buffer = nullptr;
    const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    const DWORD len = ::FormatMessageW(flags, nullptr, err, 0, reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    std::string message;
    if (len > 0 && buffer != nullptr)
    {
        const int utf8Len =
            ::WideCharToMultiByte(CP_UTF8, 0, buffer, static_cast<int>(len), nullptr, 0, nullptr, nullptr);
        if (utf8Len > 0)
        {
            message.resize(static_cast<std::size_t>(utf8Len));
            ::WideCharToMultiByte(CP_UTF8, 0, buffer, static_cast<int>(len), message.data(), utf8Len, nullptr, nullptr);
            while (!message.empty() && (message.back() == '\r' || message.back() == '\n' || message.back() == ' '))
                message.pop_back();
        }
        ::LocalFree(buffer);
    }
    if (message.empty())
        message = "Windows error " + std::to_string(err);
    else
        message += " (code " + std::to_string(err) + ")";
    return message;
}

bool isTransientWindowsLockError(DWORD err)
{
    return err == ERROR_SHARING_VIOLATION || err == ERROR_ACCESS_DENIED || err == ERROR_LOCK_VIOLATION ||
           err == ERROR_USER_MAPPED_FILE;
}
#else
std::string formatErrno(int err)
{
    return std::string(std::strerror(err)) + " (errno " + std::to_string(err) + ")";
}

bool isTransientPosixBusyError(int err)
{
    return err == EBUSY || err == EAGAIN;
}
#endif

std::optional<StorageError> refusalToReplace(const AtomicWriteOptions &options)
{
    if (options.replaceMode != ReplaceMode::ReplaceExisting || !options.confirmReplace)
        return std::nullopt;
    return options.confirmReplace();
}

OperationResult runFaultHook(const AtomicWriteOptions &options, AtomicWriteStage stage,
                             const std::filesystem::path &tempPath)
{
    if (options.faultHook)
    {
        if (auto err = options.faultHook(stage, tempPath))
            return OperationResult::failure(std::move(*err));
    }
    return OperationResult::success();
}

template <class Matcher>
void cleanupMatchingTempFiles(const std::filesystem::path &dir, std::chrono::seconds minAge, Matcher &&matches)
{
    std::error_code ec;
    const auto longDir = toNativeLongPath(dir);
    if (!std::filesystem::is_directory(longDir, ec) || ec)
        return;

    const auto now = std::filesystem::file_time_type::clock::now();
    std::filesystem::directory_iterator it(longDir, ec);
    const std::filesystem::directory_iterator end;
    for (; !ec && it != end; it.increment(ec))
    {
        const auto entryPath = it->path();
        std::error_code kindEc;
        if (classifyEntryNoFollow(entryPath, kindEc) != EntryKind::RegularFile || kindEc)
            continue;

        const auto maybeName = tryPathToUtf8(entryPath.filename());
        if (!maybeName.has_value() || !matches(*maybeName))
            continue;

        if (minAge.count() > 0)
        {
            std::error_code timeEc;
            const auto mtime = std::filesystem::last_write_time(entryPath, timeEc);
            if (timeEc)
                continue;
            if (now > mtime && std::chrono::duration_cast<std::chrono::seconds>(now - mtime) < minAge)
                continue;
            if (mtime >= now)
                continue;
        }

        // Best-effort cleanup: on Windows a file held open by an active writer
        // fails deletion with ERROR_SHARING_VIOLATION and is safely skipped.
        std::error_code removeEc;
        std::filesystem::remove(entryPath, removeEc);
    }
}

void cleanupMediaTempsRecursive(const std::filesystem::path &dir, std::chrono::seconds minAge)
{
    std::error_code ec;
    if (classifyEntryNoFollow(dir, ec) != EntryKind::Directory || ec)
        return;

    cleanupMatchingTempFiles(dir, minAge, [](std::string_view name) { return isOwnedMediaTempFileName(name); });

    const auto longDir = toNativeLongPath(dir);
    std::filesystem::directory_iterator it(longDir, ec);
    const std::filesystem::directory_iterator end;
    for (; !ec && it != end; it.increment(ec))
    {
        const auto child = dir / it->path().filename();
        std::error_code kindEc;
        if (classifyEntryNoFollow(child, kindEc) == EntryKind::Directory && !kindEc)
            cleanupMediaTempsRecursive(child, minAge);
    }
}

// Shared Stage 5 + Stage 6 atomic publish for both atomicWriteFile() and atomicCopyFile().
// Removes `tempPath` on any failure before swap succeeds.
OperationResult publishTempFileAtomically(const std::filesystem::path &tempPath,
                                          const std::filesystem::path &targetPath, const AtomicWriteOptions &options)
{
    const auto targetUtf8 = pathToUtf8(targetPath);
    const auto longTemp = toNativeLongPath(tempPath);
    const auto longTarget = toNativeLongPath(targetPath);
    const auto parentDir = targetPath.parent_path();

    auto cleanupTemp = [&]() {
        std::error_code rmEc;
        std::filesystem::remove(longTemp, rmEc);
    };

#if defined(_WIN32)
    // Why MoveFileExW(MOVEFILE_WRITE_THROUGH [| MOVEFILE_REPLACE_EXISTING]) instead of
    // JUCE File::replaceFileIn() or Win32 ReplaceFileW():
    //   1. JUCE's File::replaceFileIn (juce_File.cpp:355, juce_Files_windows.cpp:371)
    //      branches on `!newFile.exists()` (TOCTOU race) and calls ReplaceFileW().
    //   2. Per Microsoft documentation for ReplaceFileW, replacement is multi-step and
    //      can fail with ERROR_UNABLE_TO_MOVE_REPLACEMENT (1176) or
    //      ERROR_UNABLE_TO_MOVE_REPLACEMENT_2 (1177) after the original target has
    //      already been moved away, leaving no file at the target path.
    //   3. MoveFileExW in the same directory/volume performs a single NTFS metadata
    //      rename: with MOVEFILE_REPLACE_EXISTING it atomically replaces an existing
    //      target; without it (FailIfExists) it atomically fails with
    //      ERROR_ALREADY_EXISTS if a concurrent writer created the target first.
    //      MOVEFILE_WRITE_THROUGH flushes the metadata update before returning.
    if (auto hooked = runFaultHook(options, AtomicWriteStage::Swap, tempPath); !hooked)
    {
        cleanupTemp();
        return hooked;
    }

    const DWORD moveFlags = options.replaceMode == ReplaceMode::ReplaceExisting
                                ? (MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)
                                : MOVEFILE_WRITE_THROUGH;

    const int retries = options.maxSwapRetries < 0 ? 0 : options.maxSwapRetries;
    int delayMs = options.initialRetryDelayMs < 1 ? 1 : options.initialRetryDelayMs;
    DWORD lastErr = ERROR_SUCCESS;
    for (int attempt = 0; attempt <= retries; ++attempt)
    {
        const auto refusal = refusalToReplace(options);
        if (refusal && (refusal->code != StorageErrorCode::BusyOrLocked || attempt == retries))
        {
            cleanupTemp();
            return OperationResult::failure(*refusal);
        }
        if (!refusal && ::MoveFileExW(longTemp.c_str(), longTarget.c_str(), moveFlags))
        {
            if (auto hooked = runFaultHook(options, AtomicWriteStage::DirSync, tempPath); !hooked)
                return hooked;
            return OperationResult::success();
        }

        lastErr = refusal ? DWORD{ERROR_SHARING_VIOLATION} : ::GetLastError();
        if (options.replaceMode == ReplaceMode::FailIfExists &&
            (lastErr == ERROR_ALREADY_EXISTS || lastErr == ERROR_FILE_EXISTS))
        {
            cleanupTemp();
            return OperationResult::failure(
                {StorageErrorCode::TargetNotEmpty, targetUtf8, "Target file already exists and cannot be overwritten"});
        }
        if (!isTransientWindowsLockError(lastErr) || attempt == retries)
            break;

        std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
        delayMs *= 2;
    }

    cleanupTemp();
    const auto code = isTransientWindowsLockError(lastErr) ? StorageErrorCode::BusyOrLocked : StorageErrorCode::IoError;
    return OperationResult::failure(
        {code, targetUtf8, "Failed to replace target file atomically: " + formatWinError(lastErr)});
#else
    // Open the parent directory BEFORE swapping so failure to open it aborts
    // cleanly while the previous target file is still untouched.
    const int dirFd = ::open(parentDir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dirFd < 0)
    {
        const int err = errno;
        cleanupTemp();
        return OperationResult::failure(
            {StorageErrorCode::IoError, targetUtf8, "Failed to open parent directory for sync: " + formatErrno(err)});
    }

    // Stage 5: Atomic POSIX publish (never falling back to non-atomic copy).
    if (auto hooked = runFaultHook(options, AtomicWriteStage::Swap, tempPath); !hooked)
    {
        ::close(dirFd);
        cleanupTemp();
        return hooked;
    }

    const int retries = options.maxSwapRetries < 0 ? 0 : options.maxSwapRetries;
    int delayMs = options.initialRetryDelayMs < 1 ? 1 : options.initialRetryDelayMs;
    int lastErr = 0;
    bool published = false;

    if (options.replaceMode == ReplaceMode::FailIfExists)
    {
        // Atomic no-overwrite publish via link() + unlink().
        // Fallback when the filesystem does not support hard links (e.g. FAT32/exFAT):
        // on Linux use renameat2(RENAME_NOREPLACE). Without either one, fail.
        for (int attempt = 0; attempt <= retries; ++attempt)
        {
            if (::link(longTemp.c_str(), longTarget.c_str()) == 0)
            {
                ::unlink(longTemp.c_str());
                published = true;
                break;
            }
            lastErr = errno;
            if (lastErr == EEXIST)
            {
                ::close(dirFd);
                cleanupTemp();
                return OperationResult::failure({StorageErrorCode::TargetNotEmpty, targetUtf8,
                                                 "Target file already exists and cannot be overwritten"});
            }
            if (lastErr == EPERM || lastErr == EOPNOTSUPP || lastErr == ENOTSUP)
            {
#if defined(__linux__)
                if (::renameat2(AT_FDCWD, longTemp.c_str(), AT_FDCWD, longTarget.c_str(), RENAME_NOREPLACE) == 0)
                {
                    published = true;
                    break;
                }
                const int rErr = errno;
                if (rErr == EEXIST)
                {
                    ::close(dirFd);
                    cleanupTemp();
                    return OperationResult::failure({StorageErrorCode::TargetNotEmpty, targetUtf8,
                                                     "Target file already exists and cannot be overwritten"});
                }
                if (rErr != ENOSYS && rErr != EINVAL && rErr != EOPNOTSUPP)
                {
                    lastErr = rErr;
                    if (!isTransientPosixBusyError(lastErr) || attempt == retries)
                        break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
                    delayMs *= 2;
                    continue;
                }
#endif
                // Checking first and then calling rename() could overwrite a file created in between.
                break;
            }
            if (!isTransientPosixBusyError(lastErr) || attempt == retries)
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
            delayMs *= 2;
        }
    }
    else
    {
        for (int attempt = 0; attempt <= retries; ++attempt)
        {
            const auto refusal = refusalToReplace(options);
            if (refusal && (refusal->code != StorageErrorCode::BusyOrLocked || attempt == retries))
            {
                ::close(dirFd);
                cleanupTemp();
                return OperationResult::failure(*refusal);
            }
            if (!refusal && ::rename(longTemp.c_str(), longTarget.c_str()) == 0)
            {
                published = true;
                break;
            }
            lastErr = refusal ? EBUSY : errno;
            if (!isTransientPosixBusyError(lastErr) || attempt == retries)
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
            delayMs *= 2;
        }
    }

    if (!published)
    {
        ::close(dirFd);
        cleanupTemp();
        const auto code =
            isTransientPosixBusyError(lastErr) ? StorageErrorCode::BusyOrLocked : StorageErrorCode::IoError;
        return OperationResult::failure(
            {code, targetUtf8, "Failed to replace target file atomically: " + formatErrno(lastErr)});
    }

    // Stage 6: fsync parent directory. The target file is ALREADY replaced at this
    // point, so any failure here reports SwapCompletedWithoutDirSync rather than a
    // generic rollback error.
    if (auto hooked = runFaultHook(options, AtomicWriteStage::DirSync, tempPath); !hooked)
    {
        ::close(dirFd);
        return hooked;
    }

    while (::fsync(dirFd) != 0)
    {
        if (errno == EINTR)
            continue;
        // Virtual filesystems that do not support directory fsync report EINVAL/EOPNOTSUPP.
        if (errno != EINVAL && errno != EOPNOTSUPP && errno != EROFS)
        {
            const int err = errno;
            ::close(dirFd);
            return OperationResult::failure(
                {StorageErrorCode::SwapCompletedWithoutDirSync, targetUtf8,
                 "Target file replaced, but parent directory fsync failed: " + formatErrno(err)});
        }
        break;
    }
    ::close(dirFd);

    return OperationResult::success();
#endif
}
} // namespace

bool isOwnedTempFileName(std::string_view fileName, std::string_view targetFileName)
{
    if (targetFileName.empty())
        return false;
    const std::string prefix = "." + std::string(targetFileName) + ".deejai-";
    constexpr std::string_view kSuffix = ".tmp";
    constexpr std::size_t kHexLen = 32;

    if (fileName.size() != prefix.size() + kHexLen + kSuffix.size())
        return false;
    if (!fileName.starts_with(prefix) || !fileName.ends_with(kSuffix))
        return false;

    return isAllLowerHex32(fileName.substr(prefix.size(), kHexLen));
}

bool isOwnedAutosaveTempFileName(std::string_view fileName)
{
    constexpr std::string_view kMarker = ".deejai-";
    constexpr std::string_view kSuffix = ".tmp";
    constexpr std::size_t kHexLen = 32;

    if (fileName.size() <= 1 + kMarker.size() + kHexLen + kSuffix.size())
        return false;
    if (fileName.front() != '.' || !fileName.ends_with(kSuffix))
        return false;

    const std::size_t tailLen = kMarker.size() + kHexLen + kSuffix.size();
    const std::size_t markerPos = fileName.size() - tailLen;
    if (fileName.substr(markerPos, kMarker.size()) != kMarker)
        return false;

    const auto hex = fileName.substr(markerPos + kMarker.size(), kHexLen);
    if (!isAllLowerHex32(hex))
        return false;

    const auto targetName = fileName.substr(1, markerPos - 1);
    return isAutosaveFileName(targetName);
}

bool isOwnedMediaTempFileName(std::string_view fileName)
{
    constexpr std::string_view kPrefix = ".deejai-media-";
    constexpr std::string_view kSuffix = ".tmp";
    constexpr std::size_t kHexLen = 32;

    if (fileName.size() != kPrefix.size() + kHexLen + kSuffix.size())
        return false;
    if (!fileName.starts_with(kPrefix) || !fileName.ends_with(kSuffix))
        return false;
    return isAllLowerHex32(fileName.substr(kPrefix.size(), kHexLen));
}

void cleanupAbandonedTempFiles(const std::filesystem::path &dir, std::string_view targetFileName,
                               std::chrono::seconds minAge)
{
    cleanupMatchingTempFiles(
        dir, minAge, [targetFileName](std::string_view name) { return isOwnedTempFileName(name, targetFileName); });
}

void cleanupAbandonedAutosaveTempFiles(const std::filesystem::path &backupsDir, std::chrono::seconds minAge)
{
    std::error_code ec;
    if (classifyEntryNoFollow(backupsDir, ec) != EntryKind::Directory || ec)
        return;
    cleanupMatchingTempFiles(backupsDir, minAge,
                             [](std::string_view name) { return isOwnedAutosaveTempFileName(name); });
}

void cleanupAbandonedMediaTempFiles(const std::filesystem::path &dir, std::chrono::seconds minAge)
{
    cleanupMediaTempsRecursive(dir, minAge);
}

OperationResult atomicWriteFile(const std::filesystem::path &targetPath, std::string_view content,
                                const AtomicWriteOptions &options)
{
    if (targetPath.empty() || targetPath.filename().empty())
        return OperationResult::failure({StorageErrorCode::InvalidPath, {}, "Target file path is empty"});

    const auto parentDir = targetPath.parent_path();
    if (parentDir.empty())
        return OperationResult::failure(
            {StorageErrorCode::InvalidPath, pathToUtf8(targetPath), "Target file has no parent directory"});

    std::error_code dirEc;
    if (!isDirectoryLong(parentDir, dirEc) || dirEc)
        return OperationResult::failure(
            {StorageErrorCode::IoError, pathToUtf8(parentDir), "Parent directory does not exist"});

    const auto tempPath = makeTempPath(targetPath);
    const auto targetUtf8 = pathToUtf8(targetPath);
    const auto longTemp = toNativeLongPath(tempPath);
    const auto longTarget = toNativeLongPath(targetPath);

    auto cleanupTemp = [&]() {
        std::error_code rmEc;
        std::filesystem::remove(longTemp, rmEc);
    };

    // Stage 1: Create uniquely named temp file in the same directory.
    if (auto hooked = runFaultHook(options, AtomicWriteStage::Create, tempPath); !hooked)
        return hooked;

#if defined(_WIN32)
    HANDLE handle =
        ::CreateFileW(longTemp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
    {
        const DWORD err = ::GetLastError();
        return OperationResult::failure(
            {StorageErrorCode::IoError, targetUtf8, "Failed to create temporary file: " + formatWinError(err)});
    }

    auto closeAndCleanup = [&]() {
        if (handle != INVALID_HANDLE_VALUE)
        {
            ::CloseHandle(handle);
            handle = INVALID_HANDLE_VALUE;
        }
        cleanupTemp();
    };

    // Stage 2: Write all bytes.
    if (auto hooked = runFaultHook(options, AtomicWriteStage::Write, tempPath); !hooked)
    {
        closeAndCleanup();
        return hooked;
    }

    const char *cursor = content.data();
    std::size_t remaining = content.size();
    constexpr DWORD kMaxChunk = 16U * 1024U * 1024U;
    while (remaining > 0)
    {
        const DWORD toWrite = remaining > kMaxChunk ? kMaxChunk : static_cast<DWORD>(remaining);
        DWORD written = 0;
        if (!::WriteFile(handle, cursor, toWrite, &written, nullptr) || written == 0)
        {
            const DWORD err = ::GetLastError();
            closeAndCleanup();
            return OperationResult::failure(
                {StorageErrorCode::IoError, targetUtf8, "Failed to write temporary file: " + formatWinError(err)});
        }
        cursor += written;
        remaining -= written;
    }

    // Stage 3: Flush file data and metadata to disk, then close handle.
    if (auto hooked = runFaultHook(options, AtomicWriteStage::Sync, tempPath); !hooked)
    {
        closeAndCleanup();
        return hooked;
    }

    if (!::FlushFileBuffers(handle))
    {
        const DWORD err = ::GetLastError();
        closeAndCleanup();
        return OperationResult::failure(
            {StorageErrorCode::IoError, targetUtf8, "Failed to flush temporary file to disk: " + formatWinError(err)});
    }

    const BOOL closed = ::CloseHandle(handle);
    handle = INVALID_HANDLE_VALUE;
    if (!closed)
    {
        const DWORD err = ::GetLastError();
        cleanupTemp();
        return OperationResult::failure(
            {StorageErrorCode::IoError, targetUtf8, "Failed to close temporary file: " + formatWinError(err)});
    }

    // Stage 4: Verify temp file size on disk before swapping.
    if (auto hooked = runFaultHook(options, AtomicWriteStage::Verify, tempPath); !hooked)
    {
        cleanupTemp();
        return hooked;
    }

    WIN32_FILE_ATTRIBUTE_DATA attrs{};
    if (!::GetFileAttributesExW(longTemp.c_str(), GetFileExInfoStandard, &attrs))
    {
        const DWORD err = ::GetLastError();
        cleanupTemp();
        return OperationResult::failure(
            {StorageErrorCode::IoError, targetUtf8, "Failed to verify temporary file: " + formatWinError(err)});
    }
    const std::uint64_t onDiskSize =
        (static_cast<std::uint64_t>(attrs.nFileSizeHigh) << 32U) | static_cast<std::uint64_t>(attrs.nFileSizeLow);
    if (onDiskSize != content.size())
    {
        cleanupTemp();
        return OperationResult::failure(
            {StorageErrorCode::IoError, targetUtf8, "Temporary file size mismatch before atomic replace"});
    }

    return publishTempFileAtomically(tempPath, targetPath, options);
#else
    int fd = ::open(longTemp.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0666);
    if (fd < 0)
    {
        const int err = errno;
        return OperationResult::failure(
            {StorageErrorCode::IoError, targetUtf8, "Failed to create temporary file: " + formatErrno(err)});
    }

    auto closeAndCleanup = [&]() {
        if (fd >= 0)
        {
            ::close(fd);
            fd = -1;
        }
        cleanupTemp();
    };

    // Stage 2: Write all bytes.
    if (auto hooked = runFaultHook(options, AtomicWriteStage::Write, tempPath); !hooked)
    {
        closeAndCleanup();
        return hooked;
    }

    const char *cursor = content.data();
    std::size_t remaining = content.size();
    while (remaining > 0)
    {
        const ssize_t written = ::write(fd, cursor, remaining);
        if (written < 0)
        {
            if (errno == EINTR)
                continue;
            const int err = errno;
            closeAndCleanup();
            return OperationResult::failure(
                {StorageErrorCode::IoError, targetUtf8, "Failed to write temporary file: " + formatErrno(err)});
        }
        if (written == 0)
        {
            closeAndCleanup();
            return OperationResult::failure(
                {StorageErrorCode::IoError, targetUtf8, "Short write while saving temporary file"});
        }
        cursor += written;
        remaining -= static_cast<std::size_t>(written);
    }

    // Stage 3: fsync temporary file and check close() for delayed errors.
    if (auto hooked = runFaultHook(options, AtomicWriteStage::Sync, tempPath); !hooked)
    {
        closeAndCleanup();
        return hooked;
    }

    while (::fsync(fd) != 0)
    {
        if (errno == EINTR)
            continue;
        const int err = errno;
        closeAndCleanup();
        return OperationResult::failure(
            {StorageErrorCode::IoError, targetUtf8, "Failed to fsync temporary file: " + formatErrno(err)});
    }

    const int closeRc = ::close(fd);
    fd = -1;
    if (closeRc != 0)
    {
        const int err = errno;
        cleanupTemp();
        return OperationResult::failure(
            {StorageErrorCode::IoError, targetUtf8, "Failed to close temporary file: " + formatErrno(err)});
    }

    // Stage 4: Verify temp file size before publishing.
    if (auto hooked = runFaultHook(options, AtomicWriteStage::Verify, tempPath); !hooked)
    {
        cleanupTemp();
        return hooked;
    }

    struct stat st
    {
    };
    if (::stat(longTemp.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
    {
        const int err = errno;
        cleanupTemp();
        return OperationResult::failure(
            {StorageErrorCode::IoError, targetUtf8, "Failed to verify temporary file: " + formatErrno(err)});
    }
    if (static_cast<std::uint64_t>(st.st_size) != content.size())
    {
        cleanupTemp();
        return OperationResult::failure(
            {StorageErrorCode::IoError, targetUtf8, "Temporary file size mismatch before atomic replace"});
    }

    return publishTempFileAtomically(tempPath, targetPath, options);
#endif
}

OperationResult atomicCopyFile(const std::filesystem::path &sourcePath, const std::filesystem::path &targetPath,
                               const AtomicWriteOptions &options)
{
    if (sourcePath.empty())
        return OperationResult::failure({StorageErrorCode::InvalidPath, {}, "Source file path is empty"});
    if (targetPath.empty() || targetPath.filename().empty())
        return OperationResult::failure({StorageErrorCode::InvalidPath, {}, "Target file path is empty"});

    const auto parentDir = targetPath.parent_path();
    if (parentDir.empty())
        return OperationResult::failure(
            {StorageErrorCode::InvalidPath, pathToUtf8(targetPath), "Target file has no parent directory"});

    std::error_code dirEc;
    if (!isDirectoryLong(parentDir, dirEc) || dirEc)
        return OperationResult::failure(
            {StorageErrorCode::IoError, pathToUtf8(parentDir), "Parent directory does not exist"});

    const auto tempPath = makeMediaTempPath(targetPath);
    const auto sourceUtf8 = pathToUtf8(sourcePath);
    const auto targetUtf8 = pathToUtf8(targetPath);
    const auto longSource = toNativeLongPath(sourcePath);
    const auto longTemp = toNativeLongPath(tempPath);

    auto cleanupTemp = [&]() {
        std::error_code rmEc;
        std::filesystem::remove(longTemp, rmEc);
    };

    // Stage 1: Create uniquely named media temp file in the same directory.
    if (auto hooked = runFaultHook(options, AtomicWriteStage::Create, tempPath); !hooked)
        return hooked;

#if defined(_WIN32)
    HANDLE srcHandle =
        ::CreateFileW(longSource.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                      OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (srcHandle == INVALID_HANDLE_VALUE)
    {
        const DWORD err = ::GetLastError();
        const auto code = isTransientWindowsLockError(err) ? StorageErrorCode::BusyOrLocked : StorageErrorCode::IoError;
        return OperationResult::failure({code, sourceUtf8, "Failed to open source file: " + formatWinError(err)});
    }

    BY_HANDLE_FILE_INFORMATION srcInfo{};
    if (!::GetFileInformationByHandle(srcHandle, &srcInfo) ||
        (srcInfo.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
    {
        ::CloseHandle(srcHandle);
        return OperationResult::failure(
            {StorageErrorCode::IoError, sourceUtf8, "Source path is not a readable regular file"});
    }

    HANDLE dstHandle =
        ::CreateFileW(longTemp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (dstHandle == INVALID_HANDLE_VALUE)
    {
        const DWORD err = ::GetLastError();
        ::CloseHandle(srcHandle);
        return OperationResult::failure(
            {StorageErrorCode::IoError, targetUtf8, "Failed to create temporary media file: " + formatWinError(err)});
    }

    auto closeAndCleanup = [&]() {
        if (srcHandle != INVALID_HANDLE_VALUE)
        {
            ::CloseHandle(srcHandle);
            srcHandle = INVALID_HANDLE_VALUE;
        }
        if (dstHandle != INVALID_HANDLE_VALUE)
        {
            ::CloseHandle(dstHandle);
            dstHandle = INVALID_HANDLE_VALUE;
        }
        cleanupTemp();
    };

    // Stage 2: Stream all bytes from source to temporary file.
    if (auto hooked = runFaultHook(options, AtomicWriteStage::Write, tempPath); !hooked)
    {
        closeAndCleanup();
        return hooked;
    }

    std::vector<char> buffer(256U * 1024U);
    std::uint64_t totalCopied = 0;
    for (;;)
    {
        DWORD bytesRead = 0;
        if (!::ReadFile(srcHandle, buffer.data(), static_cast<DWORD>(buffer.size()), &bytesRead, nullptr))
        {
            const DWORD err = ::GetLastError();
            closeAndCleanup();
            return OperationResult::failure(
                {StorageErrorCode::IoError, sourceUtf8, "Failed to read source media file: " + formatWinError(err)});
        }
        if (bytesRead == 0)
            break;

        const char *cursor = buffer.data();
        DWORD remaining = bytesRead;
        while (remaining > 0)
        {
            DWORD written = 0;
            if (!::WriteFile(dstHandle, cursor, remaining, &written, nullptr) || written == 0)
            {
                const DWORD err = ::GetLastError();
                closeAndCleanup();
                return OperationResult::failure({StorageErrorCode::IoError, targetUtf8,
                                                 "Failed to write temporary media file: " + formatWinError(err)});
            }
            cursor += written;
            remaining -= written;
            totalCopied += written;
        }
    }

    ::CloseHandle(srcHandle);
    srcHandle = INVALID_HANDLE_VALUE;

    // Stage 3: Flush file data and metadata to disk, then close handle.
    if (auto hooked = runFaultHook(options, AtomicWriteStage::Sync, tempPath); !hooked)
    {
        closeAndCleanup();
        return hooked;
    }

    if (!::FlushFileBuffers(dstHandle))
    {
        const DWORD err = ::GetLastError();
        closeAndCleanup();
        return OperationResult::failure(
            {StorageErrorCode::IoError, targetUtf8, "Failed to flush temporary media file: " + formatWinError(err)});
    }

    const BOOL closed = ::CloseHandle(dstHandle);
    dstHandle = INVALID_HANDLE_VALUE;
    if (!closed)
    {
        const DWORD err = ::GetLastError();
        cleanupTemp();
        return OperationResult::failure(
            {StorageErrorCode::IoError, targetUtf8, "Failed to close temporary media file: " + formatWinError(err)});
    }

    // Stage 4: Verify temp file size on disk before publishing.
    if (auto hooked = runFaultHook(options, AtomicWriteStage::Verify, tempPath); !hooked)
    {
        cleanupTemp();
        return hooked;
    }

    WIN32_FILE_ATTRIBUTE_DATA attrs{};
    if (!::GetFileAttributesExW(longTemp.c_str(), GetFileExInfoStandard, &attrs))
    {
        const DWORD err = ::GetLastError();
        cleanupTemp();
        return OperationResult::failure(
            {StorageErrorCode::IoError, targetUtf8, "Failed to verify temporary media file: " + formatWinError(err)});
    }
    const std::uint64_t onDiskSize =
        (static_cast<std::uint64_t>(attrs.nFileSizeHigh) << 32U) | static_cast<std::uint64_t>(attrs.nFileSizeLow);
    if (onDiskSize != totalCopied)
    {
        cleanupTemp();
        return OperationResult::failure(
            {StorageErrorCode::IoError, targetUtf8, "Temporary media file size mismatch before atomic publish"});
    }

    return publishTempFileAtomically(tempPath, targetPath, options);
#else
    int srcFd = ::open(longSource.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (srcFd < 0)
    {
        const int err = errno;
        return OperationResult::failure(
            {StorageErrorCode::IoError, sourceUtf8, "Failed to open source file: " + formatErrno(err)});
    }

    struct stat srcSt
    {
    };
    if (::fstat(srcFd, &srcSt) != 0 || !S_ISREG(srcSt.st_mode))
    {
        ::close(srcFd);
        return OperationResult::failure(
            {StorageErrorCode::IoError, sourceUtf8, "Source path is not a readable regular file"});
    }

    int dstFd = ::open(longTemp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
    if (dstFd < 0)
    {
        const int err = errno;
        ::close(srcFd);
        return OperationResult::failure(
            {StorageErrorCode::IoError, targetUtf8, "Failed to create temporary media file: " + formatErrno(err)});
    }

    auto closeAndCleanup = [&]() {
        if (srcFd >= 0)
        {
            ::close(srcFd);
            srcFd = -1;
        }
        if (dstFd >= 0)
        {
            ::close(dstFd);
            dstFd = -1;
        }
        cleanupTemp();
    };

    // Stage 2: Stream all bytes from source to temporary file.
    if (auto hooked = runFaultHook(options, AtomicWriteStage::Write, tempPath); !hooked)
    {
        closeAndCleanup();
        return hooked;
    }

    std::vector<char> buffer(256U * 1024U);
    std::uint64_t totalCopied = 0;
    for (;;)
    {
        const ssize_t bytesRead = ::read(srcFd, buffer.data(), buffer.size());
        if (bytesRead < 0)
        {
            if (errno == EINTR)
                continue;
            const int err = errno;
            closeAndCleanup();
            return OperationResult::failure(
                {StorageErrorCode::IoError, sourceUtf8, "Failed to read source media file: " + formatErrno(err)});
        }
        if (bytesRead == 0)
            break;

        const char *cursor = buffer.data();
        std::size_t remaining = static_cast<std::size_t>(bytesRead);
        while (remaining > 0)
        {
            const ssize_t written = ::write(dstFd, cursor, remaining);
            if (written < 0)
            {
                if (errno == EINTR)
                    continue;
                const int err = errno;
                closeAndCleanup();
                return OperationResult::failure({StorageErrorCode::IoError, targetUtf8,
                                                 "Failed to write temporary media file: " + formatErrno(err)});
            }
            if (written == 0)
            {
                closeAndCleanup();
                return OperationResult::failure(
                    {StorageErrorCode::IoError, targetUtf8, "Short write while copying temporary media file"});
            }
            cursor += written;
            remaining -= static_cast<std::size_t>(written);
            totalCopied += static_cast<std::uint64_t>(written);
        }
    }

    ::close(srcFd);
    srcFd = -1;

    // Stage 3: fsync temporary file and check close() for delayed errors.
    if (auto hooked = runFaultHook(options, AtomicWriteStage::Sync, tempPath); !hooked)
    {
        closeAndCleanup();
        return hooked;
    }

    while (::fsync(dstFd) != 0)
    {
        if (errno == EINTR)
            continue;
        const int err = errno;
        closeAndCleanup();
        return OperationResult::failure(
            {StorageErrorCode::IoError, targetUtf8, "Failed to fsync temporary media file: " + formatErrno(err)});
    }

    const int closeRc = ::close(dstFd);
    dstFd = -1;
    if (closeRc != 0)
    {
        const int err = errno;
        cleanupTemp();
        return OperationResult::failure(
            {StorageErrorCode::IoError, targetUtf8, "Failed to close temporary media file: " + formatErrno(err)});
    }

    // Stage 4: Verify temp file size before publishing.
    if (auto hooked = runFaultHook(options, AtomicWriteStage::Verify, tempPath); !hooked)
    {
        cleanupTemp();
        return hooked;
    }

    struct stat dstSt
    {
    };
    if (::stat(longTemp.c_str(), &dstSt) != 0 || !S_ISREG(dstSt.st_mode))
    {
        const int err = errno;
        cleanupTemp();
        return OperationResult::failure(
            {StorageErrorCode::IoError, targetUtf8, "Failed to verify temporary media file: " + formatErrno(err)});
    }
    if (static_cast<std::uint64_t>(dstSt.st_size) != totalCopied)
    {
        cleanupTemp();
        return OperationResult::failure(
            {StorageErrorCode::IoError, targetUtf8, "Temporary media file size mismatch before atomic publish"});
    }

    return publishTempFileAtomically(tempPath, targetPath, options);
#endif
}

ReadFileResult readFileBounded(const std::filesystem::path &path, std::uint64_t maxBytes)
{
    const auto pathUtf8 = pathToUtf8(path);
    if (path.empty())
        return {false, {}, StorageError{StorageErrorCode::InvalidPath, {}, "File path is empty"}};

    const auto longPath = toNativeLongPath(path);

#if defined(_WIN32)
    HANDLE handle =
        ::CreateFileW(longPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
    {
        const DWORD err = ::GetLastError();
        const auto code = isTransientWindowsLockError(err) ? StorageErrorCode::BusyOrLocked : StorageErrorCode::IoError;
        return {false, {}, StorageError{code, pathUtf8, "Failed to open file: " + formatWinError(err)}};
    }

    BY_HANDLE_FILE_INFORMATION info{};
    if (!::GetFileInformationByHandle(handle, &info))
    {
        const DWORD err = ::GetLastError();
        ::CloseHandle(handle);
        return {false,
                {},
                StorageError{StorageErrorCode::IoError, pathUtf8, "Failed to stat file: " + formatWinError(err)}};
    }
    if ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
    {
        ::CloseHandle(handle);
        return {
            false, {}, StorageError{StorageErrorCode::IoError, pathUtf8, "Expected a regular file, got a directory"}};
    }

    const std::uint64_t reportedSize =
        (static_cast<std::uint64_t>(info.nFileSizeHigh) << 32U) | static_cast<std::uint64_t>(info.nFileSizeLow);
    if (reportedSize > maxBytes)
    {
        ::CloseHandle(handle);
        return {false, {}, StorageError{StorageErrorCode::FileTooLarge, pathUtf8, "File exceeds maximum allowed size"}};
    }

    std::string content;
    content.reserve(static_cast<std::size_t>(reportedSize));
    char chunk[65536];
    for (;;)
    {
        DWORD bytesRead = 0;
        if (!::ReadFile(handle, chunk, sizeof(chunk), &bytesRead, nullptr))
        {
            const DWORD err = ::GetLastError();
            ::CloseHandle(handle);
            return {false,
                    {},
                    StorageError{StorageErrorCode::IoError, pathUtf8, "Failed to read file: " + formatWinError(err)}};
        }
        if (bytesRead == 0)
            break;
        if (content.size() + bytesRead > maxBytes)
        {
            ::CloseHandle(handle);
            return {
                false, {}, StorageError{StorageErrorCode::FileTooLarge, pathUtf8, "File exceeds maximum allowed size"}};
        }
        content.append(chunk, bytesRead);
    }

    ::CloseHandle(handle);
    return {true, std::move(content), std::nullopt};
#else
    const int fd = ::open(longPath.c_str(), O_RDONLY | O_NONBLOCK); // Opening a named pipe would wait for a writer.
    if (fd < 0)
    {
        const int err = errno;
        return {
            false, {}, StorageError{StorageErrorCode::IoError, pathUtf8, "Failed to open file: " + formatErrno(err)}};
    }

    struct stat st
    {
    };
    if (::fstat(fd, &st) != 0)
    {
        const int err = errno;
        ::close(fd);
        return {
            false, {}, StorageError{StorageErrorCode::IoError, pathUtf8, "Failed to stat file: " + formatErrno(err)}};
    }
    if (!S_ISREG(st.st_mode))
    {
        ::close(fd);
        return {false, {}, StorageError{StorageErrorCode::IoError, pathUtf8, "Expected a regular file"}};
    }
    if (st.st_size < 0 || static_cast<std::uint64_t>(st.st_size) > maxBytes)
    {
        ::close(fd);
        return {false, {}, StorageError{StorageErrorCode::FileTooLarge, pathUtf8, "File exceeds maximum allowed size"}};
    }

    std::string content;
    content.reserve(static_cast<std::size_t>(st.st_size));
    char chunk[65536];
    for (;;)
    {
        const ssize_t bytesRead = ::read(fd, chunk, sizeof(chunk));
        if (bytesRead < 0)
        {
            if (errno == EINTR)
                continue;
            const int err = errno;
            ::close(fd);
            return {false,
                    {},
                    StorageError{StorageErrorCode::IoError, pathUtf8, "Failed to read file: " + formatErrno(err)}};
        }
        if (bytesRead == 0)
            break;
        if (content.size() + static_cast<std::size_t>(bytesRead) > maxBytes)
        {
            ::close(fd);
            return {
                false, {}, StorageError{StorageErrorCode::FileTooLarge, pathUtf8, "File exceeds maximum allowed size"}};
        }
        content.append(chunk, static_cast<std::size_t>(bytesRead));
    }

    ::close(fd);
    return {true, std::move(content), std::nullopt};
#endif
}
} // namespace deejai::storage
