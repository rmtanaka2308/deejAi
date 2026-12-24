// Acceptance tests of a transition put in the project (F1-18). What it sounds like is in TransitionSoundTests.cpp.
#include "ClipTime.h"
#include "CommandBus.h"
#include "TestMusic.h"
#include "TransitionBuild.h"
#include "TransitionChoices.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <random>
#include <set>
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
                      const std::optional<TransitionWish> &wish = {}, const std::optional<std::int64_t> &point = {})
{
    const auto result = buildTransition(from, to, bpm, wish, point);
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

// The way the project plays a curve.
double levelAt(const std::vector<AutomationPoint> &curve, double beat)
{
    const auto next = std::ranges::find_if(curve, [&](const auto &point) { return point.beat > beat; });
    if (next == curve.begin() || next == curve.end())
        return curve.empty() ? 0 : next == curve.end() ? curve.back().value : next->value;
    const auto &last = *(next - 1);
    return std::lerp(last.value, next->value, (beat - last.beat) / (next->beat - last.beat));
}

// Where a sample of the original of a song sounds, in beats of the project.
double beatOf(const Clip &clip, double source, double bpm)
{
    const double heard = source / clip.speed - static_cast<double>(heardRange(clip).start);
    return (startOf(clip, bpm) + heard) * bpm / (60.0 * rate);
}

// The lowest gain that the EQ accepts.
constexpr double held = -48;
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
        // Only the songs that hold their bass need an EQ.
        CHECK(result.outgoing.bass.empty() == (type != BassSwap));
        CHECK(result.incoming.bass.empty() == (type == Crossfade));
    };
    is(built(from, to), BassSwap, 16);
    is(built(from, {clash, whole(clash)}), BassSwap, 8);
    is(built(from, distant), Fade, 4);
    is(built(from, unsteady), Crossfade, 6.2);
    for (const double beats : {8, 16, 32})
    {
        is(built(from, to, 120, TransitionWish{Crossfade, beats}), Crossfade, beats);
        is(built(from, to, 120, TransitionWish{BassSwap, beats}), BassSwap, beats);
    }
    for (const double beats : {2, 4, 8})
        is(built(from, distant, 120, TransitionWish{Fade, beats}), Fade, beats);
    // The number that came back from the screen as text.
    is(built(from, unsteady, 120, TransitionWish{Crossfade, 6.2000001}), Crossfade, 6.2);

    // What transitionChoices does not offer is refused with the reason that it gives.
    const auto choices = transitionChoices(from, distant, 120), short3 = transitionChoices(from, unsteady, 120);
    CHECK(refusal(from, distant, {Crossfade, 16}) == choices.types.at(Crossfade).blocked);
    CHECK(refusal(from, distant, {Fade, 16}) == choices.types.at(Fade).reason);
    CHECK(refusal(from, to, {Fade, 4}) == transitionChoices(from, to, 120).types.at(Fade).blocked);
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
    CHECK((result.outgoing.bass.empty() && result.incoming.bass.empty()));
    CHECK(std::abs(in.speed - speed) < 0.004);
    CHECK(std::abs(startOf(in, 120) - endOf(out, 120)) < markStep);
    CHECK(std::abs(startOf(in, 120) - beatSecond(96, 124) * rate) < markStep);
    CHECK(std::abs(in.sourceOffsetSamples - (beat == Beat::Steady ? beatSecond(0, bpm) * rate : 0)) <= markStep / 2);
}

