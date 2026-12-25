#pragma once

#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <optional>
#include <string>
#include <string_view>

namespace deejai::storage
{
enum class EntryKind
{
    NotFound,
    RegularFile,
    Directory,
    FileSymlink,
    DirectorySymlinkOrJunction,
    Other,
    Error,
};

std::filesystem::path utf8ToPath(std::string_view utf8);

// Non-throwing UTF-8 conversion. Returns std::nullopt if the native filename
// contains invalid UTF-16 surrogates (Windows) or invalid UTF-8 bytes (POSIX).
std::optional<std::string> tryPathToUtf8(const std::filesystem::path &path) noexcept;

// Non-throwing UTF-8 conversion for diagnostics/paths; falls back to lossy
// replacement on invalid native encodings instead of throwing.
std::string pathToUtf8(const std::filesystem::path &path) noexcept;

// Resolves `path` to a normalized absolute path immediately (immune to later
// current working directory changes). Returns std::nullopt on empty or invalid path.
std::optional<std::filesystem::path> resolveAbsolutePath(const std::filesystem::path &path, std::error_code &ec);

// On Windows, prepends \\?\ (or \\?\UNC\) to a normalized absolute path so Win32
// and MSVC std::filesystem calls support paths beyond MAX_PATH (260 chars) even
// when LongPathsEnabled is not set in the registry. Identity on POSIX.
std::filesystem::path toNativeLongPath(const std::filesystem::path &path);

// Inspects `path` without following symlinks or NTFS directory junctions.
// On Windows, checks reparse tags explicitly (IO_REPARSE_TAG_SYMLINK and
// IO_REPARSE_TAG_MOUNT_POINT) so OneDrive / Cloud Files reparse points are
// classified as normal files/directories and never falsely rejected.
EntryKind classifyEntryNoFollow(const std::filesystem::path &path, std::error_code &ec);

// Returns true if `storedPath` is an absolute path on the current platform.
bool isStoredPathAbsolute(std::string_view storedPath);

// Returns true if a non-absolute `storedPath` escapes the project root via `..`,
// drive-relative syntax (e.g., "C:foo"), or Windows root-relative syntax ("\foo").
bool isRelativePathEscapingRoot(std::string_view storedPath);

// Returns true if `candidate` is equal to `parent` or resides inside `parent`,
// accounting for `..`, case sensitivity on Windows, and existing symlinks/junctions.
bool isPathInsideOrEqual(const std::filesystem::path &candidate, const std::filesystem::path &parent);

// Returns true if `resolvedFile` (which may be a symlink) stays within `rootDir`.
bool isPathWithinDirectory(const std::filesystem::path &resolvedFile, const std::filesystem::path &rootDir);

bool pathExistsLong(const std::filesystem::path &path, std::error_code &ec);
bool isDirectoryLong(const std::filesystem::path &path, std::error_code &ec);
bool isRegularFileLong(const std::filesystem::path &path, std::error_code &ec);
// Returns true iff `path` exists as a regular file and can actually be opened for reading.
bool canOpenFileForReadLong(const std::filesystem::path &path) noexcept;
bool isSymlinkLong(const std::filesystem::path &path, std::error_code &ec);
bool isDirectoryEmptyLong(const std::filesystem::path &dir, std::error_code &ec);
bool createDirectorySingleLong(const std::filesystem::path &dir, std::error_code &ec);
bool createDirectoriesLong(const std::filesystem::path &dir, std::error_code &ec);
bool removeFileLong(const std::filesystem::path &path, std::error_code &ec);

// Tells one file from another that later takes the same path, or from itself after someone edits it.
struct FileIdentity
{
    std::uint64_t volume = 0;
    std::uint64_t index = 0;
    std::uint64_t size = 0;
    std::int64_t modified = 0;
    std::int64_t changed = 0; // Set by the file system; restoring the modified date does not restore it.

    bool operator==(const FileIdentity &) const = default;
};

// Neither function follows symlinks. std::nullopt if the file cannot be inspected.
std::optional<FileIdentity> fileIdentityLong(const std::filesystem::path &path);

// Deletes the file at `path` only if it is still the one described by `expected` and holds nothing that is
// not in `original`. Dates alone are not enough: on Windows a program can restore all of them. An incomplete
// copy, which holds only the start of `original`, is deleted too.
bool removeFileIfSameLong(const std::filesystem::path &path, const FileIdentity &expected, std::istream &original);
std::uintmax_t removeAllLong(const std::filesystem::path &path, std::error_code &ec);
std::optional<std::uint64_t> fileSizeLong(const std::filesystem::path &path, std::error_code &ec);
std::optional<std::filesystem::file_time_type> lastWriteTimeLong(const std::filesystem::path &path,
                                                                 std::error_code &ec);
// Never replaces a file. Returns when the disk has the whole copy, so it survives a power cut.
bool copyFileLong(const std::filesystem::path &from, const std::filesystem::path &to, std::error_code &ec);
} // namespace deejai::storage
