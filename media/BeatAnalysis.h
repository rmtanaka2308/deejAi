#pragma once

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace deejai::media
{
struct BeatAnalysis
{
    double bpm = 0;
    std::vector<std::int64_t> beats;
    std::vector<std::int64_t> downbeats;
};

// Initializes the runtime and throws if the loaded library lacks the required API.
std::string_view beatRuntimeVersion();

// Offline only. Positions are sample offsets at the original input rate.
// Throws on invalid input, resampling errors or model failures.
BeatAnalysis analyzeBeats(std::span<const float> mono, int sampleRate);
} // namespace deejai::media