TEST_CASE("The basses change songs over one beat, and only one is there before and after it", "[build]")
{
    const auto [type, beats] = GENERATE(table<TransitionType, double>(
        {{BassSwap, 8}, {BassSwap, 16}, {BassSwap, 32}, {Fade, 2}, {Fade, 4}, {Fade, 8}}));
    CAPTURE(type, beats);
    const auto a = music("a", 124), b = music("b", type == Fade ? 101 : 128.7);
    auto from = whole(a), to = whole(b);
    // The person had turned both basses up, and left points all over the passage.
    constexpr double turnedUp = 3;
    for (double beat = 0; beat < 300; beat += 0.7)
        for (auto *song : {&from, &to})
            song->bass.push_back({beat, turnedUp});
    // At the tempo of the first song, so everything here counts in its beats.
    const auto result = built({a, from}, {b, to}, 124, TransitionWish{type, beats});
    const auto &[outgoing, outVolume, leaves] = result.outgoing;
    const auto &[incoming, inVolume, enters] = result.incoming;
    constexpr double step = markStep / rate * 124 / 60;
    const double start = incoming.startBeat, end = endOf(outgoing, 124) * 124 / (60.0 * rate);
    const double middle = type == Fade ? end : start + beats / 2;
    if (type == BassSwap)
    {
        CHECK(std::abs(incoming.fadeInBeats - beats / 2) < step);
        CHECK(std::abs(outgoing.fadeOutBeats - beats / 2) < step);
    }
    // How strong a bass is, from 0 to 1.
    const auto strength = [&](const auto &curve, double beat) {
        return std::pow(10, (levelAt(curve, beat) - turnedUp) / 20);
    };
    for (double beat = start; beat < end + 2; beat += 0.1)
    {
        CAPTURE(beat - middle);
        if (beat < middle - 0.5 - step)
            CHECK((levelAt(enters, beat) == held && levelAt(leaves, beat) == turnedUp));
        else if (beat > middle + 0.5 + step)
            CHECK(levelAt(enters, beat) == turnedUp);
        else if (type == BassSwap)
            // Together they are one bass, without a hole. The points may be 0.5 dB, a factor of 0.06, from the shape.
            CHECK(std::abs(strength(enters, beat) + strength(leaves, beat) - 1) < 0.06);
        if (beat < end)
            CHECK((type == Fade || beat < middle + 0.5 + step || levelAt(leaves, beat) == held));
    }
    // The same 0.06, and the step of the marks, which changes this by 0.06 at the steepest point.
    CHECK(std::abs(strength(enters, middle) - 0.5) < 0.12);
    if (type == Fade)
        CHECK(leaves == from.bass);
}

TEST_CASE("A song that entered with its bass held leaves in a bass swap", "[build]")
{
    const double bpm = GENERATE(128.7, 101.0);
    const auto a = music("a", 124), b = music("b", bpm), c = music("c", bpm + 1);
    const auto entry = built({a, whole(a)}, {b, whole(b)});
    const auto exit = built({b, entry.incoming}, {c, whole(c)});
    REQUIRE(entry.type == (bpm == 101 ? Fade : BassSwap));
    REQUIRE(exit.type == BassSwap);
    const auto &song = exit.outgoing;
    CHECK(song.clip.fadeInBeats == entry.incoming.clip.fadeInBeats);
    const double start = song.clip.startBeat, end = endOf(song.clip, 120) * 120 / (60.0 * rate),
                 middle = (start + end) / 2;
    CHECK(levelAt(song.bass, start) == held);
    CHECK(levelAt(song.bass, middle) == 0);
    CHECK(levelAt(song.bass, end) == held);
    for (double beat = start; beat < middle; beat += 0.1)
        CHECK(levelAt(song.bass, beat) == levelAt(entry.incoming.bass, beat));
    // Without the exit, only what the entry left stays.
    CHECK(withoutExit(song, b.durationSamples) == entry.incoming);
    // Either of the two can be built again.
    CHECK(built({a, entry.outgoing}, {b, song}).incoming == song);
    CHECK(built({b, song}, {c, exit.incoming}).outgoing == song);
}

