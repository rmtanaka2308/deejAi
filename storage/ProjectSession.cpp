#include "ProjectSession.h"

#include "Autosave.h"
#include "FolderLock.h"
#include "PathUtils.h"
#include "ProjectCodec.h"
#include "StemsFolder.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <exception>
#include <fstream>
#include <future>
#include <istream>
#include <map>
#include <memory>
#include <mutex>
#include <regex>
#include <set>
#include <sstream>
#include <thread>
#include <utility>

namespace deejai
{
namespace
{
using namespace storage;

struct CompletionQueue
{
    std::mutex mutex;
    std::deque<std::function<void()>> items;

    void push(std::function<void()> fn)
    {
        std::lock_guard<std::mutex> lock(mutex);
        items.push_back(std::move(fn));
    }

    // Callers hold a shared_ptr<CompletionQueue> on the stack so even if a
    // callback destroys ProjectSession, draining remaining tombstoned tasks
    // stays memory-safe. One at a time: a callback may throw or drain again, and
    // the ones after it must still be in the queue.
    void drain()
    {
        for (;;)
        {
            std::function<void()> fn;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (items.empty())
                    break;
                fn = std::move(items.front());
                items.pop_front();
            }
            if (fn)
                fn();
        }
    }
};

class SerialIoWorker
{
  public:
    SerialIoWorker() : thread_([this] { run(); })
    {
    }

    ~SerialIoWorker()
    {
        stopAndJoin();
    }

    SerialIoWorker(const SerialIoWorker &) = delete;
    SerialIoWorker &operator=(const SerialIoWorker &) = delete;

    void enqueue(std::function<void()> task)
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_)
                return;
            tasks_.push_back(std::move(task));
        }
        cv_.notify_one();
    }

    void waitIdle()
    {
        std::unique_lock<std::mutex> lock(mutex_);
        idleCv_.wait(lock, [this] { return tasks_.empty() && inFlight_ == 0; });
    }

    void stopAndJoin()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (joined_)
                return;
            stopping_ = true;
        }
        cv_.notify_all();
        if (thread_.joinable())
            thread_.join();
        std::lock_guard<std::mutex> lock(mutex_);
        joined_ = true;
    }

  private:
    void run()
    {
        for (;;)
        {
            std::function<void()> task;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait(lock, [this] { return !tasks_.empty() || stopping_; });
                if (tasks_.empty())
                {
                    if (stopping_)
                        return;
                    continue;
                }
                task = std::move(tasks_.front());
                tasks_.pop_front();
                ++inFlight_;
            }

            try
            {
                if (task)
                    task();
            }
            catch (...)
            {
                // Individual tasks already convert exceptions to StorageError;
                // this final guard prevents std::terminate() on the worker thread.
            }
            // It may hold the lock of a folder, which has to be free for whoever waits for this queue.
            task = nullptr;

            {
                std::lock_guard<std::mutex> lock(mutex_);
                --inFlight_;
                if (tasks_.empty() && inFlight_ == 0)
                    idleCv_.notify_all();
            }
        }
    }

    std::mutex mutex_;
    std::condition_variable cv_;
    std::condition_variable idleCv_;
    std::deque<std::function<void()>> tasks_;
    bool stopping_ = false;
    bool joined_ = false;
    std::size_t inFlight_ = 0;
    std::thread thread_;
};

// Records every single file and directory actually created by one operation so
// rollback can undo ONLY our own creations in reverse order without ever calling
// recursive remove_all() (which could wipe third-party files created concurrently).
// Rolls back on destruction unless committed, so early returns and exceptions are covered.
struct CreationTracker
{
    CreationTracker() = default;
    CreationTracker(const CreationTracker &) = delete;
    CreationTracker &operator=(const CreationTracker &) = delete;

    ~CreationTracker()
    {
        if (committed)
            return;
        try
        {
            rollback();
        }
        catch (...)
        {
            // Leaving a file behind is safer than terminating the app.
        }
    }

    void commit() noexcept
    {
        committed = true;
    }

    // What we wrote to the file, read again only if it has to be undone.
    using OpenOriginal = std::function<std::unique_ptr<std::istream>()>;

    struct Entry
    {
        std::filesystem::path path;
        std::optional<FileIdentity> file; // Empty for directories.
        OpenOriginal original;
    };

    std::vector<Entry> entries;
    bool committed = false;

    void recordFile(std::filesystem::path path, OpenOriginal original)
    {
        // A file we cannot identify is left alone: a leftover is better than deleting someone else's.
        if (auto identity = fileIdentityLong(path))
            entries.push_back({std::move(path), identity, std::move(original)});
    }

    void recordDirectory(std::filesystem::path path)
    {
        entries.push_back({std::move(path), std::nullopt, {}});
    }

    OperationResult createSingleDir(const std::filesystem::path &dir)
    {
        std::error_code ec;
        const bool created = createDirectorySingleLong(dir, ec);
        if (ec)
        {
            return OperationResult::failure(
                {StorageErrorCode::IoError, pathToUtf8(dir), "Failed to create directory: " + ec.message()});
        }
        if (created)
            recordDirectory(dir);
        return OperationResult::success();
    }

    // For folders inside a target that started empty: one that already exists was put there by
    // another program, and could even be a junction leading out of the project.
    OperationResult createOwnDir(const std::filesystem::path &dir)
    {
        const auto before = entries.size();
        auto created = createSingleDir(dir);
        if (created && entries.size() == before)
        {
            return OperationResult::failure({StorageErrorCode::TargetNotEmpty, pathToUtf8(dir),
                                             "Destination folder was created by another program"});
        }
        return created;
    }

    OperationResult createDirChain(const std::filesystem::path &targetDir)
    {
        std::vector<std::filesystem::path> missing;
        auto cursor = targetDir;
        while (!cursor.empty())
        {
            std::error_code ec;
            const auto kind = classifyEntryNoFollow(cursor, ec);
            if (kind == EntryKind::Error)
            {
                return OperationResult::failure(
                    {StorageErrorCode::IoError, pathToUtf8(cursor), "Failed to inspect directory: " + ec.message()});
            }
            if (kind != EntryKind::NotFound)
                break;
            missing.push_back(cursor);
            auto parent = cursor.parent_path();
            if (parent == cursor)
                break;
            cursor = std::move(parent);
        }

        for (auto it = missing.rbegin(); it != missing.rend(); ++it)
        {
            if (auto r = createSingleDir(*it); !r)
                return r;
        }
        return OperationResult::success();
    }

    void rollback() const
    {
        for (auto it = entries.rbegin(); it != entries.rend(); ++it)
        {
            std::error_code ec;
            if (!it->file.has_value())
            {
                // Non-recursive removal ONLY if empty: never deletes third-party files.
                if (isDirectoryEmptyLong(it->path, ec) && !ec)
                    removeFileLong(it->path, ec);
            }
            else
            {
                if (const auto original = it->original(); original && *original)
                    removeFileIfSameLong(it->path, *it->file, *original);
            }
        }
    }
};

// A failed publish normally leaves no file of ours, and an existing one belongs to another program.
// The exception is a file that went live but whose directory entry could not be confirmed on disk.
void recordPublishedFile(CreationTracker &tracker, const std::filesystem::path &file, const std::string &content,
                         const OperationResult &written)
{
    if (written.error.has_value() && written.error->code == StorageErrorCode::SwapCompletedWithoutDirSync)
        tracker.recordFile(file, [content] { return std::make_unique<std::istringstream>(content); });
}

// What the session holds of a project folder.
struct BoundFolder
{
    std::shared_ptr<FolderLock> lock; // Empty where the system cannot lock folders.
    std::string projectFile;          // projeto.json as this session last read or wrote it.
};

// What the saves of a session already know about the stems.
struct SavedStems
{
    std::function<std::optional<std::string>(const std::filesystem::path &)> folderOf;
    // By the id of the media. Its file never changes, and reading it whole takes time.
    std::map<Id, std::string> folders;
    // Where each one was put. The cache of the project may have deleted it since, and it does not come back by itself.
    std::set<std::filesystem::path> brought;
};

// Only the I/O worker uses this. The message thread touches it just to switch projects, when no task is queued. The
// exception is Impl::replace(), which does not wait: it leaves this one to the tasks of the old project.
struct FolderBinding
{
    bool canLock = true;
    BoundFolder current;
    BoundFolder next; // The project just read or written, until the session switches to it.
    SavedStems stems;
};

// Fills `lock`, or leaves it as it was where the system cannot lock the folder: the project still opens, because
// refusing would keep people from their own work, and saving still compares projeto.json.
OperationResult lockFolder(const std::filesystem::path &dir, const FolderBinding &binding,
                           std::shared_ptr<FolderLock> &lock)
{
    if (!binding.canLock)
        return OperationResult::success();
    auto attempt = FolderLock::acquire(dir, binding.current.lock);
    if (attempt.inUse)
    {
        return OperationResult::failure(
            {StorageErrorCode::ProjectInUse, pathToUtf8(dir),
             "Este projeto já está aberto em outra janela do deejAi. Feche-a e tente de novo, ou escolha outra "
             "pasta."});
    }
    if (attempt.lock)
        lock = std::move(attempt.lock);
    return OperationResult::success();
}

StorageError changedOnDisk(const std::filesystem::path &projectFile)
{
    return {StorageErrorCode::ProjectChangedOnDisk, pathToUtf8(projectFile),
            "O arquivo deste projeto foi mudado por outro programa ou em outro computador. Para não apagar essa "
            "mudança, nada foi salvo. Você pode salvar o seu trabalho em outra pasta, abrir o projeto de novo para "
            "ficar com a outra versão ou salvar por cima dela."};
}

// Compares the whole file, because a program can change it and keep both its size and its date.
std::optional<StorageError> findOutsideChange(const std::filesystem::path &projectFile, const std::string &known,
                                              const std::string &ours)
{
    const auto onDisk = readFileBounded(projectFile, kMaxProjectFileBytes);
    if (onDisk)
    {
        // Replacing a file by an equal one loses nothing.
        if (onDisk.content == known || onDisk.content == ours)
            return std::nullopt;
        return changedOnDisk(projectFile);
    }
    if (onDisk.error->code == StorageErrorCode::FileTooLarge)
        return changedOnDisk(projectFile);
    std::error_code ec;
    if (!pathExistsLong(projectFile, ec) && !ec)
        return std::nullopt; // It vanished during the save, so there is nothing to lose.
    return onDisk.error;     // Without reading it there is no way to tell.
}

// The caller declares `lock` before `tracker`, so the folder stays locked during the rollback.
OperationResult prepareEmptyTargetDir(const std::filesystem::path &targetDir, CreationTracker &tracker,
                                      const FolderBinding &binding, std::shared_ptr<FolderLock> &lock)
{
    if (targetDir.empty())
        return OperationResult::failure({StorageErrorCode::InvalidPath, {}, "Target project directory is empty"});

    const auto targetUtf8 = pathToUtf8(targetDir);
    std::error_code ec;
    const bool exists = pathExistsLong(targetDir, ec);
    if (ec)
    {
        return OperationResult::failure(
            {StorageErrorCode::IoError, targetUtf8, "Failed to inspect target directory: " + ec.message()});
    }

    if (exists)
    {
        if (!isDirectoryLong(targetDir, ec) || ec)
        {
            return OperationResult::failure(
                {StorageErrorCode::TargetNotEmpty, targetUtf8, "Target path exists and is not a directory"});
        }
    }
    else if (auto created = tracker.createDirChain(targetDir); !created)
    {
        return created;
    }

    // Before looking inside: a project open elsewhere is "in use", not just "not empty".
    if (auto locked = lockFolder(targetDir, binding, lock); !locked)
        return locked;

    const bool empty = isDirectoryEmptyLong(targetDir, ec);
    if (ec)
    {
        return OperationResult::failure(
            {StorageErrorCode::IoError, targetUtf8, "Failed to read target directory: " + ec.message()});
    }
    if (!empty)
    {
        return OperationResult::failure(
            {StorageErrorCode::TargetNotEmpty, targetUtf8, "Target project directory is not empty"});
    }
    return OperationResult::success();
}

std::vector<MissingMedia> scanMissingMedia(const std::filesystem::path &projectDir, const ProjectSnapshot &snapshot)
{
    std::vector<MissingMedia> missing;
    for (const auto &item : snapshot.media)
    {
        if (isStoredPathAbsolute(item.path))
        {
            const auto resolved = utf8ToPath(item.path);
            std::error_code ec;
            if (!isRegularFileLong(resolved, ec) || ec || !canOpenFileForReadLong(resolved))
                missing.push_back(MissingMedia{item.id, item.path, resolved});
            continue;
        }

        if (isRelativePathEscapingRoot(item.path))
        {
            // Never probe outside the project directory for escaping relative paths.
            missing.push_back(MissingMedia{item.id, item.path, {}});
            continue;
        }

        const auto resolved = (projectDir / utf8ToPath(item.path)).lexically_normal();
        std::error_code ec;
        const bool exists = isRegularFileLong(resolved, ec) && !ec;
        if (!exists || !isPathWithinDirectory(resolved, projectDir) || !canOpenFileForReadLong(resolved))
            missing.push_back(MissingMedia{item.id, item.path, resolved});
    }
    return missing;
}

std::optional<StorageError> checkMediaPathsForSaveAs(const ProjectSnapshot &snapshot)
{
    for (std::size_t i = 0; i < snapshot.media.size(); ++i)
    {
        const auto &item = snapshot.media[i];
        if (isStoredPathAbsolute(item.path))
            continue;
        if (isRelativePathEscapingRoot(item.path))
        {
            return StorageError{StorageErrorCode::PathEscapesProject, "media[" + std::to_string(i) + "].path",
                                "Relative media path escapes project directory: " + item.path};
        }
    }
    return std::nullopt;
}

