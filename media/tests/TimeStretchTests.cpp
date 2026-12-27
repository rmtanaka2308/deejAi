#include "PlatformFile.h"
#include "StretchCache.h"
#include "TestFixtures.h"
#include "TimeStretchInternal.h"
#include "WavWriter.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <psapi.h>
#else
#include <unistd.h>
#endif

namespace
{
using namespace deejai::media;
using namespace deejai::media::test;
using Clock = std::chrono::steady_clock;
constexpr double tau = 2 * std::numbers::pi;

// Debug runs shorter songs, because the meters are slow there and CI runs every test in Debug on two systems.
#if defined(NDEBUG)
constexpr bool fullLength = true;
#else
constexpr bool fullLength = false;
#endif

// Uses the importer's own writer, so the fixtures have the format of a real imported song. It streams because the
// memory test cannot hold a whole song. fill receives up to one second of interleaved audio at a time.
void writeSong(const std::filesystem::path &path, int rate, int channels, std::int64_t frames,
               const std::function<void(std::int64_t first, std::vector<float> &block)> &fill,
               std::uint64_t rf64Threshold = 0xFFFFFFFFULL)
{
    detail::WavWriter writer;
    std::string error;
    bool usedRf64 = false;
    bool ok = writer.open(path, rate, channels, rf64Threshold, {}, error);
    std::vector<float> block;
    for (std::int64_t first = 0; ok && first < frames; first += rate)
    {
        const auto count = static_cast<std::size_t>(std::min<std::int64_t>(rate, frames - first));
        block.assign(count * static_cast<std::size_t>(channels), 0.0f);
        fill(first, block);
        ok = writer.writeInterleavedFrames(block.data(), count, error);
    }
    if (!ok || !writer.finalize(usedRf64, error) || writer.publishNoOverwrite(path, error) != detail::PublishStatus::Ok)
        throw std::runtime_error("writeSong: " + error);
}

void writeSamples(const std::filesystem::path &path, int rate, int channels, const std::vector<float> &samples,
                  std::uint64_t rf64Threshold = 0xFFFFFFFFULL)
{
    writeSong(
        path, rate, channels, static_cast<std::int64_t>(samples.size()) / channels,
        [&](std::int64_t first, std::vector<float> &block) {
            std::copy_n(samples.begin() + first * channels, block.size(), block.begin());
        },
        rf64Threshold);
}

// Quiet noise with a 12 ms burst per beat: 2 kHz on the beat (left) and 4 kHz between beats (right). Everything
// stops for a while in the middle, because songs have breaks and the stretcher treats pure silence differently.
struct BeatSong
{
    int rate = 48000;
    double bpm = 120;
    double seconds = 240;
    double breakStart = 100;
    double breakEnd = 110;

    std::int64_t frames() const
    {
        return std::llround(seconds * rate);
    }

    double beatFrame(int beat, int channel) const
    {
        return (beat + 0.5 * channel) * 60.0 / bpm * rate;
    }

    static double burstHz(int channel)
    {
        return channel == 0 ? 2000.0 : 4000.0;
    }

    bool inBreak(double frame) const
    {
        return frame >= breakStart * rate && frame < breakEnd * rate;
    }

    std::vector<float> render() const
    {
        std::vector<float> samples(static_cast<std::size_t>(frames()) * 2);
        std::uint32_t noise = 0xDEEA1069u;
        for (std::size_t i = 0; i < samples.size(); ++i)
        {
            noise = noise * 1664525u + 1013904223u;
            if (!inBreak(static_cast<double>(i / 2)))
                samples[i] = 1e-5f * (static_cast<float>(noise >> 16U) / 32768.0f - 1.0f);
        }
        for (int channel = 0; channel < 2; ++channel)
        {
            for (int beat = 0; beatFrame(beat, channel) < static_cast<double>(frames()); ++beat)
            {
                const double start = beatFrame(beat, channel);
                if (inBreak(start))
                    continue;
                const auto end = std::min(static_cast<double>(frames()), start + 0.012 * rate);
                for (auto frame = static_cast<std::int64_t>(std::ceil(start)); static_cast<double>(frame) < end;
                     ++frame)
                {
                    const double t = (static_cast<double>(frame) - start) / rate;
                    const double envelope = std::min(1.0, t / 0.0005) * std::exp(-std::max(0.0, t - 0.0005) / 0.0025);
                    samples[static_cast<std::size_t>(frame * 2 + channel)] +=
                        static_cast<float>(0.45 * envelope * std::sin(tau * burstHz(channel) * t));
                }
            }
        }
        return samples;
    }
};

struct Onset
{
    double frame = 0; // where the burst rises through half its peak
    double peak = 0;
};

// Level of one frequency over a sliding 0.5 ms window, the same meter as the F1-14 report.
Onset findOnset(const std::vector<float> &stereo, int channel, double expected, double hz, int rate)
{
    const int window = rate / 2000;
    const auto total = static_cast<std::int64_t>(stereo.size() / 2);
    const auto first = std::llround(expected - 0.03 * rate);
    const int length = static_cast<int>(0.06 * rate);
    std::vector<double> level(static_cast<std::size_t>(length));
    std::vector<std::array<double, 2>> products(static_cast<std::size_t>(length));
    double inPhase = 0;
    double quadrature = 0;
    for (int k = 0; k < length; ++k)
    {
        const auto frame = first + k;
        const double x = frame >= 0 && frame < total ? stereo[static_cast<std::size_t>(frame * 2 + channel)] : 0.0;
        auto &product = products[static_cast<std::size_t>(k)];
        product = {x * std::cos(tau * hz * k / rate), x * std::sin(tau * hz * k / rate)};
        inPhase += product[0];
        quadrature += product[1];
        if (k >= window)
        {
            inPhase -= products[static_cast<std::size_t>(k - window)][0];
            quadrature -= products[static_cast<std::size_t>(k - window)][1];
        }
        level[static_cast<std::size_t>(std::max(0, k - window / 2))] = 2.0 / window * std::hypot(inPhase, quadrature);
    }
    const auto top = std::max_element(level.begin(), level.end());
    auto at = static_cast<std::size_t>(top - level.begin());
    while (at > 0 && level[at] > 0.5 * *top)
        --at;
    const double rise = level[at + 1] - level[at];
    const double fraction = rise > 0 ? (0.5 * *top - level[at]) / rise : 0.0;
    return {static_cast<double>(first) + static_cast<double>(at) + fraction, *top};
}

// Equal temperament: twelve semitones double the frequency.
double pitchFactor(int semitones)
{
    return std::exp2(semitones / 12.0);
}

struct BeatReport
{
    int expected = 0;
    int missed = 0;
    double worstMs = 0;
    double driftMs = 0; // mean error of the last quarter of the song minus the first quarter
};

BeatReport measureBeats(const BeatSong &song, const std::vector<float> &source, const std::vector<float> &stretched,
                        double ratio, int semitones = 0)
{
    BeatReport report;
    std::array<double, 2> sum{};
    std::array<int, 2> count{};
    for (int channel = 0; channel < 2; ++channel)
    {
        const double hz = BeatSong::burstHz(channel);
        for (int beat = 0; song.beatFrame(beat, channel) < static_cast<double>(song.frames()); ++beat)
        {
            const double start = song.beatFrame(beat, channel);
            if (song.inBreak(start))
                continue;
            ++report.expected;
            // The burst takes a moment to rise. Measuring it in the source too cancels that delay.
            const auto original = findOnset(source, channel, start, hz, song.rate);
            const auto moved = findOnset(stretched, channel, start / ratio, hz * pitchFactor(semitones), song.rate);
            if (moved.peak < 0.25 * original.peak)
            {
                ++report.missed;
                continue;
            }
            const double errorMs = ((moved.frame - start / ratio) - (original.frame - start)) * 1000.0 / song.rate;
            report.worstMs = std::max(report.worstMs, std::abs(errorMs));
            const double position = start / static_cast<double>(song.frames());
            if (position < 0.25 || position >= 0.75)
            {
                const std::size_t part = position < 0.25 ? 0 : 1;
                sum[part] += errorMs;
                ++count[part];
            }
        }
    }
    if (count[0] > 0 && count[1] > 0)
        report.driftMs = sum[1] / count[1] - sum[0] / count[0];
    return report;
}

// A steady tone with a period of exactly 4 * quarter frames. A frame and the one a quarter period earlier give its
// level at that instant, and three neighbours of a clean sine always cancel out, so what is left is a click.
struct Tone
{
    int rate = 48000;
    int quarter = 30;

