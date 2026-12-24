#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <vector>

namespace deejai::media
{
// How strong a song is in each bar of the Sala, from its lowest sounds to its highest, many times a second (RF-30).
// One byte for each bar, the lowest first, step after step, in units of kSpectrumUnitDb above silence.
using SpectrumLevels = std::vector<std::uint8_t>;

inline constexpr int kSpectrumBars = 48;
inline constexpr int kSpectrumStepsPerSecond = 30;
inline constexpr double kSpectrumUnitDb = 0.3;

// Bar b goes from edge b to edge b + 1.
const std::array<int, kSpectrumBars + 1> &spectrumEdgesHz();

// The first step at this sample or after it. Step n is the sound around n / kSpectrumStepsPerSecond seconds.
std::int64_t spectrumStepAt(std::int64_t sample, int sampleRate);

struct SpectrumRequest
{
    // As decodeToWav wrote it.
    std::filesystem::path wavPath;
    int sampleRate = 48000;
    // Where the levels of this sound are kept. Without a path, they are always measured.
    std::filesystem::path cachePath;
};

// Reads the levels from the cache, or measures them and puts them there. Empty when it is cancelled or the song cannot
// be read. A cache that is damaged, or that cannot be written, never makes it fail. It takes a while and allocates
// memory: never on the audio thread.
std::optional<SpectrumLevels> prepareSpectrum(const SpectrumRequest &request, const std::function<bool()> &isCancelled);
} // namespace deejai::media
