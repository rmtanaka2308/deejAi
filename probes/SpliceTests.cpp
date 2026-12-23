// Acceptance tests of the listening program (F1-18). They judge the sound in the WAV. The first song plays only on the
// left and the second only on the right, so each one can be heard alone while both play.
#include "Splice.h"
#include "TestFixtures.h"
#include "TimeStretch.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <numbers>
#include <string>
#include <variant>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::media::test;
namespace fs = std::filesystem;

constexpr int rate = 48000;
constexpr double songStart = 0.25;
constexpr float silent = 1e-4f; // -80 dBFS. The stretcher may leave a trace of one side in the other.
using Channel = std::vector<float>;

// The model marks the beats of the songs below up to 30 ms after they sound. A wrong beat would be 200 ms away or more.
constexpr double markMs = 40;

// Below 100 BPM there is no hat between beats, because the model takes it for a beat and reads twice the tempo.
Channel drums(int sampleRate, double seconds, double bpm)
{
    using enum DrumHit;
    constexpr std::array bar{Downbeat, Snare, Kick, Snare};
    Channel mono(static_cast<std::size_t>(std::lround(seconds * sampleRate)));
    for (std::size_t i = 0; setDrumHit(mono, sampleRate, songStart + static_cast<double>(i) * 60 / bpm, bar[i % 4]);
         ++i)
        if (bpm > 100)
            setDrumHit(mono, sampleRate, songStart + (static_cast<double>(i) + 0.5) * 60 / bpm, Hat);
    return mono;
}

// A new chord on each bar. Without it, the model hears bars of two beats at 70 BPM.
void addChords(Channel &mono, int sampleRate, double bpm)
{
    constexpr std::array roots{220.0, 174.61, 261.63, 196.0};
    const double bar = 240 / bpm;
    for (auto i = static_cast<std::size_t>(songStart * sampleRate); i < mono.size(); ++i)
    {
        const double seconds = static_cast<double>(i) / sampleRate - songStart;
        const double into = std::fmod(seconds, bar);
        const double root = roots[static_cast<std::size_t>(seconds / bar) % roots.size()];
        double chord = 0;
        for (const double ratio : {1.0, 1.25, 1.5})
            chord += std::sin(2 * std::numbers::pi * root * ratio * into);
        mono[i] += static_cast<float>(0.08 * chord * std::min(1.0, into / 0.005) * std::exp(-0.5 * into));
    }
}

// Louder than full scale, so that a program that ignores the peak would clip.
void writeOnOneSide(const fs::path &path, int sampleRate, const Channel &mono, std::size_t side)
{
    std::vector<float> stereo(2 * mono.size());
    for (std::size_t i = 0; i < mono.size(); ++i)
        stereo[2 * i + side] = 1.3f * mono[i];
    writePcmWavFile(path, sampleRate, 2, stereo, true);
}

// The strongest rise in level around center: 3 ms of sound against the 3 ms before them. It looks a little past half a
// beat to each side. Any less and a song half a beat off would pass, because its hats would fall on the beat.
double onset(const Channel &sound, double center, double beat)
{
    constexpr std::ptrdiff_t window = 3 * rate / 1000;
    const auto energy = [&](std::ptrdiff_t i) {
        const double value = sound[static_cast<std::size_t>(i)];
        return value * value;
    };
    const auto first = std::max(window, static_cast<std::ptrdiff_t>(center - 0.55 * beat));
    const auto last = std::min(std::ssize(sound) - window, static_cast<std::ptrdiff_t>(center + 0.55 * beat));
    double before = 0, after = 0;
    for (auto i = first - window; i < first; ++i)
    {
        before += energy(i);
        after += energy(i + window);
    }
    double best = 0, bestRise = 0;
    for (auto at = first; at < last; ++at)
    {
        if (after - before > bestRise)
        {
            bestRise = after - before;
            best = static_cast<double>(at);
        }
        before += energy(at) - energy(at - window);
        after += energy(at + window) - energy(at);
    }
    REQUIRE(bestRise > 1e-9);
    return best;
}

// Worst distance between the beats of both sides that sound together. The first beat is left out, because the second
// song is still silent there.
double worstPairMs(const Channel &left, const Channel &right, double start, double beat, int beats, double reachBeat)
{
    double worst = 0;
    for (int i = 1; i < beats; ++i)
    {
        const double center = start + i * beat;
        worst = std::max(worst, std::abs(onset(left, center, reachBeat) - onset(right, center, reachBeat)));
    }
    return worst * 1000 / rate;
}

