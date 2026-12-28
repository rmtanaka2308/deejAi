#include "BeatAnalysis.h"
#include "BeatAttacks.h"
#include "TestFixtures.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <future>
#include <numbers>
#include <random>
#include <span>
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

enum class Sound
{
    // A kick that starts at once, with a click. Quiet melody.
    DryKick,
    // A kick without a click that takes 20 ms to reach its full level. Quiet melody.
    SlowKick,
    // A kick 15 dB weaker, under a melody that is louder than it.
    WeakKick,
    // Only the melody.
    NoKick,
    // The dry kick with a hat that is always 20 ms early.
    EarlyHat,
    // Instead of the kick, a clap with a first hit at half its level 20 ms before.
    DoubleClap,
};

// A kick on every beat over held notes, noise at -60 dBFS and a melody in eighth notes. The notes of the melody come
// from 12 ms before to 25 ms after their place, as if played by hand, so they are no help to find the beat.
std::vector<float> song(Sound sound, double bpm, double firstBeat, double seconds, int rate = 48000)
{
    constexpr double tau = 2 * std::numbers::pi;
    const double kick = sound == Sound::NoKick || sound == Sound::DoubleClap ? 0
                        : sound == Sound::WeakKick                           ? 0.09
                                                                             : 0.5;
    const double click = sound == Sound::DryKick || sound == Sound::EarlyHat ? 0.1
                         : sound == Sound::WeakKick                          ? 0.015
                                                                             : 0;
    const double early = sound == Sound::EarlyHat ? 0.1 : sound == Sound::DoubleClap ? 0.17 : 0;
    const double melody = sound == Sound::WeakKick || sound == Sound::NoKick ? 0.15 : 0.08;
    // The standard library may shape the numbers of a distribution differently on each system, but not these.
    std::mt19937 random(504);
    const auto between = [&random](double low, double high) { return low + (high - low) * (random() / 4294967296.0); };

    std::vector<double> mono(static_cast<std::size_t>(std::lround(seconds * rate)));
    // Calls sound(t) for each sample from the exact start, which is rarely on a sample.
    const auto add = [&](double start, const auto &wave) {
        const auto first = static_cast<std::size_t>(std::ceil(start * rate));
        const auto last = std::min(mono.size(), first + static_cast<std::size_t>(0.35 * rate));
        for (auto i = first; i < last; ++i)
            mono[i] += wave(static_cast<double>(i) / rate - start);
    };
    for (std::size_t i = 0; i < mono.size(); ++i)
    {
        const double t = static_cast<double>(i) / rate;
        mono[i] = between(-0.0017, 0.0017);
        for (const double hz : {110.0, 164.8, 220.0})
            mono[i] += 0.03 * std::sin(tau * hz * t) * (0.8 + 0.2 * std::sin(0.5 * t + hz));
    }
    for (int beat = 0; firstBeat + beat * 60 / bpm < seconds; ++beat)
    {
        const double accent = beat % 4 == 0 ? 1.3 : 1;
        add(firstBeat + beat * 60 / bpm, [&](double t) {
            const double rise = sound == Sound::SlowKick ? std::min(1.0, t / 0.02) : 1;
            return rise * accent * kick * std::exp(-14 * t) * std::sin(tau * (52 * t + 3 * (1 - std::exp(-40 * t)))) +
                   click * std::exp(-300 * t) * between(-1, 1);
        });
        if (early > 0)
            add(firstBeat + beat * 60 / bpm - 0.02,
                [&](double t) { return early * std::exp(-70 * t) * between(-1, 1); });
        if (sound == Sound::DoubleClap)
            add(firstBeat + beat * 60 / bpm, [&](double t) { return 0.35 * std::exp(-30 * t) * between(-1, 1); });
    }
    constexpr std::array notes{220.0, 261.63, 329.63, 392.0, 440.0, 523.25};
    for (int note = 0; firstBeat + note * 30 / bpm < seconds - 0.4; ++note)
    {
        const double hz = notes.at(random() % notes.size());
        add(firstBeat + note * 30 / bpm + between(-0.012, 0.025), [&](double t) {
            return melody * std::min(1.0, t / 0.02) * std::exp(-5 * t) *
                   (std::sin(tau * hz * t) + 0.4 * std::sin(2 * tau * hz * t));
        });
    }
    std::vector<float> samples(mono.size());
    std::ranges::transform(mono, samples.begin(), [](double x) { return static_cast<float>(x); });
    return samples;
}

