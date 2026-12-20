#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace deejai::media
{
struct BeatAnalysis
{
    double bpm = 0;
    std::vector<std::int64_t> beats;
    std::vector<std::int64_t> downbeats;
};

// Offline only. Positions are sample offsets at the original input rate.
// Throws on invalid input, resampling errors or model failures.
BeatAnalysis analyzeBeats(std::span<const float> mono, int sampleRate);
} // namespace deejai::media
