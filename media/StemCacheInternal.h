#pragma once

#include "StemCache.h"

#include <cstdint>
#include <functional>
#include <optional>

namespace deejai::media::detail
{
// Internal hooks used by tests to run out of disk before and in the middle of the work.
struct StemCacheHooks
{
    // Asked for the free space instead of the disk, before and after making room.
    std::function<std::uint64_t()> freeBytes;
    // Counted over everything the cache writes for one song.
    std::optional<std::uint64_t> failWriteAfterBytes;
};

StemCacheResult prepareStemsWithHooks(const StemCacheOptions &options, const StemCacheHooks &hooks);
} // namespace deejai::media::detail
