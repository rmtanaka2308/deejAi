// Acceptance tests of the math of a transition (F1-18). They know where every beat really is, so they judge the
// plan by the beats that will sound, and not by the ones the analysis marked.
#include "Transition.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace
{
using namespace deejai::mix;
using deejai::media::AudioAnalysis;
using deejai::media::BeatPattern;

constexpr int rate = 48000;

struct TestSong
{
    std::vector<double> beats; // true positions, in samples
    AudioAnalysis analysis;
};

// Marks the beats in steps of 20 ms, like the model does, and builds the real grid. From quietFrom seconds on, the
// music is a faint tail.
TestSong makeSong(const std::vector<double> &seconds, int beatsPerBar = 4, double quietFrom = 1e9, double tail = 0.5)
{
    TestSong song;
    auto &analysis = song.analysis;
    analysis.sampleRate = rate;
    analysis.durationSamples = std::llround((seconds.back() + tail) * rate);
    for (std::size_t i = 0; i < seconds.size(); ++i)
    {
        song.beats.push_back(seconds[i] * rate);
        const auto mark = std::llround(seconds[i] * 50) * (rate / 50);
        analysis.beats.beats.push_back(mark);
        if (i % static_cast<std::size_t>(beatsPerBar) == 0)
            analysis.beats.downbeats.push_back(mark);
    }
    for (std::int64_t start = 0; start < analysis.durationSamples; start += rate / 2)
        analysis.keyEnergy.energy.push_back({start, start < quietFrom * rate ? -15.0 : -45.0});
    analysis.grid =
        deejai::media::buildBeatGrid(analysis.beats, analysis.keyEnergy.energy, analysis.durationSamples, rate);
    return song;
}

void addBeats(std::vector<double> &seconds, double start, double bpm, int count)
{
    for (int i = 0; i < count; ++i)
        seconds.push_back(start + i * 60 / bpm);
}

// The last beat lasts as long as the others.
TestSong steadySong(double bpm, int count = 96, double start = 0.25)
{
    std::vector<double> seconds;
    addBeats(seconds, start, bpm, count);
    return makeSong(seconds, 4, 1e9, 60 / bpm);
}

std::size_t closestBeat(const TestSong &song, double sample)
{
    const auto distance = [&](double beat) { return std::abs(beat - sample); };
    return static_cast<std::size_t>(std::ranges::min_element(song.beats, {}, distance) - song.beats.begin());
}

// Distance from each true beat of the outgoing song inside the transition to the closest beat of the incoming one.
double worstTrueErrorMs(const TestSong &a, const TestSong &b, const AlignedTransition &plan)
{
    const auto first = closestBeat(a, static_cast<double>(plan.outgoingStart));
    double worst = 0;
    for (std::size_t i = first; i < first + static_cast<std::size_t>(plan.beats); ++i)
    {
        double best = 1e9;
        for (const double beat : b.beats)
        {
            const double heard =
                plan.entrySample + (beat - static_cast<double>(plan.incomingStart)) / plan.incomingSpeed;
            best = std::min(best, std::abs(a.beats.at(i) - heard));
        }
        worst = std::max(worst, best);
    }
    return worst * 1000 / rate;
}

// The plan of the kind that the test expects.
template <class Kind> Kind planned(const TestSong &a, const TestSong &b, const TransitionOptions &options = {})
{
    const auto plan = planTransition(a.analysis, b.analysis, options);
    REQUIRE(std::holds_alternative<Kind>(plan));
    return std::get<Kind>(plan);
}
} // namespace

TEST_CASE("The transition starts on a block of both songs and lines up their real beats", "[transition]")
{
    const int beats = GENERATE(8, 16, 32);
    CAPTURE(beats);
    const auto a = steadySong(124), b = steadySong(128.7, 96, 0.41);
    const auto plan = planned<AlignedTransition>(a, b, {beats});
    CHECK(plan.beats == beats);
    // Both songs start on a bar and have 96 beats, so these are the last block of one and the first of the other.
    CHECK(closestBeat(a, static_cast<double>(plan.outgoingStart)) == static_cast<std::size_t>(96 - beats));
    CHECK(closestBeat(b, static_cast<double>(plan.incomingStart)) == 0);
    CHECK(std::abs(plan.outgoingBpm - 124) < 0.5);
    CHECK(std::abs(plan.incomingBpm - 128.7) < 0.5);
    CHECK(std::abs(plan.incomingSpeed - 124 / 128.7) < 0.004);
    CHECK(worstTrueErrorMs(a, b, plan) < 10);

    // Songs made on a computer, at any tempo and phase. The 20 ms steps alone can shift each song by 10 ms, so the
    // worst case is close to 20 ms even with a perfect line. None may be refused.
    std::mt19937 random(18);
    const auto between = [&](double low, double high) { return low + (high - low) * (random() / 4294967296.0); };
    for (int pair = 0; pair < 100; ++pair)
    {
        const double bpm = between(100, 140);
        const auto first = steadySong(bpm, 80, between(0.1, 1));
        const auto second = steadySong(bpm * between(0.95, 1.05), 80, between(0.1, 1));
        CAPTURE(pair, bpm);
        const auto result = planned<AlignedTransition>(first, second, {beats});
        CHECK(worstTrueErrorMs(first, second, result) < 25);
        CHECK(result.worstBeatErrorMs < 30);
    }
}

