#include "BeatAnalysis.h"
#include "BeatGrid.h"
#include "KeyEnergyAnalysis.h"
#include "TestFixtures.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <filesystem>
#include <fstream>
#include <iomanip>

// scripts/compare-beats.py runs this probe in a private temporary directory.
TEST_CASE("Export beat positions for the local F1-15 comparison", "[.beatComparison]")
{
    const auto wav = deejai::media::test::readWavWithJuce(std::filesystem::absolute("input.wav"));
    REQUIRE(wav.ok);
    REQUIRE(wav.channels > 0);
    REQUIRE(wav.channels <= 2);
    std::vector<float> mono(static_cast<std::size_t>(wav.numFrames));
    for (std::size_t i = 0; i < mono.size(); ++i)
    {
        for (int ch = 0; ch < wav.channels; ++ch)
            mono[i] += wav.interleaved[i * wav.channels + ch];
        mono[i] /= static_cast<float>(wav.channels);
    }
    const auto result = deejai::media::analyzeBeats(mono, wav.sampleRate, deejai::media::test::beatModelPath());
    std::ofstream output("positions.txt");
    output << wav.sampleRate << ' ' << std::setprecision(15) << result.bpm << '\n';
    for (const auto *positions : {&result.beats, &result.downbeats})
    {
        for (auto sample : *positions)
            output << sample << ' ';
        output << '\n';
    }
    output.close();
    REQUIRE(output.good());

    // The grid thresholds were tuned on generated audio. This shows how private music scores.
    const auto energy = deejai::media::analyzeKeyEnergy(mono, wav.sampleRate).energy;
    const auto grid = deejai::media::buildBeatGrid(result, energy, wav.numFrames, wav.sampleRate);
    constexpr std::array names{"Steady", "TempoChanges", "LongGap", "NoClearBeat"};
    std::ofstream summary("grid.txt");
    summary << names.at(static_cast<std::size_t>(grid.confidence.pattern)) << ' ' << grid.confidence.steadyShare << ' '
            << grid.beatsPerBar.value_or(0) << ' ' << grid.blocks8.size() << ' ' << grid.blocks16.size() << ' '
            << grid.blocks32.size() << '\n';
    summary.close();
    REQUIRE(summary.good());
}