float peak(const Channel &sound, std::int64_t from, std::int64_t to)
{
    float highest = 0;
    for (auto i = std::max<std::int64_t>(from, 0); i < std::min<std::int64_t>(to, std::ssize(sound)); ++i)
        highest = std::max(highest, std::abs(sound[static_cast<std::size_t>(i)]));
    return highest;
}

// Distance from a position in a generated song to the start of its closest bar.
double offBarMs(std::int64_t sample, double bpm)
{
    const double bar = 240 / bpm;
    const double bars = (static_cast<double>(sample) / rate - songStart) / bar;
    return std::abs(bars - std::round(bars)) * bar * 1000;
}

struct Splice
{
    ScopedTempDir temp{"splice"};
    probe::SpliceReport report;
    probe::SpliceOptions options;
    Channel left, right;

    Splice(const Channel &first, const Channel &second, int beats = 16, bool clicks = false)
    {
        options.first = temp.path() / "first.wav";
        options.second = temp.path() / "second.wav";
        options.output = temp.path() / "output.wav";
        options.workFolder = temp.path() / "work";
        options.transition.beats = beats;
        options.clicks = clicks;
        fs::create_directory(options.workFolder);
        // The first song comes at another rate, as most music does.
        writeOnOneSide(options.first, 44100, first, 0);
        writeOnOneSide(options.second, rate, second, 1);
        report = probe::spliceSongs(options);
        CHECK(fs::is_empty(options.workFolder));
        REQUIRE(report.written == fs::exists(options.output));
        if (!report.written)
            return;
        const auto wav = readWavWithJuce(options.output);
        REQUIRE(wav.ok);
        REQUIRE(wav.channels == 2);
        REQUIRE(wav.sampleRate == rate);
        for (std::size_t i = 0; i < wav.interleaved.size(); i += 2)
        {
            left.push_back(wav.interleaved[i]);
            right.push_back(wav.interleaved[i + 1]);
        }
    }

    bool says(const std::string &words) const
    {
        return report.text.find(words) != std::string::npos;
    }

    // The time that follows these words, such as 1:07,3, in samples.
    std::int64_t timeAfter(const std::string &words) const
    {
        const auto at = report.text.find(words);
        REQUIRE(at != std::string::npos);
        int minutes = 0, seconds = 0, tenths = 0;
        REQUIRE(std::sscanf(report.text.c_str() + at + words.size(), "%d:%2d,%1d", &minutes, &seconds, &tenths) == 3);
        return (minutes * 600 + seconds * 10 + tenths) * std::int64_t{rate / 10};
    }

    // The plan of the kind that the test expects, when there is a WAV.
    template <class Kind> Kind plan() const
    {
        INFO(report.text);
        REQUIRE(report.written);
        REQUIRE(std::holds_alternative<Kind>(report.plan.value()));
        return std::get<Kind>(*report.plan);
    }
};
} // namespace

TEST_CASE("The meter of these tests finds an error of 20 ms, even in a stretched song", "[meter]")
{
    // Does not use the program: puts the second song in place by hand, from the exact tempos.
    const ScopedTempDir temp("splice_meter");
    writePcmWavFile(temp.path() / "in.wav", rate, 1, drums(rate, 12, 128.7), true);
    const double speed = media::speedRatioForBpm(128.7, 124);
    REQUIRE(media::stretchWav({temp.path() / "in.wav", temp.path() / "out.wav", speed, rate, {}, {}}).ok());
    const auto left = drums(rate, 12, 124);
    const auto stretched = readWavWithJuce(temp.path() / "out.wav").interleaved;
    const double beat = 60.0 * rate / 124;
    const auto measure = [&](double errorMs) {
        // The songs start 0.25 s in, but the second one is stretched from its first sample.
        const auto shift = std::lround(rate * (songStart - songStart / speed + errorMs / 1000));
        Channel right(left.size());
        for (auto i = std::max(0L, -shift); i < std::ssize(stretched) && i + shift < std::ssize(right); ++i)
            right[static_cast<std::size_t>(i + shift)] = stretched[static_cast<std::size_t>(i)];
        return worstPairMs(left, right, songStart * rate, beat, 16, beat);
    };
    CHECK(measure(0) < 3);
    CHECK(std::abs(measure(20) - 20) < 3);
    CHECK(measure(1000 * beat / rate / 2) > 100);
}

