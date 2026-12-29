#pragma once

#include "AnalysisControl.h"
#include "BeatGrid.h"
#include "ChordAnalysis.h"
#include "Loudness.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace deejai::media
{
struct AudioAnalysis
{
    // Lowercase hex SHA-256 of the analyzed WAV file. Every position below counts samples of that WAV.
    std::string audioSha256;
    int sampleRate = 0;
    std::int64_t durationSamples = 0;
    BeatAnalysis beats;
    BeatGrid grid;
    KeyEnergyAnalysis keyEnergy;
    Loudness loudness;
    std::vector<BarHarmony> harmony{};
    bool operator==(const AudioAnalysis &) const = default;
};

enum class AnalyzeStatus
{
    Ok,
    Cancelled,
    Error,
};

enum class AnalyzeErrorCode
{
    InvalidArgument,
    FileNotFoundOrAccess,
    // Not a 32-bit float WAV as written by decodeToWav, or truncated. Damaged samples count as silence instead.
    InvalidAudio,
    // The model cannot be read, is not the one pinned in cmake/BeatModel.cmake, or has no ONNX Runtime to run it.
    ModelUnavailable,
    InternalError,
};

struct AnalyzeError
{
    AnalyzeErrorCode code = AnalyzeErrorCode::InternalError;
    std::string message;
};

struct AnalyzeOptions
{
    std::filesystem::path wavPath;
    // Created when missing. Holds one <SHA-256 of the WAV>.json per music.
    std::filesystem::path cacheDirectory;
    std::filesystem::path modelPath;
    AnalysisControl control;
};

struct AnalyzeResult
{
    AnalyzeStatus status = AnalyzeStatus::Error;
    std::optional<AudioAnalysis> analysis;
    std::optional<AnalyzeError> error;
    // False when the analysis is valid but could not be saved.
    bool cached = false;
};

// Offline only; never call it on the audio thread. Calls may overlap, even for the same music. Never throws: an
// exception from a callback ends the analysis with InternalError, except in the last progress report, which comes after
// everything is done.
AnalyzeResult analyzeAudio(const AnalyzeOptions &options);
} // namespace deejai::media
