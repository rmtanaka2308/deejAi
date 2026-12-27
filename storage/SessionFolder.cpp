#include "SessionFolder.h"

#include "Autosave.h"
#include "PathUtils.h"
#include "StorageTypes.h"

#include <algorithm>
#include <optional>
#include <system_error>
#include <vector>

namespace deejai::storage
{
namespace
{
// Empty if the folder could not be listed to the end.
std::optional<std::vector<std::filesystem::path>> entriesOf(const std::filesystem::path &dir)
{
    std::vector<std::filesystem::path> entries;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(toNativeLongPath(dir), ec), end; !ec && it != end; it.increment(ec))
        entries.push_back(it->path());
    if (ec)
        return std::nullopt;
    return entries;
}

// No projeto.json, which means that the person saved it, no recoverable backups/, and nothing that came from
// anywhere else. An empty backups/ or one whose newest valid copy has 0 songs can be cleaned safely (#236).
bool holdsOnlyWorkFiles(const std::filesystem::path &dir)
{
    const auto entries = entriesOf(dir);
    return entries && std::ranges::all_of(*entries, [](const std::filesystem::path &entry) {
               const auto name = tryPathToUtf8(entry.filename());
               if (name == kMediaDirName || name == kStemsDirName || name == kCacheDirName)
                   return true;
               if (name == kBackupsDirName)
                   return isCleanableUnsavedBackups(entry);
               return false;
           });
}

std::shared_ptr<FolderLock> createAndLock(const std::filesystem::path &dir)
{
    // Another window may be cleaning up, and it looks only at folders named with an id. This one gets its name
    // after the lock, which goes with it, so nobody ever takes it for an old one.
    auto unnamed = dir;
    unnamed += ".new";
    std::error_code ec;
    createDirectoriesLong(unnamed, ec);
    auto lock = FolderLock::acquire(unnamed, nullptr).lock;
    std::filesystem::rename(toNativeLongPath(unnamed), toNativeLongPath(dir), ec);
    if (!ec)
        return lock;
    // Something that looks into new folders, such as an antivirus, can hold it for a moment.
    removeFileLong(unnamed, ec);
    createDirectoriesLong(dir, ec);
    return FolderLock::acquire(dir, nullptr).lock;
}
} // namespace

SessionFolder::SessionFolder(const std::filesystem::path &dir, std::filesystem::path legacyRoot, bool deferCleanup)
    : root_(dir.parent_path()), legacyRoot_(std::move(legacyRoot)), lock_(createAndLock(dir))
{
    if (!deferCleanup)
        startCleanup();
}

void SessionFolder::startCleanup()
{
    if (cleaning_.joinable() || closing_)
        return;
    cleaning_ = std::thread([this] {
        try
        {
            removeOldSessions(root_, closing_);
            if (!closing_ && !legacyRoot_.empty() && legacyRoot_ != root_)
            {
                removeOldSessions(legacyRoot_, closing_);
                if (!closing_)
                {
                    std::error_code ec;
                    if (classifyEntryNoFollow(legacyRoot_, ec) == EntryKind::Directory && !ec)
                        std::filesystem::remove(toNativeLongPath(legacyRoot_), ec);
                }
            }
        }
        catch (...)
        {
            // Whatever is left waits for the next time the app opens.
        }
    });
}

SessionFolder::~SessionFolder()
{
    closing_ = true;
    if (cleaning_.joinable())
        cleaning_.join();
}

const std::shared_ptr<FolderLock> &SessionFolder::lock() const noexcept
{
    return lock_;
}

void removeOldSessions(const std::filesystem::path &root, const std::atomic<bool> &closing)
{
    for (const auto &dir : entriesOf(root).value_or(std::vector<std::filesystem::path>{}))
    {
        if (closing)
            return;
        const auto name = tryPathToUtf8(dir.filename());
        std::error_code ec;
        if (!name || !isValidUuid(*name) || classifyEntryNoFollow(dir, ec) != EntryKind::Directory)
            continue;
        // Looks inside only with the lock, because the window that had it may have just saved the project.
        const auto lock = FolderLock::acquire(dir, nullptr).lock;
        if (lock != nullptr && holdsOnlyWorkFiles(dir))
            removeAllLong(dir, ec);
    }
}
} // namespace deejai::storage