TEST_CASE("Songs without a reliable beat cross for 3 seconds, or for half of the shorter one", "[build]")
{
    const double bpm = GENERATE(20.0, 120.0, 300.0);
    // In samples: what each song plays, and what they share.
    const auto [first, second, shared] =
        GENERATE(std::tuple{4320000, 4320000, 144000}, std::tuple{86400, 4320000, 43200},
                 std::tuple{4800000, 48001, 24000}, std::tuple{237600, 158401, 79200});
    CAPTURE(bpm, first, second);
    const media::AudioAnalysis nobodyKnows{.sampleRate = rate};
    const Clip out{generateId(), generateId(), 0, first};
    // Where another transition left it.
    const Clip in{generateId(), generateId(), 7, second, 0, 0, 0, 1.05};
    const auto result = built({nobodyKnows, {out, {}}}, {nobodyKnows, {in, {}}}, bpm);
    const auto beats = [](int samples, double tempo) { return quantizeDouble(samples * tempo / (60.0 * rate)); };
    auto leaves = out, enters = in;
    leaves.fadeOutBeats = enters.fadeInBeats = beats(shared, bpm);
    enters.startBeat = beats(first - shared, bpm);
    enters.speed = 1;
    CHECK(result.outgoing.clip == leaves);
    CHECK(result.incoming.clip == enters);
    CHECK(result.type == Crossfade);
    // In a song without a tempo the beats are counted as in a new project.
    CHECK(result.lengthBeats == beats(shared, 120));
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
    std::vector<Id> tracks, bassCurves;
    // Both have a curve that the person drew, and the first one already plays slower.
    std::vector<MixSong> songs{
        {{generateId(), generateId(), quantizeDouble(1.7 * toBeats), a.durationSamples - 9000, 9000},
         {{5 * toBeats, -3}, {20 * toBeats, -6}},
         {{8 * toBeats, 2}, {30 * toBeats, -4}}},
        {{generateId(), generateId(), quantizeDouble(3 * toBeats), b.durationSamples},
         {{1 * toBeats, -20}, {10 * toBeats, -9}, {28 * toBeats, -2}, {33 * toBeats, -4}},
         {{2 * toBeats, -5}, {25 * toBeats, 6}}}};
    songs[0].clip.speed = quantizeDouble(120.0 / 126);
    for (auto &song : songs)
    {
        for (auto *curve : {&song.volume, &song.bass})
            for (auto &point : *curve)
                point.beat = quantizeDouble(point.beat);
        const auto &clip = song.clip;
        tracks.push_back(generateId());
        const auto eq = bassEq(generateId());
        bassCurves.push_back(eq.id + ".lowGainDb");
        REQUIRE(bus.executeGroup(
            "", {ImportMediaCommand{clip.mediaId, "a.wav", "sha256:a", clip.sourceOffsetSamples + clip.lengthSamples},
                 AddTrackCommand{tracks.back(), "Song"},
                 CreateClipCommand{clip.id, tracks.back(), clip.mediaId, clip.startBeat, clip.sourceOffsetSamples,
                                   clip.lengthSamples, 0, 0, clip.speed},
                 AddAutomationPointsCommand{tracks.back(), "volumeDb", song.volume},
                 AddEffectCommand{eq.id, tracks.back(), eq.type, eq.params},
                 AddAutomationPointsCommand{tracks.back(), bassCurves.back(), song.bass}}));
        CHECK(bus.snapshot().tracks.back().effects.front() == eq);
    }
    const auto result = built({a, songs[0]}, {b, songs[1]}, bpm);
    const auto put = [&](const MixSong &song, const Id &track, const std::string &bass) {
        const auto &clip = song.clip;
        const auto done = bus.executeGroup(
            "", {SetClipFadesCommand{clip.id, 0, 0}, SetClipSpeedCommand{clip.id, clip.speed},
                 TrimClipCommand{clip.id, clip.startBeat, clip.sourceOffsetSamples, clip.lengthSamples},
                 SetClipFadesCommand{clip.id, clip.fadeInBeats, clip.fadeOutBeats},
                 ClearAutomationCommand{track, "volumeDb"}, AddAutomationPointsCommand{track, "volumeDb", song.volume},
                 ClearAutomationCommand{track, bass}, AddAutomationPointsCommand{track, bass, song.bass}});
        CAPTURE(done.error ? done.error->message : "");
        CHECK(done);
    };
    put(result.outgoing, tracks[0], bassCurves[0]);
    put(result.incoming, tracks[1], bassCurves[1]);
    CHECK(bus.execute(
        SetTransitionInfoCommand{generateId(), result.type, songs[0].clip.id, songs[1].clip.id, result.lengthBeats}));
    std::vector<MixSong> stored;
    for (const auto &track : bus.snapshot().tracks)
    {
        // In alphabetical order, and the name of an id comes before "volumeDb".
        REQUIRE(track.automation.size() == 2);
        stored.push_back({track.clips.front(), track.automation[1].points, track.automation[0].points});
    }
    CHECK(stored[0] == result.outgoing);
    CHECK(stored[1] == result.incoming);

    const auto again = built({a, stored[0]}, {b, stored[1]}, bpm);
    CHECK(again.outgoing == result.outgoing);
    CHECK(again.incoming == result.incoming);
    CHECK(again.type == result.type);
    CHECK(again.lengthBeats == result.lengthBeats);

    // Outside of the passage the curves of the person stay on the same music, even in the song that moved.
    const auto same = [&](auto curve, const MixSong &after, const MixSong &before, double from, double to) {
        for (double second = from; second < to; second += 0.5)
            CHECK(std::abs(levelAt(after.*curve, beatOf(after.clip, second * rate, bpm)) -
                           levelAt(before.*curve, beatOf(before.clip, second * rate, bpm))) < 0.001);
    };
    same(&MixSong::volume, result.outgoing, songs[0], 0.5, 36);
    same(&MixSong::bass, result.outgoing, songs[0], 0.5, 36);
    same(&MixSong::volume, result.incoming, songs[1], 4, 45);
    // The basses change songs half a second later.
    same(&MixSong::bass, result.incoming, songs[1], 5, 45);
}

namespace
{
// Every type of transition from the same song, which already plays slower and without its first moment.
struct Exits
{
    media::AudioAnalysis a = music("a", 124), close = music("b", 118), distant = music("c", 101),
                         unsteady = music("d", 120, "8A", Beat::None);
    MixSong first = whole(a, 3), others[3]{whole(close, 2), whole(distant, 2), whole(unsteady, 2)};
    struct Case
    {
        SongToMix to;
        TransitionWish wish;
    };