using CopyFileHook = std::function<OperationResult(const std::filesystem::path &, const std::filesystem::path &)>;

// The app expects nothing at `to`, so anything already there belongs to another program.
OperationResult copyFileSafe(const std::filesystem::path &from, const std::filesystem::path &to,
                             CreationTracker &tracker, const AtomicWriteOptions &atomicOpts,
                             const CopyFileHook &copyFileHook)
{
    std::error_code ec;
    if (classifyEntryNoFollow(to, ec) != EntryKind::NotFound)
    {
        return OperationResult::failure(
            {StorageErrorCode::TargetNotEmpty, pathToUtf8(to), "Destination file was created by another program"});
    }

    OperationResult copied = OperationResult::success();
    bool createdByOther = false;
    if (copyFileHook)
    {
        copied = copyFileHook(from, to);
    }
    else
    {
        AtomicWriteOptions mediaOpts = atomicOpts;
        mediaOpts.replaceMode = ReplaceMode::FailIfExists;
        mediaOpts.confirmReplace = {};
        copied = atomicCopyFile(from, to, mediaOpts);
        createdByOther = copied.error.has_value() && copied.error->code == StorageErrorCode::TargetNotEmpty;
    }

    std::error_code existsEc;
    if (!createdByOther && pathExistsLong(to, existsEc) && !existsEc)
        tracker.recordFile(
            to, [from] { return std::make_unique<std::ifstream>(toNativeLongPath(from), std::ios::binary); });
    return copied;
}

// What the app is still writing, or stopped writing halfway. It gets its real name when it is whole.
bool isUnfinishedFile(const std::filesystem::path &fileName)
{
    return isOwnedMediaTempFileName(tryPathToUtf8(fileName).value_or(""));
}

OperationResult copySubtreeSafe(const std::filesystem::path &srcDir, const std::filesystem::path &dstDir,
                                const std::filesystem::path &sourceRoot, CreationTracker &tracker,
                                const AtomicWriteOptions &atomicOpts, const CopyFileHook &copyFileHook)
{
    std::error_code ec;
    const auto rootKind = classifyEntryNoFollow(srcDir, ec);
    if (rootKind == EntryKind::NotFound)
        return OperationResult::success();
    if (rootKind == EntryKind::Error)
    {
        return OperationResult::failure(
            {StorageErrorCode::IoError, pathToUtf8(srcDir), "Failed to access source folder: " + ec.message()});
    }
    if (rootKind == EntryKind::DirectorySymlinkOrJunction || rootKind == EntryKind::FileSymlink)
    {
        return OperationResult::failure({StorageErrorCode::PathEscapesProject, pathToUtf8(srcDir),
                                         "Directory symlink or junction is not allowed inside project assets"});
    }
    if (rootKind != EntryKind::Directory)
    {
        return OperationResult::failure(
            {StorageErrorCode::IoError, pathToUtf8(srcDir), "Expected a directory while copying project assets"});
    }

    const auto longSrc = toNativeLongPath(srcDir);
    std::filesystem::directory_iterator it(longSrc, ec);
    if (ec)
    {
        return OperationResult::failure(
            {StorageErrorCode::IoError, pathToUtf8(srcDir), "Failed to list source subfolder: " + ec.message()});
    }

    const std::filesystem::directory_iterator end;
    for (; !ec && it != end; it.increment(ec))
    {
        // Copy using the native filename directly without UTF-8 conversion so
        // arbitrary valid OS filenames never throw on conversion.
        const auto nativeName = it->path().filename();
        if (isUnfinishedFile(nativeName))
            continue;
        const auto childSrc = srcDir / nativeName;
        const auto childDst = dstDir / nativeName;

        std::error_code kindEc;
        const auto kind = classifyEntryNoFollow(childSrc, kindEc);
        if (kind == EntryKind::Error)
        {
            return OperationResult::failure(
                {StorageErrorCode::IoError, pathToUtf8(childSrc), "Failed to inspect entry: " + kindEc.message()});
        }
        if (kind == EntryKind::DirectorySymlinkOrJunction)
        {
            return OperationResult::failure({StorageErrorCode::PathEscapesProject, pathToUtf8(childSrc),
                                             "Directory symlink or junction is not allowed inside media/stems"});
        }
        if (kind == EntryKind::FileSymlink)
        {
            std::error_code targetEc;
            const auto resolved = std::filesystem::canonical(toNativeLongPath(childSrc), targetEc);
            if (targetEc || !isPathWithinDirectory(resolved, sourceRoot))
            {
                return OperationResult::failure({StorageErrorCode::PathEscapesProject, pathToUtf8(childSrc),
                                                 "File symlink target escapes source project directory"});
            }
        }

        if (kind == EntryKind::Directory)
        {
            if (auto own = tracker.createOwnDir(childDst); !own)
                return own;
            if (auto sub = copySubtreeSafe(childSrc, childDst, sourceRoot, tracker, atomicOpts, copyFileHook); !sub)
                return sub;
        }
        else if (kind == EntryKind::RegularFile || kind == EntryKind::FileSymlink)
        {
            if (auto copied = copyFileSafe(childSrc, childDst, tracker, atomicOpts, copyFileHook); !copied)
                return copied;
        }
    }
    if (ec)
    {
        return OperationResult::failure({StorageErrorCode::IoError, pathToUtf8(srcDir),
                                         "Failed while iterating source subfolder: " + ec.message()});
    }

    return OperationResult::success();
}

// Copies the songs that the project uses and that are not in its folder yet, from the other folders where it was. That
// is every song on the first save, and later only those that were still being read when the project moved. One that is
// nowhere stays missing.
OperationResult bringSongs(const std::filesystem::path &projectDir, const std::vector<std::filesystem::path> &places,
                           const ProjectSnapshot &snap, CreationTracker &tracker, const AtomicWriteOptions &atomicOpts,
                           const CopyFileHook &copyFileHook)
{
    for (const auto &item : snap.media)
    {
        std::error_code ec;
        const auto name = utf8ToPath(item.path);
        const auto target = (projectDir / name).lexically_normal();
        if (isStoredPathAbsolute(item.path) || isRelativePathEscapingRoot(item.path) || pathExistsLong(target, ec))
            continue;
        const auto place = std::ranges::find_if(places, [&](const std::filesystem::path &dir) {
            return dir != projectDir && isRegularFileLong(dir / name, ec) && isPathWithinDirectory(dir / name, dir);
        });
        if (place == places.end())
            continue;
        if (!isDirectoryLong(projectDir, ec))
        {
            return OperationResult::failure(
                {StorageErrorCode::IoError, pathToUtf8(projectDir), "Project directory is missing or inaccessible"});
        }
        if (!isPathInsideOrEqual(target.parent_path(), projectDir))
        {
            return OperationResult::failure({StorageErrorCode::PathEscapesProject, pathToUtf8(target),
                                             "Directory symlink or junction is not allowed inside media/stems"});
        }
        if (auto created = tracker.createDirChain(target.parent_path()); !created)
            return created;
        if (auto copied = copyFileSafe(*place / name, target, tracker, atomicOpts, copyFileHook); !copied)
            return copied;
    }
    return OperationResult::success();
}

// Copies one item of the stems/ of a project into the one of another. A folder shows up whole or not at all, because a
// separation may take the song out in the middle of the copy, and half of it would look ready.
bool bringStems(const std::filesystem::path &from, const std::filesystem::path &stemsDir,
                const std::filesystem::path &sourceRoot, const AtomicWriteOptions &atomicOpts,
                const CopyFileHook &copyFileHook)
{
    std::error_code ec;
    const auto to = stemsDir / from.filename();
    if (classifyEntryNoFollow(to, ec) != EntryKind::NotFound)
        return false;
    const auto kind = classifyEntryNoFollow(from, ec);
    CreationTracker tracker;
    if (kind == EntryKind::RegularFile || (kind == EntryKind::FileSymlink && isPathWithinDirectory(from, sourceRoot)))
    {
        const auto copied = copyFileSafe(from, to, tracker, atomicOpts, copyFileHook);
        if (copied)
            tracker.commit();
        return copied.ok;
    }
    if (kind != EntryKind::Directory)
        return false;

    auto id = generateId();
    std::erase(id, '-');
    // The cache of stems deletes a folder with this name, if the app closes before the end.
    const auto unfinished = stemsDir / utf8ToPath(".deejai-media-" + id + ".tmp");
    if (!createDirectorySingleLong(unfinished, ec))
        return false;
    // Nobody else knows the name, so everything inside is ours, and goes away below even without its original.
    tracker.commit();
    struct Clean
    {
        const std::filesystem::path &dir;
        ~Clean()
        {
            std::error_code ignored;
            removeAllLong(dir, ignored);
        }
    } clean{unfinished};
    // When the song leaves, its files may also end before the copy does, without an error.
    if (!copySubtreeSafe(from, unfinished, sourceRoot, tracker, atomicOpts, copyFileHook) ||
        classifyEntryNoFollow(from, ec) != EntryKind::Directory)
        return false;
    std::filesystem::rename(toNativeLongPath(unfinished), toNativeLongPath(to), ec);
    return !ec;
}

// The songs that are in the queue or that the mix plays. The project also knows those that left, for an undo.
std::vector<const MediaItem *> songsInUse(const ProjectSnapshot &snap)
{
    std::set<Id> used;
    for (const auto &entry : snap.queue)
        if (entry.mediaId)
            used.insert(*entry.mediaId);
    for (const auto &track : snap.tracks)
        for (const auto &clip : track.clips)
            used.insert(clip.mediaId);
    std::vector<const MediaItem *> songs;
    for (const auto &item : snap.media)
        if (used.contains(item.id) && !isStoredPathAbsolute(item.path) && !isRelativePathEscapingRoot(item.path))
            songs.push_back(&item);
    return songs;
}

// What was separated from the songs, which takes minutes to do again. Everything in the stems/ of `chosenDir`, a folder
// of the person, and from the other places only what is of the songs in use. Like the caches below, nothing here fails
// a save, and it comes after projeto.json, so that a slow disk does not put the save itself at risk.
void bringAllStems(const std::filesystem::path &projectDir, const std::vector<std::filesystem::path> &places,
                   const std::optional<std::filesystem::path> &chosenDir, const ProjectSnapshot &snap,
                   const AtomicWriteOptions &atomicOpts, const CopyFileHook &copyFileHook, SavedStems &known) noexcept
{
    try
    {
        const auto stemsDir = projectDir / utf8ToPath(kStemsDirName);
        std::error_code ec;
        const auto isFolder = [&](const std::filesystem::path &dir) {
            return classifyEntryNoFollow(dir, ec) == EntryKind::Directory;
        };
        // From the newest place, where the person last had the project.
        for (auto place = places.rbegin(); place != places.rend(); ++place)
        {
            const auto from = *place / utf8ToPath(kStemsDirName);
            if (*place == projectDir || !isFolder(from))
                continue;
            // The whole list first, because the folder may change during the copies.
            std::vector<std::filesystem::path> waiting;
            std::filesystem::directory_iterator it(toNativeLongPath(from), ec);
            for (const std::filesystem::directory_iterator end; !ec && it != end; it.increment(ec))
                if (const auto name = it->path().filename(); !isUnfinishedFile(name))
                    waiting.push_back(from / name);
            const auto bring = [&](const std::filesystem::path &item) {
                const auto to = stemsDir / item.filename();
                if (bringStems(item, stemsDir, *place, atomicOpts, copyFileHook))
                    known.brought.insert(to);
            };
            std::erase_if(waiting, [&](const std::filesystem::path &item) {
                const auto to = stemsDir / item.filename();
                return known.brought.contains(to) || classifyEntryNoFollow(to, ec) != EntryKind::NotFound;
            });
            if (waiting.empty() || (!isFolder(stemsDir) && !createDirectorySingleLong(stemsDir, ec)))
                continue;
            if (*place == chosenDir)
            {
                std::ranges::for_each(waiting, bring);
                continue;
            }
            for (const auto *song : songsInUse(snap))
            {
                if (waiting.empty() || !known.folderOf)
                    break;
                auto folder = known.folders.find(song->id);
                if (folder == known.folders.end())
                {
                    const auto name = known.folderOf(projectDir / utf8ToPath(song->path));
                    if (!name)
                        continue;
                    folder = known.folders.emplace(song->id, *name).first;
                }
                std::erase_if(waiting, [&](const std::filesystem::path &item) {
                    // Also the parts of the song.
                    if (!readStemsFolderName(tryPathToUtf8(item.filename()).value_or(""), folder->second))
                        return false;
                    if (isFolder(item))
                        bring(item);
                    return true;
                });
            }
        }
    }
    catch (...)
    {
    }
}

// What the app already worked out about the songs. Without it, opening the project would do it all again. That only
// costs time, so nothing here fails a save, and whoever reads a damaged file ignores it.
void bringCaches(const std::filesystem::path &projectDir, const std::vector<std::filesystem::path> &places) noexcept
{
    try
    {
        for (const auto &place : places)
            for (const auto subdir : kSavedCacheSubdirs)
            {
                if (place == projectDir)
                    continue;
                const auto cache = utf8ToPath(kCacheDirName) / utf8ToPath(subdir);
                std::error_code ec;
                std::filesystem::directory_iterator it(toNativeLongPath(place / cache), ec);
                for (const std::filesystem::directory_iterator end; !ec && it != end; it.increment(ec))
                {
                    const auto name = it->path().filename();
                    if (isUnfinishedFile(name))
                        continue;
                    std::error_code ignored;
                    createDirectoriesLong(projectDir / cache, ignored);
                    copyFileLong(place / cache / name, projectDir / cache / name, ignored);
                }
            }
    }
    catch (...)
    {
    }
}

