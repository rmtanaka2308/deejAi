// Acceptance tests of a transition put in the project (F1-18). What it sounds like is in TransitionSoundTests.cpp.
#include "ClipTime.h"
#include "CommandBus.h"
#include "TestMusic.h"
#include "Timeline.h"
#include "TransitionBuild.h"
#include "TransitionChoices.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <tuple>

namespace
{
using namespace deejai;
using namespace deejai::mix;
using namespace deejai::mix::test;
using enum TransitionType;

constexpr int rate = 48000;
// The analysis marks the beats in steps of 20 ms, so each mark is up to 10 ms from its beat and two are up to 20 ms
// off.
constexpr double markStep = 0.02 * rate;

// The whole file at the start of the project, or wherever the queue left it.
MixSong whole(const media::AudioAnalysis &analysis, double startBeat = 0)
{
    return {{generateId(), generateId(), startBeat, analysis.durationSamples}, {}};
}

BuiltTransition built(const SongToMix &from, const SongToMix &to, double bpm = 120,
                      const std::optional<TransitionWish> &wish = {})
{
    const auto result = buildTransition(from, to, bpm, wish);
    if (const auto *why = std::get_if<std::string>(&result))
        FAIL("Refused: " << *why);
    return std::get<BuiltTransition>(result);
}

std::string refusal(const SongToMix &from, const SongToMix &to, const TransitionWish &wish)
{
    const auto result = buildTransition(from, to, 120, wish);
    return std::holds_alternative<std::string>(result) ? std::get<std::string>(result) : "built";
}

double startOf(const Clip &clip, double bpm)
{
    return startSample(clip.startBeat, rate, bpm);
}
double endOf(const Clip &clip, double bpm)
{
    return startOf(clip, bpm) + static_cast<double>(heardRange(clip).length());
}

// The way the project plays a curve, by a sample of the original of the song that it belongs to.
double levelAt(const MixSong &song, double source, double bpm)
{
    const auto &curve = song.volume;
    const double heard = source / song.clip.speed - static_cast<double>(heardRange(song.clip).start);
    const double beat = (startOf(song.clip, bpm) + heard) * bpm / (60.0 * rate);
    const auto next = std::ranges::find_if(curve, [&](const auto &point) { return point.beat > beat; });
    if (next == curve.begin() || next == curve.end())
        return curve.empty() ? 0 : next == curve.end() ? curve.back().value : next->value;
    const auto &last = *(next - 1);
    return std::lerp(last.value, next->value, (beat - last.beat) / (next->beat - last.beat));
}
} // namespace

TEST_CASE("Without a wish the best transition is built, and with one exactly what was asked", "[build]")
{
    const auto a = music("a", 124), b = music("b", 128.7), clash = music("c", 128.7, "2A"), far = music("d", 101),
               loose = music("e", 120, "8A", Beat::None);
    const SongToMix from{a, whole(a)}, to{b, whole(b)}, distant{far, whole(far)}, unsteady{loose, whole(loose)};
    const auto is = [&](const BuiltTransition &result, TransitionType type, double beats) {
        CAPTURE(result.lengthBeats, beats);
        CHECK(result.type == type);
        CHECK(std::abs(result.lengthBeats - beats) < 0.001);
        // Both songs sound for that many beats of the first one.
        const double shared = endOf(result.outgoing.clip, 120) - startOf(result.incoming.clip, 120);
        CHECK(std::abs(shared - beats * 60 * rate / 124) < markStep);
    };
    // A bass swap still sounds, and is recorded, as a crossfade.
    is(built(from, to), Crossfade, 16);
    is(built(from, {clash, whole(clash)}), Crossfade, 8);
    is(built(from, distant), Fade, 4);
    is(built(from, unsteady), Crossfade, 6.2);
    for (const double beats : {8, 16, 32})
    {
        is(built(from, to, 120, TransitionWish{Crossfade, beats}), Crossfade, beats);
        is(built(from, to, 120, TransitionWish{BassSwap, beats}), Crossfade, beats);
    }
    for (const double beats : {2, 4, 8})
        is(built(from, distant, 120, TransitionWish{Fade, beats}), Fade, beats);
    // The number that came back from the screen as text.
    is(built(from, unsteady, 120, TransitionWish{Crossfade, 6.2000001}), Crossfade, 6.2);

    // What transitionChoices does not offer is refused with the reason that it gives.
    const auto choices = transitionChoices(a, far), short3 = transitionChoices(a, loose);
    CHECK(refusal(from, distant, {Crossfade, 16}) == choices.types.at(Crossfade).blocked);
    CHECK(refusal(from, distant, {Fade, 16}) == choices.types.at(Fade).reason);
    CHECK(refusal(from, to, {Fade, 4}) == transitionChoices(a, b).types.at(Fade).blocked);
    CHECK(refusal(from, unsteady, {Crossfade, 8}) == short3.types.at(Crossfade).reason);
    CHECK(refusal(from, to, {Crossfade, 12}) == "Esta troca não tem essa duração.");
    CHECK(refusal(from, to, {Cut, 4}) == "Esta troca não tem essa duração.");
    for (const double bpm : {0.0, kMinBpm / 2, 2 * kMaxBpm})
        CHECK_THROWS_AS(buildTransition(from, to, bpm), std::invalid_argument);
}

