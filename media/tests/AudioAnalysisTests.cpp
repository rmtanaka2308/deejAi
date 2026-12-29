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
#include <random>
#include <span>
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

void addTriad(std::span<float> samples, int rootMidi, int third)
{
    for (const int note : {rootMidi, rootMidi + third, rootMidi + 7})
    {
        const double hz = 440 * std::exp2((note - 69) / 12.0);
        for (std::size_t i = 0; i < samples.size(); ++i)
            samples[i] +=
                static_cast<float>(0.12 * std::sin(2 * std::numbers::pi * hz * static_cast<double>(i) / rate));
    }
}

std::vector<float> steadyDrums(double seconds, double bpm)
{
    std::vector<DrumBeat> beats;
    addBeats(beats, 0.25, bpm, static_cast<int>((seconds - 0.35) * bpm / 60) + 1);
    return drumTrack(rate, seconds, beats);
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

TEST_CASE("Bar harmony follows downbeats after a pickup and through meter changes", "[analysis][chords]")
{
    // Alternate three and five beats at 120 BPM. The last bar ends at EOF.
    std::vector<float> mono(rate / 2);
    std::vector<std::int64_t> starts;
    for (int bar = 0; bar < 24; ++bar)
    {
        const auto start = mono.size();
        starts.push_back(static_cast<std::int64_t>(start));
        mono.resize(start + (bar % 2 == 0 ? 3 : 5) * rate / 2);
        addTriad(std::span{mono}.subspan(start), 48 + bar % 12, bar < 12 ? 4 : 3);
    }

    CHECK(analyzeChords(mono, rate, {}).empty());
    const auto bars = analyzeChords(mono, rate, starts);
    REQUIRE(bars.size() == starts.size());
    // Require 24/24: clean equal-level sine waves, exact boundaries and no competing notes.
    // This is a regression threshold for isolated triads, not an accuracy claim for recordings.
    for (std::size_t i = 0; i < bars.size(); ++i)
    {
        CAPTURE(i);
        CHECK(bars[i].startSample == starts[i]);
        const auto root = i % 12;
        CHECK(bars[i].chord == Triad{static_cast<PitchClass>(root), i < 12 ? Mode::Major : Mode::Minor});
        const auto &notes = bars[i].chroma;
        const auto third = (root + (i < 12 ? 4 : 3)) % 12;
        const auto fifth = (root + 7) % 12;
        const auto weakest = std::min({notes[root], notes[third], notes[fifth]});
        CHECK(weakest > 0);
        for (std::size_t n = 0; n < notes.size(); ++n)
            if (n != root && n != third && n != fifth)
                CHECK(notes[n] < weakest);
    }
}

TEST_CASE("Silence, white noise and drums have no certain chord", "[analysis][chords]")
{
    std::vector<float> mono(2 * rate);
    std::mt19937 random(137);
    for (int i = 0; i < 2 * rate; ++i)
        mono.push_back(static_cast<float>(static_cast<double>(random()) / std::mt19937::max() - 0.5));
    const auto drums = steadyDrums(2, 120);
    mono.insert(mono.end(), drums.begin(), drums.end());
    const std::array<std::int64_t, 3> starts{0, 2 * rate, 4 * rate};
    const auto bars = analyzeChords(mono, rate, starts);
    REQUIRE(bars.size() == starts.size());
    for (const auto &bar : bars)
    {
        CAPTURE(bar.startSample);
        CHECK_FALSE(bar.chord);
    }
}

TEST_CASE("Chord analysis polls for cancellation after it starts", "[analysis][chords]")
{
    auto mono = steadyDrums(8, 120);
    addPad(mono, rate);
    const std::array<std::int64_t, 4> starts{0, 2 * rate, 4 * rate, 6 * rate};
    int polls = 0;
    AnalysisControl control;
    control.isCancelled = [&] { return ++polls >= 2; };
    CHECK_THROWS_AS(analyzeChords(mono, rate, starts, control), AnalysisCancelled);
}

TEST_CASE("A clear local chord survives a conflicting global key and a cache hit", "[analysis][chords]")
{
    auto mono = steadyDrums(32, 120);
    std::vector<float> pad(mono.size());
    addPad(pad, rate); // A minor, except for a short F sharp major passage.
    auto passage = std::span{pad}.subspan(12 * rate, 6 * rate);
    std::ranges::fill(passage, 0.0f);
    addTriad(passage, 54, 4);
    for (std::size_t i = 0; i < mono.size(); ++i)
        mono[i] += pad[i];

    const Library library(mono);
    const auto first = library.analyze();
    REQUIRE(first.analysis);
    const auto &analysis = *first.analysis;
    REQUIRE(analysis.keyEnergy.key);
    CHECK(*analysis.keyEnergy.key != MusicalKey{PitchClass::FSharp, Mode::Major});
    CHECK(analysis.harmony == analyzeChords(mono, rate, analysis.beats.downbeats));
    const auto local = std::ranges::find_if(
        analysis.harmony, [](const auto &bar) { return bar.startSample >= 13 * rate && bar.startSample < 16 * rate; });
    REQUIRE(local != analysis.harmony.end());
    CHECK(local->chord == Triad{PitchClass::FSharp, Mode::Major});
    CHECK(library.analyze(library.noModel).analysis == first.analysis);
}

TEST_CASE("The full analysis of an imported WAV equals the separate analyses", "[analysis]")
{
    const ScopedTempDir temp("analysis_equal");
    // Different channels, so that dropping one would change every result.
    auto left = steadyDrums(20, 128);
    auto right = std::vector<float>(left.size());
    addPad(right, rate);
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
    LoudnessMeter meter(rate, 2); // Both channels, and not the mono mix.
    meter.add(stereo);
    CHECK(result.analysis->loudness == meter.result());
    CHECK(result.analysis->loudness.integratedLufs);

    REQUIRE(progress.size() > 2);
    CHECK(progress.front() >= 0);
    CHECK(std::ranges::is_sorted(progress));
    CHECK(progress.back() == 1);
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
    SECTION("The format from before bar harmony")
    {
        bad = detail::encodeAnalysis(*reference.analysis, {2, version.algorithm});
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
    REQUIRE_FALSE(reference.analysis->harmony.empty());
    const std::array<std::pair<const char *, Change>, 26> changes{{
        {"missing bar", [](auto &a) { a.harmony.pop_back(); }},
        {"wrong downbeat", [](auto &a) { ++a.harmony.front().startSample; }},
        {"negative note strength", [](auto &a) { a.harmony.front().chroma[0] = -0.1; }},
        {"invalid root", [](auto &a) { a.harmony.front().chord = Triad{static_cast<PitchClass>(12), Mode::Major}; }},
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
        {"loudness that is not a number",
         [](auto &a) { a.loudness.integratedLufs = std::numeric_limits<double>::quiet_NaN(); }},
        {"loudness below the gate", [](auto &a) { a.loudness.integratedLufs = -80; }},
        {"infinite peak", [](auto &a) { a.loudness.peakDbfs = std::numeric_limits<double>::infinity(); }},
        {"peak below the floor", [](auto &a) { a.loudness.peakDbfs = -500; }},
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
        CHECK(result.analysis->loudness == Loudness{});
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
    SECTION("A model file that is not a model")
    {
        checkError(library.analyze(writeFile(library.temp.path() / "bad.onnx", "not a model")), ModelUnavailable);
    }
    CHECK(filesIn(library.cache).empty());
}

TEST_CASE("Four minutes from the WAV to the cache take less than 30 s without extra memory", "[analysisPerformance]")
{
    auto mono = steadyDrums(240, 120);
    addPad(mono, rate);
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
    mono = std::vector<float>(); // Unlike mono = {}, this gives the memory back.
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
    REQUIRE_FALSE(result.analysis->harmony.empty());
    CHECK(result.analysis->harmony.size() == beats.downbeats.size());
    CHECK(elapsed.count() < 30);
    // Allow 32 MB for allocator fragmentation; one more mono copy of the music takes 44 MB.
    CHECK(fullPeak <= sequencePeak + (32u << 20));
    WARN("full analysis: " << elapsed.count() << " s, peak " << (fullPeak >> 20) << " MB; separate analyses peak "
                           << (sequencePeak >> 20) << " MB");
}
