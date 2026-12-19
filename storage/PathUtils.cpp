#include "PathUtils.h"

#include <algorithm>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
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

std::string pathToUtf8(const std::filesystem::path &path)
{
    const auto u8 = path.u8string();
    return std::string(reinterpret_cast<const char *>(u8.data()), u8.size());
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

bool createDirectoriesLong(const std::filesystem::path &dir, std::error_code &ec)
{
    return std::filesystem::create_directories(toNativeLongPath(dir), ec);
}

bool removeFileLong(const std::filesystem::path &path, std::error_code &ec)
{
    return std::filesystem::remove(toNativeLongPath(path), ec);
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
    return std::filesystem::copy_file(toNativeLongPath(from), toNativeLongPath(to), std::filesystem::copy_options::none,
                                      ec);
}
} // namespace deejai::storage
