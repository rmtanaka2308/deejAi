#include "PlatformFile.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <random>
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
#include <ctime>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace deejai::media::detail
{
namespace
{
std::string generateRandomHex32()
{
    std::random_device rd;
    std::array<std::uint32_t, 4> words{};
    for (auto &w : words)
        w = rd();

    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(32);
    for (std::uint32_t w : words)
    {
        for (int shift = 28; shift >= 0; shift -= 4)
            out.push_back(kHex[(w >> shift) & 0xFU]);
    }
    return out;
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
    return err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION || err == ERROR_USER_MAPPED_FILE;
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

std::filesystem::path makeTempCandidatePath(const std::filesystem::path &targetPath)
{
    // Keep the temp name compact so long paths near the filename component limit
    // (255 UTF-16 code units / UTF-8 bytes) still fit reliably.
    const std::string token = generateRandomHex32();
    const std::string tempName = ".deejai-media-" + token + ".tmp";
    return targetPath.parent_path() / utf8ToPath(tempName);
}
} // namespace

std::filesystem::path toNativeLongPath(const std::filesystem::path &path)
{
#if defined(_WIN32)
    if (path.empty())
        return path;

    std::error_code ec;
    auto abs = path.is_absolute() ? path : std::filesystem::absolute(path, ec);
    if (ec)
        abs = path;
    abs = abs.lexically_normal();
    abs.make_preferred();

    std::wstring w = abs.wstring();
    if (w.rfind(L"\\\\?\\", 0) == 0)
        return std::filesystem::path(w);

    while (w.size() > 3 && w.back() == L'\\')
        w.pop_back();

    if (w.size() >= 2 && w[0] == L'\\' && w[1] == L'\\')
        return std::filesystem::path(L"\\\\?\\UNC\\" + w.substr(2));

    if (w.size() >= 3 && ((w[0] >= L'A' && w[0] <= L'Z') || (w[0] >= L'a' && w[0] <= L'z')) && w[1] == L':' &&
        w[2] == L'\\')
        return std::filesystem::path(L"\\\\?\\" + w);

    return abs;
#else
    return path;
#endif
}

std::filesystem::path utf8ToPath(std::string_view utf8)
{
    const auto *begin = reinterpret_cast<const char8_t *>(utf8.data());
    return std::filesystem::path(std::u8string_view(begin, utf8.size()));
}

std::string pathToUtf8(const std::filesystem::path &path) noexcept
{
    try
    {
#if defined(_WIN32)
        const std::wstring &w = path.native();
        if (w.empty())
            return {};
        const int needed =
            ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
        if (needed <= 0)
            return {};
        std::string out(static_cast<std::size_t>(needed), '\0');
        ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), needed, nullptr, nullptr);
        return out;
#else
        return path.native();
#endif
    }
    catch (...)
    {
        return {};
    }
}

std::error_code retry(const std::function<void(std::error_code &)> &action)
{
    std::error_code error;
    for (int attempt = 0; attempt < 5; ++attempt)
    {
        if (attempt > 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(10 << attempt));
        error.clear();
        action(error);
        if (!error)
            break;
    }
    return error;
}

PathStatus inspectPathNoFollow(const std::filesystem::path &path, std::string &errorMessage)
{
    errorMessage.clear();
    if (path.empty())
        return PathStatus::NotFound;

    const auto longPath = toNativeLongPath(path);
#if defined(_WIN32)
    WIN32_FILE_ATTRIBUTE_DATA attrs{};
    if (::GetFileAttributesExW(longPath.c_str(), GetFileExInfoStandard, &attrs))
        return PathStatus::Exists;

    const DWORD err = ::GetLastError();
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
        return PathStatus::NotFound;

    errorMessage = "Failed to inspect path: " + formatWinError(err);
    return PathStatus::Error;
#else
    struct stat st
    {
    };
    if (::lstat(longPath.c_str(), &st) == 0)
        return PathStatus::Exists;

    const int err = errno;
    if (err == ENOENT || err == ENOTDIR)
        return PathStatus::NotFound;

    errorMessage = "Failed to inspect path: " + formatErrno(err);
    return PathStatus::Error;
#endif
}

