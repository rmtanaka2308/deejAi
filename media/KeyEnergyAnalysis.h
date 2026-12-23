#pragma once

#include "AnalysisControl.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace deejai::media
{
enum class PitchClass
{
    C,
    CSharp,
    D,
    DSharp,
    E,
    F,
    FSharp,
    G,
    GSharp,
    A,
    ASharp,
    B
};

enum class Mode
{
    Major,
    Minor
};

struct MusicalKey
{
    PitchClass tonic;
    Mode mode;
    bool operator==(const MusicalKey &) const = default;
};

std::string_view camelot(MusicalKey key);
bool keysCompatible(MusicalKey first, MusicalKey second);

struct EnergyPoint
{
    std::int64_t startSample;
    double rmsDbfs;
    bool operator==(const EnergyPoint &) const = default;
};

struct KeyEnergyAnalysis
{
    std::optional<MusicalKey> key;
    // Fraction of complete tonal 8 s sections matching the global key, not a probability
    // of correctness. Absent without a key or with fewer than two tonal sections.
    std::optional<double> sectionAgreement;
    std::vector<EnergyPoint> energy;
    bool operator==(const KeyEnergyAnalysis &) const = default;
};

// Offline only. Clips shorter than 4 s or at or below -80 dBFS RMS have no key.
// Calls may overlap. The tonal stage serializes FFTW use and skips sections
// at or below the same threshold. Rates below the analysis band yield no key.
// Non-overlapping 500 ms RMS windows at the input rate, including any partial
// tail. 0 dBFS corresponds to RMS 1.0; the floor is -120 dBFS.
// Throws std::invalid_argument for non-positive rates or non-finite samples,
// and AnalysisCancelled on request, but not while it waits for another call to finish.
KeyEnergyAnalysis analyzeKeyEnergy(std::span<const float> mono, int sampleRate, const AnalysisControl &control = {});
} // namespace deejai::media
