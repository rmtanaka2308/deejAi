#pragma once

#include "ClipTime.h"
#include "ProjectModel.h"

#include <cstdint>
#include <stdexcept>

namespace deejai::mix
{
// The project counts in beats, and everything in mix/ in its samples.
struct Ruler
{
    int sampleRate;
    double bpm;

    double beatAt(double sample) const
    {
        return sample * bpm / (60.0 * sampleRate);
    }
    // On the grid of the project.
    double beats(std::int64_t samples) const
    {
        return quantizeDouble(samplesToBeats(samples, sampleRate, bpm).value());
    }
    double sampleAt(double beat) const
    {
        return beat * (60.0 * sampleRate) / bpm;
    }
    std::int64_t start(const Clip &clip) const
    {
        return static_cast<std::int64_t>(startSample(clip.startBeat, sampleRate, bpm));
    }
    std::int64_t end(const Clip &clip) const
    {
        return start(clip) + heardRange(clip).length();
    }
    // Where a sample of the original sounds, and the other way round.
    double heardAt(const Clip &clip, double source) const
    {
        return static_cast<double>(start(clip) - heardRange(clip).start) + source / clip.speed;
    }
    double sourceAt(const Clip &clip, double heard) const
    {
        return (heard - heardAt(clip, 0)) * clip.speed;
    }
};

inline Ruler rulerOf(int sampleRate, double projectBpm)
{
    if (!(projectBpm >= kMinBpm && projectBpm <= kMaxBpm))
        throw std::invalid_argument("The tempo is not one that a project accepts");
    return {sampleRate, projectBpm};
}
} // namespace deejai::mix
