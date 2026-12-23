// Acceptance tests of the suggestions (F1-26). Songs are described by speed and Camelot key, and what is expected
// follows from ADR 0009, from the weights in QueueOrder.h and from what planTransition accepts.
#include "QueueOrder.h"
#include "Suggestions.h"
#include "TestMusic.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <deque>
#include <functional>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace
{
using namespace deejai::mix;
using namespace deejai::mix::test;
using deejai::TransitionType;
using deejai::media::AudioAnalysis;
using enum TransitionType;

// A place in the queue. It keeps the analysis, because a room only points to it.
RoomSong entry(const std::string &id, const AudioAnalysis &analysis, bool pinned = false, double speed = 1)
{
    static std::deque<AudioAnalysis> kept;
    return {id, &kept.emplace_back(analysis), speed, pinned};
}

RoomSong entry(const std::string &id, double bpm, std::string_view key = "8A", bool pinned = false, double speed = 1)
{
    return entry(id, music("audio of " + id, bpm, key), pinned, speed);
}

std::string nameOf(TransitionType type)
{
    return type == Crossfade ? "crossfade" : type == BassSwap ? "bassSwap" : type == Fade ? "fade" : "cut";
}

std::string text(const std::optional<Suggestion> &suggestion)
{
    if (!suggestion)
        return "nothing";
    std::ostringstream out;
    out << suggestion->songId << ", " << nameOf(suggestion->type) << ' ' << suggestion->beats << " = "
        << suggestion->seconds << " s. " << suggestion->reason;
    return out.str();
}

// The person put a song of another speed right after the one that plays, and another one fits there.
Room roomWithSuggestion()
{
    return {entry("now", 124), {entry("far", 90, "8A", true), entry("clash", 124, "2A"), entry("fit", 124, "9A")}, {}};
}
constexpr auto fitText = "fit, bassSwap 16 = 8 s. Mesma velocidade e tons que combinam.";
} // namespace

TEST_CASE("The next song is the one that fits best after the one that plays", "[suggestions]")
{
    const auto suggested = [](RoomSong first, std::vector<RoomSong> others) {
        first.pinned = true;
        others.insert(others.begin(), first);
        return text(Suggestions().suggest({entry("now", 120), others, {}}));
    };
    const auto far = entry("far", 90);
    CHECK(suggested(far, {entry("clash", 120, "2A"), entry("match", 120, "9A")}) ==
          "match, bassSwap 16 = 8 s. Mesma velocidade e tons que combinam.");
    CHECK(suggested(entry("clash", 120, "2A"), {far, entry("near", 118, "9A")}) ==
          "near, bassSwap 16 = 8 s. Ritmos que se encaixam e tons que combinam.");
    CHECK(suggested(far, {entry("half", 60, "9A")}) ==
          "half, bassSwap 16 = 8 s. Ritmos que se encaixam e tons que combinam.");
    CHECK(suggested(far, {entry("no key", 120, "")}) == "no key, bassSwap 8 = 4 s. Mesma velocidade.");
    CHECK(suggested(far, {entry("closer", 140)}) ==
          "closer, fade 4 = 3 s. A velocidade é outra: a atual some enquanto esta vem subindo.");
    const auto beatless = [](const std::string &id, std::string_view key) {
        return entry(id, music(id, 120, key, Beat::None));
    };
    CHECK(suggested(beatless("clash", "2A"), {beatless("match", "9A")}) ==
          "match, crossfade 6 = 3 s. Os tons combinam. A troca é curta, porque não dá para alinhar as batidas.");
    // The person already chose the place of the best one.
    CHECK(suggested(far, {entry("chosen", 120, "9A", true), entry("clash", 120, "2A")}) ==
          "clash, bassSwap 8 = 4 s. Mesma velocidade, mas os tons não combinam.");
}

