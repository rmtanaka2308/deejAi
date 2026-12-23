#pragma once
#include "ProjectModel.h"
#include <algorithm>
#include <cmath>

// Where a clip starts and ends as it is heard. Whoever needs the end of a clip asks here, so that no two places round
// it in different ways.
namespace deejai
{
// Sample of the project where a clip starts. Half a sample rounds forward.
inline double startSample(double startBeat, int sampleRate, double bpm)
{
    return std::round(startBeat * (60.0 * sampleRate) / bpm);
}

// A song at another speed is heard from a stretched copy of it, where sample n of the original is at n / speed.
inline std::int64_t heardSample(std::int64_t source, double speed)
{
    return speed == 1.0 ? source : std::llround(static_cast<double>(source) / speed);
}
inline std::int64_t sourceSample(std::int64_t heard, double speed)
{
    return speed == 1.0 ? heard : std::llround(static_cast<double>(heard) * speed);
}

// The samples of that copy that a clip plays: [start, end).
struct HeardRange
{
    std::int64_t start, end;

    std::int64_t length() const noexcept
    {
        return end - start;
    }
};

// Rounds the edges and not the length. The parts of a divided clip share the edge between them, so together they play
// exactly what the whole played. A clip of a single sample is never rounded away.
inline HeardRange heardRange(std::int64_t sourceOffsetSamples, std::int64_t lengthSamples, double speed)
{
    const auto start = heardSample(sourceOffsetSamples, speed);
    return {start, std::max(start + 1, heardSample(sourceOffsetSamples + lengthSamples, speed))};
}
inline HeardRange heardRange(const Clip &clip)
{
    return heardRange(clip.sourceOffsetSamples, clip.lengthSamples, clip.speed);
}
} // namespace deejai
