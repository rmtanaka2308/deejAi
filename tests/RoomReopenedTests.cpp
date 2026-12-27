// Acceptance tests of a mix that was opened again and whose songs gave way sooner, because the person pressed Next
// before it was saved (#320). Only the mix knows where: nothing that happens around those songs may take that away
// (ADR 0009, part 4). The clock is simulated, and the songs are only their analyses.
#include "ChoiceDesk.h"
#include "Room.h"
#include "ShuffleOrder.h"
#include "Timeline.h"
#include <algorithm>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::choice;
using room::SongChange;

// The person presses Next during the first song, 11 s after its start. It would play for some 48 s.
void nextDuringFirst(Desk &desk, SongChange how)
{
    desk.playAt(11 * rate);
    REQUIRE_FALSE(desk.room->next(how));
    desk.turns();
    INFO(desk.mix());
    REQUIRE(desk.songs()[0].end < 25 * rate);
    REQUIRE_FALSE(desk.clock.pause());
    desk.turns();
}

// Another day, with the playback at the start. Returns the mix that was saved.
std::vector<room::PlacedSong> openAgain(Desk &desk)
{
    const auto revision = desk.bus.revision();
    const auto saved = desk.songs();
    desk.openRoom();
    desk.turns();
    REQUIRE(desk.bus.revision() == revision);
    return saved;
}

// The first song gives way to the second one just as it was saved. How the second one ends is another change.
void checkFirstChange(const Desk &desk, const std::vector<room::PlacedSong> &saved)
{
    const auto songs = desk.songs();
    INFO(desk.mix());
    REQUIRE(songs.size() >= 2);
    CHECK(songs[0] == saved[0]);
    CHECK(songs[1].entryId == saved[1].entryId);
    CHECK(songs[1].start == saved[1].start);
    CHECK(songs[1].clip.sourceOffsetSamples == saved[1].clip.sourceOffsetSamples);
    CHECK(songs[1].clip.speed == saved[1].clip.speed);
    CHECK(songs[1].clip.fadeInBeats == saved[1].clip.fadeInBeats);
}

const auto cutOrTransition = {SongChange::Cut, SongChange::Transition};

// Case A.
TEST_CASE("In a mix that was opened again, undoing an edit of the second song brings back where the first gave way",
          "[room][reopenedUndo]")
{
    const auto how = GENERATE(values(cutOrTransition));
    const bool removes = GENERATE(true, false);
    INFO((how == SongChange::Cut ? "Next with a cut, " : "Next on the bar, ") << (removes ? "removed" : "moved"));
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.add("c", 118);
    desk.add("d", 122);
    nextDuringFirst(desk, how);
    const auto saved = openAgain(desk);
    const auto edit = [&] {
        const auto song = desk.entry("b").id;
        REQUIRE_FALSE((removes ? desk.room->remove(song) : desk.room->move(song, desk.entry("d").id)));
        desk.turns();
        // No longer before the same song, so it goes on to its own end.
        REQUIRE(desk.songs()[0].end > 40 * rate);
    };

    SECTION("It is the only edit")
    {
        const auto project = desk.bus.snapshot();
        edit();
        REQUIRE(desk.undo());
        desk.turns();
        checkFirstChange(desk, saved);
        CHECK(desk.queue() == project.queue);
        CHECK(desk.songs() == saved);
    }
    SECTION("Another edit already changed how the second song ends")
    {
        REQUIRE_FALSE(desk.room->remove(desk.entry("c").id));
        desk.turns();
        checkFirstChange(desk, saved);
        const auto before = desk.songs();
        edit();
        REQUIRE(desk.undo());
        desk.turns();
        REQUIRE(desk.order() == "a b d");
        checkFirstChange(desk, saved);
        CHECK(desk.songs() == before);
    }
}

// Case B.
TEST_CASE("In a mix that was opened again, a song still gives way where Next was pressed when the file is late",
          "[room][reopenedLate]")
{
    const bool analyzed = GENERATE(true, false);
    INFO((analyzed ? "already analyzed" : "not analyzed yet"));
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.add("c", 118);
    nextDuringFirst(desk, SongChange::Transition);
    for (auto &[name, tune] : desk.tunes)
        tune.known = analyzed;
    desk.filesArrive = false;
    const auto saved = openAgain(desk);
    // Only a song at another speed needs a file.
    REQUIRE(saved[1].clip.speed != 1);
    REQUIRE(room::isOnBeat(saved[0].transition));

    // As the app does, about 50 times a second, until the change that was saved would be over.
    REQUIRE_FALSE(desk.room->play());
    for (std::int64_t now = 0; now < saved[0].end; now += rate / 50)
    {
        desk.clock.now.sample = now;
        desk.turns(1);
    }
    const auto songs = desk.songs();
    INFO(desk.mix());
    REQUIRE(songs.size() == 3);
    // The file is not needed any more, so the next song is not silent.
    CHECK(songs[1].clip.speed == 1);
    // At the same point. There is time for that, because the app decides 2.5 s before it and an edit takes 2 s.
    CHECK(std::abs(songs[1].start - saved[1].start) <= rate / 10);
    // The short change takes 3 s, and one sample may come from the rounding to beats.
    CHECK(songs[0].end >= songs[1].start);
    CHECK(songs[0].end <= songs[1].start + 3 * rate + 1);
    // And the last one comes after it without a hole.
    CHECK(songs[2].start <= songs[1].end);

    // Back at the start there is time for the file again, and the mix is the one that was saved.
    desk.filesArrive = true;
    desk.playAt(0);
    INFO(desk.mix());
    CHECK(desk.songs() == saved);
}