TEST_CASE("There is no suggestion when there is nothing to gain or not enough to know", "[suggestions]")
{
    const auto usual = roomWithSuggestion();
    Suggestions suggestions;
    REQUIRE(text(suggestions.suggest(usual)) == fitText);
    const auto nothing = [&](const std::function<void(Room &)> &change) {
        auto room = usual;
        change(room);
        CHECK(text(suggestions.suggest(room)) == "nothing");
    };
    nothing([](Room &room) { room.playing.reset(); });
    nothing([](Room &room) { room.playing->analysis = nullptr; });
    nothing([](Room &room) { room.queue.clear(); });
    nothing([](Room &room) { room.queue.resize(1); });
    // It would come and go as soon as the first song is analyzed.
    nothing([](Room &room) { room.queue[0].analysis = nullptr; });
    nothing([](Room &room) { room.queue[1].analysis = room.queue[2].analysis = nullptr; });
    // The app itself chose what comes next, and must not argue with its own order.
    nothing([](Room &room) { room.queue[0].pinned = false; });
    // It already comes next. The transition has its own suggestion.
    nothing([](Room &room) {
        std::swap(room.queue[0], room.queue[2]);
        room.queue[0].pinned = true;
    });
    // As good as the best, or so close that the automatic order would not move a song either.
    nothing([](Room &room) { room.queue[0] = entry("other", 124, "7A", true); });
    nothing([](Room &room) { room.queue[0] = entry("other", 124, "", true); });
    // The same music that is playing.
    nothing([](Room &room) {
        room.queue.erase(room.queue.begin() + 1);
        room.queue[1].analysis = room.playing->analysis;
    });

    suggestions.turn(false);
    CHECK(text(suggestions.suggest(usual)) == "nothing");
    suggestions.turn(true);
    CHECK(text(suggestions.suggest(usual)) == fitText);
}

TEST_CASE("A song that planTransition would refuse does not count as one that plays together", "[suggestions]")
{
    const auto now = entry("now", 75), far = entry("far", 100, "8A", true), good = entry("good", 75, "2A");
    auto uneven = entry("uneven", music("uneven", 75, "8A", Beat::Uneven));
    // By the average speed, which is all that the automatic order knows, it is the best one.
    const Queue known{PlayingSong{describeSong(*now.analysis), {}},
                      {{"uneven", describeSong(*uneven.analysis), false}}};
    REQUIRE(orderQueue(known).front().reason.meeting == Meeting::Together);
    REQUIRE(orderQueue(known).front().reason.key == KeyMatch::Compatible);
    for (const int beats : {8, 16, 32})
        REQUIRE(std::holds_alternative<Refusal>(planTransition(*now.analysis, *uneven.analysis, {.beats = beats})));

    constexpr auto expected = "good, bassSwap 8 = 6 s. Mesma velocidade, mas os tons não combinam.";
    CHECK(text(Suggestions().suggest({now, {far, uneven, good}, {}})) == expected);
    CHECK(text(Suggestions().suggest({now, {far, uneven}, {}})) == "nothing");
    // Nor when it is the one that the person chose.
    uneven.pinned = true;
    CHECK(text(Suggestions().suggest({now, {uneven, good}, {}})) == expected);
}

TEST_CASE("Once a suggestion is accepted, no other song fits better", "[suggestions]")
{
    std::mt19937 random(73);
    int given = 0;
    for (int run = 0; run < 40; ++run)
    {
        CAPTURE(run);
        const double bpm = between(random, 90, 130);
        Room room{entry("now", bpm, anyKey(random)), {}, {}};
        for (int i = 0; i < 8; ++i)
        {
            const double other = between(random, 90, 130);
            room.queue.push_back(entry(std::to_string(i), other, anyKey(random), i == 0));
        }
        const auto suggestion = Suggestions().suggest(room);
        if (!suggestion)
            continue;
        ++given;
        const auto song = std::ranges::find(room.queue, suggestion->songId, &RoomSong::id);
        REQUIRE(song != room.queue.end());
        song->pinned = true;
        std::rotate(room.queue.begin(), song, song + 1);
        CHECK(text(Suggestions().suggest(room)) == "nothing");
    }
    CHECK(given >= 10);
}

