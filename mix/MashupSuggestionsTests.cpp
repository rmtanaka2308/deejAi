#include "KeyShift.h"
#include "MashupSuggestions.h"

#include "TestMusic.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <span>
#include <vector>

namespace
{
using namespace deejai::mix;
using Catch::Matchers::WithinAbs;
using deejai::media::AudioAnalysis;

deejai::Id id(unsigned number)
{
    char uuid[37];
    std::snprintf(uuid, sizeof(uuid), "00000000-0000-4000-8000-%012u", number);
    return uuid;
}

void checkExcerpt(const MashupExcerpt &excerpt, const AudioAnalysis &song)
{
    CHECK(std::ranges::binary_search(song.beats.downbeats, excerpt.startSample));
    CHECK(excerpt.endSample <= song.durationSamples);
    const auto length = excerpt.endSample - excerpt.startSample;
    CHECK(length >= 20 * song.sampleRate);
    CHECK(length <= 30 * song.sampleRate);
}

TEST_CASE("Shift only the moving key, as little as Camelot allows", "[mashups]")
{
    using deejai::media::Mode;
    using deejai::media::MusicalKey;
    using deejai::media::PitchClass;
    const MusicalKey c{PitchClass::C, Mode::Major}; // 8B
    const MusicalKey d{PitchClass::D, Mode::Major}; // 10B
    const MusicalKey b{PitchClass::B, Mode::Major}; // 1B
    const MusicalKey e{PitchClass::E, Mode::Major}; // 12B

    CHECK(semitonesToMatch(c, c) == 0);
    CHECK(semitonesToMatch(c, {PitchClass::A, Mode::Minor}) == 0); // 8A
    CHECK(semitonesToMatch(b, e) == 0);                            // 1 and 12 touch.
    CHECK(semitonesToMatch(b, c) == 1);
    CHECK(semitonesToMatch(c, e) == -1); // B already fits E.
    CHECK(semitonesToMatch(c, d) == 2);
    CHECK(semitonesToMatch(d, c) == -2);
    CHECK(semitonesToMatch(c, {PitchClass::FSharp, Mode::Major}) == -1); // B and C# both fit.
    CHECK_FALSE(semitonesToMatch(c, {PitchClass::E, Mode::Minor}));      // 9A needs 9B (G).
}

TEST_CASE("Reversing the pair changes the voice adjustments and keeps both excerpts in sync", "[mashups]")
{
    const auto a = test::music("a", 100, "8B"); // C major
    auto b = test::music("b", 105, "3B");       // C# major
    // A pickup: starting both excerpts at the first beat would miss B's downbeat.
    b.beats.downbeats.clear();
    for (std::size_t i = 1; i < b.beats.beats.size(); i += 4)
        b.beats.downbeats.push_back(b.beats.beats[i]);
    b.grid = deejai::media::buildBeatGrid(b.beats, b.keyEnergy.energy, b.durationSamples, b.sampleRate);
    const MashupSong songs[]{{id(1), &a}, {id(2), &b}};
    const auto pairs = suggestMashups(songs);
    REQUIRE(pairs.size() == 2);
    for (const auto &pair : pairs)
    {
        const bool forward = pair.voice.mediaId == id(1);
        const auto &voice = forward ? a : b;
        const auto &backing = forward ? b : a;
        CHECK(pair.voice.mediaId == (forward ? id(1) : id(2)));
        CHECK(pair.backing.mediaId == (forward ? id(2) : id(1)));
        CHECK_THAT(pair.reason.voiceSpeed, WithinAbs(forward ? 1.05 : 100.0 / 105, 1e-12));
        CHECK(pair.reason.voiceSemitones == (forward ? 1 : -1));
        CHECK_FALSE(pair.reason.sameKey);
        CHECK(pair.reason.text ==
              (forward ? "O tom combina se a voz subir um pouco." : "O tom combina se a voz descer um pouco."));
        checkExcerpt(pair.voice, voice);
        checkExcerpt(pair.backing, backing);
        // Rounding to whole samples can move the two ends by one sample each.
        const auto played = (pair.voice.endSample - pair.voice.startSample) / pair.reason.voiceSpeed;
        const auto length = pair.backing.endSample - pair.backing.startSample;
        CHECK_THAT(played, WithinAbs(static_cast<double>(length), 2));
    }
    // Slowing by 4.76% costs less than speeding up by 5%.
    CHECK(pairs[0].voice.mediaId == id(2));
    CHECK(pairs[1].voice.mediaId == id(1));
    CHECK(pairs[0].score > pairs[1].score);
}

TEST_CASE("Only one halving or doubling is free and each direction has its own six percent limit", "[mashups]")
{
    const auto at = [](double first, double second) {
        const auto a = test::music("a", first);
        const auto b = test::music("b", second);
        const MashupSong songs[]{{id(1), &a}, {id(2), &b}};
        return suggestMashups(songs);
    };
    const auto same = at(60, 120);
    REQUIRE(same.size() == 2);
    for (const auto &pair : same)
    {
        CHECK(pair.reason.voiceSpeed == 1);
        CHECK(pair.reason.voiceSemitones == 0);
        CHECK(pair.reason.sameKey);
        CHECK(pair.reason.text == "Mesmo ritmo e tom.");
    }
    CHECK(at(60, 240).empty());
    CHECK(at(100, 107).empty());
    const auto faster = at(100, 106);
    REQUIRE(faster.size() == 2);
    const auto &up = faster[0].voice.mediaId == id(1) ? faster[0] : faster[1];
    CHECK_THAT(up.reason.voiceSpeed, WithinAbs(1.06, 1e-12));
    CHECK(up.reason.text == "Ritmos parecidos e tons que combinam.");
    const auto slower = at(100, 94); // 100 / 94 exceeds 1.06.
    REQUIRE(slower.size() == 1);
    CHECK(slower.front().voice.mediaId == id(1));
    CHECK_THAT(slower.front().reason.voiceSpeed, WithinAbs(0.94, 1e-12));
}

TEST_CASE("Unusable songs cannot produce a suggestion or hide a valid pair", "[mashups]")
{
    const auto a = test::music("a", 120, "8B");
    const auto b = test::music("b", 120, "8A");
    const auto noKey = test::music("no key", 120, "");
    auto noBeat = test::music("no beat", 120, "8B");
    noBeat.beats = {};
    noBeat.grid = {};
    const auto uncertain = test::music("uncertain", 120, "8B", test::Beat::None);
    const auto shortSong = test::music("short", 120, "8B", test::Beat::Steady, 39); // 19.5 s after the downbeat.
    const auto incompatible = test::music("too far", 120, "9A"); // E minor cannot meet C major within two semitones.
    auto noBars = test::music("no bars", 120, "8B");
    noBars.beats.downbeats.clear();
    noBars.grid =
        deejai::media::buildBeatGrid(noBars.beats, noBars.keyEnergy.energy, noBars.durationSamples, noBars.sampleRate);
    const MashupSong songs[]{{id(1), &a},         {id(2), &b},         {id(3)},          {id(4), &noKey},
                             {id(5), &uncertain}, {id(6), &shortSong}, {id(7), &noBars}, {id(8), &noBeat}};
    const auto pairs = suggestMashups(songs);
    REQUIRE(pairs.size() == 2);
    CHECK(pairs == suggestMashups(std::span(songs).first(2)));
    CHECK(pairs.front().reason.text == "Mesmo ritmo e tons que combinam.");
    const MashupSong clash[]{{id(1), &a}, {id(9), &incompatible}};
    CHECK(suggestMashups(clash).empty());
}

TEST_CASE("The best match comes first and the next pair gives two other songs a turn", "[mashups]")
{
    auto quiet = test::music("quiet", 120, "8B");
    for (auto &window : quiet.keyEnergy.energy)
        window.rmsDbfs = -24;
    const auto shifted = test::music("shifted", 120, "3B");
    const auto a = test::music("a", 120, "8B");
    const auto b = test::music("b", 120, "8B");
    const MashupSong songs[]{{id(1), &quiet}, {id(2), &shifted}, {id(3), &a}, {id(4), &b}};
    const auto pairs = suggestMashups(songs);
    REQUIRE(pairs.size() == 12);
    CHECK(pairs == suggestMashups(songs));
    CHECK(pairs[0].voice.mediaId == id(3));
    CHECK(pairs[0].backing.mediaId == id(4));
    CHECK(pairs[1].voice.mediaId == id(1));
    CHECK(pairs[1].backing.mediaId == id(2));
    CHECK(pairs[0].score > pairs[1].score);
}

TEST_CASE("Both excerpts start on the earliest strong block and avoid a break in the music", "[mashups]")
{
    auto a = test::music("a", 120, "8B", test::Beat::Steady, 160);
    auto b = test::music("b", 120, "8B", test::Beat::Steady, 160);
    // Blocks start at 0.24, 4.24, ... seconds. Both have a quiet intro and ending.
    // A has room for several equally loud excerpts. B has a break in its first loud stretch.
    for (auto &window : a.keyEnergy.energy)
        window.rmsDbfs = window.startSample >= 7 * a.sampleRate && window.startSample < 44 * a.sampleRate ? -12 : -50;
    for (auto &window : b.keyEnergy.energy)
    {
        const double seconds = static_cast<double>(window.startSample) / b.sampleRate;
        window.rmsDbfs = seconds >= 8 && seconds < 28 ? -9 : seconds >= 32 && seconds < 64 ? -12 : -60;
    }
    const MashupSong songs[]{{id(1), &a}, {id(2), &b}};
    const auto pairs = suggestMashups(songs);
    REQUIRE(pairs.size() == 2);
    for (const auto &pair : pairs)
    {
        const auto &first = pair.voice.mediaId == id(1) ? pair.voice : pair.backing;
        const auto &second = pair.voice.mediaId == id(2) ? pair.voice : pair.backing;
        CHECK(first.startSample == a.beats.beats[16]);  // 8.24 s
        CHECK(second.startSample == b.beats.beats[64]); // 32.24 s
        CHECK(first.endSample - first.startSample == 24 * a.sampleRate);
        CHECK(second.endSample - second.startSample == 24 * b.sampleRate);
    }
}

TEST_CASE("Prefer groups of four backing bars, then the nearest whole bars that fit", "[mashups]")
{
    const auto a = test::music("a", 100);
    const auto b = test::music("b", 100);
    const MashupSong songs[]{{id(1), &a}, {id(2), &b}};
    const auto pairs = suggestMashups(songs);
    REQUIRE(pairs.size() == 2);
    // Ten bars would be exactly 24 s, but twelve fit and eight are too short.
    const auto &backing = pairs.front().backing;
    CHECK(backing.endSample - backing.startSample == 48 * 28800);

    const auto slow = test::music("slow", 60);
    const auto fast = test::music("fast", 120);
    const MashupSong halfTime[]{{id(3), &slow}, {id(4), &fast}};
    const auto both = suggestMashups(halfTime);
    REQUIRE(both.size() == 2);
    // At 60 BPM neither four nor eight bars fit. Six bars last 24 s.
    for (const auto &pair : both)
        CHECK(pair.backing.endSample - pair.backing.startSample == 24 * slow.sampleRate);
}

TEST_CASE("A second import of the same audio cannot pair with itself or crowd out other songs", "[mashups]")
{
    const auto a = test::music("same WAV", 120);
    const auto copy = a;
    const auto b = test::music("another WAV", 120);
    const MashupSong songs[]{{id(1), &a}, {id(2), &copy}, {id(3), &b}};
    const MashupSong unique[]{{id(1), &a}, {id(3), &b}};
    const auto pairs = suggestMashups(songs);
    REQUIRE(pairs.size() == 2);
    CHECK(pairs == suggestMashups(unique));
    CHECK(suggestMashups(std::span(songs).first(2)).empty());
}

TEST_CASE("The last whole bar may complete the excerpt, but two short runs cannot span a long gap", "[mashups]")
{
    const auto a = test::music("a", 100);
    const auto shortSong = test::music("nine bars", 100, "8A", test::Beat::Steady, 36);
    // Nine bars last 21.6 s. The last four beats do not form a full block of eight.
    const MashupSong songs[]{{id(1), &a}, {id(2), &shortSong}};
    const auto pairs = suggestMashups(songs);
    REQUIRE(pairs.size() == 2);
    CHECK(pairs.front().backing.endSample == shortSong.durationSamples);

    auto gap = test::music("gap", 100, "8A", test::Beat::Steady, 80);
    gap.beats.beats.erase(gap.beats.beats.begin() + 32, gap.beats.beats.begin() + 48);
    gap.beats.downbeats.erase(gap.beats.downbeats.begin() + 8, gap.beats.downbeats.begin() + 12);
    gap.grid = deejai::media::buildBeatGrid(gap.beats, gap.keyEnergy.energy, gap.durationSamples, gap.sampleRate);
    REQUIRE(gap.grid.confidence.pattern == deejai::media::BeatPattern::LongGap);
    const MashupSong split[]{{id(1), &a}, {id(3), &gap}};
    CHECK(suggestMashups(split).empty());
}

TEST_CASE("A loud passage interrupted by silence loses to continuous music", "[mashups]")
{
    auto a = test::music("a", 120, "8A", test::Beat::Steady, 128);
    const auto b = test::music("b", 120);
    // The first 24 seconds win even in mean dB, but two seconds in the middle are silent.
    for (auto &window : a.keyEnergy.energy)
    {
        const double seconds = static_cast<double>(window.startSample) / a.sampleRate;
        window.rmsDbfs = seconds < 24 ? -3 : -18;
        if ((seconds >= 12 && seconds < 14) || (seconds >= 24 && seconds < 32))
            window.rmsDbfs = -100;
    }
    const MashupSong songs[]{{id(1), &a}, {id(2), &b}};
    const auto pairs = suggestMashups(songs);
    REQUIRE(pairs.size() == 2);
    CHECK(pairs.front().voice.startSample == a.beats.beats[64]);
}

TEST_CASE("Preselecting mashups for 200 four-minute songs takes less than 100 ms", "[mashupPerformance]")
{
    std::vector<AudioAnalysis> analyses;
    std::vector<MashupSong> songs;
    analyses.reserve(200);
    for (unsigned i = 0; i < 200; ++i)
    {
        // Even the most crowded list must fit: all 200 * 199 directions qualify.
        const int bpm = 120 + static_cast<int>(i % 7);
        analyses.push_back(test::music(id(i), bpm, i % 2 ? "8B" : "3B", test::Beat::Steady, bpm * 4));
        songs.push_back({id(i), &analyses.back()});
    }
    // Check the full workload before timing it. An empty result would be fast for the wrong reason.
    REQUIRE(suggestMashups(songs).size() == 200 * 199);
    // Same timing policy as queueOrderPerformance: Release, alone, best of three.
    double best = 1e9;
    for (int run = 0; run < 3; ++run)
    {
        const auto start = std::chrono::steady_clock::now();
        const auto pairs = suggestMashups(songs);
        const std::chrono::duration<double, std::milli> elapsed = std::chrono::steady_clock::now() - start;
        REQUIRE(pairs.size() == 200 * 199);
        best = std::min(best, elapsed.count());
    }
    CHECK(best < 100);
}
} // namespace
