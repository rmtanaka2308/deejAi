#include "Loudness.h"
#include "ProjectModel.h"
#include "TestFixtures.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <random>
#include <span>
#include <vector>

namespace
{
using namespace deejai::media;
using namespace deejai::media::test;

// EBU Tech 3341 accepts this error in its test signals.
constexpr double tolerance = 0.1;
constexpr double noSound = -1000;

double amplitude(double dbfs)
{
    return std::pow(10, dbfs / 20);
}

struct Tone
{
    double seconds;
    double leftDbfs; // Peak level, as in EBU Tech 3341.
    double rightDbfs;
    int hz = 1000;
};

std::vector<float> stereoTones(int rate, const std::vector<Tone> &tones)
{
    std::vector<float> stereo;
    for (const auto &tone : tones)
    {
        const double left = amplitude(tone.leftDbfs), right = amplitude(tone.rightDbfs);
        const auto start = stereo.size();
        stereo.resize(start + 2 * static_cast<std::size_t>(std::llround(tone.seconds * rate)));
        float *out = stereo.data() + start;
        const auto size = static_cast<std::int64_t>(stereo.size() - start);
        for (std::int64_t i = 0; i < std::min<std::int64_t>(size, 2 * rate); i += 2)
        {
            const double wave = std::sin(2 * std::numbers::pi * tone.hz * static_cast<double>(i / 2) / rate);
            out[i] = static_cast<float>(left * wave);
            out[i + 1] = static_cast<float>(right * wave);
        }
        // Whole cycles fit in one second, so the rest repeats it. Debug would take a minute to compute them all.
        for (std::int64_t i = 2 * rate; i < size; ++i)
            out[i] = out[i - 2 * rate];
    }
    return stereo;
}

Loudness measure(int rate, int channels, std::span<const float> samples, std::size_t blockFrames = 64 * 1024)
{
    LoudnessMeter meter(rate, channels);
    const auto block = blockFrames * static_cast<std::size_t>(channels);
    for (; !samples.empty(); samples = samples.subspan(std::min(block, samples.size())))
        meter.add(samples.first(std::min(block, samples.size())));
    return meter.result();
}

void checkLufs(const Loudness &loudness, double expected, double margin = tolerance)
{
    CAPTURE(expected);
    REQUIRE(loudness.integratedLufs);
    CAPTURE(*loudness.integratedLufs);
    CHECK(std::abs(*loudness.integratedLufs - expected) <= margin);
}

std::vector<float> scaled(std::vector<float> samples, double db)
{
    for (auto &sample : samples)
        sample = static_cast<float>(sample * amplitude(db));
    return samples;
}

// What the engine sends to the speakers.
std::vector<float> asPlayed(const std::vector<float> &samples, int channels)
{
    if (channels == 2)
        return samples;
    std::vector<float> stereo;
    for (const float sample : samples)
        stereo.insert(stereo.end(), {sample, sample});
    return stereo;
}
} // namespace

TEST_CASE("The tones of EBU Tech 3341 read as the standard asks", "[loudness]")
{
    const int rate = GENERATE(44100, 48000, 96000);
    CAPTURE(rate);
    const auto tones = [&](const std::vector<Tone> &list) { return measure(rate, 2, stereoTones(rate, list)); };
    // Cases 1 to 5 of Table 1.
    checkLufs(tones({{20, -23, -23}}), -23);
    checkLufs(tones({{20, -33, -33}}), -33);
    // Without the gate at -10 LU, this one would read -24.2.
    checkLufs(tones({{10, -36, -36}, {60, -23, -23}, {10, -36, -36}}), -23);
    checkLufs(tones({{10, -72, -72}, {10, -36, -36}, {60, -23, -23}, {10, -36, -36}, {10, -72, -72}}), -23);
    checkLufs(tones({{20, -26, -26}, {20.1, -20, -20}, {20, -26, -26}}), -23);
    // Those cases do not notice the three mistakes below. Without the gate at -70 LUFS, the quiet end would let the
    // -34 dB part count, and this would read -22.8.
    checkLufs(tones({{15, -20, -20}, {15, -34, -34}, {75, -72, -72}}), -20);
    // The mean of both parts is -22.7, so the second one is 8.7 LU below it and counts.
    checkLufs(tones({{15, -20, -20}, {15, -31.4, -31.4}}), -22.7);
    // A block starts every 100 ms, so the five of them hold 50, 75, 100, 75 and 50% of the tone.
    checkLufs(tones({{0.2, noSound, noSound}, {0.4, -20, -20}, {0.2, noSound, noSound}}), -21.55);
}

