// Acceptance tests of shuffle in the Sala (RF-30, RF-31, #210): what turning it on and off does to the queue and to the
// mix, where new songs go, and what undo brings back. room/ShuffleOrderTests.cpp is about the draw itself, and the
// sound is in RoomTests.cpp.
#include "AutoOrder.h"
#include "ChoiceDesk.h"
#include "DraftSession.h"
#include "QueueEdits.h"
#include "ShuffleOrder.h"
#include <algorithm>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cstddef>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::choice;
using Queue = std::vector<QueueEntry>;

std::string textOf(const std::optional<CommandError> &error)
{
    return error ? error->message : "accepted";
}

std::string namesOf(const Queue &queue)
{
    std::string line;
    for (const auto &entry : queue)
        line += (line.empty() ? "" : " ") + entry.fileName.substr(0, entry.fileName.find('.'));
    return line;
}

// The numbers that the Sala draws with, so each order is known on any system.
struct Draws
{
    std::mt19937_64 numbers{Desk::randomSeed};

    Queue shuffled(const Queue &queue, std::size_t keep)
    {
        return room::shuffleOrder(queue, keep, numbers());
    }
    // The file was not read yet when the song goes to its place.
    Queue with(const Queue &queue, std::size_t keep, const std::string &name)
    {
        return room::insertShuffled(queue, keep, QueueEntry{generateId(), name, false, {}, {}}, numbers());
    }
};

// What the person and the engine have at one moment.
struct Seen
{
    bool shuffle = false;
    Queue queue;
    std::string mix;
    bool operator==(const Seen &) const = default;
};
Seen seen(const Desk &desk)
{
    return {desk.bus.snapshot().queueShuffle, desk.queue(), desk.mix()};
}

// Every song of the queue is in the mix, in the same order.
void checkMix(const Desk &desk)
{
    std::string mixed;
    for (const auto &song : desk.songs())
        mixed += (mixed.empty() ? "" : " ") + song.name;
    CHECK(mixed == desk.order());
}

