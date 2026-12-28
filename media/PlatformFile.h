#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

namespace deejai::media::detail
{
// Prepends \\?\ (or \\?\UNC\) to normalized absolute paths on Windows so Win32
// APIs handle paths longer than MAX_PATH (260 chars) even when LongPathsEnabled
// is disabled in the registry. Identity on POSIX.
std::filesystem::path toNativeLongPath(const std::filesystem::path &path);

std::filesystem::path utf8ToPath(std::string_view utf8);
std::string pathToUtf8(const std::filesystem::path &path) noexcept;

// On Windows an antivirus may hold a new file for a moment. Repeats the action while it leaves an error, up to five
// times in a third of a second, and returns the last one.
std::error_code retry(const std::function<void(std::error_code &)> &action);

enum class PathStatus
{
    NotFound,
    Exists,
    Error,
};

// Inspects path without following symlinks so broken symlinks at a destination
// are detected as existing and never silently overwritten.
PathStatus inspectPathNoFollow(const std::filesystem::path &path, std::string &errorMessage);

struct FileUse
{
    std::uint64_t size = 0;
    // The later of the access and modification times. Only good for comparing one file with another.
    std::int64_t lastUse = 0;
};

// Empty for what is not a regular file, links included.
std::optional<FileUse> inspectFileUse(const std::filesystem::path &path) noexcept;

// Writes the access time ourselves, because many systems do not update it on their own. The modification time stays as
// it is. Does nothing when the file is gone or cannot be changed.
// Call it after closing the file: when someone reads it, the system may write its own access time over this one, from a
// clock that is up to a tick behind (1 to 16 ms on Windows), and the file would look older than one used before it.
void markFileUsed(const std::filesystem::path &path) noexcept;

// Shows to other calls, in this and in other processes, that this one is writing in a folder. The system forgets it
// when the process dies.
class FolderPresence
{
  public:
    // Calls whenAlone when nobody else is there. Everyone who arrives in the meantime sees this one.
    FolderPresence(const std::filesystem::path &folder, const std::function<void()> &whenAlone);
    ~FolderPresence();

    FolderPresence(const FolderPresence &) = delete;
    FolderPresence &operator=(const FolderPresence &) = delete;

  private:
#if defined(_WIN32)
    void *event_ = nullptr;
#else
    int fd_ = -1;
#endif
};

// Read-only native handle over a regular file. Keeps the exact inode/handle open
// so probing, decoding, and SHA-256 hashing all observe the same file object.
class SourceFile
{
  public:
    SourceFile() = default;
    ~SourceFile();

    SourceFile(const SourceFile &) = delete;
    SourceFile &operator=(const SourceFile &) = delete;
    SourceFile(SourceFile &&other) noexcept;
    SourceFile &operator=(SourceFile &&other) noexcept;

    bool open(const std::filesystem::path &path, std::string &errorMessage);
    void close() noexcept;

    bool isOpen() const noexcept;
    // Whether open() or read() just failed only because another program has the file for itself. Never on Linux.
    bool heldByAnother() const noexcept
    {
        return held_;
    }
    std::uint64_t size() const noexcept
    {
        return size_;
    }

    // Returns true on success (bytesRead == 0 indicates EOF), false on I/O error.
    bool read(void *buffer, std::size_t maxBytes, std::size_t &bytesRead, std::string &errorMessage);

    // whence uses SEEK_SET, SEEK_CUR, or SEEK_END.
    bool seek(std::int64_t offset, int whence, std::int64_t &newPosition, std::string &errorMessage);

  private:
#if defined(_WIN32)
    void *handle_ = nullptr;
#else
    int fd_ = -1;
#endif
    std::uint64_t size_ = 0;
    bool held_ = false;
};

enum class PublishStatus
{
    Ok,
    AlreadyExists,
    IoError,
};

// Whether AtomicTempFile waits for the storage device before publish returns.
enum class Durability
{
    // Confirms the data and the directory entry on the device, so a power cut cannot undo the publish.
    // The default, for anything the user would lose.
    Durable,
    // Leaves the data to the operating system's cache. A power cut may lose or damage the file,
    // so use it only for files the application rebuilds by itself.
    Rebuildable,
};

// Tests set it to learn which files waited for the storage device, each by the path it was created for. Called on the
// thread that waited.
inline std::atomic<void (*)(const std::filesystem::path &)> onDeviceWait = nullptr;

// RAII temporary output file created exclusively (CREATE_NEW / O_EXCL) in the
// target's parent directory. Always deletes itself on destruction unless
// publishing succeeds, so errors, cancellations, and exceptions never
// leave stray files or touch pre-existing files.
class AtomicTempFile
{
  public:
    explicit AtomicTempFile(Durability durability = Durability::Durable);
    ~AtomicTempFile();

    AtomicTempFile(const AtomicTempFile &) = delete;
    AtomicTempFile &operator=(const AtomicTempFile &) = delete;

    Durability durability() const noexcept
    {
        return durability_;
    }

    bool createForTarget(const std::filesystem::path &targetPath, std::optional<std::uint64_t> failWriteAfterBytes,
                         std::string &errorMessage);

    bool writeAll(const void *data, std::size_t size, std::string &errorMessage);
    bool seekToStart(std::string &errorMessage);
    bool flushAndClose(std::string &errorMessage);

    PublishStatus publishNoOverwrite(const std::filesystem::path &targetPath, std::string &errorMessage);

    // Replaces the target in one step: whoever opens it sees the old file or the new one, whole.
    PublishStatus publishReplacing(const std::filesystem::path &targetPath, std::string &errorMessage);

    void discard() noexcept;

    const std::filesystem::path &tempPath() const noexcept
    {
        return tempPath_;
    }

  private:
    PublishStatus publish(const std::filesystem::path &targetPath, bool replace, std::string &errorMessage);
    void closeHandle() noexcept;
    void removeTempIfCreated() noexcept;

#if defined(_WIN32)
    void *handle_ = nullptr;
#else
    int fd_ = -1;
#endif
    std::filesystem::path tempPath_;
    std::filesystem::path targetPath_;
    std::filesystem::path parentDir_;
    Durability durability_ = Durability::Durable;
    bool created_ = false;
    bool published_ = false;
    std::uint64_t totalWritten_ = 0;
    std::optional<std::uint64_t> failWriteAfterBytes_;
};
} // namespace deejai::media::detail
