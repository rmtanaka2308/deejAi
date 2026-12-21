#include "KeyEnergyAnalysis.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cmath>
#include <limits>
#include <numbers>
#include <span>
#include <stdexcept>

namespace
{
using namespace deejai::media;
using enum PitchClass;
using enum Mode;

// Indexed by Camelot number, starting at 1.
constexpr std::array minorKeys{GSharp, DSharp, ASharp, F, C, G, D, A, E, B, FSharp, CSharp};
constexpr std::array majorKeys{B, FSharp, CSharp, GSharp, DSharp, ASharp, F, C, G, D, A, E};

std::vector<float> progression(MusicalKey key, int rate)
{
    // Two seconds per triad, I-IV-V-I or i-iv-v-i, with two overtones per note.
    std::vector<float> pcm;
    for (int root : {0, 5, 7, 0})
    {
        const auto start = pcm.size();
        pcm.resize(start + 2 * rate);
        for (int interval : {0, key.mode == Major ? 4 : 3, 7})
        {
            const int midi = 48 + static_cast<int>(key.tonic) + root + interval;
            const double hz = 440 * std::exp2((midi - 69) / 12.0);
            for (int i = 0; i < 2 * rate; ++i)
            {
                const double phase = 2 * std::numbers::pi * hz * i / rate;
                pcm[start + i] += static_cast<float>(0.2 * std::sin(phase) + 0.05 * std::sin(2 * phase) +
                                                     0.025 * std::sin(3 * phase));
            }
        }
    }
    return pcm;
}
} // namespace

TEST_CASE("Camelot labels cover every major and minor key", "[keyEnergy]")
{
    constexpr std::array labelsA{"1A", "2A", "3A", "4A", "5A", "6A", "7A", "8A", "9A", "10A", "11A", "12A"};
    constexpr std::array labelsB{"1B", "2B", "3B", "4B", "5B", "6B", "7B", "8B", "9B", "10B", "11B", "12B"};
    for (std::size_t i = 0; i < 12; ++i)
    {
        CAPTURE(i);
        CHECK(camelot({minorKeys[i], Minor}) == labelsA[i]);
        CHECK(camelot({majorKeys[i], Major}) == labelsB[i]);
    }
}

TEST_CASE("Only unison, relatives and same-mode wheel neighbours match", "[keyEnergy]")
{
    for (std::size_t i = 0; i < 12; ++i)
    {
        for (std::size_t j = 0; j < 12; ++j)
        {
            CAPTURE(i, j);
            const bool adjacent = (i + 1) % 12 == j || (j + 1) % 12 == i;
            const bool sameModeMatch = i == j || adjacent;
            CHECK(keysCompatible({minorKeys[i], Minor}, {minorKeys[j], Minor}) == sameModeMatch);
            CHECK(keysCompatible({majorKeys[i], Major}, {majorKeys[j], Major}) == sameModeMatch);
            CHECK(keysCompatible({minorKeys[i], Minor}, {majorKeys[j], Major}) == (i == j));
            CHECK(keysCompatible({majorKeys[i], Major}, {minorKeys[j], Minor}) == (i == j));
        }
    }
}

TEST_CASE("Diatonic progressions recover tonic and mode at either source rate", "[keyEnergy]")
{
    constexpr MusicalKey keys[]{{C, Major}, {FSharp, Major}, {DSharp, Major}, {G, Major},
                                {A, Minor}, {D, Minor},      {G, Minor},      {E, Minor}};
    for (int rate : {44100, 48000})
    {
        for (auto key : keys)
        {
            CAPTURE(rate, static_cast<int>(key.tonic), key.mode == Major);
            const auto result = analyzeKeyEnergy(progression(key, rate), rate);
            CHECK(result.key == key);
            CHECK_FALSE(result.sectionAgreement);
        }
    }
}

