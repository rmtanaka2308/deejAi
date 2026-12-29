// What a transition writes besides the clips (speed, curves, EQ and record) follows its song through any change of the
// list. Pure functions and a bus, without files or sound: RoomTests.cpp listens to it.
#include "Changes.h"
#include "ClipTime.h"
#include "CommandBus.h"
#include "TestMusic.h"
#include "Timeline.h"
#include <algorithm>
#include <array>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::room;

constexpr int rate = 48000;
constexpr double bpm = 120;
// At this tempo.
constexpr std::int64_t beat = rate / 2;

const MusicEnd wholeFile = [](const PlacedSong &) { return std::nullopt; };

PlacedSong songOf(std::int64_t seconds)
{
    PlacedSong song;
    song.entryId = generateId();
    song.clip = {generateId(), generateId(), 0, seconds * rate};
    song.trackId = generateId();
    song.name = "Song of " + std::to_string(seconds);
    song.fileSamples = seconds * rate;
    return song;
}

BassCurve bassCurve(std::vector<AutomationPoint> points, double midGainDb = 0)
{
    Effect eq{generateId(), "eq3", {}};
    for (const auto &param : findEffectType(eq.type)->params)
        eq.params.emplace(param.name, param.defaultValue);
    eq.params["midGainDb"] = midGainDb;
    return {eq, std::move(points)};
}

// Mixes with everything drawn at random, so nothing here depends on what the Sala chooses.
struct Mixes
{
    std::mt19937 random{1};
    std::vector<PlacedSong> pool;

    Mixes()
    {
        for (int i = 0; i < 5; ++i)
        {
            pool.push_back(songOf(40 + i));
            pool.back().volumeDb = -i;
        }
    }
    int pick(int count)
    {
        return std::uniform_int_distribution(0, count - 1)(random);
    }
    std::vector<AutomationPoint> curve()
    {
        std::vector<AutomationPoint> points;
        double at = pick(4);
        for (int i = pick(4); i > 0; --i, at += 0.125 * (1 + pick(9)))
            points.push_back({at, double(-pick(24))});
        return points;
    }
    // Any of the songs, in any order. Each value is a new one, or the same as in the last mix.
    Timeline next()
    {
        std::ranges::shuffle(pool, random);
        Timeline mix{rate, bpm, {}};
        const auto count = std::size_t(pick(int(pool.size()) + 1));
        for (std::size_t i = 0; i < pool.size(); ++i)
        {
            auto &song = pool[i];
            if (pick(2))
                song.clip.lengthSamples = (10 + pick(20)) * rate;
            if (pick(2))
                song.clip.speed = std::array{1.0, 0.95, 1.03}[std::size_t(pick(3))];
            if (pick(2))
                song.clip.fadeInBeats = pick(3), song.clip.fadeOutBeats = pick(3);
            if (pick(2))
                song.volume = curve();
            if (pick(3) == 0)
                song.bass.reset();
            else if (auto points = curve(); !points.empty() && pick(2))
            {
                if (song.bass && pick(2))
                    song.bass->points = std::move(points);
                else
                    song.bass = bassCurve(std::move(points), -pick(3));
            }
            song.start = std::int64_t(i) * 20 * beat + pick(4) * beat;
            song.clip.startBeat = double(song.start) / beat;
            song.end = song.start + heardRange(song.clip).length();
            const bool hasNext = i + 1 < count;
            const auto &to = pool[(i + 1) % pool.size()].clip.id;
            if (!hasNext || pick(3) == 0)
                song.transition.reset();
            else if (!song.transition || song.transition->toClipId != to || pick(2))
                song.transition = {song.transition && pick(2) ? song.transition->id : generateId(),
                                   TransitionType::BassSwap, song.clip.id, to, double(4 + pick(8))};
            if (i < count)
                mix.songs.push_back(song);
        }
        return mix;
    }
};

