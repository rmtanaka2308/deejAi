#include "BeatAnalysis.h"
#include "TestFixtures.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <vector>

namespace
{
using namespace deejai::media::test;

constexpr int referenceRate = 44100;

// Eighth-note clicks with a kick on 1 and 3, snare on 2 and 4 and a bell on 1.
std::vector<float> clickTrack(int bpm, double seconds, int rate = referenceRate)
{
    using enum DrumHit;
    constexpr std::array pattern{Downbeat, Hat, Snare, Hat, Kick, Hat, Snare, Hat};
    std::vector<float> samples(static_cast<std::size_t>(std::lround(seconds * rate)));
    for (std::size_t step = 0; setDrumHit(samples, rate, 0.25 + step * 30.0 / bpm, pattern[step % 8]); ++step)
    {
    }
    return samples;
}

void checkGrid(const auto &positions, int bpm, int stride, int rate)
{
    REQUIRE(positions.size() == static_cast<std::size_t>(32 / stride));
    for (std::size_t i = 0; i < positions.size(); ++i)
    {
        CAPTURE(i, stride);
        const double expected = 0.25 + static_cast<double>(i) * stride * 60 / bpm;
        // One 20 ms model frame plus half a frame for rounding the click to the grid.
        CHECK(std::abs(static_cast<double>(positions[i]) / rate - expected) <= 0.030);
    }
}
} // namespace

TEST_CASE("Beat analysis loads the pinned ONNX Runtime version", "[beats]")
{
    CHECK(deejai::media::beatRuntimeVersion() == "1.32.0");
}

TEST_CASE("Accented 4/4 clicks recover tempo, beats and bar starts", "[beats]")
{
    // Positions must be in input samples even when the source is 48 kHz.
    for (const int rate : {referenceRate, 48000})
    {
        for (const int bpm : {120, 128})
        {
            CAPTURE(bpm, rate);
            const auto samples = clickTrack(bpm, 0.12 + 32 * 60.0 / bpm, rate);
            const auto result = deejai::media::analyzeBeats(samples, rate, beatModelPath());
            // A one-frame error at each endpoint over 31 intervals changes tempo by under 0.4 BPM.
            CHECK(std::abs(result.bpm - bpm) <= 0.4);
            checkGrid(result.beats, bpm, 1, rate);
            checkGrid(result.downbeats, bpm, 4, rate);
        }
    }
}

TEST_CASE("Beat This final0 matches the F1-15 C++ reference", "[beats]")
{
    // beat_this_cli --resampler swr_default, mono 44100 Hz, 128 BPM, 15.12 seconds.
    constexpr std::array frames{13,  36,  60,  83,  107, 130, 153, 177, 200, 224, 247, 271, 294, 318, 341, 365,
                                388, 411, 435, 458, 482, 505, 528, 552, 575, 599, 622, 646, 669, 693, 716, 740};
    const auto samples = clickTrack(128, 15.12);
    const auto result = deejai::media::analyzeBeats(samples, referenceRate, beatModelPath());
    // Allow sample rounding but reject a different peak frame. BPM was printed to four decimals.
    CHECK(std::abs(result.bpm - 127.9230) <= 0.0001);
    REQUIRE(result.beats.size() == frames.size());
    REQUIRE(result.downbeats.size() == frames.size() / 4);
    for (std::size_t i = 0; i < frames.size(); ++i)
    {
        CAPTURE(i);
        const int expected = frames[i] * (referenceRate / 50);
        CHECK(std::abs(result.beats[i] - expected) <= 1);
        if (i % 4 == 0)
            CHECK(std::abs(result.downbeats[i / 4] - expected) <= 1);
    }
}

TEST_CASE("The beat model is read from the given path, including accents", "[beats]")
{
    const ScopedTempDir temp("beat_model");
    const auto model = temp.path() / u8"Músicas é ação" / u8"modelo não.onnx";
    std::filesystem::create_directory(model.parent_path());
    const auto samples = clickTrack(120, 4);
    CHECK_THROWS(deejai::media::analyzeBeats(samples, referenceRate, model));

    std::filesystem::copy_file(beatModelPath(), model);
    CHECK(deejai::media::analyzeBeats(samples, referenceRate, model) ==
          deejai::media::analyzeBeats(samples, referenceRate, beatModelPath()));
}

TEST_CASE("Beat analysis reports progress and stops between model windows", "[beats]")
{
    // The model reads 29.76 s at a time, so this is the shortest audio with three windows.
    const auto samples = clickTrack(120, 60);
    std::vector<double> progress;
    deejai::media::AnalysisControl control;
    control.onProgress = [&](double fraction) { progress.push_back(fraction); };
    control.isCancelled = [&] { return progress.size() == 2; };
    CHECK_THROWS_AS(deejai::media::analyzeBeats(samples, referenceRate, beatModelPath(), control),
                    deejai::media::AnalysisCancelled);
    REQUIRE(progress.size() == 2);
    CHECK(progress[0] < progress[1]);
    CHECK(progress[1] < 1);
}

TEST_CASE("Four minutes of audio take less than 30 seconds in Release", "[beatPerformance]")
{
    const auto samples = clickTrack(120, 240);
    const auto start = std::chrono::steady_clock::now();
    const auto result = deejai::media::analyzeBeats(samples, referenceRate, beatModelPath());
    const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;
    CHECK(elapsed.count() < 30);
    REQUIRE_FALSE(result.beats.empty());
    REQUIRE_FALSE(result.downbeats.empty());
    CHECK(result.beats.back() > 239 * referenceRate);
    CHECK(result.downbeats.back() > 237 * referenceRate);
}
