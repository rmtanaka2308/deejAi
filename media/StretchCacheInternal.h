#pragma once

#include "StretchCache.h"
#include "TimeStretchInternal.h"

#include <cstdint>
#include <optional>
#include <string>

namespace deejai::media::detail
{
// Internal hooks used by tests to act as another version of the app and to run out of disk halfway.
struct StretchCacheHooks
{
    std::string version = stretcherVersion();
    std::optional<std::uint64_t> failWriteAfterBytes;
};

StretchCacheResult prepareStretchedWavWithHooks(const StretchCacheOptions &options, const StretchCacheHooks &hooks);
} // namespace deejai::media::detail
