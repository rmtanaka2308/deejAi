// Acceptance tests of the math of a transition (F1-18). They know where every beat really is, so they judge the
// plan by the beats that will sound, and not by the ones the analysis marked.
#include "BeatAttacks.h"
#include "CommandBus.h"
#include "Transition.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <random>
#include <stdexcept>
#include <string>
#include <tuple>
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

// Distance from each true beat of the outgoing song inside the transition to the closest beat of the incoming one, as
// they are heard.
double worstTrueErrorMs(const TestSong &a, const TestSong &b, const AlignedTransition &plan, double outgoingSpeed = 1)
{
    const auto first = closestBeat(a, static_cast<double>(plan.outgoingStart));
    double worst = 0;
    for (std::size_t i = first; i < first + static_cast<std::size_t>(plan.beats); ++i)
    {
        double best = 1e9;
        for (const double beat : b.beats)
        {
            const double heard = plan.entrySample +
                                 (beat - static_cast<double>(plan.incomingStart)) / plan.incomingSpeed * outgoingSpeed;
            best = std::min(best, std::abs(a.beats.at(i) - heard));
        }
        worst = std::max(worst, best);
    }
    return worst * 1000 / rate / outgoingSpeed;
}

// The plan of the kind that the test expects.
template <class Kind>
Kind planned(const TestSong &a, const TestSong &b, const TransitionOptions &options = {}, double outgoingSpeed = 1)
{
    const auto plan = planTransition(a.analysis, b.analysis, options, outgoingSpeed);
    REQUIRE(std::holds_alternative<Kind>(plan));
    return std::get<Kind>(plan);
}

// Level in dB at one beat, the way the project plays a curve: straight in dB between points and flat outside them.
double levelAt(const std::vector<deejai::AutomationPoint> &curve, double beat)
{
    REQUIRE_FALSE(curve.empty());
    if (beat <= curve.front().beat)
        return curve.front().value;
    for (std::size_t i = 1; i < curve.size(); ++i)
        if (beat <= curve[i].beat)
            return std::lerp(curve[i - 1].value, curve[i].value,
                             (beat - curve[i - 1].beat) / (curve[i].beat - curve[i - 1].beat));
    return curve.back().value;
}
} // namespace

TEST_CASE("Aligning electronic drums with a live drummer does not expose the model delay", "[transition][attackDelay]")
{
    const auto recording = [](bool live, bool correct) {
        std::mt19937 random(504);
        std::vector<double> times;
        for (int i = 0; i < 64; ++i)
            times.push_back(0.255 + i * 0.5 + (live ? 0.012 * (random() / 2147483648.0 - 1) : 0));

        // The model marks both songs about 25 ms late, in steps of 20 ms.
        auto delayed = times;
        for (auto &time : delayed)
            time += 0.025;
        auto song = makeSong(delayed);
        auto &analysis = song.analysis;
        std::vector<float> samples(static_cast<std::size_t>(analysis.durationSamples));
        for (std::size_t i = 0; i < times.size(); ++i)
        {
            song.beats[i] = times[i] * rate;
            for (int j = 0; j < rate / 5; ++j)
            {
                const double t = static_cast<double>(j) / rate;
                samples[static_cast<std::size_t>(std::llround(song.beats[i]) + j)] =
                    static_cast<float>(std::exp(-20 * t) * std::sin(2 * std::numbers::pi * 150 * t));
            }
        }
        if (correct)
        {
            auto &marks = analysis.beats;
            marks.beats = deejai::media::detail::moveToAttacks(marks.beats, samples, rate);
            for (std::size_t i = 0; i < marks.downbeats.size(); ++i)
                marks.downbeats[i] = marks.beats[i * 4];
            analysis.grid =
                deejai::media::buildBeatGrid(marks, analysis.keyEnergy.energy, analysis.durationSamples, rate);
        }
        return song;
    };
    const auto heard = [&](bool correct) {
        const auto machine = recording(false, correct), live = recording(true, correct);
        return worstTrueErrorMs(machine, live, planned<AlignedTransition>(machine, live));
    };
    // The common delay largely cancels in the original plan. Allow one sample of rounding per song.
    CHECK(heard(true) <= heard(false) + 2000.0 / rate);
}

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