std::optional<FileUse> inspectFileUse(const std::filesystem::path &path) noexcept
{
#if defined(_WIN32)
    WIN32_FILE_ATTRIBUTE_DATA file{};
    if (!::GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &file) ||
        (file.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0)
        return {};
    const auto join = [](DWORD high, DWORD low) { return (std::uint64_t{high} << 32U) | low; };
    const auto ticks = [&](const FILETIME &time) {
        return static_cast<std::int64_t>(join(time.dwHighDateTime, time.dwLowDateTime));
    };
    return FileUse{join(file.nFileSizeHigh, file.nFileSizeLow),
                   std::max(ticks(file.ftLastAccessTime), ticks(file.ftLastWriteTime))};
#else
    struct stat file
    {
    };
    if (::lstat(path.c_str(), &file) != 0 || !S_ISREG(file.st_mode))
        return {};
    const auto nanoseconds = [](const timespec &time) {
        return static_cast<std::int64_t>(time.tv_sec) * 1'000'000'000 + time.tv_nsec;
    };
    return FileUse{static_cast<std::uint64_t>(file.st_size),
                   std::max(nanoseconds(file.st_atim), nanoseconds(file.st_mtim))};
#endif
}

void markFileUsed(const std::filesystem::path &path) noexcept
{
#if defined(_WIN32)
    // Asking only for the attributes works even while another program has the file open for itself.
    const HANDLE file =
        ::CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return;
    FILETIME now{};
    ::GetSystemTimePreciseAsFileTime(&now);
    ::SetFileTime(file, nullptr, &now, nullptr);
    ::CloseHandle(file);
#else
    // UTIME_NOW is only as fine as the kernel tick, and two songs can be used within one.
    timespec times[2]{{}, {0, UTIME_OMIT}};
    ::clock_gettime(CLOCK_REALTIME, &times[0]);
    ::utimensat(AT_FDCWD, path.c_str(), times, AT_SYMLINK_NOFOLLOW);
#endif
}

