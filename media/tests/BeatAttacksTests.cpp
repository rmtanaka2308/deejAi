#include "BeatAttacks.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <numbers>
#include <random>
#include <vector>

// The rules for the marks without the beat model, which makes them quick to check in many songs. The marks have the
// errors that the model makes. BeatAnalysisTests.cpp checks the rules and the model together.
namespace
{
using deejai::media::detail::moveToAttacks;
using deejai::media::detail::steadyTempo;
using Marks = std::vector<std::int64_t>;

constexpr double tau = 2 * std::numbers::pi;

// The standard library may shape the numbers of a distribution differently on each system, but not these.
double between(std::mt19937 &random, double low, double high)
{
    return low + (high - low) * (random() / 4294967296.0);
}

struct Audio
{
    explicit Audio(double seconds, int sampleRate = 48000)
        : rate(sampleRate), samples(static_cast<std::size_t>(std::llround(seconds * sampleRate)))
    {
        for (auto &sample : samples) // -60 dBFS
            sample = static_cast<float>(between(random, -0.0017, 0.0017));
    }

    // Adds wave(t) for 0.3 s from the exact start, which is rarely on a sample.
    void add(double start, const auto &wave)
    {
        const auto first = static_cast<std::size_t>(std::max(0.0, std::ceil(start * rate)));
        const auto last = std::min(samples.size(), first + static_cast<std::size_t>(0.3 * rate));
        for (auto i = first; i < last; ++i)
            samples[i] += static_cast<float>(wave(static_cast<double>(i) / rate - start));
    }

    // A hat, or a clap when it is loud. At its full level from the start.
    void noise(double start, double level)
    {
        add(start, [&](double t) { return level * std::exp(-40 * t) * between(random, -1, 1); });
    }

    void drum(double start)
    {
        add(start, [&](double t) {
            return 0.5 * std::exp(-14 * t) * std::sin(tau * (52 * t + 3 * (1 - std::exp(-40 * t)))) +
                   0.1 * std::exp(-300 * t) * between(random, -1, 1);
        });
    }

    // Takes 20 ms to reach its full level.
    void note(double start, double level)
    {
        constexpr std::array pitches{220.0, 261.63, 329.63, 392.0, 440.0, 523.25};
        const double hz = pitches.at(random() % pitches.size());
        add(start, [&](double t) {
            return level * std::min(1.0, t / 0.02) * std::exp(-5 * t) *
                   (std::sin(tau * hz * t) + 0.4 * std::sin(2 * tau * hz * t));
        });
    }

    std::mt19937 random{504};
    int rate;
    std::vector<float> samples;
};

std::vector<double> steadyBeats(double bpm, double first, double seconds)
{
    std::vector<double> beats;
    for (int beat = 0; first + beat * 60 / bpm < seconds; ++beat)
        beats.push_back(first + beat * 60 / bpm);
    return beats;
}

// As the model marks them: in steps of 20 ms and, most of the time, a little late.
Marks marksOf(const std::vector<double> &beats, int rate = 48000, unsigned seed = 1)
{
    std::mt19937 random(seed);
    Marks marks;
    for (const double beat : beats)
        marks.push_back(std::llround(std::round((beat + between(random, -0.005, 0.015)) * 50) / 50 * rate));
    return marks;
}

// How far each mark is from its beat, in ms. Positive when it is late.
std::vector<double> errorsMs(const Marks &marks, const std::vector<double> &beats, int rate = 48000)
{
    REQUIRE(marks.size() == beats.size());
    std::vector<double> errors;
    for (std::size_t i = 0; i < marks.size(); ++i)
        errors.push_back((static_cast<double>(marks[i]) / rate - beats[i]) * 1000);
    return errors;
}

// A cut on the mark must keep the whole attack, so the mark comes up to 2 ms before it and never in the middle of it.
void checkAtAttacks(const Marks &marks, const std::vector<double> &beats, int rate = 48000)
{
    const auto errors = errorsMs(marks, beats, rate);
    const auto [earliest, latest] = std::ranges::minmax(errors);
    CAPTURE(earliest, latest);
    CHECK(earliest >= -2);
    CHECK(latest <= 0.1);
}
} // namespace