TEST_CASE("The passage keeps the times that the project owner approved by listening", "[transition]")
{
    // The first two pairs are the ones that they heard. In the third one the second song is the slower. In the others
    // the first song is at 126 BPM and plays at 120 in its group, so the fourth must sound like the second.
    const auto [bpmA, speed, bpmB, total] = GENERATE(
        std::tuple{101.0, 1.0, 130.0, 3.4}, std::tuple{120.0, 1.0, 145.0, 3.0}, std::tuple{130.0, 1.0, 101.0, 3.2},
        std::tuple{126.0, 120.0 / 126, 145.0, 3.0}, std::tuple{126.0, 120.0 / 126, 95.0, 3.5});
    CAPTURE(bpmA, speed, bpmB);
    const auto plan = planned<FadeTransition>(steadySong(bpmA), steadySong(bpmB), {}, speed);
    // Seconds heard since the first song starts to fall.
    const auto first = [&](double sample) { return (sample - plan.outgoingFadeStart) / rate / speed; };
    const auto second = [&](double sample) {
        return first(plan.entrySample) + (sample - static_cast<double>(plan.incomingStart)) / rate;
    };
    const double beatA = 60 / bpmA / speed, beatB = 60 / bpmB;
    constexpr double tolerance = 0.01; // the 20 ms steps of the marks, spread over 16 beats
    CHECK(std::abs(first(plan.entrySample) - beatA) < tolerance);
    CHECK(std::abs(first(plan.outgoingEnd) - 5 * beatA) < tolerance);
    CHECK(std::abs(second(plan.incomingFull) - (beatA + 6 * std::min(beatA, beatB))) < tolerance);
    CHECK(std::abs(second(plan.bassStart) - 4.5 * beatA) < tolerance);
    CHECK(std::abs(second(plan.bassFull) - 5.5 * beatA) < tolerance);
    // The whole passage, as it was told to the project owner.
    CHECK(std::abs(second(plan.incomingFull) - total) < 0.05);
}

TEST_CASE("The incoming song follows the outgoing one at the speed at which it plays", "[transition]")
{
    SECTION("Two songs that fit in a group at 120 BPM, but are more than 6% apart")
    {
        const double speed = 120.0 / 126;
        const auto a = steadySong(126);
        planned<FadeTransition>(a, steadySong(114));
        // Half and double tempo count as the same here too.
        const double bpm = GENERATE(114.0, 228.0);
        const auto b = steadySong(bpm);
        const auto plan = planned<AlignedTransition>(a, b, {}, speed);
        CHECK(std::abs(plan.incomingSpeed - 120.0 / 114) < 0.004);
        CHECK(worstTrueErrorMs(a, b, plan, speed) < 15);
        // The tempos are the ones of the originals.
        CHECK(std::abs(plan.outgoingBpm - 126) < 0.5);
        CHECK(std::abs(plan.incomingBpm - bpm) < 1);
    }
    SECTION("Two songs less than 6% apart that do not fit in the group")
    {
        const auto a = steadySong(120), b = steadySong(114);
        planned<AlignedTransition>(a, b);
        const auto plan = planned<FadeTransition>(a, b, {}, 1.05);
        CHECK(std::abs(plan.neededSpeed - 126.0 / 114) < 0.004);
    }
    SECTION("The error between beats is the one that is heard")
    {
        // At 100 and 150 BPM the 20 ms steps are exact. Played 1.5 times faster, the error shrinks as much.
        std::vector<double> seconds;
        addBeats(seconds, 0.2, 100, 96);
        seconds[88] += 0.06;
        const auto a = makeSong(seconds);
        const auto original = planned<Refusal>(a, steadySong(100, 96, 0.2));
        const auto faster = planned<Refusal>(a, steadySong(150, 96, 0.2), {}, 1.5);
        CHECK(std::abs(original.worstBeatErrorMs.value() / 1.5 - faster.worstBeatErrorMs.value()) < 0.5);
    }
}

