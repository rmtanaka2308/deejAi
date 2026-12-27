#include "UnfinishedFile.h"

#include "PlatformFile.h"

#include <algorithm>
#include <string>
#include <system_error>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstring>
#include <format>
#include <random>
#include <vector>
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace deejai::separator
{
namespace
{
namespace detail = media::detail;

[[noreturn]] void alreadyThere()
{
    throw WriteError("A stem is already there and will not be replaced");
}

std::filesystem::path freeTarget(const std::filesystem::path &target)
{
    auto native = detail::toNativeLongPath(std::filesystem::absolute(target).lexically_normal());
    std::string message;
    if (detail::inspectPathNoFollow(native, message) == detail::PathStatus::Exists)
        alreadyThere();
    return native;
}

#if defined(_WIN32)
[[noreturn]] void fail(const char *what)
{
    throw WriteError(std::string(what) + " (system error " + std::to_string(::GetLastError()) + ")");
}

// Windows deletes a marked file when its last handle closes, which also happens when the process dies.
bool markForDeletion(HANDLE file, bool marked) noexcept
{
    FILE_DISPOSITION_INFO info{};
    info.DeleteFile = marked ? TRUE : FALSE;
    return ::SetFileInformationByHandle(file, FileDispositionInfo, &info, sizeof(info)) != 0;
}

std::filesystem::path temporaryName(const std::filesystem::path &target)
{
    std::random_device random;
    return target.parent_path() / std::format("deejai-{:08x}{:08x}.tmp", random(), random());
}
#else
[[noreturn]] void fail(const char *what)
{
    throw WriteError(std::string(what) + " (system error " + std::to_string(errno) + ")");
}
#endif
} // namespace

#if defined(_WIN32)
UnfinishedFile::UnfinishedFile(const std::filesystem::path &target) : target_(freeTarget(target))
{
    handle_ = ::CreateFileW(temporaryName(target_).c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle_ == INVALID_HANDLE_VALUE)
        fail("Cannot create a stem");
    if (!markForDeletion(handle_, true))
    {
        const auto error = ::GetLastError();
        // There is no name to delete it by later, so this is the only chance.
        ::CloseHandle(handle_);
        throw UnsupportedDisk("This disk cannot hold a temporary stem (system error " + std::to_string(error) + ")");
    }
}

UnfinishedFile::~UnfinishedFile()
{
    if (published_ && !kept_)
        markForDeletion(handle_, true);
    ::CloseHandle(handle_);
}

void UnfinishedFile::write(std::span<const std::byte> bytes)
{
    while (!bytes.empty())
    {
        const auto size = static_cast<DWORD>(std::min<std::size_t>(bytes.size(), 1U << 30U));
        DWORD written = 0;
        if (!::WriteFile(handle_, bytes.data(), size, &written, nullptr) || written == 0)
            fail("Cannot write a stem");
        bytes = bytes.subspan(written);
    }
}

void UnfinishedFile::publish()
{
    // Through the handle, so that nothing else, such as an antivirus, can open the file in between.
    const auto &name = target_.native();
    std::vector<std::byte> memory(sizeof(FILE_RENAME_INFO) + name.size() * sizeof(wchar_t));
    auto *rename = reinterpret_cast<FILE_RENAME_INFO *>(memory.data());
    rename->ReplaceIfExists = FALSE;
    rename->FileNameLength = static_cast<DWORD>(name.size() * sizeof(wchar_t));
    std::memcpy(rename->FileName, name.data(), name.size() * sizeof(wchar_t));

    // A file that is marked cannot be renamed.
    if (!markForDeletion(handle_, false))
        fail("Cannot finish a stem");
    published_ = true;
    if (::SetFileInformationByHandle(handle_, FileRenameInfo, memory.data(), static_cast<DWORD>(memory.size())))
        return;
    const auto error = ::GetLastError();
    if (error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS)
        alreadyThere();
    fail("Cannot give a stem its name");
}
#else
UnfinishedFile::UnfinishedFile(const std::filesystem::path &target) : target_(freeTarget(target))
{
    // It has no name at all until publish(). ext4, XFS, Btrfs and tmpfs have this. Elsewhere it fails, because a named
    // file would stay behind if the process were killed.
    fd_ = ::open(target_.parent_path().c_str(), O_TMPFILE | O_WRONLY | O_CLOEXEC, 0666);
    if (fd_ < 0 && errno == EOPNOTSUPP)
        throw UnsupportedDisk("This disk cannot hold a temporary stem");
    if (fd_ < 0)
        fail("Cannot create a stem");
}

UnfinishedFile::~UnfinishedFile()
{
    if (published_ && !kept_)
        ::unlink(target_.c_str());
    ::close(fd_);
}

void UnfinishedFile::write(std::span<const std::byte> bytes)
{
    while (!bytes.empty())
    {
        const auto written = ::write(fd_, bytes.data(), bytes.size());
        if (written < 0 && errno == EINTR)
            continue;
        if (written <= 0)
            fail("Cannot write a stem");
        bytes = bytes.subspan(static_cast<std::size_t>(written));
    }
}

void UnfinishedFile::publish()
{
    // The way of open(2) to name an O_TMPFILE without privileges. It fails if the name is taken.
    const auto self = "/proc/self/fd/" + std::to_string(fd_);
    if (::linkat(AT_FDCWD, self.c_str(), AT_FDCWD, target_.c_str(), AT_SYMLINK_FOLLOW) != 0)
    {
        if (errno == EEXIST)
            alreadyThere();
        fail("Cannot give a stem its name");
    }
    published_ = true;
}
#endif
} // namespace deejai::separator