// --- Shared single-source-of-truth disk I/O functions (used by both sync and async) ---

OperationResult createProjectOnDisk(const std::filesystem::path &targetDir, const ProjectSnapshot &snap,
                                    AtomicWriteOptions atomicOpts,
                                    const std::function<void(const std::filesystem::path &)> &beforeWrite,
                                    FolderBinding &binding)
{
    try
    {
        auto serialized = serializeProject(snap);
        if (!serialized)
            return OperationResult::failure(std::move(*serialized.error));

        std::shared_ptr<FolderLock> lock;
        CreationTracker tracker;
        if (auto prep = prepareEmptyTargetDir(targetDir, tracker, binding, lock); !prep)
        {
            return prep;
        }

        const auto mediaDir = targetDir / utf8ToPath(kMediaDirName);
        const auto stemsDir = targetDir / utf8ToPath(kStemsDirName);
        const auto backupsDir = targetDir / utf8ToPath(kBackupsDirName);
        const auto cacheDir = targetDir / utf8ToPath(kCacheDirName);
        const auto analysisDir = cacheDir / utf8ToPath(kAnalysisCacheSubdir);

        if (auto r = tracker.createOwnDir(mediaDir); !r)
        {
            return r;
        }
        if (auto r = tracker.createOwnDir(stemsDir); !r)
        {
            return r;
        }
        if (auto r = tracker.createOwnDir(backupsDir); !r)
        {
            return r;
        }
        if (auto r = tracker.createOwnDir(cacheDir); !r)
        {
            return r;
        }
        if (auto r = tracker.createOwnDir(analysisDir); !r)
        {
            return r;
        }

        const auto projectFile = targetDir / utf8ToPath(kProjectFileName);
        if (beforeWrite)
            beforeWrite(projectFile);

        atomicOpts.replaceMode = ReplaceMode::FailIfExists;
        auto written = atomicWriteFile(projectFile, serialized.jsonText, atomicOpts);
        if (!written)
        {
            recordPublishedFile(tracker, projectFile, serialized.jsonText, written);
            return written;
        }
        tracker.commit();
        binding.next = {std::move(lock), std::move(serialized.jsonText)};
        return OperationResult::success();
    }
    catch (const std::exception &e)
    {
        return OperationResult::failure(
            {StorageErrorCode::IoError, pathToUtf8(targetDir), std::string("Unexpected I/O error: ") + e.what()});
    }
    catch (...)
    {
        return OperationResult::failure(
            {StorageErrorCode::IoError, pathToUtf8(targetDir), "Unexpected unknown I/O error"});
    }
}

struct LoadedProjectPayload
{
    bool ok = false;
    std::optional<StorageError> error;
    std::optional<CommandBus::ValidatedSnapshot> validated;
    std::optional<std::filesystem::file_time_type> savedLastWriteTime;
    std::vector<MissingMedia> missingMedia;
    std::optional<BackupInfo> newerBackup;
    std::optional<ValidatedBackup> validatedNewerBackup;
    std::vector<MissingMedia> newerBackupMissingMedia;
    std::vector<std::string> newerBackupOlderCopies;
    std::vector<std::string> openedBackupOlderCopies;
};

std::vector<std::string> findOlderBackups(const std::filesystem::path &backupsDir, const BackupInfo &reference,
                                          const std::optional<std::filesystem::file_time_type> &savedLastWriteTime)
{
    std::vector<std::string> older;
    for (const auto &backup : listAutosaveFiles(backupsDir))
    {
        if (savedLastWriteTime.has_value() && backup.lastWriteTime <= *savedLastWriteTime)
            continue;
        const bool isOlder = backup.lastWriteTime < reference.lastWriteTime ||
                             (backup.lastWriteTime == reference.lastWriteTime && backup.fileName < reference.fileName);
        if (isOlder)
            older.push_back(backup.fileName);
    }
    return older;
}

// `binding` is null for a backup: the session keeps the folder it already has, and what it knows of projeto.json.
LoadedProjectPayload loadProjectFromDisk(const std::filesystem::path &projectDir,
                                         const std::filesystem::path &jsonFilePath, bool scanBackups,
                                         bool cleanAbandonedTemps, std::chrono::seconds minTempAge,
                                         bool requireBackupConstraints, const Id &expectedProjectId,
                                         FolderBinding *binding)
{
    LoadedProjectPayload out;
    try
    {
        if (projectDir.empty() || jsonFilePath.empty())
        {
            out.error = StorageError{StorageErrorCode::InvalidPath, {}, "Project path is empty"};
            return out;
        }

        std::error_code dirEc;
        if (!isDirectoryLong(projectDir, dirEc) || dirEc)
        {
            out.error =
                StorageError{StorageErrorCode::InvalidPath, pathToUtf8(projectDir), "Project directory does not exist"};
            return out;
        }

        std::shared_ptr<FolderLock> lock;
        if (binding != nullptr)
        {
            if (auto locked = lockFolder(projectDir, *binding, lock); !locked)
            {
                out.error = std::move(locked.error);
                return out;
            }
        }

        if (requireBackupConstraints)
        {
            const auto backupsDir = projectDir / utf8ToPath(kBackupsDirName);
            std::error_code bEc;
            const auto backupsKind = classifyEntryNoFollow(backupsDir, bEc);
            if (backupsKind == EntryKind::DirectorySymlinkOrJunction || backupsKind == EntryKind::FileSymlink)
            {
                out.error = StorageError{StorageErrorCode::PathEscapesProject, pathToUtf8(backupsDir),
                                         "backups/ cannot be a symlink or junction"};
                return out;
            }
            if (backupsKind != EntryKind::Directory)
            {
                out.error = StorageError{StorageErrorCode::InvalidPath, pathToUtf8(backupsDir),
                                         "Project backups/ directory does not exist"};
                return out;
            }

            std::error_code fEc;
            const auto fileKind = classifyEntryNoFollow(jsonFilePath, fEc);
            if (fileKind != EntryKind::RegularFile || fEc)
            {
                out.error = StorageError{StorageErrorCode::InvalidPath, pathToUtf8(jsonFilePath),
                                         "Backup must be a regular file inside the open project's backups/ folder"};
                return out;
            }

            const auto maybeName = tryPathToUtf8(jsonFilePath.filename());
            if (!maybeName.has_value() || !isAutosaveFileName(*maybeName))
            {
                out.error = StorageError{StorageErrorCode::InvalidPath, pathToUtf8(jsonFilePath),
                                         "Backup file name does not match autosave format"};
                return out;
            }

            std::error_code eqEc;
            const bool inBackups = std::filesystem::equivalent(toNativeLongPath(jsonFilePath.parent_path()),
                                                               toNativeLongPath(backupsDir), eqEc) &&
                                   !eqEc;
            if (!inBackups)
            {
                out.error = StorageError{StorageErrorCode::PathEscapesProject, pathToUtf8(jsonFilePath),
                                         "Backup file must reside directly inside the open project's backups/ folder"};
                return out;
            }
        }

        auto readRes = readFileBounded(jsonFilePath, kMaxProjectFileBytes);
        if (!readRes)
        {
            out.error = std::move(readRes.error);
            return out;
        }

        auto decoded = deserializeProject(readRes.content);
        if (!decoded)
        {
            out.error = std::move(decoded.error);
            return out;
        }

        if (requireBackupConstraints && decoded.snapshot.id != expectedProjectId)
        {
            out.error =
                StorageError{StorageErrorCode::ModelValidationFailed, "id", "Backup belongs to a different project"};
            return out;
        }

        // Validate model invariants ONCE on the worker thread; the message thread
        // hydrates from the returned ValidatedSnapshot without repeating validation.
        auto validated = CommandBus::validateSnapshotForLoad(std::move(decoded.snapshot));
        if (!validated)
        {
            out.error = StorageError{StorageErrorCode::ModelValidationFailed, "$",
                                     validated.error ? validated.error->message : "Project failed model validation"};
            return out;
        }

        out.missingMedia = scanMissingMedia(projectDir, validated.validated->snapshot());
        if (scanBackups)
        {
            std::error_code tsEc;
            out.savedLastWriteTime = lastWriteTimeLong(jsonFilePath, tsEc);
            out.validatedNewerBackup = findValidNewerBackup(projectDir, validated.validated->snapshot());
            if (out.validatedNewerBackup.has_value())
            {
                out.newerBackup = out.validatedNewerBackup->info;
                out.newerBackupMissingMedia =
                    scanMissingMedia(projectDir, out.validatedNewerBackup->validated.snapshot());
                out.newerBackupOlderCopies = findOlderBackups(projectDir / utf8ToPath(kBackupsDirName),
                                                              out.validatedNewerBackup->info, out.savedLastWriteTime);
            }
        }
        if (requireBackupConstraints)
        {
            std::error_code tsEc;
            const auto backupTime = lastWriteTimeLong(jsonFilePath, tsEc);
            const auto maybeName = tryPathToUtf8(jsonFilePath.filename());
            if (backupTime.has_value() && maybeName.has_value())
            {
                std::error_code projEc;
                const auto projectTime = lastWriteTimeLong(projectDir / utf8ToPath(kProjectFileName), projEc);
                const BackupInfo openedInfo{jsonFilePath, *maybeName, *backupTime};
                out.openedBackupOlderCopies =
                    findOlderBackups(projectDir / utf8ToPath(kBackupsDirName), openedInfo, projectTime);
            }
        }
        if (cleanAbandonedTemps)
        {
            cleanupAbandonedTempFiles(projectDir, kProjectFileName, minTempAge);
            cleanupAbandonedAutosaveTempFiles(projectDir / utf8ToPath(kBackupsDirName), minTempAge);
            cleanupAbandonedMediaTempFiles(projectDir / utf8ToPath(kMediaDirName), minTempAge);
            cleanupAbandonedMediaTempFiles(projectDir / utf8ToPath(kStemsDirName), minTempAge);
        }

        if (binding != nullptr)
            binding->next = {std::move(lock), std::move(readRes.content)};
        out.validated = std::move(validated.validated);
        out.ok = true;
        return out;
    }
    catch (const std::exception &e)
    {
        out.error = StorageError{StorageErrorCode::IoError, pathToUtf8(jsonFilePath),
                                 std::string("Unexpected I/O error: ") + e.what()};
        return out;
    }
    catch (...)
    {
        out.error = StorageError{StorageErrorCode::IoError, pathToUtf8(jsonFilePath), "Unexpected unknown I/O error"};
        return out;
    }
}

OperationResult saveProjectOnDisk(const std::filesystem::path &targetDir,
                                  const std::vector<std::filesystem::path> &places, const ProjectSnapshot &snap,
                                  AtomicWriteOptions atomicOpts, std::chrono::seconds minTempAge,
                                  const std::function<void(const std::filesystem::path &)> &beforeWrite,
                                  const CopyFileHook &copyHook, ExternalChangePolicy policy, FolderBinding &binding)
{
    try
    {
        auto serialized = serializeProject(snap);
        if (!serialized)
            return OperationResult::failure(std::move(*serialized.error));

        // Usually the lock the session already has. It differs when the folder at this path was replaced, and then
        // the new one may belong to another copy of the app, where not even Overwrite writes.
        auto lock = binding.current.lock;
        if (auto locked = lockFolder(targetDir, binding, lock); !locked)
            return locked;

        CreationTracker tracker;
        if (auto brought = bringSongs(targetDir, places, snap, tracker, atomicOpts, copyHook); !brought)
            return brought;

        const auto projectFile = targetDir / utf8ToPath(kProjectFileName);
        if (beforeWrite)
            beforeWrite(projectFile);

        atomicOpts.replaceMode = ReplaceMode::ReplaceExisting;
        if (policy == ExternalChangePolicy::Refuse)
        {
            std::error_code ec;
            if (!pathExistsLong(projectFile, ec) && !ec)
                atomicOpts.replaceMode = ReplaceMode::FailIfExists; // Nobody's version to lose, unless one appears.
            else
                atomicOpts.confirmReplace = [&] {
                    return findOutsideChange(projectFile, binding.current.projectFile, serialized.jsonText);
                };
        }
        auto written = atomicWriteFile(projectFile, serialized.jsonText, atomicOpts);
        if (written)
        {
            cleanupAbandonedTempFiles(targetDir, kProjectFileName, minTempAge);
            cleanupAbandonedMediaTempFiles(targetDir / utf8ToPath(kMediaDirName), minTempAge);
            cleanupAbandonedMediaTempFiles(targetDir / utf8ToPath(kStemsDirName), minTempAge);
            clearDeclinedAutosave(targetDir / utf8ToPath(kBackupsDirName));
        }
        else if (written.error->code == StorageErrorCode::TargetNotEmpty)
            return OperationResult::failure(changedOnDisk(projectFile));
        // Without the folder sync the file is not guaranteed to survive a power cut, but it is already ours.
        if (written || written.error->code == StorageErrorCode::SwapCompletedWithoutDirSync)
        {
            tracker.commit();
            binding.current = {std::move(lock), std::move(serialized.jsonText)};
            bringCaches(targetDir, places);
            bringAllStems(targetDir, places, std::nullopt, snap, atomicOpts, copyHook, binding.stems);
        }
        return written;
    }
    catch (const std::exception &e)
    {
        return OperationResult::failure(
            {StorageErrorCode::IoError, pathToUtf8(targetDir), std::string("Unexpected I/O error: ") + e.what()});
    }
    catch (...)
    {
        return OperationResult::failure(
            {StorageErrorCode::IoError, pathToUtf8(targetDir), "Unexpected unknown I/O error"});
    }
}