    Exits()
    {
        first.clip.speed = 0.96;
        first.clip.sourceOffsetSamples = 9000;
        first.clip.lengthSamples -= 9000;
    }
    std::vector<Case> cases() const
    {
        const SongToMix b{close, others[0]}, c{distant, others[1]}, d{unsteady, others[2]};
        return {{b, {BassSwap, 8}}, {b, {BassSwap, 32}}, {b, {Crossfade, 16}}, {b, {Cut, 0}},
                {c, {Fade, 2}},     {c, {Fade, 8}},      {c, {Cut, 0}},        {d, {Crossfade, 5.952}}};
    }
};
} // namespace

TEST_CASE("A transition can be taken out or replaced by any other, and nothing of it stays", "[build]")
{
    Exits exits;
    const auto &[a, close, distant, unsteady, first, others] = exits;
    // What the person drew is outside of every passage.
    exits.first.volume = {{10, -3}, {40, -6}};
    exits.first.bass = {{12, 2}, {38, -4}};
    for (auto &song : exits.others)
    {
        song.volume = {{60, -2}, {80, 1}};
        song.bass = {{61, 3}, {70, -1}};
    }
    const auto same = [](const MixSong &one, const MixSong &other) {
        CHECK(one.clip == other.clip);
        for (const auto curve : {&MixSong::volume, &MixSong::bass})
            // A curve that moved twice was rounded twice.
            CHECK(std::ranges::equal(one.*curve, other.*curve, [](const auto &point, const auto &expected) {
                return std::abs(point.beat - expected.beat) < 1e-6 && std::abs(point.value - expected.value) < 1e-6;
            }));
    };
    same(withoutExit(first, a.durationSamples), first);
    // The Sala skips the silence at the end.
    CHECK(withoutExit(first, a.durationSamples - rate).clip.lengthSamples == first.clip.lengthSamples - rate);
    for (const auto &[oldSong, oldWish] : exits.cases())
    {
        const auto old = built({a, first}, oldSong, 120, oldWish);
        CAPTURE(static_cast<int>(oldWish.type), oldWish.beats);
        same(withoutExit(old.outgoing, a.durationSamples), first);
        same(withoutEntry(old.incoming, 0, 2, rate, 120), oldSong.song);
        for (const auto &[song, wish] : exits.cases())
        {
            CAPTURE(static_cast<int>(wish.type), wish.beats);
            const auto expected = built({a, first}, song, 120, wish);
            // Only the clip has all of its music back.
            auto leaves = old.outgoing;
            leaves.clip = first.clip;
            const bool sameSong = &oldSong.analysis == &song.analysis;
            const auto result = built({a, leaves}, {song.analysis, sameSong ? old.incoming : song.song}, 120, wish);
            same(result.outgoing, expected.outgoing);
            same(result.incoming, expected.incoming);
        }
    }
}

TEST_CASE("A transition that is taken out leaves only what the person drew", "[build]")
{
    Exits exits;
    // Points all over both songs.
    for (int i = 0; i < 150; ++i)
        for (auto *song : {&exits.first, &exits.others[0], &exits.others[1], &exits.others[2]})
        {
            song->volume.push_back({quantizeDouble(3 + i * 0.7), -1.0 - i % 3});
            song->bass.push_back({quantizeDouble(3 + i * 0.7), 2.0 - i % 4});
        }
    // Every point is on the curve of the person, and only the ones from `from` to `to` may be missing.
    const auto check = [](const MixSong &song, const MixSong &before, double from, double to) {
        CHECK(song.clip == before.clip);
        for (const auto curve : {&MixSong::volume, &MixSong::bass})
        {
            const auto &points = song.*curve;
            for (const auto &[beat, value] : points)
                CHECK(std::abs(levelAt(before.*curve, beat) - value) < 1e-6);
            for (const auto &[beat, value] : before.*curve)
                CHECK(((beat > from && beat < to) ||
                       std::ranges::any_of(points, [&](const auto &p) { return std::abs(p.beat - beat) < 1e-6; })));
        }
    };
    for (const auto &[other, wish] : exits.cases())
    {
        CAPTURE(static_cast<int>(wish.type), wish.beats);
        const auto made = built({exits.a, exits.first}, other, 120, wish);
        const double start = made.incoming.clip.startBeat, end = endOf(made.outgoing.clip, 120) * 2 / rate;
        // A Fade falls for up to 2 beats before the other song enters, and that one rises for half as long again.
        check(withoutExit(made.outgoing, exits.a.durationSamples), exits.first, start - 2.1, end + 0.01);
        check(withoutEntry(made.incoming, 0, 2, rate, 120), other.song, 0, 2 + 1.5 * (end - start) + 1.5);
    }
}

