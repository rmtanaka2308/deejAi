#pragma once

#include "AnalysisControl.h"

#include <cstdint>
#include <filesystem>
#include <span>
#include <stdexcept>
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

// The model cannot be read, is not the one pinned in cmake/BeatModel.cmake, or has no ONNX Runtime to run it.
struct BeatModelUnavailable : std::runtime_error
{
    using std::runtime_error::runtime_error;
};

// Initializes the runtime. Throws BeatModelUnavailable if the loaded library lacks the required API.
std::string_view beatRuntimeVersion();

// Offline only. Positions are sample offsets at the original input rate, where the beats sound as far as the audio
// shows it (BeatAttacks.h).
// modelPath is the Beat This! final0 ONNX file pinned in cmake/BeatModel.cmake. It is read once, and the bytes that
// run are the ones that were checked, so changing the file meanwhile never changes the result.
// Throws BeatModelUnavailable before any work, and on invalid input, resampling errors, model failures or cancellation.
BeatAnalysis analyzeBeats(std::span<const float> mono, int sampleRate, const std::filesystem::path &modelPath,
                          const AnalysisControl &control = {});

namespace detail
{
// Only what the model says, in steps of 20 ms.
BeatAnalysis markBeats(std::span<const float> mono, int sampleRate, const std::filesystem::path &modelPath,
                       const AnalysisControl &control = {});
} // namespace detail
} // namespace deejai::media