TEST_CASE("The speed follows the beats of the transition, not the average of the song", "[transition]")
{
    // A band that slows down by 1.8% along the song.
    std::vector<double> seconds{0.25};
    for (int i = 0; i < 191; ++i)
        seconds.push_back(seconds.back() + 0.5 * (0.991 + 0.018 * i / 191));
    const auto a = makeSong(seconds), b = steadySong(120, 96, 0.2);
    REQUIRE(a.analysis.grid.confidence.pattern == BeatPattern::Steady);
    const auto plan = planned<AlignedTransition>(a, b);
    CHECK(worstTrueErrorMs(a, b, plan) < 15);

    auto average = plan;
    average.incomingSpeed = 191 * 60 / (seconds.back() - seconds.front()) / 120;
    CHECK(worstTrueErrorMs(a, b, average) > 35);
}

TEST_CASE("Half and double tempo count as the same speed", "[transition]")
{
    const auto [bpmA, bpmB] = GENERATE(std::pair{70.0, 140.0}, std::pair{140.0, 70.0}, std::pair{70.0, 136.0});
    CAPTURE(bpmA, bpmB);
    const auto a = steadySong(bpmA), b = steadySong(bpmB);
    const int beats = GENERATE(8, 16, 32);
    const auto plan = planned<AlignedTransition>(a, b, {beats});
    const double ratio = bpmB > bpmA ? 2 * bpmA / bpmB : bpmA / (2 * bpmB);
    CHECK(std::abs(plan.incomingSpeed - ratio) < 0.004);
    CHECK(std::abs(plan.incomingBpm - bpmB) < 1);
    CHECK(closestBeat(b, static_cast<double>(plan.incomingStart)) == 0);
    if (bpmB > bpmA)
        CHECK(worstTrueErrorMs(a, b, plan) < 15);
    else
    {
        // The slow song has a beat on every other beat of the fast one, starting with the first.
        TestSong every;
        const auto first = closestBeat(a, static_cast<double>(plan.outgoingStart));
        for (auto i = first; i < a.beats.size(); i += 2)
            every.beats.push_back(a.beats[i]);
        auto half = plan;
        half.beats = beats / 2;
        CHECK(worstTrueErrorMs(every, b, half) < 15);
    }
}

TEST_CASE("Songs more than 6% apart fade one after the other, on blocks and at their own speed", "[transition]")
{
    // Close to the limit on both sides, the songs still play together.
    for (const double bpm : {100 / 0.945, 100 / 1.055})
        planned<AlignedTransition>(steadySong(100), steadySong(bpm));

    // The last pair is four times apart, which is not half or double.
    const auto [bpmA, bpmB] = GENERATE(std::pair{100.0, 100 / 0.935}, std::pair{100.0, 100 / 1.065},
                                       std::pair{90.0, 128.0}, std::pair{128.0, 90.0}, std::pair{50.0, 200.0});
    CAPTURE(bpmA, bpmB);
    const auto a = steadySong(bpmA), b = steadySong(bpmB);
    const double beatA = 60.0 * rate / bpmA, beatB = 60.0 * rate / bpmB;
    const auto options = GENERATE(TransitionOptions{}, TransitionOptions{32, 32, 1});
    const auto plan = planned<FadeTransition>(a, b, options);
    // The last block ends where the beat after the last one would be. 25 ms are the 20 ms steps, as above.
    constexpr double tolerance = 0.025 * rate;
    CHECK(std::abs(plan.outgoingEnd - (a.beats.back() + beatA)) < tolerance);
    CHECK(std::abs(plan.outgoingEnd - plan.outgoingFadeStart - options.fadeOutBeats * beatA) < tolerance);
    CHECK(closestBeat(b, static_cast<double>(plan.incomingStart)) == 0);
    CHECK(std::abs(static_cast<double>(plan.incomingStart) - b.beats.front()) < tolerance);
    CHECK(std::abs(plan.incomingFade - options.fadeInBeats * beatB) < tolerance);
    CHECK(std::abs(plan.outgoingBpm - bpmA) < 0.5);
    CHECK(std::abs(plan.incomingBpm - bpmB) < 0.5);
    CHECK((plan.neededSpeed < kMinSpeed || plan.neededSpeed > kMaxSpeed));
}