TEST_CASE("A passage takes at most half of each song", "[build]")
{
    // The short song would still be entering when it had to leave.
    const auto a = music("a", 124), brief = music("b", 124, "8A", Beat::Steady, 24);
    const bool leaves = GENERATE(true, false);
    const std::string shortSong = leaves ? "A música atual é curta demais" : "A próxima música é curta demais";
    SongToMix from{leaves ? brief : a, whole(leaves ? brief : a)}, to{leaves ? a : brief, whole(leaves ? a : brief)};
    from.song.bass = to.song.bass = {{2, 3}};
    const auto shorter = built(from, to);
    CHECK((shorter.type == BassSwap && shorter.lengthBeats == 8));
    CHECK(refusal(from, to, {Crossfade, 16}) == shortSong + " para uma troca mais longa.");
    CHECK(built(from, to, 120, TransitionWish{Crossfade, 8}).lengthBeats == 8);

    // Only 14 of its 24 beats play.
    auto &clip = (leaves ? from : to).song.clip;
    const auto rest = std::llround(beatSecond(10, 124) * rate);
    clip.lengthSamples -= rest;
    clip.sourceOffsetSamples = leaves ? rest : 0;
    const auto result = built(from, to);
    CHECK(result.type == Crossfade);
    CHECK(result.outgoing.bass == from.song.bass);
    CHECK((result.incoming.bass.size() == 1 && result.incoming.bass[0].value == 3));
    CHECK(std::abs(endOf(result.outgoing.clip, 120) - startOf(result.incoming.clip, 120) - 3 * rate) <= 1);
    // Nothing is left of the transition that did not fit.
    CHECK(result.outgoing.clip.lengthSamples == from.song.clip.lengthSamples);
    CHECK(result.incoming.clip.sourceOffsetSamples == 0);
    CHECK(result.incoming.clip.lengthSamples == to.song.clip.lengthSamples);
    CHECK(refusal(from, to, {BassSwap, 8}) == shortSong + " para esta troca.");
    CHECK(refusal(from, to, {Crossfade, 8}) == shortSong + " para uma troca mais longa.");
}

namespace
{
// The sample of the project where a beat of music() really sounds.
double placeOf(const Clip &clip, double beat, double songBpm)
{
    return startOf(clip, 120) - static_cast<double>(heardRange(clip).start) +
           (beatSecond(0, songBpm) + beat * 60 / songBpm) * rate / clip.speed;
}

// The first sample of the project where the outgoing song does not sound as before, or where the next one is heard.
double changeOf(const MixSong &before, const BuiltTransition &after)
{
    const auto &[clip, volume, bass] = after.outgoing;
    auto same = before.clip;
    same.lengthSamples = clip.lengthSamples;
    same.fadeOutBeats = clip.fadeOutBeats;
    REQUIRE(same == clip);
    const double fade = endOf(clip, 120) - clip.fadeOutBeats * rate / 2;
    double change = std::min(fade, startOf(after.incoming.clip, 120));
    for (double beat = clip.startBeat; beat < change * 2 / rate; beat += 0.01)
        if (std::abs(levelAt(volume, beat) - levelAt(before.volume, beat)) > 0.001 ||
            std::abs(levelAt(bass, beat) - levelAt(before.bass, beat)) > 0.001)
            change = beat * rate / 2;
    return change;
}

void checkSame(const BuiltTransition &one, const BuiltTransition &other)
{
    CHECK(one.outgoing == other.outgoing);
    CHECK(one.incoming == other.incoming);
    CHECK(one.type == other.type);
    CHECK(one.lengthBeats == other.lengthBeats);
}
} // namespace

