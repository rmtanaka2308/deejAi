#include "PathUtils.h"

#include <algorithm>
#include <cstring>
#include <istream>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#ifndef IO_REPARSE_TAG_MOUNT_POINT
#define IO_REPARSE_TAG_MOUNT_POINT (0xA0000003L)
#endif
#ifndef IO_REPARSE_TAG_SYMLINK
#define IO_REPARSE_TAG_SYMLINK (0xA000000CL)
#endif
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace deejai::storage
{
namespace
{
#if defined(_WIN32)
std::wstring toLowerWin(std::wstring text)
{
    if (!text.empty())
        ::CharLowerBuffW(text.data(), static_cast<DWORD>(text.size()));
    return text;
}

bool isDriveAbsolute(std::string_view s)
{
    return s.size() >= 3 && ((s[0] >= 'A' && s[0] <= 'Z') || (s[0] >= 'a' && s[0] <= 'z')) && s[1] == ':' &&
           (s[2] == '/' || s[2] == '\\');
}

bool isUncPath(std::string_view s)
{
    return s.size() >= 2 && ((s[0] == '\\' && s[1] == '\\') || (s[0] == '/' && s[1] == '/'));
}

std::wstring stripExtendedPrefix(const std::wstring &w)
{
    if (w.rfind(L"\\\\?\\UNC\\", 0) == 0)
        return L"\\\\" + w.substr(8);
    if (w.rfind(L"\\\\?\\", 0) == 0)
        return w.substr(4);
    return w;
}

bool isWindowsDriveRoot(const std::wstring &w)
{
    if (w.size() == 3 && w[1] == L':' && w[2] == L'\\')
        return true;
    if (w.size() == 7 && w.rfind(L"\\\\?\\", 0) == 0 && w[5] == L':' && w[6] == L'\\')
        return true;
    return false;
}
#else
bool isValidUtf8Bytes(std::string_view text) noexcept
{
    std::size_t i = 0;
    while (i < text.size())
    {
        const auto b0 = static_cast<unsigned char>(text[i]);
        if (b0 == 0)
            return false;
        if (b0 <= 0x7F)
        {
            ++i;
            continue;
        }
        if (b0 >= 0xC2 && b0 <= 0xDF)
        {
            if (i + 1 >= text.size())
                return false;
            const auto b1 = static_cast<unsigned char>(text[i + 1]);
            if (b1 < 0x80 || b1 > 0xBF)
                return false;
            i += 2;
            continue;
        }
        if (b0 >= 0xE0 && b0 <= 0xEF)
        {
            if (i + 2 >= text.size())
                return false;
            const auto b1 = static_cast<unsigned char>(text[i + 1]);
            const auto b2 = static_cast<unsigned char>(text[i + 2]);
            if (b2 < 0x80 || b2 > 0xBF)
                return false;
            if (b0 == 0xE0 && (b1 < 0xA0 || b1 > 0xBF))
                return false;
            if (b0 == 0xED && (b1 < 0x80 || b1 > 0x9F))
                return false;
            if (b0 != 0xE0 && b0 != 0xED && (b1 < 0x80 || b1 > 0xBF))
                return false;
            i += 3;
            continue;
        }
        if (b0 >= 0xF0 && b0 <= 0xF4)
        {
            if (i + 3 >= text.size())
                return false;
            const auto b1 = static_cast<unsigned char>(text[i + 1]);
            const auto b2 = static_cast<unsigned char>(text[i + 2]);
            const auto b3 = static_cast<unsigned char>(text[i + 3]);
            if (b2 < 0x80 || b2 > 0xBF || b3 < 0x80 || b3 > 0xBF)
                return false;
            if (b0 == 0xF0 && (b1 < 0x90 || b1 > 0xBF))
                return false;
            if (b0 == 0xF4 && (b1 < 0x80 || b1 > 0x8F))
                return false;
            if (b0 != 0xF0 && b0 != 0xF4 && (b1 < 0x80 || b1 > 0xBF))
                return false;
            i += 4;
            continue;
        }
        return false;
    }
    return true;
}
#endif

std::filesystem::path normalizeForComparison(const std::filesystem::path &input)
{
    std::error_code ec;
    auto abs = std::filesystem::absolute(input, ec);
    if (ec)
        abs = input;
    auto norm = abs.lexically_normal();

    // Canonicalize the deepest existing ancestor so symlinks, junctions, and
    // Windows case/short-name differences resolve consistently.
    std::vector<std::filesystem::path> tail;
    auto cursor = norm;
    while (!cursor.empty())
    {
        std::error_code existsEc;
        if (std::filesystem::exists(toNativeLongPath(cursor), existsEc) && !existsEc)
            break;
        auto parent = cursor.parent_path();
        if (parent == cursor)
            break;
        if (!cursor.filename().empty())
            tail.push_back(cursor.filename());
        cursor = std::move(parent);
    }

    std::error_code canonEc;
    auto resolved = std::filesystem::canonical(toNativeLongPath(cursor), canonEc);
    if (canonEc)
        resolved = cursor;
#if defined(_WIN32)
    resolved = std::filesystem::path(stripExtendedPrefix(resolved.wstring()));
#endif
    for (auto it = tail.rbegin(); it != tail.rend(); ++it)
        resolved /= *it;

    resolved = resolved.lexically_normal();
    if (resolved.has_filename() && resolved.filename().empty())
        resolved = resolved.parent_path();
    return resolved;
}

bool componentsEqual(const std::filesystem::path &a, const std::filesystem::path &b)
{
#if defined(_WIN32)
    return toLowerWin(a.wstring()) == toLowerWin(b.wstring());
#else
    return a.native() == b.native();
#endif
}

std::vector<std::filesystem::path> splitComponents(const std::filesystem::path &p)
{
    std::vector<std::filesystem::path> parts;
    for (const auto &part : p)
    {
        if (part.empty() || part == ".")
            continue;
        parts.push_back(part);
    }
    return parts;
}
} // namespace

std::filesystem::path utf8ToPath(std::string_view utf8)
{
    const auto *begin = reinterpret_cast<const char8_t *>(utf8.data());
    return std::filesystem::path(std::u8string_view(begin, utf8.size()));
}

std::optional<std::string> tryPathToUtf8(const std::filesystem::path &path) noexcept
{
    try
    {
#if defined(_WIN32)
        const std::wstring &w = path.native();
        if (w.empty())
            return std::string{};
        const int needed = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w.data(), static_cast<int>(w.size()),
                                                 nullptr, 0, nullptr, nullptr);
        if (needed <= 0)
            return std::nullopt;
        std::string out(static_cast<std::size_t>(needed), '\0');
        const int written = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w.data(), static_cast<int>(w.size()),
                                                  out.data(), needed, nullptr, nullptr);
        if (written != needed)
            return std::nullopt;
        return out;
#else
        const std::string &native = path.native();
        if (!isValidUtf8Bytes(native))
            return std::nullopt;
        return native;
#endif
    }
    catch (...)
    {
        return std::nullopt;
    }
}

