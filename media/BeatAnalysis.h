#pragma once

#include "AnalysisControl.h"

#include <cstdint>
#include <filesystem>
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
    bool operator==(const BeatAnalysis &) const = default;
};

// Initializes the runtime and throws if the loaded library lacks the required API.
std::string_view beatRuntimeVersion();

// Offline only. Positions are sample offsets at the original input rate.
// modelPath is the Beat This! final0 ONNX file pinned in cmake/BeatModel.cmake.
// Throws on invalid input, resampling errors, model failures or cancellation.
BeatAnalysis analyzeBeats(std::span<const float> mono, int sampleRate, const std::filesystem::path &modelPath,
                          const AnalysisControl &control = {});
} // namespace deejai::media