TEST_CASE("Asked for early, the next song enters on the next bar and nothing changes before it", "[build]")
{
    const auto [speed, bpm, beat, type, beats] = GENERATE(
        std::tuple{1.0, 128.7, Beat::Steady, BassSwap, 8.0}, std::tuple{0.96, 118.0, Beat::Steady, BassSwap, 8.0},
        std::tuple{1.0, 101.0, Beat::Steady, Fade, 4.0}, std::tuple{0.96, 124.0, Beat::None, Crossfade, 5.952});
    CAPTURE(speed, bpm);
    const auto a = music("a", 124), b = music("b", bpm, "8A", beat);
    auto first = whole(a, 3);
    first.clip.speed = speed;
    // The person drew both curves.
    first.volume = {{10, -3}, {95, -6}};
    first.bass = {{12, 2}, {93, -4}};
    auto second = whole(b);
    const auto usual = built({a, first}, {b, second});
    second.clip.speed = usual.incoming.clip.speed;
    const double bar = placeOf(first.clip, 4, 124) - placeOf(first.clip, 0, 124);
    for (double asked = 36.05; asked < 40; asked += 0.35)
    {
        CAPTURE(asked);
        const auto from = std::llround(placeOf(first.clip, asked, 124));
        // The project already has the usual transition.
        const auto early = built({a, usual.outgoing}, {b, usual.incoming}, 120, {}, from);
        CHECK(early.type == type);
        CHECK(std::abs(early.lengthBeats - beats) < 0.001);
        const double wait = changeOf(first, early) - static_cast<double>(from);
        CHECK(wait > -1);
        if (type == Crossfade)
        {
            CHECK(wait < 1);
            CHECK(std::abs(endOf(early.outgoing.clip, 120) - static_cast<double>(from) - 3 * rate) <= 1);
        }
        else
        {
            CHECK(wait < bar + markStep);
            const double entry = placeOf(first.clip, asked < 39 || type == BassSwap ? 40 : 44, 124);
            CHECK(std::abs(startOf(early.incoming.clip, 120) - entry) < markStep);
        }
        // The next song enters at the same place of its music.
        CHECK(early.incoming.clip.sourceOffsetSamples == usual.incoming.clip.sourceOffsetSamples);

        // What the usual one had left in the songs is gone.
        const auto fresh = built({a, first}, {b, second}, 120, {}, from);
        CHECK(fresh.outgoing.clip == early.outgoing.clip);
        CHECK(fresh.incoming == early.incoming);
        checkSame(built({a, early.outgoing}, {b, early.incoming}, 120, {}, from), early);
        // Without the point the whole song is back, with all that the person drew.
        auto back = early.outgoing;
        back.clip.lengthSamples = first.clip.lengthSamples;
        checkSame(built({a, back}, {b, early.incoming}), usual);
    }
}

TEST_CASE("A cut asked for early happens on the next bar", "[build]")
{
    const auto a = music("a", 124);
    // Without beats to trust it happens at once.
    const auto [bpm, beat, on] = GENERATE(std::tuple{128.7, Beat::Steady, 40.0}, std::tuple{101.0, Beat::Steady, 40.0},
                                          std::tuple{120.0, Beat::None, 37.3});
    CAPTURE(bpm);
    const auto b = music("b", bpm, "8A", beat);
    const auto first = whole(a);
    const auto result =
        built({a, first}, {b, whole(b)}, 120, TransitionWish{Cut, 0}, std::llround(placeOf(first.clip, 37.3, 124)));
    CHECK((result.type == Cut && result.lengthBeats == 0));
    CHECK(std::abs(startOf(result.incoming.clip, 120) - placeOf(first.clip, on, 124)) < markStep);
    CHECK(std::abs(endOf(result.outgoing.clip, 120) - startOf(result.incoming.clip, 120)) <= 1);
}

TEST_CASE("Whoever asks for the next song waits for a bar at most", "[build]")
{
    // The longest waits in seconds, from the point to the entry and to the end of a passage of 8, 16 and 32 beats. The
    // Sala adds the 2 seconds that it needs to edit what plays.
    const auto [bpm, entry, ends] = GENERATE(std::tuple{90.0, 2.67, std::array{8.0, 13.33, 24.0}},
                                             std::tuple{124.0, 1.94, std::array{5.81, 9.68, 17.42}},
                                             std::tuple{174.0, 1.38, std::array{4.14, 6.90, 12.41}});
    const auto a = music("a", bpm), b = music("b", bpm * 1.02);
    const SongToMix from{a, whole(a)}, to{b, whole(b)};
    // Without a wish it is the shortest one.
    const std::optional<TransitionWish> wishes[]{{}, {{BassSwap, 8}}, {{BassSwap, 16}}, {{BassSwap, 32}}};
    for (int i = 0; i < 4; ++i)
    {
        double longest = 0, last = 0;
        for (double asked = 36; asked < 40; asked += 0.1)
        {
            const double point = placeOf(from.song.clip, asked, bpm);
            const auto result = built(from, to, 120, wishes[i], std::llround(point));
            longest = std::max(longest, startOf(result.incoming.clip, 120) - point);
            last = std::max(last, endOf(result.outgoing.clip, 120) - point);
        }
        CAPTURE(bpm, i, longest / rate, last / rate);
        // The 0.1 beats between two points are up to 0.07 s.
        CHECK(std::abs(longest / rate - entry) < 0.08);
        CHECK(std::abs(last / rate - ends[std::max(0, i - 1)]) < 0.08);
    }
}

