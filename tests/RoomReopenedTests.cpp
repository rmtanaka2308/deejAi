// Acceptance tests of a mix that was opened again and whose songs gave way sooner, because the person pressed Next
// before it was saved (#320). Only the mix knows where: nothing that happens around those songs may take that away
// (ADR 0009, part 4). The clock is simulated, and the songs are only their analyses.
#include "ChoiceDesk.h"
#include "DraftSession.h"
#include "QueueEdits.h"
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

TEST_CASE("Redoing song info keeps the early change saved with a reopened mix", "[room][reopenedUndo]")
{
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.add("c", 118);
    nextDuringFirst(desk, SongChange::Cut);
    openAgain(desk);
    const auto before = desk.bus.snapshot();
    REQUIRE_FALSE(desk.room->editSongInfo(desk.entry("a").id, "Maré", "Nina"));
    const auto edited = desk.bus.snapshot();
    desk.turns();
    REQUIRE(desk.undo());
    CHECK(desk.bus.snapshot() == before);
    REQUIRE(desk.redo());
    desk.turns();
    CHECK(desk.bus.snapshot() == edited);
}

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

// The same song as another version of the app reads it, with each beat 2 to 22 ms from where the mix has it.
std::shared_ptr<const media::AudioAnalysis> readAgain(const Tune &tune)
{
    auto analysis = *tune.analysis;
    auto &[bpm, beats, downbeats] = analysis.beats;
    bpm += 0.05;
    downbeats.clear();
    for (std::size_t i = 0; i < beats.size(); ++i)
    {
        beats[i] = std::llround((mix::test::beatSecond(int(i), tune.bpm) - 0.012) * rate);
        if (i % 4 == 0)
            downbeats.push_back(beats[i]);
    }
    analysis.grid =
        media::buildBeatGrid(analysis.beats, analysis.keyEnergy.energy, analysis.durationSamples, analysis.sampleRate);
    return std::make_shared<const media::AudioAnalysis>(std::move(analysis));
}

