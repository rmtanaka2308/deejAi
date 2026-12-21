#include "BeatAnalysis.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <vector>

namespace
{
constexpr int referenceRate = 44100;

// Eighth-note clicks with a kick on 1 and 3, snare on 2 and 4 and a bell on 1.
// Quantize like the PCM16 WAV used to run the F1-15 reference CLI.
std::vector<float> clickTrack(int bpm, double seconds, int rate = referenceRate)
{
    const auto length = static_cast<int>(std::lround(seconds * rate));
    std::vector<float> samples(static_cast<std::size_t>(length));
    for (int step = 0;; ++step)
    {
        const auto start = static_cast<int>(std::lround(rate * (0.25 + step * 30.0 / bpm)));
        if (start + rate / 10 > length)
            break;

        for (unsigned i = 0; i < static_cast<unsigned>(rate / 10); ++i)
        {
            const double t = static_cast<double>(i) / rate;
            constexpr double tau = 2 * std::numbers::pi;
            // Fixed unsigned arithmetic keeps the noise identical across platforms.
            const unsigned seed = i * 1664525u + 1013904223u;
            const double noise = (seed * seed % 65536u) / 32768.0 - 1;
            double x = 0.09 * std::exp(-90 * t) * noise;
            if (step % 4 == 0)
                x +=
                    (step % 8 == 0 ? 0.5 : 0.23) * std::exp(-25 * t) * std::sin(tau * (55 * t - 2 * std::exp(-60 * t)));
            if (step % 4 == 2)
                x += 0.35 * std::exp(-30 * t) * noise;
            if (step % 8 == 0)
                x += 0.3 * std::exp(-10 * t) * noise + 0.18 * std::sin(tau * 440 * t);
            samples[static_cast<std::size_t>(start) + i] = static_cast<std::int16_t>(x * 32767) / 32768.0f;
        }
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
            const auto result = deejai::media::analyzeBeats(samples, rate);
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
    const auto result = deejai::media::analyzeBeats(samples, referenceRate);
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

TEST_CASE("Four minutes of audio take less than 30 seconds in Release", "[beatPerformance]")
{
    const auto samples = clickTrack(120, 240);
    const auto start = std::chrono::steady_clock::now();
    const auto result = deejai::media::analyzeBeats(samples, referenceRate);
    const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;
    CHECK(elapsed.count() < 30);
    REQUIRE_FALSE(result.beats.empty());
    REQUIRE_FALSE(result.downbeats.empty());
    CHECK(result.beats.back() > 239 * referenceRate);
    CHECK(result.downbeats.back() > 237 * referenceRate);
}
