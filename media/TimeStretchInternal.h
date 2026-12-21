#pragma once

#include "TimeStretch.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>

namespace deejai::media::detail
{
// Internal hooks used by tests to change how the source is read, fail a write halfway and create the output
// just before it is published, without exposing test knobs in TimeStretch.h.
struct StretchHooks
{
    std::size_t readBlockFrames = 16384;
    std::optional<std::uint64_t> failWriteAfterBytes;
    std::function<void()> beforePublish;
};

StretchResult stretchWavWithHooks(const StretchOptions &options, const StretchHooks &hooks);
} // namespace deejai::media::detail
