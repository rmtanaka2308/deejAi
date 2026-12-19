#include "AtomicFile.h"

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

std::filesystem::path makeTempPath(const std::filesystem::path &targetPath)
{
    const auto targetName = pathToUtf8(targetPath.filename());
    std::string token;
    token.reserve(32);
    for (char c : generateId())
    {
        if (c != '-')
            token.push_back(c);
    }
    const auto tempName = "." + targetName + ".deejai-" + token + ".tmp";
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

    const auto hex = fileName.substr(prefix.size(), kHexLen);
    for (char c : hex)
    {
        if (!isLowerHex(c))
            return false;
    }
    return true;
}

void cleanupAbandonedTempFiles(const std::filesystem::path &dir, std::string_view targetFileName)
{
    std::error_code ec;
    const auto longDir = toNativeLongPath(dir);
    if (!std::filesystem::is_directory(longDir, ec) || ec)
        return;

    std::filesystem::directory_iterator it(longDir, ec);
    if (ec)
        return;

    for (const auto &entry : it)
    {
        std::error_code statusEc;
        const auto status = entry.symlink_status(statusEc);
        if (statusEc || !std::filesystem::is_regular_file(status))
            continue;
        const auto name = pathToUtf8(entry.path().filename());
        if (!isOwnedTempFileName(name, targetFileName))
            continue;
        // Best-effort cleanup: on Windows a file held open by an active writer
        // fails deletion with ERROR_SHARING_VIOLATION and is safely skipped.
        std::error_code removeEc;
        std::filesystem::remove(entry.path(), removeEc);
    }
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

    // Stage 5: Atomic swap on the same volume.
    //
    // Why MoveFileExW(MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) instead of
    // JUCE File::replaceFileIn() or Win32 ReplaceFileW():
    //   1. JUCE's File::replaceFileIn (juce_File.cpp:355, juce_Files_windows.cpp:371)
    //      branches on `!newFile.exists()` (TOCTOU race) and calls ReplaceFileW().
    //   2. Per Microsoft documentation for ReplaceFileW, replacement is multi-step and
    //      can fail with ERROR_UNABLE_TO_MOVE_REPLACEMENT (1176) or
    //      ERROR_UNABLE_TO_MOVE_REPLACEMENT_2 (1177) after the original target has
    //      already been moved away, leaving no projeto.json at the target path.
    //   3. MoveFileExW with MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH in the
    //      same directory/volume performs a single NTFS metadata rename/overwrite that
    //      works whether the target exists or not, keeps the previous target intact on
    //      any failure (such as AV/syncer sharing locks), and flushes the metadata
    //      update before returning.
    if (auto hooked = runFaultHook(options, AtomicWriteStage::Swap, tempPath); !hooked)
    {
        cleanupTemp();
        return hooked;
    }

    const int retries = options.maxSwapRetries < 0 ? 0 : options.maxSwapRetries;
    int delayMs = options.initialRetryDelayMs < 1 ? 1 : options.initialRetryDelayMs;
    DWORD lastErr = ERROR_SUCCESS;
    for (int attempt = 0; attempt <= retries; ++attempt)
    {
        if (::MoveFileExW(longTemp.c_str(), longTarget.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            return OperationResult::success();

        lastErr = ::GetLastError();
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

    // Stage 4: Verify temp file size before rename.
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

    // Stage 5: Atomic POSIX rename (never falling back to non-atomic copy like
    // JUCE's File::moveInternal in juce_SharedCode_posix.h:437), followed by
    // directory fsync for crash durability of the directory entry.
    if (auto hooked = runFaultHook(options, AtomicWriteStage::Swap, tempPath); !hooked)
    {
        cleanupTemp();
        return hooked;
    }

    const int retries = options.maxSwapRetries < 0 ? 0 : options.maxSwapRetries;
    int delayMs = options.initialRetryDelayMs < 1 ? 1 : options.initialRetryDelayMs;
    int lastErr = 0;
    bool renamed = false;
    for (int attempt = 0; attempt <= retries; ++attempt)
    {
        if (::rename(longTemp.c_str(), longTarget.c_str()) == 0)
        {
            renamed = true;
            break;
        }
        lastErr = errno;
        if (!isTransientPosixBusyError(lastErr) || attempt == retries)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
        delayMs *= 2;
    }

    if (!renamed)
    {
        cleanupTemp();
        const auto code =
            isTransientPosixBusyError(lastErr) ? StorageErrorCode::BusyOrLocked : StorageErrorCode::IoError;
        return OperationResult::failure(
            {code, targetUtf8, "Failed to replace target file atomically: " + formatErrno(lastErr)});
    }

    const int dirFd = ::open(parentDir.c_str(), O_RDONLY | O_DIRECTORY);
    if (dirFd >= 0)
    {
        while (::fsync(dirFd) != 0)
        {
            if (errno == EINTR)
                continue;
            // Some virtual filesystems do not support directory fsync (EINVAL).
            if (errno != EINVAL)
            {
                const int err = errno;
                ::close(dirFd);
                return OperationResult::failure(
                    {StorageErrorCode::IoError, targetUtf8, "Failed to fsync parent directory: " + formatErrno(err)});
            }
            break;
        }
        ::close(dirFd);
    }

    return OperationResult::success();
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
    const int fd = ::open(longPath.c_str(), O_RDONLY);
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