TEST_CASE("The commands lead from any mix to any other, with speed, curves, EQ and records", "[timeline]")
{
    Mixes mixes;
    CommandBus bus;
    for (const auto &song : mixes.pool)
        REQUIRE(bus.execute(ImportMediaCommand{song.clip.mediaId, song.name + ".wav", {}, song.fileSamples}).ok);

    int kept = 0;
    for (int round = 0; round < 400; ++round)
    {
        INFO("round " << round);
        const auto project = bus.snapshot();
        const auto before = readTimeline(project), after = mixes.next();
        auto commands = commandsBetween(before, after);
        bool isMissing = false;
        for (const auto &song : before.songs)
            isMissing |= !std::ranges::count(after.songs, song.entryId, &PlacedSong::entryId);
        // The place in the queue leaves with the song.
        for (const auto &song : after.songs)
            if (!std::ranges::count(before.songs, song.entryId, &PlacedSong::entryId))
            {
                commands.push_back(AddToQueueCommand{song.entryId, song.name + ".wav"});
                commands.push_back(LinkQueueEntryCommand{song.entryId, song.clip.mediaId, song.clip.id});
            }
        if (commands.empty())
            continue;
        const auto result = bus.executeGroup("Change", commands);
        INFO((result.ok ? "" : result.error->message));
        REQUIRE(result.ok);
        const auto changed = bus.snapshot();
        REQUIRE(readTimeline(changed).songs == after.songs);
        REQUIRE(commandsBetween(readTimeline(changed), after).empty());

        if (!isMissing)
        {
            ++kept;
            auto expected = withSongs(project, after);
            expected.queue = changed.queue;
            const auto sorted = [](ProjectSnapshot shown) {
                for (auto &track : shown.tracks)
                    std::ranges::sort(track.automation, {}, &AutomationCurve::param);
                std::ranges::sort(shown.tracks, {}, &Track::id);
                std::ranges::sort(shown.transitions, {}, &Transition::id);
                return shown;
            };
            REQUIRE(sorted(expected) == sorted(changed));
        }
        REQUIRE(bus.undo().ok);
        REQUIRE(bus.snapshot() == project);
        REQUIRE(bus.redo().ok);
        REQUIRE(bus.snapshot() == changed);
    }
    REQUIRE(kept > 40);
}

TEST_CASE("A song takes its curves to its new place, and songs that come apart lose their record", "[timeline]")
{
    Timeline mix{rate, bpm, {songOf(10), songOf(11), songOf(12)}};
    const auto paused = momentAt(0, false, rate);
    arrange(mix, 0, paused, wholeFile);
    auto &songs = mix.songs;
    // The changes last 3 s.
    REQUIRE(songs[1].start == 7 * rate);
    REQUIRE(songs[2].start == 15 * rate);
    songs[1].volume = {{14, -60}, {16, -9}, {30.5, 0}};
    songs[1].bass = bassCurve({{14.25, -48}, {18, 0}});
    const auto record = [&](std::size_t from) {
        songs[from].transition = {generateId(), TransitionType::BassSwap, songs[from].clip.id, songs[from + 1].clip.id,
                                  6};
    };
    record(0);
    record(1);

    // Nothing changes when nothing moves.
    const auto same = mix.songs;
    arrange(mix, 1, paused, wholeFile);
    REQUIRE(songs == same);

    // The one in the middle goes to the end, 9 s later.
    std::swap(songs[1], songs[2]);
    arrange(mix, 1, paused, wholeFile);
    REQUIRE(songs[2].start == 16 * rate);
    REQUIRE(songs[2].volume == std::vector<AutomationPoint>{{32, -60}, {34, -9}, {48.5, 0}});
    REQUIRE(songs[2].bass->points == std::vector<AutomationPoint>{{32.25, -48}, {36, 0}});
    REQUIRE(songs[2].bass->eq == same[1].bass->eq);
    for (const auto &song : songs)
        REQUIRE_FALSE(song.transition);

    // A command may draw a curve from before its song. The project has nothing before its start, so there the line only
    // begins where it would be by then.
    songs[2].volume = {{20, -60}, {28, -30}, {36, -6}};
    songs[2].bass->points = {{10, -48}};
    std::rotate(songs.begin(), songs.begin() + 2, songs.end());
    arrange(mix, 0, paused, wholeFile);
    REQUIRE(songs[0].start == 0);
    REQUIRE(songs[0].volume == std::vector<AutomationPoint>{{0, -18}, {4, -6}});
    REQUIRE(songs[0].bass->points == std::vector<AutomationPoint>{{0, -48}});
}