// A new version of the app may read all the songs again (#504).
TEST_CASE("In a mix that was opened again, another analysis of its songs changes nothing in it",
          "[room][reopenedAnalysis]")
{
    enum class Change
    {
        OfTheApp,
        Chosen,
        Next
    };
    const auto change = GENERATE(Change::OfTheApp, Change::Chosen, Change::Next);
    // When the new analyses end, in seconds from the start of the first change. The first one is before Play.
    const auto end = GENERATE(-1000.0, -10.0, -1.0, 1.0);
    INFO("change " << int(change) << ", analyses end at " << end << " s");
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.add("c", 118);
    if (change == Change::Chosen)
    {
        desk.choose("b", Crossfade, 8);
        desk.turns();
        REQUIRE(changeInto(desk, "b") == std::optional(Record{Crossfade, 8}));
    }
    if (change == Change::Next)
        nextDuringFirst(desk, SongChange::Transition);
    const auto saved = desk.bus.snapshot();
    const auto revision = desk.bus.revision();
    const auto songs = desk.songs();

    for (auto &[name, tune] : desk.tunes)
    {
        tune.analysis = readAgain(tune);
        tune.known = false;
    }
    desk.openRoom();
    desk.turns();
    const auto analysesEnd = room::changeStart({rate, 120, songs}, 1) + std::int64_t(end * rate);
    const auto learnAll = [&] {
        for (const auto *name : {"b", "a", "c"})
            desk.learn({name});
    };
    if (analysesEnd <= 0)
        learnAll();
    REQUIRE_FALSE(desk.room->play());
    // Until both changes are over.
    for (std::int64_t now = 0; now < songs[1].end + rate; now += rate / 50)
    {
        desk.clock.now.sample = now;
        if (now >= analysesEnd && !desk.tunes.at("a").known)
            learnAll();
        desk.turns(1);
    }
    REQUIRE(desk.tunes.at("a").known);
    INFO(desk.mix());
    CHECK(desk.bus.revision() == revision);
    CHECK(desk.bus.snapshot() == saved);

    // With these analyses a new mix would be another one.
    Desk other;
    for (const auto *name : {"a", "b", "c"})
    {
        other.add(name, desk.tunes.at(name).bpm, 96, Beat::Steady, false);
        other.tunes.at(name).analysis = desk.tunes.at(name).analysis;
        other.learn({name});
    }
    CHECK(other.songs()[1].start != songs[1].start);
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

namespace
{
// Adds a file through Room::add() (the path that draws when shuffle is on) and waits until it enters the mix.
void addFile(Desk &desk, const std::string &name, double bpm = 121)
{
    desk.tunes[name] = {bpm, analysisOf(name, bpm, 96, Beat::Steady)};
    const auto count = desk.songs().size() + 1;
    desk.room->add({name});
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

// Reopens a mix of four songs in an order the app would not choose, with saved cuts during the first and second songs.
// The first song plays for 80 s and gives way around 45 s, so at 5 s the next change is still more than 30 s away.
std::vector<room::PlacedSong> openWithTwoCuts(Desk &desk, SongChange how, bool shuffle = false)
{
    desk.holdOrder = true;
    desk.add("a", 120, 160);
    desk.add("far", 90);
    desk.add("c", 122);
    desk.add("d", 88);
    desk.playAt(45 * rate);
    REQUIRE_FALSE(desk.room->next(how));
    desk.turns();
    REQUIRE(desk.songs()[0].end < 55 * rate);
    desk.playAt(desk.songs()[1].start + 11 * rate);
    REQUIRE_FALSE(desk.room->next(how));
    desk.turns();
    REQUIRE(desk.songs()[1].end - desk.songs()[1].start < 25 * rate);
    REQUIRE_FALSE(desk.clock.pause());
    desk.turns();
    if (shuffle)
    {
        REQUIRE(desk.bus.execute(SetQueueShuffleCommand{true}).ok);
        desk.turns();
    }
    REQUIRE(desk.order() == "a far c d");
    const auto saved = openAgain(desk);
    desk.holdOrder = false;
    return saved;
}

// The first two saved changes stay just as they were saved.
void checkSavedCuts(const Desk &desk, const std::vector<room::PlacedSong> &saved)
{
    checkFirstChange(desk, saved);
    const auto songs = desk.songs();
    INFO(desk.mix());
    REQUIRE(songs.size() >= 3);
    CHECK(songs[1] == saved[1]);
    CHECK(songs[2].entryId == saved[2].entryId);
    CHECK(songs[2].start == saved[2].start);
    CHECK(songs[2].clip.sourceOffsetSamples == saved[2].clip.sourceOffsetSamples);
    CHECK(songs[2].clip.speed == saved[2].clip.speed);
    CHECK(songs[2].clip.fadeInBeats == saved[2].clip.fadeInBeats);
}
} // namespace

// Issue #441 (RF-31): the same rule of Case C still holds after Play.
TEST_CASE("In a mix that was opened again, new songs still come after the saved ones after Play",
          "[room][reopenedOrderPlaying]")
{
    const auto how = GENERATE(values(cutOrTransition));
    INFO((how == SongChange::Cut ? "Next with a cut" : "Next on the bar"));

    SECTION("With the automatic order, one or several new songs enter after the saved ones")
    {
        Desk desk(true);
        const auto saved = openWithTwoCuts(desk, how);
        desk.playAt(5 * rate);
        REQUIRE(desk.room->state().playback->changeSample - desk.clock.now.sample > 30 * rate);

        // One new song goes after the last saved song, keeping the saved order and cuts.
        desk.add("near", 121);
        CHECK(desk.order() == "a far c d near");
        checkSavedCuts(desk, saved);
        REQUIRE(desk.undo());
        desk.turns();
        CHECK(desk.order() == "a far c d");
        checkSavedCuts(desk, saved);
        REQUIRE(desk.redo());
        desk.turns();
        CHECK(desk.order() == "a far c d near");
        checkSavedCuts(desk, saved);
        REQUIRE(desk.undo());
        desk.turns();

        // Several new songs are ordered among themselves after the saved ones, without touching the saved ones.
        desk.orders.clear();
        desk.holdOrder = true;
        desk.add("near", 121);
        desk.add("slow", 91);
        desk.holdOrder = false;
        desk.turns();
        CHECK(desk.order() == "a far c d slow near");
        for (const auto &order : desk.orders)
            CHECK(order.starts_with("a far c d"));
        checkSavedCuts(desk, saved);
    }

    SECTION("With shuffle on, a song added by the person or by the AI is drawn after the saved ones")
    {
        Desk desk(true);
        const auto saved = openWithTwoCuts(desk, how, true);
        desk.playAt(5 * rate);
        REQUIRE(desk.room->state().playback->changeSample - desk.clock.now.sample > 30 * rate);

        // Person adds a song: any draw stays after the saved songs.
        for (int i = 0; i < 6; ++i)
        {
            addFile(desk, "x");
            CHECK(desk.order() == "a far c d x");
            checkSavedCuts(desk, saved);
            REQUIRE(desk.undo());
            desk.turns();
            REQUIRE(desk.order() == "a far c d");
        }
        // A second new song is drawn after the saved ones too, alongside the first new one.
        addFile(desk, "x");
        addFile(desk, "y");
        CHECK(desk.order().starts_with("a far c d "));
        checkSavedCuts(desk, saved);
        REQUIRE(desk.undo());
        REQUIRE(desk.undo());
        desk.turns();
        REQUIRE(desk.order() == "a far c d");

        // AI adds a song without afterId (#424): drawPlace() must also keep the saved songs in place.
        DraftSession drafts{desk.bus,
                            [&](const std::vector<Command> &commands, const ProjectSnapshot &after) {
                                return desk.room->assemble(commands, after);
                            },
                            [&](const std::vector<Command> &commands, const ProjectSnapshot &current) {
                                return room::refit(commands, current, desk.room->held());
                            }};
        const auto mediaId = desk.entry("a").mediaId.value();
        for (int i = 0; i < 6; ++i)
        {
            const auto id = drafts.open("Pedido").value();
            auto *draft = drafts.find(id);
            const auto project = draft->snapshot();
            auto edit = room::putSong(project, desk.room->held(), mediaId, std::nullopt);
            edit = desk.room->drawPlace(project, std::move(edit));
            REQUIRE(std::holds_alternative<std::vector<Command>>(edit));
            REQUIRE(draft->executeGroup("Colocar na fila", std::get<std::vector<Command>>(edit)).ok);
            DraftSession::Answer answer;
            drafts.apply(id, [&](const auto &given) { answer = given; });
            REQUIRE(answer.outcome == DraftSession::Outcome::Applied);
            desk.turns();
            CHECK(desk.order() == "a far c d a");
            checkSavedCuts(desk, saved);
            REQUIRE(desk.undo());
            desk.turns();
            REQUIRE(desk.order() == "a far c d");
            if (i == 0)
            {
                REQUIRE(desk.redo());
                desk.turns();
                CHECK(desk.order() == "a far c d a");
                checkSavedCuts(desk, saved);
                REQUIRE(desk.undo());
                desk.turns();
            }
        }
    }
}

TEST_CASE("In a mix that was opened again, removing or moving a saved song during playback keeps the rule for the "
          "others",
          "[room][reopenedOrderPlaying]")
{
    Desk desk(true);
    const auto saved = openWithTwoCuts(desk, SongChange::Cut);
    desk.playAt(5 * rate);

    SECTION("Removing a saved song")
    {
        REQUIRE_FALSE(desk.room->remove(desk.entry("d").id));
        desk.turns();
        REQUIRE(desk.order() == "a far c");
        checkSavedCuts(desk, saved);

        desk.holdOrder = true;
        desk.add("slow", 91);
        desk.add("near", 121);
        desk.holdOrder = false;
        desk.turns();
        CHECK(desk.order() == "a far c near slow");
        checkSavedCuts(desk, saved);
    }

    SECTION("Moving a saved song")
    {
        REQUIRE_FALSE(desk.room->move(desk.entry("c").id, desk.entry("d").id));
        desk.turns();
        REQUIRE(desk.order() == "a far d c");
        checkFirstChange(desk, saved);

        desk.holdOrder = true;
        desk.add("slow", 91);
        desk.add("near", 121);
        desk.holdOrder = false;
        desk.turns();
        CHECK(desk.order() == "a far d c near slow");
        checkFirstChange(desk, saved);
    }
}

TEST_CASE("After Play, new projects, the shuffle button and manual or AI edits still behave as before",
          "[room][reopenedOrderKeeps]")
{
    SECTION("In a new project, a new song still orders the unplayed ones after Play")
    {
        Desk desk(true);
        desk.add("a", 120, 160);
        desk.playAt(5 * rate);
        desk.add("far", 90);
        desk.add("near", 121);
        CHECK(desk.order() == "a near far");
    }

    SECTION("In a reopened mix after Play, the shuffle button shuffles all unplayed songs and off reorders them")
    {
        Desk desk(true);
        desk.holdOrder = true;
        desk.add("a", 120, 160);
        for (const auto &[name, bpm] :
             {std::pair{"far", 90.0}, std::pair{"c", 122.0}, std::pair{"slow", 91.0}, std::pair{"near", 121.0}})
            desk.add(name, bpm);
        openAgain(desk);
        desk.holdOrder = false;
        desk.playAt(5 * rate);
        REQUIRE(desk.order() == "a far c slow near");

        const auto drawn = room::shuffleOrder(desk.queue(), 1, std::mt19937_64{Desk::randomSeed}());
        REQUIRE_FALSE(std::ranges::equal(drawn, desk.queue(), {}, &QueueEntry::id, &QueueEntry::id));
        REQUIRE_FALSE(desk.room->setShuffle(true));
        desk.turns();
        CHECK(std::ranges::equal(drawn, desk.queue(), {}, &QueueEntry::id, &QueueEntry::id));

        REQUIRE(desk.undo());
        desk.turns();
        CHECK(desk.order() == "a far c slow near");
        REQUIRE(desk.redo());
        desk.turns();
        CHECK(std::ranges::equal(drawn, desk.queue(), {}, &QueueEntry::id, &QueueEntry::id));

        REQUIRE_FALSE(desk.room->setShuffle(false));
        desk.turns();
        INFO(desk.order());
        const auto far = desk.order().find("far"), slow = desk.order().find("slow");
        CHECK((slow == far + 4 || far == slow + 5));
        REQUIRE(desk.undo());
        desk.turns();
        CHECK(desk.bus.snapshot().queueShuffle);
        REQUIRE(desk.redo());
        desk.turns();
        CHECK_FALSE(desk.bus.snapshot().queueShuffle);
    }

    SECTION("In a reopened mix after Play, the person and the AI can still move or remove saved songs")
    {
        Desk desk(true);
        openWithTwoCuts(desk, SongChange::Cut);
        desk.playAt(5 * rate);

        REQUIRE_FALSE(desk.room->move(desk.entry("d").id, desk.entry("a").id));
        desk.turns();
        CHECK(desk.order() == "a d far c");
        REQUIRE_FALSE(desk.room->remove(desk.entry("far").id));
        desk.turns();
        CHECK(desk.order() == "a d c");
        REQUIRE(desk.undo());
        REQUIRE(desk.undo());
        desk.turns();
        CHECK(desk.order() == "a far c d");
        REQUIRE(desk.redo());
        REQUIRE(desk.redo());
        desk.turns();
        CHECK(desk.order() == "a d c");
        REQUIRE(desk.undo());
        REQUIRE(desk.undo());
        desk.turns();
        REQUIRE(desk.order() == "a far c d");

        DraftSession drafts{desk.bus,
                            [&](const std::vector<Command> &commands, const ProjectSnapshot &after) {
                                return desk.room->assemble(commands, after);
                            },
                            [&](const std::vector<Command> &commands, const ProjectSnapshot &current) {
                                return room::refit(commands, current, desk.room->held());
                            }};
        const auto id = drafts.open("Pedido").value();
        auto *draft = drafts.find(id);
        const auto moved =
            room::moveSong(draft->snapshot().queue, desk.room->held(), desk.entry("d").id, desk.entry("a").id);
        REQUIRE(std::holds_alternative<std::vector<Command>>(moved));
        REQUIRE(draft->executeGroup("Mover", std::get<std::vector<Command>>(moved)).ok);
        const auto removed = room::removeSong(draft->snapshot().queue, desk.room->held(), desk.entry("c").id);
        REQUIRE(std::holds_alternative<std::vector<Command>>(removed));
        REQUIRE(draft->executeGroup("Remover", std::get<std::vector<Command>>(removed)).ok);
        DraftSession::Answer answer;
        drafts.apply(id, [&](const auto &given) { answer = given; });
        REQUIRE(answer.outcome == DraftSession::Outcome::Applied);
        desk.turns();
        CHECK(desk.order() == "a d far");
        REQUIRE(desk.undo());
        desk.turns();
        CHECK(desk.order() == "a far c d");
        REQUIRE(desk.redo());
        desk.turns();
        CHECK(desk.order() == "a d far");
    }
}
} // namespace