TEST_CASE("Marks move to the start of the attacks at any sample rate", "[beatAttacks]")
{
    const int rate = GENERATE(8000, 22050, 44100, 48000, 96000, 192000);
    // The last one is a round number of steps of 20 ms, where every mark has the same error.
    const double bpm = GENERATE(71.3, 173.9, 120.0);
    CAPTURE(rate, bpm);
    const auto beats = steadyBeats(bpm, 0.2505, 20);
    Audio audio(20, rate);
    for (const double beat : beats)
    {
        audio.drum(beat);
        audio.note(beat + 30 / bpm, 0.1);
    }
    checkAtAttacks(moveToAttacks(marksOf(beats, rate), audio.samples, rate), beats, rate);
}

TEST_CASE("A weaker sound close to the beat does not take its mark", "[beatAttacks]")
{
    // A hat that is always early or late, or the other hit of a double clap. The model marks somewhere between them.
    const double distance = GENERATE(-0.030, -0.020, -0.012, 0.012, 0.020);
    const bool clap = GENERATE(true, false);
    CAPTURE(distance, clap);
    const auto beats = steadyBeats(123.4, 0.2505, 20);
    auto middle = beats;
    for (auto &beat : middle)
        beat += distance / 2;
    Audio audio(20);
    for (const double beat : beats)
    {
        if (clap)
            audio.noise(beat, 0.35);
        else
            audio.drum(beat);
        audio.noise(beat + distance, clap ? 0.17 : 0.1);
    }
    checkAtAttacks(moveToAttacks(marksOf(middle), audio.samples, 48000), beats);
}

TEST_CASE("A quiet early hat over sustained notes does not pull the kick forward", "[beatAttacks][attackDelay]")
{
    const double early = GENERATE(0.020, 0.030);
    const bool bass = GENERATE(false, true);
    CAPTURE(early, bass);
    const auto beats = steadyBeats(120, 0.2505, 24);
    Audio audio(24);
    constexpr std::array roots{55.0, 43.65, 65.41, 49.0};
    for (std::size_t i = 0; i < audio.samples.size(); ++i)
    {
        const double t = static_cast<double>(i) / audio.rate;
        const double f = roots[static_cast<std::size_t>(std::max(0.0, t - beats.front()) / 2) % roots.size()];
        const auto tone = [t](double hz) { return std::sin(tau * hz * t); };
        audio.samples[i] += static_cast<float>(bass ? 0.2 * (tone(f) + 0.5 * tone(2 * f) + 0.25 * tone(3 * f))
                                                    : 0.14 * (tone(110) + tone(164.8) + tone(220)));
    }
    Marks marks;
    for (const double beat : beats)
    {
        audio.add(beat, [&](double t) {
            return 0.5 * std::exp(-12 * t) * std::sin(tau * (50 * t + 2.5 * (1 - std::exp(-45 * t)))) +
                   0.06 * std::exp(-350 * t) * between(audio.random, -1, 1);
        });
        // A hat 20 dB below the kick, with most of its energy at high frequencies.
        double previous = 0;
        audio.add(beat - early, [&](double t) {
            const double next = between(audio.random, -1, 1);
            const double high = next - previous;
            previous = next;
            return 0.05 * 0.6 * std::exp(-60 * t) * high;
        });
        marks.push_back(std::llround(beat * 50) * (audio.rate / 50));
    }
    const auto moved = moveToAttacks(marks, audio.samples, audio.rate);
    // The nearest model frame is 9.5 ms late on every beat. Allow one sample for conversion to seconds.
    for (const double error : errorsMs(moved, beats))
        CHECK(std::abs(error) <= 9.5 + 1000.0 / audio.rate);
}