    double hz() const
    {
        return rate / (4.0 * quarter);
    }

    float at(std::int64_t frame) const
    {
        return static_cast<float>(0.5 * std::sin(tau * static_cast<double>(frame % (4 * quarter)) / (4.0 * quarter)));
    }
};

struct ToneReport
{
    double lowest = std::numeric_limits<double>::max(); // level relative to the source
    double highest = 0;
    double click = 0;
};

ToneReport measureTone(const std::vector<float> &samples, int channels, int channel, const Tone &tone,
                       std::int64_t first, std::int64_t last)
{
    ToneReport report;
    const auto at = [&](std::int64_t frame) {
        return 2.0 * static_cast<double>(samples[static_cast<std::size_t>(frame * channels + channel)]);
    };
    const double twoCos = 2 * std::cos(tau / (4.0 * tone.quarter));
    for (auto frame = first + tone.quarter; frame + 1 < last; ++frame)
    {
        const double level = std::hypot(at(frame), at(frame - tone.quarter));
        report.lowest = std::min(report.lowest, level);
        report.highest = std::max(report.highest, level);
        report.click = std::max(report.click, std::abs(at(frame + 1) - twoCos * at(frame) + at(frame - 1)));
    }
    return report;
}

std::vector<char> readBytes(const std::filesystem::path &path)
{
    std::ifstream in(detail::toNativeLongPath(path), std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::ptrdiff_t entriesIn(const std::filesystem::path &directory)
{
    return std::distance(std::filesystem::directory_iterator(directory), std::filesystem::directory_iterator());
}

// Memory in use now. The peak since the process started would also count the fixtures.
std::int64_t residentBytes()
{
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS counters{};
    ::GetProcessMemoryInfo(::GetCurrentProcess(), &counters, sizeof(counters));
    return static_cast<std::int64_t>(counters.WorkingSetSize);
#else
    std::ifstream in("/proc/self/statm");
    std::int64_t pages = 0;
    std::int64_t resident = 0;
    in >> pages >> resident;
    return resident * ::sysconf(_SC_PAGESIZE);
#endif
}

// Minutes of stereo written as a stream, so that the file itself never counts in the memory measured.
void writeLongTone(const std::filesystem::path &path, int minutes)
{
    const Tone tone;
    writeSong(path, 48000, 2, std::int64_t{minutes} * 60 * 48000, [&](std::int64_t first, std::vector<float> &block) {
        for (std::size_t i = 0; i < block.size(); ++i)
            block[i] = tone.at(first + static_cast<std::int64_t>(i / 2));
    });
}

StretchOptions stretchOptions(const std::filesystem::path &source, const std::filesystem::path &output, double ratio,
                              int rate = 48000, int semitones = 0)
{
    StretchOptions options;
    options.sourcePath = source;
    options.outputPath = output;
    options.speedRatio = ratio;
    options.projectSampleRate = rate;
    options.pitchSemitones = semitones;
    return options;
}
} // namespace

TEST_CASE("The stretch meters catch planted defects", "[stretch]")
{
    BeatSong song;
    song.seconds = 20;
    song.breakStart = 8;
    song.breakEnd = 10;
    const auto source = song.render();
    const auto clean = measureBeats(song, source, source, 1.0);
    CHECK(clean.expected == 72);
    CHECK(clean.missed == 0);
    CHECK(clean.worstMs == 0);

    auto late = source;
    late.insert(late.begin(), 2 * 60, 0.0f); // 1.25 ms
    CHECK(measureBeats(song, source, late, 1.0).worstMs > 1.2);

    auto dropped = source;
    std::fill_n(dropped.begin() + 2 * 24000, 2 * 1000, 0.0f);
    CHECK(measureBeats(song, source, dropped, 1.0).missed == 1);

    // A speed 0.01% off is only 2 ms late after 20 s.
    CHECK(std::abs(measureBeats(song, source, source, 1.0001).driftMs) > 1.0);

    const Tone tone;
    std::vector<float> steady(48000);
    for (std::size_t i = 0; i < steady.size(); ++i)
        steady[i] = tone.at(static_cast<std::int64_t>(i));
    const auto good = measureTone(steady, 1, 0, tone, 0, 48000);
    CHECK(good.lowest > 0.999);
    CHECK(good.click < 0.0001);

    auto gap = steady;
    std::fill_n(gap.begin() + 24000, 48, 0.0f); // 1 ms
    CHECK(measureTone(gap, 1, 0, tone, 0, 48000).lowest < 0.1);
    auto jump = steady;
    jump.erase(jump.begin() + 24000, jump.begin() + 24003);
    CHECK(measureTone(jump, 1, 0, tone, 0, 47997).click > 0.05);
}

TEST_CASE("Every beat of a song lands within 1 ms from start to end", "[stretch]")
{
    struct Tempo
    {
        double from;
        double to;
    };
    const auto tempo = GENERATE(Tempo{120, 128}, Tempo{128, 120}, Tempo{120, 127.3});
    const auto rate = GENERATE(44100, 48000);
    CAPTURE(tempo.from, tempo.to, rate);

    BeatSong song;
    song.rate = rate;
    song.bpm = tempo.from;
    // A broken ratio is the one that can drift, so it always gets the whole 4 minutes, in Debug at one rate only.
    if (!fullLength && (tempo.to != 127.3 || rate != 44100))
    {
        song.seconds = 60;
        song.breakStart = 25;
        song.breakEnd = 35;
    }
    const auto source = song.render();
    ScopedTempDir tmp("stretch_beats");
    writeSamples(tmp.path() / "in.wav", rate, 2, source);

    const double ratio = speedRatioForBpm(tempo.from, tempo.to);
    const auto result = stretchWav(stretchOptions(tmp.path() / "in.wav", tmp.path() / "out.wav", ratio, rate));
    REQUIRE(result.ok());
    const auto expectedFrames = std::llround(static_cast<double>(song.frames()) * tempo.from / tempo.to);
    CHECK(result.info->sampleRate == rate);
    CHECK(result.info->channels == 2);
    CHECK(result.info->sourceSamples == song.frames());
    CHECK(result.info->durationSamples == expectedFrames);

    const auto wav = readWavWithJuce(tmp.path() / "out.wav");
    REQUIRE(wav.ok);
    CHECK(wav.sampleRate == rate);
    CHECK(wav.isFloat);
    REQUIRE(wav.numFrames == expectedFrames);

    const auto beats = measureBeats(song, source, wav.interleaved, ratio);
    CAPTURE(beats.expected, beats.worstMs, beats.driftMs);
    CHECK(beats.missed == 0);
    CHECK(beats.worstMs < 1.0);
    // Rounding once per block without carrying the remainder would add up to tens of milliseconds here.
    CHECK(std::abs(beats.driftMs) < 0.1);
}

TEST_CASE("Pitch and level survive without gaps or clicks from the first to the last sample", "[stretch]")
{
    const auto rate = GENERATE(44100, 48000);
    const auto ratio = GENERATE(128.0 / 120.0, 120.0 / 128.0, 127.3 / 120.0, kMinSpeedRatio, kMaxSpeedRatio);
    CAPTURE(rate, ratio);
    const std::array<Tone, 2> tones{Tone{rate, rate == 48000 ? 30 : 25},  // 400 or 441 Hz, left
                                    Tone{rate, rate == 48000 ? 20 : 18}}; // 600 or 612.5 Hz, right
    const std::int64_t frames = 20 * rate;
    ScopedTempDir tmp("stretch_tone");
    writeSong(tmp.path() / "in.wav", rate, 2, frames, [&](std::int64_t first, std::vector<float> &block) {
        for (std::size_t i = 0; i < block.size(); ++i)
            block[i] = tones[i % 2].at(first + static_cast<std::int64_t>(i / 2));
    });
    REQUIRE(stretchWav(stretchOptions(tmp.path() / "in.wav", tmp.path() / "out.wav", ratio, rate)).ok());
    const auto wav = readWavWithJuce(tmp.path() / "out.wav");
    REQUIRE(wav.numFrames == std::llround(static_cast<double>(frames) / ratio));

    const std::int64_t edge = rate / 10;
    const double sineRms = 0.5 / std::numbers::sqrt2;
    for (int channel = 0; channel < 2; ++channel)
    {
        CAPTURE(channel);
        const auto &tone = tones[static_cast<std::size_t>(channel)];
        const double hz =
            estimateDominantFrequencyHz(wav.interleaved, 2, channel, rate, edge, wav.numFrames - 2 * edge);
        CHECK(std::abs(hz - tone.hz()) < 2.0);

        const auto body = measureTone(wav.interleaved, 2, channel, tone, edge, wav.numFrames - edge);
        CAPTURE(body.lowest, body.highest, body.click);
        CHECK(body.lowest > 0.9);
        CHECK(body.highest < 1.1);
        CHECK(body.click < 0.01);

        // A song that starts or ends at full volume must not be cut, fade out or gain silence. Checked every 10 ms:
        // 3 ms of silence fail at the speeds used to mix. The widest speeds blur such a hard edge more, up to 6 dB.
        const double quietest = std::abs(ratio - 1.0) < 0.1 ? 0.85 : 0.5;
        const std::int64_t window = rate / 100;
        for (std::int64_t at = 0; at < edge; at += window)
        {
            const double start = measureRmsAmplitude(wav.interleaved, 2, channel, at, window) / sineRms;
            const double end =
                measureRmsAmplitude(wav.interleaved, 2, channel, wav.numFrames - at - window, window) / sineRms;
            CAPTURE(at, start, end);
            CHECK(std::min(start, end) > quietest);
            CHECK(std::max(start, end) < 1.5);
        }
    }
}

TEST_CASE("Left and right stay independent and mono stays mono", "[stretch]")
{
    const Tone tone;
    const double ratio = 128.0 / 120.0;
    ScopedTempDir tmp("stretch_channels");
    const auto source = tmp.path() / "in.wav";
    const auto output = tmp.path() / "out.wav";
    SECTION("Stereo with one silent side")
    {
        const auto loud = GENERATE(0, 1);
        CAPTURE(loud);
        writeSong(source, 48000, 2, 5 * 48000, [&](std::int64_t first, std::vector<float> &block) {
            for (std::size_t i = 0; i < block.size() / 2; ++i)
                block[i * 2 + static_cast<std::size_t>(loud)] = tone.at(first + static_cast<std::int64_t>(i));
        });
        REQUIRE(stretchWav(stretchOptions(source, output, ratio)).ok());
        const auto wav = readWavWithJuce(output);
        REQUIRE(wav.channels == 2);
        CHECK(measureRmsAmplitude(wav.interleaved, 2, loud, 0, wav.numFrames) > 0.3);
        CHECK(measurePeakAmplitude(wav.interleaved, 2, 1 - loud, 0, wav.numFrames) < 0.0005); // -60 dB
    }
    SECTION("Mono")
    {
        writeSong(source, 48000, 1, 5 * 48000, [&](std::int64_t first, std::vector<float> &block) {
            for (std::size_t i = 0; i < block.size(); ++i)
                block[i] = tone.at(first + static_cast<std::int64_t>(i));
        });
        const auto result = stretchWav(stretchOptions(source, output, ratio));
        REQUIRE(result.ok());
        CHECK(result.info->channels == 1);
        const auto wav = readWavWithJuce(output);
        REQUIRE(wav.channels == 1);
        REQUIRE(wav.numFrames == 225000);
        CHECK(measureTone(wav.interleaved, 1, 0, tone, 4800, wav.numFrames - 4800).lowest > 0.9);
    }
}

TEST_CASE("The result does not depend on how the source is read", "[stretch]")
{
    BeatSong song;
    song.seconds = 6;
    song.breakStart = 2;
    song.breakEnd = 4;
    ScopedTempDir tmp("stretch_blocks");
    const auto source = tmp.path() / "in.wav";
    writeSamples(source, 48000, 2, song.render());
    const auto run = [&](const std::string &name, std::size_t blockFrames) {
        const auto options = stretchOptions(source, tmp.path() / name, 127.3 / 120);
        REQUIRE(detail::stretchWavWithHooks(options, {blockFrames, {}, {}}).ok());
        return readBytes(options.outputPath);
    };
    // No tolerance: the stretcher always advances in its own fixed steps, so reading in other sizes must give the
    // same bytes. So must a second run, because the result is a cache that can be deleted and made again.
    const auto reference = run("a.wav", detail::StretchHooks{}.readBlockFrames);
    const auto blockFrames =
        GENERATE(std::size_t{64}, std::size_t{997}, std::size_t{1440}, std::size_t{16384}, std::size_t{1000000});
    CAPTURE(blockFrames);
    CHECK(run("b.wav", blockFrames) == reference);
}

TEST_CASE("Length is exact for any song, however short, and an empty one is refused", "[stretch]")
{
    CHECK(speedRatioForBpm(120, 128) == 128.0 / 120.0);
    CHECK(stretchedLength(48000, 1.25) == 38400);
    CHECK(stretchedLength(1, 1.5) == 1);
    CHECK(stretchedLength(0, 1.25) == 0);

    const auto ratio = GENERATE(kMinSpeedRatio, 127.3 / 120, kMaxSpeedRatio);
    CAPTURE(ratio);
    ScopedTempDir tmp("stretch_short");
    const auto source = tmp.path() / "in.wav";
    const auto output = tmp.path() / "out.wav";
    SECTION("From one sample to a few of the stretcher's own blocks")
    {
        const auto frames = GENERATE(1, 2, 100, 2880, 5759, 5760, 7201, 20001);
        CAPTURE(frames);
        writeSamples(source, 48000, 1, generateSine(48000, 1, frames, 1000));
        const auto result = stretchWav(stretchOptions(source, output, ratio));
        REQUIRE(result.ok());
        const auto wav = readWavWithJuce(output);
        CHECK(wav.numFrames == std::max<std::int64_t>(1, std::llround(frames / ratio)));
        CHECK(result.info->durationSamples == wav.numFrames);
        CHECK(std::all_of(wav.interleaved.begin(), wav.interleaved.end(),
                          [](float sample) { return std::isfinite(sample) && std::abs(sample) < 0.75f; }));
        if (frames >= 100)
            CHECK(measureRmsAmplitude(wav.interleaved, 1, 0, 0, wav.numFrames) > 0.1);
    }
    SECTION("Empty")
    {
        writeSamples(source, 48000, 1, {});
        const auto result = stretchWav(stretchOptions(source, output, ratio));
        REQUIRE(result.error);
        CHECK(result.error->code == StretchErrorCode::CorruptedData);
        CHECK(entriesIn(tmp.path()) == 1);
    }
}

TEST_CASE("A ratio of 1 copies the samples and a ratio out of range is refused", "[stretch]")
{
    BeatSong song;
    song.seconds = 2;
    const auto samples = song.render();
    ScopedTempDir tmp("stretch_ratio");
    const auto source = tmp.path() / "in.wav";
    const auto output = tmp.path() / "out.wav";
    writeSamples(source, 48000, 2, samples);
    SECTION("Copy")
    {
        REQUIRE(stretchWav(stretchOptions(source, output, 1.0)).ok());
        CHECK(readWavWithJuce(output).interleaved == samples);
    }
    SECTION("Out of range")
    {
        const auto ratio = GENERATE(0.0, -1.0, 0.666, 1.501, 2.0, std::numeric_limits<double>::infinity(),
                                    std::numeric_limits<double>::quiet_NaN());
        CAPTURE(ratio);
        const auto result = stretchWav(stretchOptions(source, output, ratio));
        REQUIRE(result.error);
        CHECK(result.error->code == StretchErrorCode::RatioOutOfRange);
        CHECK(entriesIn(tmp.path()) == 1);
    }
}

TEST_CASE("A tone moves by the semitones asked, at any speed", "[stretchPitch]")
{
    const auto semitones = GENERATE(-2, -1, 1, 2);
    const auto ratio = GENERATE(1.0, 127.3 / 120, kMinSpeedRatio, kMaxSpeedRatio);
    constexpr int rate = 48000; // The beats below are at 44100.
    CAPTURE(semitones, ratio);
    // A bass note on the left and a voice on the right. The bass is the hard one: the stretcher's own transposition is
    // up to 1.4 Hz off, which is under 4 cents at 440 Hz and about 40 at 55 Hz.
    const std::array<double, 2> hz{55, 440};
    const std::int64_t frames = std::int64_t{6} * rate;
    ScopedTempDir tmp("stretch_pitch_tone");
    writeSong(tmp.path() / "in.wav", rate, 2, frames, [&](std::int64_t first, std::vector<float> &block) {
        for (std::size_t i = 0; i < block.size(); ++i)
            block[i] = static_cast<float>(
                0.5 * std::sin(tau * hz[i % 2] * static_cast<double>(first + static_cast<std::int64_t>(i / 2)) / rate));
    });
    const auto result =
        stretchWav(stretchOptions(tmp.path() / "in.wav", tmp.path() / "out.wav", ratio, rate, semitones));
    REQUIRE(result.ok());
    const auto wav = readWavWithJuce(tmp.path() / "out.wav");
    REQUIRE(wav.numFrames == std::llround(static_cast<double>(frames) / ratio));
    CHECK(result.info->durationSamples == wav.numFrames);

    const std::int64_t edge = rate / 5;
    for (int channel = 0; channel < 2; ++channel)
    {
        const double expected = hz[static_cast<std::size_t>(channel)] * pitchFactor(semitones);
        const double measured =
            estimateDominantFrequencyHz(wav.interleaved, 2, channel, rate, edge, wav.numFrames - 2 * edge);
        const double cents = 1200 * std::log2(measured / expected);
        CAPTURE(channel, expected, measured, cents);
        // A semitone is 100 cents and trained ears start to notice about 5. Counting cycles over 3.6 s or more is
        // wrong by far less than 1, so this limit is for the stretcher and not for the meter.
        CHECK(std::abs(cents) < 2);

        // The level holds within 5% in every 100 ms, so a gap of 10 ms fails. A window holds at least 4.9 cycles, and
        // the part of a cycle left over changes its level by less than 1%.
        const std::int64_t window = rate / 10;
        double lowest = std::numeric_limits<double>::max();
        double highest = 0;
        for (std::int64_t at = edge; at + window <= wav.numFrames - edge; at += window)
        {
            const double level =
                measureRmsAmplitude(wav.interleaved, 2, channel, at, window) / (0.5 / std::numbers::sqrt2);
            lowest = std::min(lowest, level);
            highest = std::max(highest, level);
        }
        CAPTURE(lowest, highest);
        CHECK(lowest > 0.95);
        CHECK(highest < 1.05);
    }
}

TEST_CASE("Treble keeps its level when the pitch changes, and what passes the limit of the rate disappears",
          "[stretchPitch]")
{
    const auto rate = GENERATE(44100, 48000);
    const auto semitones = GENERATE(-2, 2);
    CAPTURE(rate, semitones);
    const std::int64_t frames = std::int64_t{4} * rate;
    const std::int64_t edge = rate / 5;
    ScopedTempDir tmp("stretch_pitch_treble");
    const auto transpose = [&](double hz) {
        const auto source = tmp.path() / (std::to_string(hz) + ".wav");
        const auto output = tmp.path() / (std::to_string(hz) + "_out.wav");
        writeSong(source, rate, 1, frames, [&](std::int64_t first, std::vector<float> &block) {
            for (std::size_t i = 0; i < block.size(); ++i)
                block[i] = static_cast<float>(
                    0.5 * std::sin(tau * hz * static_cast<double>(first + static_cast<std::int64_t>(i)) / rate));
        });
        REQUIRE(stretchWav(stretchOptions(source, output, 1.0, rate, semitones)).ok());
        return readWavWithJuce(output).interleaved;
    };

    // The same limits as for the bass and the voice above.
    const auto treble = transpose(12000);
    const double cents = 1200 * std::log2(estimateDominantFrequencyHz(treble, 1, 0, rate, edge, frames - 2 * edge) /
                                          (12000 * pitchFactor(semitones)));
    const double level = measureRmsAmplitude(treble, 1, 0, edge, frames - 2 * edge) / (0.5 / std::numbers::sqrt2);
    CAPTURE(cents, level);
    CHECK(std::abs(cents) < 2);
    CHECK(level > 0.95);
    CHECK(level < 1.05);

    if (semitones < 0)
        return;
    // Moved up, these tones pass half the rate, where no file can hold them. Without a filter they would fold back as
    // another note at full level, down to 19.4 kHz at a rate of 44100. The first one is 1% past the limit, where the
    // filter has only just closed. Nothing else is in the file, so the peak is all that came back: 60 dB below the
    // tone, the same limit as for the leak between left and right, is quieter than the noise of a CD player in a room.
    for (const double hz : {0.505 * rate / pitchFactor(semitones), 0.4875 * rate})
    {
        const double back = measurePeakAmplitude(transpose(hz), 1, 0, edge, frames - 2 * edge);
        CAPTURE(hz, back);
        CHECK(back < 0.0005);
    }
}

TEST_CASE("A song moved in pitch starts and ends at full volume, without a click", "[stretchPitch]")
{
    const auto semitones = GENERATE(-2, 2);
    const auto ratio = GENERATE(1.0, 127.3 / 120);
    CAPTURE(semitones, ratio);
    constexpr int rate = 48000;
    constexpr double hz = 440;
    ScopedTempDir tmp("stretch_pitch_edges");
    writeSamples(tmp.path() / "in.wav", rate, 1, generateSine(rate, 1, 3 * rate, hz));
    REQUIRE(stretchWav(stretchOptions(tmp.path() / "in.wav", tmp.path() / "out.wav", ratio, rate, semitones)).ok());
    const auto wav = readWavWithJuce(tmp.path() / "out.wav");
    REQUIRE(wav.numFrames == std::llround(3 * rate / ratio));

    const auto at = [&](std::int64_t frame) {
        return static_cast<double>(wav.interleaved[static_cast<std::size_t>(frame)]);
    };
    const double full = measureRmsAmplitude(wav.interleaved, 1, 0, rate, rate);
    const double twoCos = 2 * std::cos(tau * hz * pitchFactor(semitones) / rate);
    // The same limits as when only the speed changes: 3 ms of silence in a window of 10 ms fail.
    const std::int64_t window = rate / 100;
    for (std::int64_t from = 0; from < rate / 10; from += window)
    {
        const double start = measureRmsAmplitude(wav.interleaved, 1, 0, from, window) / full;
        const double end = measureRmsAmplitude(wav.interleaved, 1, 0, wav.numFrames - from - window, window) / full;
        CAPTURE(from, start, end);
        CHECK(std::min(start, end) > 0.85);
        CHECK(std::max(start, end) < 1.5);
    }
    // Three neighbours of a clean sine cancel out, so what is left is a click. The cut of the source itself reaches a
    // little further than the limit of 0.01 used in the middle of a song.
    double click = 0;
    for (std::int64_t frame = 1; frame + 1 < wav.numFrames; ++frame)
        click = std::max(click, std::abs(at(frame + 1) - twoCos * at(frame) + at(frame - 1)));
    CAPTURE(click);
    CHECK(click < 0.02);
}

TEST_CASE("Beats stay within 1 ms and the length is exact when the pitch changes", "[stretchPitch]")
{
    struct Case
    {
        int semitones;
        double ratio;
        int rate = 44100;
        double limitMs = 1.0;
    };
    // The last two are the worst of the whole range of speeds, where the stretcher works far from the original speed:
    // up to 1.16 ms, measured in steps of 0.01. The app mixes by itself from 0.94 to 1.06, and there 1 ms holds.
    const auto [semitones, ratio, rate, limitMs] =
        GENERATE(Case{-2, 1.0}, Case{-1, 1.0}, Case{1, 1.0}, Case{2, 1.0}, Case{-2, 127.3 / 120}, Case{-1, 127.3 / 120},
                 Case{1, 127.3 / 120}, Case{2, 127.3 / 120}, Case{-2, 1.2967, 48000, 1.25},
                 Case{2, kMinSpeedRatio, 48000, 1.25});
    CAPTURE(semitones, ratio, rate);
    BeatSong song;
    song.rate = rate;
    // The whole 4 minutes, where a drift shows, only in Release.
    if (!fullLength)
    {
        song.seconds = 40;
        song.breakStart = 15;
        song.breakEnd = 25;
    }
    const auto source = song.render();
    ScopedTempDir tmp("stretch_pitch_beats");
    writeSamples(tmp.path() / "in.wav", song.rate, 2, source);
    REQUIRE(
        stretchWav(stretchOptions(tmp.path() / "in.wav", tmp.path() / "out.wav", ratio, song.rate, semitones)).ok());
    const auto wav = readWavWithJuce(tmp.path() / "out.wav");
    REQUIRE(wav.numFrames == std::llround(static_cast<double>(song.frames()) / ratio));

    // The same limits as when only the speed changes: 1 ms is the requirement, and 0.1 ms of drift is far above the
    // noise of the meter and far below what rounding once per block would add up to.
    const auto beats = measureBeats(song, source, wav.interleaved, ratio, semitones);
    CAPTURE(beats.expected, beats.worstMs, beats.driftMs);
    CHECK(beats.missed == 0);
    CHECK(beats.worstMs < limitMs);
    CHECK(std::abs(beats.driftMs) < 0.1);
}

TEST_CASE("A pitch out of range is refused and leaves nothing behind", "[stretchPitch]")
{
    const auto semitones = GENERATE(-3, 3, std::numeric_limits<int>::min(), std::numeric_limits<int>::max());
    const auto ratio = GENERATE(1.0, 1.1);
    CAPTURE(semitones, ratio);
    ScopedTempDir tmp("stretch_pitch_range");
    const auto source = tmp.path() / "in.wav";
    writeSamples(source, 48000, 1, generateSine(48000, 1, 4800, 440));
    const auto result = stretchWav(stretchOptions(source, tmp.path() / "out.wav", ratio, 48000, semitones));
    REQUIRE(result.error);
    CHECK(result.error->code == StretchErrorCode::PitchOutOfRange);
    CHECK_FALSE(result.error->message.empty());
    CHECK(entriesIn(tmp.path()) == 1);
}

TEST_CASE("Damaged samples become silence and do not spoil the rest of the song", "[stretch]")
{
    const auto ratio = GENERATE(1.0, 127.3 / 120);
    const auto damage = GENERATE(std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                                 -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::max(), -1e10f);
    const auto length = GENERATE(1, 4800);
    CAPTURE(ratio, damage, length);
    const Tone tone;
    std::vector<float> samples(std::size_t{2} * 4 * 48000);
    for (std::size_t i = 0; i < samples.size(); ++i)
        samples[i] = tone.at(static_cast<std::int64_t>(i / 2));
    const std::int64_t first = 2 * 48000;
    for (std::int64_t frame = first; frame < first + length; ++frame)
        samples[static_cast<std::size_t>(frame * 2)] = damage; // left only

    ScopedTempDir tmp("stretch_damage");
    writeSamples(tmp.path() / "in.wav", 48000, 2, samples);
    REQUIRE(stretchWav(stretchOptions(tmp.path() / "in.wav", tmp.path() / "out.wav", ratio)).ok());
    const auto wav = readWavWithJuce(tmp.path() / "out.wav");
    REQUIRE(wav.numFrames == std::llround(4 * 48000 / ratio));
    CHECK(std::all_of(wav.interleaved.begin(), wav.interleaved.end(),
                      [](float sample) { return std::isfinite(sample) && std::abs(sample) < 0.75f; }));

    // The stretcher blends 120 ms at a time, so the damage may only touch that much on each side.
    const auto before = std::llround(static_cast<double>(first) / ratio) - 5760;
    const auto after = std::llround(static_cast<double>(first + length) / ratio) + 5760;
    for (int channel = 0; channel < 2; ++channel)
    {
        CAPTURE(channel);
        for (const auto &part : {measureTone(wav.interleaved, 2, channel, tone, 4800, before),
                                 measureTone(wav.interleaved, 2, channel, tone, after, wav.numFrames - 4800)})
        {
            CAPTURE(part.lowest, part.highest);
            CHECK(part.lowest > 0.9);
            CHECK(part.highest < 1.1);
        }
    }
}

TEST_CASE("Cancelling at any point answers quickly and leaves nothing behind", "[stretch]")
{
    const auto cancelAt = GENERATE(0.0, 0.01, 0.5, 1.0);
    const auto semitones = GENERATE(0, 2);
    const double ratio = semitones == 0 ? 128.0 / 120 : 1.0;
    CAPTURE(cancelAt, semitones);
    ScopedTempDir tmp("stretch_cancel");
    ScopedTempDir out("stretch_cancel_out");
    writeSamples(tmp.path() / "in.wav", 48000, 2, generateSine(48000, 2, 30 * 48000, 440));

    bool requested = cancelAt == 0.0;
    auto requestedAt = Clock::now();
    int progressAfterRequest = 0;
    int pollsAfterRequest = 0;
    int progressSincePoll = 0;
    double lastProgress = 0;
    double longestStep = 0;
    auto options = stretchOptions(tmp.path() / "in.wav", out.path() / "out.wav", ratio, 48000, semitones);
    options.isCancelled = [&] {
        pollsAfterRequest += requested ? 1 : 0;
        progressSincePoll = 0;
        return requested;
    };
    options.onProgress = [&](double progress) {
        progressAfterRequest += requested ? 1 : 0;
        CHECK(++progressSincePoll == 1);
        longestStep = std::max(longestStep, progress - lastProgress);
        lastProgress = progress;
        if (!requested && progress >= cancelAt)
        {
            requested = true;
            requestedAt = Clock::now();
        }
    };
    const auto result = stretchWav(options);
    const std::chrono::duration<double> elapsed = Clock::now() - requestedAt;
    CHECK(requested);
    CHECK(result.cancelled());
    // Speed is shown by the work done, because a clock fails for no reason on a busy machine: every step asks first,
    // is at most 30 ms of a song of 30 s or 28.125 s, and none runs after the first yes.
    CHECK(progressAfterRequest == 0);
    CHECK(pollsAfterRequest == 1);
    CHECK(longestStep < 0.0301 / (30 / ratio));
    CHECK(elapsed.count() < 10); // only a safety net
    CHECK(entriesIn(out.path()) == 0);
}

TEST_CASE("Copying at a ratio of 1 also asks before every 30 ms of audio", "[stretch]")
{
    const auto rate = GENERATE(8000, 44100, 192000);
    CAPTURE(rate);
    ScopedTempDir tmp("stretch_cancel_copy");
    writeSamples(tmp.path() / "in.wav", rate, 1, generateSine(rate, 1, 2 * rate, 440));
    int progressSincePoll = 0;
    double lastProgress = 0;
    double longestStep = 0;
    auto options = stretchOptions(tmp.path() / "in.wav", tmp.path() / "out.wav", 1.0, rate);
    options.isCancelled = [&] {
        progressSincePoll = 0;
        return false;
    };
    options.onProgress = [&](double progress) {
        CHECK(++progressSincePoll == 1);
        longestStep = std::max(longestStep, progress - lastProgress);
        lastProgress = progress;
    };
    REQUIRE(stretchWav(options).ok());
    CHECK(lastProgress == 1.0); // Without any progress, the longest step would say nothing.
    CHECK(longestStep < 0.0301 / 2);
}

TEST_CASE("Progress only moves forward and ends at 1", "[stretch]")
{
    ScopedTempDir tmp("stretch_progress");
    writeSamples(tmp.path() / "in.wav", 48000, 1, generateSine(48000, 1, 5 * 48000, 440));
    std::vector<double> seen;
    auto options = stretchOptions(tmp.path() / "in.wav", tmp.path() / "out.wav", 128.0 / 120);
    options.onProgress = [&](double progress) { seen.push_back(progress); };
    CHECK(stretchWav(options).ok());
    REQUIRE(seen.size() > 10);
    CHECK(std::is_sorted(seen.begin(), seen.end()));
    CHECK(seen.front() >= 0.0);
    CHECK(seen.back() == 1.0);
}

TEST_CASE("Failures say what went wrong, keep existing files and leave no leftovers", "[stretch]")
{
    using Code = StretchErrorCode;
    ScopedTempDir tmp("stretch_errors");
    ScopedTempDir out("stretch_errors_out");
    const auto source = tmp.path() / "in.wav";
    const auto output = out.path() / "out.wav";
    writeSamples(source, 48000, 1, generateSine(48000, 1, 48000, 440));
    const auto expectError = [](const StretchOptions &options, const detail::StretchHooks &hooks, Code code) {
        const auto result = detail::stretchWavWithHooks(options, hooks);
        REQUIRE(result.error);
        CHECK(result.error->code == code);
        CHECK_FALSE(result.error->message.empty());
    };

    SECTION("Writing fails at the start, in the middle, in the last samples or in the final header")
    {
        const auto bytes = GENERATE(std::uint64_t{0}, std::uint64_t{100000}, std::uint64_t{180000},
                                    std::uint64_t{180080}); // 80 bytes of header and 45000 samples
        CAPTURE(bytes);
        expectError(stretchOptions(source, output, 128.0 / 120), {4096, bytes, {}}, Code::WriteFailed);
        CHECK(entriesIn(out.path()) == 0);
    }
    SECTION("The output folder does not exist")
    {
        expectError(stretchOptions(source, out.path() / "missing" / "out.wav", 1.1), {}, Code::WriteFailed);
        CHECK(entriesIn(out.path()) == 0);
    }
    SECTION("The output already exists or appears just before publishing")
    {
        const bool before = GENERATE(true, false);
        CAPTURE(before);
        const auto create = [&] { std::ofstream(output) << "mine"; };
        if (before)
            create();
        detail::StretchHooks hooks;
        if (!before)
            hooks.beforePublish = create;
        expectError(stretchOptions(source, output, 1.1), hooks, Code::OutputAlreadyExists);
        CHECK(readBytes(output) == std::vector<char>{'m', 'i', 'n', 'e'});
        CHECK(entriesIn(out.path()) == 1);
    }
    SECTION("The output is the source itself")
    {
        const auto original = readBytes(source);
        expectError(stretchOptions(source, source, 1.1), {}, Code::OutputAlreadyExists);
        CHECK(readBytes(source) == original);
    }
    SECTION("The source cannot be used")
    {
        expectError(stretchOptions({}, output, 1.1), {}, Code::InvalidArgument);
        expectError(stretchOptions(source, output, 1.1, 0), {}, Code::InvalidArgument);
        expectError(stretchOptions(tmp.path() / "missing.wav", output, 1.1), {}, Code::FileNotFoundOrAccess);
        expectError(stretchOptions(source, output, 1.1, 44100), {}, Code::SampleRateMismatch);

        std::ofstream(tmp.path() / "text.wav") << "This is not audio, whatever the name says.";
        expectError(stretchOptions(tmp.path() / "text.wav", output, 1.1), {}, Code::UnsupportedFormat);
        writePcmWavFile(tmp.path() / "pcm16.wav", 48000, 1, generateSine(48000, 1, 4800, 440));
        expectError(stretchOptions(tmp.path() / "pcm16.wav", output, 1.1), {}, Code::UnsupportedFormat);
        CHECK(entriesIn(out.path()) == 0);
    }
    SECTION("The source was cut in the header or in the audio")
    {
        const auto size = GENERATE(30, 79, 100000);
        CAPTURE(size);
        std::filesystem::resize_file(source, static_cast<std::uintmax_t>(size));
        expectError(stretchOptions(source, output, 1.1), {}, Code::CorruptedData);
        CHECK(entriesIn(out.path()) == 0);
    }
    SECTION("The source is cut while it is being read")
    {
        auto options = stretchOptions(source, output, GENERATE(1.0, 1.1));
        CAPTURE(options.speedRatio);
        options.onProgress = [&](double) { std::filesystem::resize_file(source, 1000); };
        expectError(options, {4096, {}, {}}, Code::CorruptedData);
        CHECK(entriesIn(out.path()) == 0);
    }
#if defined(_WIN32)
    SECTION("The disk fails while the source is being read")
    {
        // A locked range opens normally and then fails to read, like a bad sector or a lost network drive.
        const auto file = ::CreateFileW(source.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        REQUIRE(file != INVALID_HANDLE_VALUE);
        CHECK(::LockFile(file, 100000, 0, 1000, 0));
        expectError(stretchOptions(source, output, 1.1), {}, Code::FileNotFoundOrAccess);
        ::CloseHandle(file);
        CHECK(entriesIn(out.path()) == 0);
    }
#endif
    SECTION("The header has more empty chunks than any real file")
    {
        const auto good = readBytes(source);
        std::vector<char> bytes(good.begin(), good.begin() + 12);
        for (int i = 0; i < 100000; ++i)
            bytes.insert(bytes.end(), {'j', 'u', 'n', 'k', 0, 0, 0, 0});
        bytes.insert(bytes.end(), good.begin() + 12, good.end());
        // The size in the header is right, so only the number of chunks explains the refusal.
        for (std::size_t i = 0; i < 4; ++i)
            bytes[4 + i] = static_cast<char>((bytes.size() - 8) >> (8 * i) & 0xFF);
        std::ofstream(source, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        expectError(stretchOptions(source, output, 1.1), {}, Code::CorruptedData);
        CHECK(entriesIn(out.path()) == 0);
    }
    SECTION("A callback throws")
    {
        auto options = stretchOptions(source, output, 1.1);
        options.onProgress = [](double progress) {
            if (progress > 0.5)
                throw std::runtime_error("stop");
        };
        CHECK_THROWS_AS(stretchWav(options), std::runtime_error);
        CHECK(entriesIn(out.path()) == 0);
    }
}

TEST_CASE("Long Unicode paths and RF64 sources work", "[stretch]")
{
    ScopedTempDir tmp("stretch_paths");
    auto directory = tmp.path();
    for (int i = 0; i < 6; ++i)
        directory /= detail::utf8ToPath("pasta_música_ação_🎵_" + std::to_string(i) + "_01234567890123456789");
    std::filesystem::create_directories(detail::toNativeLongPath(directory));
    const auto source = directory / detail::utf8ToPath("faixa_áéíóú_🎧.wav");
    const auto output = directory / detail::utf8ToPath("saída_õãê_🎹.wav");
    writeSamples(source, 48000, 1, generateSine(48000, 1, 48000, 440), 1000);
    REQUIRE(readFourCc(source) == "RF64");
    REQUIRE(stretchWav(stretchOptions(source, output, 1.25)).ok());
    CHECK(readWavWithJuce(output).numFrames == 38400);
}

namespace
{
// Stretches a song and one twice as long, and checks how much memory each takes.
void checkMemory(double ratio, int semitones)
{
    constexpr std::int64_t megabyte = 1024 * 1024;
    ScopedTempDir tmp("stretch_memory");
    const auto growth = [&](int minutes) {
        const auto source = tmp.path() / (std::to_string(minutes) + ".wav");
        const auto output = tmp.path() / (std::to_string(minutes) + "_out.wav");
        writeLongTone(source, minutes);
        const auto before = residentBytes();
        std::int64_t peak = before;
        auto options = stretchOptions(source, output, ratio, 48000, semitones);
        options.isCancelled = [&] {
            peak = std::max(peak, residentBytes());
            return false;
        };
        const auto result = stretchWav(options);
        REQUIRE(result.ok());
        CHECK(result.info->durationSamples == std::llround(minutes * 60 * 48000 / ratio));
        return peak - before;
    };
    const int minutes = fullLength ? 4 : 1;
    const auto song = growth(minutes);
    const auto twiceAsLong = growth(2 * minutes);
    CAPTURE(minutes, song / 1024, twiceAsLong / 1024);
    // Four minutes of stereo are 88 MB of samples, and F1-14 reached 561 MB with everything in memory.
    CHECK(song < 8 * megabyte);
    CHECK(twiceAsLong < song + 2 * megabyte);
}
} // namespace

TEST_CASE("Memory does not grow with the length of the song", "[stretchMemory]")
{
    constexpr std::int64_t megabyte = 1024 * 1024;
    {
        const auto before = residentBytes();
        const std::vector<char> ballast(static_cast<std::size_t>(64 * megabyte), 1);
        const auto grown = residentBytes() - before;
        REQUIRE(ballast.back() == 1);
        REQUIRE(grown > 60 * megabyte); // the meter sees real memory
    }

    checkMemory(128.0 / 120, 0);
}

TEST_CASE("Changing the pitch does not use more memory for a longer song", "[stretchPitchMemory]")
{
    checkMemory(1.0, 2);
}

TEST_CASE("Making or checking a cached file does not use more memory for a longer song", "[stretchMemory]")
{
    constexpr std::int64_t megabyte = 1024 * 1024;
    ScopedTempDir tmp("stretch_cache_memory");
    std::int64_t before = 0;
    std::int64_t peak = 0;
    StretchCacheOptions options;
    options.cacheDirectory = tmp.path() / "cache";
    options.speedRatio = 1.0; // The stretcher itself is measured above.
    options.maxCacheBytes = 1024 * megabyte;
    options.isCancelled = [&] {
        peak = std::max(peak, residentBytes());
        return false;
    };
    // One minute of stereo is 22 MB of samples.
    for (const int minutes : {1, 4})
    {
        options.sourcePath = tmp.path() / (std::to_string(minutes) + ".wav");
        writeLongTone(options.sourcePath, minutes);
        for (const bool ready : {false, true})
        {
            before = peak = residentBytes();
            const auto result = prepareStretchedWav(options);
            CAPTURE(minutes, ready, (peak - before) / 1024);
            REQUIRE(result.file);
            CHECK(result.reused == ready);
            CHECK(peak - before < 8 * megabyte);
        }
    }
}

TEST_CASE("Four minutes of audio stretch in less than 15 seconds in Release", "[stretchPerformance]")
{
    const auto semitones = GENERATE(0, 2);
    CAPTURE(semitones);
    ScopedTempDir tmp("stretch_speed");
    const auto source = tmp.path() / "in.wav";
    writeSamples(source, 48000, 2, BeatSong{}.render());
    const auto start = Clock::now();
    const auto result = stretchWav(stretchOptions(source, tmp.path() / "out.wav", 128.0 / 120, 48000, semitones));
    const std::chrono::duration<double> elapsed = Clock::now() - start;
    CAPTURE(elapsed.count());
    CHECK(result.ok());
    CHECK(elapsed.count() < 15);
}

TEST_CASE("Checking four minutes that are ready takes less than 2 seconds in Release", "[stretchPerformance]")
{
    ScopedTempDir tmp("stretch_cache_speed");
    StretchCacheOptions options;
    options.sourcePath = tmp.path() / "in.wav";
    options.cacheDirectory = tmp.path() / "cache";
    options.maxCacheBytes = std::uint64_t{1} << 30;
    writeLongTone(options.sourcePath, 4);
    // A ratio of 1 makes the largest file of the two that are read, and is quick to prepare.
    REQUIRE(prepareStretchedWav(options).file);
    for (int i = 0; i < 5; ++i)
    {
        const auto start = Clock::now();
        const auto result = prepareStretchedWav(options);
        const std::chrono::duration<double> elapsed = Clock::now() - start;
        CAPTURE(elapsed.count());
        CHECK(result.reused);
        CHECK(elapsed.count() < 2);
    }
}