TEST_CASE("Songs at 124 and 128.7 BPM come out joined on the beat", "[joined]")
{
    const Splice splice(drums(44100, 30, 124), drums(rate, 30, 128.7));
    INFO(splice.report.text);
    const auto plan = splice.plan<mix::AlignedTransition>();
    const double beat = 60.0 * rate / 124;
    const auto start = splice.report.secondStart;
    CHECK(splice.report.fadeOutStart == start);
    const auto end = start + std::llround(16 * beat);
    const auto length = std::ssize(splice.left);

    // The transition starts on a bar of both songs. The tests of mix/ check that it is the start of a block.
    CHECK(offBarMs(plan.outgoingStart, 124) < markMs);
    CHECK(offBarMs(plan.incomingStart, 128.7) < markMs);
    CHECK(worstPairMs(splice.left, splice.right, static_cast<double>(start), beat, 16, beat) < 10);

    // One song alone, both, and then the other alone, with at least 10 s on each side. 20 ms cover the rounding of
    // the 20 ms steps along the 16 beats.
    constexpr auto slack = rate / 50;
    REQUIRE(start > 10 * rate);
    REQUIRE(length - end > 10 * rate);
    CHECK(peak(splice.right, 0, start - slack) == 0);
    CHECK(peak(splice.left, 0, start) > 0.3f);
    CHECK(peak(splice.left, end + slack, length) < silent);
    CHECK(peak(splice.right, end, length) > 0.3f);
    // A crossfade: halfway through, the first song is at half the level of the same hit three bars earlier.
    const auto middle = start + std::llround(8 * beat);
    const auto bar = std::llround(4 * beat);
    const auto hit = [&](std::int64_t at) { return peak(splice.left, at - slack, at + slack); };
    CHECK(std::abs(hit(middle) / hit(start - bar) - 0.5f) < 0.05f);
    CHECK(peak(splice.right, start + slack, start + bar) < peak(splice.right, middle, middle + bar));

    CHECK(peak(splice.left, 0, length) <= 1);
    CHECK(peak(splice.right, 0, length) <= 1);

    CHECK(splice.says("124,0 BPM"));
    CHECK(splice.says("128,"));
    CHECK(splice.says("% mais devagar"));
    CHECK(std::abs(splice.timeAfter("começa em ") - start) <= rate / 10);
    CHECK(std::abs(splice.timeAfter("termina em ") - end) <= rate / 10);
    CHECK(splice.says(" ms"));
    CHECK(splice.says(" dB") == (splice.report.loweredDb > 0));
}

TEST_CASE("Songs at 70 and 140 BPM are joined at almost the same speed", "[double]")
{
    auto slow = drums(44100, 34, 70);
    addChords(slow, 44100, 70);
    const Splice splice(slow, drums(rate, 30, 140));
    INFO(splice.report.text);
    const auto plan = splice.plan<mix::AlignedTransition>();
    CHECK(std::abs(plan.incomingSpeed - 1) < 0.01);
    CHECK(offBarMs(plan.outgoingStart, 70) < markMs);
    CHECK(offBarMs(plan.incomingStart, 140) < markMs);
    // The case is only worth something while the model reads one tempo as half the other.
    CHECK(std::abs(plan.outgoingBpm - 70) < 1);
    CHECK(std::abs(plan.incomingBpm - 140) < 1);
    // Every beat of the slow song needs a beat of the fast one right there, and not half a beat away.
    const double fastBeat = 60.0 * rate / 140;
    const auto start = static_cast<double>(splice.report.secondStart);
    CHECK(worstPairMs(splice.left, splice.right, start, 2 * fastBeat, 16, fastBeat) < 10);
}

TEST_CASE("The transition can be shorter and each beat of the first song can have a click", "[clicks]")
{
    const Splice splice(drums(44100, 22, 124), drums(rate, 15, 128.7), 8, true);
    INFO(splice.report.text);
    const auto plan = splice.plan<mix::AlignedTransition>();
    CHECK(plan.beats == 8);
    const double beat = 60.0 * rate / 124;
    const auto start = static_cast<double>(splice.report.secondStart);
    const auto end = static_cast<std::int64_t>(start + 8 * beat);
    CHECK(peak(splice.left, end + rate / 50, std::ssize(splice.left)) < silent);
    CHECK(peak(splice.left, end - std::llround(2 * beat), end) > 0);
    // Before the transition, only the click can sound on the right. The beats of the first song are where it was
    // written.
    const double entry = plan.entrySample / rate;
    const auto entryBeat = std::lround((entry - songStart) * 124 / 60);
    for (int i = 1; i <= 16; ++i)
    {
        CAPTURE(i);
        const double beatAt = start + (songStart + static_cast<double>(entryBeat - i) * 60 / 124 - entry) * rate;
        CHECK(std::abs(onset(splice.right, beatAt, beat) - beatAt) < markMs / 1000 * rate);
    }
}