TEST_CASE("A beat marked late in every bar moves to its attack as the others do", "[beatAttacks]")
{
    // The mark of the first beat of a bar can be out of reach of its attack. The beats around it still say where it is.
    const double late = GENERATE(0.030, 0.040, 0.050);
    CAPTURE(late);
    const auto beats = steadyBeats(123.4, 0.2505, 20);
    Audio audio(20);
    for (const double beat : beats)
        audio.drum(beat);
    auto played = beats;
    for (std::size_t i = 0; i < played.size(); i += 4)
        played[i] += late;
    checkAtAttacks(moveToAttacks(marksOf(played), audio.samples, 48000), beats);
}

TEST_CASE("Many marks in a row far from the beat move to their attacks", "[beatAttacks]")
{
    // Those in the middle have too few right marks around them until the ones at both ends move. The model did this for
    // 8 s in a generated song with drums that rise slowly.
    const double wrong = GENERATE(-0.055, 0.055);
    CAPTURE(wrong);
    const auto beats = steadyBeats(145.7, 0.2505, 40);
    Audio audio(40);
    for (const double beat : beats)
        audio.drum(beat);
    auto played = beats;
    for (std::size_t i = 30; i < 50; ++i)
        played[i] += wrong;
    checkAtAttacks(moveToAttacks(marksOf(played), audio.samples, 48000), beats);
}

TEST_CASE("A drummer who is not steady is not pulled to a steady beat", "[beatAttacks]")
{
    // The length of a beat, from its number and from the length of the one before.
    using Tempo = std::function<double(int, double, std::mt19937 &)>;
    const auto [name, tempo] = GENERATE(table<const char *, Tempo>({
        {"speeds up from 100 to 130 BPM", [](int beat, double, auto &) { return 60 / (100 + 0.3 * beat); }},
        {"sways by 4% every 16 beats",
         [](int beat, double, auto &) { return 0.5 * (1 + 0.04 * std::sin(tau * beat / 16)); }},
        {"wanders by up to 1% from one beat to the next",
         [](int, double last, auto &random) { return 0.5 + 0.9 * (last - 0.5) + between(random, -0.005, 0.005); }},
        {"changes from 110 to 140 BPM", [](int beat, double, auto &) { return 60 / (beat < 50 ? 110.0 : 140.0); }},
    }));
    const unsigned seed = GENERATE(1u, 2u, 3u);
    CAPTURE(name, seed);
    std::mt19937 random(seed);
    std::vector<double> beats;
    double length = 0.5, time = 0.2505;
    for (int beat = 0; beat < 100; ++beat)
    {
        beats.push_back(time + between(random, -0.004, 0.004));
        time += length = tempo(beat, length, random);
    }
    Audio audio(time + 0.5);
    for (const double beat : beats)
        audio.drum(beat);

    const auto marks = marksOf(beats, 48000, seed);
    const auto moved = moveToAttacks(marks, audio.samples, 48000);
    const auto before = errorsMs(marks, beats), after = errorsMs(moved, beats);
    double sumBefore = 0, sumAfter = 0;
    for (std::size_t i = 0; i < beats.size(); ++i)
    {
        CAPTURE(i, before[i], after[i]);
        // The mark comes 1 ms before the attack on purpose.
        CHECK(std::abs(after[i]) <= std::abs(before[i]) + 1.5);
        sumBefore += std::abs(before[i]);
        sumAfter += std::abs(after[i]);
    }
    CHECK(sumAfter <= sumBefore);
    CHECK_FALSE(steadyTempo(moved, 48000, 120));
}

TEST_CASE("Music without drums keeps every mark", "[beatAttacks]")
{
    const unsigned seed = GENERATE(1u, 2u, 3u, 4u);
    CAPTURE(seed);
    std::mt19937 random(seed);
    const double bpm = between(random, 70, 160);
    const auto beats = steadyBeats(bpm, 0.2505, 30);
    Audio audio(30);
    audio.random.seed(seed);
    SECTION("A melody played by hand on the beat")
    {
        for (const double beat : beats)
            for (const double note : {beat, beat + 30 / bpm})
                audio.note(note + between(random, -0.012, 0.025), 0.15);
    }
    SECTION("Notes that ignore the beat")
    {
        for (double time = 0; time < 30; time += between(random, 0.05, 0.45))
            audio.note(time, 0.15);
    }
    SECTION("Only noise")
    {
    }
    const auto marks = marksOf(beats, 48000, seed);
    CHECK(moveToAttacks(marks, audio.samples, 48000) == marks);
}