// The person may go back to any point around that change, more than once, and the file may come at any time.
// The music is heard between `first` and `from` before that, in seconds from the change that was saved.
void goBackAround(double first, double from)
{
    enum class File
    {
        Never,
        BeforeTheChange,
        DuringTheChange
    };
    const auto file = GENERATE(File::Never, File::BeforeTheChange, File::DuringTheChange);
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.add("c", 118);
    nextDuringFirst(desk, SongChange::Transition);
    const auto saved = openAgain(desk);
    REQUIRE(saved[1].clip.speed != 1);
    const auto at = [&](double seconds) { return saved[1].start + std::int64_t(std::llround(seconds * rate)); };
    const auto arrival = at(file == File::BeforeTheChange ? -2.3 : 0.5);

    for (int step = -25; step <= 5; ++step)
    {
        const auto back = step / 5.0;
        INFO("file " << int(file) << ", from " << first << " to " << from << " s back to " << back << " s");
        const auto listen = [&](double begin, double end, bool comes) {
            for (auto now = at(begin); now < at(end); now += rate / 10)
            {
                desk.filesArrive = comes && file != File::Never && now >= arrival;
                desk.clock.now.sample = now;
                desk.turns(1);
                const auto songs = desk.songs();
                const auto start = room::changeStart({rate, 120, songs}, 1);
                // Either the next song has sound, or there is still time to give up on its file.
                const bool isSafe =
                    songs[1].clip.speed == 1 || desk.filesArrive || (now < start && start - now > 5 * rate / 2);
                if (!isSafe || songs[1].start > songs[0].end || songs[2].start > songs[1].end)
                {
                    INFO(desk.mix());
                    FAIL("At " << double(now - saved[1].start) / rate << " s");
                }
            }
        };
        REQUIRE_FALSE(desk.room->play());
        listen(first, from, false);
        listen(back, from, false);
        listen(back, 4, true);
        const auto songs = desk.songs();
        INFO(desk.mix());
        // The first song still gives way there, or as soon as an edit is heard after a jump to later than that. With
        // the file, the change may wait for the next bar, which is 2 s long.
        CHECK(songs[1].start >= saved[1].start - rate / 10);
        CHECK(songs[1].start <= std::max(saved[1].start, at(back + 2)) + 21 * rate / 10);

        // As saved again, for the next point.
        desk.filesArrive = true;
        desk.playAt(0);
        CHECK(desk.songs() == saved);
    }
}

// Two tests, because each one takes long in Debug.
TEST_CASE("In a mix that was opened again, going back around a change whose file is late never leaves silence",
          "[room][reopenedBack]")
{
    goBackAround(-3, 1);
}
// So close to the change, the app gives up on the file later than when the music got there by itself.
TEST_CASE("In a mix that was opened again, going back after a jump to right before a change never leaves silence",
          "[room][reopenedBackJump]")
{
    goBackAround(-1.5, -1.4);
}

TEST_CASE("In a mix that was opened again, nothing changes while it plays when the files are ready",
          "[room][reopenedLate]")
{
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.add("c", 118);
    nextDuringFirst(desk, SongChange::Transition);
    const auto saved = openAgain(desk);
    const auto revision = desk.bus.revision();
    REQUIRE_FALSE(desk.room->play());
    for (std::int64_t now = 0; now < saved[2].start; now += rate / 50)
    {
        desk.clock.now.sample = now;
        desk.turns(1);
    }
    CHECK(desk.bus.revision() == revision);
}

