#pragma once

#include "AtomicFile.h"
#include "CommandBus.h"
#include "FolderLock.h"
#include "ProjectFolder.h"
#include "StorageTypes.h"

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace deejai
{
// Owns the active CommandBus and its bound project directory, handling create,
// open, save, save-as, backup recovery, and periodic autosave.
//
// Concurrency and safety guarantees:
//   - All public methods must be called on the single owner (message/UI) thread.
//   - ProjectSnapshot copies happen on the message thread; all disk I/O runs
//     strictly off the message thread on a dedicated FIFO worker thread.
//   - Nothing ever touches the real-time audio thread (RNF-02).
//   - Operations that switch the session or project folder (create, open,
//     openBackup, saveProjectAs) are mutually exclusive: while one is pending,
//     any other operation (including save) fails immediately with
//     StorageErrorCode::OperationPending, and pollAutosave() returns false
//     without losing its deadline.
//   - Editing the bus while an async create/open/openBackup is pending causes
//     that completion to fail with StorageErrorCode::SessionChanged, preserving
//     the edited project. Editing during saveProjectAs is allowed and keeps
//     hasUnsavedChanges() == true.
//   - Replacing the project while notifying observers is rejected with
//     StorageErrorCode::ReentrancyNotAllowed; async completions arriving during
//     a notification are deferred rather than discarded.
//   - Destroying ProjectSession waits for any in-flight disk write to finish
//     and is safe even when triggered from inside an async completion callback.
//   - A project folder is open in one session at a time on this computer, whatever
//     the process or the path used: anywhere else, opening, creating or saving
//     there fails with StorageErrorCode::ProjectInUse. The folder is free again when
//     the session switches projects, is destroyed, or its process ends.
//   - Saving never replaces a projeto.json that someone else changed: it fails with
//     StorageErrorCode::ProjectChangedOnDisk unless called with
//     ExternalChangePolicy::Overwrite. The messages of these two errors are in
//     Portuguese, ready to be shown.
class ProjectSession
{
  public:
    struct Options
    {
        SessionClock clock = SessionClock::system();
        std::chrono::milliseconds autosaveInterval = kDefaultAutosaveInterval;
        std::size_t maxAutosaveFiles = kMaxAutosaveFiles;
        std::chrono::seconds minTempCleanupAge = kDefaultTempCleanupMinAge;
        storage::AtomicWriteOptions atomicWriteOptions{};
        // Optional dispatcher used to marshal async completions back to the
        // message thread (e.g., juce::MessageManager::callAsync in the app).
        // When omitted, completions are queued and executed by pumpCompletions()
        // or waitForPendingOperations().
        // It must only schedule the function, never run it before returning.
        MessageDispatcher dispatcher;
        // The name of the folder in stems/ with what was separated from a song, given its WAV. Nothing when the song
        // cannot be read. Runs on the background I/O worker thread, and only when there is something to take along.
        // Without it, the first save takes no stems.
        std::function<std::optional<std::string>(const std::filesystem::path &wav)> stemsFolderOf;
        // Test hooks executed on the background I/O worker thread.
        std::function<void(const std::filesystem::path &targetPath)> beforeWriteHook;
        std::function<OperationResult(const std::filesystem::path &from, const std::filesystem::path &to)> copyFileHook;
        // Test hook: acts like a system that cannot lock a folder.
        bool simulateNoFolderLock = false;
    };

    using OperationCallback = std::function<void(OperationResult)>;
    using OpenCallback = std::function<void(OpenResult)>;
    // A project that was read and checked, and that can take the place of the open one. While this lives its folder
    // counts as open, so no other copy of the app changes it.
    struct Loaded;
    struct LoadResult
    {
        // Null when there is an error.
        std::shared_ptr<Loaded> project;
        std::optional<StorageError> error;
    };
    using LoadCallback = std::function<void(LoadResult)>;

    ProjectSession();
    explicit ProjectSession(Options options);
    ~ProjectSession();

    ProjectSession(const ProjectSession &) = delete;
    ProjectSession &operator=(const ProjectSession &) = delete;
    ProjectSession(ProjectSession &&) = delete;
    ProjectSession &operator=(ProjectSession &&) = delete;

    // Active command bus (always non-null). Replaced on successful create/open/openBackup.
    CommandBus &bus() noexcept;
    const CommandBus &bus() const noexcept;

    // Current bound project folder (always absolute), or std::nullopt if in memory only.
    const std::optional<std::filesystem::path> &projectDirectory() const noexcept;
    const Id &projectId() const noexcept;

    // Where the songs of a project that was never saved are. Its first save copies from there.
    // `lock` lets the session reuse the FolderLock already held by SessionFolder for unsaved autosaves (#236).
    // Without a lock, the session does not write automatic copies in the unsaved folder (neither in pollAutosave()
    // nor in flushUnsavedAutosave()).
    void setUnsavedFolder(const std::filesystem::path &directory, std::shared_ptr<storage::FolderLock> lock = {});
    // Writes a final autosave in the unsaved folder on app shutdown when there are unsaved changes (#236).
    OperationResult flushUnsavedAutosave();
    // Recovers an unsaved mix from `sessionDir`, keeping the folder locked and leaving files untouched on failure.
    OpenResult recoverUnsavedMix(const std::filesystem::path &sessionDir);
    // Where each file of the project is, also while it was never saved. Follows saveProjectAs().
    const ProjectFolder &files() const noexcept;

    bool hasUnsavedChanges() const noexcept;
    const std::vector<MissingMedia> &missingMedia() const noexcept;
    const std::optional<BackupInfo> &newerBackup() const noexcept;
    const std::optional<StorageError> &lastAutosaveError() const noexcept;

    // Synchronous operations (I/O still runs on the background FIFO worker thread).
    // On failure, the current session, bus, and bound folder remain unchanged.
    OperationResult createProject(const std::filesystem::path &targetDir, const ProjectInit &init);
    OpenResult openProject(const std::filesystem::path &projectDir);
    OpenResult openBackup(const std::filesystem::path &backupPath);
    OperationResult saveProject(ExternalChangePolicy policy = ExternalChangePolicy::Refuse);
    // The new folder gets the songs, the stems and the analyses, but not the backups. The folder of before stays as it
    // is, and files() goes on finding there what was already in use.
    OperationResult saveProjectAs(const std::filesystem::path &targetDir);

    // Asynchronous operations (snapshot is copied on the message thread, I/O runs
    // on the background FIFO worker thread, completion runs on the message thread).
    void createProjectAsync(const std::filesystem::path &targetDir, const ProjectInit &init,
                            OperationCallback callback = {});
    void openProjectAsync(const std::filesystem::path &projectDir, OpenCallback callback = {});
    void openBackupAsync(const std::filesystem::path &backupPath, OpenCallback callback = {});

    // Opening in two steps, for whoever has to stop using bus() in between. During the first one the open project goes
    // on: it may change, and be saved. Nothing in the other folder changes. Besides what openProject() can say, the
    // folder may be the open one (AlreadyOpen), and one without a project is an InvalidPath, or an
    // UnfinishedSave when a save stopped before its end.
    enum class OpenVersion
    {
        Saved,
        NewerBackup,
    };
    void loadProjectAsync(const std::filesystem::path &projectDir, LoadCallback callback);
    // What was read. Only until it takes the place of the open one.
    static const ProjectSnapshot &snapshotOf(const Loaded &project, OpenVersion version = OpenVersion::Saved);
    // Last write time of projeto.json captured while loading `project`, if available.
    static const std::optional<std::filesystem::file_time_type> &savedLastWriteTimeOf(const Loaded &project);
    // The newest valid autosave found alongside `project`, if any.
    static const std::optional<BackupInfo> &newerBackupOf(const Loaded &project);
    // The second step happens at once, and what was not saved is lost. bus() is destroyed, so nobody may still refer to
    // it. Fails only while notifying observers or while another operation that switches projects or folders is pending,
    // and then nothing changed. Each loaded project serves once. The copies of what is lost are declined, as in
    // declineCopies().
    OperationResult replaceProject(Loaded &project, OpenVersion version = OpenVersion::Saved);
    // The same with an empty project that was never saved, which still needs a setUnsavedFolder().
    OperationResult startNewProject();
    // The person let go of what is not saved, so its automatic copies are not offered when the project opens again.
    // They stay on the disk. Does nothing when all is saved. Whoever closes the app calls this first.
    void declineCopies();

    void saveProjectAsync(OperationCallback callback = {}, ExternalChangePolicy policy = ExternalChangePolicy::Refuse);
    void saveProjectAsAsync(const std::filesystem::path &targetDir, OperationCallback callback = {});

    // Checks the configured clock and dirty state; if an autosave is due,
    // enqueues an atomic backup write into `<projectDir>/backups/` and returns true.
    bool pollAutosave();

    // Runs any ready async completions queued when no custom dispatcher is set.
    void pumpCompletions();

    // Waits for all queued background I/O tasks to finish, then runs ready completions.
    void waitForPendingOperations();

    // Observers remain attached across project swaps and receive the updated
    // projectId along with `projectReplaced = true` when the bus is replaced.
    ObserverToken addObserver(SessionChangeCallback callback);
    void removeObserver(ObserverToken token);
    void setAutosaveCallback(AutosaveCallback callback);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace deejai