TEST_CASE("Songs at 90 and 128 BPM fade one after the other and never sound together", "[fades]")
{
    const Splice splice(drums(44100, 30, 90), drums(rate, 20, 128));
    INFO(splice.report.text);
    const auto plan = splice.plan<mix::FadeTransition>();
    CHECK(offBarMs(std::llround(plan.outgoingEnd), 90) < markMs);
    CHECK(offBarMs(plan.incomingStart, 128) < markMs);

    const double beatA = 60.0 * rate / 90, beatB = 60.0 * rate / 128, late = markMs / 1000 * rate;
    const auto change = splice.report.secondStart;
    const auto length = std::ssize(splice.left);
    CHECK(std::abs(static_cast<double>(change - splice.report.fadeOutStart) - 8 * beatA) < late);
    REQUIRE(change > 10 * rate);
    REQUIRE(length - change > 10 * rate);
    // One sample is enough to hear a click, so silence here is exact.
    CHECK(peak(splice.right, 0, change) == 0);
    CHECK(peak(splice.left, change, length) == 0);

    // The first song reaches the change on the beat, and the second goes on from there at its original speed.
    const auto at = static_cast<double>(change);
    for (int i = 1; i <= 16; ++i)
    {
        CAPTURE(i);
        CHECK(std::abs(onset(splice.left, at - i * beatA, beatA) - (at - i * beatA)) < late);
        CHECK(std::abs(onset(splice.right, at + i * beatB, beatB) - (at + i * beatB)) < late);
    }
    const auto drift = onset(splice.right, at + 20 * beatB, beatB) - onset(splice.right, at + 4 * beatB, beatB);
    CHECK(std::abs(drift - 16 * beatB) < 0.002 * rate);

    // The same hit, halfway through each fade and out of it.
    const auto hit = [](const Channel &sound, double center) {
        return peak(sound, std::llround(center - 0.05 * rate), std::llround(center + 0.05 * rate));
    };
    CHECK(std::abs(hit(splice.left, at - 4 * beatA) / hit(splice.left, at - 12 * beatA) - 0.5f) < 0.05f);
    CHECK(std::abs(hit(splice.right, at + 2 * beatB) / hit(splice.right, at + 6 * beatB) - 0.5f) < 0.05f);

    CHECK(peak(splice.left, 0, length) <= 1);
    CHECK(peak(splice.right, 0, length) <= 1);
    CHECK(splice.says("90,0 BPM"));
    CHECK(splice.says("6%"));
    CHECK(splice.says("não tocam juntas"));
    CHECK(std::abs(splice.timeAfter("começa em ") - splice.report.fadeOutStart) <= rate / 10);
    CHECK(std::abs(splice.timeAfter("termina em ") - std::llround(at + 4 * beatB)) <= rate / 10);
}

TEST_CASE("A song without a clear beat leaves no WAV and a reason that anyone can read", "[refused]")
{
    Channel pad(12 * rate);
    addPad(pad, rate);
    const Splice splice(drums(44100, 12, 124), pad);
    CHECK_FALSE(splice.report.written);
    CHECK(std::holds_alternative<mix::Refusal>(splice.report.plan.value()));
    CHECK(splice.says("segunda música"));
    CHECK(splice.says("batida"));
}

TEST_CASE("The program never replaces a file and says when it cannot read a song", "[files]")
{
    const ScopedTempDir temp("splice_files");
    const auto song = temp.path() / "song.wav", taken = temp.path() / "taken.wav";
    writeOnOneSide(song, rate, drums(rate, 3, 120), 0);
    fs::copy_file(song, taken);
    const auto size = fs::file_size(taken);
    probe::SpliceOptions options{song, song, taken};
    options.workFolder = temp.path() / "work";
    fs::create_directory(options.workFolder);
    const auto existing = probe::spliceSongs(options);
    CHECK_FALSE(existing.written);
    CHECK(existing.text.find("já existe") != std::string::npos);
    CHECK(fs::file_size(taken) == size);

    options.second = temp.path() / "missing.wav";
    options.output = temp.path() / "output.wav";
    const auto missing = probe::spliceSongs(options);
    CHECK_FALSE(missing.written);
    CHECK(missing.text.find("segunda música") != std::string::npos);
    CHECK(missing.text.find("missing") == std::string::npos);
    CHECK_FALSE(fs::exists(options.output));
    CHECK(fs::is_empty(options.workFolder));
}