// Case C.
TEST_CASE("In a mix that was opened again, a new song comes after the ones that were saved", "[room][reopenedOrder]")
{
    const auto how = GENERATE(values(cutOrTransition));
    INFO((how == SongChange::Cut ? "Next with a cut" : "Next on the bar"));
    Desk desk(true);
    // The person left them in an order that the app would not choose.
    desk.holdOrder = true;
    desk.add("a", 120);
    desk.add("far", 90);
    desk.add("c", 122);
    nextDuringFirst(desk, how);
    REQUIRE(desk.order() == "a far c");
    const auto saved = openAgain(desk);
    desk.holdOrder = false;

    SECTION("With the automatic order, the app only orders the new ones")
    {
        desk.orders.clear();
        // They arrive together.
        desk.holdOrder = true;
        desk.add("slow", 91);
        desk.add("near", 121);
        desk.holdOrder = false;
        desk.turns();
        CHECK(desk.order() == "a far c near slow");
        for (const auto &order : desk.orders)
            CHECK(order.starts_with("a far c"));
    }
    SECTION("With shuffle, the new one only takes a place after them")
    {
        REQUIRE(desk.bus.execute(SetQueueShuffleCommand{true}).ok);
        desk.turns();
        REQUIRE(desk.order() == "a far c");
        // Any draw.
        for (int i = 0; i < 6; ++i)
        {
            desk.tunes["x"] = {121, analysisOf("x", 121, 96, Beat::Steady)};
            desk.room->add({"x"});
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (desk.songs().size() < 4 && std::chrono::steady_clock::now() < deadline)
            {
                desk.jobs->pump();
                desk.turns(1);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            REQUIRE(desk.songs().size() == 4);
            CHECK(desk.order() == "a far c x");
            checkFirstChange(desk, saved);
            REQUIRE(desk.undo());
            desk.turns();
            REQUIRE(desk.order() == "a far c");
        }
    }
    checkFirstChange(desk, saved);
    CHECK(desk.songs()[1] == saved[1]);
}
TEST_CASE("In a mix that was opened again, the person may still turn shuffle on and off for all the songs",
          "[room][reopenedOrder]")
{
    Desk desk(true);
    desk.holdOrder = true;
    for (const auto &[name, bpm] : {std::pair{"a", 120.0}, std::pair{"far", 90.0}, std::pair{"c", 122.0},
                                    std::pair{"slow", 91.0}, std::pair{"near", 121.0}})
        desk.add(name, bpm);
    openAgain(desk);
    desk.holdOrder = false;
    REQUIRE(desk.order() == "a far c slow near");
    // The first draw of the Sala, among all the places.
    const auto drawn = room::shuffleOrder(desk.queue(), 0, std::mt19937_64{Desk::randomSeed}());
    REQUIRE_FALSE(std::ranges::equal(drawn, desk.queue(), {}, &QueueEntry::id, &QueueEntry::id));
    REQUIRE_FALSE(desk.room->setShuffle(true));
    desk.turns();
    CHECK(std::ranges::equal(drawn, desk.queue(), {}, &QueueEntry::id, &QueueEntry::id));

    REQUIRE_FALSE(desk.room->setShuffle(false));
    desk.turns();
    INFO(desk.order());
    // The app groups the songs of about the same speed again.
    const auto far = desk.order().find("far"), slow = desk.order().find("slow");
    CHECK((slow == far + 4 || far == slow + 5));
}

TEST_CASE("In a mix that was opened again, a new song may go anywhere after the person turned shuffle on",
          "[room][reopenedOrder]")
{
    Desk desk(true);
    desk.holdOrder = true;
    for (const auto &[name, bpm] : {std::pair{"a", 120.0}, std::pair{"far", 90.0}, std::pair{"c", 122.0}})
        desk.add(name, bpm);
    openAgain(desk);
    desk.holdOrder = false;
    REQUIRE_FALSE(desk.room->setShuffle(true));
    desk.turns();
    std::mt19937_64 draws{Desk::randomSeed};
    draws();
    const auto addNew = [&] {
        desk.tunes["x"] = {121, analysisOf("x", 121, 96, Beat::Steady)};
        desk.room->add({"x"});
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (desk.songs().size() < 4 && std::chrono::steady_clock::now() < deadline)
        {
            desk.jobs->pump();
            desk.turns(1);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        REQUIRE(desk.songs().size() == 4);
    };
    const auto lineOf = [](const std::vector<QueueEntry> &queue) {
        std::string line;
        for (const auto &entry : queue)
            line += (line.empty() ? "" : " ") + entry.fileName.substr(0, entry.fileName.find('.'));
        return line;
    };
    bool isElsewhere = false;
    for (int i = 0; i < 6; ++i)
    {
        const auto expected =
            lineOf(room::insertShuffled(desk.queue(), 0, QueueEntry{generateId(), "x", false, {}, {}}, draws()));
        addNew();
        CHECK(desk.order() == expected);
        isElsewhere = isElsewhere || !desk.order().ends_with(" x");
        REQUIRE(desk.undo());
        desk.turns();
    }
    CHECK(isElsewhere);

    // Without the shuffle, the songs are again as they were saved, and stay before the new ones.
    REQUIRE(desk.undo());
    desk.turns();
    REQUIRE(desk.order() == "a far c");
    addNew();
    desk.turns();
    CHECK(desk.order() == "a far c x");
}
} // namespace