TEST_CASE("A song at another speed leaves when Next says, and the change is as long as it is heard", "[timeline]")
{
    Timeline mix{rate, bpm, {songOf(60), songOf(4)}};
    mix.songs[0].clip.speed = 1.05;
    mix.songs[1].clip.speed = 0.8;
    const auto when = momentAt(10 * rate, true, rate);
    arrange(mix, 0, momentAt(0, false, rate), wholeFile);
    arrange(mix, 1, when, wholeFile, {.leaves = when.entry});
    // Half of the 5 s that the second one takes at its speed.
    const auto heard = mix.songs[0].end - mix.songs[1].start;
    REQUIRE(std::abs(heard - 5 * rate / 2) <= 1);
    REQUIRE(std::abs(mix.songs[1].start - 12 * rate) <= 1);
    REQUIRE(mix.songs[1].start >= when.entry);
}

TEST_CASE("A cut never enters over the song before the one that it takes out", "[timeline]")
{
    Timeline mix{rate, bpm, {songOf(10), songOf(11), songOf(12)}};
    arrange(mix, 0, momentAt(0, false, rate), wholeFile);
    // With the sound paused at the very end of the first change, the song that leaves may still have a little left.
    const auto [start, jumps] = cutTo(mix, 2, 10 * rate - rate / 20, false, 0, wholeFile);
    REQUIRE(jumps);
    REQUIRE(start == 10 * rate);
    REQUIRE(mix.songs[1].end == start);
    REQUIRE(mix.songs[2].start == start);
}

// Songs that are only a beat, and what is known about them.
struct Beats
{
    std::map<Id, std::shared_ptr<const media::AudioAnalysis>> analyses;
    bool areKnown = true, hasFiles = true;
    Changes changes{{[this](const Id &id) { return areKnown ? analyses.at(id) : nullptr; },
                     [this](const Id &, double) { return hasFiles; }}};

    Timeline mixOf(const std::vector<double> &tempos)
    {
        Timeline mix{rate, bpm, {}};
        for (const auto tempo : tempos)
        {
            const auto music = mix::test::music("", tempo);
            auto &song = mix.songs.emplace_back(songOf(1));
            song.fileSamples = song.clip.lengthSamples = music.durationSamples;
            analyses[song.clip.mediaId] = std::make_shared<media::AudioAnalysis>(music);
        }
        return mix;
    }
    std::optional<NextChange> plan(Timeline &mix, std::size_t settled, const Moment &when,
                                   const Timeline *before = nullptr, int questions = 9)
    {
        changes.allow(questions);
        return arrange(mix, settled, when, wholeFile, {&changes, before});
    }
};
const auto stopped = momentAt(0, false, rate);

void requireShortChange(const PlacedSong &from, const PlacedSong &to)
{
    REQUIRE_FALSE(isOnBeat(from.transition));
    REQUIRE(from.volume.empty());
    REQUIRE(to.clip.speed == 1);
    REQUIRE(to.clip.sourceOffsetSamples == 0);
    REQUIRE(std::abs(from.end - to.start - 3 * rate) <= 1);
}

TEST_CASE("The next change is on the beat only while there is time for it and for its file", "[timeline]")
{
    Beats beats;
    auto planned = beats.mixOf({120, 124});
    beats.plan(planned, 0, stopped);
    REQUIRE(planned.songs[1].clip.speed != 1);
    const auto isOnBeatAt = [&](double secondsBefore) {
        auto mix = planned;
        const auto when = momentAt(changeStart(planned, 1) - std::int64_t(secondsBefore * rate), true, rate);
        const auto next = beats.plan(mix, 1, when);
        REQUIRE(next);
        if (next->onBeat)
            REQUIRE(mix.songs == planned.songs);
        else
            requireShortChange(mix.songs[0], mix.songs[1]);
        return next->onBeat;
    };
    REQUIRE(isOnBeatAt(2.6));
    REQUIRE(isOnBeatAt(2.1));
    REQUIRE_FALSE(isOnBeatAt(1.9));
    // Until the last moment the project asks for the file.
    beats.hasFiles = false;
    REQUIRE(isOnBeatAt(2.6));
    REQUIRE_FALSE(isOnBeatAt(2.4));
}