TEST_CASE("Marks stay in order and inside the audio", "[beatAttacks]")
{
    auto beats = steadyBeats(120, 0, 10);
    Audio audio(10);
    for (const double beat : beats)
        audio.drum(beat);

    SECTION("With a beat on the first sample and one that the audio cuts short")
    {
        audio.samples.resize(9 * 48000 + 5);
        beats.resize(19);
        const auto moved = moveToAttacks(marksOf(beats), audio.samples, 48000);
        CHECK(moved.front() == 0);
        CHECK(moved.back() < std::ssize(audio.samples));
        CHECK(std::ranges::adjacent_find(moved, std::greater_equal{}) == moved.end());
        checkAtAttacks(Marks(moved.begin() + 1, moved.end() - 1), {beats.begin() + 1, beats.end() - 1});
    }
    SECTION("With extra marks, one of them close enough to go to the same beat")
    {
        auto marks = marksOf(beats);
        marks.push_back(marks[5] + 3840);
        marks.push_back(marks[14] + 12000);
        std::ranges::sort(marks);
        const auto moved = moveToAttacks(marks, audio.samples, 48000);
        CHECK(moved[5] != marks[5]);
        CHECK(std::ranges::adjacent_find(moved, std::greater_equal{}) == moved.end());
    }
    SECTION("With marks after the end, which the model can give")
    {
        const auto marks = marksOf(beats);
        const std::vector<float> start(audio.samples.begin(), audio.samples.begin() + 5 * 48000);
        const auto moved = moveToAttacks(marks, start, 48000);
        CHECK(moved.back() == marks.back());
        CHECK(std::ranges::adjacent_find(moved, std::greater_equal{}) == moved.end());
    }
    SECTION("With too little to go by")
    {
        const auto marks = marksOf(beats);
        const Marks few(marks.begin(), marks.begin() + 7);
        CHECK(moveToAttacks(few, audio.samples, 48000) == few);
        CHECK(moveToAttacks({}, audio.samples, 48000).empty());
        CHECK(moveToAttacks(marks, {}, 48000) == marks);
        CHECK(moveToAttacks(marks, std::vector<float>(10 * 48000), 48000) == marks);
        const Marks together(20, 48000);
        CHECK(moveToAttacks(together, audio.samples, 48000) == together);
    }
}

TEST_CASE("The tempo of a steady song does not depend on a few wrong marks", "[beatAttacks]")
{
    auto beats = steadyBeats(123.4, 0.2505, 100);
    SECTION("With every mark right")
    {
    }
    SECTION("With the first and the last ones late")
    {
        beats.front() += 0.025;
        beats.back() += 0.025;
    }
    SECTION("With skipped, extra and late marks")
    {
        beats.erase(beats.begin() + 90, beats.begin() + 107);
        beats.erase(beats.begin() + 30);
        for (std::size_t i = 40; i < 60; i += 3)
            beats[i] += 0.030;
        for (std::size_t i = 100; i < 130; i += 2)
            beats.push_back(beats[i] + 30 / 123.4);
        std::ranges::sort(beats);
    }
    Marks marks;
    for (const double beat : beats)
        marks.push_back(std::llround(beat * 48000));
    // As far as the mean of the intervals between marks of 20 ms can be.
    const double rough = GENERATE(122.9, 123.4, 123.9);
    CAPTURE(rough);
    const auto tempo = steadyTempo(marks, 48000, rough);
    REQUIRE(tempo);
    // What adds up in the 48 beats of a mashup.
    CHECK(std::abs(60 / *tempo - 60 / 123.4) * 48 * 1000 <= 0.1);

    CHECK_FALSE(steadyTempo(std::span(marks).first(7), 48000, rough));
    CHECK_FALSE(steadyTempo({}, 48000, 0));
}
