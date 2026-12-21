#include "AnalysisCache.h"
#include "AudioAnalysis.h"
#include "MediaImporter.h"
#include "PlatformFile.h"
#include "TestFixtures.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <numbers>
#include <string>
#include <thread>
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
#include <sys/resource.h>
#endif

namespace
{
using namespace deejai::media;
using namespace deejai::media::test;
namespace fs = std::filesystem;

constexpr int rate = 48000;

struct Beat
{
    double seconds;
    int position; // 0 is the first beat of a bar.
};

void addBeats(std::vector<Beat> &beats, double start, double bpm, int count, int beatsPerBar = 4, int position = 0)
{
    for (int i = 0; i < count; ++i)
        beats.push_back({start + i * 60 / bpm, (position + i) % beatsPerBar});
}

std::vector<float> drums(double seconds, const std::vector<Beat> &beats, int beatsPerBar = 4)
{
    std::vector<float> mono(static_cast<std::size_t>(std::lround(seconds * rate)));
    for (std::size_t i = 0; i < beats.size(); ++i)
    {
        const auto [time, position] = beats[i];
        const bool kick = beatsPerBar == 4 && position == 2;
        setDrumHit(mono, rate, time, position == 0 ? DrumHit::Downbeat : kick ? DrumHit::Kick : DrumHit::Snare);
        if (i + 1 < beats.size() && beats[i + 1].seconds - time < 1.2)
            setDrumHit(mono, rate, (time + beats[i + 1].seconds) / 2, DrumHit::Hat);
    }
    return mono;
}

std::vector<float> steadyDrums(double seconds, double bpm)
{
    std::vector<Beat> beats;
    addBeats(beats, 0.25, bpm, static_cast<int>((seconds - 0.35) * bpm / 60) + 1);
    return drums(seconds, beats);
}

// A sustained A minor chord that swells slowly, so nothing marks a beat.
void addPad(std::vector<float> &mono)
{
    for (std::size_t i = 0; i < mono.size(); ++i)
    {
        const double t = static_cast<double>(i) / rate;
        double x = 0;
        for (const double hz : {220.0, 261.63, 329.63})
            x += std::sin(2 * std::numbers::pi * hz * t);
        mono[i] += static_cast<float>(0.06 * x * (0.8 + 0.2 * std::sin(2 * std::numbers::pi * 0.07 * t)));
    }
}

fs::path writeFile(const fs::path &path, const std::string &bytes)
{
    std::ofstream(detail::toNativeLongPath(path), std::ios::binary) << bytes;
    return path;
}

std::string readFile(const fs::path &path)
{
    std::ifstream in(detail::toNativeLongPath(path), std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

std::vector<fs::path> filesIn(const fs::path &directory)
{
    std::error_code ec;
    std::vector<fs::path> files;
    for (const auto &entry : fs::directory_iterator(detail::toNativeLongPath(directory), ec))
        files.push_back(entry.path().filename());
    return files;
}

// One music and its cache folder. Calls with noModel can only succeed from the cache,
// which proves that the model did not run without measuring time.
struct Library
{
    ScopedTempDir temp{"analysis"};
    fs::path wav = temp.path() / "music.wav";
    fs::path cache = temp.path() / "cache" / "analise";
    fs::path noModel = temp.path() / "missing.onnx";

    explicit Library(const std::vector<float> &mono)
    {
        writePcmWavFile(wav, rate, 1, mono, true);
    }

    AnalyzeResult analyze(const fs::path &model = beatModelPath(), AnalysisControl control = {}) const
    {
        return analyzeAudio({wav, cache, model, std::move(control)});
    }

    fs::path entry() const
    {
        return cache / (referenceSha256(wav) + ".json");
    }
};

void checkError(const AnalyzeResult &result, AnalyzeErrorCode code)
{
    CHECK(result.status == AnalyzeStatus::Error);
    CHECK_FALSE(result.analysis);
    CHECK_FALSE(result.cached);
    REQUIRE(result.error);
    CHECK(result.error->code == code);
}

std::uint64_t peakMemoryBytes()
{
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS counters{};
    REQUIRE(::GetProcessMemoryInfo(::GetCurrentProcess(), &counters, sizeof(counters)));
    return counters.PeakPagefileUsage;
#else
    rusage usage = {};
    REQUIRE(::getrusage(RUSAGE_SELF, &usage) == 0);
    return static_cast<std::uint64_t>(usage.ru_maxrss) * 1024;
#endif
}
} // namespace

TEST_CASE("The full analysis of an imported WAV equals the separate analyses", "[analysis]")
{
    const ScopedTempDir temp("analysis_equal");
    // Different channels, so that dropping one would change every result.
    auto left = steadyDrums(20, 128);
    auto right = std::vector<float>(left.size());
    addPad(right);
    std::vector<float> stereo, mono;
    for (std::size_t i = 0; i < left.size(); ++i)
    {
        stereo.insert(stereo.end(), {left[i], right[i]});
        mono.push_back((left[i] + right[i]) / 2);
    }
    writePcmWavFile(temp.path() / "source.wav", rate, 2, stereo, true);
    const auto wav = temp.path() / "imported.wav";
    REQUIRE(decodeToWav({temp.path() / "source.wav", wav, rate, {}, {}}).ok());

    std::vector<double> progress;
    AnalyzeOptions options{wav, temp.path() / "cache", beatModelPath(), {}};
    options.control.onProgress = [&](double fraction) { progress.push_back(fraction); };
    const auto result = analyzeAudio(options);
    REQUIRE(result.status == AnalyzeStatus::Ok);
    CHECK_FALSE(result.error);
    CHECK(result.cached);
    REQUIRE(result.analysis);
    CHECK(result.analysis->audioSha256 == referenceSha256(wav));
    CHECK(result.analysis->sampleRate == rate);
    CHECK(result.analysis->durationSamples == 20 * rate);
    CHECK(result.analysis->beats == analyzeBeats(mono, rate, beatModelPath()));
    CHECK(result.analysis->keyEnergy == analyzeKeyEnergy(mono, rate));
    CHECK(result.analysis->keyEnergy.key);
    CHECK(result.analysis->grid ==
          buildBeatGrid(result.analysis->beats, result.analysis->keyEnergy.energy, 20 * rate, rate));

    REQUIRE(progress.size() > 2);
    CHECK(progress.front() >= 0);
    CHECK(std::ranges::is_sorted(progress));
    CHECK(progress.back() == 1);
}

TEST_CASE("Confidence separates real model output with room to spare", "[analysis]")
{
    const auto confidence = [](const std::vector<float> &mono) {
        const auto beats = analyzeBeats(mono, rate, beatModelPath());
        const auto energy = analyzeKeyEnergy(mono, rate).energy;
        const auto grid = buildBeatGrid(beats, energy, static_cast<std::int64_t>(mono.size()), rate);
        CHECK(grid.blocks8.empty() == (grid.confidence.pattern == BeatPattern::TempoChanges ||
                                       grid.confidence.pattern == BeatPattern::NoClearBeat));
        return grid.confidence;
    };

    SECTION("Regular beat")
    {
        for (const double bpm : {120.0, 128.0})
        {
            CAPTURE(bpm);
            const auto steady = confidence(steadyDrums(60, bpm));
            CHECK(steady.pattern == BeatPattern::Steady);
            CHECK(steady.steadyShare > 0.95);
        }
    }
    SECTION("Changing tempo")
    {
        std::vector<Beat> beats;
        addBeats(beats, 0.25, 110, 55);
        addBeats(beats, 30.25, 140, 69, 4, 3);
        const auto changing = confidence(drums(60, beats));
        CHECK(changing.pattern == BeatPattern::TempoChanges);
        CHECK(changing.steadyShare < 0.7);
    }
    SECTION("No marked beat")
    {
        std::vector<float> mono(60 * rate);
        addPad(mono);
        const auto none = confidence(mono);
        CHECK(none.pattern == BeatPattern::NoClearBeat);
        CHECK(none.steadyShare < 0.2);
    }
    SECTION("Music that goes on for 20 s after the last beat")
    {
        std::vector<Beat> beats;
        addBeats(beats, 0.25, 120, 80);
        auto mono = drums(60, beats);
        addPad(mono);
        const auto gap = confidence(mono);
        CHECK(gap.pattern == BeatPattern::LongGap);
        CHECK(gap.steadyShare < 0.8);
    }
    SECTION("Twenty seconds without drums in the middle")
    {
        std::vector<Beat> beats;
        addBeats(beats, 0.25, 120, 40);
        addBeats(beats, 40.25, 120, 39);
        auto mono = drums(60, beats);
        addPad(mono);
        CHECK(confidence(mono).pattern == BeatPattern::LongGap);
    }
}

TEST_CASE("Blocks land on the bar starts of the audio with and without a pickup", "[analysis]")
{
    for (const int pickup : {0, 1, 2, 3})
    {
        CAPTURE(pickup);
        std::vector<Beat> beats;
        addBeats(beats, 0.25, 120, 78, 4, (4 - pickup) % 4);
        const auto mono = drums(40, beats);
        const auto found = analyzeBeats(mono, rate, beatModelPath());
        const auto grid = buildBeatGrid(found, analyzeKeyEnergy(mono, rate).energy, 40 * rate, rate);
        CHECK(grid.beatsPerBar == 4);
        REQUIRE(grid.blocks32.size() == 2);
        for (std::size_t i = 0; i < 2; ++i)
        {
            // Same tolerance as the beat tests: one 20 ms model frame plus rounding.
            const double start = 0.25 + (pickup + 32.0 * i) / 2;
            CHECK(std::abs(static_cast<double>(grid.blocks32[i].startSample) / rate - start) <= 0.030);
            CHECK(std::abs(static_cast<double>(grid.blocks32[i].endSample) / rate - start - 16) <= 0.030);
        }
    }
}

TEST_CASE("The second analysis comes from the cache without running the model", "[analysis]")
{
    const Library library(steadyDrums(12, 120));
    checkError(library.analyze(library.noModel), AnalyzeErrorCode::ModelUnavailable);
    const auto first = library.analyze();
    REQUIRE(first.status == AnalyzeStatus::Ok);
    CHECK(first.cached);
    CHECK(filesIn(library.cache) == std::vector{library.entry().filename()});

    const auto second = library.analyze(library.noModel);
    REQUIRE(second.status == AnalyzeStatus::Ok);
    CHECK(second.cached);
    CHECK(second.analysis == first.analysis);

    SECTION("The same content in another path reuses it")
    {
        const auto copy = library.temp.path() / "copy.wav";
        fs::copy_file(library.wav, copy);
        CHECK(analyzeAudio({copy, library.cache, library.noModel, {}}).analysis == first.analysis);
    }
    SECTION("Other content in the same path is analyzed again")
    {
        const auto old = library.entry();
        writePcmWavFile(library.wav, rate, 1, steadyDrums(12, 140), true);
        checkError(library.analyze(library.noModel), AnalyzeErrorCode::ModelUnavailable);
        const auto changed = library.analyze();
        REQUIRE(changed.status == AnalyzeStatus::Ok);
        CHECK(std::abs(changed.analysis->beats.bpm - 140) < 1);
        CHECK(library.entry() != old);
    }
    SECTION("The same source imported at another rate is analyzed again")
    {
        // Positions count WAV samples, so reusing them here would shift every beat.
        const auto other = library.temp.path() / "44100.wav";
        REQUIRE(decodeToWav({library.wav, other, 44100, {}, {}}).ok());
        checkError(analyzeAudio({other, library.cache, library.noModel, {}}), AnalyzeErrorCode::ModelUnavailable);
    }
}

TEST_CASE("A damaged or outdated cache file is ignored and replaced", "[analysis]")
{
    const Library library(steadyDrums(12, 120));
    const auto reference = library.analyze();
    REQUIRE(reference.status == AnalyzeStatus::Ok);
    const auto good = readFile(library.entry());
    const auto version = detail::currentCacheVersion();
    // Guards the cases below: a file written this way is accepted when nothing is wrong with it.
    REQUIRE(good == detail::encodeAnalysis(*reference.analysis, version));

    std::string bad;
    SECTION("Empty")
    {
    }
    SECTION("Truncated")
    {
        bad = good.substr(0, good.size() / 2);
    }
    SECTION("Missing only the end")
    {
        bad = good.substr(0, good.find_last_of('}'));
    }
    SECTION("Not JSON")
    {
        bad = std::string(1000, '\0');
    }
    SECTION("JSON of something else")
    {
        bad = "{\"formatVersion\": 1}";
    }
    SECTION("One digit changed, still valid JSON and in range")
    {
        bad = good;
        const auto digit = bad.find_first_of("0123456789", bad.size() / 2);
        REQUIRE(digit != std::string::npos);
        bad[digit] = bad[digit] == '1' ? '2' : '1';
    }
    SECTION("Another format")
    {
        bad = detail::encodeAnalysis(*reference.analysis, {version.format + 1, version.algorithm});
    }
    SECTION("Another model or algorithm")
    {
        bad = detail::encodeAnalysis(*reference.analysis, {version.format, version.algorithm + "x"});
    }

    writeFile(library.entry(), bad);
    checkError(library.analyze(library.noModel), AnalyzeErrorCode::ModelUnavailable);
    const auto redone = library.analyze();
    CHECK(redone.status == AnalyzeStatus::Ok);
    CHECK(redone.cached);
    CHECK(redone.analysis == reference.analysis);
    CHECK(readFile(library.entry()) == good);
    CHECK(filesIn(library.cache).size() == 1);
}

TEST_CASE("Impossible values in a well-formed cache file are ignored", "[analysis]")
{
    const Library library(steadyDrums(12, 120));
    const auto reference = library.analyze();
    REQUIRE(reference.status == AnalyzeStatus::Ok);
    REQUIRE(reference.analysis->beats.beats.size() > 16);
    REQUIRE_FALSE(reference.analysis->grid.blocks8.empty());

    using Change = std::function<void(AudioAnalysis &)>;
    const std::array<std::pair<const char *, Change>, 18> changes{{
        {"negative tempo", [](auto &a) { a.beats.bpm = -120; }},
        {"infinite tempo", [](auto &a) { a.beats.bpm = std::numeric_limits<double>::infinity(); }},
        {"tempo that the beats deny", [](auto &a) { a.beats.bpm = 90; }},
        {"negative beat", [](auto &a) { a.beats.beats.front() = -1; }},
        {"beat past the end", [](auto &a) { a.beats.beats.back() = a.durationSamples + 1; }},
        {"beats out of order", [](auto &a) { std::swap(a.beats.beats[3], a.beats.beats[4]); }},
        {"bar start off the beats", [](auto &a) { ++a.beats.downbeats[1]; }},
        {"share above one", [](auto &a) { a.grid.confidence.steadyShare = 1.5; }},
        {"pattern that the beats deny", [](auto &a) { a.grid.confidence.pattern = BeatPattern::NoClearBeat; }},
        {"block off the beats", [](auto &a) { ++a.grid.blocks8.front().startSample; }},
        {"agreement above one", [](auto &a) { a.keyEnergy.sectionAgreement = 2; }},
        {"agreement without a key",
         [](auto &a) {
             a.keyEnergy.key.reset();
             a.keyEnergy.sectionAgreement = 1;
         }},
        {"missing energy window", [](auto &a) { a.keyEnergy.energy.pop_back(); }},
        {"energy below the floor", [](auto &a) { a.keyEnergy.energy.front().rmsDbfs = -500; }},
        {"wrong rate", [](auto &a) { a.sampleRate = 44100; }},
        {"wrong duration", [](auto &a) { --a.durationSamples; }},
        {"no duration", [](auto &a) { a.durationSamples = 0; }},
        {"hash of another music", [](auto &a) { a.audioSha256 = std::string(64, 'a'); }},
    }};
    for (const auto &[name, change] : changes)
    {
        CAPTURE(name);
        auto analysis = *reference.analysis;
        change(analysis);
        writeFile(library.entry(), detail::encodeAnalysis(analysis, detail::currentCacheVersion()));
        checkError(library.analyze(library.noModel), AnalyzeErrorCode::ModelUnavailable);
    }
    CHECK(library.analyze().analysis == reference.analysis);
    CHECK(library.analyze(library.noModel).analysis == reference.analysis);
}

TEST_CASE("Cancelling at the start, middle or end leaves no file behind", "[analysis]")
{
    // 40 s need two model windows.
    const Library library(steadyDrums(40, 120));
    int polls = 0;
    int cancelAt = 0;
    AnalysisControl control;
    control.isCancelled = [&] { return ++polls == cancelAt; };

    REQUIRE(library.analyze(beatModelPath(), control).status == AnalyzeStatus::Ok);
    const int total = polls;
    REQUIRE(total >= 4);
    // A request is honoured even when the answer is already in the cache, which stays there.
    CHECK(library.analyze(library.noModel, {{}, [] { return true; }}).status == AnalyzeStatus::Cancelled);
    CHECK(filesIn(library.cache).size() == 1);

    // The last poll happens after all the work, right before the file is published.
    for (const int poll : {1, total / 2, total - 1, total})
    {
        CAPTURE(poll, total);
        fs::remove_all(library.cache);
        polls = 0;
        cancelAt = poll;
        const auto result = library.analyze(beatModelPath(), control);
        CHECK(result.status == AnalyzeStatus::Cancelled);
        CHECK_FALSE(result.analysis);
        CHECK_FALSE(result.error);
        CHECK_FALSE(result.cached);
        CHECK(polls == poll);
        CHECK(filesIn(library.cache).empty());
    }
}

TEST_CASE("Simultaneous analyses of the same music agree and share one intact file", "[analysis]")
{
    const Library library(steadyDrums(12, 120));
    std::array<AnalyzeResult, 3> results;
    {
        std::vector<std::jthread> threads;
        for (auto &result : results)
            threads.emplace_back([&] { result = library.analyze(); });
    }
    const auto cached = library.analyze(library.noModel);
    REQUIRE(cached.status == AnalyzeStatus::Ok);
    for (const auto &result : results)
    {
        CHECK(result.status == AnalyzeStatus::Ok);
        CHECK(result.analysis == cached.analysis);
    }
    CHECK(filesIn(library.cache) == std::vector{library.entry().filename()});
}

TEST_CASE("Failing to save the cache keeps the analysis", "[analysis]")
{
    const Library library(steadyDrums(12, 120));
    SECTION("The cache folder cannot be created")
    {
        writeFile(library.cache.parent_path(), "a file where the folder should be");
    }
    SECTION("The entry cannot be replaced")
    {
        fs::create_directories(library.entry() / "occupied");
    }
    const auto result = library.analyze();
    CHECK(result.status == AnalyzeStatus::Ok);
    CHECK_FALSE(result.cached);
    CHECK_FALSE(result.error);
    REQUIRE(result.analysis);
    CHECK(std::abs(result.analysis->beats.bpm - 120) < 1);
}

TEST_CASE("Silence is a valid analysis without beat or key", "[analysis]")
{
    const Library library(std::vector<float>(10 * rate));
    for (const auto &result : {library.analyze(), library.analyze(library.noModel)})
    {
        REQUIRE(result.status == AnalyzeStatus::Ok);
        CHECK(result.analysis->beats == BeatAnalysis{});
        CHECK(result.analysis->grid == BeatGrid{});
        CHECK_FALSE(result.analysis->keyEnergy.key);
        CHECK(result.analysis->keyEnergy.energy.size() == 20);
    }
}

TEST_CASE("Accents and paths beyond 260 characters work for the WAV and the cache", "[analysis]")
{
    const ScopedTempDir temp("analysis_paths");
    auto folder = temp.path() / u8"Músicas é ação";
    for (int i = 0; i < 5; ++i)
        folder /= std::string(60, 'p');
    fs::create_directories(detail::toNativeLongPath(folder));
    const auto wav = folder / u8"canção.wav";
    writePcmWavFile(wav, rate, 1, steadyDrums(12, 120), true);
    const auto first = analyzeAudio({wav, folder / u8"análise", beatModelPath(), {}});
    REQUIRE(first.status == AnalyzeStatus::Ok);
    CHECK(first.cached);
    CHECK(analyzeAudio({wav, folder / u8"análise", temp.path() / "missing.onnx", {}}).analysis == first.analysis);
}

TEST_CASE("Unusable input is an error and never reaches the cache", "[analysis]")
{
    Library library(steadyDrums(12, 120));
    using enum AnalyzeErrorCode;
    SECTION("Empty paths")
    {
        checkError(analyzeAudio({{}, library.cache, beatModelPath(), {}}), InvalidArgument);
        checkError(analyzeAudio({library.wav, {}, beatModelPath(), {}}), InvalidArgument);
        checkError(analyzeAudio({library.wav, library.cache, {}, {}}), InvalidArgument);
    }
    SECTION("Missing WAV")
    {
        fs::remove(library.wav);
        checkError(library.analyze(), FileNotFoundOrAccess);
    }
    SECTION("Truncated WAV")
    {
        fs::resize_file(library.wav, fs::file_size(library.wav) / 2);
        checkError(library.analyze(), InvalidAudio);
    }
    SECTION("Not a WAV")
    {
        writeFile(library.wav, std::string(100, 'x'));
        checkError(library.analyze(), InvalidAudio);
    }
    SECTION("A WAV in a format that the importer never writes")
    {
        writePcmWavFile(library.wav, rate, 1, steadyDrums(12, 120), false);
        checkError(library.analyze(), InvalidAudio);
    }
    SECTION("No samples")
    {
        writePcmWavFile(library.wav, rate, 1, {}, true);
        checkError(library.analyze(), InvalidAudio);
    }
    SECTION("A sample that is not a number")
    {
        auto mono = steadyDrums(12, 120);
        mono[rate] = std::numeric_limits<float>::quiet_NaN();
        writePcmWavFile(library.wav, rate, 1, mono, true);
        checkError(library.analyze(), InvalidAudio);
    }
    SECTION("A model file that is not a model")
    {
        checkError(library.analyze(writeFile(library.temp.path() / "bad.onnx", "not a model")), ModelUnavailable);
    }
    CHECK(filesIn(library.cache).empty());
}

TEST_CASE("Four minutes from the WAV to the cache take less than 30 s without extra memory", "[analysisPerformance]")
{
    auto mono = steadyDrums(240, 120);
    addPad(mono);
    const ScopedTempDir temp("analysis_performance");
    const auto wav = temp.path() / "music.wav";
    {
        std::vector<float> stereo;
        stereo.reserve(2 * mono.size());
        for (const float sample : mono)
            stereo.insert(stereo.end(), {sample, sample});
        writePcmWavFile(wav, rate, 2, stereo, true);
    }
    const auto beats = analyzeBeats(mono, rate, beatModelPath());
    const auto keyEnergy = analyzeKeyEnergy(mono, rate);
    mono = {};
    // The process peak never goes down, so growth means that the full analysis needed more.
    const auto sequencePeak = peakMemoryBytes();

    const auto start = std::chrono::steady_clock::now();
    const auto result = analyzeAudio({wav, temp.path() / "cache", beatModelPath(), {}});
    const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;
    const auto fullPeak = peakMemoryBytes();
    REQUIRE(result.status == AnalyzeStatus::Ok);
    CHECK(result.cached);
    CHECK(result.analysis->beats == beats);
    CHECK(result.analysis->keyEnergy == keyEnergy);
    CHECK(elapsed.count() < 30);
    // Allow 32 MB for allocator fragmentation; one more mono copy of the music takes 44 MB.
    CHECK(fullPeak <= sequencePeak + (32u << 20));
    WARN("full analysis: " << elapsed.count() << " s, peak " << (fullPeak >> 20) << " MB; separate analyses peak "
                           << (sequencePeak >> 20) << " MB");
}
