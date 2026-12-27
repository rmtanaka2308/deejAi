#pragma once

#include <cstddef>
#include <filesystem>
#include <span>
#include <stdexcept>

namespace deejai::separator
{
class WriteError : public std::runtime_error
{
  public:
    using std::runtime_error::runtime_error;
};

// The disk is of a kind that cannot hold an unfinished file, so making room in it does not help.
class UnsupportedDisk : public WriteError
{
  public:
    using WriteError::WriteError;
};

// A file that the system itself removes when this process ends, even if it is killed, until keep() is called. It has
// its final name only after publish(). Not synced to the disk: the app can always make a stem again.
//
// Everything here throws WriteError.
class UnfinishedFile
{
  public:
    // The folder has to exist, and the target must not.
    explicit UnfinishedFile(const std::filesystem::path &target);
    ~UnfinishedFile();

    UnfinishedFile(const UnfinishedFile &) = delete;
    UnfinishedFile &operator=(const UnfinishedFile &) = delete;

    void write(std::span<const std::byte> bytes);

    // Never replaces a file. Without keep(), the destructor takes the file away again.
    void publish();
    void keep() noexcept
    {
        kept_ = true;
    }

  private:
    std::filesystem::path target_; // in the form that the system calls take
#if defined(_WIN32)
    void *handle_ = nullptr;
#else
    int fd_ = -1;
#endif
    bool published_ = false;
    bool kept_ = false;
};
} // namespace deejai::separator