// The person chooses several files at once, and the app reads them.
void addFiles(Desk &desk, const std::vector<std::string> &names, double bpm = 122)
{
    for (const auto &name : names)
        desk.tunes[name] = {bpm, analysisOf(name, bpm, 96, Beat::Steady)};
    const auto count = desk.songs().size() + names.size();
    desk.room->add(names);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (desk.songs().size() < count && std::chrono::steady_clock::now() < deadline)
    {
        desk.jobs->pump();
        desk.turns(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    desk.turns();
    REQUIRE(desk.songs().size() == count);
}

// "a" plays for 80 s, and none of the others has a reason to stay where it is.
void playTen(Desk &desk)
{
    desk.add("a", 120, 160);
    // Before Play the app may put another song first.
    desk.playAt(5 * rate);
    for (const auto *name : {"b", "c", "d", "e", "f", "g", "h", "i", "j"})
        desk.add(name, 122);
    REQUIRE(desk.order().starts_with("a "));
}

// One order is the best for these: "near" goes with the one that plays, and "far" is closer to it than "farther".
const std::string best = "a near far farther";
void playFour(Desk &desk)
{
    desk.add("a", 120, 160);
    desk.playAt(5 * rate);
    desk.add("farther", 87);
    desk.add("far", 90);
    desk.add("near", 121);
}
} // namespace

TEST_CASE("Turning shuffle on moves only the free songs, and one undo brings back the mode, the order and the mix",
          "[shuffled]")
{
    // With less than 30 s until the change, the next song is already being prepared.
    const bool isNear = GENERATE(false, true);
    INFO("the change is " << (isNear ? "near" : "far"));
    Desk desk(true);
    playTen(desk);
    // One song that the person put there, and two with a transition chosen between them.
    REQUIRE_FALSE(desk.room->move(desk.queue()[6].id, desk.queue()[2].id));
    const auto second = namesOf({desk.queue()[6]});
    desk.choose(second, Crossfade, 8);
    if (isNear)
        desk.playAt(desk.room->state().playback->changeSample - 20 * rate);
    desk.turns();
    const auto before = seen(desk);
    REQUIRE(before.queue[3].fixed);
    REQUIRE(room::staysInPlace(before.queue, 5));
    REQUIRE(room::staysInPlace(before.queue, 6));
    const std::size_t keep = isNear ? 2 : 1;
    const auto expected = Draws{}.shuffled(before.queue, keep);
    REQUIRE(namesOf(expected) != namesOf(before.queue));

    REQUIRE(textOf(desk.room->setShuffle(true)) == "accepted");
    // At once, without waiting for the next look of the app.
    CHECK(desk.order() == namesOf(expected));
    checkMix(desk);
    desk.turns();
    const auto after = seen(desk);
    CHECK(after.shuffle);
    CHECK(namesOf(after.queue) == namesOf(expected));
    CHECK_FALSE(desk.room->state().automaticOrder);
    CHECK(changeInto(desk, second) == std::optional(Record{Crossfade, 8}));
    // A song in a drawn place is still free.
    CHECK(std::ranges::count_if(after.queue, &QueueEntry::fixed) == 1);

    REQUIRE(desk.undo());
    desk.turns();
    CHECK(desk.order() == namesOf(before.queue));
    CHECK(seen(desk) == before);
    CHECK(desk.room->state().automaticOrder);
    REQUIRE(desk.redo());
    desk.turns();
    CHECK(desk.order() == namesOf(expected));
    CHECK(seen(desk) == after);
}

TEST_CASE("Shuffle is one step of undo even with nothing to move, and asking for what already is there is none",
          "[shuffled]")
{
    const int songs = GENERATE(0, 1, 2);
    INFO(songs << " songs");
    Desk desk(true);
    if (songs > 0)
        desk.add("a", 120, 160);
    if (songs > 1)
        desk.add("b", 122);
    if (songs > 0)
        desk.playAt(5 * rate);
    const auto before = seen(desk);
    REQUIRE(textOf(desk.room->setShuffle(true)) == "accepted");
    desk.turns();
    CHECK(desk.bus.snapshot().queueShuffle);
    CHECK(desk.queue() == before.queue);
    CHECK_FALSE(desk.room->state().automaticOrder);
    const auto revision = desk.bus.revision();
    REQUIRE(textOf(desk.room->setShuffle(true)) == "accepted");
    CHECK(desk.bus.revision() == revision);

    CHECK_FALSE(desk.room->state().blocked.undo);
    REQUIRE(desk.undo());
    desk.turns();
    CHECK(seen(desk) == before);
    REQUIRE(desk.redo());
    REQUIRE(textOf(desk.room->setShuffle(false)) == "accepted");
    desk.turns();
    CHECK(seen(desk) == before);
    REQUIRE(desk.undo());
    CHECK(desk.bus.snapshot().queueShuffle);
}

TEST_CASE("Shuffle does not change during a drag", "[shuffled]")
{
    Desk desk(true);
    playTen(desk);
    const auto before = seen(desk);
    REQUIRE(desk.bus.beginTransaction("Arrastar").ok);
    CHECK(textOf(desk.room->setShuffle(true)) == "Não foi possível mudar o modo agora. Tente de novo.");
    REQUIRE(desk.bus.commitTransaction().ok);
    desk.turns();
    CHECK(seen(desk) == before);
}

TEST_CASE("A song that is added during a drag takes a drawn place too, in the step of the drag", "[shuffled]")
{
    Desk desk(true);
    playTen(desk);
    // Others have to move to make room for it around this one.
    REQUIRE_FALSE(desk.room->move(desk.queue()[1].id, desk.queue()[8].id));
    desk.turns();
    Draws draws;
    const auto drawn = draws.shuffled(desk.queue(), 1);
    REQUIRE(textOf(desk.room->setShuffle(true)) == "accepted");
    desk.turns();
    const auto expected = draws.with(drawn, 1, "x");
    REQUIRE(expected.back().fileName != "x");

    desk.holdFiles = true;
    desk.tunes["x"] = {122, analysisOf("x", 122, 96, Beat::Steady)};
    REQUIRE(desk.bus.beginTransaction("Arrastar").ok);
    desk.room->add({"x"});
    CHECK(desk.order() == namesOf(expected));
    REQUIRE(desk.bus.commitTransaction().ok);
    desk.turns();
    CHECK(desk.order() == namesOf(expected));
    CHECK(desk.room->state().notices.empty());

    REQUIRE(desk.undo());
    desk.turns();
    CHECK(desk.order() == namesOf(drawn));
    CHECK(desk.bus.snapshot().queueShuffle);
    desk.holdFiles = false;
}

TEST_CASE("No analysis changes a drawn order, and turning shuffle off brings the automatic order back", "[shuffled]")
{
    // The app was already choosing an order when the person turned shuffle on, or an analysis ends after that.
    const bool isChoosing = GENERATE(true, false);
    INFO((isChoosing ? "choosing" : "analyzing"));
    Desk desk(true);
    playFour(desk);
    REQUIRE(desk.order() == best);
    desk.holdOrder = isChoosing;
    // Its analysis fails or is slow, and the draw waits for neither.
    desk.add("late", 85, 96, Beat::Steady, isChoosing);
    REQUIRE(desk.calculations.size() == (isChoosing ? 1 : 0));
    const auto before = desk.order();
    const auto expected = namesOf(Draws{}.shuffled(desk.queue(), 1));
    REQUIRE(expected != before);
    REQUIRE(expected != best + " late");
    REQUIRE(textOf(desk.room->setShuffle(true)) == "accepted");
    CHECK(desk.order() == expected);
    desk.holdOrder = false;
    desk.turns();
    if (!isChoosing)
    {
        desk.tunes.at("late").failed = true;
        desk.learn();
    }
    CHECK(desk.order() == expected);

    REQUIRE(textOf(desk.room->setShuffle(false)) == "accepted");
    CHECK_FALSE(desk.bus.snapshot().queueShuffle);
    desk.turns();
    CHECK(desk.room->state().automaticOrder);
    // At the end, for being the farthest one in speed or for having no analysis.
    const auto ordered = desk.order();
    CHECK(ordered == best + " late");
    checkMix(desk);

    // One undo for the mode and the order that came a moment later, and one for having turned it on.
    REQUIRE(desk.undo());
    desk.turns();
    CHECK(desk.bus.snapshot().queueShuffle);
    CHECK(desk.order() == expected);
    REQUIRE(desk.redo());
    desk.turns();
    CHECK(desk.order() == ordered);
    REQUIRE(desk.undo());
    REQUIRE(desk.undo());
    CHECK_FALSE(desk.bus.snapshot().queueShuffle);
    CHECK(desk.order() == before);
}

TEST_CASE("Each new song takes a drawn place, and each undo takes out only the last one that came in", "[shuffled]")
{
    Desk desk(true);
    playTen(desk);
    // Songs that keep their index make the free ones pass them when another one comes in.
    REQUIRE_FALSE(desk.room->move(desk.queue()[6].id, desk.queue()[2].id));
    desk.choose(namesOf({desk.queue()[6]}), Crossfade, 8);
    desk.turns();
    const auto original = desk.order();
    Draws draws;
    std::vector<Queue> steps{draws.shuffled(desk.queue(), 1)};
    REQUIRE(textOf(desk.room->setShuffle(true)) == "accepted");
    desk.turns();
    REQUIRE(desk.order() == namesOf(steps.back()));

    const std::vector<std::string> files{"x", "y", "x"};
    for (const auto &name : files)
        steps.push_back(draws.with(steps.back(), 1, name));
    addFiles(desk, files);
    INFO(desk.mix());
    CHECK(desk.order() == namesOf(steps.back()));
    CHECK_FALSE(desk.order().ends_with("x y x"));
    // The same music twice is never heard twice in a row.
    CHECK(desk.order().find("x x") == std::string::npos);
    checkMix(desk);

    for (auto left = files.size(); left-- > 0;)
    {
        REQUIRE(desk.undo());
        desk.turns();
        CHECK(desk.order() == namesOf(steps[left]));
        checkMix(desk);
    }
    for (std::size_t back = 1; back <= files.size(); ++back)
    {
        REQUIRE(desk.redo());
        desk.turns();
        CHECK(desk.order() == namesOf(steps[back]));
    }
    // All the way back to before the shuffle.
    for (std::size_t i = 0; i <= files.size(); ++i)
        REQUIRE(desk.undo());
    desk.turns();
    CHECK(desk.order() == original);
    CHECK_FALSE(desk.bus.snapshot().queueShuffle);
}

TEST_CASE("Shuffle does not separate the two songs of the open editor, unless the person let the order do it",
          "[shuffled]")
{
    const bool waits = GENERATE(true, false);
    INFO((waits ? "the order waits for the editor" : "the order does not wait"));
    Desk desk(true);
    playTen(desk);
    desk.room->setOrderWaits(waits);
    const auto from = desk.queue()[3].id, to = desk.queue()[4].id;
    REQUIRE(textOf(desk.room->editTransition(to)) == "accepted");
    const auto editor = desk.room->state().editor.value().id;

    // Only for the draw: neither of them becomes fixed in the project.
    const auto held = [&](Queue queue) {
        for (auto &entry : queue)
            entry.fixed = entry.fixed || (waits && (entry.id == from || entry.id == to));
        return queue;
    };
    Draws draws;
    const auto shuffled = draws.shuffled(held(desk.queue()), 1);
    if (!waits)
    {
        const auto place = std::ranges::find(shuffled, to, &QueueEntry::id);
        // Otherwise this draw would say nothing.
        REQUIRE((place == shuffled.begin() || std::prev(place)->id != from));
    }
    REQUIRE(textOf(desk.room->setShuffle(true)) == "accepted");
    desk.turns();
    CHECK(desk.order() == namesOf(shuffled));
    CHECK(std::ranges::none_of(desk.queue(), &QueueEntry::fixed));
    const auto now = desk.room->state().editor;
    if (waits)
    {
        REQUIRE(now);
        CHECK(now->id == editor);
        // Nor does a new song come between them.
        const auto more = draws.with(shuffled, 1, "x");
        addFiles(desk, {"x"});
        CHECK(desk.order() == namesOf(more));
        REQUIRE(desk.room->state().editor);
        CHECK(textOf(desk.room->applyTransition(editor, BassSwap, 8)) == "accepted");
    }
    else
        CHECK_FALSE(now);
}

TEST_CASE("A project saved with shuffle on opens with its order, and goes on drawing", "[shuffled]")
{
    Desk desk(true);
    playFour(desk);
    desk.add("farthest", 85);
    const auto ordered = best + " farthest";
    REQUIRE(desk.order() == ordered);
    const auto drawn = namesOf(Draws{}.shuffled(desk.queue(), 1));
    REQUIRE(drawn != ordered);
    REQUIRE(textOf(desk.room->setShuffle(true)) == "accepted");
    desk.turns();
    const auto saved = desk.bus.snapshot();
    const auto revision = desk.bus.revision();
    REQUIRE(namesOf(saved.queue) == drawn);

    // The songs are analyzed again.
    for (auto &[name, tune] : desk.tunes)
        tune.known = false;
    desk.openRoom();
    desk.turns();
    CHECK_FALSE(desk.room->state().automaticOrder);
    desk.learn({"a", "far", "farther", "farthest", "near"});
    CHECK(desk.bus.snapshot() == saved);
    CHECK(desk.bus.revision() == revision);

    // The songs that were saved stay where they are, although nothing was heard yet (#320).
    addFiles(desk, {"x"});
    CHECK(desk.order() == namesOf(saved.queue) + " x");
    REQUIRE(desk.undo());
    desk.turns();
    CHECK(desk.order() == namesOf(saved.queue));

    // The app never ordered these songs since the project was opened, and now it does.
    desk.playAt(desk.songs().front().start + 5 * rate);
    REQUIRE(textOf(desk.room->setShuffle(false)) == "accepted");
    desk.turns();
    CHECK(desk.room->state().automaticOrder);
    CHECK(desk.order() == ordered);
}

TEST_CASE("The person turns shuffle on during a request to the AI, and the request still enters", "[shuffled]")
{
    Desk desk(true);
    playTen(desk);
    DraftSession drafts{desk.bus,
                        [&](const std::vector<Command> &commands, const ProjectSnapshot &after) {
                            return desk.room->assemble(commands, after);
                        },
                        [&](const std::vector<Command> &commands, const ProjectSnapshot &current) {
                            return room::refit(commands, current, desk.room->held());
                        }};
    const auto id = drafts.open("Pedido").value();
    std::optional hold = desk.room->holdOrder();
    // The AI wants the last song to be the next one.
    const auto last = desk.queue().back();
    const auto moved = room::moveSong(desk.queue(), desk.room->held(), last.id, std::nullopt);
    REQUIRE(drafts.find(id)->executeGroup("A tool", std::get<std::vector<Command>>(moved)).ok);

    // The hold is for what the app does by itself, and this is the person.
    const auto shuffled = Draws{}.shuffled(desk.queue(), 1);
    REQUIRE(textOf(desk.room->setShuffle(true)) == "accepted");
    desk.turns();
    CHECK(desk.order() == namesOf(shuffled));

    DraftSession::Answer answer;
    drafts.apply(id, [&](const auto &given) { answer = given; });
    REQUIRE(answer.outcome == DraftSession::Outcome::Applied);
    hold.reset();
    desk.turns();
    auto expected = shuffled;
    const auto place = std::ranges::find(expected, last.id, &QueueEntry::id);
    std::rotate(expected.begin() + 1, place, place + 1);
    CHECK(desk.order() == namesOf(expected));
    checkMix(desk);

    // Two steps, and each undo takes back only its own.
    REQUIRE(desk.undo());
    desk.turns();
    CHECK(desk.order() == namesOf(shuffled));
    CHECK(desk.bus.snapshot().queueShuffle);
}

TEST_CASE("Undoing the shuffle after a drawn song started keeps what was heard and brings back the rest", "[shuffled]")
{
    Desk desk(true);
    playTen(desk);
    const auto before = desk.queue();
    REQUIRE(textOf(desk.room->setShuffle(true)) == "accepted");
    desk.turns();
    REQUIRE(desk.queue()[1].id != before[1].id);
    const auto playing = desk.songs()[1];
    desk.playAt(playing.start + 20 * rate);
    REQUIRE(desk.room->state().playback->song.name == playing.name);
    CHECK_FALSE(desk.room->state().blocked.undo);

    auto expected = before;
    const auto place = std::ranges::find(expected, playing.entryId, &QueueEntry::id);
    std::rotate(expected.begin() + 1, place, place + 1);
    REQUIRE(desk.undo());
    desk.turns();
    CHECK_FALSE(desk.bus.snapshot().queueShuffle);
    CHECK(desk.order() == namesOf(expected));
    checkMix(desk);
    const auto now = desk.songs()[1];
    CHECK(now.start == playing.start);
    CHECK(now.clip.sourceOffsetSamples == playing.clip.sourceOffsetSamples);
    CHECK(now.clip.speed == playing.clip.speed);
}

namespace
{
// Shuffle is on, "a" is over and "x" plays, far from its change. The songs keep this order, because only the ones that
// Room::add() brings are drawn.
void playSecond(Desk &desk, const std::vector<std::string> &next)
{
    REQUIRE(textOf(desk.room->setShuffle(true)) == "accepted");
    desk.add("a", 120);
    desk.add("x", 122, 192);
    for (const auto &name : next)
        desk.add(name, 122);
    desk.playAt(desk.songs()[1].start + 20 * rate);
    const auto state = desk.room->state();
    REQUIRE(state.playback->song.name == "x");
    REQUIRE_FALSE(state.playback->mix);
    REQUIRE(state.playback->changeSample - desk.clock.now.sample > 30 * rate);
    REQUIRE(state.played.size() == 1);
}
} // namespace

TEST_CASE("With shuffle on, a song that goes back to the queue takes a drawn place, in one step of undo",
          "[requeueShuffled]")
{
    Desk desk(true);
    playSecond(desk, {"b", "c", "d", "e", "f"});
    const auto before = seen(desk);
    const auto old = desk.queue().front();
    Draws draws;
    // The first number was for the empty queue, when shuffle was turned on.
    draws.numbers.discard(1);
    std::set<std::string> orders;
    for (int i = 0; i < 6; ++i)
    {
        INFO("draw " << i);
        const auto expected = namesOf(
            room::insertShuffled(before.queue, 2, {generateId(), "a.wav", false, old.mediaId, {}}, draws.numbers()));
        orders.insert(expected);
        REQUIRE(textOf(desk.room->requeueSong(old.id)) == "accepted");
        // At once, and the app does not change it afterwards.
        CHECK(desk.order() == expected);
        desk.turns();
        const auto after = seen(desk);
        CHECK(namesOf(after.queue) == expected);
        CHECK(after.shuffle);
        checkMix(desk);
        const auto added = std::ranges::find(after.queue, std::optional(old.id), &QueueEntry::replacesEntryId);
        REQUIRE(added != after.queue.end());
        // The next draw may move it, and no other song became fixed on the way.
        CHECK(std::ranges::none_of(after.queue, &QueueEntry::fixed));
        CHECK(desk.queue().front() == old);
        CHECK(desk.room->state().played.empty());

        REQUIRE(desk.undo());
        desk.turns();
        CHECK(seen(desk) == before);
        CHECK(desk.room->state().played.size() == 1);
        REQUIRE(desk.redo());
        desk.turns();
        CHECK(seen(desk) == after);
        REQUIRE(desk.undo());
        desk.turns();
    }
    // Otherwise the end of the queue would pass for a draw.
    CHECK(orders.size() > 2);
}

TEST_CASE("With shuffle on, a song that goes back is not put next to itself when there is another place",
          "[requeueShuffled]")
{
    Desk desk(true);
    playSecond(desk, {"b", "c"});
    // The same file once more, at the end, where a song goes without shuffle.
    const auto old = desk.queue().front();
    const auto again = generateId();
    REQUIRE(
        desk.bus
            .executeGroup("Add", {AddToQueueCommand{again, old.fileName}, LinkQueueEntryCommand{again, *old.mediaId}})
            .ok);
    desk.turns();
    REQUIRE(desk.order() == "a x b c a");
    std::set<std::string> orders;
    for (int i = 0; i < 12; ++i)
    {
        REQUIRE(textOf(desk.room->requeueSong(old.id)) == "accepted");
        desk.turns();
        orders.insert(desk.order());
        REQUIRE(desk.undo());
        desk.turns();
    }
    CHECK(orders == std::set<std::string>{"a x a b c a", "a x b a c a"});
}

TEST_CASE("With shuffle on, a song that goes back after a chosen one stays there, in one step of undo",
          "[requeueShuffled]")
{
    const bool atEnd = GENERATE(false, true);
    INFO((atEnd ? "after the last song" : "between two songs"));
    Desk desk(true);
    playSecond(desk, {"b", "c", "d", "e", "f"});
    const auto before = seen(desk);
    const auto old = desk.queue().front();
    const std::string expected = atEnd ? "a x b c d e f a" : "a x b c a d e f";
    REQUIRE(textOf(desk.room->requeueSong(old.id, desk.entry(atEnd ? "f" : "c").id)) == "accepted");
    CHECK(desk.order() == expected);
    desk.turns();
    const auto after = seen(desk);
    CHECK(namesOf(after.queue) == expected);
    checkMix(desk);
    const auto added = std::ranges::find(after.queue, std::optional(old.id), &QueueEntry::replacesEntryId);
    REQUIRE(added != after.queue.end());
    const auto place = added - after.queue.begin();
    CHECK(added->fixed);
    CHECK(std::ranges::count_if(after.queue, &QueueEntry::fixed) == 1);

    REQUIRE(desk.undo());
    desk.turns();
    CHECK(seen(desk) == before);
    REQUIRE(desk.redo());
    desk.turns();
    CHECK(seen(desk) == after);

    // The place is of the person, so another draw does not take it.
    REQUIRE(textOf(desk.room->setShuffle(false)) == "accepted");
    REQUIRE(textOf(desk.room->setShuffle(true)) == "accepted");
    desk.turns();
    CHECK(desk.queue()[std::size_t(place)].id == added->id);
}

TEST_CASE("Undoing or redoing shuffle keeps a played fixed song in place, while a real move is still undone",
          "[shuffledFixed]")
{
    SECTION("Shuffle swaps free songs around a fixed one that then plays")
    {
        const bool isPlaying = GENERATE(true, false);
        INFO((isPlaying ? "playing" : "paused"));
        Desk desk(true);
        desk.add("a", 120, 160);
        desk.playAt(5 * rate);
        for (const auto *name : {"b", "c", "d", "e"})
            desk.add(name, 122);
        // Move "e" to index 3 (fixed): a b c e(fixed) d.
        REQUIRE_FALSE(desk.room->move(desk.entry("e").id, desk.entry("c").id));
        desk.turns();
        REQUIRE(desk.order() == "a b c e d");
        REQUIRE(desk.entry("e").fixed);

        // Hold unread songs so shuffle draws at least one ahead of "e" while moving "b"/"c" behind "e".
        desk.holdFiles = true;
        for (const auto *name : {"u1", "u2", "u3", "u4"})
        {
            desk.tunes[name] = {122, analysisOf(name, 122, 96, Beat::Steady)};
            desk.room->add({name});
        }
        const auto hasUnreadBefore = [&] {
            const auto q = desk.queue();
            const auto posOf = [&](const std::string &name) {
                return std::size_t(std::ranges::find(q, desk.entry(name).id, &QueueEntry::id) - q.begin());
            };
            const auto f = posOf("e");
            return f == 3 && (posOf("u1") < f || posOf("u2") < f || posOf("u3") < f || posOf("u4") < f) &&
                   (posOf("b") > f || posOf("c") > f);
        };
        for (int attempt = 0; attempt < 20; ++attempt)
        {
            REQUIRE(textOf(desk.room->setShuffle(true)) == "accepted");
            desk.turns();
            if (hasUnreadBefore())
                break;
            REQUIRE(textOf(desk.room->setShuffle(false)) == "accepted");
            desk.turns();
        }
        REQUIRE(hasUnreadBefore());
        const std::size_t fixedPos = 3;

        // Advance playback so "e" passes any unread song ahead of it and is currently playing.
        const auto playE = [&] {
            for (int step = 0; step < 8; ++step)
            {
                const auto songs = desk.songs();
                const auto eSong = std::ranges::find(songs, "e", &room::PlacedSong::name);
                if (eSong != songs.end())
                {
                    const auto prevEnd = eSong == songs.begin() ? eSong->start : std::prev(eSong)->end;
                    const auto target = std::max(eSong->start, prevEnd) + rate;
                    if (desk.clock.now.sample >= target)
                        break;
                    desk.playAt(target);
                }
                else
                    desk.playAt(songs.back().end + rate);
            }
        };
        playE();
        const auto eId = desk.entry("e").id;
        REQUIRE(desk.room->state().playback.has_value());
        REQUIRE(desk.room->state().playback->song.id == eId);
        const auto beforeUndo = desk.order();
        const auto qBefore = desk.queue();
        const auto eIndexBefore = std::size_t(std::ranges::find(qBefore, eId, &QueueEntry::id) - qBefore.begin());
        REQUIRE(eIndexBefore < fixedPos);

        if (!isPlaying)
            REQUIRE_FALSE(desk.room->pause());

        // Undo setShuffle(true): playing must NOT refuse, and paused must keep "e" (already heard) in place.
        CHECK_FALSE(desk.room->state().blocked.undo.has_value());
        REQUIRE(desk.undo());
        desk.turns();
        CHECK_FALSE(desk.bus.snapshot().queueShuffle);
        const auto afterUndo = desk.queue();
        CHECK(afterUndo.at(eIndexBefore).id == eId);

        // Redo setShuffle(true): must also succeed and keep "e" in place.
        CHECK_FALSE(desk.room->state().blocked.redo.has_value());
        REQUIRE(desk.redo());
        desk.turns();
        CHECK(desk.bus.snapshot().queueShuffle);
        CHECK(desk.queue().at(eIndexBefore).id == eId);
        CHECK(desk.order() == beforeUndo);
        desk.holdFiles = false;
    }

    SECTION("A song that the person actually moved is still recognized as moved on undo")
    {
        const bool withShuffle = GENERATE(false, true);
        INFO((withShuffle ? "with shuffle" : "without shuffle"));
        Desk desk(true);
        desk.add("a", 120, 160);
        desk.playAt(5 * rate);
        for (const auto *name : {"b", "c", "d"})
            desk.add(name, 122);
        if (withShuffle)
        {
            REQUIRE(textOf(desk.room->setShuffle(true)) == "accepted");
            desk.turns();
        }
        const auto movedId = desk.queue().back().id;
        const auto beforeMove = desk.order();
        REQUIRE_FALSE(desk.room->move(movedId, desk.queue().front().id));
        desk.turns();
        REQUIRE(desk.queue()[1].id == movedId);
        const auto afterMove = desk.order();

        // Advance into the moved song (past the transition) so it is currently playing.
        const auto song0 = desk.songs()[0];
        const auto song1 = desk.songs()[1];
        REQUIRE(song1.entryId == movedId);
        desk.playAt(song0.end + rate);
        REQUIRE(desk.room->state().playback->song.id == movedId);

        // While playing, undoing the real move is refused.
        CHECK(desk.room->state().blocked.undo.has_value());
        CHECK_FALSE(desk.undo());
        CHECK(desk.order() == afterMove);

        // Paused, undoing the real move puts the song back and redo moves it again.
        REQUIRE_FALSE(desk.room->pause());
        REQUIRE(desk.undo());
        desk.turns();
        CHECK(desk.order() == beforeMove);
        REQUIRE(desk.redo());
        desk.turns();
        CHECK(desk.order() == afterMove);
    }
}

TEST_CASE("The next mounted song stays in place within 30 s even with unread songs before it", "[shuffledNear]")
{
    // Queue: a (playing), u1 (unread), u2 (unread), nextSong (read, free), and more free read songs.
    const auto setup = [](Desk &desk, bool isNear) {
        desk.add("a", 120, 160);
        desk.playAt(5 * rate);
        desk.add("far3", 91);
        desk.add("far2", 89);
        desk.add("far1", 87);
        desk.holdFiles = true;
        for (const auto *name : {"u1", "u2"})
        {
            desk.tunes[name] = {122, analysisOf(name, 122, 96, Beat::Steady)};
            desk.room->add({name});
        }
        REQUIRE_FALSE(desk.room->move(desk.entry("u1").id, desk.entry("a").id));
        REQUIRE_FALSE(desk.room->move(desk.entry("u2").id, desk.entry("u1").id));
        desk.turns();
        const auto nextId = desk.queue()[3].id;
        REQUIRE(nextId == desk.entry("far3").id);
        REQUIRE_FALSE(desk.queue()[3].fixed);
        REQUIRE(desk.songs().size() >= 2);
        REQUIRE(desk.songs()[1].entryId == nextId);
        if (isNear)
            desk.playAt(desk.room->state().playback->changeSample - 15 * rate);
        else
            // More than 30 s (kNextStays), but within 31 s (kLastOrder) so automatic order runs despite unread songs.
            desk.playAt(desk.room->state().playback->changeSample - 30 * rate - rate / 2);
        return nextId;
    };

    SECTION("Turning shuffle on keeps the next mounted song as next within 30 s")
    {
        Desk desk(false);
        const auto nextId = setup(desk, true);
        const auto held = desk.room->held();
        CHECK(std::ranges::find(held.undrawn, nextId) != held.undrawn.end());

        // (b) Turning shuffle on repeatedly never replaces nextId as the next mounted song (mix.songs[1]).
        for (int i = 0; i < 6; ++i)
        {
            REQUIRE(textOf(desk.room->setShuffle(true)) == "accepted");
            CHECK(desk.songs()[1].entryId == nextId);
            if (i + 1 < 6)
                REQUIRE(textOf(desk.room->setShuffle(false)) == "accepted");
        }

        // (a) Adding new songs while shuffle is on also keeps nextId as mix.songs[1], even with unread songs ahead.
        for (const auto *name : {"x1", "x2", "x3", "x4"})
            desk.tunes[name] = {122, analysisOf(name, 122, 96, Beat::Steady)};
        desk.room->add({"x1", "x2", "x3", "x4"});
        CHECK(desk.songs()[1].entryId == nextId);
        desk.turns();
        CHECK(desk.songs()[1].entryId == nextId);
        desk.holdFiles = false;
    }

    SECTION("Adding under shuffle with unread songs still ahead of nextId keeps nextId at its exact queue index")
    {
        Desk desk(false);
        desk.add("a", 120, 160);
        desk.playAt(5 * rate);
        desk.add("far3", 91);
        desk.add("far2", 89);
        desk.add("far1", 87);
        REQUIRE(textOf(desk.room->setShuffle(true)) == "accepted");
        desk.turns();
        const auto nextId = desk.songs()[1].entryId;
        desk.holdFiles = true;
        for (const auto *name : {"u1", "u2"})
        {
            desk.tunes[name] = {122, analysisOf(name, 122, 96, Beat::Steady)};
            desk.room->add({name});
        }
        REQUIRE_FALSE(desk.room->move(desk.entry("u1").id, desk.entry("a").id));
        REQUIRE_FALSE(desk.room->move(desk.entry("u2").id, desk.entry("u1").id));
        desk.turns();
        REQUIRE(desk.queue()[3].id == nextId);
        REQUIRE_FALSE(desk.queue()[3].fixed);
        desk.playAt(desk.room->state().playback->changeSample - 15 * rate);

        for (const auto *name : {"x1", "x2", "x3", "x4"})
            desk.tunes[name] = {122, analysisOf(name, 122, 96, Beat::Steady)};
        desk.room->add({"x1", "x2", "x3", "x4"});
        CHECK(desk.queue()[3].id == nextId);
        desk.turns();
        CHECK(desk.songs()[1].entryId == nextId);
        desk.holdFiles = false;
    }

    SECTION("More than 30 s before the change, turning shuffle on may move the next mounted song")
    {
        Desk desk(false);
        const auto nextId = setup(desk, false);
        bool moved = false;
        for (int i = 0; i < 10 && !moved; ++i)
        {
            REQUIRE(textOf(desk.room->setShuffle(true)) == "accepted");
            moved = desk.songs()[1].entryId != nextId;
            REQUIRE(textOf(desk.room->setShuffle(false)) == "accepted");
        }
        CHECK(moved);
        desk.holdFiles = false;
    }

    SECTION("Automatic order keeps the next mounted song within 30 s, and may reorder it before that")
    {
        const bool isNear = GENERATE(true, false);
        INFO((isNear ? "within 30 s" : "more than 30 s"));
        Desk desk(true);
        desk.add("a", 120, 160);
        desk.playAt(5 * rate);
        desk.add("far3", 90);
        desk.add("far2", 91);
        desk.add("far1", 121);
        desk.add("near1", 120, 96, Beat::Steady, false);
        desk.add("near2", 122, 96, Beat::Steady, false);
        desk.holdFiles = true;
        for (const auto *name : {"u1", "u2"})
        {
            desk.tunes[name] = {122, analysisOf(name, 122, 96, Beat::Steady)};
            desk.room->add({name});
        }
        REQUIRE_FALSE(desk.room->move(desk.entry("u1").id, desk.entry("a").id));
        REQUIRE_FALSE(desk.room->move(desk.entry("u2").id, desk.entry("u1").id));
        desk.turns();
        const auto nextId = desk.queue()[3].id;
        REQUIRE(desk.songs()[1].entryId == nextId);
        REQUIRE_FALSE(desk.queue()[3].fixed);
        if (isNear)
            desk.playAt(desk.room->state().playback->changeSample - 15 * rate);
        else
            desk.playAt(desk.room->state().playback->changeSample - 30 * rate - rate / 2);
        desk.tunes.at("near1").known = true;
        desk.tunes.at("near2").known = true;
        desk.learn();
        desk.turns();
        if (isNear)
            CHECK(desk.songs()[1].entryId == nextId);
        else
            CHECK(desk.songs()[1].entryId != nextId);
        desk.holdFiles = false;
    }
}