TEST_CASE("Section agreement falls when the last section changes key", "[keyEnergy]")
{
    constexpr int rate = 44100;
    constexpr MusicalKey key{C, Major};
    const auto section = progression(key, rate);
    auto pcm = section;
    pcm.insert(pcm.end(), section.begin(), section.end());
    const auto stable = analyzeKeyEnergy(pcm, rate);
    CHECK(stable.key == key);
    CHECK(stable.sectionAgreement == 1);
    const auto other = progression({FSharp, Major}, rate);
    pcm.insert(pcm.end(), other.begin(), other.end());
    const auto changed = analyzeKeyEnergy(pcm, rate);
    CHECK(changed.key == key);
    REQUIRE(changed.sectionAgreement);
    CHECK(std::abs(*changed.sectionAgreement - 2.0 / 3) < 1e-6);
}

TEST_CASE("Empty input has neither a key nor energy windows", "[keyEnergy]")
{
    const auto result = analyzeKeyEnergy({}, 44100);
    CHECK_FALSE(result.key);
    CHECK_FALSE(result.sectionAgreement);
    CHECK(result.energy.empty());
}

TEST_CASE("Silence has no key and every window stays at the floor", "[keyEnergy]")
{
    const auto result = analyzeKeyEnergy(std::vector<float>(16 * 44100), 44100);
    CHECK_FALSE(result.key);
    CHECK_FALSE(result.sectionAgreement);
    REQUIRE(result.energy.size() == 32);
    for (auto point : result.energy)
        CHECK(point.rmsDbfs == -120);
}

TEST_CASE("Short audio retains RMS levels and the partial tail in original samples", "[keyEnergy]")
{
    for (int rate : {44100, 48000})
    {
        CAPTURE(rate);
        std::vector<float> pcm;
        for (int i = 0; i < rate; ++i)
        {
            const double peak = i < rate / 2 ? 0.1 : 0.5;
            pcm.push_back(static_cast<float>(peak * std::sin(2 * std::numbers::pi * 440 * i / rate)));
        }
        pcm.insert(pcm.end(), 123, 0.25f);
        const auto result = analyzeKeyEnergy(pcm, rate);
        CHECK_FALSE(result.key);
        CHECK_FALSE(result.sectionAgreement);
        REQUIRE(result.energy.size() == 3);
        CHECK(result.energy[0].startSample == 0);
        CHECK(result.energy[1].startSample == rate / 2);
        CHECK(result.energy[2].startSample == rate);
        CHECK(result.energy[1].rmsDbfs > result.energy[0].rmsDbfs);
        // Each half-second contains 220 full cycles. Allow 0.001 dB for float
        // rounding. The constant tail must use its actual length without padding.
        const std::array rms{0.1 / std::sqrt(2.0), 0.5 / std::sqrt(2.0), 0.25};
        for (std::size_t i = 0; i < rms.size(); ++i)
            CHECK(std::abs(result.energy[i].rmsDbfs - 20 * std::log10(rms[i])) < 0.001);
    }
}

TEST_CASE("A partial last section counts for the key but not for the agreement", "[keyEnergy]")
{
    constexpr int rate = 44100;
    constexpr MusicalKey key{A, Minor};
    const auto section = progression(key, rate);
    // Neither length is a multiple of 8 s, of the 500 ms windows or of the decimation factor.
    const auto tail = std::span(section).first(6 * rate + 12345);

    std::vector<float> pcm(section.size());
    pcm.insert(pcm.end(), tail.begin(), tail.end());
    const auto onlyTail = analyzeKeyEnergy(pcm, rate);
    CHECK(onlyTail.key == key);
    CHECK_FALSE(onlyTail.sectionAgreement);

    pcm = section;
    pcm.insert(pcm.end(), section.begin(), section.end());
    pcm.insert(pcm.end(), tail.begin(), tail.end());
    const auto result = analyzeKeyEnergy(pcm, rate);
    CHECK(result.key == key);
    CHECK(result.sectionAgreement == 1);
    REQUIRE(result.energy.size() == 45);
    CHECK(result.energy.back().startSample == 22 * rate);
}

