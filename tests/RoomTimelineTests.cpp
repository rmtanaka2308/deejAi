// What a transition writes besides the clips (speed, curves, EQ and record) follows its song through any change of the
// list. Pure functions and a bus, without files or sound: RoomTests.cpp listens to it.
#include "ClipTime.h"
#include "CommandBus.h"
#include "Timeline.h"
#include <algorithm>
#include <array>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <random>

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
    skipToNext(mix, 1, when, wholeFile);
    // Half of the 5 s that the second one takes at its speed.
    const auto heard = mix.songs[0].end - mix.songs[1].start;
    REQUIRE(std::abs(heard - 5 * rate / 2) <= 1);
    REQUIRE(std::abs(mix.songs[1].start - 12 * rate) <= 1);
    REQUIRE(mix.songs[1].start >= when.entry);
}
} // namespace