FolderPresence::FolderPresence(const std::filesystem::path &folder, const std::function<void()> &whenAlone)
{
#if defined(_WIN32)
    // The event itself is never used. Its name exists while any process has it open.
    const auto name = L"Local\\deejai-folder-" + std::to_wstring(std::hash<std::wstring>{}(folder.native()));
    event_ = ::CreateEventW(nullptr, TRUE, FALSE, name.c_str());
    const bool alone = event_ != nullptr && ::GetLastError() != ERROR_ALREADY_EXISTS;
#else
    fd_ = ::open(folder.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    const bool alone = fd_ >= 0 && ::flock(fd_, LOCK_EX | LOCK_NB) == 0;
#endif
    if (alone)
        whenAlone();
#if !defined(_WIN32)
    // Whoever arrives waits here until the one that is alone has finished.
    while (fd_ >= 0 && ::flock(fd_, LOCK_SH) != 0 && errno == EINTR)
    {
    }
#endif
}

FolderPresence::~FolderPresence()
{
#if defined(_WIN32)
    if (event_ != nullptr)
        ::CloseHandle(event_);
#else
    if (fd_ >= 0)
        ::close(fd_);
#endif
}

SourceFile::~SourceFile()
{
    close();
}

SourceFile::SourceFile(SourceFile &&other) noexcept
    :
#if defined(_WIN32)
      handle_(other.handle_),
#else
      fd_(other.fd_),
#endif
      size_(other.size_)
{
#if defined(_WIN32)
    other.handle_ = nullptr;
#else
    other.fd_ = -1;
#endif
    other.size_ = 0;
}

SourceFile &SourceFile::operator=(SourceFile &&other) noexcept
{
    if (this != &other)
    {
        close();
#if defined(_WIN32)
        handle_ = other.handle_;
        other.handle_ = nullptr;
#else
        fd_ = other.fd_;
        other.fd_ = -1;
#endif
        size_ = other.size_;
        other.size_ = 0;
    }
    return *this;
}

bool SourceFile::isOpen() const noexcept
{
#if defined(_WIN32)
    return handle_ != nullptr;
#else
    return fd_ >= 0;
#endif
}

bool SourceFile::open(const std::filesystem::path &path, std::string &errorMessage)
{
    close();
    held_ = false;
    errorMessage.clear();

    if (path.empty())
    {
        errorMessage = "Source path is empty";
        return false;
    }

    const auto longPath = toNativeLongPath(path);
#if defined(_WIN32)
    HANDLE h = ::CreateFileW(longPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE)
    {
        const DWORD err = ::GetLastError();
        held_ = isTransientWindowsLockError(err);
        errorMessage = "Failed to open source file: " + formatWinError(err);
        return false;
    }

    if (::GetFileType(h) != FILE_TYPE_DISK)
    {
        ::CloseHandle(h);
        errorMessage = "Source path is not a regular disk file";
        return false;
    }

    BY_HANDLE_FILE_INFORMATION info{};
    if (!::GetFileInformationByHandle(h, &info))
    {
        const DWORD err = ::GetLastError();
        ::CloseHandle(h);
        errorMessage = "Failed to query source file info: " + formatWinError(err);
        return false;
    }
    if ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
    {
        ::CloseHandle(h);
        errorMessage = "Source path is a directory, expected a regular file";
        return false;
    }

    handle_ = h;
    size_ = (static_cast<std::uint64_t>(info.nFileSizeHigh) << 32U) | static_cast<std::uint64_t>(info.nFileSizeLow);
    return true;
#else
    // O_NONBLOCK prevents hanging if the untrusted path points to a named pipe/FIFO.
    const int fd = ::open(longPath.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
    {
        errorMessage = "Failed to open source file: " + formatErrno(errno);
        return false;
    }

    struct stat st
    {
    };
    if (::fstat(fd, &st) != 0)
    {
        const int err = errno;
        ::close(fd);
        errorMessage = "Failed to stat source file: " + formatErrno(err);
        return false;
    }
    if (!S_ISREG(st.st_mode))
    {
        ::close(fd);
        errorMessage = "Source path is not a regular file";
        return false;
    }
    if (st.st_size < 0)
    {
        ::close(fd);
        errorMessage = "Source file reported negative size";
        return false;
    }

    fd_ = fd;
    size_ = static_cast<std::uint64_t>(st.st_size);
    return true;
#endif
}

void SourceFile::close() noexcept
{
#if defined(_WIN32)
    if (handle_ != nullptr)
    {
        ::CloseHandle(static_cast<HANDLE>(handle_));
        handle_ = nullptr;
    }
#else
    if (fd_ >= 0)
    {
        ::close(fd_);
        fd_ = -1;
    }
#endif
    size_ = 0;
}

bool SourceFile::read(void *buffer, std::size_t maxBytes, std::size_t &bytesRead, std::string &errorMessage)
{
    bytesRead = 0;
    if (!isOpen())
    {
        errorMessage = "Source file is not open";
        return false;
    }
    if (maxBytes == 0)
        return true;

#if defined(_WIN32)
    constexpr std::size_t kMaxWinChunk = 16U * 1024U * 1024U;
    const DWORD toRead = static_cast<DWORD>(maxBytes > kMaxWinChunk ? kMaxWinChunk : maxBytes);
    DWORD got = 0;
    if (!::ReadFile(static_cast<HANDLE>(handle_), buffer, toRead, &got, nullptr))
    {
        const DWORD err = ::GetLastError();
        if (err == ERROR_HANDLE_EOF)
            return true;
        held_ = isTransientWindowsLockError(err);
        errorMessage = "Failed to read source file: " + formatWinError(err);
        return false;
    }
    bytesRead = got;
    return true;
#else
    for (;;)
    {
        const ssize_t got = ::read(fd_, buffer, maxBytes);
        if (got < 0)
        {
            if (errno == EINTR)
                continue;
            errorMessage = "Failed to read source file: " + formatErrno(errno);
            return false;
        }
        bytesRead = static_cast<std::size_t>(got);
        return true;
    }
#endif
}

bool SourceFile::seek(std::int64_t offset, int whence, std::int64_t &newPosition, std::string &errorMessage)
{
    newPosition = -1;
    if (!isOpen())
    {
        errorMessage = "Source file is not open";
        return false;
    }

#if defined(_WIN32)
    DWORD moveMethod = FILE_BEGIN;
    if (whence == SEEK_SET)
        moveMethod = FILE_BEGIN;
    else if (whence == SEEK_CUR)
        moveMethod = FILE_CURRENT;
    else if (whence == SEEK_END)
        moveMethod = FILE_END;
    else
    {
        errorMessage = "Unsupported seek origin";
        return false;
    }

    LARGE_INTEGER li{};
    li.QuadPart = offset;
    LARGE_INTEGER out{};
    if (!::SetFilePointerEx(static_cast<HANDLE>(handle_), li, &out, moveMethod))
    {
        errorMessage = "Failed to seek source file: " + formatWinError(::GetLastError());
        return false;
    }
    newPosition = out.QuadPart;
    return true;
#else
    const off_t pos = ::lseek(fd_, static_cast<off_t>(offset), whence);
    if (pos == static_cast<off_t>(-1))
    {
        errorMessage = "Failed to seek source file: " + formatErrno(errno);
        return false;
    }
    newPosition = static_cast<std::int64_t>(pos);
    return true;
#endif
}

AtomicTempFile::AtomicTempFile(Durability durability) : durability_(durability)
{
}

AtomicTempFile::~AtomicTempFile()
{
    discard();
}

bool AtomicTempFile::createForTarget(const std::filesystem::path &targetPath,
                                     std::optional<std::uint64_t> failWriteAfterBytes, std::string &errorMessage)
{
    discard();
    errorMessage.clear();
    failWriteAfterBytes_ = failWriteAfterBytes;
    totalWritten_ = 0;

    if (targetPath.empty() || targetPath.filename().empty())
    {
        errorMessage = "Output path is empty";
        return false;
    }

    const auto parentDir = targetPath.parent_path();
    if (parentDir.empty())
    {
        errorMessage = "Output path has no parent directory";
        return false;
    }

    std::error_code dirEc;
    if (!std::filesystem::is_directory(toNativeLongPath(parentDir), dirEc) || dirEc)
    {
        errorMessage = "Output parent directory does not exist";
        return false;
    }

    parentDir_ = parentDir;
    targetPath_ = targetPath;

    constexpr int kMaxAttempts = 16;
    for (int attempt = 0; attempt < kMaxAttempts; ++attempt)
    {
        const auto candidate = makeTempCandidatePath(targetPath);
        const auto longCandidate = toNativeLongPath(candidate);

#if defined(_WIN32)
        HANDLE h =
            ::CreateFileW(longCandidate.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE)
        {
            handle_ = h;
            tempPath_ = candidate;
            created_ = true;
            published_ = false;
            return true;
        }
        const DWORD err = ::GetLastError();
        if (err == ERROR_FILE_EXISTS || err == ERROR_ALREADY_EXISTS)
            continue;
        errorMessage = "Failed to create temporary output file: " + formatWinError(err);
        return false;
#else
        const int fd = ::open(longCandidate.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
        if (fd >= 0)
        {
            fd_ = fd;
            tempPath_ = candidate;
            created_ = true;
            published_ = false;
            return true;
        }
        const int err = errno;
        if (err == EEXIST)
            continue;
        errorMessage = "Failed to create temporary output file: " + formatErrno(err);
        return false;
#endif
    }

    errorMessage = "Failed to allocate a unique temporary output file name";
    return false;
}

bool AtomicTempFile::writeAll(const void *data, std::size_t size, std::string &errorMessage)
{
    if (size == 0)
        return true;

    if (failWriteAfterBytes_.has_value() && totalWritten_ + size > *failWriteAfterBytes_)
    {
        errorMessage = "Simulated disk full / write failure";
        return false;
    }

    const auto *cursor = static_cast<const std::uint8_t *>(data);
    std::size_t remaining = size;

#if defined(_WIN32)
    if (handle_ == nullptr)
    {
        errorMessage = "Temporary output file is not open";
        return false;
    }
    constexpr std::size_t kMaxChunk = 16U * 1024U * 1024U;
    while (remaining > 0)
    {
        const DWORD toWrite = static_cast<DWORD>(remaining > kMaxChunk ? kMaxChunk : remaining);
        DWORD written = 0;
        if (!::WriteFile(static_cast<HANDLE>(handle_), cursor, toWrite, &written, nullptr) || written == 0)
        {
            errorMessage = "Failed to write temporary WAV file: " + formatWinError(::GetLastError());
            return false;
        }
        cursor += written;
        remaining -= written;
        totalWritten_ += written;
    }
    return true;
#else
    if (fd_ < 0)
    {
        errorMessage = "Temporary output file is not open";
        return false;
    }
    while (remaining > 0)
    {
        const ssize_t written = ::write(fd_, cursor, remaining);
        if (written < 0)
        {
            if (errno == EINTR)
                continue;
            errorMessage = "Failed to write temporary WAV file: " + formatErrno(errno);
            return false;
        }
        if (written == 0)
        {
            errorMessage = "Short write while writing temporary WAV file";
            return false;
        }
        cursor += written;
        remaining -= static_cast<std::size_t>(written);
        totalWritten_ += static_cast<std::uint64_t>(written);
    }
    return true;
#endif
}

bool AtomicTempFile::seekToStart(std::string &errorMessage)
{
#if defined(_WIN32)
    if (handle_ == nullptr)
    {
        errorMessage = "Temporary output file is not open";
        return false;
    }
    LARGE_INTEGER zero{};
    if (!::SetFilePointerEx(static_cast<HANDLE>(handle_), zero, nullptr, FILE_BEGIN))
    {
        errorMessage = "Failed to seek temporary WAV file: " + formatWinError(::GetLastError());
        return false;
    }
    return true;
#else
    if (fd_ < 0)
    {
        errorMessage = "Temporary output file is not open";
        return false;
    }
    if (::lseek(fd_, 0, SEEK_SET) == static_cast<off_t>(-1))
    {
        errorMessage = "Failed to seek temporary WAV file: " + formatErrno(errno);
        return false;
    }
    return true;
#endif
}

bool AtomicTempFile::flushAndClose(std::string &errorMessage)
{
    const auto tellWait = [this] {
        if (const auto tell = onDeviceWait.load())
            tell(targetPath_);
    };
#if defined(_WIN32)
    if (handle_ == nullptr)
        return true;

    HANDLE h = static_cast<HANDLE>(handle_);
    if (durability_ == Durability::Durable)
    {
        if (!::FlushFileBuffers(h))
        {
            const DWORD err = ::GetLastError();
            closeHandle();
            errorMessage = "Failed to flush temporary WAV file: " + formatWinError(err);
            return false;
        }
        tellWait();
    }
    handle_ = nullptr;
    if (!::CloseHandle(h))
    {
        errorMessage = "Failed to close temporary WAV file: " + formatWinError(::GetLastError());
        return false;
    }
    return true;
#else
    if (fd_ < 0)
        return true;

    const int fd = fd_;
    if (durability_ == Durability::Durable)
    {
        while (::fsync(fd) != 0)
        {
            if (errno == EINTR)
                continue;
            const int err = errno;
            closeHandle();
            errorMessage = "Failed to fsync temporary WAV file: " + formatErrno(err);
            return false;
        }
        tellWait();
    }
    fd_ = -1;
    if (::close(fd) != 0)
    {
        errorMessage = "Failed to close temporary WAV file: " + formatErrno(errno);
        return false;
    }
    return true;
#endif
}

PublishStatus AtomicTempFile::publishNoOverwrite(const std::filesystem::path &targetPath, std::string &errorMessage)
{
    return publish(targetPath, false, errorMessage);
}

PublishStatus AtomicTempFile::publishReplacing(const std::filesystem::path &targetPath, std::string &errorMessage)
{
    return publish(targetPath, true, errorMessage);
}

PublishStatus AtomicTempFile::publish(const std::filesystem::path &targetPath, bool replace, std::string &errorMessage)
{
    if (!created_ || published_)
    {
        errorMessage = "Temporary output file is not ready to publish";
        return PublishStatus::IoError;
    }

    // Ensure the descriptor is flushed and closed before publishing.
    if (!flushAndClose(errorMessage))
        return PublishStatus::IoError;

    const auto longTemp = toNativeLongPath(tempPath_);
    const auto longTarget = toNativeLongPath(targetPath);

#if defined(_WIN32)
    // MoveFileExW without MOVEFILE_REPLACE_EXISTING atomically refuses to
    // overwrite a target that already exists (or appeared concurrently).
    const DWORD writeThrough = durability_ == Durability::Durable ? MOVEFILE_WRITE_THROUGH : 0;
    const DWORD flags = writeThrough | (replace ? MOVEFILE_REPLACE_EXISTING : 0);
    constexpr int kMaxRetries = 4;
    int delayMs = 10;
    DWORD lastErr = ERROR_SUCCESS;
    for (int attempt = 0; attempt <= kMaxRetries; ++attempt)
    {
        if (::MoveFileExW(longTemp.c_str(), longTarget.c_str(), flags))
        {
            published_ = true;
            return PublishStatus::Ok;
        }
        lastErr = ::GetLastError();
        if (lastErr == ERROR_ALREADY_EXISTS || lastErr == ERROR_FILE_EXISTS)
        {
            removeTempIfCreated();
            errorMessage = "Output file already exists and will not be overwritten";
            return PublishStatus::AlreadyExists;
        }
        // Replacing a file that someone is reading fails with ERROR_ACCESS_DENIED until they close it.
        const bool transient = isTransientWindowsLockError(lastErr) || (replace && lastErr == ERROR_ACCESS_DENIED);
        if (!transient || attempt == kMaxRetries)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
        delayMs *= 2;
    }

    removeTempIfCreated();
    errorMessage = "Failed to publish output WAV file: " + formatWinError(lastErr);
    return PublishStatus::IoError;
#else
    // rename() replaces the target atomically. Otherwise use link() + unlink() so an existing target is never
    // overwritten.
    // On filesystems without hard links, fall back to Linux renameat2(RENAME_NOREPLACE).
    constexpr int kMaxRetries = 4;
    int delayMs = 10;
    int lastErr = 0;
    bool published = false;
    for (int attempt = 0; attempt <= kMaxRetries; ++attempt)
    {
        const int result =
            replace ? ::rename(longTemp.c_str(), longTarget.c_str()) : ::link(longTemp.c_str(), longTarget.c_str());
        if (result == 0)
        {
            if (!replace)
                ::unlink(longTemp.c_str());
            published = true;
            break;
        }
        lastErr = errno;
        if (lastErr == EEXIST)
        {
            removeTempIfCreated();
            errorMessage = "Output file already exists and will not be overwritten";
            return PublishStatus::AlreadyExists;
        }
        if (!replace && (lastErr == EPERM || lastErr == EOPNOTSUPP || lastErr == ENOTSUP))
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
                removeTempIfCreated();
                errorMessage = "Output file already exists and will not be overwritten";
                return PublishStatus::AlreadyExists;
            }
            if (rErr != ENOSYS && rErr != EINVAL && rErr != EOPNOTSUPP)
            {
                lastErr = rErr;
                if (!isTransientPosixBusyError(lastErr) || attempt == kMaxRetries)
                    break;
                std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
                delayMs *= 2;
                continue;
            }
#endif
            break;
        }
        if (!isTransientPosixBusyError(lastErr) || attempt == kMaxRetries)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
        delayMs *= 2;
    }

    if (!published)
    {
        removeTempIfCreated();
        errorMessage = "Failed to publish output WAV file: " + formatErrno(lastErr);
        return PublishStatus::IoError;
    }

    published_ = true;

    if (durability_ == Durability::Durable)
    {
        // Best-effort directory sync after atomic publish.
        const int dirFd = ::open(parentDir_.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dirFd >= 0)
        {
            while (::fsync(dirFd) != 0 && errno == EINTR)
            {
            }
            ::close(dirFd);
        }
    }
    return PublishStatus::Ok;
#endif
}

void AtomicTempFile::discard() noexcept
{
    closeHandle();
    removeTempIfCreated();
}

void AtomicTempFile::closeHandle() noexcept
{
#if defined(_WIN32)
    if (handle_ != nullptr)
    {
        ::CloseHandle(static_cast<HANDLE>(handle_));
        handle_ = nullptr;
    }
#else
    if (fd_ >= 0)
    {
        ::close(fd_);
        fd_ = -1;
    }
#endif
}

void AtomicTempFile::removeTempIfCreated() noexcept
{
    if (!created_ || published_ || tempPath_.empty())
        return;

    const auto longTemp = toNativeLongPath(tempPath_);
#if defined(_WIN32)
    ::DeleteFileW(longTemp.c_str());
#else
    ::unlink(longTemp.c_str());
#endif
    created_ = false;
}
} // namespace deejai::media::detail
