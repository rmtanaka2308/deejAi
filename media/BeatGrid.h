#pragma once

#include "BeatAnalysis.h"
#include "KeyEnergyAnalysis.h"

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace deejai::media
{
enum class BeatPattern
{
    // One tempo holds for at least 90% of the audible music, without 8 s or more outside its
    // steady runs.
    Steady,
    // Steady stretches exist, but they do not share one tempo.
    TempoChanges,
    // One tempo holds for at least 90% of the steady music, but 8 s or more of audible music
    // in a row lies outside the steady runs of its tempo, including runs in another tempo.
    LongGap,
    // Too few beats, or beats too irregular to count on.
    NoClearBeat,
};

// A steady run has 16 or more beats, no interval over 12% away from the mean of the ones before
// it, and a duration of any 16 beats that varies by at most 2%.
struct BeatConfidence
{
    BeatPattern pattern = BeatPattern::NoClearBeat;
    // Fraction of the audible music inside steady runs that share the main tempo, from 0 to 1.
    // This measures regularity. It is not a probability that the beats are right: a grid
    // that is steady but half a beat off also scores 1.
    double steadyShare = 0;
    bool operator==(const BeatConfidence &) const = default;
};

struct BeatBlock
{
    std::int64_t startSample = 0;
    // Exclusive; the first beat after the block. When the steady run ends with the block, its
    // last beat lasts one average beat, or until the next run or the end of the audio.
    std::int64_t endSample = 0;
    bool operator==(const BeatBlock &) const = default;
};

struct BeatGrid
{
    BeatConfidence confidence;
    // Length of the bars that cover most of the beats of the steady runs in the main tempo.
    // Absent when no length does.
    std::optional<int> beatsPerBar;
    // Blocks of 8, 16 and 32 beats. Empty unless the music has four beats per bar. Stretches
    // whose bar starts show another length have none.
    std::vector<BeatBlock> blocks8, blocks16, blocks32;
    bool operator==(const BeatGrid &) const = default;
};

// Pure function of the analyses, so it needs no model. See media/README.md for the rules.
// Beats at or past the end are ignored, and so are bar starts that are not beats. Negative,
// repeated or unordered beats, or an invalid rate or duration, give an empty grid.
BeatGrid buildBeatGrid(const BeatAnalysis &beats, std::span<const EnergyPoint> energy, std::int64_t durationSamples,
                       int sampleRate);
} // namespace deejai::media