struct SaveAsIoOutput
{
    OperationResult result;
    std::vector<MissingMedia> missingMedia;
};

SaveAsIoOutput saveProjectAsOnDisk(const std::filesystem::path &targetDir,
                                   const std::optional<std::filesystem::path> &sourceDir,
                                   const std::vector<std::filesystem::path> &places, const ProjectSnapshot &snap,
                                   AtomicWriteOptions atomicOpts,
                                   const std::function<void(const std::filesystem::path &)> &beforeWrite,
                                   const CopyFileHook &copyHook, FolderBinding &binding)
{
    try
    {
        // The folder of a project that was never saved goes away, with all that is inside.
        if (std::ranges::any_of(places, [&](const auto &place) { return isPathInsideOrEqual(targetDir, place); }))
        {
            return {OperationResult::failure({StorageErrorCode::DestinationInsideSource, pathToUtf8(targetDir),
                                              "Destination folder cannot be inside the current project"}),
                    {}};
        }

        // Distinguish missing media inside a live source folder from a
        // vanished or inaccessible source project directory.
        std::error_code srcEc;
        const bool sourceGone = sourceDir.has_value() && !isDirectoryLong(*sourceDir, srcEc);
        if (sourceGone)
        {
            // Its disk may have been taken out. The project is still whole if its songs are in the folders of before.
            const auto elsewhere = [&](const MediaItem &item) {
                return isStoredPathAbsolute(item.path) || std::ranges::any_of(places, [&](const auto &place) {
                           return place != *sourceDir && isRegularFileLong(place / utf8ToPath(item.path), srcEc);
                       });
            };
            if (places.size() < 2 || !std::ranges::all_of(snap.media, elsewhere))
            {
                return {OperationResult::failure({StorageErrorCode::IoError, pathToUtf8(*sourceDir),
                                                  "Source project directory is missing or inaccessible"}),
                        {}};
            }
        }

        if (auto pathErr = checkMediaPathsForSaveAs(snap))
            return {OperationResult::failure(std::move(*pathErr)), {}};

        auto serialized = serializeProject(snap);
        if (!serialized)
            return {OperationResult::failure(std::move(*serialized.error)), {}};

        std::shared_ptr<FolderLock> lock;
        CreationTracker tracker;
        if (auto prep = prepareEmptyTargetDir(targetDir, tracker, binding, lock); !prep)
        {
            return {std::move(prep), {}};
        }

        const auto dstMedia = targetDir / utf8ToPath(kMediaDirName);
        const auto dstStems = targetDir / utf8ToPath(kStemsDirName);

        if (auto r = tracker.createOwnDir(dstMedia); !r)
        {
            return {std::move(r), {}};
        }
        if (auto r = tracker.createOwnDir(dstStems); !r)
        {
            return {std::move(r), {}};
        }

        // A folder that the person chose may have files of their own in media/ and stems/, so all of them go along. The
        // folder of a project that was never saved also has the songs that left it, and those stay behind. What is in
        // stems/ comes at the end, except a song of the project, which bringSongs() takes from there.
        if (sourceDir.has_value() && !sourceGone)
        {
            if (auto r = copySubtreeSafe(*sourceDir / utf8ToPath(kMediaDirName), dstMedia, *sourceDir, tracker,
                                         atomicOpts, copyHook);
                !r)
            {
                return {std::move(r), {}};
            }
        }

        if (auto brought = bringSongs(targetDir, places, snap, tracker, atomicOpts, copyHook); !brought)
            return {std::move(brought), {}};

        // Everything that can fail runs before publishing.
        auto missing = scanMissingMedia(targetDir, snap);

        // Publish projeto.json LAST and without overwriting any concurrent file.
        const auto projectFile = targetDir / utf8ToPath(kProjectFileName);
        if (beforeWrite)
            beforeWrite(projectFile);

        atomicOpts.replaceMode = ReplaceMode::FailIfExists;
        auto written = atomicWriteFile(projectFile, serialized.jsonText, atomicOpts);
        if (!written)
        {
            recordPublishedFile(tracker, projectFile, serialized.jsonText, written);
            return {std::move(written), {}};
        }
        tracker.commit();
        binding.next = {std::move(lock), std::move(serialized.jsonText)};
        bringCaches(targetDir, places);
        bringAllStems(targetDir, places, sourceDir, snap, atomicOpts, copyHook, binding.stems);
        return {OperationResult::success(), std::move(missing)};
    }
    catch (const std::exception &e)
    {
        return {OperationResult::failure({StorageErrorCode::IoError, pathToUtf8(targetDir),
                                          std::string("Unexpected I/O error: ") + e.what()}),
                {}};
    }
    catch (...)
    {
        return {OperationResult::failure(
                    {StorageErrorCode::IoError, pathToUtf8(targetDir), "Unexpected unknown I/O error"}),
                {}};
    }
}

OperationResult writeAutosaveOnDisk(const std::filesystem::path &projectDir, const std::filesystem::path &backupsDir,
                                    const std::filesystem::path &backupFile, const std::string &fileName,
                                    const std::vector<std::filesystem::path> &places, const ProjectSnapshot &snap,
                                    std::size_t maxKeep, AtomicWriteOptions atomicOpts, std::chrono::seconds minTempAge,
                                    const std::function<void(const std::filesystem::path &)> &beforeWrite,
                                    const CopyFileHook &copyHook, FolderBinding &binding, bool isUnsaved = false)
{
    try
    {
        auto serialized = serializeProject(snap);
        if (!serialized)
            return OperationResult::failure(std::move(*serialized.error));

        // Same rule as saving: the folder at this path may now belong to another copy of the app.
        auto lock = binding.current.lock;
        if (auto locked = lockFolder(projectDir, binding, lock); !locked)
            return locked;

        std::error_code kindEc;
        const auto kind = classifyEntryNoFollow(backupsDir, kindEc);
        if (kind == EntryKind::DirectorySymlinkOrJunction || kind == EntryKind::FileSymlink)
        {
            return OperationResult::failure({StorageErrorCode::PathEscapesProject, pathToUtf8(backupsDir),
                                             "backups/ cannot be a symlink or junction"});
        }
        if (kind == EntryKind::Error)
        {
            return OperationResult::failure(
                {StorageErrorCode::IoError, pathToUtf8(backupsDir), "Failed to access backups/: " + kindEc.message()});
        }
        if (kind == EntryKind::NotFound)
        {
            std::error_code mkEc;
            if (!createDirectorySingleLong(backupsDir, mkEc) && mkEc)
            {
                return OperationResult::failure({StorageErrorCode::IoError, pathToUtf8(backupsDir),
                                                 "Failed to create backups directory: " + mkEc.message()});
            }
        }
        else if (kind != EntryKind::Directory)
        {
            return OperationResult::failure(
                {StorageErrorCode::IoError, pathToUtf8(backupsDir), "backups path exists and is not a directory"});
        }

        // A song that does not fit on the disk is no reason to lose all the rest, and saving tells about it. No piece
        // of it stays, or saving would take it for the whole song.
        if (CreationTracker tracker; bringSongs(projectDir, places, snap, tracker, atomicOpts, copyHook))
            tracker.commit();

        if (beforeWrite)
            beforeWrite(backupFile);

        atomicOpts.replaceMode = ReplaceMode::FailIfExists;
        auto written = atomicWriteFile(backupFile, serialized.jsonText, atomicOpts);
        if (!written)
            return written;

        // A projeto.json that is not ours means that someone else, such as another computer sharing the folder, may
        // need the old backups. Delete none until the user decides which version stays.
        bool canPrune = false;
        if (isUnsaved)
        {
            std::error_code projEc;
            canPrune =
                classifyEntryNoFollow(projectDir / utf8ToPath(kProjectFileName), projEc) == EntryKind::NotFound &&
                !projEc;
        }
        else
        {
            const auto onDisk = readFileBounded(projectDir / utf8ToPath(kProjectFileName), kMaxProjectFileBytes);
            canPrune = onDisk && onDisk.content == binding.current.projectFile;
        }
        if (canPrune)
        {
            binding.current.lock = std::move(lock);
            // Protect the just-written backup from retention pruning even when
            // future-dated backups exist after a clock adjustment.
            pruneAutosaves(backupsDir, maxKeep, fileName);
        }

        // Confirm the newly written backup still exists on disk before reporting
        // this revision as protected.
        std::error_code verifyEc;
        if (!isRegularFileLong(backupFile, verifyEc) || verifyEc)
        {
            return OperationResult::failure({StorageErrorCode::IoError, pathToUtf8(backupFile),
                                             "Autosave file could not be verified after retention pruning"});
        }

        cleanupAbandonedAutosaveTempFiles(backupsDir, minTempAge);
        return OperationResult::success();
    }
    catch (const std::exception &e)
    {
        return OperationResult::failure(
            {StorageErrorCode::IoError, pathToUtf8(backupFile), std::string("Unexpected I/O error: ") + e.what()});
    }
    catch (...)
    {
        return OperationResult::failure(
            {StorageErrorCode::IoError, pathToUtf8(backupFile), "Unexpected unknown I/O error"});
    }
}
} // namespace

struct ProjectSession::Loaded
{
    std::filesystem::path dir;
    LoadedProjectPayload payload;
    BoundFolder folder;
};

namespace
{
// The songs that a save brings have an id for a name, or a temporary one until they are whole. Only for a folder
// without projeto.json.
bool hasUnfinishedSave(const std::filesystem::path &dir)
{
    std::error_code ec;
    const auto media = toNativeLongPath(dir / utf8ToPath(kMediaDirName));
    for (std::filesystem::directory_iterator it(media, ec), end; !ec && it != end; it.increment(ec))
    {
        const auto name = tryPathToUtf8(it->path().filename());
        if (name && (isOwnedMediaTempFileName(*name) || isValidUuid(pathToUtf8(it->path().stem()))))
            return true;
    }
    return false;
}

// Leaves everything in the folder as it is, because the project may not take the place of the open one after all.
ProjectSession::LoadResult loadApart(const std::filesystem::path &dir,
                                     const std::optional<std::filesystem::path> &openDir, bool canLock)
{
    std::error_code ec;
    if (openDir && std::filesystem::equivalent(toNativeLongPath(dir), toNativeLongPath(*openDir), ec) && !ec)
        return {{}, StorageError{StorageErrorCode::AlreadyOpen, pathToUtf8(dir), "This is the open project"}};

    const auto file = dir / utf8ToPath(kProjectFileName);
    FolderBinding binding{canLock, {}, {}, {}};
    auto payload = loadProjectFromDisk(dir, file, true, false, {}, false, {}, &binding);
    if (payload.ok)
        return {std::make_shared<ProjectSession::Loaded>(dir, std::move(payload), std::move(binding.next)), {}};
    auto error = std::move(payload.error).value_or(StorageError{});
    // Nothing went wrong with the disk.
    if (error.code == StorageErrorCode::IoError && !pathExistsLong(file, ec) && !ec)
        error =
            hasUnfinishedSave(dir)
                ? StorageError{StorageErrorCode::UnfinishedSave, pathToUtf8(dir), "A save stopped before its end"}
                : StorageError{StorageErrorCode::InvalidPath, pathToUtf8(dir), "There is no project in this folder"};
    return {{}, std::move(error)};
}
} // namespace

struct ProjectSession::Impl
{
    struct ObserverEntry
    {
        ObserverToken token = 0;
        std::shared_ptr<SessionChangeCallback> callback;
        bool active = true;
    };

    explicit Impl(Options opts)
        : options(std::move(opts)), alive(std::make_shared<std::atomic<bool>>(true)),
          completions(std::make_shared<CompletionQueue>()), bus(std::make_unique<CommandBus>()),
          currentProjectId(bus->snapshot().id), lastAutosavedRevision(bus->revision())
    {
        if (!options.clock.steadyNow)
            options.clock.steadyNow = [] { return std::chrono::steady_clock::now(); };
        if (!options.clock.systemNow)
            options.clock.systemNow = [] { return std::chrono::system_clock::now(); };
        folders->canLock = !options.simulateNoFolderLock;
        folders->stems.folderOf = options.stemsFolderOf;
        attachBusObserver();
    }

    ~Impl()
    {
        // Prevent any dispatched completions from touching this session.
        alive->store(false, std::memory_order_release);
        // Wait for any in-flight disk writes/copies to finish cleanly before
        // destroying session state, which also releases the project folder.
        worker.stopAndJoin();
        if (bus && busObserverToken != 0)
            bus->removeObserver(busObserverToken);
    }

    Options options;
    std::shared_ptr<std::atomic<bool>> alive;
    std::shared_ptr<CompletionQueue> completions;
    std::shared_ptr<FolderBinding> folders = std::make_shared<FolderBinding>();
    SerialIoWorker worker;

    std::unique_ptr<CommandBus> bus;
    ObserverToken busObserverToken = 0;
    Id currentProjectId;
    std::uint64_t projectGeneration = 1;