// The analyses of 16 s of song() at each tempo. All at once, because most of the time of each one goes to reading the
// model, which uses a single thread.
std::vector<deejai::media::BeatAnalysis> analyzeSongs(Sound sound, std::span<const double> tempos, double firstBeat)
{
    std::vector<std::future<deejai::media::BeatAnalysis>> running;
    for (const double bpm : tempos)
        running.push_back(std::async(std::launch::async, [=] {
            return deejai::media::analyzeBeats(song(sound, bpm, firstBeat, 16), 48000, beatModelPath());
        }));
    std::vector<deejai::media::BeatAnalysis> results;
    for (auto &result : running)
        results.push_back(result.get());
    return results;
}

// At these tempos every beat falls on the same place of the 20 ms frame of the model, so all marks are wrong by the
// same amount and no mean of them can help.
constexpr std::array wholeFrameTempos{100.0, 120.0, 125.0, 150.0};

// How far the marks are from the closest beats of song(), in ms. Positive when they are late.
struct MarkErrors
{
    double mean = 0, worst = 0;
};

MarkErrors markErrors(const std::vector<std::int64_t> &marks, double bpm, double firstBeat, int rate = 48000)
{
    MarkErrors errors;
    for (const auto mark : marks)
    {
        const double beats = (static_cast<double>(mark) / rate - firstBeat) * bpm / 60;
        const double error = (beats - std::round(beats)) * 60000 / bpm;
        errors.mean += error / static_cast<double>(marks.size());
        if (std::abs(error) > std::abs(errors.worst))
            errors.worst = error;
    }
    return errors;
}

// Two songs that are each this close are at most 6 ms apart. Two hits start to sound double at about 10 ms.
constexpr double kBeatToleranceMs = 3;
// A kick that takes 20 ms to rise is too weak to hear, or to tell from the rest, in its first 3 to 7 ms. So its attack
// can only be found that much after the start of the sound, and the ear also places it later.
constexpr double kSlowKickToleranceMs = 7;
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
    // Before the marks move to the attacks, because the reference only runs the model.
    const auto result = deejai::media::detail::markBeats(samples, referenceRate, beatModelPath());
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

TEST_CASE("Beats are marked where they sound at tempos whose beat is a whole number of model frames", "[beatPosition]")
{
    const auto [sound, name] = GENERATE(table<Sound, const char *>(
        {{Sound::DryKick, "dry kick"}, {Sound::SlowKick, "slow kick"}, {Sound::WeakKick, "weak kick"}}));
    // In the middle and in a quarter of a frame.
    const double firstBeat = GENERATE(0.2505, 0.255);
    const auto results = analyzeSongs(sound, wholeFrameTempos, firstBeat);
    for (std::size_t i = 0; i < results.size(); ++i)
    {
        const double bpm = wholeFrameTempos.at(i);
        CAPTURE(name, bpm, firstBeat);
        // The model does not mark every beat of the weak kick at 150 BPM.
        REQUIRE(results[i].beats.size() >= 20);
        const auto errors = markErrors(results[i].beats, bpm, firstBeat);
        CAPTURE(errors.mean, errors.worst);
        // All of them, because the start of a transition or of a mashup can use any one.
        CHECK(std::abs(errors.worst) <= (sound == Sound::SlowKick ? kSlowKickToleranceMs : kBeatToleranceMs));
        CHECK(std::ranges::includes(results[i].beats, results[i].downbeats));
    }
}