TEST_CASE("In a cut the next song enters on the beat where the block of the first one ends", "[build]")
{
    const auto a = music("a", 124);
    const auto [bpm, beat, speed] = GENERATE(std::tuple{128.7, Beat::Steady, 124 / 128.7},
                                             std::tuple{101.0, Beat::Steady, 1.0}, std::tuple{120.0, Beat::None, 1.0});
    CAPTURE(bpm);
    const auto b = music("b", bpm, "8A", beat);
    const auto result = built({a, whole(a)}, {b, whole(b)}, 120, TransitionWish{Cut, 0});
    const auto &out = result.outgoing.clip, &in = result.incoming.clip;
    CHECK(result.type == Cut);
    CHECK(result.lengthBeats == 0);
    CHECK((out.fadeOutBeats == 0 && in.fadeInBeats == 0));
    CHECK(std::abs(in.speed - speed) < 0.004);
    CHECK(std::abs(startOf(in, 120) - endOf(out, 120)) < markStep);
    CHECK(std::abs(startOf(in, 120) - beatSecond(96, 124) * rate) < markStep);
    CHECK(std::abs(in.sourceOffsetSamples - (beat == Beat::Steady ? beatSecond(0, bpm) * rate : 0)) <= markStep / 2);
}

TEST_CASE("Songs without a reliable beat get the same numbers as the Sala uses today", "[build]")
{
    const double bpm = GENERATE(20.0, 120.0, 300.0);
    const auto [first, second] =
        GENERATE(std::pair{100.0, 90.0}, std::pair{2.0, 90.0}, std::pair{100.0, 1.00001}, std::pair{5.5, 3.30001});
    CAPTURE(bpm, first, second);
    media::AudioAnalysis nobodyKnows{.sampleRate = rate};
    room::Timeline timeline{rate, bpm, {}};
    for (const double seconds : {first, second})
    {
        const auto samples = std::llround(seconds * rate);
        timeline.songs.push_back(
            {.clip = {generateId(), generateId(), 0, samples}, .fileSamples = samples, .end = samples});
    }
    // The first file ends in silence, which the Sala skips.
    room::arrange(timeline, 0, room::momentAt(0, false, rate), [&](const auto &song) -> std::optional<std::int64_t> {
        return song.clip.id == timeline.songs[0].clip.id ? std::optional(song.fileSamples * 9 / 10) : std::nullopt;
    });
    const auto &out = timeline.songs[0].clip, &in = timeline.songs[1].clip;
    REQUIRE(in.fadeInBeats > 0);
    auto from = out, to = in;
    from.fadeOutBeats = to.fadeInBeats = 0;
    // Where another transition left it.
    to.startBeat = 7;
    to.speed = 1.05;
    const auto result = built({nobodyKnows, {from, {}}}, {nobodyKnows, {to, {}}}, bpm);
    CHECK(result.outgoing.clip == out);
    CHECK(result.incoming.clip == in);
    CHECK(result.type == Crossfade);
    CHECK(result.lengthBeats > 0);
}