TEST_CASE("A dismissed song does not come back to the same place", "[suggestions]")
{
    auto room = roomWithSuggestion();
    room.queue[2] = entry("fit", 124, "");
    auto again = room.queue[2];
    again.id = "again";
    room.queue.push_back(again);
    constexpr auto fit = "fit, bassSwap 8 = 4 s. Mesma velocidade.";

    Suggestions suggestions;
    const auto shown = suggestions.suggest(room);
    REQUIRE(text(shown) == fit);
    CHECK_FALSE(suggestions.dismiss("unknown", room));
    CHECK(suggestions.dismiss(shown->id, room));
    // Nor does the next best song take its place at once, so a second Esc does something else.
    CHECK(text(suggestions.suggest(room)) == "nothing");
    CHECK_FALSE(suggestions.accept(shown->id, room));
    suggestions.turn(false);
    suggestions.turn(true);
    CHECK(text(suggestions.suggest(room)) == "nothing");
    // The same music, from another place in the queue.
    auto less = room;
    less.queue.erase(less.queue.begin() + 2);
    CHECK(text(suggestions.suggest(less)) == "nothing");

    // A better song that arrives is news.
    auto more = room;
    more.queue.push_back(entry("new", 124, "9A"));
    CHECK(text(suggestions.suggest(more)) == "new, bassSwap 16 = 8 s. Mesma velocidade e tons que combinam.");
    // After another song plays, the place is another one.
    auto later = room;
    later.playing = entry("later", 124);
    CHECK(text(suggestions.suggest(later)) == fit);
}

TEST_CASE("The id lasts for as long as the suggestion holds, and no longer", "[suggestions]")
{
    const auto usual = roomWithSuggestion();
    Suggestions suggestions;
    const auto shown = suggestions.suggest(usual);
    REQUIRE(text(shown) == fitText);
    CHECK(deejai::isValidUuid(shown->id));

    const std::vector<std::function<void(Room &)>> harmless{
        [](Room &) {},
        [](Room &room) { room.queue.push_back(entry("new", 90)); },
        [](Room &room) { room.queue.erase(room.queue.begin() + 1); },
        [](Room &room) { std::swap(room.queue[1], room.queue[2]); },
        [](Room &room) { room.queue[0] = entry("other", 150, "2A", true); },
        [](Room &room) { room.queue[1].analysis = nullptr; },
    };
    for (std::size_t i = 0; i < harmless.size(); ++i)
    {
        CAPTURE(i);
        auto room = usual;
        harmless[i](room);
        const auto now = suggestions.suggest(room);
        CHECK(text(now) == fitText);
        CHECK((now && now->id == shown->id));
        CHECK(text(suggestions.accept(shown->id, room)) == fitText);
    }
    const std::vector<std::function<void(Room &)>> harmful{
        [](Room &room) { room.queue.pop_back(); },
        [](Room &room) { std::swap(room.queue[0], room.queue[2]); },
        [](Room &room) { room.queue[2].pinned = true; },
        [](Room &room) { room.playing = entry("later", 124); },
        // It would still be suggested, but with a shorter transition.
        [](Room &room) { room.queue[2].analysis = entry("", 124, "").analysis; },
        [](Room &room) { room.playing->speed = 1.2; },
        [](Room &room) { room.queue[2].analysis = nullptr; },
        [](Room &room) { room.editing = OpenTransition{"far", Fade, 2}; },
    };
    for (std::size_t i = 0; i < harmful.size(); ++i)
    {
        CAPTURE(i);
        auto room = usual;
        harmful[i](room);
        const auto now = suggestions.suggest(room);
        CHECK((!now || now->id != shown->id));
        CHECK_FALSE(suggestions.accept(shown->id, room));
        CHECK_FALSE(suggestions.dismiss(shown->id, room));
    }
    // Refusing it there did not spoil it here.
    CHECK(text(suggestions.accept(shown->id, usual)) == fitText);
    suggestions.turn(false);
    CHECK_FALSE(suggestions.accept(shown->id, usual));
}

