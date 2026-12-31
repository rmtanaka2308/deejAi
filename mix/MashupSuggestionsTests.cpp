#include "KeyShift.h"
#include "MashupSuggestions.h"

#include "TestMusic.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <variant>
#include <vector>

namespace
{
using namespace deejai::mix;
using Catch::Matchers::WithinAbs;
using deejai::media::AudioAnalysis;
using deejai::media::EnergyPoint;

deejai::Id id(unsigned number)
{
    char uuid[37];
    std::snprintf(uuid, sizeof(uuid), "00000000-0000-4000-8000-%012u", number);
    return uuid;
}

// Where a beat of test::music() really is, which is rarely where it is marked.
double beatSample(int number, double bpm, int rate)
{
    return test::beatSecond(number, bpm) * rate;
}

// The beat of test::music() closest to a sample.
int beatAt(std::int64_t sample, double bpm, int rate)
{
    return static_cast<int>(std::lround((static_cast<double>(sample) / rate - test::beatSecond(0, bpm)) * bpm / 60));
}

// Largest distance, in ms, between a beat of the voice and the beat of the base that it goes with, as they will sound.
double worstApartMs(const MashupSuggestion &pair, double voiceBpm, double backingBpm, int rate)
{
    const auto &[voice, backing, reason, score] = pair;
    const int voiceBeat = beatAt(voice.startSample, voiceBpm, rate);
    const int backingBeat = beatAt(backing.startSample, backingBpm, rate);
    // Voice beats for each beat of the base: 1/2, 1 or 2. Compare only the beats that both have.
    const double ratio = std::exp2(std::round(std::log2(voiceBpm / backingBpm)));
    const int voiceStep = ratio > 1 ? 2 : 1, backingStep = ratio < 1 ? 2 : 1;
    double worst = 0;
    // Up to the end of the last beat, which is where the excerpts end.
    for (int i = 0;; ++i)
    {
        const double base =
            beatSample(backingBeat + i * backingStep, backingBpm, rate) - static_cast<double>(backing.startSample);
        if (base > static_cast<double>(backing.endSample - backing.startSample) + rate / 20.0)
            break;
        const double sung =
            (beatSample(voiceBeat + i * voiceStep, voiceBpm, rate) - static_cast<double>(voice.startSample)) /
            reason.voiceSpeed;
        worst = std::max(worst, std::abs(sung - base) * 1000 / rate);
    }
    return worst;
}

// How far the mean of the marks of an excerpt can be from the beats, in ms. The marks have 20 ms steps. At most tempos
// they fall all over the step and the mean is within 2 ms, with the 20 or so marks of the slowest songs here.
constexpr double kCutToleranceMs = 2;

void checkExcerpt(const MashupExcerpt &excerpt, const AudioAnalysis &song, double toleranceMs = kCutToleranceMs)
{
    // On the real first beat of a bar. The mark of that beat can be 10 ms away, so it is not what the start must equal.
    const auto beat = beatAt(excerpt.startSample, song.beats.bpm, song.sampleRate);
    CHECK_THAT(static_cast<double>(excerpt.startSample),
               WithinAbs(beatSample(beat, song.beats.bpm, song.sampleRate), toleranceMs * song.sampleRate / 1000));
    CHECK(std::ranges::binary_search(song.beats.downbeats, song.beats.beats.at(static_cast<std::size_t>(beat))));
    CHECK(excerpt.endSample <= song.durationSamples);
    const auto length = excerpt.endSample - excerpt.startSample;
    CHECK(length >= 20 * song.sampleRate);
    CHECK(length <= 30 * song.sampleRate);
}

// Before the voice is separated, nobody knows where it sings.
const VoiceCost kAnyVoice = [](const MashupExcerpt &) { return 0.0; };

void setLevel(AudioAnalysis &song, double fromSecond, double toSecond, double dbfs)
{
    for (auto &window : song.keyEnergy.energy)
        if (window.startSample >= fromSecond * song.sampleRate && window.startSample < toSecond * song.sampleRate)
            window.rmsDbfs = dbfs;
}

// The level of the voice alone when it sings in these seconds. In the others there is what the separation leaves
// behind.
std::vector<EnergyPoint> sungIn(const AudioAnalysis &song, const std::vector<std::pair<double, double>> &parts)
{
    auto vocals = song.keyEnergy.energy;
    for (auto &window : vocals)
    {
        const double second = static_cast<double>(window.startSample) / song.sampleRate;
        const bool sung =
            std::ranges::any_of(parts, [&](const auto &part) { return second >= part.first && second < part.second; });
        window.rmsDbfs -= sung ? 6 : 24;
    }
    return vocals;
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

TEST_CASE("Voice and base stay together from the first to the last beat at tempos between the marks", "[mashups]")
{
    // A mark is up to 10 ms away from its beat, so two excerpts cut on marks can be 20 ms apart all the way. Two hits
    // start to sound double at about 10 ms, so the pair must stay well below that.
    struct Case
    {
        double first, second, toleranceMs;
    };
    // At 101.7 BPM a beat is 29.4985 steps, so its marks alternate between only two places of the step. Half a step
    // between them leaves up to 5 ms that no mean can see, and 104.3 BPM adds up to 1 ms.
    const Case cases[] = {{123.4, 127.3, kCutToleranceMs},
                          {118.3, 121.9, kCutToleranceMs},
                          {97.3, 93.1, kCutToleranceMs},
                          {63.7, 129.1, kCutToleranceMs},
                          {101.7, 104.3, 6}};
    for (const auto &[first, second, toleranceMs] : cases)
        // Without a pickup every first excerpt would start on the beat at 0.24 s, which is marked exactly.
        for (int pickup = 0; pickup < 4; ++pickup)
        {
            const auto withPickup = [pickup](const char *name, double bpm) {
                auto song = test::music(name, bpm, "8A", test::Beat::Steady, 128);
                song.beats.downbeats.clear();
                for (auto i = static_cast<std::size_t>(pickup); i < song.beats.beats.size(); i += 4)
                    song.beats.downbeats.push_back(song.beats.beats[i]);
                song.grid = deejai::media::buildBeatGrid(song.beats, song.keyEnergy.energy, song.durationSamples,
                                                         song.sampleRate);
                return song;
            };
            const auto a = withPickup("a", first), b = withPickup("b", second);
            const MashupSong songs[]{{id(1), &a}, {id(2), &b}};
            auto pairs = suggestMashups(songs);
            REQUIRE(pairs.size() == 2);
            // A bridge has other excerpts.
            pairs.push_back(std::get<MashupSuggestion>(matchBridge(songs[0], songs[1], kAnyVoice)));
            pairs.push_back(std::get<MashupSuggestion>(matchBridge(songs[1], songs[0], kAnyVoice)));
            for (const auto &pair : pairs)
            {
                const bool forward = pair.voice.mediaId == id(1);
                CAPTURE(first, second, pickup, forward);
                checkExcerpt(pair.voice, forward ? a : b, toleranceMs);
                checkExcerpt(pair.backing, forward ? b : a, toleranceMs);
                CHECK(worstApartMs(pair, forward ? first : second, forward ? second : first, a.sampleRate) <
                      toleranceMs);
            }
        }
}

TEST_CASE("Excerpts at the edges of the file stay inside it and keep their length", "[mashups]")
{
    const auto a = test::music("a", 120);
    // The whole song is one excerpt of 48 beats. All marks but the first, or all but the last few, pull it out.
    for (const int pull : {-480, 480})
    {
        CAPTURE(pull);
        auto b = test::music("b", 120, "8A", test::Beat::Steady, 48);
        for (std::size_t i = 0; i < b.beats.beats.size(); ++i)
            b.beats.beats[i] = static_cast<std::int64_t>(i) * 24000 + (i ? pull : 0);
        b.beats.downbeats.clear();
        for (std::size_t i = 0; i < b.beats.beats.size(); i += 4)
            b.beats.downbeats.push_back(b.beats.beats[i]);
        b.durationSamples = 48 * 24000;
        b.grid = deejai::media::buildBeatGrid(b.beats, b.keyEnergy.energy, b.durationSamples, b.sampleRate);
        const MashupSong songs[]{{id(1), &a}, {id(2), &b}};
        const auto pairs = suggestMashups(songs);
        REQUIRE(pairs.size() == 2);
        for (const auto &pair : pairs)
        {
            const auto &excerpt = pair.voice.mediaId == id(2) ? pair.voice : pair.backing;
            CHECK(excerpt.startSample == 0);
            CHECK(excerpt.endSample == b.durationSamples);
        }
    }
}

TEST_CASE("A beat that is late in every bar does not pull the excerpt away from the others", "[mashups]")
{
    // The third beat of each bar comes 60 ms late. Counting it would move the cut by 15 ms.
    const auto a = test::music("a", 70.7, "8A", test::Beat::Uneven);
    const auto b = test::music("b", 72.9, "8A");
    const MashupSong songs[]{{id(1), &a}, {id(2), &b}};
    const auto pairs = suggestMashups(songs);
    REQUIRE(pairs.size() == 2);
    for (const auto &pair : pairs)
    {
        checkExcerpt(pair.voice, pair.voice.mediaId == id(1) ? a : b);
        checkExcerpt(pair.backing, pair.backing.mediaId == id(1) ? a : b);
    }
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

TEST_CASE("A chosen pair gets the suggestion of its direction, or what keeps the two apart", "[mashups]")
{
    const auto song = test::music("song", 120, "8B");
    const auto copy = song;
    const auto near = test::music("near", 126, "3B");
    const MashupSong fitting[]{{id(1), &song}, {id(2), &near}};
    const auto pairs = suggestMashups(fitting);
    REQUIRE(pairs.size() == 2);
    for (const auto &pair : pairs)
    {
        const bool forward = pair.voice.mediaId == id(1);
        const auto chosen = matchMashup(fitting[forward ? 0 : 1], fitting[forward ? 1 : 0]);
        REQUIRE(std::holds_alternative<MashupSuggestion>(chosen));
        CHECK(std::get<MashupSuggestion>(chosen) == pair);
    }

    const auto uncertain = test::music("uncertain", 120, "8B", test::Beat::None);
    const auto noKey = test::music("no key", 120, "");
    const auto shortSong = test::music("short", 120, "8B", test::Beat::Steady, 39);
    const auto distant = test::music("distant", 90, "8B");
    const auto clashing = test::music("clashing", 120, "9A");
    // The excerpt of 20 s of the base takes 40 beats of the voice, which are 19 s at 126 BPM.
    const auto barelyEnough = test::music("barely enough", 120, "8B", test::Beat::Steady, 40);
    using enum MashupObstacle;
    struct Case
    {
        const AudioAnalysis &voice, &backing;
        MashupRefusal refusal;
    };
    const Case cases[]{{song, copy, {SameSong}},
                       {uncertain, song, {NoSteadyBeat, id(1)}},
                       {song, uncertain, {NoSteadyBeat, id(2)}},
                       {song, noKey, {NoKey, id(2)}},
                       {shortSong, song, {TooShort, id(1)}},
                       {song, distant, {SpeedsTooFar}},
                       {song, clashing, {KeysClash}},
                       {near, barelyEnough, {LengthsDiffer}}};
    for (const auto &[voice, backing, refusal] : cases)
    {
        CAPTURE(voice.audioSha256, backing.audioSha256);
        const MashupSong chosen[]{{id(1), &voice}, {id(2), &backing}};
        const auto answer = matchMashup(chosen[0], chosen[1]);
        REQUIRE(std::holds_alternative<MashupRefusal>(answer));
        CHECK(std::get<MashupRefusal>(answer) == refusal);
        CHECK(std::get<MashupRefusal>(matchBridge(chosen[0], chosen[1], kAnyVoice)) == refusal);
        CHECK(std::ranges::none_of(suggestMashups(chosen),
                                   [](const MashupSuggestion &pair) { return pair.voice.mediaId == id(1); }));
    }
    CHECK(std::get<MashupRefusal>(matchMashup(fitting[0], fitting[0])) == MashupRefusal{SameSong});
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
    // Also when the last one comes in the middle of a round.
    for (const std::size_t limit : {0, 1, 3, 12, 13})
        CHECK(std::ranges::equal(suggestMashups(songs, limit), pairs | std::views::take(limit)));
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

TEST_CASE("The quick answer about tempo and key is the one of the whole match", "[mashups]")
{
    const std::vector analyses{test::music("a", 120, "8B"), test::music("b", 124, "3B"), test::music("c", 60, "10B"),
                               test::music("d", 150, "8B"), test::music("e", 120, "11A")};
    for (const auto &voice : analyses)
        for (const auto &base : analyses)
            if (&voice != &base)
            {
                const auto whole = matchMashup({id(1), &voice}, {id(2), &base});
                const auto *fits = std::get_if<MashupSuggestion>(&whole);
                CHECK(voiceShift(voice, base) == (fits ? std::optional(fits->reason.voiceSemitones) : std::nullopt));
            }
    auto unsteady = analyses[0], noKey = analyses[0];
    unsteady.grid.confidence.pattern = deejai::media::BeatPattern::TempoChanges;
    noKey.keyEnergy.key.reset();
    CHECK_FALSE(voiceShift(unsteady, analyses[0]));
    CHECK_FALSE(voiceShift(analyses[0], noKey));
}

TEST_CASE("A bridge is near the end of the first song and the start of the second one", "[mashups]")
{
    // Blocks start at 0.24, 4.24, ... seconds, and each song ends at 80.24.
    auto a = test::music("a", 120, "8B", test::Beat::Steady, 160);
    auto b = test::music("b", 120, "8B", test::Beat::Steady, 160);
    const MashupSong first{id(1), &a}, second{id(2), &b};
    const auto bridge = [&](const VoiceCost &cost) {
        const auto answer = matchBridge(first, second, cost);
        REQUIRE(std::holds_alternative<MashupSuggestion>(answer));
        return std::get<MashupSuggestion>(answer);
    };
    const auto refusal = [&](const VoiceCost &cost) {
        const auto answer = matchBridge(first, second, cost);
        REQUIRE(std::holds_alternative<MashupRefusal>(answer));
        return std::get<MashupRefusal>(answer);
    };
    const auto noPlaceIn = [](const MashupSong &song) { return MashupRefusal{MashupObstacle::NoPlace, song.mediaId}; };
    const auto checkPlaces = [&](const MashupSuggestion &pair, std::size_t voiceBeat, std::size_t baseBeat, int beats) {
        CHECK(pair.voice == MashupExcerpt{id(1), a.beats.beats[voiceBeat], a.beats.beats[voiceBeat] + beats * 24000});
        CHECK(pair.backing == MashupExcerpt{id(2), b.beats.beats[baseBeat], b.beats.beats[baseBeat] + beats * 24000});
    };
    checkPlaces(bridge(kAnyVoice), 112, 0, 48);
    CHECK(bridge(kAnyVoice).reason == std::get<MashupSuggestion>(matchMashup(first, second)).reason);

    SECTION("But neither in an ending that fades nor in a quiet introduction")
    {
        setLevel(a, 70, 81, -30);
        setLevel(b, 0, 10, -30);
        checkPlaces(bridge(kAnyVoice), 104, 8, 48);
    }
    SECTION("And where someone sings, once the voice is separated")
    {
        const auto cost = [&](const std::vector<EnergyPoint> &vocals) -> VoiceCost {
            return [&a, vocals](const MashupExcerpt &voice) { return missingVoice(voice, vocals, a); };
        };
        checkPlaces(bridge(cost(sungIn(a, {{10, 66}}))), 88, 0, 48);
        // With no good place, the one where the least is missing.
        const auto sparse = sungIn(a, {{8, 12}, {20, 24}, {32, 36}, {44, 48}, {56, 60}, {68, 72}});
        double least = std::numeric_limits<double>::infinity();
        const auto pair = bridge([&](const MashupExcerpt &voice) {
            const auto missing = missingVoice(voice, sparse, a);
            least = std::min(least, missing.value_or(least));
            return missing;
        });
        CHECK(least > 0);
        CHECK(missingVoice(pair.voice, sparse, a) == least);
        CHECK(refusal(cost(sungIn(a, {}))) == noPlaceIn(first));
        // Only the end of the song was separated.
        auto end = sungIn(a, {{0, 81}});
        std::erase_if(end, [&](const EnergyPoint &window) { return window.startSample < 50 * a.sampleRate; });
        checkPlaces(bridge(cost(end)), 112, 0, 48);
        std::erase_if(end, [&](const EnergyPoint &window) { return window.startSample < 65 * a.sampleRate; });
        CHECK(refusal(cost(end)) == noPlaceIn(first));
    }
    SECTION("Even if only a shorter one still fits")
    {
        const auto after = [&](double seconds) -> VoiceCost {
            return [&a, seconds](const MashupExcerpt &voice) {
                return voice.startSample >= seconds * a.sampleRate ? std::optional(0.0) : std::nullopt;
            };
        };
        checkPlaces(bridge(after(57)), 120, 0, 40);
        CHECK(refusal(after(61)) == noPlaceIn(first));
    }
    SECTION("And each song also plays alone for a while")
    {
        // 26 s have room for a mashup, but not for 8 s more.
        const auto brief = test::music("brief", 120, "8B", test::Beat::Steady, 52);
        const MashupSong other{id(3), &brief};
        CHECK(std::holds_alternative<MashupSuggestion>(matchMashup(other, second)));
        CHECK(std::get<MashupRefusal>(matchBridge(other, second, kAnyVoice)) == noPlaceIn(other));
        CHECK(std::get<MashupRefusal>(matchBridge(first, other, kAnyVoice)) == noPlaceIn(other));
    }
}

TEST_CASE("The voice of a bridge ends where the person chose, or as soon before that as its bars allow", "[mashups]")
{
    // Blocks start at 0.24, 4.24, ... seconds, and each song ends at 80.24.
    auto a = test::music("a", 120, "8B", test::Beat::Steady, 160);
    const auto b = test::music("b", 120, "8B", test::Beat::Steady, 160);
    const MashupSong first{id(1), &a}, second{id(2), &b};
    const auto at = [&](double seconds) { return std::llround(seconds * a.sampleRate); };
    const auto until = [&](double seconds, const VoiceCost &cost = kAnyVoice, bool isShort = false) {
        return matchBridge(first, second, cost, {at(seconds), isShort});
    };
    const auto voiceOf = [](const auto &answer) {
        REQUIRE(std::holds_alternative<MashupSuggestion>(answer));
        return std::get<MashupSuggestion>(answer).voice;
    };
    const auto voice = [&](int beat, int beats) {
        const auto start = a.beats.beats[static_cast<std::size_t>(beat)];
        return MashupExcerpt{id(1), start, start + beats * 24000};
    };
    // From 36.24 to 60.24 s, the usual length. Exactly there also counts.
    CHECK(voiceOf(until(61)) == voice(72, 48));
    CHECK(voiceOf(until(60.24)) == voice(72, 48));
    // Of another length when that one ends closer.
    const auto closer = voiceOf(until(62.5));
    CHECK(closer.endSample == at(62.24));
    // The base is the one of any other bridge.
    CHECK(std::get<MashupSuggestion>(until(61)).backing ==
          std::get<MashupSuggestion>(matchBridge(first, second, kAnyVoice)).backing);

    SECTION("Never after it, wherever that is")
    {
        for (double second = 29; second < 81; second += 0.7)
        {
            CAPTURE(second);
            const auto sung = voiceOf(until(second));
            CHECK(sung.endSample <= at(second));
            // The bars last 2 s.
            CHECK(sung.endSample > at(second - 2));
            CHECK(sung.startSample >= at(kMinAloneSeconds));
            checkExcerpt(sung, a);
        }
    }
    SECTION("Also in a part that the app would not choose, because it is quiet")
    {
        setLevel(a, 30, 81, -30);
        CHECK(voiceOf(matchBridge(first, second, kAnyVoice)).endSample < at(50));
        CHECK(voiceOf(until(61)) == voice(72, 48));
        // Silence is no music.
        setLevel(a, 50, 55, -90);
        CHECK(voiceOf(until(61)).endSample <= at(50.5));
    }
    SECTION("But not where nobody sings")
    {
        // It ends with the singing, but for a rest that any song has.
        const auto vocals = sungIn(a, {{0, 40}});
        CHECK(voiceOf(until(75, [&](const MashupExcerpt &place) {
                  return missingVoice(place, vocals, a);
              })).endSample == at(44.24));
        // Two seconds without a voice are better than ending four seconds before that point.
        const auto nearly = sungIn(a, {{0, 37}, {43, 81}});
        CHECK(voiceOf(until(61, [&](const MashupExcerpt &place) { return missingVoice(place, nearly, a); })) ==
              voice(80, 40));
    }
    SECTION("And there has to be time for a mashup until then")
    {
        CHECK(voiceOf(until(28.3)) == voice(16, 40));
        for (const double second : {28.2, 20.0, 0.1})
        {
            CAPTURE(second);
            CHECK(std::get<MashupRefusal>(until(second)) == MashupRefusal{MashupObstacle::NoPlace, id(1)});
        }
    }
}

TEST_CASE("A short bridge has as few bars as fit", "[mashups]")
{
    // Blocks start at 0.24, 4.24, ... seconds, and each song ends at 80.24.
    const auto a = test::music("a", 120, "8B", test::Beat::Steady, 160);
    const auto b = test::music("b", 120, "8B", test::Beat::Steady, 160);
    const MashupSong first{id(1), &a}, second{id(2), &b};
    const auto beatsOf = [](const MashupExcerpt &excerpt) {
        return static_cast<double>(excerpt.endSample - excerpt.startSample) / 24000;
    };
    const auto shortOne = [&](const VoiceCost &cost, std::optional<std::int64_t> until = {}) {
        const auto answer = matchBridge(first, second, cost, {until, true});
        REQUIRE(std::holds_alternative<MashupSuggestion>(answer));
        return std::get<MashupSuggestion>(answer);
    };
    // 20 s instead of 24. It still is at the end of the song.
    const auto shortest = shortOne(kAnyVoice);
    CHECK(shortest.voice == MashupExcerpt{id(1), a.beats.beats[120], a.beats.beats[120] + 40 * 24000});
    CHECK(beatsOf(shortest.backing) == 40);

    // At most 24 s when only those have a voice, and more only when nothing shorter has one.
    const auto atLeast = [&](int beats) -> VoiceCost {
        return [&beatsOf, beats](const MashupExcerpt &voice) {
            return beatsOf(voice) >= beats ? std::optional(0.0) : std::nullopt;
        };
    };
    CHECK(beatsOf(shortOne(atLeast(46)).voice) == 48);
    CHECK(beatsOf(shortOne(atLeast(50)).voice) == 52);
    // A long one is no better for having more voice.
    const VoiceCost longer = [&](const MashupExcerpt &voice) { return 60 - beatsOf(voice); };
    CHECK(beatsOf(shortOne(longer).voice) == 48);

    // Together with the end that the person chose.
    const auto until = std::llround(61.0 * a.sampleRate);
    CHECK(shortOne(kAnyVoice, until).voice == MashupExcerpt{id(1), a.beats.beats[80], a.beats.beats[80] + 40 * 24000});

    // At 100 BPM no whole bars last 20 s.
    const auto slow = test::music("slow", 100, "8B", test::Beat::Steady, 160);
    const auto slower = test::music("slower", 100, "8B", test::Beat::Steady, 160);
    const auto pair = std::get<MashupSuggestion>(matchBridge({id(3), &slow}, {id(4), &slower}, kAnyVoice, {{}, true}));
    CHECK(pair.backing.endSample - pair.backing.startSample == 36 * 28800);
}

TEST_CASE("Two songs without a bridge get the real reason", "[mashups]")
{
    using enum MashupObstacle;
    const auto refusal = [](const AudioAnalysis &voice, const AudioAnalysis &backing) {
        const auto answer = matchBridge({id(1), &voice}, {id(2), &backing}, kAnyVoice);
        REQUIRE(std::holds_alternative<MashupRefusal>(answer));
        return std::get<MashupRefusal>(answer);
    };
    // 28 s that leave a base of only 20 s. Those 40 beats are 19 s of a voice at 126 BPM.
    const auto shortBase = test::music("short base", 120, "8B", test::Beat::Steady, 56);
    const auto fast = test::music("fast", 126, "8B", test::Beat::Steady, 160);
    CHECK(refusal(fast, shortBase) == MashupRefusal{LengthsDiffer});
    // Now the voice has no place of any length.
    const auto brief = test::music("brief", 126, "8B", test::Beat::Steady, 52);
    CHECK(refusal(brief, shortBase) == MashupRefusal{NoPlace, id(1)});
    const auto tooShort = test::music("too short", 120, "8B", test::Beat::Steady, 52);
    CHECK(refusal(fast, tooShort) == MashupRefusal{NoPlace, id(2)});
}

TEST_CASE("The voice is missing for as long as nobody sings beyond the usual rests", "[mashups]")
{
    const auto song = test::music("song", 120, "8B", test::Beat::Steady, 160);
    const auto missing = [&](const std::vector<std::pair<double, double>> &parts) {
        return missingVoice({id(1), 10 * song.sampleRate, 34 * song.sampleRate}, sungIn(song, parts), song);
    };
    CHECK(missing({{0, 81}}) == 0);
    // Up to 4 s between two phrases, or after the last one.
    CHECK(missing({{10, 14}, {18, 22}, {26, 30}}) == 0);
    CHECK(missing({{10, 14}, {20, 28}}) == 4);
    // Only 1 s before the first one.
    CHECK(missing({{11, 34}}) == 0);
    CHECK(missing({{13, 34}}) == 2);
    // A few words are not a voice.
    CHECK_FALSE(missing({{10, 15}}));
    CHECK_FALSE(missing({}));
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

constexpr test::Chord kC{0, 4, 7}, kG{7, 11, 2}, kAm{9, 0, 4}, kF{5, 9, 0}, kCSharp{1, 5, 8}, kSilent{-1, -1, -1};

TEST_CASE("Of two pairs that only differ in the chords, the one whose notes agree comes first and says why",
          "[mashups]")
{
    auto voice = test::music("voice", 120, "8B"), alike = test::music("alike", 120, "8B"),
         apart = test::music("apart", 120, "8B");
    test::setChords(voice, {kC, kG, kAm, kF});
    test::setChords(alike, {kC, kG, kAm, kF});
    // The same chords, but never at the same time.
    test::setChords(apart, {kG, kF, kG, kG});
    const MashupSong songs[]{{id(1), &voice}, {id(2), &apart}, {id(3), &alike}};
    const auto pairs = suggestMashups(songs);
    REQUIRE(pairs.size() == 6);
    CHECK(pairs[0].voice.mediaId == id(1));
    CHECK(pairs[0].backing.mediaId == id(3));
    CHECK_THAT(pairs[0].reason.chords.value(), WithinAbs(1, 1e-6));
    CHECK(pairs[0].reason.text == "Mesmo ritmo e tom. As notas dos dois trechos também combinam.");
    CHECK_FALSE(chordsClash(pairs[0].reason));

    const auto worse = std::get<MashupSuggestion>(matchMashup(songs[0], songs[1]));
    CHECK(worse.reason.chords.value() < 0.5);
    CHECK(worse.score < pairs[0].score);
}

TEST_CASE("Keys that fit do not hide notes that clash", "[mashups]")
{
    auto a = test::music("a", 120, "8B"), b = test::music("b", 120, "8B");
    test::setChords(a, {kC});
    test::setChords(b, {kCSharp});
    const auto pair = std::get<MashupSuggestion>(matchMashup({id(1), &a}, {id(2), &b}));
    // No note in common: (0 - 9/12) / (3 - 9/12).
    CHECK_THAT(pair.reason.chords.value(), WithinAbs(-1.0 / 3, 1e-6));
    CHECK(chordsClash(pair.reason));
    CHECK(pair.reason.text == "Mesmo ritmo e tom, mas as notas dos dois trechos podem se chocar.");
}

TEST_CASE("The chords are compared with the voice already shifted, and at half tempo too", "[mashups]")
{
    // The voice goes up one semitone, from C to C#.
    auto low = test::music("low", 120, "8B"), high = test::music("high", 120, "3B");
    test::setChords(low, {kC});
    test::setChords(high, {kCSharp});
    const auto shifted = std::get<MashupSuggestion>(matchMashup({id(1), &low}, {id(2), &high}));
    REQUIRE(shifted.reason.voiceSemitones == 1);
    CHECK_THAT(shifted.reason.chords.value(), WithinAbs(1, 1e-6));
    CHECK(shifted.reason.text == "O tom combina se a voz subir um pouco. As notas dos dois trechos também combinam.");
    const auto back = std::get<MashupSuggestion>(matchMashup({id(2), &high}, {id(1), &low}));
    REQUIRE(back.reason.voiceSemitones == -1);
    CHECK_THAT(back.reason.chords.value(), WithinAbs(1, 1e-6));

    // One bar of the slow song has two of the fast one. Each chord lasts as long in both.
    auto slow = test::music("slow", 70, "8B"), fast = test::music("fast", 140, "8B", test::Beat::Steady, 192);
    test::setChords(slow, {kC, kG});
    test::setChords(fast, {kC, kC, kG, kG});
    for (const bool sungSlow : {true, false})
    {
        CAPTURE(sungSlow);
        const MashupSong one{id(3), &slow}, other{id(4), &fast};
        const auto pair = std::get<MashupSuggestion>(sungSlow ? matchMashup(one, other) : matchMashup(other, one));
        CHECK_THAT(pair.reason.chords.value(), WithinAbs(1, 1e-6));
    }
}

TEST_CASE("Without clear notes in most of the excerpt, the chords change neither the order nor the words", "[mashups]")
{
    const auto plain = test::music("a", 120, "8B");
    auto a = plain, b = test::music("b", 120, "8B");
    test::setChords(a, {kC});
    test::setChords(b, {kCSharp, kSilent, kSilent, kSilent});
    const auto pair = std::get<MashupSuggestion>(matchMashup({id(1), &a}, {id(2), &b}));
    CHECK_FALSE(pair.reason.chords);
    CHECK_FALSE(chordsClash(pair.reason));
    CHECK(pair == std::get<MashupSuggestion>(matchMashup({id(1), &plain}, {id(2), &b})));
    CHECK(pair.reason.text == "Mesmo ritmo e tom.");
}

TEST_CASE("A bridge tells about the notes of its own excerpts, not of the loudest ones", "[mashups]")
{
    auto a = test::music("a", 120, "8B", test::Beat::Steady, 240), b = test::music("b", 120, "8B");
    test::setChords(a, {kC});
    test::setChords(b, {kC});
    // The end of the first song, where the bridge takes the voice from, has other notes. Its loudest part is before.
    for (auto &bar : a.harmony)
        if (bar.startSample > a.durationSamples / 2)
        {
            bar.chroma = {};
            for (const int note : kCSharp)
                bar.chroma[static_cast<std::size_t>(note)] = 1.0 / 3;
        }
    setLevel(a, 0, 40, -10);
    const MashupSong first{id(1), &a}, second{id(2), &b};
    const auto loudest = std::get<MashupSuggestion>(matchMashup(first, second));
    const auto bridge = std::get<MashupSuggestion>(matchBridge(first, second, kAnyVoice));
    CHECK_FALSE(chordsClash(loudest.reason));
    CHECK(chordsClash(bridge.reason));
    CHECK(bridge.score < loudest.score);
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
        test::setChords(analyses.back(), {kC, kG, kAm, kF});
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

TEST_CASE("Recalculating bridge mashups for 52 four-minute songs stays fast", "[mashupPerformance]")
{
    std::vector<AudioAnalysis> analyses;
    std::vector<MashupSong> songs;
    analyses.reserve(52);
    for (unsigned i = 0; i < 52; ++i)
    {
        const int bpm = 120 + static_cast<int>(i % 5);
        analyses.push_back(test::music(id(i), bpm, i % 2 ? "8B" : "3B", test::Beat::Steady, bpm * 4));
        test::setChords(analyses.back(), {kC, kG, kAm, kF});
        songs.push_back({id(i), &analyses.back()});
    }
    double bestAny = 1e9;
    for (int run = 0; run < 3; ++run)
    {
        const auto start = std::chrono::steady_clock::now();
        std::size_t accepted = 0;
        for (std::size_t i = 0; i + 1 < songs.size(); ++i)
            if (std::holds_alternative<MashupSuggestion>(matchBridge(songs[i], songs[i + 1], kAnyVoice)))
                ++accepted;
        const std::chrono::duration<double, std::milli> elapsed = std::chrono::steady_clock::now() - start;
        REQUIRE(accepted == 51);
        bestAny = std::min(bestAny, elapsed.count());
    }
    double bestScan = 1e9;
    for (int run = 0; run < 3; ++run)
    {
        const auto start = std::chrono::steady_clock::now();
        std::size_t checked = 0;
        for (std::size_t i = 0; i + 1 < songs.size(); ++i)
        {
            const auto res = matchBridge(songs[i], songs[i + 1], [&](const MashupExcerpt &) -> std::optional<double> {
                ++checked;
                return {};
            });
            REQUIRE(std::holds_alternative<MashupRefusal>(res));
        }
        const std::chrono::duration<double, std::milli> elapsed = std::chrono::steady_clock::now() - start;
        REQUIRE(checked > 51);
        bestScan = std::min(bestScan, elapsed.count());
    }
    CHECK(bestAny < 100);
    CHECK(bestScan < 200);
}
} // namespace