TEST_CASE("The project takes the result as it is, and building it again changes nothing", "[build]")
{
    const double bpm = GENERATE(20.0, 123.4, 300.0);
    const auto [bpmB, beat] =
        GENERATE(std::pair{118.0, Beat::Steady}, std::pair{90.0, Beat::Steady}, std::pair{120.0, Beat::None});
    CAPTURE(bpm, bpmB);
    // The audio stops before the last beat is over.
    auto a = music("a", 126);
    a.durationSamples -= rate / 5;
    a.grid = media::buildBeatGrid(a.beats, a.keyEnergy.energy, a.durationSamples, rate);
    const auto b = music("b", bpmB, "8A", beat);
    const double toBeats = bpm / 60;
    CommandBus bus;
    REQUIRE(bus.execute(SetProjectTempoCommand{bpm}));
    std::vector<Id> tracks;
    // Both have a curve that the person drew, and the first one already plays slower.
    std::vector<MixSong> songs{
        {{generateId(), generateId(), quantizeDouble(1.7 * toBeats), a.durationSamples - 9000, 9000},
         {{5 * toBeats, -3}, {20 * toBeats, -6}}},
        {{generateId(), generateId(), quantizeDouble(3 * toBeats), b.durationSamples},
         {{1 * toBeats, -20}, {10 * toBeats, -9}, {28 * toBeats, -2}, {33 * toBeats, -4}}}};
    songs[0].clip.speed = quantizeDouble(120.0 / 126);
    for (auto &song : songs)
    {
        for (auto &point : song.volume)
            point.beat = quantizeDouble(point.beat);
        const auto &clip = song.clip;
        tracks.push_back(generateId());
        REQUIRE(bus.executeGroup(
            "", {ImportMediaCommand{clip.mediaId, "a.wav", "sha256:a", clip.sourceOffsetSamples + clip.lengthSamples},
                 AddTrackCommand{tracks.back(), "Song"},
                 CreateClipCommand{clip.id, tracks.back(), clip.mediaId, clip.startBeat, clip.sourceOffsetSamples,
                                   clip.lengthSamples, 0, 0, clip.speed},
                 AddAutomationPointsCommand{tracks.back(), "volumeDb", song.volume}}));
    }
    const auto result = built({a, songs[0]}, {b, songs[1]}, bpm);
    const auto put = [&](const MixSong &song, const Id &track) {
        const auto &clip = song.clip;
        const auto done = bus.executeGroup(
            "",
            {SetClipFadesCommand{clip.id, 0, 0}, SetClipSpeedCommand{clip.id, clip.speed},
             TrimClipCommand{clip.id, clip.startBeat, clip.sourceOffsetSamples, clip.lengthSamples},
             SetClipFadesCommand{clip.id, clip.fadeInBeats, clip.fadeOutBeats},
             ClearAutomationCommand{track, "volumeDb"}, AddAutomationPointsCommand{track, "volumeDb", song.volume}});
        CAPTURE(done.error ? done.error->message : "");
        CHECK(done);
    };
    put(result.outgoing, tracks[0]);
    put(result.incoming, tracks[1]);
    CHECK(bus.execute(
        SetTransitionInfoCommand{generateId(), result.type, songs[0].clip.id, songs[1].clip.id, result.lengthBeats}));
    std::vector<MixSong> stored;
    for (const auto &track : bus.snapshot().tracks)
        stored.push_back({track.clips.front(), track.automation.front().points});
    CHECK(stored[0] == result.outgoing);
    CHECK(stored[1] == result.incoming);

    const auto again = built({a, stored[0]}, {b, stored[1]}, bpm);
    CHECK(again.outgoing == result.outgoing);
    CHECK(again.incoming == result.incoming);
    CHECK(again.type == result.type);
    CHECK(again.lengthBeats == result.lengthBeats);

    // Outside of the passage the curves of the person stay on the same music, even in the song that moved.
    for (double second = 0.5; second < 36; second += 0.5)
        CHECK(std::abs(levelAt(result.outgoing, second * rate, bpm) - levelAt(songs[0], second * rate, bpm)) < 0.001);
    for (double second = 4; second < 45; second += 0.5)
        CHECK(std::abs(levelAt(result.incoming, second * rate, bpm) - levelAt(songs[1], second * rate, bpm)) < 0.001);
}

TEST_CASE("A passage takes at most half of each song", "[build]")
{
    // The short song would still be entering when it had to leave.
    const auto a = music("a", 124), brief = music("b", 124, "8A", Beat::Steady, 24);
    const bool leaves = GENERATE(true, false);
    const SongToMix from{leaves ? brief : a, whole(leaves ? brief : a)},
        to{leaves ? a : brief, whole(leaves ? a : brief)};
    const auto result = built(from, to);
    CHECK(result.type == Crossfade);
    CHECK(std::abs(endOf(result.outgoing.clip, 120) - startOf(result.incoming.clip, 120) - 3 * rate) <= 1);
    // Nothing is left of the transition that did not fit.
    CHECK(result.outgoing.clip.lengthSamples == from.song.clip.lengthSamples);
    CHECK(result.incoming.clip.sourceOffsetSamples == 0);
    CHECK(result.incoming.clip.lengthSamples == to.song.clip.lengthSamples);
    CHECK(refusal(from, to, {Crossfade, 16}) == (leaves ? "A música atual é curta demais para esta troca."
                                                        : "A próxima música é curta demais para esta troca."));
    CHECK(built(from, to, 120, TransitionWish{Crossfade, 8}).lengthBeats == 8);
}
