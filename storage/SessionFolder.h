#pragma once

#include "FolderLock.h"

#include <atomic>
#include <filesystem>
#include <memory>
#include <thread>

namespace deejai::storage
{
// The folder of a project that the person has not saved. It sits beside the ones of other sessions, each named
// with the id of its project, and stays marked as open while this lives.
class SessionFolder
{
  public:
    // Creates and locks the folder and, unless `deferCleanup` is true, starts deleting what old sessions left beside
    // it on a thread of its own. When `legacyRoot` is provided (e.g. old Roaming folder on Windows), applies the same
    // safe cleanup there and removes `legacyRoot` itself only if it becomes completely empty.
    explicit SessionFolder(const std::filesystem::path &dir, std::filesystem::path legacyRoot = {},
                           bool deferCleanup = false);
    // Starts the background cleanup thread when constructed with `deferCleanup = true` (e.g. after startup recovery
    // scanning finishes, so cleanup never holds a folder lock while findRecoverableMixes() scans the same root).
    void startCleanup();
    // Waits only for the folder being deleted at that moment.
    ~SessionFolder();
    SessionFolder(const SessionFolder &) = delete;
    SessionFolder &operator=(const SessionFolder &) = delete;

    // The lock held on this folder, so ProjectSession can reuse it for unsaved autosaves (#236).
    const std::shared_ptr<FolderLock> &lock() const noexcept;

  private:
    const std::filesystem::path root_;
    const std::filesystem::path legacyRoot_;
    const std::shared_ptr<FolderLock> lock_;
    std::atomic<bool> closing_ = false;
    std::thread cleaning_;
};

// Deletes the folders of sessions that ended without saving. A folder stays whole when there is any doubt: in
// use, saved, a shortcut, another name, or holding something that the app does not put there.
void removeOldSessions(const std::filesystem::path &root, const std::atomic<bool> &closing);
} // namespace deejai::storage
