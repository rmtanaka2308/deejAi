#pragma once

#include <algorithm>
#include <compare>
#include <cstdint>

namespace deejai
{
// A part of a song, in samples of its file. The end is exclusive.
struct SampleRange
{
    std::int64_t startSample = 0, endSample = 0;

    std::int64_t length() const noexcept
    {
        return endSample - startSample;
    }
    bool contains(const SampleRange &other) const noexcept
    {
        return startSample <= other.startSample && other.endSample <= endSample;
    }
    // What a song of this length has of it, because whoever wants some more on each side may pass the ends. When the
    // song has nothing of it, the length of the answer is 0 or less.
    SampleRange within(std::int64_t durationSamples) const noexcept
    {
        return {std::max<std::int64_t>(startSample, 0), std::min(endSample, durationSamples)};
    }
    auto operator<=>(const SampleRange &) const = default;
};
} // namespace deejai