TEST_CASE("While nobody knows the songs, a change of the project stays if they still enter it in the same way",
          "[timeline]")
{
    Beats beats;
    auto mix = beats.mixOf({120, 124, 122});
    beats.plan(mix, 0, stopped);
    const auto saved = mix;
    REQUIRE(saved.songs[1].clip.speed != 1);
    beats.areKnown = false;
    beats.plan(mix, 0, stopped, &saved);
    REQUIRE(mix.songs == saved.songs);

    SECTION("not when the first song entered at another speed")
    {
        mix.songs.erase(mix.songs.begin());
        beats.plan(mix, 0, stopped, &saved);
        REQUIRE(mix.songs[0].clip.speed == 1);
        requireShortChange(mix.songs[0], mix.songs[1]);
    }
    SECTION("nor when its file does not come in time")
    {
        beats.hasFiles = false;
        beats.plan(mix, 1, momentAt(changeStart(saved, 1) - rate, true, rate), &saved);
        requireShortChange(mix.songs[0], mix.songs[1]);
    }
}

TEST_CASE("A new analysis of a song rebuilds its change", "[timeline]")
{
    Beats beats;
    auto mix = beats.mixOf({120, 124});
    beats.plan(mix, 0, stopped);
    const auto speed = mix.songs[1].clip.speed;
    beats.analyses[mix.songs[1].clip.mediaId] = std::make_shared<media::AudioAnalysis>(mix::test::music("", 122));
    beats.plan(mix, 0, stopped);
    REQUIRE(isOnBeat(mix.songs[0].transition));
    REQUIRE(mix.songs[1].clip.speed > speed + 0.01);
}

TEST_CASE("A long queue builds a few changes at a time, and later only the ones that are different", "[timeline]")
{
    std::mt19937 random(3);
    std::vector<double> tempos(30);
    std::ranges::generate(tempos, [&] { return mix::test::between(random, 118, 126); });
    Beats beats;
    auto mix = beats.mixOf(tempos);
    // Returns whether nothing was left for later.
    const auto plan = [&](int questions) {
        beats.plan(mix, 0, stopped, nullptr, questions);
        return !beats.changes.unfinished();
    };
    REQUIRE_FALSE(plan(5));
    // The ones that play first come first, and the others change in 3 s for now.
    for (std::size_t i = 0; i < 29; ++i)
        REQUIRE(isOnBeat(mix.songs[i].transition) == (i < 5));
    int rounds = 1;
    for (; !plan(5); ++rounds)
        REQUIRE(rounds < 6);
    for (std::size_t i = 0; i < 29; ++i)
        REQUIRE(isOnBeat(mix.songs[i].transition));

    const auto whole = mix.songs;
    REQUIRE(plan(0));
    REQUIRE(mix.songs == whole);
    // Three songs meet another one, and the last change starts from another speed.
    std::swap(mix.songs[26], mix.songs[27]);
    REQUIRE_FALSE(plan(3));
    REQUIRE(plan(1));
    std::swap(mix.songs[26], mix.songs[27]);
    REQUIRE(plan(0));
    REQUIRE(mix.songs == whole);
}

