#pragma once

#include "StemCache.h"

#include <cstdint>
#include <optional>

namespace deejai::media::detail
{
// Internal hooks used by tests to run out of disk before and in the middle of the work.
struct StemCacheHooks
{
    // What the disk says that it has free, instead of asking it.
    std::optional<std::uint64_t> freeBytes;
    // Counted over everything the cache writes for one song.
    std::optional<std::uint64_t> failWriteAfterBytes;
};

StemCacheResult prepareStemsWithHooks(const StemCacheOptions &options, const StemCacheHooks &hooks);
} // namespace deejai::media::detail
