#pragma once

#include "AudioAnalysis.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace deejai::media::detail
{
struct CacheVersion
{
    int format = 0;
    // Names the model and every algorithm whose change must redo the analysis.
    std::string algorithm;
};

CacheVersion currentCacheVersion();
CacheVersion preHarmonyVersion();

// Exposed so tests can write well-formed files with an old version or impossible values.
std::string encodeAnalysis(const AudioAnalysis &analysis, const CacheVersion &version);

// Passing needsHarmony opts into upgrading a verified pre-harmony entry. Otherwise only complete results are returned.
// Empty when there is no usable entry for this audio. Never throws.
std::optional<AudioAnalysis> loadAnalysis(const std::filesystem::path &directory, const std::string &audioSha256,
                                          int sampleRate, std::int64_t durationSamples, bool *needsHarmony = nullptr);

// Creates the folder if needed and replaces the entry at once, so a reader never sees half a file. Returns false when
// it could not be saved. Polls the cancellation once, right before publishing, and throws only what that poll throws.
bool saveAnalysis(const std::filesystem::path &directory, const AudioAnalysis &analysis,
                  const AnalysisControl &control);
} // namespace deejai::media::detail