TEST_CASE("Songs more than 6% apart cross on blocks and on a beat, with one bass at a time", "[transition]")
{
    // Close to the limit on both sides, the songs still play together.
    for (const double bpm : {100 / 0.945, 100 / 1.055})
        planned<AlignedTransition>(steadySong(100), steadySong(bpm));

    // The last pair is four times apart, which is not half or double.
    const auto [bpmA, bpmB] = GENERATE(std::pair{100.0, 100 / 0.935}, std::pair{100.0, 100 / 1.065},
                                       std::pair{90.0, 128.0}, std::pair{128.0, 90.0}, std::pair{50.0, 200.0});
    CAPTURE(bpmA, bpmB);
    // Beats of the block, beats that the songs share, beats of the first one before that, and beats of the rise, which
    // are the ones of the faster song.
    const auto [beats, shared, before, rise] =
        GENERATE(std::tuple{16, 4, 1, 6}, std::tuple{8, 4, 1, 6}, std::tuple{16, 2, 1, 3}, std::tuple{32, 8, 2, 12});
    CAPTURE(beats, shared);
    const auto a = steadySong(bpmA), b = steadySong(bpmB);
    const double beatA = 60.0 * rate / bpmA, beatB = 60.0 * rate / bpmB;
    const auto plan = planned<FadeTransition>(a, b, {beats, shared});
    constexpr double tolerance = 0.025 * rate; // the 20 ms steps, as above
    const auto entry = static_cast<std::size_t>(96 - shared);
    CHECK(closestBeat(a, plan.entrySample) == entry);
    CHECK(std::abs(plan.entrySample - a.beats[entry]) < tolerance);
    CHECK(std::abs(plan.entrySample - plan.outgoingFadeStart - before * beatA) < tolerance);
    // The last block ends where the beat after the last one would be.
    CHECK(std::abs(plan.outgoingEnd - (a.beats.back() + beatA)) < tolerance);

    const auto start = static_cast<double>(plan.incomingStart);
    CHECK(closestBeat(b, start) == 0);
    CHECK(std::abs(start - b.beats.front()) < tolerance);
    CHECK(std::abs(plan.incomingFull - start - rise * std::min(beatA, beatB)) < tolerance);
    CHECK(std::abs(plan.bassFull - plan.bassStart - beatA) < tolerance);
    // The bass changes hands where the first song ends. It is already 20 dB down when the second bass starts.
    CHECK(std::abs((plan.bassStart + plan.bassFull) / 2 - start - (plan.outgoingEnd - plan.entrySample)) < 1);
    CHECK(levelAt(volumeFall(plan.outgoingFadeStart, plan.outgoingEnd), plan.entrySample + plan.bassStart - start) <
          -20);

    const double bpmTolerance = beats == 8 ? 1 : 0.5; // the 20 ms steps weigh more on fewer beats
    CHECK(std::abs(plan.outgoingBpm - bpmA) < bpmTolerance);
    CHECK(std::abs(plan.incomingBpm - bpmB) < bpmTolerance);
    CHECK((plan.neededSpeed < kMinSpeed || plan.neededSpeed > kMaxSpeed));
}

