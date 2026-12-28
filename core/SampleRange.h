#pragma once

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
    bool operator==(const SampleRange &) const = default;
};
} // namespace deejai