TEST_CASE("The transition uses only music that is still playing", "[transition]")
{
    std::vector<double> seconds;
    SECTION("The model keeps marking beats for a while after the drums stop")
    {
        addBeats(seconds, 0.25, 120, 80);
        const auto a = makeSong(seconds, 4, 0.25 + 70 * 0.5);
        REQUIRE(a.analysis.grid.blocks16.size() == 5);
        const auto plan = planned<AlignedTransition>(a, steadySong(120));
        CHECK(closestBeat(a, static_cast<double>(plan.outgoingStart)) == 48);
    }
    SECTION("A long ending without a beat")
    {
        addBeats(seconds, 0.25, 120, 80);
        const auto a = makeSong(seconds, 4, 1e9, 12);
        REQUIRE(a.analysis.grid.confidence.pattern == BeatPattern::LongGap);
        const auto plan = planned<AlignedTransition>(a, steadySong(120));
        CHECK(closestBeat(a, static_cast<double>(plan.outgoingStart)) == 64);
    }
}

TEST_CASE("Songs that cannot be aligned are refused with the reason", "[transition]")
{
    const auto good = steadySong(120);

    SECTION("One of the songs is not good enough")
    {
        std::vector<double> seconds;
        TestSong bad;
        auto reason = RefusalReason::NoClearBeat;
        int beats = 16;
        SECTION("No clear beat")
        {
            for (int i = 0; i < 60; ++i)
                seconds.push_back(0.25 + 0.55 * i + (i % 2) * 0.2);
            bad = makeSong(seconds);
            REQUIRE(bad.analysis.grid.confidence.pattern == BeatPattern::NoClearBeat);
        }
        SECTION("Tempo that changes")
        {
            addBeats(seconds, 0.25, 120, 48);
            addBeats(seconds, 24.25, 90, 48);
            bad = makeSong(seconds);
            REQUIRE(bad.analysis.grid.confidence.pattern == BeatPattern::TempoChanges);
            reason = RefusalReason::TempoChanges;
        }
        SECTION("Bars of three beats")
        {
            addBeats(seconds, 0.25, 120, 96);
            bad = makeSong(seconds, 3);
            REQUIRE(bad.analysis.grid.confidence.pattern == BeatPattern::Steady);
            reason = RefusalReason::NotFourBeatBars;
        }
        SECTION("Too short for the transition")
        {
            bad = steadySong(120, 24);
            REQUIRE(bad.analysis.grid.confidence.pattern == BeatPattern::Steady);
            reason = RefusalReason::NoWholeBlock;
            beats = 32;
        }
        planned<AlignedTransition>(good, good, {beats});
        const auto outgoing = planned<Refusal>(bad, good, {beats});
        CHECK(outgoing.reason == reason);
        CHECK(outgoing.song == Song::Outgoing);
        const auto incoming = planned<Refusal>(good, bad, {beats});
        CHECK(incoming.reason == reason);
        CHECK(incoming.song == Song::Incoming);
    }
    SECTION("A beat out of place inside the transition")
    {
        // At 100 BPM the 20 ms steps are exact, so the only error is the 60 ms of this beat.
        std::vector<double> seconds;
        addBeats(seconds, 0.2, 100, 96);
        seconds[88] += 0.06;
        const auto a = makeSong(seconds);
        REQUIRE(a.analysis.grid.confidence.pattern == BeatPattern::Steady);
        const auto refusal = planned<Refusal>(a, steadySong(100));
        CHECK(refusal.reason == RefusalReason::BeatsApart);
        CHECK_FALSE(refusal.song);
        REQUIRE(refusal.worstBeatErrorMs);
        CHECK(std::abs(*refusal.worstBeatErrorMs - 60) < 10);
    }
}

TEST_CASE("Options out of range and songs at different rates are errors", "[transition]")
{
    const auto song = steadySong(120);
    auto other = song.analysis;
    other.sampleRate = 44100;
    for (const TransitionOptions &options :
         {TransitionOptions{0}, TransitionOptions{12}, TransitionOptions{64}, TransitionOptions{16, 0},
          TransitionOptions{16, 17}, TransitionOptions{16, 8, 0}, TransitionOptions{16, 8, 17}})
        CHECK_THROWS_AS(planTransition(song.analysis, song.analysis, options), std::invalid_argument);
    CHECK_THROWS_AS(planTransition(song.analysis, other), std::invalid_argument);
}