// A mashup between two songs in a row (ADR 0016): the voice of the first one, at this speed, over the base of the
// second one. The places are in seconds of each file.
struct Bridge
{
    double voiceFrom = 20, baseFrom = 4, seconds = 20, voiceSpeed = 1;
};
struct Bridges : Beats
{
    static std::int64_t samples(double seconds)
    {
        return std::llround(seconds * rate);
    }
    // Between the songs at `index` and right after it.
    void add(Timeline &mix, std::size_t index, const Bridge &bridge = {})
    {
        auto song = songOf(1);
        const auto length = samples(bridge.seconds);
        song.fileSamples = song.clip.lengthSamples = length;
        const auto &voice = mix.songs[index], &base = mix.songs[index + 1];
        const auto from = samples(bridge.voiceFrom), over = samples(bridge.baseFrom);
        song.bridge = MashupRecipe{{voice.clip.mediaId, from, from + std::llround(double(length) * bridge.voiceSpeed)},
                                   {base.clip.mediaId, over, over + length},
                                   bridge.voiceSpeed,
                                   0,
                                   0,
                                   0,
                                   true};
        analyses[song.clip.mediaId] = std::make_shared<media::AudioAnalysis>(mix::test::music("", 120));
        mix.songs.insert(mix.songs.begin() + std::ptrdiff_t(index) + 1, std::move(song));
    }
};

// While the two are heard, and where the second one comes in, both play the same sound: the voice of `from` in a
// mashup, or the base of a mashup in `to`. There is no silence between them.
void requireGoesOn(const PlacedSong &from, const PlacedSong &to)
{
    REQUIRE(goesOn(from, to));
    const bool isVoice = to.bridge && to.bridge->voice.mediaId == from.clip.mediaId;
    const auto &recipe = isVoice ? *to.bridge : *from.bridge;
    // Without the file of the second one, it plays at its own speed.
    const double drift = std::abs(from.clip.speed / (isVoice ? recipe.voiceSpeed : 1) - to.clip.speed);
    for (const auto sample : {to.start, from.end})
    {
        const auto left = double(playedAt(from, sample)), entered = double(playedAt(to, sample));
        const auto expected = isVoice ? (left - double(recipe.voice.startSample)) / recipe.voiceSpeed
                                      : left + double(recipe.base.startSample);
        INFO("sample " << sample << ", " << entered << " instead of " << expected);
        // Three roundings, of half a sample each.
        REQUIRE(std::abs(entered - expected) < 2 + drift * double(sample - to.start));
    }
    REQUIRE(from.end >= to.start);
}
// In 5 ms, so that nothing is heard twice. One of the two always has these fades in its file.
void requireSeam(const PlacedSong &from, const PlacedSong &to)
{
    requireGoesOn(from, to);
    REQUIRE(from.end - to.start <= rate / 200 + 1);
    REQUIRE((from.clip.fadeOutBeats > 0) != (to.clip.fadeInBeats > 0));
    REQUIRE(from.transition);
    REQUIRE(from.transition->type == TransitionType::Cut);
}