TEST_CASE("A weaker sound that is always early does not take the marks", "[beatPosition]")
{
    const auto [sound, name] =
        GENERATE(table<Sound, const char *>({{Sound::EarlyHat, "early hat"}, {Sound::DoubleClap, "double clap"}}));
    const auto results = analyzeSongs(sound, wholeFrameTempos, 0.2505);
    for (std::size_t i = 0; i < results.size(); ++i)
    {
        CAPTURE(name, wholeFrameTempos.at(i));
        REQUIRE(results[i].beats.size() >= 20);
        const auto errors = markErrors(results[i].beats, wholeFrameTempos.at(i), 0.2505);
        CAPTURE(errors.mean, errors.worst);
        CHECK(std::abs(errors.worst) <= kBeatToleranceMs);
    }
}

TEST_CASE("The beats of a drummer who is not steady stay where they sound", "[beatPosition]")
{
    // The tempo sways by 4% every 16 beats, so a mark that went to a steady beat would leave the drums.
    std::vector<DrumBeat> beats;
    for (double time = 0.2505; time < 29.8;
         time += 0.5 * (1 + 0.04 * std::sin(2 * std::numbers::pi * beats.size() / 16)))
        beats.push_back({time, static_cast<int>(beats.size() % 4)});
    const auto samples = drumTrack(48000, 30, beats);
    const auto marks = deejai::media::detail::markBeats(samples, 48000, beatModelPath()).beats;
    const auto moved = deejai::media::detail::moveToAttacks(marks, samples, 48000);
    REQUIRE(marks.size() >= 50);
    REQUIRE(moved.size() == marks.size());
    const auto distanceMs = [&](std::int64_t mark) {
        double closest = 1000;
        for (const auto &beat : beats)
            closest = std::min(closest, std::abs(static_cast<double>(mark) / 48 - beat.seconds * 1000));
        return closest;
    };
    for (std::size_t i = 0; i < marks.size(); ++i)
    {
        CAPTURE(i, distanceMs(marks[i]), distanceMs(moved[i]));
        // A mark that moves comes 1 ms before the attack on purpose.
        CHECK(distanceMs(moved[i]) <= distanceMs(marks[i]) + 1.5);
    }
}

TEST_CASE("Beats are marked where they sound at the other tempos too", "[beatPosition]")
{
    // At 101.7 BPM a beat is 29.5 frames, and the marks alternate between only two places of the frame.
    constexpr std::array tempos{97.3, 101.7, 123.4, 128.0};
    const auto results = analyzeSongs(Sound::DryKick, tempos, 0.2505);
    for (std::size_t i = 0; i < results.size(); ++i)
    {
        const double bpm = tempos.at(i);
        CAPTURE(bpm);
        REQUIRE(results[i].beats.size() >= 20);
        const auto errors = markErrors(results[i].beats, bpm, 0.2505);
        CAPTURE(errors.mean, errors.worst);
        CHECK(std::abs(errors.worst) <= kBeatToleranceMs);
        // Half a millisecond per beat, or 24 ms after the 48 beats of a mashup, would be 0.1%. This is ten times less.
        CHECK(std::abs(results[i].bpm - bpm) <= 0.0001 * bpm);
    }
}

TEST_CASE("Beats that drift slowly across the model frames stay where they sound", "[beatPosition]")
{
    // The place in the frame moves by 10 ms in this minute, so one correction for the whole song would not do.
    const auto result = deejai::media::analyzeBeats(song(Sound::DryKick, 120.02, 0.2505, 60), 48000, beatModelPath());
    REQUIRE(result.beats.size() >= 115);
    const auto errors = markErrors(result.beats, 120.02, 0.2505);
    CAPTURE(errors.mean, errors.worst);
    CHECK(std::abs(errors.worst) <= kBeatToleranceMs);
}

TEST_CASE("Without a clear attack the marks of the model stay as they are", "[beatPosition]")
{
    constexpr std::array tempos{100.0, 125.0};
    const auto results = analyzeSongs(Sound::NoKick, tempos, 0.2505);
    for (std::size_t i = 0; i < results.size(); ++i)
    {
        CAPTURE(tempos.at(i));
        REQUIRE(results[i].beats.size() >= 20);
        // On a frame, or halfway between two when the model marks both.
        CHECK(std::ranges::all_of(results[i].beats, [](std::int64_t mark) { return mark % 480 == 0; }));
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
