#pragma once

// Music made of nothing but beats, for the tests.
#include "AudioAnalysis.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace deejai::mix::test
{
// How the beats of a song are. The average speed is the same in the first two.
enum class Beat
{
    Steady,
    // One beat in four comes 60 ms late. Up to about 80 BPM the analysis still calls it steady, but these beats are too
    // far from the ones of any other song for planTransition.
    Uneven,
    None,
};

// Where a beat of music() really is, in seconds.
inline double beatSecond(int number, double bpm, Beat beat = Beat::Steady)
{
    const double late = beat == Beat::Uneven && number % 4 == 2 ? 0.06
                        : beat == Beat::None && number % 2 == 1 ? 0.2
                                                                : 0;
    return 0.24 + number * 60 / bpm + late;
}

// Beats in steps of 20 ms, like the model marks them, on the real grid. With key "" the analysis found none.
inline media::AudioAnalysis music(const std::string &name, double bpm, std::string_view key = "8A",
                                  Beat beat = Beat::Steady, int count = 96)
{
    constexpr int rate = 48000;
    media::AudioAnalysis song{.audioSha256 = name, .sampleRate = rate};
    for (int i = 0; i < count; ++i)
    {
        song.beats.beats.push_back(std::llround(beatSecond(i, bpm, beat) * 50) * (rate / 50));
        if (i % 4 == 0)
            song.beats.downbeats.push_back(song.beats.beats.back());
    }
    song.beats.bpm = bpm;
    song.durationSamples = std::llround((0.24 + count * 60 / bpm) * rate);
    for (std::int64_t start = 0; start < song.durationSamples; start += rate / 2)
        song.keyEnergy.energy.push_back({start, -12});
    for (int i = 0; i < 24; ++i)
        if (const media::MusicalKey each{static_cast<media::PitchClass>(i % 12), static_cast<media::Mode>(i / 12)};
            media::camelot(each) == key)
            song.keyEnergy.key = each;
    song.grid = media::buildBeatGrid(song.beats, song.keyEnergy.energy, song.durationSamples, rate);
    return song;
}

// Three notes for each bar, by pitch class, which repeat until the end of the song. A bar without notes is {-1}.
using Chord = std::array<int, 3>;
inline void setChords(media::AudioAnalysis &song, const std::vector<Chord> &chords)
{
    song.harmony.clear();
    for (std::size_t bar = 0; bar < song.beats.downbeats.size(); ++bar)
    {
        media::BarHarmony harmony{song.beats.downbeats[bar], {}, {}};
        for (const int note : chords[bar % chords.size()])
            if (note >= 0)
                harmony.chroma[static_cast<std::size_t>(note)] = 1.0 / 3;
        song.harmony.push_back(harmony);
    }
}

inline double between(std::mt19937 &random, double low, double high)
{
    return low + (high - low) * (random() / 4294967296.0);
}

inline std::string anyKey(std::mt19937 &random)
{
    auto key = std::to_string(random() % 12 + 1);
    return key + (random() % 2 == 0 ? "A" : "B");
}
} // namespace deejai::mix::test