TEST_CASE("The next song keeps the speed at which its file is ready, wherever the first one leaves", "[build]")
{
    const auto a = music("a", 124), b = music("b", 128.7);
    const auto first = whole(a);
    std::set<double> ready;
    for (const double beats : {8, 16, 32})
    {
        const auto usual = built({a, first}, {b, whole(b)}, 120, TransitionWish{BassSwap, beats});
        const double speed = usual.incoming.clip.speed;
        ready.insert(speed);
        // Later the usual transition is the next one.
        for (double asked = 4.5; asked < 76; asked += 4)
        {
            const auto from = std::llround(placeOf(first.clip, asked, 124));
            CHECK(built({a, usual.outgoing}, {b, usual.incoming}, 120, {}, from).incoming.clip.speed == speed);
        }
    }
    // Each size is measured on other beats, so this is not by chance.
    CHECK(ready.size() == 3);
}

TEST_CASE("Close to the end of the song the usual transition stays, and later there are only 3 seconds", "[build]")
{
    const double bpm = GENERATE(128.7, 101.0);
    CAPTURE(bpm);
    const auto a = music("a", 124), b = music("b", bpm);
    const SongToMix from{a, whole(a)}, to{b, whole(b)};
    const auto usual = built(from, to);
    // The bass swap of 16 beats starts on beat 80, and the fall of 5 on beat 91.
    const double start = usual.type == Fade ? 91 : 80;
    const auto at = [&](double beat) {
        return built(from, to, 120, {}, std::llround(placeOf(from.song.clip, beat, 124)));
    };
    for (const double before : {3.5, 2.0, 0.1})
        checkSame(at(start - before), usual);
    CHECK(startOf(at(start - 5).incoming.clip, 120) < startOf(usual.incoming.clip, 120));
    // No bar with 8 beats after it is left. Less than 3 seconds before the end, the crossfade is what is left.
    for (const auto &[beat, seconds] : {std::pair{89.5, 3.0}, std::pair{94.0, 2 * 60 / 124.0}})
    {
        if (bpm == 101 && beat < start)
            continue;
        const auto late = at(beat);
        CHECK(late.type == Crossfade);
        CHECK(std::abs(startOf(late.incoming.clip, 120) - placeOf(from.song.clip, beat, 124)) <= 1);
        CHECK(std::abs(endOf(late.outgoing.clip, 120) - startOf(late.incoming.clip, 120) - seconds * rate) <= 1);
        CHECK(late.outgoing.bass.empty());
    }
}

TEST_CASE("Where the song has no steady bars, the 3 seconds start at once", "[build]")
{
    auto a = music("a", 124);
    // A break in the middle, from about beat 30 to beat 60.
    for (auto &window : a.keyEnergy.energy)
        if (window.startSample > 15 * rate && window.startSample < 29 * rate)
            window.rmsDbfs = -45;
    a.grid = media::buildBeatGrid(a.beats, a.keyEnergy.energy, a.durationSamples, rate);
    const auto b = music("b", GENERATE(128.7, 101.0));
    const SongToMix from{a, whole(a)}, to{b, whole(b)};
    CHECK(built(from, to).type != Crossfade);
    const auto result = built(from, to, 120, {}, 20 * rate);
    CHECK(result.type == Crossfade);
    CHECK(result.incoming.clip.speed == 1);
    CHECK(std::abs(startOf(result.incoming.clip, 120) - 20 * rate) <= 1);
    CHECK(std::abs(endOf(result.outgoing.clip, 120) - 23 * rate) <= 1);
}

TEST_CASE("A song that is still entering is whole before it leaves", "[build]")
{
    const double bpm = GENERATE(128.7, 101.0);
    CAPTURE(bpm);
    const auto a = music("a", 124), b = music("b", bpm), c = music("c", bpm + 1);
    const auto entry = built({a, whole(a)}, {b, whole(b)});
    const auto &song = entry.incoming;
    REQUIRE(entry.type == (bpm == 101 ? Fade : BassSwap));
    // After the last change of the entry: the first song is over, and the volume and the bass are up.
    double ready = endOf(entry.outgoing.clip, 120);
    for (const auto *curve : {&song.volume, &song.bass})
        if (!curve->empty())
            ready = std::max(ready, curve->back().beat * rate / 2);
    for (double from = startOf(song.clip, 120) - rate; from < ready; from += rate / 2.0)
    {
        const auto exit = built({b, song}, {c, whole(c)}, 120, {}, std::llround(from));
        CHECK(exit.type == BassSwap);
        const double change = changeOf(song, exit);
        CHECK(change > ready - 1);
        CHECK(change < ready + 4 * 60 * rate / bpm / song.clip.speed + markStep);
    }
}