TEST_CASE("Each frequency weighs the same at every rate", "[loudness]")
{
    struct Weight
    {
        int hz;
        double lu;
    };
    // Response of the 48 kHz filters in Tables 1 and 2 of BS.1770-4, with the -0.691 of the formula, computed outside
    // this project.
    const std::vector<Weight> weights{{40, -6.26}, {100, -1.82}, {1000, 0.01}, {2000, 2.38}, {10000, 3.35}};
    // The importer may write any rate from 1 to 768 kHz. 400 ms at 11025 Hz do not divide into four whole steps.
    const int rate = GENERATE(1000, 11025, 44100, 48000, 96000, 768000);
    CAPTURE(rate);
    for (const auto &[hz, lu] : weights)
    {
        if (hz > rate / 4)
            continue;
        CAPTURE(hz);
        // At 11025 Hz the filter cannot follow the slope around 1.7 kHz exactly.
        checkLufs(measure(rate, 2, stereoTones(rate, {{3, -20, -20, hz}})), -20 + lu, rate < 44100 ? 0.15 : tolerance);
    }
}

TEST_CASE("Loudness adds the power of each channel", "[loudness]")
{
    const int rate = GENERATE(44100, 48000, 96000);
    CAPTURE(rate);
    const auto tone = [&](double left, double right) { return stereoTones(rate, {{5, left, right}}); };
    // "If a 0 dB FS, 997 Hz sine wave is applied to the left, centre, or right channel input, the indicated loudness
    // will equal -3.01 LKFS."
    checkLufs(measure(rate, 2, stereoTones(rate, {{5, 0, noSound, 997}})), -3.01);
    checkLufs(measure(rate, 2, stereoTones(rate, {{5, noSound, 0, 997}})), -3.01);
    checkLufs(measure(rate, 2, tone(-20, -30)), -22.6);
    checkLufs(measure(rate, 2, tone(-30, -20)), -22.6);

    // Opposite channels cancel in the mono mix that the other analyses use, but not in the speakers.
    auto opposite = tone(-23, -23);
    for (std::size_t i = 1; i < opposite.size(); i += 2)
        opposite[i] = -opposite[i];
    checkLufs(measure(rate, 2, opposite), -23);

    // One channel is played on both sides, so it is as loud as the stereo file with the same tone on each.
    checkLufs(measure(rate, 1, generateSine(rate, 1, 5 * rate, 1000, amplitude(-23))), -23);
}

TEST_CASE("Music with nothing to measure has no loudness", "[loudness]")
{
    constexpr int rate = 48000;
    CHECK(measure(rate, 2, {}) == Loudness{});
    CHECK(measure(rate, 2, std::vector<float>(20 * rate)) == Loudness{});
    CHECK_FALSE(measure(rate, 2, stereoTones(rate, {{10, -71, -71}})).integratedLufs);
    CHECK_FALSE(measure(rate, 2, stereoTones(rate, {{0.39, -20, -20}})).integratedLufs);
    checkLufs(measure(rate, 2, stereoTones(rate, {{0.4, -20, -20}})), -20);
    // The unfinished blocks at the end do not count. With them, this would read more than 0.5 lower.
    checkLufs(measure(rate, 2, stereoTones(rate, {{0.4, -20, -20}, {0.09, -120, -120}})), -20);
}

TEST_CASE("The size of the reading blocks does not change the loudness", "[loudness]")
{
    constexpr int rate = 44100;
    std::mt19937 random(7);
    std::vector<float> noise;
    for (int i = 0; i < 2 * 5 * rate; ++i)
        noise.push_back(static_cast<float>(static_cast<double>(random()) / random.max() - 0.5) * (i / (10.0f * rate)));
    const auto whole = measure(rate, 2, noise, noise.size());
    REQUIRE(whole.integratedLufs);
    for (const std::size_t frames : {1, 7, 4410, 4411, 65536})
    {
        CAPTURE(frames);
        CHECK(measure(rate, 2, noise, frames) == whole);
    }
}