TEST_CASE("The voice of a song goes on in the mashup after it, and the base in the song after that", "[timeline]")
{
    Bridges bridges;
    const bool otherSpeeds = GENERATE(false, true);
    CAPTURE(otherSpeeds);
    auto mix =
        bridges.mixOf(otherSpeeds ? std::vector<double>{122, 120, 124, 121} : std::vector<double>{120, 120, 120, 120});
    bridges.add(mix, 1, {.voiceSpeed = otherSpeeds ? 1.03 : 1});
    bridges.plan(mix, 0, stopped);
    const auto &songs = mix.songs;
    REQUIRE((songs[1].clip.speed != 1) == otherSpeeds);
    requireSeam(songs[1], songs[2]);
    requireSeam(songs[2], songs[3]);
    REQUIRE(songs[2].clip.sourceOffsetSamples == 0);
    REQUIRE(std::abs(songs[2].clip.speed * 1.03 - songs[1].clip.speed) < (otherSpeeds ? 1e-6 : 1));
    REQUIRE(songs[3].clip.speed == songs[2].clip.speed);
    // The others still meet on the beat.
    REQUIRE(isOnBeat(songs[0].transition));
    REQUIRE(isOnBeat(songs[3].transition));

    // Once a song starts, the ones after it stay where they are, and there is nothing to change in it.
    const auto planned = mix;
    for (std::int64_t now = 0; now < planned.songs.back().start; now += rate / 3)
    {
        const auto when = momentAt(now, true, rate);
        CAPTURE(now);
        bridges.plan(mix, settledSongs(mix, when), when);
        REQUIRE(commandsBetween(planned, mix).empty());
    }

    SECTION("Without the mashup the two meet on the beat again, and with one of them the other one still goes on")
    {
        auto without = mix;
        without.songs.erase(without.songs.begin() + 2);
        bridges.plan(without, 0, stopped);
        REQUIRE(isOnBeat(without.songs[1].transition));

        auto voiceOnly = mix, baseOnly = mix;
        voiceOnly.songs.erase(voiceOnly.songs.begin() + 3);
        bridges.plan(voiceOnly, 0, stopped);
        requireSeam(voiceOnly.songs[1], voiceOnly.songs[2]);
        REQUIRE_FALSE(goesOn(voiceOnly.songs[2], voiceOnly.songs[3]));
        baseOnly.songs.erase(baseOnly.songs.begin() + 1);
        bridges.plan(baseOnly, 0, stopped);
        requireSeam(baseOnly.songs[1], baseOnly.songs[2]);
        REQUIRE_FALSE(goesOn(baseOnly.songs[0], baseOnly.songs[1]));
    }
    SECTION("Another song between them brings back the changes of any other song")
    {
        std::swap(mix.songs[0], mix.songs[2]);
        std::swap(mix.songs[0], mix.songs[1]);
        bridges.plan(mix, 0, stopped);
        for (std::size_t i = 1; i < mix.songs.size(); ++i)
            REQUIRE((goesOn(mix.songs[i - 1], mix.songs[i]) || mix.songs[i].start < mix.songs[i - 1].end));
    }
}

TEST_CASE("A mashup that comes in late goes on from there, and with little of it left it is a song like the others",
          "[timeline]")
{
    Bridges bridges;
    const bool otherSpeeds = GENERATE(false, true);
    CAPTURE(otherSpeeds);
    auto mix = bridges.mixOf({otherSpeeds ? 122.0 : 120.0, 120, 120});
    bridges.add(mix, 1, {.voiceSpeed = otherSpeeds ? 1.03 : 1});
    bridges.plan(mix, 0, stopped);
    const auto before = mix;
    const auto &planned = before.songs;
    const auto place = planned[2].start, end = planned[2].bridge->base.endSample;
    REQUIRE((planned[1].clip.speed != 1) == otherSpeeds);
    // The file rounds each place at another speed.
    const auto close = [](std::int64_t a, std::int64_t b) { return std::abs(a - b) <= 2; };
    // Between an undo and a redo the first song plays on after that place. Then the mashup is there again.
    auto undone = before;
    undone.songs.erase(undone.songs.begin() + 2);
    bridges.plan(undone, 0, stopped);
    undone.songs.insert(undone.songs.begin() + 2, planned[2]);
    // Without the analyses, the changes that the project already had stay.
    bridges.areKnown = GENERATE(true, false);
    const bool isPlaying = GENERATE(true, false);
    CAPTURE(bridges.areKnown, isPlaying);

    for (const double entry : {1.5, 2.0, 7.0, 11.9})
    {
        CAPTURE(entry);
        const auto when = momentAt(place + std::int64_t(entry * rate) - (isPlaying ? 2 * rate : 1), isPlaying, rate);
        mix = undone;
        bridges.plan(mix, 2, when, &before);
        REQUIRE(mix.songs[2].start == when.entry);
        requireGoesOn(mix.songs[1], mix.songs[2]);
        requireSeam(mix.songs[2], mix.songs[3]);
        REQUIRE(close(mix.songs[3].start, planned[3].start));
    }
    // Less than 8 s of its 20 s, or nothing at all. The first song then goes on to its own end.
    for (const double entry : {12.5, 19.0, 21.0})
    {
        CAPTURE(entry);
        const auto when = momentAt(place + std::int64_t(entry * rate) - (isPlaying ? 2 * rate : 1), isPlaying, rate);
        mix = undone;
        bridges.plan(mix, 2, when, &before);
        auto other = undone;
        other.songs[2].bridge.reset();
        bridges.plan(other, 2, when);
        REQUIRE(mix.songs[1] == other.songs[1]);
        REQUIRE(mix.songs[2].start == other.songs[2].start);
        REQUIRE(mix.songs[2].clip.sourceOffsetSamples == other.songs[2].clip.sourceOffsetSamples);
        REQUIRE(mix.songs[1].end > place + 25 * rate);
        requireSeam(mix.songs[2], mix.songs[3]);
    }

    // The second song came to the queue when the mashup was about to end, or after that.
    mix = before;
    for (const auto left : {rate, 0, -rate})
    {
        CAPTURE(left);
        const auto when = momentAt(planned[2].end - left, true, rate);
        bridges.plan(mix, 3, when);
        REQUIRE(close(playedAt(mix.songs[3], mix.songs[3].start), end));
        REQUIRE(mix.songs[3].start == std::max(planned[2].end, when.urgent));
    }
}

