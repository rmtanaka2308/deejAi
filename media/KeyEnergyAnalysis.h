#pragma once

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
};

struct KeyEnergyAnalysis
{
    std::optional<MusicalKey> key;
    // Fraction of complete 8 s sections matching the global key, not a probability
    // of correctness. Zero without a key or with fewer than two sections.
    double sectionAgreement = 0;
    std::vector<EnergyPoint> energy;
};

// Offline only. Silence and clips shorter than 4 s have no key.
// Non-overlapping 500 ms RMS windows at the input rate, including any partial
// tail. 0 dBFS corresponds to RMS 1.0; the floor is -120 dBFS.
// Throws std::invalid_argument for non-positive rates or non-finite samples.
KeyEnergyAnalysis analyzeKeyEnergy(std::span<const float> mono, int sampleRate);
} // namespace deejai::media