    std::optional<std::filesystem::path> projectDir;
    std::optional<std::filesystem::path> unsavedDir;
    bool unsavedCanAutosave = false;
    // Keeps a recovered unsaved folder locked even after its first save, because files() still reads songs from there
    // until the session switches to another project or closes (#236).
    std::shared_ptr<FolderLock> heldUnsavedLock;
    ProjectFolder files;
    std::optional<std::uint64_t> savedRevision;
    std::optional<std::uint64_t> lastAutosavedRevision;
    std::optional<std::uint64_t> lastQueuedAutosaveRevision;
    std::optional<SteadyTimePoint> dirtySince;
    std::optional<SystemTimePoint> lastAutosaveTimestamp;
    struct SessionCopy
    {
        std::string fileName;
        std::uint64_t revision = 0;
        std::shared_ptr<bool> written;
    };
    // Copies written in this session, plus any opened backup and older backups superseded by it. Earlier copies passed
    // over to open the saved version are not here, so they continue to be offered until the user saves. `written` is
    // set on the FIFO I/O worker thread.
    std::vector<SessionCopy> ownCopies;
    bool exclusiveOpInFlight = false;
    bool autosaveInFlight = false;

    std::vector<MissingMedia> missingMedia;
    std::optional<BackupInfo> newerBackup;
    std::optional<StorageError> lastAutosaveError;

    int notificationDepth = 0; // Observers may edit the project, which notifies again.
    ObserverToken nextObserverToken = 1;
    std::vector<ObserverEntry> observers;
    AutosaveCallback autosaveCallback;
    std::deque<std::function<void()>> deferredCompletions;

    bool isInNotification() const noexcept
    {
        return notificationDepth > 0 || (bus && bus->isNotifying());
    }

    bool hasUnsavedChanges() const noexcept
    {
        if (!projectDir.has_value() || !savedRevision.has_value())
            return true;
        return bus->revision() != *savedRevision;
    }

    const std::optional<std::filesystem::path> &activeAutosaveDir() const noexcept
    {
        if (projectDir.has_value())
            return projectDir;
        if (unsavedDir.has_value() && unsavedCanAutosave)
            return unsavedDir;
        static const std::optional<std::filesystem::path> kNone;
        return kNone;
    }

    bool needsAutosave() const noexcept
    {
        if (!activeAutosaveDir().has_value() || !hasUnsavedChanges())
            return false;
        return !lastAutosavedRevision.has_value() || *lastAutosavedRevision != bus->revision();
    }

    void attachBusObserver()
    {
        busObserverToken = bus->addObserver([this](const ChangeEvent &event) {
            if (needsAutosave() && !dirtySince.has_value())
                dirtySince = options.clock.steadyNow();
            notifyObservers(SessionChangeEvent{currentProjectId, event.revision, event.affectedIds, false});
        });
        // A nested message loop can consume a completion while the bus is still notifying.
        // Only this moment is guaranteed to come after that, so ask for another pass here.
        bus->setNotificationEndedCallback([this] { scheduleDeferred(this, alive); });
    }

    // If the dispatcher fails, the completions stay queued for pumpCompletions().
    static void scheduleDeferred(Impl *self, const std::shared_ptr<std::atomic<bool>> &aliveFlag) noexcept
    {
        if (self->deferredCompletions.empty() || !self->options.dispatcher)
            return;
        try
        {
            self->options.dispatcher([self, aliveFlag] { drainDeferredSafely(self, aliveFlag); });
        }
        catch (...)
        {
        }
    }

    static void drainDeferredSafely(Impl *self, const std::shared_ptr<std::atomic<bool>> &aliveFlag)
    {
        for (;;)
        {
            if (!aliveFlag->load(std::memory_order_acquire) || self->isInNotification())
                return;
            if (self->deferredCompletions.empty())
                return;
            auto task = std::move(self->deferredCompletions.front());
            self->deferredCompletions.pop_front();
            if (!task)
                continue;
            try
            {
                task();
            }
            catch (...)
            {
                if (aliveFlag->load(std::memory_order_acquire))
                    scheduleDeferred(self, aliveFlag);
                throw;
            }
        }
    }

    void notifyObservers(const SessionChangeEvent &event)
    {
        auto aliveFlag = alive;
        struct NotifyGuard
        {
            Impl *self;
            std::shared_ptr<std::atomic<bool>> alive;
            NotifyGuard(Impl *impl, std::shared_ptr<std::atomic<bool>> flag) noexcept
                : self(impl), alive(std::move(flag))
            {
                ++self->notificationDepth;
            }
            ~NotifyGuard()
            {
                if (!alive->load(std::memory_order_acquire))
                    return;
                if (--self->notificationDepth > 0)
                    return;
                std::erase_if(self->observers, [](const ObserverEntry &entry) { return !entry.active; });
                // A destructor must not throw. Each failing callback was already taken off the
                // queue, so the ones after it are still delivered.
                for (bool failed = true; failed;)
                {
                    failed = false;
                    try
                    {
                        drainDeferredSafely(self, alive);
                    }
                    catch (...)
                    {
                        failed = true;
                    }
                }
            }
        };

        const std::size_t initialCount = observers.size();
        NotifyGuard guard(this, aliveFlag);
        for (std::size_t i = 0; i < initialCount; ++i)
        {
            if (!aliveFlag->load(std::memory_order_acquire))
                return;
            if (!observers[i].active)
                continue;
            auto cb = observers[i].callback;
            if (cb && *cb)
                (*cb)(event);
        }
    }

    // Advances the revision by +2 on project replacement so the UI client sees a
    // revision gap (not just rev+1) even when reopening the same projectId,
    // guaranteeing a full ProjectSnapshot reload.
    std::uint64_t nextReplacementRevision() const noexcept
    {
        return bus->revision() + 2;
    }

    void installNewBus(std::unique_ptr<CommandBus> newBus, std::optional<std::filesystem::path> newDir,
                       std::optional<std::uint64_t> newSavedRevision, std::optional<std::uint64_t> newAutosavedRevision,
                       std::vector<MissingMedia> newMissingMedia, std::optional<BackupInfo> newNewerBackup)
    {
        if (bus && busObserverToken != 0)
            bus->removeObserver(busObserverToken);

        bus = std::move(newBus);
        currentProjectId = bus->snapshot().id;
        ++projectGeneration;
        files = newDir ? ProjectFolder(*newDir) : ProjectFolder();
        projectDir = std::move(newDir);
        unsavedDir.reset();
        unsavedCanAutosave = false;
        heldUnsavedLock.reset();
        savedRevision = newSavedRevision;
        lastAutosavedRevision = newAutosavedRevision ? newAutosavedRevision : std::optional(bus->revision());
        lastQueuedAutosaveRevision.reset();
        dirtySince.reset();
        lastAutosaveError.reset();
        ownCopies.clear();
        missingMedia = std::move(newMissingMedia);
        newerBackup = std::move(newNewerBackup);

        attachBusObserver();
        notifyObservers(SessionChangeEvent{currentProjectId, bus->revision(), {currentProjectId}, true});
    }

    OperationResult canReplace() const
    {
        if (isInNotification())
            return OperationResult::failure(
                {StorageErrorCode::ReentrancyNotAllowed, {}, "Cannot replace project while notifying observers"});
        if (exclusiveOpInFlight)
            return OperationResult::failure(
                {StorageErrorCode::OperationPending, {}, "Another session or folder operation is in progress"});
        return OperationResult::success();
    }

    // Puts another project in the place of the open one. Without a folder, it was never saved.
    void replace(CommandBus::ValidatedSnapshot project, std::optional<std::filesystem::path> dir, BoundFolder folder,
                 std::vector<MissingMedia> missing, std::optional<BackupInfo> backup, bool markUnsaved = false)
    {
        auto newBus = CommandBus::fromValidatedSnapshot(std::move(project), nextReplacementRevision());
        const auto rev = newBus->revision();
        const auto saved = (dir && !markUnsaved) ? std::optional(rev) : std::nullopt;
        const auto autosaved = dir ? std::optional(rev) : std::nullopt;
        declineCopies();
        // What is still being written of the old project ends in its own folder, which stays locked until then.
        folders = std::make_shared<FolderBinding>(
            FolderBinding{folders->canLock, std::move(folder), {}, {options.stemsFolderOf}});
        installNewBus(std::move(newBus), std::move(dir), saved, autosaved, std::move(missing), std::move(backup));
    }

    void declineCopies()
    {
        if (!projectDir)
        {
            if (!unsavedDir)
                return;
            const auto targetDir = *unsavedDir;
            // Once the person declines the unsaved mix ("Não salvar"), stop further unsaved autosaves/flushes
            // (e.g., App::shutdown() calling flushUnsavedAutosave() right after) so the offer never comes back.
            unsavedCanAutosave = false;
            ownCopies.clear();
            dirtySince.reset();
            lastQueuedAutosaveRevision.reset();
            // Runs FIFO after any in-flight autosave write, removing only our backups so removeOldSessions() can
            // delete the unsaved folder cleanly on the next pass.
            worker.enqueue([folders = folders, targetDir] {
                try
                {
                    std::shared_ptr<FolderLock> lock;
                    if (!lockFolder(targetDir, *folders, lock))
                        return;
                    std::error_code ec;
                    if (classifyEntryNoFollow(targetDir / utf8ToPath(kProjectFileName), ec) != EntryKind::NotFound ||
                        ec)
                        return;
                    clearUnsavedBackupsDir(targetDir);
                }
                catch (...)
                {
                }
            });
            return;
        }
        if (ownCopies.empty() || savedRevision == bus->revision())
            return;
        auto copies = std::exchange(ownCopies, {});
        // Runs FIFO after any in-flight autosave write, and verifies the folder still belongs to this project before
        // touching backups/declined.txt. If anything fails, the copies stay offered and nothing is lost.
        worker.enqueue(
            [folders = folders, targetDir = *projectDir, expectedId = currentProjectId, copies = std::move(copies)] {
                try
                {
                    std::vector<std::string> toDecline;
                    toDecline.reserve(copies.size());
                    for (const auto &copy : copies)
                    {
                        if (copy.written && *copy.written)
                            toDecline.push_back(copy.fileName);
                    }
                    if (toDecline.empty())
                        return;

                    std::shared_ptr<FolderLock> lock;
                    if (!lockFolder(targetDir, *folders, lock))
                        return;

                    const auto onDisk = readFileBounded(targetDir / utf8ToPath(kProjectFileName), kMaxProjectFileBytes);
                    if (!onDisk)
                        return;

                    auto decoded = deserializeProject(onDisk.content);
                    if (!decoded || decoded.snapshot.id != expectedId)
                        return;

                    (void)declineAutosaves(targetDir / utf8ToPath(kBackupsDirName), toDecline);
                }
                catch (...)
                {
                }
            });
    }

    // Static helper so worker-thread lambdas never capture ProjectSession* or
    // touch unique_ptr<Impl> during destruction (critical on libc++).
    static void postToMessageThread(Impl *self, const std::shared_ptr<std::atomic<bool>> &aliveFlag,
                                    const std::shared_ptr<CompletionQueue> &queue, const MessageDispatcher &dispatcher,
                                    std::function<void()> fn)
    {
        // Must not capture the queue: it owns this function.
        auto wrapped = [self, aliveFlag, task = std::move(fn)]() mutable {
            if (!aliveFlag->load(std::memory_order_acquire))
                return;
            // Always go through the deferred queue: a completion that arrived in the
            // middle of a notification must run before the ones that came after it.
            self->deferredCompletions.push_back(std::move(task));
            drainDeferredSafely(self, aliveFlag);
        };

        if (!dispatcher)
        {
            queue->push(std::move(wrapped));
            return;
        }

        // A dispatcher that throws may or may not have kept the function, so both copies
        // share it and only the first one to run delivers.
        auto pending = std::make_shared<std::function<void()>>(std::move(wrapped));
        auto deliverOnce = [pending] {
            if (auto run = std::exchange(*pending, nullptr))
                run();
        };
        try
        {
            dispatcher(deliverOnce);
        }
        catch (...)
        {
            queue->push(deliverOnce);
        }
    }

    OperationResult applyCreateCompletion(const std::filesystem::path &targetDir,
                                          CommandBus::ValidatedSnapshot validated, std::uint64_t capturedGen,
                                          std::uint64_t capturedRev, bool checkSessionChanged, OperationResult ioResult)
    {
        exclusiveOpInFlight = false;
        auto folder = std::exchange(folders->next, {});
        if (!ioResult)
            return ioResult;

        if (checkSessionChanged && (projectGeneration != capturedGen || bus->revision() != capturedRev))
        {
            return OperationResult::failure({StorageErrorCode::SessionChanged, pathToUtf8(targetDir),
                                             "Active project changed while creating new project; the new project "
                                             "folder was written on disk, but the active session was not switched"});
        }

        auto newBus = CommandBus::fromValidatedSnapshot(std::move(validated), nextReplacementRevision());
        const auto rev = newBus->revision();
        folders->current = std::move(folder);
        installNewBus(std::move(newBus), targetDir, rev, rev, {}, std::nullopt);
        return OperationResult::success();
    }