TEST_CASE("Next never repeats the voice that goes on in a mashup", "[timeline]")
{
    Bridges bridges;
    auto mix = bridges.mixOf({120, 120});
    bridges.add(mix, 0);
    bridges.plan(mix, 0, stopped);
    const auto planned = mix.songs;
    const auto place = planned[1].start;

    SECTION("While there is time the song leaves before the place of the mashup, and later it goes on until there")
    {
        // The change is on the beat, or takes 3 s.
        bridges.areKnown = GENERATE(true, false);
        CAPTURE(bridges.areKnown);
        int sooner = 0, there = 0;
        for (double left = 14; left > 2; left -= 0.7)
        {
            CAPTURE(left);
            const auto when = momentAt(place - std::int64_t(left * rate), true, rate);
            mix.songs = planned;
            bridges.changes.allow(9);
            arrange(mix, 1, when, wholeFile, {.changes = &bridges.changes, .leaves = when.entry});
            if (mix.songs == planned)
            {
                ++there;
                continue;
            }
            ++sooner;
            REQUIRE(mix.songs[1].clip.sourceOffsetSamples < rate);
            REQUIRE(mix.songs[1].start < mix.songs[0].end);
            REQUIRE(mix.songs[0].end <= place);
        }
        REQUIRE(sooner > 5);
        REQUIRE(there > 3);
    }
    SECTION("At once, after that place")
    {
        const bool isPlaying = GENERATE(true, false);
        const auto now = place + 5 * rate;
        mix.songs[0].clip.lengthSamples = mix.songs[0].fileSamples;
        mix.songs[0].end = mix.songs[0].start + mix.songs[0].fileSamples;
        const auto [start, jumps] = cutTo(mix, 1, now, isPlaying, 7, wholeFile, &bridges.changes);
        REQUIRE_FALSE(jumps);
        REQUIRE(start == now + (isPlaying ? rate * 2 / 5 : 0));
        REQUIRE(mix.songs[1].start == start);
        REQUIRE(mix.songs[1].clip.sourceOffsetSamples == start - place);
        requireGoesOn(mix.songs[0], mix.songs[1]);
        REQUIRE(mix.songs[0].end - start <= rate / 200 + 1);
    }
}

TEST_CASE("Without the file at the other speed, a mashup goes on from the same place at its own", "[timeline]")
{
    Bridges bridges;
    auto mix = bridges.mixOf({122, 120, 124});
    bridges.add(mix, 1);
    bridges.plan(mix, 0, stopped);
    const auto planned = mix.songs;
    REQUIRE(planned[2].clip.speed != 1);
    bridges.hasFiles = false;
    for (const double secondsBefore : {2.6, 2.4})
    {
        CAPTURE(secondsBefore);
        const auto when = momentAt(planned[2].start - std::int64_t(secondsBefore * rate), true, rate);
        const auto next = bridges.plan(mix, 2, when);
        REQUIRE(next);
        REQUIRE(next->mediaId == planned[2].clip.mediaId);
        REQUIRE(next->onBeat == (secondsBefore > 2.5));
        REQUIRE((mix.songs[2].clip.speed == 1) == (secondsBefore < 2.5));
        requireSeam(mix.songs[1], mix.songs[2]);
        requireSeam(mix.songs[2], mix.songs[3]);
    }
}

