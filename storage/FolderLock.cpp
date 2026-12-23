#include "FolderLock.h"

#include "PathUtils.h"

#include <optional>
#include <utility>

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
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace deejai::storage
{
#if defined(_WIN32)
namespace
{
void appendHex(std::wstring &text, std::uint64_t value, int digits)
{
    for (int shift = (digits - 1) * 4; shift >= 0; shift -= 4)
        text.push_back(L"0123456789abcdef"[(value >> shift) & 0xF]);
}

// The same name for every path that leads to the folder. Empty if the file system does not tell folders apart,
// as some network ones do: a made-up identity could refuse a project that nobody has open.
std::optional<std::wstring> lockNameFor(const std::filesystem::path &dir)
{
    const HANDLE handle = ::CreateFileW(toNativeLongPath(dir).c_str(), FILE_READ_ATTRIBUTES,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                        FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return std::nullopt;
    BY_HANDLE_FILE_INFORMATION info{};
    const bool known = ::GetFileInformationByHandle(handle, &info) != 0;
    // On NTFS the 128-bit id is the 64-bit one with zeros in front, so a path that offers only the short one, such
    // as an old network server, still gives the same name. On ReFS only the long one is unique.
    std::uint64_t low = (static_cast<std::uint64_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
    std::uint64_t high = 0;
    FILE_ID_INFO longId{};
    if (known && ::GetFileInformationByHandleEx(handle, FileIdInfo, &longId, sizeof(longId)))
    {
        const auto *bytes = longId.FileId.Identifier; // Little endian.
        low = high = 0;
        for (int i = 7; i >= 0; --i)
        {
            low = (low << 8) | bytes[i];
            high = (high << 8) | bytes[i + 8];
        }
    }
    ::CloseHandle(handle);

    constexpr auto kInvalid = ~std::uint64_t{0};
    if (!known || info.dwVolumeSerialNumber == 0 || (low == 0 && high == 0) || low == kInvalid)
        return std::nullopt;

    // Global: another person's Windows session on this computer counts too.
    std::wstring name = L"Global\\deejAi-project-";
    appendHex(name, info.dwVolumeSerialNumber, 8);
    name.push_back(L'-');
    appendHex(name, high, 16);
    appendHex(name, low, 16);
    return name;
}
} // namespace

FolderLock::Attempt FolderLock::acquire(const std::filesystem::path &dir, const std::shared_ptr<FolderLock> &held)
{
    auto name = lockNameFor(dir);
    if (!name)
        return {};
    if (held && held->name_ == *name)
        return {held, false};

    std::shared_ptr<FolderLock> lock(new FolderLock);
    // The name existing is what means "in use". Owning the mutex would not work: ownership belongs to a thread,
    // and the same thread can take it twice. Child processes do not inherit the handle.
    ::SetLastError(ERROR_SUCCESS);
    lock->mutex_ = ::CreateMutexW(nullptr, FALSE, name->c_str());
    const DWORD result = ::GetLastError();
    // Denied: the name was created by another person, or by a copy of the app running as administrator.
    if (result == ERROR_ALREADY_EXISTS || result == ERROR_ACCESS_DENIED)
        return {nullptr, true};
    if (lock->mutex_ == nullptr)
        return {};
    lock->name_ = std::move(*name);
    return {std::move(lock), false};
}

FolderLock::~FolderLock()
{
    if (mutex_ != nullptr)
        ::CloseHandle(mutex_);
}
#else
FolderLock::Attempt FolderLock::acquire(const std::filesystem::path &dir, const std::shared_ptr<FolderLock> &held)
{
    std::shared_ptr<FolderLock> lock(new FolderLock);
    // O_CLOEXEC: a child process that inherited the folder would keep it locked after the session leaves it.
    lock->fd_ = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    struct stat st
    {
    };
    if (lock->fd_ < 0 || ::fstat(lock->fd_, &st) != 0)
        return {};
    lock->device_ = static_cast<std::uint64_t>(st.st_dev);
    lock->inode_ = static_cast<std::uint64_t>(st.st_ino);
    if (held && held->device_ == lock->device_ && held->inode_ == lock->inode_)
        return {held, false};

    // flock() belongs to this open folder and not to the process, so two sessions of one process exclude each
    // other too. The system releases it when the process ends, whatever the reason.
    while (::flock(lock->fd_, LOCK_EX | LOCK_NB) != 0)
    {
        if (errno == EINTR)
            continue;
        return {nullptr, errno == EWOULDBLOCK};
    }
    return {std::move(lock), false};
}

FolderLock::~FolderLock()
{
    if (fd_ >= 0)
        ::close(fd_);
}
#endif
} // namespace deejai::storage
