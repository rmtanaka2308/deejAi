#pragma once

#include "AtomicFile.h"
#include "CommandBus.h"
#include "StorageTypes.h"

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace deejai
{
// Owns the active CommandBus and its bound project directory, handling create,
// open, save, save-as, backup recovery, and periodic autosave.
//
// Threading contract:
//   - All public methods must be called on the single owner (message/UI) thread.
//   - ProjectSnapshot copies happen on the message thread.
//   - All disk reads, writes, directory copies, and backup pruning execute
//     strictly off the message thread on a dedicated FIFO worker thread.
//   - Nothing ever touches the real-time audio thread (RNF-02).
//   - Destroying ProjectSession waits for any in-flight disk operation to finish
//     and prevents stale dispatched callbacks from touching the destroyed object.
class ProjectSession
{
  public:
    struct Options
    {
        SessionClock clock = SessionClock::system();
        std::chrono::milliseconds autosaveInterval = kDefaultAutosaveInterval;
        std::size_t maxAutosaveFiles = kMaxAutosaveFiles;
        storage::AtomicWriteOptions atomicWriteOptions{};
        // Optional dispatcher used to marshal async completions back to the
        // message thread (e.g., juce::MessageManager::callAsync in the app).
        // When omitted, completions are queued and executed by pumpCompletions()
        // or waitForPendingOperations().
        MessageDispatcher dispatcher;
        // Test hooks executed on the background I/O worker thread.
        std::function<void(const std::filesystem::path &targetPath)> beforeWriteHook;
        std::function<OperationResult(const std::filesystem::path &from, const std::filesystem::path &to)> copyFileHook;
    };

    using OperationCallback = std::function<void(OperationResult)>;
    using OpenCallback = std::function<void(OpenResult)>;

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

    // Current bound project folder, or std::nullopt if the session only exists in memory.
    const std::optional<std::filesystem::path> &projectDirectory() const noexcept;
    const Id &projectId() const noexcept;

    bool hasUnsavedChanges() const noexcept;
    const std::vector<MissingMedia> &missingMedia() const noexcept;
    const std::optional<BackupInfo> &newerBackup() const noexcept;
    const std::optional<StorageError> &lastAutosaveError() const noexcept;

    // Synchronous operations (I/O still runs on the background FIFO worker thread).
    // On failure, the current session, bus, and bound folder remain unchanged.
    OperationResult createProject(const std::filesystem::path &targetDir, const ProjectInit &init);
    OpenResult openProject(const std::filesystem::path &projectDir);
    OpenResult openBackup(const std::filesystem::path &backupPath);
    OperationResult saveProject();
    OperationResult saveProjectAs(const std::filesystem::path &targetDir);

    // Asynchronous operations (snapshot is copied on the message thread, I/O runs
    // on the background FIFO worker thread, completion runs on the message thread).
    void createProjectAsync(const std::filesystem::path &targetDir, const ProjectInit &init,
                            OperationCallback callback = {});
    void openProjectAsync(const std::filesystem::path &projectDir, OpenCallback callback = {});
    void openBackupAsync(const std::filesystem::path &backupPath, OpenCallback callback = {});
    void saveProjectAsync(OperationCallback callback = {});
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