    OpenResult applyOpenCompletion(const std::filesystem::path &targetDir, LoadedProjectPayload payload,
                                   std::uint64_t capturedGen, std::uint64_t capturedRev, bool checkSessionChanged,
                                   bool markUnsaved, std::string openedBackupName = {})
    {
        exclusiveOpInFlight = false;
        auto folder = std::exchange(folders->next, {});
        OpenResult res;
        if (!payload.ok || !payload.validated.has_value())
        {
            res.error = std::move(payload.error);
            return res;
        }

        if (checkSessionChanged && (projectGeneration != capturedGen || bus->revision() != capturedRev))
        {
            res.error = StorageError{StorageErrorCode::SessionChanged, pathToUtf8(targetDir),
                                     "Active project changed while opening; open result was not applied"};
            return res;
        }

        auto newBus = CommandBus::fromValidatedSnapshot(std::move(*payload.validated), nextReplacementRevision());
        const auto rev = newBus->revision();
        const std::optional<std::uint64_t> newSavedRev = markUnsaved ? std::nullopt : std::optional<std::uint64_t>(rev);
        res.missingMedia = payload.missingMedia;
        res.newerBackup = payload.newerBackup;

        if (!markUnsaved) // A backup belongs to the folder that is already open.
            folders->current = std::move(folder);
        installNewBus(std::move(newBus), targetDir, newSavedRev, rev, std::move(payload.missingMedia),
                      std::move(payload.newerBackup));
        if (markUnsaved && !openedBackupName.empty())
        {
            auto written = std::make_shared<bool>(true);
            ownCopies.push_back({std::move(openedBackupName), rev, written});
            for (auto &olderName : payload.openedBackupOlderCopies)
                ownCopies.push_back({std::move(olderName), rev, written});
        }
        res.ok = true;
        return res;
    }

    OperationResult applySaveCompletion(std::uint64_t capturedGen, std::uint64_t capturedRev,
                                        const std::filesystem::path &targetDir, OperationResult ioResult)
    {
        if (ioResult && capturedGen == projectGeneration && projectDir.has_value() && *projectDir == targetDir)
        {
            if (!savedRevision.has_value() || capturedRev > *savedRevision)
                savedRevision = capturedRev;
            if (!lastAutosavedRevision.has_value() || capturedRev > *lastAutosavedRevision)
                lastAutosavedRevision = capturedRev;
            std::erase_if(ownCopies, [capturedRev](const SessionCopy &copy) { return copy.revision <= capturedRev; });
            newerBackup.reset();
            if (!hasUnsavedChanges())
                dirtySince.reset();
        }
        return ioResult;
    }

    OperationResult applySaveAsCompletion(std::uint64_t capturedGen, std::uint64_t capturedRev,
                                          const std::filesystem::path &targetDir, std::vector<MissingMedia> newMissing,
                                          OperationResult ioResult)
    {
        exclusiveOpInFlight = false;
        auto folder = std::exchange(folders->next, {});
        if (ioResult && capturedGen == projectGeneration)
        {
            const auto previousUnsavedDir = !projectDir.has_value() ? std::exchange(unsavedDir, std::nullopt)
                                                                    : std::optional<std::filesystem::path>{};
            const auto previousLock = previousUnsavedDir ? folders->current.lock : nullptr;
            if (previousUnsavedDir)
                unsavedCanAutosave = false;
            folders->current = std::move(folder);
            const bool sameDir = projectDir.has_value() && *projectDir == targetDir;
            projectDir = targetDir;
            files.moveTo(targetDir);
            if (!sameDir || !savedRevision.has_value() || capturedRev > *savedRevision)
                savedRevision = capturedRev;
            if (!sameDir || !lastAutosavedRevision.has_value() || capturedRev > *lastAutosavedRevision)
                lastAutosavedRevision = capturedRev;
            lastQueuedAutosaveRevision.reset();
            ownCopies.clear();
            missingMedia = std::move(newMissing);
            newerBackup.reset();
            if (!hasUnsavedChanges())
                dirtySince.reset();
            if (previousUnsavedDir)
            {
                // First save succeeded: clear backups/ in the old unsaved folder so it is never offered again
                // and removeOldSessions() can delete the whole folder on the next cleanup.
                worker.enqueue([oldDir = *previousUnsavedDir, oldLock = previousLock] {
                    try
                    {
                        std::error_code ec;
                        if (classifyEntryNoFollow(oldDir / utf8ToPath(kProjectFileName), ec) != EntryKind::NotFound ||
                            ec)
                            return;
                        clearUnsavedBackupsDir(oldDir);
                    }
                    catch (...)
                    {
                    }
                    (void)oldLock;
                });
            }
        }
        return ioResult;
    }

    void enqueueAutosaveWrite(const std::filesystem::path &targetDir, bool isUnsaved, bool trackInFlight)
    {
        auto nowSystem = options.clock.systemNow();
        if (lastAutosaveTimestamp.has_value() && nowSystem <= *lastAutosaveTimestamp)
            nowSystem = *lastAutosaveTimestamp + std::chrono::milliseconds(1);
        lastAutosaveTimestamp = nowSystem;

        const auto fileName = formatAutosaveFileName(nowSystem);
        const auto backupsDir = targetDir / utf8ToPath(kBackupsDirName);
        const auto backupFile = backupsDir / utf8ToPath(fileName);
        const auto snap = bus->snapshot();
        const auto capturedRev = bus->revision();
        const auto capturedGen = projectGeneration;
        const auto maxKeep = options.maxAutosaveFiles;
        const auto atomicOpts = options.atomicWriteOptions;
        const auto minTempAge = options.minTempCleanupAge;
        const auto beforeWrite = options.beforeWriteHook;
        const auto copyHook = options.copyFileHook;
        const auto places = files.places();

        Impl *self = this;
        auto aliveFlag = alive;
        auto queue = completions;
        auto dispatcher = options.dispatcher;

        auto written = std::make_shared<bool>(false);
        if (trackInFlight)
            autosaveInFlight = true;
        ownCopies.push_back({fileName, capturedRev, written});
        lastQueuedAutosaveRevision = capturedRev;
        // Advance reference time so a failure retries after the next interval rather
        // than spinning tightly on every poll.
        dirtySince = options.clock.steadyNow();

        worker.enqueue([self, folders = folders, aliveFlag, queue, dispatcher, targetDir, isUnsaved, trackInFlight,
                        backupsDir, backupFile, fileName, written, places, snap, capturedRev, capturedGen, maxKeep,
                        atomicOpts, minTempAge, beforeWrite, copyHook]() {
            auto ioRes = writeAutosaveOnDisk(targetDir, backupsDir, backupFile, fileName, places, snap, maxKeep,
                                             atomicOpts, minTempAge, beforeWrite, copyHook, *folders, isUnsaved);
            *written = ioRes.ok;
            Impl::postToMessageThread(
                self, aliveFlag, queue, dispatcher,
                [self, targetDir, trackInFlight, capturedGen, capturedRev, backupFile,
                 ioRes = std::move(ioRes)]() mutable {
                    if (trackInFlight)
                        self->autosaveInFlight = false;
                    AutosaveEvent event;
                    event.ok = ioRes.ok;
                    event.backupPath = ioRes.ok ? backupFile : std::filesystem::path{};
                    event.error = ioRes.error;
                    event.revision = capturedRev;

                    if (capturedGen == self->projectGeneration && self->activeAutosaveDir().has_value() &&
                        *self->activeAutosaveDir() == targetDir)
                    {
                        if (ioRes.ok)
                        {
                            if (!self->lastAutosavedRevision.has_value() || capturedRev > *self->lastAutosavedRevision)
                                self->lastAutosavedRevision = capturedRev;
                            self->lastAutosaveError.reset();
                            if (self->bus->revision() == capturedRev)
                                self->dirtySince.reset();
                            else if (trackInFlight)
                                self->dirtySince = self->options.clock.steadyNow();
                        }
                        else
                        {
                            if (self->lastQueuedAutosaveRevision.has_value() &&
                                *self->lastQueuedAutosaveRevision == capturedRev)
                                self->lastQueuedAutosaveRevision.reset();
                            self->lastAutosaveError = ioRes.error;
                        }
                    }

                    // Copy callback locally before invoking so self-destruction
                    // inside the callback never dereferences destroyed state.
                    auto cb = self->autosaveCallback;
                    if (cb)
                        cb(event);
                });
        });
    }
};

ProjectSession::ProjectSession() : ProjectSession(Options{})
{
}

ProjectSession::ProjectSession(Options options) : impl_(std::make_unique<Impl>(std::move(options)))
{
}

ProjectSession::~ProjectSession() = default;

CommandBus &ProjectSession::bus() noexcept
{
    return *impl_->bus;
}

const CommandBus &ProjectSession::bus() const noexcept
{
    return *impl_->bus;
}

const std::optional<std::filesystem::path> &ProjectSession::projectDirectory() const noexcept
{
    return impl_->projectDir;
}

const Id &ProjectSession::projectId() const noexcept
{
    return impl_->currentProjectId;
}

void ProjectSession::setUnsavedFolder(const std::filesystem::path &directory, std::shared_ptr<storage::FolderLock> lock)
{
    if (directory.empty())
    {
        impl_->unsavedDir.reset();
        impl_->unsavedCanAutosave = false;
        impl_->heldUnsavedLock.reset();
        impl_->files = ProjectFolder();
        return;
    }
    std::error_code ec;
    const auto resolved = resolveAbsolutePath(directory, ec);
    const auto absDir = resolved ? *resolved : directory;
    impl_->unsavedDir = absDir;
    impl_->files = ProjectFolder(absDir);
    if (!impl_->projectDir.has_value())
    {
        impl_->unsavedCanAutosave = (lock != nullptr);
        impl_->heldUnsavedLock = lock;
        impl_->folders->current.lock = std::move(lock);
    }
}

OperationResult ProjectSession::flushUnsavedAutosave()
{
    if (impl_->projectDir.has_value() || !impl_->unsavedDir.has_value() || !impl_->unsavedCanAutosave)
        return OperationResult::success();

    if (!impl_->needsAutosave())
        return OperationResult::success();

    const auto capturedRev = impl_->bus->revision();
    if (impl_->lastQueuedAutosaveRevision.has_value() && *impl_->lastQueuedAutosaveRevision == capturedRev)
        return OperationResult::success();

    impl_->enqueueAutosaveWrite(*impl_->unsavedDir, /*isUnsaved=*/true, /*trackInFlight=*/false);
    return OperationResult::success();
}

OpenResult ProjectSession::recoverUnsavedMix(const std::filesystem::path &sessionDir)
{
    if (auto allowed = impl_->canReplace(); !allowed)
        return OpenResult{false, allowed.error, {}, std::nullopt};

    std::error_code ec;
    const auto absDir = resolveAbsolutePath(sessionDir, ec);
    if (!absDir)
    {
        return OpenResult{false,
                          StorageError{StorageErrorCode::InvalidPath, pathToUtf8(sessionDir),
                                       "Invalid unsaved session directory: " + ec.message()},
                          {},
                          std::nullopt};
    }

    struct RecoveryPayload
    {
        OpenResult result;
        std::optional<CommandBus::ValidatedSnapshot> validated;
        std::shared_ptr<FolderLock> lock;
    };

    auto promise = std::make_shared<std::promise<RecoveryPayload>>();
    auto future = promise->get_future();
    const bool canLock = impl_->folders->canLock;

    impl_->worker.enqueue([dir = *absDir, canLock, promise] {
        RecoveryPayload payload;
        try
        {
            std::shared_ptr<FolderLock> lock;
            if (canLock)
            {
                auto attempt = FolderLock::acquire(dir, nullptr);
                if (attempt.inUse)
                {
                    payload.result.error = StorageError{StorageErrorCode::ProjectInUse, pathToUtf8(dir),
                                                        "Este projeto já está aberto em outra janela do deejAi."};
                    promise->set_value(std::move(payload));
                    return;
                }
                lock = std::move(attempt.lock);
            }

            auto latest = findLatestValidUnsavedBackup(dir);
            if (!latest)
            {
                payload.result.error = StorageError{StorageErrorCode::InvalidPath, pathToUtf8(dir),
                                                    "No valid recoverable autosave found in unsaved session directory"};
                promise->set_value(std::move(payload));
                return;
            }

            payload.result.missingMedia = scanMissingMedia(dir, latest->validated.snapshot());
            payload.validated = std::move(latest->validated);
            payload.lock = std::move(lock);
            payload.result.ok = true;
        }
        catch (const std::exception &e)
        {
            payload.result.error = StorageError{StorageErrorCode::IoError, pathToUtf8(dir),
                                                std::string("Unexpected I/O error during recovery: ") + e.what()};
        }
        catch (...)
        {
            payload.result.error = StorageError{StorageErrorCode::IoError, pathToUtf8(dir),
                                                "Unexpected unknown I/O error during recovery"};
        }
        promise->set_value(std::move(payload));
    });

    auto payload = future.get();
    if (!payload.result.ok || !payload.validated.has_value())
        return std::move(payload.result);

    auto newBus = CommandBus::fromValidatedSnapshot(std::move(*payload.validated), impl_->nextReplacementRevision());
    const auto rev = newBus->revision();
    impl_->declineCopies();
    // Keep the exact lock acquired during recovery without ever releasing and re-acquiring it.
    const bool hasLock = (payload.lock != nullptr);
    auto keptLock = payload.lock;
    impl_->folders = std::make_shared<FolderBinding>(FolderBinding{
        impl_->folders->canLock, BoundFolder{std::move(payload.lock), {}}, {}, {impl_->options.stemsFolderOf}});
    impl_->installNewBus(std::move(newBus), std::nullopt, std::nullopt, rev, std::move(payload.result.missingMedia),
                         std::nullopt);
    impl_->unsavedDir = *absDir;
    impl_->unsavedCanAutosave = hasLock;
    impl_->heldUnsavedLock = std::move(keptLock);
    impl_->files = ProjectFolder(*absDir);
    return OpenResult{true, std::nullopt, impl_->missingMedia, std::nullopt};
}

const ProjectFolder &ProjectSession::files() const noexcept
{
    return impl_->files;
}

bool ProjectSession::hasUnsavedChanges() const noexcept
{
    return impl_->hasUnsavedChanges();
}

const std::vector<MissingMedia> &ProjectSession::missingMedia() const noexcept
{
    return impl_->missingMedia;
}

