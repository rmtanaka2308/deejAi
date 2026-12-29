#include "AnalysisCache.h"
#include "AudioAnalysis.h"
#include "PlatformFile.h"
#include "TestFixtures.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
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
    AudioAnalysis analysis{std::string(64, 'b'), rate, 12 * rate - 1, {}, {}, {}, {}};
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
    for (auto start : analysis.beats.downbeats)
        analysis.harmony.push_back({start, {}, {}});
    analysis.keyEnergy.sectionAgreement = 2.0 / 3;
    analysis.loudness = {-41.0 / 3, -1.0 / 3};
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
    LoudnessMeter meter(rate, 1);
    meter.add(mono);
    const auto loudness = meter.result();
    REQUIRE(keyEnergy.key);
    REQUIRE(loudness.integratedLufs);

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
                  "%zu/%.1f, loudness %.1f, peak %.1f",
                  algorithm.substr(algorithm.find("rules")).c_str(), beats.bpm, beats.beats.size(),
                  static_cast<long long>(sum(beats.beats)), beats.downbeats.size(),
                  static_cast<long long>(sum(beats.downbeats)), grid.confidence.steadyShare, grid.blocks8.size(),
                  std::string(camelot(*keyEnergy.key)).c_str(), keyEnergy.sectionAgreement.value_or(-1),
                  keyEnergy.energy.size(), energy, *loudness.integratedLufs, loudness.peakDbfs);
    INFO("The analysis gives another result, but the caches of the users still have the old one. Raise "
         "DEEJAI_ANALYSIS_RULES in AnalysisCache.cpp first, and only then update the line below.");
    CHECK(std::string(summary.data()) == "rules 3: 124.00 BPM, beats 68/111918, bar starts 17/26745, share 0.99, "
                                         "blocks 8, key 8A 1.00, energy 66/-1426.0, loudness -17.8, peak 0.1");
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
        analysis.harmony.clear();
    }
    SECTION("Without a loudness, but with a peak")
    {
        analysis.loudness.integratedLufs.reset();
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

TEST_CASE("A corrected beat past the last model frame survives a cache round trip", "[analysis][attackDelay]")
{
    const ScopedTempDir temp("cache_last_attack");
    auto analysis = syntheticAnalysis();
    // A file ending halfway through a 20 ms frame can still have a hit on its very last sample.
    analysis.durationSamples = 12 * rate - rate / 100;
    analysis.beats.beats.back() = analysis.durationSamples - 1;
    analysis.grid = buildBeatGrid(analysis.beats, analysis.keyEnergy.energy, analysis.durationSamples, rate);
    REQUIRE(detail::saveAnalysis(temp.path(), analysis, {}));
    CHECK(load(temp.path(), analysis) == analysis);

    // One more sample is outside both the audio and the model frames.
    ++analysis.beats.beats.back();
    analysis.grid = buildBeatGrid(analysis.beats, analysis.keyEnergy.energy, analysis.durationSamples, rate);
    REQUIRE(detail::saveAnalysis(temp.path(), analysis, {}));
    CHECK_FALSE(load(temp.path(), analysis));
}

TEST_CASE("A cut, zeroed or changed analysis cache is discarded and saved again", "[analysis]")
{
    const ScopedTempDir temp("cache_damage");
    const auto analysis = syntheticAnalysis();
    REQUIRE(detail::saveAnalysis(temp.path(), analysis, {}));
    const auto entry = temp.path() / (analysis.audioSha256 + ".json");
    const auto good = readFile(entry);
    REQUIRE(good.size() > 100);

    const auto checkRedone = [&](const std::string &damaged) {
        writeFile(entry, damaged);
        CHECK_FALSE(load(temp.path(), analysis));
        REQUIRE(detail::saveAnalysis(temp.path(), analysis, {}));
        CHECK(load(temp.path(), analysis) == analysis);
        CHECK(readFile(entry) == good);
        CHECK(countFiles(temp.path()) == 1);
    };

    SECTION("Cut")
    {
        checkRedone(good.substr(0, good.size() / 2));
    }
    SECTION("Zeroed")
    {
        checkRedone(std::string(good.size(), '\0'));
    }
    SECTION("One byte changed")
    {
        auto changed = good;
        changed[changed.size() / 2] ^= 1;
        checkRedone(changed);
    }
}

TEST_CASE("The safe disk write stays the default, and the cache write can skip it", "[analysis]")
{
    using detail::Durability;
    using detail::PublishStatus;
    CHECK(detail::AtomicTempFile{}.durability() == Durability::Durable);

    const ScopedTempDir temp("durability");
    const std::string payload = "cache contents";
    for (const auto mode : {Durability::Durable, Durability::Rebuildable})
    {
        CAPTURE(mode == Durability::Durable);
        detail::AtomicTempFile file(mode);
        CHECK(file.durability() == mode);
        const auto target = temp.path() / (mode == Durability::Durable ? "safe.bin" : "cache.bin");
        std::string error;
        REQUIRE(file.createForTarget(target, {}, error));
        REQUIRE(file.writeAll(payload.data(), payload.size(), error));
        REQUIRE(file.flushAndClose(error));
        REQUIRE(file.publishReplacing(target, error) == PublishStatus::Ok);
        CHECK(readFile(target) == payload);
    }
    CHECK(countFiles(temp.path()) == 2);
}

TEST_CASE("Nobody sees half a cache file while others replace it", "[analysis]")
{
    const ScopedTempDir temp("cache_replace");
    // With contents of their own, a swap that never happens shows. With the same content, every save must succeed.
    const bool same = GENERATE(true, false);
    CAPTURE(same);
    std::array<AudioAnalysis, 4> analyses;
    std::array<std::string, 4> contents;
    for (std::size_t i = 0; i < analyses.size(); ++i)
    {
        analyses[i] = syntheticAnalysis();
        analyses[i].keyEnergy.sectionAgreement = same ? 0.5 : 0.2 * static_cast<double>(i + 1);
        contents[i] = detail::encodeAnalysis(analyses[i], detail::currentCacheVersion());
    }
    const auto entry = temp.path() / (analyses[0].audioSha256 + ".json");
    REQUIRE(detail::saveAnalysis(temp.path(), analyses[0], {}));
    REQUIRE(readFile(entry) == contents[0]);

    constexpr int writesPerWriter = 40;
    constexpr int minimumReads = 20;
    constexpr auto readDeadline = std::chrono::seconds(20);
    std::atomic<int> saved = 0, torn = 0, writing = 3;
    std::atomic<int> reads = 0, attempts = 0, started = 0;
    const auto deadline = std::chrono::steady_clock::now() + readDeadline;
    {
        std::vector<std::jthread> threads;
        for (std::size_t i = 1; i < analyses.size(); ++i)
            threads.emplace_back([&, i] {
                ++started;
                // Keep replacing the cache until the readers have read it while it changes, so a fast writer cannot
                // finish before they get a chance.
                for (int n = 0;
                     n < writesPerWriter || (reads < minimumReads && std::chrono::steady_clock::now() < deadline); ++n)
                {
                    ++attempts;
                    saved += detail::saveAnalysis(temp.path(), analyses[i], {});
                }
                --writing;
            });
        for (int i = 0; i < 2; ++i)
            threads.emplace_back([&] {
                while (started < 3)
                    std::this_thread::yield();
                while (writing > 0)
                {
                    // While Windows swaps the file, opening it may fail. That is a miss, not a torn read.
                    detail::SourceFile file;
                    std::string error, text(contents[0].size() + 100, '\0');
                    std::size_t got = 0;
                    if (!file.open(entry, error) || !file.read(text.data(), text.size(), got, error))
                        continue;
                    ++reads;
                    torn += std::ranges::count(contents, text.substr(0, got)) == 0;
                }
            });
    }
    CHECK(reads > 0);
    INFO("Expected at least " << minimumReads << " complete reads while writers kept replacing the cache for up to "
                              << readDeadline.count() << " s.");
    CHECK(reads >= minimumReads);
    CHECK(torn == 0);
    const auto last = readFile(entry);
    CHECK(std::ranges::count(contents, last) > 0);
    CHECK(attempts >= 3 * writesPerWriter);
    if (same)
        CHECK(saved == attempts);
    else // Windows may refuse a swap while another one is happening, but never all of them.
        CHECK(last != contents[0]);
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

TEST_CASE("A model that changes during the analysis never decides the result or the cache", "[analysis]")
{
    const ScopedTempDir temp("analysis_model_swap");
    const auto wav = temp.path() / "music.wav";
    const auto model = temp.path() / "model.onnx";
    writePcmWavFile(wav, rate, 1, drums(3.5, 120), true);
    fs::copy_file(beatModelPath(), model);
    // The last weights of the pinned model turn what it heard into beats. With zeros it still runs, but finds none.
    const auto weightsAt = static_cast<std::streamoff>(fs::file_size(model)) - 4254;
    std::string good(4096, '\0');
    const std::string bad = good;
    std::ifstream(model, std::ios::binary).seekg(weightsAt).read(good.data(), 4096);
    REQUIRE(good != bad);
    const auto change = [&](const std::string &weights) {
        // Closed right away, because the ONNX Runtime does not open a file that someone else can write.
        std::fstream file(model, std::ios::binary | std::ios::in | std::ios::out);
        CHECK(file.seekp(weightsAt).write(weights.data(), 4096).flush().good());
    };

    const auto reference = analyzeAudio({wav, temp.path() / "expected", model, {}});
    INFO((reference.error ? reference.error->message : ""));
    REQUIRE(reference.analysis);
    const auto expected = reference.analysis;
    REQUIRE_FALSE(expected->beats.beats.empty());

    // Each of the two readings of the WAV reports three times, and the beat model at least once after them.
    int accepted = 0;
    for (int moment = 1; moment <= 7; ++moment)
    {
        CAPTURE(moment);
        change(good);
        const auto cache = temp.path() / std::to_string(moment);
        int reports = 0;
        AnalysisControl control;
        control.onProgress = [&](double) {
            if (++reports == moment)
                change(bad);
        };
        const auto result = analyzeAudio({wav, cache, model, control});
        REQUIRE(reports >= moment);
        // Either the whole analysis used the right model, or there is none.
        if (result.status == AnalyzeStatus::Ok)
        {
            ++accepted;
            CHECK(result.analysis->beats.beats.size() == expected->beats.beats.size());
            CHECK(result.analysis == expected);
            CHECK(load(cache, *expected) == expected);
        }
        else
        {
            REQUIRE(result.error);
            CHECK(result.error->code == AnalyzeErrorCode::ModelUnavailable);
            CHECK(countFiles(cache) == 0);
        }
    }
    CHECK(accepted > 0);
}

TEST_CASE("A damaged sample counts as silence, as in the time stretch", "[analysis]")
{
    const ScopedTempDir temp("analysis_damage");
    const auto mono = drums(12, 120);
    std::vector<float> stereo;
    for (const float sample : mono)
        stereo.insert(stereo.end(), {sample, sample});
    // The limit is 1e6, 120 dB above full scale.
    constexpr auto infinity = std::numeric_limits<float>::infinity();
    const std::array damage{1e20f, -1.1e6f, std::numeric_limits<float>::quiet_NaN(), infinity, -infinity};
    const auto analyzeWith = [&](const std::string &name, bool damaged) {
        // One sample at a time, a second and a half apart, in one channel and then in the other.
        for (std::size_t i = 0; i < damage.size(); ++i)
            stereo[(i + 1) * 3 * rate + i % 2] = damaged ? damage[i] : 0;
        const auto wav = temp.path() / (name + ".wav");
        writePcmWavFile(wav, rate, 2, stereo, true);
        const auto result = analyzeAudio({wav, temp.path() / "cache", beatModelPath(), {}});
        INFO((result.error ? result.error->message : ""));
        REQUIRE(result.status == AnalyzeStatus::Ok);
        CHECK(result.cached);
        // The hash still describes the file as it is.
        CHECK(result.analysis->audioSha256 == referenceSha256(wav));
        CHECK(result.analysis->beats.beats.size() == 24);
        return *result.analysis;
    };
    const auto silent = analyzeWith("silent", false);
    const auto damaged = analyzeWith("damaged", true);
    CHECK(damaged.audioSha256 != silent.audioSha256);
    CHECK(damaged.beats == silent.beats);
    CHECK(damaged.grid == silent.grid);
    CHECK(damaged.keyEnergy == silent.keyEnergy);
    CHECK(damaged.harmony == silent.harmony);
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

    // Once 1 is announced the analysis is saved, so a listener that fails there cannot turn it into an error.
    const auto throwAtEnd = [&](double fraction) {
        last = fraction;
        if (fraction == 1)
            throw std::runtime_error("last report");
    };
    fs::remove_all(cache);
    for (int i = 0; i < 2; ++i) // The second one comes from the cache.
    {
        const auto finished = analyze({throwAtEnd, {}});
        CHECK(last == 1);
        CHECK(finished.status == AnalyzeStatus::Ok);
        CHECK(finished.analysis);
        CHECK(countFiles(cache) == 1);
    }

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
