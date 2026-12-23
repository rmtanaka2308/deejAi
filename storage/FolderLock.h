#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

namespace deejai::storage
{
// Marks a project folder as open on this computer for as long as the object lives.
//
// The mark lives in the operating system, never on disk, so it vanishes with the process, even in a crash or a
// power cut, and a synced folder has nothing to copy. It belongs to the folder itself, so every path that leads
// there finds it. It does not reach other computers: comparing projeto.json before saving covers those.
class FolderLock
{
  public:
    // Neither a lock nor in use: this system cannot lock the folder.
    struct Attempt
    {
        std::shared_ptr<FolderLock> lock;
        bool inUse = false;
    };

    // Returns `held` itself when it already locks this same folder. Another session, in this process or not,
    // finds the folder in use.
    static Attempt acquire(const std::filesystem::path &dir, const std::shared_ptr<FolderLock> &held);

    ~FolderLock();
    FolderLock(const FolderLock &) = delete;
    FolderLock &operator=(const FolderLock &) = delete;

  private:
    FolderLock() = default;

#if defined(_WIN32)
    void *mutex_ = nullptr;
    std::wstring name_;
#else
    int fd_ = -1;
    std::uint64_t device_ = 0;
    std::uint64_t inode_ = 0;
#endif
};
} // namespace deejai::storage