TEST_CASE("Damaged samples do not change the loudness or the peak", "[loudness]")
{
    constexpr int rate = 48000;
    const auto clean = stereoTones(rate, {{10, -20, -20}});
    const auto expected = measure(rate, 2, clean);
    checkLufs(expected, -20);
    using limits = std::numeric_limits<float>;
    // The last two are finite, and WavReader lets the last one through.
    for (const float damage : {limits::quiet_NaN(), limits::infinity(), -limits::infinity(), limits::max(), -1e5f})
    {
        CAPTURE(damage);
        auto samples = clean;
        samples[0] = samples[rate] = samples[rate + 1] = samples.back() = damage;
        const auto loudness = measure(rate, 2, samples);
        checkLufs(loudness, -20, 0.01);
        CHECK(loudness.peakDbfs == expected.peakDbfs);
    }
    // Loud on purpose is not damage: floating point goes above full scale.
    const auto hot = measure(rate, 2, stereoTones(rate, {{10, 12, 12}}));
    checkLufs(hot, 12);
    CHECK(std::abs(hot.peakDbfs - 12) < 0.01);
}

TEST_CASE("The peak is the largest sample of either channel", "[loudness]")
{
    constexpr int rate = 48000;
    auto samples = stereoTones(rate, {{1, -20, -30}});
    CHECK(std::abs(measure(rate, 2, samples).peakDbfs - -20) < 0.01);
    samples[2 * 1000 + 1] = -0.5f; // Right channel, negative.
    CHECK(std::abs(measure(rate, 2, samples).peakDbfs - -6.02) < 0.01);
    // Even in the end that is too short for a block, and in a song too short to have a loudness.
    CHECK(std::abs(measure(rate, 1, std::vector{0.0f, -1.0f, 0.5f}).peakDbfs) < 0.01);
}

TEST_CASE("The gain reaches the target and stays within its limits", "[loudness]")
{
    CHECK(gainToTarget({-14.0, 0}) == 0);
    CHECK(gainToTarget({-8.5, 0}) == -5.5);
    CHECK(gainToTarget({-20.0, 0}) == 6);
    CHECK(gainToTarget({-26.0, 0}) == 12);
    // The noise of an almost silent recording does not go up by 50 dB.
    CHECK(gainToTarget({-64.0, 0}) == kMaxLoudnessGainDb);
    CHECK(gainToTarget({500.0, 0}) == deejai::kMinVolumeDb);
    CHECK(gainToTarget({}) == 0);
    CHECK(kMaxLoudnessGainDb <= deejai::kMaxVolumeDb);
}

TEST_CASE("Songs recorded at very different levels play within 1 LU of the target", "[loudness]")
{
    constexpr int rate = 48000;
    struct Song
    {
        const char *name;
        int channels;
        std::vector<float> samples;
    };
    std::vector<DrumBeat> beats;
    addBeats(beats, 0.25, 128, 24);
    const auto drums = drumTrack(rate, 12, beats);
    std::vector<float> pad(drums.size());
    addPad(pad, rate);
    std::vector<float> wide; // Drums on one side, pad on the other, and a silent end.
    for (std::size_t i = 0; i < drums.size(); ++i)
        wide.insert(wide.end(), {drums[i], pad[i]});
    wide.resize(wide.size() + 2 * 8 * rate);
    const std::vector<Song> songs{
        {"loud stereo", 2, scaled(asPlayed(drums, 1), 10)},
        {"stereo with a silent end", 2, wide},
        {"mono", 1, pad},
        {"quiet mono", 1, scaled(pad, -3)},
    };

    std::vector<double> before;
    for (const auto &song : songs)
    {
        CAPTURE(song.name);
        const auto loudness = measure(rate, song.channels, song.samples);
        REQUIRE(loudness.integratedLufs);
        before.push_back(*loudness.integratedLufs);
        const auto played = scaled(asPlayed(song.samples, song.channels), gainToTarget(loudness));
        checkLufs(measure(rate, 2, played), kTargetLufs, 1);
    }
    const auto [quietest, loudest] = std::ranges::minmax(before);
    CAPTURE(quietest, loudest);
    CHECK(loudest - quietest >= 15);

    // A recording that is almost silent gets the largest gain and stays far from the target.
    const auto hiss = scaled(pad, -40);
    const auto raised = scaled(asPlayed(hiss, 1), gainToTarget(measure(rate, 1, hiss)));
    checkLufs(measure(rate, 2, raised), *measure(rate, 1, hiss).integratedLufs + kMaxLoudnessGainDb);
}