std::string pathToUtf8(const std::filesystem::path &path) noexcept
{
    if (auto exact = tryPathToUtf8(path))
        return std::move(*exact);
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

std::optional<std::filesystem::path> resolveAbsolutePath(const std::filesystem::path &path, std::error_code &ec)
{
    ec.clear();
    if (path.empty())
        return std::nullopt;
    auto abs = std::filesystem::absolute(path, ec);
    if (ec)
        return std::nullopt;
    abs = abs.lexically_normal();
    // "folder/" has an empty last component; drop it, but keep roots such as "C:\\".
    if (!abs.has_filename() && abs.has_relative_path())
        abs = abs.parent_path();
    return abs;
}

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

    // Trim trailing backslash unless this is a drive root like "C:\".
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

EntryKind classifyEntryNoFollow(const std::filesystem::path &path, std::error_code &ec)
{
    ec.clear();
    if (path.empty())
        return EntryKind::NotFound;

    const auto longPath = toNativeLongPath(path);

#if defined(_WIN32)
    WIN32_FILE_ATTRIBUTE_DATA attrs{};
    if (!::GetFileAttributesExW(longPath.c_str(), GetFileExInfoStandard, &attrs))
    {
        const DWORD err = ::GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
            return EntryKind::NotFound;
        ec = std::error_code(static_cast<int>(err), std::system_category());
        return EntryKind::Error;
    }

    const bool isDir = (attrs.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    const bool isReparse = (attrs.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    if (!isReparse)
        return isDir ? EntryKind::Directory : EntryKind::RegularFile;

    if (isWindowsDriveRoot(longPath.wstring()))
        return EntryKind::Directory;

    // Inspect the exact reparse tag via FindFirstFileW so we distinguish NTFS
    // symlinks (IO_REPARSE_TAG_SYMLINK) and directory junctions
    // (IO_REPARSE_TAG_MOUNT_POINT) from cloud placeholders such as OneDrive
    // (IO_REPARSE_TAG_CLOUD*, IO_REPARSE_TAG_ONEDRIVE).
    WIN32_FIND_DATAW findData{};
    HANDLE findHandle = ::FindFirstFileW(longPath.c_str(), &findData);
    if (findHandle != INVALID_HANDLE_VALUE)
    {
        ::FindClose(findHandle);
        const DWORD tag = findData.dwReserved0;
        const bool findIsDir = (findData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (tag == IO_REPARSE_TAG_MOUNT_POINT)
            return EntryKind::DirectorySymlinkOrJunction;
        if (tag == IO_REPARSE_TAG_SYMLINK)
            return findIsDir ? EntryKind::DirectorySymlinkOrJunction : EntryKind::FileSymlink;
        return findIsDir ? EntryKind::Directory : EntryKind::RegularFile;
    }

    // Fallback to std::filesystem::symlink_status if FindFirstFileW cannot query parent.
    std::error_code stEc;
    const auto status = std::filesystem::symlink_status(longPath, stEc);
    if (stEc)
    {
        ec = stEc;
        return EntryKind::Error;
    }
    if (status.type() == std::filesystem::file_type::junction)
        return EntryKind::DirectorySymlinkOrJunction;
    if (status.type() == std::filesystem::file_type::symlink)
        return isDir ? EntryKind::DirectorySymlinkOrJunction : EntryKind::FileSymlink;
    if (status.type() == std::filesystem::file_type::directory)
        return EntryKind::Directory;
    if (status.type() == std::filesystem::file_type::regular)
        return EntryKind::RegularFile;
    return EntryKind::Other;
#else
    struct stat lst
    {
    };
    if (::lstat(longPath.c_str(), &lst) != 0)
    {
        const int err = errno;
        if (err == ENOENT || err == ENOTDIR)
            return EntryKind::NotFound;
        ec = std::error_code(err, std::generic_category());
        return EntryKind::Error;
    }

    if (S_ISLNK(lst.st_mode))
    {
        struct stat targetSt
        {
        };
        if (::stat(longPath.c_str(), &targetSt) != 0)
        {
            // Broken symlink or symlink loop (ELOOP): refuse as unsafe link.
            return EntryKind::DirectorySymlinkOrJunction;
        }
        if (S_ISDIR(targetSt.st_mode))
            return EntryKind::DirectorySymlinkOrJunction;
        if (S_ISREG(targetSt.st_mode))
            return EntryKind::FileSymlink;
        return EntryKind::Other;
    }
    if (S_ISDIR(lst.st_mode))
        return EntryKind::Directory;
    if (S_ISREG(lst.st_mode))
        return EntryKind::RegularFile;
    return EntryKind::Other;
#endif
}

bool isStoredPathAbsolute(std::string_view storedPath)
{
#if defined(_WIN32)
    return isDriveAbsolute(storedPath) || isUncPath(storedPath);
#else
    return !storedPath.empty() && storedPath.front() == '/';
#endif
}

bool isRelativePathEscapingRoot(std::string_view storedPath)
{
    if (storedPath.empty() || isStoredPathAbsolute(storedPath))
        return false;

#if defined(_WIN32)
    // Reject drive-relative ("C:file.wav") and root-relative ("\file.wav", "/file.wav")
    // paths on Windows because they resolve outside the project directory.
    if (storedPath.front() == '/' || storedPath.front() == '\\')
        return true;
    if (storedPath.size() >= 2 &&
        ((storedPath[0] >= 'A' && storedPath[0] <= 'Z') || (storedPath[0] >= 'a' && storedPath[0] <= 'z')) &&
        storedPath[1] == ':')
        return true;
#endif

    int depth = 0;
    std::size_t pos = 0;
    while (pos < storedPath.size())
    {
        std::size_t next = storedPath.find_first_of("/\\", pos);
        if (next == std::string_view::npos)
            next = storedPath.size();
        const auto segment = storedPath.substr(pos, next - pos);
        pos = next + 1;

        if (segment.empty() || segment == ".")
            continue;
        if (segment == "..")
        {
            if (depth == 0)
                return true;
            --depth;
        }
        else
        {
            ++depth;
        }
    }
    return false;
}

bool isPathInsideOrEqual(const std::filesystem::path &candidate, const std::filesystem::path &parent)
{
    if (candidate.empty() || parent.empty())
        return false;

    const auto normCandidate = normalizeForComparison(candidate);
    const auto normParent = normalizeForComparison(parent);

    // Also test OS-level equivalence along existing ancestors of candidate.
    std::error_code ec;
    const auto longParent = toNativeLongPath(normParent);
    if (std::filesystem::exists(longParent, ec) && !ec)
    {
        auto cursor = normCandidate;
        while (!cursor.empty())
        {
            std::error_code eqEc;
            const auto longCursor = toNativeLongPath(cursor);
            if (std::filesystem::exists(longCursor, eqEc) && !eqEc)
            {
                if (std::filesystem::equivalent(longCursor, longParent, eqEc) && !eqEc)
                    return true;
            }
            auto up = cursor.parent_path();
            if (up == cursor)
                break;
            cursor = std::move(up);
        }
    }

    const auto candidateParts = splitComponents(normCandidate);
    const auto parentParts = splitComponents(normParent);
    if (candidateParts.size() < parentParts.size())
        return false;

    for (std::size_t i = 0; i < parentParts.size(); ++i)
    {
        if (!componentsEqual(candidateParts[i], parentParts[i]))
            return false;
    }
    return true;
}

bool isPathWithinDirectory(const std::filesystem::path &resolvedFile, const std::filesystem::path &rootDir)
{
    return isPathInsideOrEqual(resolvedFile, rootDir);
}

bool pathExistsLong(const std::filesystem::path &path, std::error_code &ec)
{
    return std::filesystem::exists(toNativeLongPath(path), ec);
}

bool isDirectoryLong(const std::filesystem::path &path, std::error_code &ec)
{
    return std::filesystem::is_directory(toNativeLongPath(path), ec);
}

bool isRegularFileLong(const std::filesystem::path &path, std::error_code &ec)
{
    return std::filesystem::is_regular_file(toNativeLongPath(path), ec);
}

bool canOpenFileForReadLong(const std::filesystem::path &path) noexcept
{
    if (path.empty())
        return false;
    try
    {
        const auto longPath = toNativeLongPath(path);
#if defined(_WIN32)
        const HANDLE handle =
            ::CreateFileW(longPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE)
            return false;
        BY_HANDLE_FILE_INFORMATION info{};
        const bool ok =
            ::GetFileInformationByHandle(handle, &info) != 0 && (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
        ::CloseHandle(handle);
        return ok;
#else
        const int fd = ::open(longPath.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
            return false;
        struct stat st
        {
        };
        const bool ok = ::fstat(fd, &st) == 0 && S_ISREG(st.st_mode);
        ::close(fd);
        return ok;
#endif
    }
    catch (...)
    {
        return false;
    }
}

bool isSymlinkLong(const std::filesystem::path &path, std::error_code &ec)
{
    return std::filesystem::is_symlink(toNativeLongPath(path), ec);
}

bool isDirectoryEmptyLong(const std::filesystem::path &dir, std::error_code &ec)
{
    std::filesystem::directory_iterator it(toNativeLongPath(dir), ec);
    if (ec)
        return false;
    return it == std::filesystem::directory_iterator{};
}

bool createDirectorySingleLong(const std::filesystem::path &dir, std::error_code &ec)
{
    return std::filesystem::create_directory(toNativeLongPath(dir), ec);
}

bool createDirectoriesLong(const std::filesystem::path &dir, std::error_code &ec)
{
    return std::filesystem::create_directories(toNativeLongPath(dir), ec);
}

bool removeFileLong(const std::filesystem::path &path, std::error_code &ec)
{
    return std::filesystem::remove(toNativeLongPath(path), ec);
}

#if defined(_WIN32)
namespace
{
std::optional<FileIdentity> identityFromHandle(HANDLE handle)
{
    BY_HANDLE_FILE_INFORMATION info{};
    FILE_BASIC_INFO basic{};
    if (!::GetFileInformationByHandle(handle, &info) ||
        !::GetFileInformationByHandleEx(handle, FileBasicInfo, &basic, sizeof(basic)))
        return std::nullopt;
    const auto join = [](DWORD high, DWORD low) { return (static_cast<std::uint64_t>(high) << 32) | low; };
    return FileIdentity{info.dwVolumeSerialNumber, join(info.nFileIndexHigh, info.nFileIndexLow),
                        join(info.nFileSizeHigh, info.nFileSizeLow), basic.LastWriteTime.QuadPart,
                        basic.ChangeTime.QuadPart};
}

HANDLE openEntryNoFollow(const std::filesystem::path &path, DWORD access, DWORD share)
{
    return ::CreateFileW(toNativeLongPath(path).c_str(), access, share, nullptr, OPEN_EXISTING,
                         FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
}
} // namespace
#else
namespace
{
FileIdentity identityFromStat(const struct stat &st)
{
#if defined(__APPLE__)
    const auto &modified = st.st_mtimespec;
    const auto &changed = st.st_ctimespec;
#else
    const auto &modified = st.st_mtim;
    const auto &changed = st.st_ctim;
#endif
    // Only compared for equality, so a date out of range may wrap around.
    const auto toNanoseconds = [](const struct timespec &time) {
        return static_cast<std::int64_t>(static_cast<std::uint64_t>(time.tv_sec) * 1'000'000'000 +
                                         static_cast<std::uint64_t>(time.tv_nsec));
    };
    return {static_cast<std::uint64_t>(st.st_dev), static_cast<std::uint64_t>(st.st_ino),
            static_cast<std::uint64_t>(st.st_size), toNanoseconds(modified), toNanoseconds(changed)};
}
} // namespace
#endif

namespace
{
template <class Action> struct AtExit
{
    Action action;
    ~AtExit()
    {
        action();
    }
};
template <class Action> AtExit(Action) -> AtExit<Action>;

// `read` fills a buffer and returns how many bytes it got, 0 at the end and a negative number on error.
template <class Read> bool startsLike(std::istream &original, Read read)
{
    std::vector<char> ours(64 * 1024), theirs(ours.size());
    for (;;)
    {
        const auto count = read(theirs.data(), theirs.size());
        if (count <= 0)
            return count == 0;
        original.read(ours.data(), static_cast<std::streamsize>(count));
        if (original.gcount() != static_cast<std::streamsize>(count) ||
            std::memcmp(ours.data(), theirs.data(), static_cast<std::size_t>(count)) != 0)
            return false;
    }
}
} // namespace

std::optional<FileIdentity> fileIdentityLong(const std::filesystem::path &path)
{
#if defined(_WIN32)
    const HANDLE handle =
        openEntryNoFollow(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE);
    if (handle == INVALID_HANDLE_VALUE)
        return std::nullopt;
    const auto identity = identityFromHandle(handle);
    ::CloseHandle(handle);
    return identity;
#else
    struct stat st
    {
    };
    if (::lstat(path.c_str(), &st) != 0)
        return std::nullopt;
    return identityFromStat(st);
#endif
}

bool removeFileIfSameLong(const std::filesystem::path &path, const FileIdentity &expected, std::istream &original)
{
#if defined(_WIN32)
    // Check and delete through one handle that lets nobody write to the main content.
    const HANDLE handle =
        openEntryNoFollow(path, GENERIC_READ | DELETE | FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_DELETE);
    if (handle == INVALID_HANDLE_VALUE)
        return false;
    const AtExit close{[handle] { ::CloseHandle(handle); }};
    bool removed = false;
    const auto read = [handle](char *buffer, std::size_t size) -> std::int64_t {
        DWORD count = 0;
        return ::ReadFile(handle, buffer, static_cast<DWORD>(size), &count, nullptr) ? std::int64_t{count} : -1;
    };
    // Once more after reading, because an alternate stream can still be written meanwhile.
    if (identityFromHandle(handle) == expected && startsLike(original, read) && identityFromHandle(handle) == expected)
    {
        // Read-only files refuse deletion, and a copy keeps the attribute of its source.
        FILE_BASIC_INFO basic{};
        if (::GetFileInformationByHandleEx(handle, FileBasicInfo, &basic, sizeof(basic)) &&
            (basic.FileAttributes & FILE_ATTRIBUTE_READONLY) != 0)
        {
            basic.FileAttributes = FILE_ATTRIBUTE_NORMAL;
            ::SetFileInformationByHandle(handle, FileBasicInfo, &basic, sizeof(basic));
        }
        FILE_DISPOSITION_INFO disposition{};
        disposition.DeleteFile = TRUE;
        removed = ::SetFileInformationByHandle(handle, FileDispositionInfo, &disposition, sizeof(disposition)) != 0;
    }
    return removed;
#else
    const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return false;
    const AtExit close{[fd] { ::close(fd); }};
    struct stat st
    {
    };
    const auto read = [fd](char *buffer, std::size_t size) -> std::int64_t {
        for (;;)
        {
            const auto count = ::read(fd, buffer, size);
            if (count >= 0 || errno != EINTR)
                return count;
        }
    };
    const bool same = ::fstat(fd, &st) == 0 && identityFromStat(st) == expected && startsLike(original, read);
    // Once more, because reading may have taken a while.
    return same && fileIdentityLong(path) == expected && ::unlink(path.c_str()) == 0;
#endif
}

std::uintmax_t removeAllLong(const std::filesystem::path &path, std::error_code &ec)
{
    return std::filesystem::remove_all(toNativeLongPath(path), ec);
}

std::optional<std::uint64_t> fileSizeLong(const std::filesystem::path &path, std::error_code &ec)
{
    const auto size = std::filesystem::file_size(toNativeLongPath(path), ec);
    if (ec)
        return std::nullopt;
    return static_cast<std::uint64_t>(size);
}

std::optional<std::filesystem::file_time_type> lastWriteTimeLong(const std::filesystem::path &path, std::error_code &ec)
{
    const auto ts = std::filesystem::last_write_time(toNativeLongPath(path), ec);
    if (ec)
        return std::nullopt;
    return ts;
}

bool copyFileLong(const std::filesystem::path &from, const std::filesystem::path &to, std::error_code &ec)
{
    const auto copy = toNativeLongPath(to);
    if (!std::filesystem::copy_file(toNativeLongPath(from), copy, std::filesystem::copy_options::none, ec))
        return false;
        // A copy that cannot be opened to write, because its source was read-only, is left for the system to finish.
#if defined(_WIN32)
    const HANDLE handle =
        ::CreateFileW(copy.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return true;
    const AtExit close{[handle] { ::CloseHandle(handle); }};
    if (!::FlushFileBuffers(handle))
        ec.assign(static_cast<int>(::GetLastError()), std::system_category());
#else
    const int fd = ::open(copy.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return true;
    const AtExit close{[fd] { ::close(fd); }};
    while (::fsync(fd) != 0)
        if (errno != EINTR)
        {
            ec.assign(errno, std::generic_category());
            break;
        }
#endif
    return !ec;
}
} // namespace deejai::storage