const std::optional<BackupInfo> &ProjectSession::newerBackup() const noexcept
{
    return impl_->newerBackup;
}

const std::optional<StorageError> &ProjectSession::lastAutosaveError() const noexcept
{
    return impl_->lastAutosaveError;
}

OperationResult ProjectSession::createProject(const std::filesystem::path &targetDir, const ProjectInit &init)
{
    if (impl_->isInNotification())
        return OperationResult::failure(
            {StorageErrorCode::ReentrancyNotAllowed, {}, "Cannot replace project while notifying observers"});
    if (impl_->exclusiveOpInFlight)
        return OperationResult::failure(
            {StorageErrorCode::OperationPending, {}, "Another session or folder operation is already in progress"});

    std::error_code absEc;
    const auto absTarget = resolveAbsolutePath(targetDir, absEc);
    if (!absTarget.has_value())
        return OperationResult::failure(
            {StorageErrorCode::InvalidPath, pathToUtf8(targetDir), "Invalid project directory path"});

    auto created = CommandBus::create(init, 0);
    if (!created)
    {
        return OperationResult::failure({StorageErrorCode::ModelValidationFailed, "$",
                                         created.error ? created.error->message : "Invalid project metadata"});
    }

    auto validated = CommandBus::validateSnapshotForLoad(created.bus->snapshot());
    if (!validated)
    {
        return OperationResult::failure({StorageErrorCode::ModelValidationFailed, "$",
                                         validated.error ? validated.error->message : "Invalid project snapshot"});
    }

    const auto snap = validated.validated->snapshot();
    const auto atomicOpts = impl_->options.atomicWriteOptions;
    const auto beforeWrite = impl_->options.beforeWriteHook;
    const auto capturedGen = impl_->projectGeneration;
    const auto capturedRev = impl_->bus->revision();

    impl_->exclusiveOpInFlight = true;
    auto promise = std::make_shared<std::promise<OperationResult>>();
    auto future = promise->get_future();

    impl_->worker.enqueue([folders = impl_->folders, absTarget = *absTarget, snap, atomicOpts, beforeWrite, promise]() {
        promise->set_value(createProjectOnDisk(absTarget, snap, atomicOpts, beforeWrite, *folders));
    });

    auto ioRes = future.get();
    return impl_->applyCreateCompletion(*absTarget, std::move(*validated.validated), capturedGen, capturedRev, false,
                                        std::move(ioRes));
}

void ProjectSession::createProjectAsync(const std::filesystem::path &targetDir, const ProjectInit &init,
                                        OperationCallback callback)
{
    if (impl_->isInNotification())
    {
        if (callback)
            callback(OperationResult::failure(
                {StorageErrorCode::ReentrancyNotAllowed, {}, "Cannot replace project while notifying observers"}));
        return;
    }
    if (impl_->exclusiveOpInFlight)
    {
        if (callback)
            callback(OperationResult::failure({StorageErrorCode::OperationPending,
                                               {},
                                               "Another session or folder operation is already in progress"}));
        return;
    }

    std::error_code absEc;
    const auto absTarget = resolveAbsolutePath(targetDir, absEc);
    if (!absTarget.has_value())
    {
        if (callback)
            callback(OperationResult::failure(
                {StorageErrorCode::InvalidPath, pathToUtf8(targetDir), "Invalid project directory path"}));
        return;
    }

    auto created = CommandBus::create(init, 0);
    if (!created)
    {
        if (callback)
            callback(OperationResult::failure({StorageErrorCode::ModelValidationFailed, "$",
                                               created.error ? created.error->message : "Invalid project metadata"}));
        return;
    }

    auto validated = CommandBus::validateSnapshotForLoad(created.bus->snapshot());
    if (!validated)
    {
        if (callback)
            callback(
                OperationResult::failure({StorageErrorCode::ModelValidationFailed, "$",
                                          validated.error ? validated.error->message : "Invalid project snapshot"}));
        return;
    }

    auto validatedPtr = std::make_shared<CommandBus::ValidatedSnapshot>(std::move(*validated.validated));
    const auto snap = validatedPtr->snapshot();
    const auto atomicOpts = impl_->options.atomicWriteOptions;
    const auto beforeWrite = impl_->options.beforeWriteHook;
    const auto capturedGen = impl_->projectGeneration;
    const auto capturedRev = impl_->bus->revision();

    Impl *self = impl_.get();
    auto aliveFlag = impl_->alive;
    auto queue = impl_->completions;
    auto dispatcher = impl_->options.dispatcher;

    impl_->exclusiveOpInFlight = true;
    impl_->worker.enqueue([self, folders = impl_->folders, aliveFlag, queue, dispatcher, absTarget = *absTarget, snap,
                           validatedPtr, atomicOpts, beforeWrite, capturedGen, capturedRev,
                           cb = std::move(callback)]() mutable {
        auto ioRes = createProjectOnDisk(absTarget, snap, atomicOpts, beforeWrite, *folders);
        Impl::postToMessageThread(self, aliveFlag, queue, dispatcher,
                                  [self, absTarget, validatedPtr, capturedGen, capturedRev, ioRes = std::move(ioRes),
                                   cb = std::move(cb)]() mutable {
                                      auto result =
                                          self->applyCreateCompletion(absTarget, std::move(*validatedPtr), capturedGen,
                                                                      capturedRev, true, std::move(ioRes));
                                      if (cb)
                                          cb(std::move(result));
                                  });
    });
}

OpenResult ProjectSession::openProject(const std::filesystem::path &projectDir)
{
    if (impl_->isInNotification())
    {
        OpenResult res;
        res.error = StorageError{
            StorageErrorCode::ReentrancyNotAllowed, {}, "Cannot replace project while notifying observers"};
        return res;
    }
    if (impl_->exclusiveOpInFlight)
    {
        OpenResult res;
        res.error = StorageError{
            StorageErrorCode::OperationPending, {}, "Another session or folder operation is already in progress"};
        return res;
    }

    std::error_code absEc;
    const auto absDir = resolveAbsolutePath(projectDir, absEc);
    if (!absDir.has_value())
    {
        OpenResult res;
        res.error =
            StorageError{StorageErrorCode::InvalidPath, pathToUtf8(projectDir), "Invalid project directory path"};
        return res;
    }

    const auto capturedGen = impl_->projectGeneration;
    const auto capturedRev = impl_->bus->revision();
    const auto minTempAge = impl_->options.minTempCleanupAge;

    impl_->exclusiveOpInFlight = true;
    auto promise = std::make_shared<std::promise<LoadedProjectPayload>>();
    auto future = promise->get_future();

    impl_->worker.enqueue([folders = impl_->folders, absDir = *absDir, minTempAge, promise]() {
        const auto jsonPath = absDir / utf8ToPath(kProjectFileName);
        promise->set_value(loadProjectFromDisk(absDir, jsonPath, true, true, minTempAge, false, {}, folders.get()));
    });

    auto payload = future.get();
    return impl_->applyOpenCompletion(*absDir, std::move(payload), capturedGen, capturedRev, false, false);
}

void ProjectSession::openProjectAsync(const std::filesystem::path &projectDir, OpenCallback callback)
{
    if (impl_->isInNotification())
    {
        if (callback)
        {
            OpenResult res;
            res.error = StorageError{
                StorageErrorCode::ReentrancyNotAllowed, {}, "Cannot replace project while notifying observers"};
            callback(std::move(res));
        }
        return;
    }
    if (impl_->exclusiveOpInFlight)
    {
        if (callback)
        {
            OpenResult res;
            res.error = StorageError{
                StorageErrorCode::OperationPending, {}, "Another session or folder operation is already in progress"};
            callback(std::move(res));
        }
        return;
    }

    std::error_code absEc;
    const auto absDir = resolveAbsolutePath(projectDir, absEc);
    if (!absDir.has_value())
    {
        if (callback)
        {
            OpenResult res;
            res.error =
                StorageError{StorageErrorCode::InvalidPath, pathToUtf8(projectDir), "Invalid project directory path"};
            callback(std::move(res));
        }
        return;
    }

    const auto capturedGen = impl_->projectGeneration;
    const auto capturedRev = impl_->bus->revision();
    const auto minTempAge = impl_->options.minTempCleanupAge;

    Impl *self = impl_.get();
    auto aliveFlag = impl_->alive;
    auto queue = impl_->completions;
    auto dispatcher = impl_->options.dispatcher;

    impl_->exclusiveOpInFlight = true;
    impl_->worker.enqueue([self, folders = impl_->folders, aliveFlag, queue, dispatcher, absDir = *absDir, minTempAge,
                           capturedGen, capturedRev, cb = std::move(callback)]() mutable {
        const auto jsonPath = absDir / utf8ToPath(kProjectFileName);
        auto payloadPtr = std::make_shared<LoadedProjectPayload>(
            loadProjectFromDisk(absDir, jsonPath, true, true, minTempAge, false, {}, folders.get()));
        Impl::postToMessageThread(self, aliveFlag, queue, dispatcher,
                                  [self, absDir, payloadPtr, capturedGen, capturedRev, cb = std::move(cb)]() mutable {
                                      auto result = self->applyOpenCompletion(absDir, std::move(*payloadPtr),
                                                                              capturedGen, capturedRev, true, false);
                                      if (cb)
                                          cb(std::move(result));
                                  });
    });
}

OpenResult ProjectSession::openBackup(const std::filesystem::path &backupPath)
{
    if (impl_->isInNotification())
    {
        OpenResult res;
        res.error = StorageError{
            StorageErrorCode::ReentrancyNotAllowed, {}, "Cannot replace project while notifying observers"};
        return res;
    }
    if (impl_->exclusiveOpInFlight)
    {
        OpenResult res;
        res.error = StorageError{
            StorageErrorCode::OperationPending, {}, "Another session or folder operation is already in progress"};
        return res;
    }
    if (!impl_->projectDir.has_value())
    {
        OpenResult res;
        res.error = StorageError{StorageErrorCode::NoProjectDirectory, pathToUtf8(backupPath),
                                 "Cannot recover backup without an open project directory"};
        return res;
    }

    std::error_code absEc;
    const auto absBackup = resolveAbsolutePath(backupPath, absEc);
    if (!absBackup.has_value())
    {
        OpenResult res;
        res.error = StorageError{StorageErrorCode::InvalidPath, pathToUtf8(backupPath), "Invalid backup file path"};
        return res;
    }

    const auto targetDir = *impl_->projectDir;
    const auto expectedId = impl_->currentProjectId;
    const auto capturedGen = impl_->projectGeneration;
    const auto capturedRev = impl_->bus->revision();

    impl_->exclusiveOpInFlight = true;
    auto promise = std::make_shared<std::promise<LoadedProjectPayload>>();
    auto future = promise->get_future();

    impl_->worker.enqueue([targetDir, absBackup = *absBackup, expectedId, promise]() {
        promise->set_value(loadProjectFromDisk(targetDir, absBackup, false, false, kDefaultTempCleanupMinAge, true,
                                               expectedId, nullptr));
    });

    const auto backupName = tryPathToUtf8(absBackup->filename()).value_or(std::string{});
    auto payload = future.get();
    return impl_->applyOpenCompletion(targetDir, std::move(payload), capturedGen, capturedRev, false, true, backupName);
}

void ProjectSession::loadProjectAsync(const std::filesystem::path &projectDir, LoadCallback callback)
{
    std::error_code ec;
    impl_->worker.enqueue([self = impl_.get(), aliveFlag = impl_->alive, queue = impl_->completions,
                           dispatcher = impl_->options.dispatcher, dir = resolveAbsolutePath(projectDir, ec),
                           openDir = impl_->projectDir, canLock = !impl_->options.simulateNoFolderLock,
                           cb = std::move(callback)]() mutable {
        Impl::postToMessageThread(self, aliveFlag, queue, dispatcher,
                                  [cb = std::move(cb), result = loadApart(dir.value_or(std::filesystem::path{}),
                                                                          openDir, canLock)]() mutable {
                                      if (cb)
                                          cb(std::move(result));
                                  });
    });
}

OperationResult ProjectSession::replaceProject(Loaded &project, OpenVersion version)
{
    auto &payload = project.payload;
    if (!payload.validated)
        return OperationResult::failure(
            {StorageErrorCode::SessionChanged, pathToUtf8(project.dir), "This project already took its place"});
    if (version == OpenVersion::NewerBackup && !payload.validatedNewerBackup.has_value())
        return OperationResult::failure(
            {StorageErrorCode::InvalidPath, pathToUtf8(project.dir), "No valid newer backup was loaded"});
    auto can = impl_->canReplace();
    if (!can)
        return can;

    auto savedValidated = std::exchange(payload.validated, std::nullopt);
    auto backupValidated = std::exchange(payload.validatedNewerBackup, std::nullopt);
    if (version == OpenVersion::NewerBackup)
    {
        auto backupName = std::move(backupValidated->info.fileName);
        auto olderCopies = std::move(payload.newerBackupOlderCopies);
        impl_->replace(std::move(backupValidated->validated), project.dir, std::move(project.folder),
                       std::move(payload.newerBackupMissingMedia), std::nullopt, true);
        const auto rev = impl_->bus->revision();
        auto written = std::make_shared<bool>(true);
        impl_->ownCopies.push_back({std::move(backupName), rev, written});
        for (auto &olderName : olderCopies)
            impl_->ownCopies.push_back({std::move(olderName), rev, written});
    }
    else
    {
        impl_->replace(std::move(*savedValidated), project.dir, std::move(project.folder),
                       std::move(payload.missingMedia), std::move(payload.newerBackup), false);
    }
    return can;
}