TEST_CASE("The bass that enters last is up before the song leaves, even without beats to wait for", "[build]")
{
    // The second song is so much faster that its volume is up before its bass.
    const auto a = music("a", 124), b = music("b", 168), c = music("c", 120, "8A", Beat::None);
    const auto entry = built({a, whole(a)}, {b, whole(b)});
    const auto &song = entry.incoming;
    REQUIRE(entry.type == Fade);
    REQUIRE(song.bass.back().beat > song.volume.back().beat);
    const auto exit = built({b, song}, {c, whole(c)}, 120, {}, std::llround(startOf(song.clip, 120)));
    CHECK(exit.type == Crossfade);
    CHECK(std::abs(startOf(exit.incoming.clip, 120) - song.bass.back().beat * rate / 2) <= 1);
}

TEST_CASE("A song that has played little may leave early, but one that plays little may not enter in rhythm", "[build]")
{
    const auto a = music("a", 124), b = music("b", 128.7), brief = music("b", 128.7, "8A", Beat::Steady, 14);
    const auto first = whole(a);
    const auto from = std::llround(placeOf(first.clip, 0.5, 124));
    // It leaves on beats 4 to 12, more than half of what it plays.
    const auto result = built({a, first}, {b, whole(b)}, 120, {}, from);
    CHECK((result.type == BassSwap && result.lengthBeats == 8));
    CHECK(std::abs(startOf(result.incoming.clip, 120) - placeOf(first.clip, 4, 124)) < markStep);
    CHECK(built({a, first}, {brief, whole(brief)}, 120, {}, from).type == Crossfade);
}

TEST_CASE("What transitionChoices offers can be built and nothing else, and the best is the same", "[build]")
{
    std::mt19937 random(70);
    // Some songs are too short for the longest transitions, or play only a part.
    const auto any = [&](const std::string &name) {
        constexpr int counts[]{18, 30, 50, 96};
        const double bpm = between(random, 80, 150);
        const auto beat = random() % 12 == 0 ? Beat::None : Beat::Steady;
        const auto key = anyKey(random);
        return music(name, bpm, key, beat, counts[random() % 4]);
    };
    const auto partOf = [&](const media::AudioAnalysis &analysis, double startBeat) {
        auto song = whole(analysis, startBeat);
        song.clip.sourceOffsetSamples = random() % 2 * std::llround(between(random, 0, 0.6) * song.clip.lengthSamples);
        song.clip.lengthSamples -= song.clip.sourceOffsetSamples;
        song.clip.speed = quantizeDouble(between(random, 0.95, 1.05));
        return song;
    };
    int offered = 0, refused = 0, tooLong = 0, early = 0;
    for (int run = 0; run < 120; ++run)
    {
        const auto a = any("a"), b = any("b");
        const SongToMix out{a, partOf(a, 5)}, in{b, partOf(b, 0)};
        std::optional<std::int64_t> from;
        if (run % 2 == 1)
            from = std::llround(between(random, startOf(out.song.clip, 120), endOf(out.song.clip, 120)));
        CAPTURE(run, a.beats.bpm, b.beats.bpm, out.song.clip.speed, from.value_or(-1));
        const auto choices = transitionChoices(out, in, 120, from);
        const auto best = built(out, in, 120, {}, from);
        CHECK(best.type == choices.best);
        // The 3 seconds may be more than what is left of the songs.
        const double usual = *choices.types.at(choices.best).usual;
        CHECK((best.type == Crossfade ? best.lengthBeats < usual + 0.001 : best.lengthBeats == usual));

        for (const auto type : {Crossfade, BassSwap, Fade})
            for (const double beats : {2, 4, 8, 16, 32})
            {
                CAPTURE(static_cast<int>(type), beats);
                const auto &durations = choices.types.at(type).durations;
                const bool offers = std::ranges::find(durations, beats, &Duration::beats) != durations.end();
                const auto result = buildTransition(out, in, 120, TransitionWish{type, beats}, from);
                const auto *made = std::get_if<BuiltTransition>(&result);
                CHECK((made != nullptr) == offers);
                (made ? offered : refused) += 1;
                if (!made)
                {
                    tooLong += std::get<std::string>(result).find("curta demais") != std::string::npos;
                    continue;
                }
                const auto &leaves = made->outgoing.clip, &enters = made->incoming.clip;
                const double shared = endOf(leaves, 120) - startOf(enters, 120);
                CHECK(made->type == type);
                CHECK(made->lengthBeats == beats);
                CHECK(2 * shared <= static_cast<double>(heardRange(enters).length()) + 1);
                if (from)
                {
                    CHECK(changeOf(out.song, *made) > static_cast<double>(*from) - 1);
                    early += endOf(leaves, 120) < endOf(out.song.clip, 120) - 10 * rate;
                }
                else
                    CHECK(2 * shared <= static_cast<double>(heardRange(leaves).length()) + 1);
            }
    }
    CAPTURE(offered, refused, tooLong, early);
    CHECK(std::min({offered, refused, tooLong, early}) >= 20);
}
