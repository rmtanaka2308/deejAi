#pragma once

#include "KeyEnergyAnalysis.h"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace deejai::media
{
struct Triad
{
    PitchClass root;
    Mode mode;
    bool operator==(const Triad &) const = default;
};

struct BarHarmony
{
    std::int64_t startSample;
    std::array<double, 12> chroma; // Relative strength in PitchClass order, independent of octave.
    std::optional<Triad> chord;    // Absent when the evidence is ambiguous.
    bool operator==(const BarHarmony &) const = default;
};

// Offline only. Each in-range downbeat starts a bar ending at the next downbeat or EOF.
// The global key is deliberately not an input. Throws AnalysisCancelled on request.
std::vector<BarHarmony> analyzeChords(std::span<const float> mono, int sampleRate,
                                      std::span<const std::int64_t> downbeats, const AnalysisControl &control = {});
} // namespace deejai::media