TEST_CASE("Key analysis stops between sections when cancelled", "[keyEnergy]")
{
    const std::vector<float> pcm(24 * 44100, 0.1f);
    int polls = 0;
    AnalysisControl control;
    control.isCancelled = [&] { return ++polls == 2; };
    CHECK_THROWS_AS(analyzeKeyEnergy(pcm, 44100, control), AnalysisCancelled);
    CHECK(polls == 2);
}

TEST_CASE("Invalid rates and non-finite samples are rejected even in short clips", "[keyEnergy]")
{
    std::array pcm{0.1f, 0.2f};
    for (int rate : {-1, 0})
        CHECK_THROWS_AS(analyzeKeyEnergy(pcm, rate), std::invalid_argument);
    constexpr auto infinity = std::numeric_limits<float>::infinity();
    for (float invalid : {infinity, -infinity, std::numeric_limits<float>::quiet_NaN()})
    {
        pcm.back() = invalid;
        CHECK_THROWS_AS(analyzeKeyEnergy(pcm, 48000), std::invalid_argument);
    }
}

TEST_CASE("Four minutes of key and energy analysis take less than six seconds in Release", "[keyEnergyPerformance]")
{
    constexpr int rate = 48000;
    constexpr MusicalKey key{A, Minor};
    const auto section = progression(key, rate);
    std::vector<float> pcm;
    pcm.reserve(240 * rate);
    for (int i = 0; i < 30; ++i)
        pcm.insert(pcm.end(), section.begin(), section.end());

    const auto start = std::chrono::steady_clock::now();
    const auto result = analyzeKeyEnergy(pcm, rate);
    const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;
    CHECK(elapsed.count() < 6);
    CHECK(result.key == key);
    CHECK(result.sectionAgreement == 1);
    REQUIRE(result.energy.size() == 480);
    CHECK(result.energy.back().startSample == 240 * rate - rate / 2);
}

TEST_CASE("Only tonal sections contribute to agreement", "[keyEnergy]")
{
    constexpr MusicalKey key{C, Major};
    const auto section = progression(key, 44100);
    std::vector<float> pcm(section.size());
    pcm.insert(pcm.end(), section.begin(), section.end());
    const auto single = analyzeKeyEnergy(pcm, 44100);
    CHECK(single.key == key);
    CHECK_FALSE(single.sectionAgreement);
    pcm.insert(pcm.end(), section.begin(), section.end());
    const auto pair = analyzeKeyEnergy(pcm, 44100);
    CHECK(pair.key == key);
    CHECK(pair.sectionAgreement == 1);
}

TEST_CASE("One LSB of noise is unpitched but quiet music keeps its key", "[keyEnergy]")
{
    std::vector<float> noise(16 * 44100);
    unsigned seed = 12345;
    for (float &sample : noise)
    {
        seed = 1664525u * seed + 1013904223u;
        sample = (seed >> 31) ? 1.0f / 32768 : -1.0f / 32768;
    }
    const auto silent = analyzeKeyEnergy(noise, 44100);
    CHECK_FALSE(silent.key);
    CHECK_FALSE(silent.sectionAgreement);
    REQUIRE_FALSE(silent.energy.empty());
    CHECK(std::abs(silent.energy.front().rmsDbfs + 90.309) < 0.001);

    constexpr MusicalKey key{A, Minor};
    auto quiet = progression(key, 44100);
    for (float &sample : quiet)
        sample *= 0.0125f; // About -50 dBFS RMS.
    CHECK(analyzeKeyEnergy(quiet, 44100).key == key);
}

TEST_CASE("Odd sample rates keep half-second windows aligned", "[keyEnergy]")
{
    const auto result = analyzeKeyEnergy(std::vector<float>(3 * 11025), 11025);
    REQUIRE(result.energy.size() == 6);
    for (std::int64_t k = 0; k < 6; ++k)
        CHECK(result.energy[k].startSample == k * 11025 / 2);
}
