#include "ProjectSession.h"

#include "Autosave.h"
#include "PathUtils.h"
#include "ProjectCodec.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <future>
#include <mutex>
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

    void drain()
    {
        for (;;)
        {
            std::deque<std::function<void()>> batch;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (items.empty())
                    break;
                batch.swap(items);
            }
            for (auto &fn : batch)
            {
                if (fn)
                    fn();
            }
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

            if (task)
                task();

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

std::vector<MissingMedia> scanMissingMedia(const std::filesystem::path &projectDir, const ProjectSnapshot &snapshot)
{
    std::vector<MissingMedia> missing;
    for (const auto &item : snapshot.media)
    {
        if (isStoredPathAbsolute(item.path))
        {
            const auto resolved = utf8ToPath(item.path);
            std::error_code ec;
            if (!isRegularFileLong(resolved, ec) || ec)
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
        if (!exists || !isPathWithinDirectory(resolved, projectDir))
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

struct PreparedDirectory
{
    bool ok = false;
    bool existedBefore = false;
    std::filesystem::path createdTopDir;
    std::vector<std::filesystem::path> createdChildren;
    std::optional<StorageError> error;

    void rollback() const
    {
        std::error_code ec;
        if (!existedBefore)
        {
            if (!createdTopDir.empty())
                removeAllLong(createdTopDir, ec);
            return;
        }
        // Only remove entries created inside a pre-existing empty directory.
        for (auto it = createdChildren.rbegin(); it != createdChildren.rend(); ++it)
        {
            std::error_code rmEc;
            removeAllLong(*it, rmEc);
        }
    }
};

std::filesystem::path findHighestMissingAncestor(const std::filesystem::path &targetDir)
{
    std::error_code ec;
    auto norm = std::filesystem::absolute(targetDir, ec);
    if (ec)
        norm = targetDir;
    norm = norm.lexically_normal();
    if (norm.has_filename() && norm.filename().empty())
        norm = norm.parent_path();

    auto cursor = norm;
    std::filesystem::path highestMissing = cursor;
    while (!cursor.empty())
    {
        std::error_code existsEc;
        if (pathExistsLong(cursor, existsEc) && !existsEc)
            break;
        highestMissing = cursor;
        auto parent = cursor.parent_path();
        if (parent == cursor)
            break;
        cursor = std::move(parent);
    }
    return highestMissing;
}

PreparedDirectory prepareEmptyTargetDir(const std::filesystem::path &targetDir)
{
    PreparedDirectory prepared;
    if (targetDir.empty())
    {
        prepared.error = StorageError{StorageErrorCode::InvalidPath, {}, "Target project directory is empty"};
        return prepared;
    }

    const auto targetUtf8 = pathToUtf8(targetDir);
    std::error_code ec;
    const bool exists = pathExistsLong(targetDir, ec);
    if (ec)
    {
        prepared.error =
            StorageError{StorageErrorCode::IoError, targetUtf8, "Failed to inspect target directory: " + ec.message()};
        return prepared;
    }

    if (exists)
    {
        if (!isDirectoryLong(targetDir, ec) || ec)
        {
            prepared.error =
                StorageError{StorageErrorCode::TargetNotEmpty, targetUtf8, "Target path exists and is not a directory"};
            return prepared;
        }
        const bool empty = isDirectoryEmptyLong(targetDir, ec);
        if (ec)
        {
            prepared.error =
                StorageError{StorageErrorCode::IoError, targetUtf8, "Failed to read target directory: " + ec.message()};
            return prepared;
        }
        if (!empty)
        {
            prepared.error =
                StorageError{StorageErrorCode::TargetNotEmpty, targetUtf8, "Target project directory is not empty"};
            return prepared;
        }
        prepared.existedBefore = true;
        prepared.ok = true;
        return prepared;
    }

    prepared.createdTopDir = findHighestMissingAncestor(targetDir);
    createDirectoriesLong(targetDir, ec);
    if (ec)
    {
        prepared.error =
            StorageError{StorageErrorCode::IoError, targetUtf8, "Failed to create target directory: " + ec.message()};
        return prepared;
    }
    prepared.ok = true;
    return prepared;
}

OperationResult copySubtreeSafe(
    const std::filesystem::path &srcDir, const std::filesystem::path &dstDir, const std::filesystem::path &sourceRoot,
    const std::function<OperationResult(const std::filesystem::path &, const std::filesystem::path &)> &copyFileHook)
{
    std::error_code ec;
    const auto longSrc = toNativeLongPath(srcDir);
    if (!std::filesystem::exists(longSrc, ec) || ec)
        return OperationResult::success();

    if (isSymlinkLong(srcDir, ec) && !isPathWithinDirectory(srcDir, sourceRoot))
        return OperationResult::failure({StorageErrorCode::PathEscapesProject, pathToUtf8(srcDir),
                                         "Directory symlink escapes source project folder"});

    if (!isDirectoryLong(srcDir, ec) || ec)
        return OperationResult::failure(
            {StorageErrorCode::IoError, pathToUtf8(srcDir), "Expected a directory while copying project assets"});

    createDirectoriesLong(dstDir, ec);
    if (ec)
        return OperationResult::failure(
            {StorageErrorCode::IoError, pathToUtf8(dstDir), "Failed to create destination subfolder: " + ec.message()});

    std::filesystem::directory_iterator it(longSrc, ec);
    if (ec)
        return OperationResult::failure(
            {StorageErrorCode::IoError, pathToUtf8(srcDir), "Failed to list source subfolder: " + ec.message()});

    for (const auto &entry : it)
    {
        const auto name = entry.path().filename();
        const auto childSrc = srcDir / name;
        const auto childDst = dstDir / name;

        std::error_code statusEc;
        const auto symStatus = entry.symlink_status(statusEc);
        if (statusEc)
            return OperationResult::failure(
                {StorageErrorCode::IoError, pathToUtf8(childSrc), "Failed to inspect entry: " + statusEc.message()});

        if (std::filesystem::is_symlink(symStatus))
        {
            std::error_code targetEc;
            const auto resolved = std::filesystem::canonical(toNativeLongPath(childSrc), targetEc);
            if (targetEc || !isPathWithinDirectory(resolved, sourceRoot))
                return OperationResult::failure({StorageErrorCode::PathEscapesProject, pathToUtf8(childSrc),
                                                 "Symlink target escapes source project directory"});
        }

        std::error_code realStatusEc;
        const auto status = std::filesystem::status(toNativeLongPath(childSrc), realStatusEc);
        if (realStatusEc)
            return OperationResult::failure({StorageErrorCode::IoError, pathToUtf8(childSrc),
                                             "Failed to resolve entry: " + realStatusEc.message()});

        if (std::filesystem::is_directory(status))
        {
            if (auto sub = copySubtreeSafe(childSrc, childDst, sourceRoot, copyFileHook); !sub)
                return sub;
        }
        else if (std::filesystem::is_regular_file(status))
        {
            if (copyFileHook)
            {
                if (auto hooked = copyFileHook(childSrc, childDst); !hooked)
                    return hooked;
            }
            else
            {
                std::error_code copyEc;
                if (!copyFileLong(childSrc, childDst, copyEc) || copyEc)
                    return OperationResult::failure(
                        {StorageErrorCode::IoError, pathToUtf8(childDst),
                         "Failed to copy project asset: " + (copyEc ? copyEc.message() : "unknown error")});
            }
        }
    }

    return OperationResult::success();
}

struct LoadedProjectPayload
{
    bool ok = false;
    std::optional<StorageError> error;
    ProjectSnapshot snapshot;
    std::vector<MissingMedia> missingMedia;
    std::optional<BackupInfo> newerBackup;
};

LoadedProjectPayload loadProjectFromDisk(const std::filesystem::path &projectDir,
                                         const std::filesystem::path &jsonFilePath, bool scanBackups,
                                         bool cleanAbandonedTemps)
{
    LoadedProjectPayload out;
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

    // Validate model invariants before touching the directory or swapping the session.
    if (auto err = CommandBus::validateSnapshot(decoded.snapshot))
    {
        out.error = StorageError{StorageErrorCode::ModelValidationFailed, "$", err->message};
        return out;
    }

    out.snapshot = std::move(decoded.snapshot);
    out.missingMedia = scanMissingMedia(projectDir, out.snapshot);
    if (scanBackups)
        out.newerBackup = findNewerBackup(projectDir);
    if (cleanAbandonedTemps)
        cleanupAbandonedTempFiles(projectDir, kProjectFileName);

    out.ok = true;
    return out;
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
          currentProjectId(bus->snapshot().id)
    {
        if (!options.clock.steadyNow)
            options.clock.steadyNow = [] { return std::chrono::steady_clock::now(); };
        if (!options.clock.systemNow)
            options.clock.systemNow = [] { return std::chrono::system_clock::now(); };
        attachBusObserver();
    }

    ~Impl()
    {
        // Prevent any future dispatched completions from touching this session.
        alive->store(false, std::memory_order_release);
        // Wait for any in-flight disk writes/copies to finish cleanly before
        // destroying session state.
        worker.stopAndJoin();
        if (bus && busObserverToken != 0)
            bus->removeObserver(busObserverToken);
    }

    Options options;
    std::shared_ptr<std::atomic<bool>> alive;
    std::shared_ptr<CompletionQueue> completions;
    SerialIoWorker worker;

    std::unique_ptr<CommandBus> bus;
    ObserverToken busObserverToken = 0;
    Id currentProjectId;
    std::uint64_t projectGeneration = 1;

    std::optional<std::filesystem::path> projectDir;
    std::optional<std::uint64_t> savedRevision;
    std::optional<std::uint64_t> lastAutosavedRevision;
    std::optional<SteadyTimePoint> dirtySince;
    std::optional<SystemTimePoint> lastAutosaveTimestamp;
    bool autosaveInFlight = false;

    std::vector<MissingMedia> missingMedia;
    std::optional<BackupInfo> newerBackup;
    std::optional<StorageError> lastAutosaveError;

    bool notifying = false;
    ObserverToken nextObserverToken = 1;
    std::vector<ObserverEntry> observers;
    AutosaveCallback autosaveCallback;

    bool hasUnsavedChanges() const noexcept
    {
        if (!projectDir.has_value() || !savedRevision.has_value())
            return true;
        return bus->revision() != *savedRevision;
    }

    bool needsAutosave() const noexcept
    {
        if (!projectDir.has_value() || !hasUnsavedChanges())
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
    }

    void notifyObservers(const SessionChangeEvent &event)
    {
        struct NotifyGuard
        {
            Impl &self;
            explicit NotifyGuard(Impl &impl) noexcept : self(impl)
            {
                self.notifying = true;
            }
            ~NotifyGuard()
            {
                self.notifying = false;
                std::erase_if(self.observers, [](const ObserverEntry &entry) { return !entry.active; });
            }
        };

        const std::size_t initialCount = observers.size();
        NotifyGuard guard(*this);
        for (std::size_t i = 0; i < initialCount; ++i)
        {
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

    void installNewBus(std::unique_ptr<CommandBus> newBus, std::filesystem::path newDir,
                       std::optional<std::uint64_t> newSavedRevision, std::optional<std::uint64_t> newAutosavedRevision,
                       std::vector<MissingMedia> newMissingMedia, std::optional<BackupInfo> newNewerBackup)
    {
        if (bus && busObserverToken != 0)
            bus->removeObserver(busObserverToken);

        bus = std::move(newBus);
        currentProjectId = bus->snapshot().id;
        ++projectGeneration;
        projectDir = std::move(newDir);
        savedRevision = newSavedRevision;
        lastAutosavedRevision = newAutosavedRevision;
        dirtySince.reset();
        lastAutosaveError.reset();
        missingMedia = std::move(newMissingMedia);
        newerBackup = std::move(newNewerBackup);

        attachBusObserver();
        notifyObservers(SessionChangeEvent{currentProjectId, bus->revision(), {currentProjectId}, true});
    }

    void postToMessageThread(std::function<void()> fn) const
    {
        auto aliveFlag = alive;
        auto guarded = [aliveFlag = std::move(aliveFlag), task = std::move(fn)]() mutable {
            if (!aliveFlag->load(std::memory_order_acquire))
                return;
            if (task)
                task();
        };

        if (options.dispatcher)
            options.dispatcher(std::move(guarded));
        else
            completions->push(std::move(guarded));
    }

    OperationResult applyCreateCompletion(const std::filesystem::path &targetDir, const ProjectSnapshot &snap,
                                          OperationResult ioResult)
    {
        if (!ioResult)
            return ioResult;

        auto created = CommandBus::fromSnapshot(snap, nextReplacementRevision());
        if (!created)
        {
            return OperationResult::failure({StorageErrorCode::ModelValidationFailed, "$",
                                             created.error ? created.error->message : "Failed to initialize bus"});
        }

        const auto rev = created.bus->revision();
        installNewBus(std::move(created.bus), targetDir, rev, rev, {}, std::nullopt);
        return OperationResult::success();
    }

    OpenResult applyOpenCompletion(const std::filesystem::path &targetDir, LoadedProjectPayload payload,
                                   bool markUnsaved)
    {
        OpenResult res;
        if (!payload.ok)
        {
            res.error = std::move(payload.error);
            return res;
        }

        auto loaded = CommandBus::fromSnapshot(payload.snapshot, nextReplacementRevision());
        if (!loaded)
        {
            res.error = StorageError{StorageErrorCode::ModelValidationFailed, "$",
                                     loaded.error ? loaded.error->message : "Project failed model validation"};
            return res;
        }

        const auto rev = loaded.bus->revision();
        const std::optional<std::uint64_t> newSavedRev = markUnsaved ? std::nullopt : std::optional<std::uint64_t>(rev);
        res.missingMedia = payload.missingMedia;
        res.newerBackup = payload.newerBackup;

        installNewBus(std::move(loaded.bus), targetDir, newSavedRev, rev, std::move(payload.missingMedia),
                      std::move(payload.newerBackup));
        res.ok = true;
        return res;
    }

    OperationResult applySaveCompletion(std::uint64_t capturedGen, std::uint64_t capturedRev,
                                        const std::filesystem::path &targetDir, OperationResult ioResult)
    {
        if (ioResult && capturedGen == projectGeneration && projectDir.has_value() && *projectDir == targetDir)
        {
            savedRevision = capturedRev;
            lastAutosavedRevision = capturedRev;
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
        if (ioResult && capturedGen == projectGeneration)
        {
            projectDir = targetDir;
            savedRevision = capturedRev;
            lastAutosavedRevision = capturedRev;
            missingMedia = std::move(newMissing);
            newerBackup.reset();
            if (!hasUnsavedChanges())
                dirtySince.reset();
        }
        return ioResult;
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
    auto validated = CommandBus::create(init, 0);
    if (!validated)
    {
        return OperationResult::failure({StorageErrorCode::ModelValidationFailed, "$",
                                         validated.error ? validated.error->message : "Invalid project metadata"});
    }

    const auto snap = validated.bus->snapshot();
    const auto atomicOpts = impl_->options.atomicWriteOptions;
    const auto beforeWrite = impl_->options.beforeWriteHook;

    auto promise = std::make_shared<std::promise<OperationResult>>();
    auto future = promise->get_future();

    impl_->worker.enqueue([targetDir, snap, atomicOpts, beforeWrite, promise]() {
        auto serialized = serializeProject(snap);
        if (!serialized)
        {
            promise->set_value(OperationResult::failure(std::move(*serialized.error)));
            return;
        }

        auto prepared = prepareEmptyTargetDir(targetDir);
        if (!prepared.ok)
        {
            promise->set_value(OperationResult::failure(std::move(*prepared.error)));
            return;
        }

        const auto mediaDir = targetDir / utf8ToPath(kMediaDirName);
        const auto stemsDir = targetDir / utf8ToPath(kStemsDirName);
        const auto backupsDir = targetDir / utf8ToPath(kBackupsDirName);
        const auto cacheDir = targetDir / utf8ToPath(kCacheDirName);
        const auto analysisDir = cacheDir / utf8ToPath(kAnalysisCacheSubdir);

        std::error_code ec;
        createDirectoriesLong(mediaDir, ec);
        if (!ec)
            prepared.createdChildren.push_back(mediaDir);
        if (!ec)
            createDirectoriesLong(stemsDir, ec);
        if (!ec)
            prepared.createdChildren.push_back(stemsDir);
        if (!ec)
            createDirectoriesLong(backupsDir, ec);
        if (!ec)
            prepared.createdChildren.push_back(backupsDir);
        if (!ec)
            createDirectoriesLong(analysisDir, ec);
        if (!ec)
            prepared.createdChildren.push_back(cacheDir);
        if (ec)
        {
            prepared.rollback();
            promise->set_value(OperationResult::failure({StorageErrorCode::IoError, pathToUtf8(targetDir),
                                                         "Failed to create project folders: " + ec.message()}));
            return;
        }

        const auto projectFile = targetDir / utf8ToPath(kProjectFileName);
        if (beforeWrite)
            beforeWrite(projectFile);
        auto written = atomicWriteFile(projectFile, serialized.jsonText, atomicOpts);
        if (!written)
        {
            prepared.rollback();
            promise->set_value(std::move(written));
            return;
        }
        prepared.createdChildren.push_back(projectFile);
        promise->set_value(OperationResult::success());
    });

    auto ioRes = future.get();
    return impl_->applyCreateCompletion(targetDir, snap, std::move(ioRes));
}

void ProjectSession::createProjectAsync(const std::filesystem::path &targetDir, const ProjectInit &init,
                                        OperationCallback callback)
{
    auto validated = CommandBus::create(init, 0);
    if (!validated)
    {
        auto err = OperationResult::failure({StorageErrorCode::ModelValidationFailed, "$",
                                             validated.error ? validated.error->message : "Invalid project metadata"});
        if (callback)
            callback(std::move(err));
        return;
    }

    const auto snap = validated.bus->snapshot();
    const auto atomicOpts = impl_->options.atomicWriteOptions;
    const auto beforeWrite = impl_->options.beforeWriteHook;

    impl_->worker.enqueue([this, targetDir, snap, atomicOpts, beforeWrite, cb = std::move(callback)]() mutable {
        OperationResult ioRes = OperationResult::success();
        auto serialized = serializeProject(snap);
        if (!serialized)
        {
            ioRes = OperationResult::failure(std::move(*serialized.error));
        }
        else
        {
            auto prepared = prepareEmptyTargetDir(targetDir);
            if (!prepared.ok)
            {
                ioRes = OperationResult::failure(std::move(*prepared.error));
            }
            else
            {
                const auto mediaDir = targetDir / utf8ToPath(kMediaDirName);
                const auto stemsDir = targetDir / utf8ToPath(kStemsDirName);
                const auto backupsDir = targetDir / utf8ToPath(kBackupsDirName);
                const auto cacheDir = targetDir / utf8ToPath(kCacheDirName);
                const auto analysisDir = cacheDir / utf8ToPath(kAnalysisCacheSubdir);

                std::error_code ec;
                createDirectoriesLong(mediaDir, ec);
                if (!ec)
                    prepared.createdChildren.push_back(mediaDir);
                if (!ec)
                    createDirectoriesLong(stemsDir, ec);
                if (!ec)
                    prepared.createdChildren.push_back(stemsDir);
                if (!ec)
                    createDirectoriesLong(backupsDir, ec);
                if (!ec)
                    prepared.createdChildren.push_back(backupsDir);
                if (!ec)
                    createDirectoriesLong(analysisDir, ec);
                if (!ec)
                    prepared.createdChildren.push_back(cacheDir);

                if (ec)
                {
                    prepared.rollback();
                    ioRes = OperationResult::failure({StorageErrorCode::IoError, pathToUtf8(targetDir),
                                                      "Failed to create project folders: " + ec.message()});
                }
                else
                {
                    const auto projectFile = targetDir / utf8ToPath(kProjectFileName);
                    if (beforeWrite)
                        beforeWrite(projectFile);
                    ioRes = atomicWriteFile(projectFile, serialized.jsonText, atomicOpts);
                    if (!ioRes)
                        prepared.rollback();
                }
            }
        }

        impl_->postToMessageThread([this, targetDir, snap, ioRes = std::move(ioRes), cb = std::move(cb)]() mutable {
            auto result = impl_->applyCreateCompletion(targetDir, snap, std::move(ioRes));
            if (cb)
                cb(std::move(result));
        });
    });
}

OpenResult ProjectSession::openProject(const std::filesystem::path &projectDir)
{
    auto promise = std::make_shared<std::promise<LoadedProjectPayload>>();
    auto future = promise->get_future();

    impl_->worker.enqueue([projectDir, promise]() {
        const auto jsonPath = projectDir / utf8ToPath(kProjectFileName);
        promise->set_value(loadProjectFromDisk(projectDir, jsonPath, true, true));
    });

    auto payload = future.get();
    return impl_->applyOpenCompletion(projectDir, std::move(payload), false);
}

void ProjectSession::openProjectAsync(const std::filesystem::path &projectDir, OpenCallback callback)
{
    impl_->worker.enqueue([this, projectDir, cb = std::move(callback)]() mutable {
        const auto jsonPath = projectDir / utf8ToPath(kProjectFileName);
        auto payload = loadProjectFromDisk(projectDir, jsonPath, true, true);
        impl_->postToMessageThread([this, projectDir, payload = std::move(payload), cb = std::move(cb)]() mutable {
            auto result = impl_->applyOpenCompletion(projectDir, std::move(payload), false);
            if (cb)
                cb(std::move(result));
        });
    });
}

OpenResult ProjectSession::openBackup(const std::filesystem::path &backupPath)
{
    if (!impl_->projectDir.has_value())
    {
        OpenResult res;
        res.error = StorageError{StorageErrorCode::NoProjectDirectory, pathToUtf8(backupPath),
                                 "Cannot recover backup without an open project directory"};
        return res;
    }

    const auto targetDir = *impl_->projectDir;
    auto promise = std::make_shared<std::promise<LoadedProjectPayload>>();
    auto future = promise->get_future();

    impl_->worker.enqueue([targetDir, backupPath, promise]() {
        promise->set_value(loadProjectFromDisk(targetDir, backupPath, false, false));
    });

    auto payload = future.get();
    return impl_->applyOpenCompletion(targetDir, std::move(payload), true);
}

void ProjectSession::openBackupAsync(const std::filesystem::path &backupPath, OpenCallback callback)
{
    if (!impl_->projectDir.has_value())
    {
        OpenResult res;
        res.error = StorageError{StorageErrorCode::NoProjectDirectory, pathToUtf8(backupPath),
                                 "Cannot recover backup without an open project directory"};
        if (callback)
            callback(std::move(res));
        return;
    }

    const auto targetDir = *impl_->projectDir;
    impl_->worker.enqueue([this, targetDir, backupPath, cb = std::move(callback)]() mutable {
        auto payload = loadProjectFromDisk(targetDir, backupPath, false, false);
        impl_->postToMessageThread([this, targetDir, payload = std::move(payload), cb = std::move(cb)]() mutable {
            auto result = impl_->applyOpenCompletion(targetDir, std::move(payload), true);
            if (cb)
                cb(std::move(result));
        });
    });
}

OperationResult ProjectSession::saveProject()
{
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
    const auto beforeWrite = impl_->options.beforeWriteHook;

    auto promise = std::make_shared<std::promise<OperationResult>>();
    auto future = promise->get_future();

    impl_->worker.enqueue([targetDir, snap, atomicOpts, beforeWrite, promise]() {
        auto serialized = serializeProject(snap);
        if (!serialized)
        {
            promise->set_value(OperationResult::failure(std::move(*serialized.error)));
            return;
        }

        const auto projectFile = targetDir / utf8ToPath(kProjectFileName);
        if (beforeWrite)
            beforeWrite(projectFile);
        auto written = atomicWriteFile(projectFile, serialized.jsonText, atomicOpts);
        if (written)
            cleanupAbandonedTempFiles(targetDir, kProjectFileName);
        promise->set_value(std::move(written));
    });

    auto ioRes = future.get();
    return impl_->applySaveCompletion(capturedGen, capturedRev, targetDir, std::move(ioRes));
}

void ProjectSession::saveProjectAsync(OperationCallback callback)
{
    if (!impl_->projectDir.has_value())
    {
        auto err = OperationResult::failure(
            {StorageErrorCode::NoProjectDirectory, {}, "Project has no directory; use saveProjectAs"});
        if (callback)
            callback(std::move(err));
        return;
    }

    const auto snap = impl_->bus->snapshot();
    const auto capturedRev = impl_->bus->revision();
    const auto capturedGen = impl_->projectGeneration;
    const auto targetDir = *impl_->projectDir;
    const auto atomicOpts = impl_->options.atomicWriteOptions;
    const auto beforeWrite = impl_->options.beforeWriteHook;

    impl_->worker.enqueue(
        [this, targetDir, snap, capturedRev, capturedGen, atomicOpts, beforeWrite, cb = std::move(callback)]() mutable {
            OperationResult ioRes = OperationResult::success();
            auto serialized = serializeProject(snap);
            if (!serialized)
            {
                ioRes = OperationResult::failure(std::move(*serialized.error));
            }
            else
            {
                const auto projectFile = targetDir / utf8ToPath(kProjectFileName);
                if (beforeWrite)
                    beforeWrite(projectFile);
                ioRes = atomicWriteFile(projectFile, serialized.jsonText, atomicOpts);
                if (ioRes)
                    cleanupAbandonedTempFiles(targetDir, kProjectFileName);
            }

            impl_->postToMessageThread(
                [this, capturedGen, capturedRev, targetDir, ioRes = std::move(ioRes), cb = std::move(cb)]() mutable {
                    auto result = impl_->applySaveCompletion(capturedGen, capturedRev, targetDir, std::move(ioRes));
                    if (cb)
                        cb(std::move(result));
                });
        });
}

OperationResult ProjectSession::saveProjectAs(const std::filesystem::path &targetDir)
{
    const auto snap = impl_->bus->snapshot();
    const auto capturedRev = impl_->bus->revision();
    const auto capturedGen = impl_->projectGeneration;
    const auto sourceDir = impl_->projectDir;
    const auto atomicOpts = impl_->options.atomicWriteOptions;
    const auto beforeWrite = impl_->options.beforeWriteHook;
    const auto copyHook = impl_->options.copyFileHook;

    struct SaveAsIoOutput
    {
        OperationResult result;
        std::vector<MissingMedia> missingMedia;
    };

    auto promise = std::make_shared<std::promise<SaveAsIoOutput>>();
    auto future = promise->get_future();

    impl_->worker.enqueue([targetDir, sourceDir, snap, atomicOpts, beforeWrite, copyHook, promise]() {
        if (sourceDir.has_value() && isPathInsideOrEqual(targetDir, *sourceDir))
        {
            promise->set_value(
                {OperationResult::failure({StorageErrorCode::DestinationInsideSource, pathToUtf8(targetDir),
                                           "Destination folder cannot be inside the current project"}),
                 {}});
            return;
        }

        if (auto pathErr = checkMediaPathsForSaveAs(snap))
        {
            promise->set_value({OperationResult::failure(std::move(*pathErr)), {}});
            return;
        }

        auto serialized = serializeProject(snap);
        if (!serialized)
        {
            promise->set_value({OperationResult::failure(std::move(*serialized.error)), {}});
            return;
        }

        auto prepared = prepareEmptyTargetDir(targetDir);
        if (!prepared.ok)
        {
            promise->set_value({OperationResult::failure(std::move(*prepared.error)), {}});
            return;
        }

        const auto dstMedia = targetDir / utf8ToPath(kMediaDirName);
        const auto dstStems = targetDir / utf8ToPath(kStemsDirName);

        std::error_code ec;
        createDirectoriesLong(dstMedia, ec);
        if (!ec)
            prepared.createdChildren.push_back(dstMedia);
        if (!ec)
            createDirectoriesLong(dstStems, ec);
        if (!ec)
            prepared.createdChildren.push_back(dstStems);
        if (ec)
        {
            prepared.rollback();
            promise->set_value({OperationResult::failure({StorageErrorCode::IoError, pathToUtf8(targetDir),
                                                          "Failed to create media/stems folders: " + ec.message()}),
                                {}});
            return;
        }

        // Copy media/ and stems/ only; intentionally skip backups/ and cache/.
        if (sourceDir.has_value())
        {
            if (auto r = copySubtreeSafe(*sourceDir / utf8ToPath(kMediaDirName), dstMedia, *sourceDir, copyHook); !r)
            {
                prepared.rollback();
                promise->set_value({std::move(r), {}});
                return;
            }
            if (auto r = copySubtreeSafe(*sourceDir / utf8ToPath(kStemsDirName), dstStems, *sourceDir, copyHook); !r)
            {
                prepared.rollback();
                promise->set_value({std::move(r), {}});
                return;
            }
        }

        // Write projeto.json LAST so a mid-copy failure or crash never leaves
        // a folder that looks like a complete valid project.
        const auto projectFile = targetDir / utf8ToPath(kProjectFileName);
        if (beforeWrite)
            beforeWrite(projectFile);
        auto written = atomicWriteFile(projectFile, serialized.jsonText, atomicOpts);
        if (!written)
        {
            prepared.rollback();
            promise->set_value({std::move(written), {}});
            return;
        }
        prepared.createdChildren.push_back(projectFile);

        auto missing = scanMissingMedia(targetDir, snap);
        promise->set_value({OperationResult::success(), std::move(missing)});
    });

    auto output = future.get();
    return impl_->applySaveAsCompletion(capturedGen, capturedRev, targetDir, std::move(output.missingMedia),
                                        std::move(output.result));
}

void ProjectSession::saveProjectAsAsync(const std::filesystem::path &targetDir, OperationCallback callback)
{
    const auto snap = impl_->bus->snapshot();
    const auto capturedRev = impl_->bus->revision();
    const auto capturedGen = impl_->projectGeneration;
    const auto sourceDir = impl_->projectDir;
    const auto atomicOpts = impl_->options.atomicWriteOptions;
    const auto beforeWrite = impl_->options.beforeWriteHook;
    const auto copyHook = impl_->options.copyFileHook;

    impl_->worker.enqueue([this, targetDir, sourceDir, snap, capturedRev, capturedGen, atomicOpts, beforeWrite,
                           copyHook, cb = std::move(callback)]() mutable {
        OperationResult ioRes = OperationResult::success();
        std::vector<MissingMedia> missing;

        if (sourceDir.has_value() && isPathInsideOrEqual(targetDir, *sourceDir))
        {
            ioRes = OperationResult::failure({StorageErrorCode::DestinationInsideSource, pathToUtf8(targetDir),
                                              "Destination folder cannot be inside the current project"});
        }
        else if (auto pathErr = checkMediaPathsForSaveAs(snap))
        {
            ioRes = OperationResult::failure(std::move(*pathErr));
        }
        else if (auto serialized = serializeProject(snap); !serialized)
        {
            ioRes = OperationResult::failure(std::move(*serialized.error));
        }
        else
        {
            auto prepared = prepareEmptyTargetDir(targetDir);
            if (!prepared.ok)
            {
                ioRes = OperationResult::failure(std::move(*prepared.error));
            }
            else
            {
                const auto dstMedia = targetDir / utf8ToPath(kMediaDirName);
                const auto dstStems = targetDir / utf8ToPath(kStemsDirName);
                std::error_code ec;
                createDirectoriesLong(dstMedia, ec);
                if (!ec)
                    prepared.createdChildren.push_back(dstMedia);
                if (!ec)
                    createDirectoriesLong(dstStems, ec);
                if (!ec)
                    prepared.createdChildren.push_back(dstStems);

                if (ec)
                {
                    prepared.rollback();
                    ioRes = OperationResult::failure({StorageErrorCode::IoError, pathToUtf8(targetDir),
                                                      "Failed to create media/stems folders: " + ec.message()});
                }
                else
                {
                    if (sourceDir.has_value())
                    {
                        ioRes = copySubtreeSafe(*sourceDir / utf8ToPath(kMediaDirName), dstMedia, *sourceDir, copyHook);
                        if (ioRes)
                            ioRes =
                                copySubtreeSafe(*sourceDir / utf8ToPath(kStemsDirName), dstStems, *sourceDir, copyHook);
                    }
                    if (!ioRes)
                    {
                        prepared.rollback();
                    }
                    else
                    {
                        const auto projectFile = targetDir / utf8ToPath(kProjectFileName);
                        if (beforeWrite)
                            beforeWrite(projectFile);
                        ioRes = atomicWriteFile(projectFile, serialized.jsonText, atomicOpts);
                        if (!ioRes)
                            prepared.rollback();
                        else
                            missing = scanMissingMedia(targetDir, snap);
                    }
                }
            }
        }

        impl_->postToMessageThread([this, capturedGen, capturedRev, targetDir, missing = std::move(missing),
                                    ioRes = std::move(ioRes), cb = std::move(cb)]() mutable {
            auto result =
                impl_->applySaveAsCompletion(capturedGen, capturedRev, targetDir, std::move(missing), std::move(ioRes));
            if (cb)
                cb(std::move(result));
        });
    });
}

bool ProjectSession::pollAutosave()
{
    if (!impl_->projectDir.has_value() || impl_->autosaveInFlight)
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

    auto nowSystem = impl_->options.clock.systemNow();
    if (impl_->lastAutosaveTimestamp.has_value() && nowSystem <= *impl_->lastAutosaveTimestamp)
        nowSystem = *impl_->lastAutosaveTimestamp + std::chrono::milliseconds(1);
    impl_->lastAutosaveTimestamp = nowSystem;

    const auto fileName = formatAutosaveFileName(nowSystem);
    const auto targetDir = *impl_->projectDir;
    const auto backupsDir = targetDir / utf8ToPath(kBackupsDirName);
    const auto backupFile = backupsDir / utf8ToPath(fileName);
    const auto snap = impl_->bus->snapshot();
    const auto capturedRev = impl_->bus->revision();
    const auto capturedGen = impl_->projectGeneration;
    const auto maxKeep = impl_->options.maxAutosaveFiles;
    const auto atomicOpts = impl_->options.atomicWriteOptions;
    const auto beforeWrite = impl_->options.beforeWriteHook;

    impl_->autosaveInFlight = true;
    // Advance reference time so a failure retries after the next interval rather
    // than spinning tightly on every poll.
    impl_->dirtySince = nowSteady;

    impl_->worker.enqueue([this, backupsDir, backupFile, fileName, snap, capturedRev, capturedGen, maxKeep, atomicOpts,
                           beforeWrite]() {
        OperationResult ioRes = OperationResult::success();
        auto serialized = serializeProject(snap);
        if (!serialized)
        {
            ioRes = OperationResult::failure(std::move(*serialized.error));
        }
        else
        {
            std::error_code dirEc;
            createDirectoriesLong(backupsDir, dirEc);
            if (dirEc)
            {
                ioRes = OperationResult::failure({StorageErrorCode::IoError, pathToUtf8(backupsDir),
                                                  "Failed to create backups directory: " + dirEc.message()});
            }
            else
            {
                if (beforeWrite)
                    beforeWrite(backupFile);
                ioRes = atomicWriteFile(backupFile, serialized.jsonText, atomicOpts);
                if (ioRes)
                {
                    pruneAutosaves(backupsDir, maxKeep);
                    cleanupAbandonedTempFiles(backupsDir, fileName);
                }
            }
        }

        impl_->postToMessageThread([this, capturedGen, capturedRev, backupFile, ioRes = std::move(ioRes)]() mutable {
            impl_->autosaveInFlight = false;
            AutosaveEvent event;
            event.ok = ioRes.ok;
            event.backupPath = ioRes.ok ? backupFile : std::filesystem::path{};
            event.error = ioRes.error;
            event.revision = capturedRev;

            if (capturedGen == impl_->projectGeneration)
            {
                if (ioRes.ok)
                {
                    impl_->lastAutosavedRevision = capturedRev;
                    impl_->lastAutosaveError.reset();
                    if (impl_->bus->revision() == capturedRev)
                        impl_->dirtySince.reset();
                    else
                        impl_->dirtySince = impl_->options.clock.steadyNow();
                }
                else
                {
                    impl_->lastAutosaveError = ioRes.error;
                }
            }

            if (impl_->autosaveCallback)
                impl_->autosaveCallback(event);
        });
    });

    return true;
}

void ProjectSession::pumpCompletions()
{
    impl_->completions->drain();
}

void ProjectSession::waitForPendingOperations()
{
    impl_->worker.waitIdle();
    impl_->completions->drain();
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
            if (impl_->notifying)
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