TEST_CASE("Next during a mashup goes on from where its base is", "[timeline]")
{
    Bridges bridges;
    const bool otherSpeeds = GENERATE(false, true);
    CAPTURE(otherSpeeds);
    auto mix = bridges.mixOf({otherSpeeds ? 122.0 : 120.0, 120, 120});
    bridges.add(mix, 1);
    bridges.plan(mix, 0, stopped);
    const auto now = mix.songs[2].start + 8 * rate;

    SECTION("In 3 s, as with any other song")
    {
        const auto when = momentAt(now, true, rate);
        bridges.changes.allow(9);
        arrange(mix, 3, when, wholeFile, {.changes = &bridges.changes, .leaves = when.entry});
        requireGoesOn(mix.songs[2], mix.songs[3]);
        REQUIRE(mix.songs[3].start == when.entry);
        REQUIRE(std::abs(mix.songs[2].end - when.entry - 3 * rate) <= 1);
        REQUIRE(mix.songs[3].clip.speed == mix.songs[2].clip.speed);
    }
    SECTION("At once, without a jump")
    {
        const bool isPlaying = GENERATE(true, false);
        const auto [start, jumps] = cutTo(mix, 3, now, isPlaying, 7, wholeFile, &bridges.changes);
        REQUIRE_FALSE(jumps);
        REQUIRE(start == now + (isPlaying ? rate * 2 / 5 : 0));
        REQUIRE(mix.songs[3].start == start);
        requireGoesOn(mix.songs[2], mix.songs[3]);
        REQUIRE(mix.songs[2].end - start <= rate / 200 + 1);
        REQUIRE(mix.songs[3].clip.speed == mix.songs[2].clip.speed);
    }
    SECTION("During the song before it, the mashup enters from its start")
    {
        const auto during = mix.songs[1].start + 8 * rate;
        const auto when = momentAt(during, true, rate);
        auto cut = mix;
        const auto [start, jumps] = cutTo(cut, 2, during, true, 7, wholeFile, &bridges.changes);
        REQUIRE(jumps);
        REQUIRE(cut.songs[2].clip.sourceOffsetSamples == 7);
        REQUIRE(cut.songs[2].start == start);
        bridges.changes.allow(9);
        arrange(mix, 2, when, wholeFile, {.changes = &bridges.changes, .leaves = when.entry});
        REQUIRE(mix.songs[2].start >= when.entry);
        REQUIRE(mix.songs[2].start < when.entry + 5 * rate);
        REQUIRE(playedAt(mix.songs[2], mix.songs[2].start) < rate);
        requireSeam(mix.songs[2], mix.songs[3]);
    }
}

TEST_CASE("The song between two mashups never goes back, wherever the first one leaves it", "[timeline]")
{
    Bridges bridges;
    auto mix = bridges.mixOf({120, 120, 120});
    // The first base ends at 24 s, and the voice of the second mashup goes from here for 20 s.
    const double voiceFrom = GENERATE(32.0, 24.0, 14.0, 2.0);
    CAPTURE(voiceFrom);
    bridges.add(mix, 1, {.voiceFrom = voiceFrom});
    bridges.add(mix, 0);
    bridges.plan(mix, 0, stopped);
    const auto &songs = mix.songs;
    requireSeam(songs[0], songs[1]);
    requireGoesOn(songs[1], songs[2]);
    REQUIRE(songs[2].clip.sourceOffsetSamples >= 24 * rate - rate / 100);
    if (voiceFrom > 4)
        requireGoesOn(songs[2], songs[3]);
    else
        REQUIRE(songs[2].end - songs[2].start > 10 * rate);
    requireSeam(songs[3], songs[4]);
}
} // namespace