TEST_CASE("An open transition gets the type and the duration that fit it", "[suggestions]")
{
    auto room = roomWithSuggestion();
    Suggestions suggestions;
    const auto editing = [&](const std::string &songId, TransitionType type, double beats) {
        room.editing = OpenTransition{songId, type, beats};
        return suggestions.suggest(room);
    };
    constexpr auto rise =
        "far, fade 4 = 3 s. As velocidades são distantes. A atual some enquanto a próxima vem subindo.";
    CHECK(text(editing("far", Cut, 0)) == rise);
    CHECK(text(editing("far", Fade, 2)) == rise);
    CHECK(text(editing("far", Fade, 4)) == "nothing");
    // From the song before it in the queue, and not from the one that plays.
    CHECK(text(editing("clash", Fade, 8)) ==
          "clash, fade 4 = 4 s. As velocidades são distantes. A atual some enquanto a próxima vem subindo.");
    CHECK(text(editing("fit", Crossfade, 8)) ==
          "fit, bassSwap 8 = 4 s. Os ritmos combinam, mas os tons não. Uma troca curta mistura menos as duas.");
    CHECK(text(editing("fit", BassSwap, 8)) == "nothing");
    CHECK(text(editing("gone", BassSwap, 8)) == "nothing");

    // A dismissed one stays away from this transition, even after a change by hand, and not from the others.
    const auto shown = editing("far", Cut, 0);
    REQUIRE(text(shown) == rise);
    CHECK(suggestions.dismiss(shown->id, room));
    CHECK(text(editing("far", Cut, 0)) == "nothing");
    CHECK(text(editing("far", Fade, 8)) == "nothing");
    CHECK(text(editing("clash", Cut, 0)) != "nothing");

    // At 120 BPM in its group, a song of 126 can lead into one of 114.
    room.queue = {entry("a", 126, "8A", false, 120.0 / 126), entry("b", 114, "9A")};
    CHECK(text(editing("b", Cut, 0)) ==
          "b, bassSwap 16 = 8 s. Os ritmos combinam. Só os sons mais baixos mudam de uma vez.");
    room.queue[0].speed = 1;
    CHECK(text(editing("b", Cut, 0)) ==
          "b, fade 4 = 3 s. As velocidades são distantes. A atual some enquanto a próxima vem subindo.");
    room.queue[1].analysis = nullptr;
    CHECK(text(editing("b", Cut, 0)) == "nothing");

    // The project rounds the beats of the short crossfade.
    room.queue[0] = entry("none", music("none", 124, "8A", Beat::None));
    CHECK(text(editing("none", Crossfade, 16)) ==
          "none, crossfade 6.2 = 3 s. Não dá para alinhar as batidas, e uma troca curta disfarça isso.");
    CHECK(text(editing("none", Crossfade, 6.200000001)) == "nothing");
}

TEST_CASE("With two hundred songs, a suggestion takes less than 100 ms", "[suggestionsPerformance]")
{
    // Songs of about four minutes that fit after the one that plays. When its own beats are uneven, planTransition
    // refuses them one after the other, and that takes the longest.
    const auto beat = GENERATE(Beat::Steady, Beat::Uneven);
    CAPTURE(beat == Beat::Steady);
    std::mt19937 random(5);
    Room room{entry("now", music("now", 75, "8A", beat, 300)), {entry("far", 100, "2A", true)}, {}};
    REQUIRE(room.playing->analysis->grid.confidence.pattern == deejai::media::BeatPattern::Steady);
    for (int i = 1; i < 200; ++i)
    {
        const double bpm = between(random, 72, 78);
        const auto id = std::to_string(i);
        room.queue.push_back(entry(id, music(id, bpm, anyKey(random), Beat::Steady, 300)));
    }
    double best = 1e9;
    // The best of three, because other programs also use the machine.
    for (int run = 0; run < 3; ++run)
    {
        const auto start = std::chrono::steady_clock::now();
        const auto suggestion = Suggestions().suggest(room);
        const std::chrono::duration<double, std::milli> time = std::chrono::steady_clock::now() - start;
        CHECK(suggestion.has_value() == (beat == Beat::Steady));
        best = std::min(best, time.count());
    }
    CHECK(best < 100);
}
