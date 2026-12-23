#include "AnalysisCache.h"
#include "AudioAnalysis.h"
#include "PlatformFile.h"
#include "TestFixtures.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <numeric>
#include <set>
#include <stdexcept>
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
#endif

namespace
{
using namespace deejai::media;
using namespace deejai::media::test;
namespace fs = std::filesystem;

constexpr int rate = 48000;

std::vector<float> drums(double seconds, double bpm)
{
    std::vector<DrumBeat> beats;
    addBeats(beats, 0.25, bpm, static_cast<int>((seconds - 0.35) * bpm / 60) + 1);
    return drumTrack(rate, seconds, beats);
}

void writeFile(const fs::path &path, const std::string &bytes)
{
    std::ofstream(path, std::ios::binary) << bytes;
}

std::string readFile(const fs::path &path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

std::size_t countFiles(const fs::path &directory)
{
    std::error_code missing;
    return static_cast<std::size_t>(std::distance(fs::directory_iterator(directory, missing), {}));
}

// 12 s at 120 BPM made without the model. The audio ends one sample before the last beat, which is on the last frame
// of the model.
AudioAnalysis syntheticAnalysis()
{
    AudioAnalysis analysis{std::string(64, 'b'), rate, 12 * rate - 1, {}, {}, {}};
    analysis.beats.bpm = 120;
    for (int i = 1; i <= 24; ++i)
    {
        analysis.beats.beats.push_back(i * rate / 2);
        if (i % 4 == 1)
            analysis.beats.downbeats.push_back(i * rate / 2);
        // Values without a short decimal form.
        analysis.keyEnergy.energy.push_back({(i - 1) * std::int64_t{rate} / 2, -20 - 1.0 / (3 * i)});
    }
    analysis.keyEnergy.key = MusicalKey{PitchClass::FSharp, Mode::Minor};
    analysis.keyEnergy.sectionAgreement = 2.0 / 3;
    analysis.grid = buildBeatGrid(analysis.beats, analysis.keyEnergy.energy, analysis.durationSamples, rate);
    return analysis;
}

std::optional<AudioAnalysis> load(const fs::path &directory, const AudioAnalysis &like)
{
    return detail::loadAnalysis(directory, like.audioSha256, like.sampleRate, like.durationSamples);
}
} // namespace

TEST_CASE("Changing a result requires a new cache version", "[analysis]")
{
    // Two model windows, four tonal sections, and beats that do not fall on whole model frames.
    auto mono = drums(33, 124);
    addPad(mono, rate);
    const auto beats = analyzeBeats(mono, rate, beatModelPath());
    const auto keyEnergy = analyzeKeyEnergy(mono, rate);
    const auto grid = buildBeatGrid(beats, keyEnergy.energy, static_cast<std::int64_t>(mono.size()), rate);
    REQUIRE(keyEnergy.key);

    const auto sum = [](const std::vector<std::int64_t> &samples) {
        return std::accumulate(samples.begin(), samples.end(), std::int64_t{0}) / (rate / 100);
    };
    double energy = 0;
    for (const auto &point : keyEnergy.energy)
        energy += point.rmsDbfs;
    const auto algorithm = detail::currentCacheVersion().algorithm;
    // Rounded, because the last digits may differ between systems.
    std::array<char, 300> summary{};
    std::snprintf(summary.data(), summary.size(),
                  "%s: %.2f BPM, beats %zu/%lld, bar starts %zu/%lld, share %.2f, blocks %zu, key %s %.2f, energy "
                  "%zu/%.1f",
                  algorithm.substr(algorithm.find("rules")).c_str(), beats.bpm, beats.beats.size(),
                  static_cast<long long>(sum(beats.beats)), beats.downbeats.size(),
                  static_cast<long long>(sum(beats.downbeats)), grid.confidence.steadyShare, grid.blocks8.size(),
                  std::string(camelot(*keyEnergy.key)).c_str(), keyEnergy.sectionAgreement.value_or(-1),
                  keyEnergy.energy.size(), energy);
    INFO("The analysis gives another result, but the caches of the users still have the old one. Raise "
         "DEEJAI_ANALYSIS_RULES in AnalysisCache.cpp first, and only then update the line below.");
    CHECK(std::string(summary.data()) == "rules 1: 124.00 BPM, beats 68/111984, bar starts 17/26762, share 0.99, "
                                         "blocks 8, key 8A 1.00, energy 66/-1426.0");
}

TEST_CASE("The cache gives back exactly what was saved", "[analysis]")
{
    const ScopedTempDir temp("cache_exact");
    auto analysis = syntheticAnalysis();
    REQUIRE(analysis.beats.beats.back() == analysis.durationSamples + 1);
    REQUIRE_FALSE(analysis.grid.blocks8.empty());
    SECTION("With every field")
    {
    }
    SECTION("Without a key or bars")
    {
        analysis.keyEnergy.key.reset();
        analysis.keyEnergy.sectionAgreement.reset();
        analysis.beats.downbeats.clear();
    }
    SECTION("Bar starts without any beat, which the model can give")
    {
        analysis.beats.bpm = 0;
        analysis.beats.beats.clear();
    }
    analysis.grid = buildBeatGrid(analysis.beats, analysis.keyEnergy.energy, analysis.durationSamples, rate);
    CHECK_FALSE(load(temp.path(), analysis));
    REQUIRE(detail::saveAnalysis(temp.path(), analysis, {}));
    CHECK(load(temp.path(), analysis) == analysis);
}

TEST_CASE("Nobody sees half a cache file while others replace it", "[analysis]")
{
    const ScopedTempDir temp("cache_replace");
    const auto analysis = syntheticAnalysis();
    const auto entry = temp.path() / (analysis.audioSha256 + ".json");
    const auto whole = detail::encodeAnalysis(analysis, detail::currentCacheVersion());
    REQUIRE(detail::saveAnalysis(temp.path(), analysis, {}));

    std::atomic<int> saved = 0, torn = 0, writing = 3;
    std::atomic<int> reads = 0;
    {
        std::vector<std::jthread> threads;
        for (int i = 0; i < 3; ++i)
            threads.emplace_back([&] {
                for (int n = 0; n < 40; ++n)
                    saved += detail::saveAnalysis(temp.path(), analysis, {});
                --writing;
            });
        for (int i = 0; i < 2; ++i)
            threads.emplace_back([&] {
                while (writing > 0)
                {
                    // While Windows swaps the file, opening it may fail. That is a miss, not a torn read.
                    detail::SourceFile file;
                    std::string error, text(whole.size() + 1, '\0');
                    std::size_t got = 0;
                    if (!file.open(entry, error) || !file.read(text.data(), text.size(), got, error))
                        continue;
                    ++reads;
                    torn += text.substr(0, got) != whole;
                }
            });
    }
    CHECK(saved == 3 * 40);
    CHECK(reads > 0);
    CHECK(torn == 0);
    CHECK(countFiles(temp.path()) == 1);
}

TEST_CASE("Cancelling right before the replacement keeps the old cache file", "[analysis]")
{
    const ScopedTempDir temp("cache_cancel");
    const auto analysis = syntheticAnalysis();
    const auto entry = temp.path() / (analysis.audioSha256 + ".json");
    writeFile(entry, "old");
    AnalysisControl control;
    control.isCancelled = [&] {
        CHECK(countFiles(temp.path()) == 2); // The new file is ready beside the old one.
        return true;
    };
    CHECK_THROWS_AS(detail::saveAnalysis(temp.path(), analysis, control), AnalysisCancelled);
    CHECK(readFile(entry) == "old");
    CHECK(countFiles(temp.path()) == 1);
}

TEST_CASE("A WAV that changes while it is read never mixes one hash with another music", "[analysis]")
{
    // Too short for a key, which keeps this test fast.
    const ScopedTempDir temp("analysis_swap");
    const auto wav = temp.path() / "music.wav";
    std::array<std::string, 2> contents;
    std::array<AudioAnalysis, 2> expected;
    for (std::size_t i = 0; i < 2; ++i)
    {
        writePcmWavFile(wav, rate, 1, drums(3.5, i == 0 ? 120 : 160), true);
        contents[i] = readFile(wav);
        const auto result = analyzeAudio({wav, temp.path() / "expected", beatModelPath(), {}});
        REQUIRE(result.analysis);
        expected[i] = *result.analysis;
    }
    REQUIRE(contents[0].size() == contents[1].size());
    REQUIRE_FALSE(expected[0].beats == expected[1].beats);

    // Each reading reports three blocks. So the change comes before, during and after each of the two.
    std::set<std::string> seen;
    for (int moment = 1; moment <= 7; ++moment)
    {
        CAPTURE(moment);
        writeFile(wav, contents[0]);
        const auto cache = temp.path() / std::to_string(moment);
        int reports = 0;
        AnalysisControl control;
        control.onProgress = [&](double) {
            if (++reports == moment)
                writeFile(wav, contents[1]);
        };
        const auto result = analyzeAudio({wav, cache, beatModelPath(), control});
        REQUIRE(result.status == AnalyzeStatus::Ok);
        CHECK(result.cached);
        seen.insert(result.analysis->audioSha256);
        for (const auto &music : expected)
        {
            if (result.analysis->audioSha256 == music.audioSha256)
                CHECK(result.analysis == music);
            if (const auto cached = load(cache, music))
                CHECK(cached == music);
        }
        CHECK(countFiles(cache) == 1);
    }
    // Both whole files, and at least one that was read half before and half after the change.
    CHECK(seen.contains(expected[0].audioSha256));
    CHECK(seen.contains(expected[1].audioSha256));
    CHECK(seen.size() > 2);
}

TEST_CASE("Progress reaches 1 only on success, and exceptions from callbacks do not escape", "[analysis]")
{
    const ScopedTempDir temp("analysis_callbacks");
    const auto wav = temp.path() / "music.wav";
    const auto cache = temp.path() / "cache";
    writePcmWavFile(wav, rate, 1, drums(3.5, 120), true);
    double last = 0;
    int polls = 0;
    AnalysisControl control{[&](double fraction) { last = fraction; }, [&] { return ++polls < 0; }};
    const auto analyze = [&](const AnalysisControl &with) {
        last = 0;
        polls = 0;
        return analyzeAudio({wav, cache, beatModelPath(), with});
    };
    const auto checkInternalError = [&](const AnalyzeResult &result) {
        CHECK(result.status == AnalyzeStatus::Error);
        REQUIRE(result.error);
        CHECK(result.error->code == AnalyzeErrorCode::InternalError);
        CHECK_FALSE(result.analysis);
        CHECK(countFiles(cache) == 0);
    };

    checkInternalError(analyze({[](double) { throw std::runtime_error("progress"); }, {}}));
    checkInternalError(analyze({{}, []() -> bool { throw 42; }}));

    REQUIRE(analyze(control).status == AnalyzeStatus::Ok);
    CHECK(last == 1);
    const int total = polls;
    REQUIRE(analyze(control).status == AnalyzeStatus::Ok); // From the cache.
    CHECK(polls < total);
    CHECK(last == 1);

    fs::remove_all(cache);
    auto cancelLate = control;
    cancelLate.isCancelled = [&] { return ++polls == total; };
    CHECK(analyze(cancelLate).status == AnalyzeStatus::Cancelled);
    CHECK(last > 0.5);
    CHECK(last < 1);

    auto throwLate = control;
    throwLate.isCancelled = [&] { return ++polls == total ? throw std::runtime_error("last poll") : false; };
    checkInternalError(analyze(throwLate));
    CHECK(last < 1);
}

TEST_CASE("Hostile WAV headers are refused quickly", "[analysis]")
{
    const ScopedTempDir temp("analysis_hostile");
    const auto wav = temp.path() / "music.wav";
    const auto model = temp.path() / "missing.onnx";
    writePcmWavFile(wav, rate, 1, std::vector<float>(rate), true);
    const auto good = readFile(wav);
    const auto number = [](std::uint64_t value, int bytes) {
        std::string text;
        for (int i = 0; i < bytes; ++i)
            text += static_cast<char>(value >> (8 * i));
        return text;
    };
    const auto codeOf = [&](const std::string &bytes) {
        writeFile(wav, bytes);
        const auto result = analyzeAudio({wav, temp.path() / "cache", model, {}});
        REQUIRE(result.error);
        return result.error->code;
    };
    using enum AnalyzeErrorCode;
    // Gets as far as the missing model, so every refusal below comes from the change made to it.
    CHECK(codeOf(good) == ModelUnavailable);
    CHECK(codeOf(good + "LIST" + number(4, 4) + "tail") == ModelUnavailable);

    CHECK(codeOf(std::string(good).replace(40, 4, number(0xFFFFFFFC, 4))) == InvalidAudio);
    CHECK(codeOf("RF64" + number(0xFFFFFFFF, 4) + "WAVEds64" + number(28, 4) + number(0, 8) +
                 number(std::uint64_t{1} << 62, 8) + number(0, 12) + good.substr(12)) == InvalidAudio);
    for (const std::uint32_t badRate : {0U, 999U, 768001U, 0xFFFFFFFFU})
        CHECK(codeOf(std::string(good).replace(24, 4, number(badRate, 4))) == InvalidAudio);
    // Eight bytes each, so walking a large file of them would take minutes.
    std::string empty = good.substr(0, 12);
    for (int i = 0; i < 100'000; ++i)
        empty += "junk" + number(0, 4);
    CHECK(codeOf(empty + good.substr(12)) == InvalidAudio);
}

TEST_CASE("The hash covers the whole WAV, including what follows the audio", "[analysis]")
{
    const ScopedTempDir temp("analysis_tail");
    const auto wav = temp.path() / "music.wav";
    writePcmWavFile(wav, rate, 1, std::vector<float>(rate), true);
    writeFile(wav, readFile(wav) + std::string(100'000, 'x'));
    const auto result = analyzeAudio({wav, temp.path() / "cache", beatModelPath(), {}});
    REQUIRE(result.analysis);
    CHECK(result.analysis->audioSha256 == referenceSha256(wav));
    CHECK(result.analysis->durationSamples == rate);
}

TEST_CASE("The model can be in a folder with accents and beyond 260 characters", "[analysis]")
{
    const ScopedTempDir temp("analysis_model");
    auto folder = temp.path() / u8"Músicas é ação";
    for (int i = 0; i < 5; ++i)
        folder /= std::string(60, 'p');
    const auto model = folder / u8"modelo não.onnx";
    fs::create_directories(detail::toNativeLongPath(folder));
    fs::copy_file(beatModelPath(), detail::toNativeLongPath(model));
    const auto wav = temp.path() / "music.wav";
    writePcmWavFile(wav, rate, 1, drums(3.5, 120), true);
    const auto result = analyzeAudio({wav, temp.path() / "cache", model, {}});
    REQUIRE(result.status == AnalyzeStatus::Ok);
    CHECK_FALSE(result.analysis->beats.beats.empty());
}

#if defined(_WIN32)
TEST_CASE("A disk that fails while reading is not reported as damaged audio", "[analysis]")
{
    const ScopedTempDir temp("analysis_disk");
    const auto wav = temp.path() / "music.wav";
    writePcmWavFile(wav, rate, 1, std::vector<float>(rate), true);
    // A locked range opens normally and then fails to read, like a bad sector or a lost network drive.
    const auto file = ::CreateFileW(wav.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(file != INVALID_HANDLE_VALUE);
    REQUIRE(::LockFile(file, 1000, 0, 1000, 0));
    const auto result = analyzeAudio({wav, temp.path() / "cache", beatModelPath(), {}});
    ::CloseHandle(file);
    REQUIRE(result.error);
    CHECK(result.error->code == AnalyzeErrorCode::FileNotFoundOrAccess);
}
#endif