TEST_CASE("The volume curves sound like sine squared and fit in the project", "[transition]")
{
    const auto [start, end] = GENERATE(std::pair{0.0, 5.0}, std::pair{356.25, 368.25});
    CAPTURE(start, end);
    const auto rise = volumeRise(start, end), fall = volumeFall(start, end);
    REQUIRE(rise.size() == 7);
    REQUIRE(fall.size() == 7);
    // Exact silence, so nothing is left of a song outside the passage.
    CHECK(rise.front() == deejai::AutomationPoint{start, deejai::kMinVolumeDb});
    CHECK(rise.back() == deejai::AutomationPoint{end, 0});
    CHECK(fall.front() == deejai::AutomationPoint{start, 0});
    CHECK(fall.back() == deejai::AutomationPoint{end, deejai::kMinVolumeDb});

    // Half of the 1 dB that people start to notice in music. Below -40 dB the other song, near full volume, covers it.
    constexpr double tolerance = 0.5, covered = -40;
    double worst = 0;
    for (int i = 1; i <= 1000; ++i)
    {
        const double progress = i / 1000.0;
        const double recipe = 40 * std::log10(std::sin(progress * std::numbers::pi / 2));
        for (const double level :
             {levelAt(rise, std::lerp(start, end, progress)), levelAt(fall, std::lerp(end, start, progress))})
            worst = std::max(worst, recipe >= covered ? std::abs(level - recipe) : level - covered);
    }
    CHECK(worst <= tolerance);

    deejai::CommandBus bus;
    REQUIRE(bus.execute(deejai::AddTrackCommand{"6f1c2c1e-6a0b-4c55-9a51-0d6f7b1f2a01", "A"}));
    const auto track = bus.snapshot().tracks.front().id;
    REQUIRE(bus.execute(deejai::AddAutomationPointsCommand{track, "volumeDb", rise}));
    REQUIRE(bus.execute(deejai::AddAutomationPointsCommand{"master", "volumeDb", fall}));
    CHECK(bus.snapshot().tracks.front().automation.front().points.size() == rise.size());
    CHECK(bus.snapshot().master.automation.front().points.size() == fall.size());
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
    SECTION("The audio stops before the last beat is over")
    {
        addBeats(seconds, 0.25, 100, 80);
        const auto a = makeSong(seconds, 4, 1e9, 0.2);
        const auto plan = planned<FadeTransition>(a, steadySong(130));
        // The passage keeps its times, so the second song still enters on a beat.
        CHECK(closestBeat(a, plan.entrySample) == 76);
        CHECK(std::abs(plan.entrySample - a.beats[76]) < 0.025 * rate);
        CHECK(std::abs(plan.outgoingEnd - plan.entrySample - 4 * 0.6 * rate) < 0.025 * rate);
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
          TransitionOptions{16, 3}, TransitionOptions{16, 16}, TransitionOptions{8, 8}})
        CHECK_THROWS_AS(planTransition(song.analysis, song.analysis, options), std::invalid_argument);
    CHECK_THROWS_AS(planTransition(song.analysis, other), std::invalid_argument);
    for (const double speed : {0.0, -1.0, std::numeric_limits<double>::infinity()})
        CHECK_THROWS_AS(planTransition(song.analysis, song.analysis, {}, speed), std::invalid_argument);
    CHECK_THROWS_AS(volumeRise(4, 4), std::invalid_argument);
    CHECK_THROWS_AS(volumeFall(4, 3), std::invalid_argument);
}

TEST_CASE("At a speed that is not quite theirs, the songs are closest in the middle of an early transition",
          "[transition]")
{
    const auto a = steadySong(120), b = steadySong(123);
    const auto usual = planTransition(a.analysis, b.analysis, {.beats = 8});
    // 1% off is 17 ms on both ends of 8 beats, and would be 34 ms on one of them.
    const double speed = 120.0 / 123 * GENERATE(0.99, 1.01);
    const auto plan = planEarlier(usual, a.analysis, b.analysis, a.beats[21], std::array{speed});
    REQUIRE(std::holds_alternative<AlignedTransition>(plan));
    const auto &early = std::get<AlignedTransition>(plan);
    CHECK(early.incomingSpeed == speed);
    CHECK(closestBeat(a, static_cast<double>(early.outgoingStart)) == 24);
    const auto entering = closestBeat(b, static_cast<double>(early.incomingStart));
    const auto apart = [&](std::size_t beat) {
        const double heard =
            early.entrySample + (b.beats[entering + beat] - static_cast<double>(early.incomingStart)) / speed;
        return heard - a.beats[24 + beat];
    };
    // Each mark is up to 10 ms from its beat.
    CHECK(std::abs(apart(0) + apart(7)) / 2 < 0.01 * rate);
    CHECK(std::abs(apart(7) - apart(0)) > 0.03 * rate);
}

TEST_CASE("An early transition does not cross a place where the bars are not firm", "[transition]")
{
    // Beats 28 to 35 are the next ones for both: together from the first, or with the fall from beat 31.
    const auto [bpm, asked] = GENERATE(std::pair{123.0, 25}, std::pair{150.0, 28});
    CAPTURE(bpm);
    auto a = steadySong(120);
    const auto b = steadySong(bpm);
    const auto usual = planTransition(a.analysis, b.analysis, {.beats = 8, .sharedBeats = 4});
    const auto early = [&] {
        return planEarlier(usual, a.analysis, b.analysis, a.beats[static_cast<std::size_t>(asked)],
                           std::array{120.0 / 123});
    };
    REQUIRE(!std::holds_alternative<Refusal>(early()));
    REQUIRE(std::erase_if(a.analysis.grid.blocks8, [&](const auto &block) {
                return closestBeat(a, static_cast<double>(block.startSample)) == 32;
            }) == 1);
    const auto refused = early();
    REQUIRE(std::holds_alternative<Refusal>(refused));
    CHECK(std::get<Refusal>(refused).reason == RefusalReason::NoWholeBlock);
}
