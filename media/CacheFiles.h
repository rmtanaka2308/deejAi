#pragma once

#include "PlatformFile.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

struct AVMurMur3;

// What the caches of large audio files share: how they check a file, know that it is in use and choose what leaves.
namespace deejai::media::detail
{
// 128-bit MurmurHash3, from FFmpeg. It is over ten times faster than SHA-256, so every file can be checked whole each
// time it is used. It protects from accidents, not from someone who builds two files with the same hash on purpose:
// all they would get is their own song playing in place of their other song.
class ContentHash
{
  public:
    // Throws std::bad_alloc.
    ContentHash();

    void update(const void *data, std::size_t size) noexcept;

    // 32 lowercase hex digits. Ends the hash, so call it once.
    std::string hexDigest();

  private:
    struct Release
    {
        void operator()(AVMurMur3 *state) const noexcept;
    };
    std::unique_ptr<AVMurMur3, Release> state_;
};

// Reads the whole file with little memory. Calls onBlock with the part that is done before each block, and it may throw
// to stop. Empty when the file cannot be read, and then heldByAnother says if it is only for now.
template <class Hash>
std::optional<std::string> hashFile(const std::filesystem::path &path, const std::function<void(double)> &onBlock,
                                    std::string &errorMessage, bool *heldByAnother = nullptr)
{
    SourceFile file;
    const auto failed = [&]() -> std::optional<std::string> {
        if (heldByAnother != nullptr)
            *heldByAnother = file.heldByAnother();
        return {};
    };
    if (!file.open(path, errorMessage))
        return failed();
    Hash hash;
    std::vector<std::uint8_t> block(256 * 1024);
    std::uint64_t done = 0;
    for (std::size_t got = 1; got > 0; done += got)
    {
        onBlock(std::min(1.0, static_cast<double>(done) / (file.size() + 1.0)));
        if (!file.read(block.data(), block.size(), got, errorMessage))
            return failed();
        hash.update(block.data(), got);
    }
    return hash.hexDigest();
}

// While one exists, its file is in use. The last use is recorded by us, because many systems do not do it, and in the
// access time, because Tracktion reloads a file whose modification time changes. If it cannot be recorded, the file
// only looks older than it is.
struct Pin
{
    explicit Pin(std::filesystem::path file) : path(std::move(file))
    {
        markFileUsed(path);
    }
    ~Pin()
    {
        markFileUsed(path);
    }
    Pin(const Pin &) = delete;
    Pin &operator=(const Pin &) = delete;

    const std::filesystem::path path;
};

// Every pinned file of the process, by its canonical path, so that calls with different spellings of the same folder
// see each other. Callbacks never run with the mutex locked, because they may start another preparation.
struct Pins
{
    std::mutex mutex;
    std::map<std::filesystem::path, std::weak_ptr<const Pin>> files;

    std::shared_ptr<const Pin> pin(const std::filesystem::path &path)
    {
        auto &file = files[path];
        auto pin = file.lock();
        if (!pin)
            file = pin = std::make_shared<const Pin>(path);
        return pin;
    }

    bool contains(const std::filesystem::path &path) const
    {
        const auto file = files.find(path);
        return file != files.end() && !file->second.expired();
    }
};

Pins &pins();

// Calls action with the path and the name in UTF-8 of all that is in the folder.
void forEachName(const std::filesystem::path &folder,
                 const std::function<void(const std::filesystem::path &, const std::string &)> &action);

// The names that AtomicTempFile gives to what is half made.
bool isTemporaryName(const std::string &name);

struct CacheItem
{
    // The file that is pinned while the item is in use.
    std::filesystem::path path;
    FileUse use;
};

// Removes what was used the longest ago until the rest fits, and returns the size of the rest. What is in use stays,
// and what cannot be removed is tried again next time. Call it with the mutex of pins() locked.
std::uint64_t trimCache(std::vector<CacheItem> items, std::uint64_t limit,
                        const std::function<bool(const std::filesystem::path &)> &remove);
} // namespace deejai::media::detail