const ProjectSnapshot &ProjectSession::snapshotOf(const Loaded &project, OpenVersion version)
{
    if (version == OpenVersion::NewerBackup && project.payload.validatedNewerBackup.has_value())
        return project.payload.validatedNewerBackup->validated.snapshot();
    return project.payload.validated.value().snapshot();
}

const std::optional<std::filesystem::file_time_type> &ProjectSession::savedLastWriteTimeOf(const Loaded &project)
{
    return project.payload.savedLastWriteTime;
}

const std::optional<BackupInfo> &ProjectSession::newerBackupOf(const Loaded &project)
{
    return project.payload.newerBackup;
}

OperationResult ProjectSession::startNewProject()
{
    auto can = impl_->canReplace();
    if (can)
        impl_->replace(CommandBus::validateSnapshotForLoad(CommandBus().snapshot()).validated.value(), std::nullopt, {},
                       {}, std::nullopt);
    return can;
}

void ProjectSession::declineCopies()
{
    impl_->declineCopies();
}

void ProjectSession::openBackupAsync(const std::filesystem::path &backupPath, OpenCallback callback)
{
    if (impl_->isInNotification())
    {
        if (callback)
        {
            OpenResult res;
            res.error = StorageError{
                StorageErrorCode::ReentrancyNotAllowed, {}, "Cannot replace project while notifying observers"};
            callback(std::move(res));
        }
        return;
    }
    if (impl_->exclusiveOpInFlight)
    {
        if (callback)
        {
            OpenResult res;
            res.error = StorageError{
                StorageErrorCode::OperationPending, {}, "Another session or folder operation is already in progress"};
            callback(std::move(res));
        }
        return;
    }
    if (!impl_->projectDir.has_value())
    {
        if (callback)
        {
            OpenResult res;
            res.error = StorageError{StorageErrorCode::NoProjectDirectory, pathToUtf8(backupPath),
                                     "Cannot recover backup without an open project directory"};
            callback(std::move(res));
        }
        return;
    }

    std::error_code absEc;
    const auto absBackup = resolveAbsolutePath(backupPath, absEc);
    if (!absBackup.has_value())
    {
        if (callback)
        {
            OpenResult res;
            res.error = StorageError{StorageErrorCode::InvalidPath, pathToUtf8(backupPath), "Invalid backup file path"};
            callback(std::move(res));
        }
        return;
    }

    const auto targetDir = *impl_->projectDir;
    const auto expectedId = impl_->currentProjectId;
    const auto capturedGen = impl_->projectGeneration;
    const auto capturedRev = impl_->bus->revision();

    Impl *self = impl_.get();
    auto aliveFlag = impl_->alive;
    auto queue = impl_->completions;
    auto dispatcher = impl_->options.dispatcher;

    impl_->exclusiveOpInFlight = true;
    const auto backupName = tryPathToUtf8(absBackup->filename()).value_or(std::string{});
    impl_->worker.enqueue([self, aliveFlag, queue, dispatcher, targetDir, absBackup = *absBackup, backupName,
                           expectedId, capturedGen, capturedRev, cb = std::move(callback)]() mutable {
        auto payloadPtr = std::make_shared<LoadedProjectPayload>(loadProjectFromDisk(
            targetDir, absBackup, false, false, kDefaultTempCleanupMinAge, true, expectedId, nullptr));
        Impl::postToMessageThread(
            self, aliveFlag, queue, dispatcher,
            [self, targetDir, payloadPtr, capturedGen, capturedRev, backupName, cb = std::move(cb)]() mutable {
                auto result = self->applyOpenCompletion(targetDir, std::move(*payloadPtr), capturedGen, capturedRev,
                                                        true, true, std::move(backupName));
                if (cb)
                    cb(std::move(result));
            });
    });
}

OperationResult ProjectSession::saveProject(ExternalChangePolicy policy)
{
    if (impl_->exclusiveOpInFlight)
    {
        return OperationResult::failure(
            {StorageErrorCode::OperationPending, {}, "Another session or folder operation is already in progress"});
    }
    if (!impl_->projectDir.has_value())
    {
        return OperationResult::failure(
            {StorageErrorCode::NoProjectDirectory, {}, "Project has no directory; use saveProjectAs"});
    }

    const auto snap = impl_->bus->snapshot();
    const auto capturedRev = impl_->bus->revision();
    const auto capturedGen = impl_->projectGeneration;
    const auto targetDir = *impl_->projectDir;
    const auto atomicOpts = impl_->options.atomicWriteOptions;
    const auto minTempAge = impl_->options.minTempCleanupAge;
    const auto beforeWrite = impl_->options.beforeWriteHook;
    const auto copyHook = impl_->options.copyFileHook;
    const auto places = impl_->files.places();

    auto promise = std::make_shared<std::promise<OperationResult>>();
    auto future = promise->get_future();

    impl_->worker.enqueue([folders = impl_->folders, policy, targetDir, places, snap, atomicOpts, minTempAge,
                           beforeWrite, copyHook, promise]() {
        promise->set_value(saveProjectOnDisk(targetDir, places, snap, atomicOpts, minTempAge, beforeWrite, copyHook,
                                             policy, *folders));
    });

    auto ioRes = future.get();
    return impl_->applySaveCompletion(capturedGen, capturedRev, targetDir, std::move(ioRes));
}

void ProjectSession::saveProjectAsync(OperationCallback callback, ExternalChangePolicy policy)
{
    if (impl_->exclusiveOpInFlight)
    {
        if (callback)
            callback(OperationResult::failure({StorageErrorCode::OperationPending,
                                               {},
                                               "Another session or folder operation is already in progress"}));
        return;
    }
    if (!impl_->projectDir.has_value())
    {
        if (callback)
            callback(OperationResult::failure(
                {StorageErrorCode::NoProjectDirectory, {}, "Project has no directory; use saveProjectAs"}));
        return;
    }

    const auto snap = impl_->bus->snapshot();
    const auto capturedRev = impl_->bus->revision();
    const auto capturedGen = impl_->projectGeneration;
    const auto targetDir = *impl_->projectDir;
    const auto atomicOpts = impl_->options.atomicWriteOptions;
    const auto minTempAge = impl_->options.minTempCleanupAge;
    const auto beforeWrite = impl_->options.beforeWriteHook;
    const auto copyHook = impl_->options.copyFileHook;
    const auto places = impl_->files.places();

    Impl *self = impl_.get();
    auto aliveFlag = impl_->alive;
    auto queue = impl_->completions;
    auto dispatcher = impl_->options.dispatcher;

    impl_->worker.enqueue([self, folders = impl_->folders, policy, aliveFlag, queue, dispatcher, targetDir, places,
                           snap, capturedRev, capturedGen, atomicOpts, minTempAge, beforeWrite, copyHook,
                           cb = std::move(callback)]() mutable {
        auto ioRes =
            saveProjectOnDisk(targetDir, places, snap, atomicOpts, minTempAge, beforeWrite, copyHook, policy, *folders);
        Impl::postToMessageThread(
            self, aliveFlag, queue, dispatcher,
            [self, capturedGen, capturedRev, targetDir, ioRes = std::move(ioRes), cb = std::move(cb)]() mutable {
                auto result = self->applySaveCompletion(capturedGen, capturedRev, targetDir, std::move(ioRes));
                if (cb)
                    cb(std::move(result));
            });
    });
}

OperationResult ProjectSession::saveProjectAs(const std::filesystem::path &targetDir)
{
    if (impl_->exclusiveOpInFlight)
    {
        return OperationResult::failure(
            {StorageErrorCode::OperationPending, {}, "Another session or folder operation is already in progress"});
    }

    std::error_code absEc;
    const auto absTarget = resolveAbsolutePath(targetDir, absEc);
    if (!absTarget.has_value())
    {
        return OperationResult::failure(
            {StorageErrorCode::InvalidPath, pathToUtf8(targetDir), "Invalid target directory path"});
    }

    const auto snap = impl_->bus->snapshot();
    const auto capturedRev = impl_->bus->revision();
    const auto capturedGen = impl_->projectGeneration;
    const auto sourceDir = impl_->projectDir;
    const auto atomicOpts = impl_->options.atomicWriteOptions;
    const auto beforeWrite = impl_->options.beforeWriteHook;
    const auto copyHook = impl_->options.copyFileHook;
    const auto places = impl_->files.places();

    impl_->exclusiveOpInFlight = true;
    auto promise = std::make_shared<std::promise<SaveAsIoOutput>>();
    auto future = promise->get_future();

    impl_->worker.enqueue([folders = impl_->folders, absTarget = *absTarget, sourceDir, places, snap, atomicOpts,
                           beforeWrite, copyHook, promise]() {
        promise->set_value(
            saveProjectAsOnDisk(absTarget, sourceDir, places, snap, atomicOpts, beforeWrite, copyHook, *folders));
    });

    auto output = future.get();
    return impl_->applySaveAsCompletion(capturedGen, capturedRev, *absTarget, std::move(output.missingMedia),
                                        std::move(output.result));
}

void ProjectSession::saveProjectAsAsync(const std::filesystem::path &targetDir, OperationCallback callback)
{
    if (impl_->exclusiveOpInFlight)
    {
        if (callback)
            callback(OperationResult::failure({StorageErrorCode::OperationPending,
                                               {},
                                               "Another session or folder operation is already in progress"}));
        return;
    }

    std::error_code absEc;
    const auto absTarget = resolveAbsolutePath(targetDir, absEc);
    if (!absTarget.has_value())
    {
        if (callback)
            callback(OperationResult::failure(
                {StorageErrorCode::InvalidPath, pathToUtf8(targetDir), "Invalid target directory path"}));
        return;
    }

    const auto snap = impl_->bus->snapshot();
    const auto capturedRev = impl_->bus->revision();
    const auto capturedGen = impl_->projectGeneration;
    const auto sourceDir = impl_->projectDir;
    const auto atomicOpts = impl_->options.atomicWriteOptions;
    const auto beforeWrite = impl_->options.beforeWriteHook;
    const auto copyHook = impl_->options.copyFileHook;
    const auto places = impl_->files.places();

    Impl *self = impl_.get();
    auto aliveFlag = impl_->alive;
    auto queue = impl_->completions;
    auto dispatcher = impl_->options.dispatcher;

    impl_->exclusiveOpInFlight = true;
    impl_->worker.enqueue([self, folders = impl_->folders, aliveFlag, queue, dispatcher, absTarget = *absTarget,
                           sourceDir, places, snap, capturedRev, capturedGen, atomicOpts, beforeWrite, copyHook,
                           cb = std::move(callback)]() mutable {
        auto output =
            saveProjectAsOnDisk(absTarget, sourceDir, places, snap, atomicOpts, beforeWrite, copyHook, *folders);
        Impl::postToMessageThread(self, aliveFlag, queue, dispatcher,
                                  [self, capturedGen, capturedRev, absTarget, missing = std::move(output.missingMedia),
                                   ioRes = std::move(output.result), cb = std::move(cb)]() mutable {
                                      auto result = self->applySaveAsCompletion(capturedGen, capturedRev, absTarget,
                                                                                std::move(missing), std::move(ioRes));
                                      if (cb)
                                          cb(std::move(result));
                                  });
    });
}

bool ProjectSession::pollAutosave()
{
    // While a folder/session switch is in progress, defer without losing the deadline.
    const auto &activeDir = impl_->activeAutosaveDir();
    if (impl_->exclusiveOpInFlight || !activeDir.has_value() || impl_->autosaveInFlight)
        return false;

    if (!impl_->needsAutosave())
    {
        impl_->dirtySince.reset();
        return false;
    }

    const auto nowSteady = impl_->options.clock.steadyNow();
    if (!impl_->dirtySince.has_value())
    {
        impl_->dirtySince = nowSteady;
        return false;
    }

    if (nowSteady - *impl_->dirtySince < impl_->options.autosaveInterval)
        return false;

    impl_->enqueueAutosaveWrite(*activeDir, /*isUnsaved=*/!impl_->projectDir.has_value(), /*trackInFlight=*/true);
    return true;
}

void ProjectSession::pumpCompletions()
{
    auto aliveFlag = impl_->alive;
    auto queue = impl_->completions;
    Impl *self = impl_.get();

    Impl::drainDeferredSafely(self, aliveFlag);
    queue->drain();
    if (aliveFlag->load(std::memory_order_acquire))
        Impl::drainDeferredSafely(self, aliveFlag);
}

void ProjectSession::waitForPendingOperations()
{
    auto aliveFlag = impl_->alive;
    auto queue = impl_->completions;
    Impl *self = impl_.get();

    self->worker.waitIdle();
    Impl::drainDeferredSafely(self, aliveFlag);
    queue->drain();
    if (aliveFlag->load(std::memory_order_acquire))
        Impl::drainDeferredSafely(self, aliveFlag);
}

ObserverToken ProjectSession::addObserver(SessionChangeCallback callback)
{
    const auto token = impl_->nextObserverToken++;
    impl_->observers.push_back({token, std::make_shared<SessionChangeCallback>(std::move(callback)), true});
    return token;
}

void ProjectSession::removeObserver(ObserverToken token)
{
    auto &observers = impl_->observers;
    for (auto it = observers.begin(); it != observers.end(); ++it)
    {
        if (it->token == token)
        {
            if (impl_->notificationDepth > 0)
                it->active = false;
            else
                observers.erase(it);
            return;
        }
    }
}

void ProjectSession::setAutosaveCallback(AutosaveCallback callback)
{
    impl_->autosaveCallback = std::move(callback);
}
} // namespace deejai
