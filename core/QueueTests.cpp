// The queue of the Sala in the project (RF-30, ADR 0010).
#include "CommandBus.h"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace
{
using namespace deejai;

// What the app adds to the project when it finishes reading a file.
struct Reading
{
    Id entry, media = generateId(), track = generateId(), clip = generateId();

    Command import() const
    {
        return ImportMediaCommand{media, "media/" + media + ".wav", "", 480000};
    }
    std::vector<Command> mount() const
    {
        return {AddTrackCommand{track, "Song"}, CreateClipCommand{clip, track, media, 0, 0, 480000},
                LinkQueueEntryCommand{entry, media, clip}};
    }
    std::vector<Command> commands() const
    {
        auto all = mount();
        all.insert(all.begin(), import());
        return all;
    }
};

struct Sala
{
    CommandBus bus;
    std::vector<Id> affected;

    Sala()
    {
        bus.addObserver([this](const ChangeEvent &event) { affected = event.affectedIds; });
    }
    std::vector<QueueEntry> queue() const
    {
        return bus.snapshot().queue;
    }
    // The file names in the order of the queue. A star marks the ones that are fixed.
    std::string order() const
    {
        std::string names;
        for (const auto &entry : queue())
            names += (names.empty() ? "" : " ") + entry.fileName + (entry.fixed ? "*" : "");
        return names;
    }
    // One step, which must also survive undo and redo.
    void edit(const std::vector<Command> &commands)
    {
        const auto before = bus.snapshot();
        const auto result = bus.executeGroup("Edit", commands);
        INFO((result.error ? result.error->message : ""));
        REQUIRE(result.ok);
        const auto after = bus.snapshot();
        REQUIRE(after != before);
        REQUIRE(bus.undo().ok);
        REQUIRE(bus.snapshot() == before);
        REQUIRE(bus.redo().ok);
        REQUIRE(bus.snapshot() == after);
    }
    Id add(const std::string &fileName)
    {
        const auto id = generateId();
        edit({AddToQueueCommand{id, fileName}});
        CHECK(affected == std::vector{id});
        return id;
    }
    std::optional<ChosenTransition> choiceOf(const Id &id) const
    {
        const auto entries = queue();
        const auto found = std::ranges::find(entries, id, &QueueEntry::id);
        REQUIRE(found != entries.end());
        return found->chosenTransition;
    }
    void choose(const Id &id, const ChosenTransition &choice)
    {
        CAPTURE(static_cast<int>(choice.type), choice.beats);
        edit({SetChosenTransitionCommand{id, choice}});
        CHECK(choiceOf(id) == choice);
        CHECK(affected == std::vector{id});
    }
};
} // namespace

TEST_CASE("Songs enter at the end of the queue, move and leave", "[command_bus][queue]")
{
    Sala sala;
    const auto a = sala.add("a"), b = sala.add("b"), c = sala.add("c"), d = sala.add("d");
    CHECK(sala.queue() == std::vector<QueueEntry>{{a, "a"}, {b, "b"}, {c, "c"}, {d, "d"}});

    // The place that the person chose stays theirs.
    const std::pair<MoveInQueueCommand, const char *> moves[] = {
        {{d}, "d* a b c"},
        {{d, c}, "a b c d*"},
        {{a, b}, "b a* c d*"},
        {{d, b}, "b d* a* c"},
        // Already there, so all it does is fix it.
        {{b}, "b* d* a* c"},
        // Ordering the queue by itself moves without fixing.
        {{c, b, false}, "b* c d* a*"},
    };
    for (const auto &[move, expected] : moves)
    {
        CAPTURE(expected);
        sala.edit({move});
        CHECK(sala.order() == expected);
        CHECK(sala.affected == std::vector{move.entryId});
        const auto revision = sala.bus.revision();
        REQUIRE(sala.bus.execute(move).ok);
        CHECK(sala.bus.revision() == revision);
    }

    sala.edit({SetQueueFixedCommand{d, false}});
    CHECK(sala.order() == "b* c d a*");
    sala.edit({RemoveFromQueueCommand{b}});
    CHECK(sala.order() == "c d a*");
    // Each command of a group sees what the ones before it did.
    const auto e = generateId();
    sala.edit({AddToQueueCommand{e, "e"}, MoveInQueueCommand{e, c}, RemoveFromQueueCommand{c}});
    CHECK(sala.order() == "e* d a*");
}

TEST_CASE("Undo takes out the last song that entered, and what was read for the others stays",
          "[command_bus][queue][history]")
{
    Sala sala;
    const Reading first{sala.add("a.mp3")}, second{sala.add("b.mp3")};
    // The app reads the files after both entered, so these steps come after the ones of the person.
    REQUIRE(sala.bus.executeAutomaticGroup("Read", first.commands()).ok);
    REQUIRE(sala.bus.executeAutomaticGroup("Read", second.commands()).ok);
    const auto both = sala.bus.snapshot();
    const QueueEntry a{first.entry, "a.mp3", false, first.media, first.clip};
    CHECK(both.queue == std::vector<QueueEntry>{a, {second.entry, "b.mp3", false, second.media, second.clip}});

    for (int round = 0; round < 2; ++round)
    {
        // Undo carries every automatic step after the edit, so the Sala puts back what it had read for the first song.
        // This is also the only way for a media to leave the project, and the entry stops pointing to it.
        const auto result = sala.bus.undo([&](const ProjectSnapshot &, const ProjectSnapshot &proposed) {
            CHECK(proposed.queue == std::vector<QueueEntry>{{first.entry, "a.mp3"}});
            CHECK(proposed.media.empty());
            return HistoryDecision{std::nullopt, first.commands()};
        });
        REQUIRE(result.ok);
        CHECK(sala.queue() == std::vector{a});
        CHECK(sala.bus.snapshot().media.size() == 1);
        REQUIRE(sala.bus.redo().ok);
        CHECK(sala.bus.snapshot() == both);
    }
}

TEST_CASE("A song leaves the queue with its clip, unless the Sala unlinks it first", "[command_bus][queue]")
{
    Sala sala;
    // The same song twice, with the same media, and a third time still out of the mix.
    const Reading first{sala.add("a.mp3")};
    Reading second{sala.add("a.mp3")};
    second.media = first.media;
    const auto third = sala.add("a.mp3");
    sala.edit(first.commands());
    sala.edit(second.mount());
    sala.edit({LinkQueueEntryCommand{third, first.media}});
    const QueueEntry one{first.entry, "a.mp3", false, first.media, first.clip},
        two{second.entry, "a.mp3", false, first.media, second.clip}, three{third, "a.mp3", false, first.media};
    REQUIRE(sala.queue() == std::vector{one, two, three});

    // A person who deletes a song in the Estúdio wants it gone. If its entry stayed, the Sala would mount it again.
    // Undo brings the clip and the entry back in one step, in the same place.
    for (const auto &command : {Command(DeleteClipCommand{first.clip}), Command(RemoveTrackCommand{first.track})})
    {
        CAPTURE(commandName(command));
        sala.edit({command});
        CHECK(sala.queue() == std::vector{two, three});
        CHECK(std::ranges::count(sala.affected, first.entry) == 1);
        REQUIRE(sala.bus.undo().ok);
        CHECK(sala.queue() == std::vector{one, two, three});
    }

    // The Sala takes out of the mix a song that went far back in the queue. It is still in the queue, already read.
    sala.edit({LinkQueueEntryCommand{first.entry, first.media}, RemoveTrackCommand{first.track}});
    const QueueEntry waiting{first.entry, "a.mp3", false, first.media};
    CHECK(sala.queue() == std::vector{waiting, two, three});

    // Any other edit of the clip leaves the queue alone. The first part of a divided clip is still the song.
    const auto rest = generateId(), copy = generateId();
    for (const auto &command :
         {Command(SplitClipCommand{second.clip, rest, 4}), Command(DeleteClipCommand{rest}),
          Command(DuplicateClipCommand{second.clip, copy, 30}), Command(DeleteClipCommand{copy}),
          Command(MoveClipCommand{second.clip, second.track, 8}), Command(SetClipSpeedCommand{second.clip, 1.25})})
    {
        CAPTURE(commandName(command));
        sala.edit({command});
        CHECK(sala.queue() == std::vector{waiting, two, three});
    }

    // Linking again replaces what the entry had, here with another file and then back. No clip leaves the mix.
    const Reading other{second.entry};
    sala.edit(other.commands());
    CHECK(sala.queue() ==
          std::vector<QueueEntry>{waiting, {second.entry, "a.mp3", false, other.media, other.clip}, three});
    sala.edit({LinkQueueEntryCommand{second.entry, first.media, second.clip}});
    CHECK(sala.queue() == std::vector{waiting, two, three});
    CHECK(sala.bus.snapshot().tracks.size() == 2);

    // The other way around, the clip stays. Whoever wants both gone removes the track.
    sala.edit({RemoveFromQueueCommand{second.entry}});
    CHECK(sala.queue() == std::vector{waiting, three});
    CHECK(sala.bus.snapshot().tracks.at(0).clips.at(0).id == second.clip);
}

TEST_CASE("The bus tells when an edit changed only the queue", "[command_bus][queue]")
{
    CommandBus bus;
    CHECK_FALSE(bus.onlyQueueChanged());
    const Reading song{generateId()};
    const auto other = generateId();
    const auto changesOnlyQueue = [&](const std::vector<Command> &commands) {
        REQUIRE(bus.executeGroup("Edit", commands).ok);
        const bool only = bus.onlyQueueChanged();
        // Going back and forth changes the same things.
        REQUIRE(bus.undo().ok);
        CHECK(bus.onlyQueueChanged() == only);
        REQUIRE(bus.redo().ok);
        CHECK(bus.onlyQueueChanged() == only);
        return only;
    };
    CHECK(changesOnlyQueue({AddToQueueCommand{song.entry, "a.mp3"}, AddToQueueCommand{other, "b.mp3"}}));
    CHECK_FALSE(changesOnlyQueue({song.import()}));
    CHECK_FALSE(changesOnlyQueue(song.mount()));
    CHECK(changesOnlyQueue({LinkQueueEntryCommand{song.entry, song.media}}));
    CHECK(changesOnlyQueue({LinkQueueEntryCommand{song.entry, song.media, song.clip}}));
    CHECK(changesOnlyQueue({MoveInQueueCommand{other}}));
    CHECK(changesOnlyQueue({SetQueueFixedCommand{other, false}}));

    const Command queued = MoveInQueueCommand{other, song.entry};
    CHECK_FALSE(changesOnlyQueue({queued, SetProjectTempoCommand{121}}));
    CHECK_FALSE(changesOnlyQueue({SetVolumeCommand{song.track, -3}, MoveInQueueCommand{other}}));
    CHECK_FALSE(changesOnlyQueue({queued, MoveClipCommand{song.clip, song.track, 4}}));
    // What the review adds on top counts too.
    REQUIRE(bus.execute(MoveInQueueCommand{other}).ok);
    REQUIRE(bus.undo([&](const auto &, const auto &) {
                   return HistoryDecision{std::nullopt, {SetVolumeCommand{song.track, -6}}};
               })
                .ok);
    CHECK_FALSE(bus.onlyQueueChanged());

    CHECK(changesOnlyQueue({RemoveFromQueueCommand{other}}));
    // An edit given up erases the notes, so the bus no longer knows.
    REQUIRE_FALSE(bus.execute(MoveInQueueCommand{other}).ok);
    CHECK_FALSE(bus.onlyQueueChanged());
    // The entry leaves with its track, which is heard.
    CHECK_FALSE(changesOnlyQueue({RemoveTrackCommand{song.track}}));
}

// ADR 0013, from here to the end.
TEST_CASE("The transition of a song is chosen, changed and erased, one step each", "[command_bus][queue][choice]")
{
    Sala sala;
    const auto a = sala.add("a"), b = sala.add("b");
    const auto before = sala.queue();
    CHECK_FALSE(sala.choiceOf(b));
    const auto changesNothing = [&](const Command &command) {
        const auto revision = sala.bus.revision();
        REQUIRE(sala.bus.execute(command).ok);
        CHECK(sala.bus.revision() == revision);
    };

    for (const auto &choice :
         {ChosenTransition{TransitionType::BassSwap, 32, a}, ChosenTransition{TransitionType::Crossfade, 6.2, a},
          ChosenTransition{TransitionType::Fade, 4, a}, ChosenTransition{TransitionType::Cut, 0, a}})
    {
        sala.choose(b, choice);
        changesNothing(SetChosenTransitionCommand{b, choice});
    }
    sala.choose(b, {TransitionType::Crossfade, 6.2, a});
    // Equal is what would be stored.
    changesNothing(SetChosenTransitionCommand{b, ChosenTransition{TransitionType::Crossfade, 6.2 + 1e-12, a}});

    sala.edit({SetChosenTransitionCommand{b}});
    CHECK(sala.queue() == before);
    CHECK(sala.affected == std::vector{b});
    changesNothing(SetChosenTransitionCommand{b});
}

TEST_CASE("A chosen transition waits while its two songs are apart", "[command_bus][queue][choice]")
{
    Sala sala;
    const auto a = sala.add("a"), b = sala.add("b"), c = sala.add("c");
    const ChosenTransition choice{TransitionType::BassSwap, 16, a};
    sala.choose(b, choice);

    // Another song between them, the two in the other order, and together again.
    const std::pair<MoveInQueueCommand, const char *> moves[] = {
        {{c, a, false}, "a c b"}, {{b, std::nullopt, false}, "b a c"}, {{b, a, false}, "a b c"}};
    for (const auto &[move, expected] : moves)
    {
        CAPTURE(expected);
        sala.edit({move});
        CHECK(sala.order() == expected);
        CHECK(sala.choiceOf(b) == choice);
        CHECK(sala.affected == std::vector{move.entryId});
    }
    // Nor does reading the file or holding the place touch it.
    const Reading read{b};
    sala.edit(read.commands());
    sala.edit({SetQueueFixedCommand{b, true}});
    CHECK(sala.choiceOf(b) == choice);

    // A project may be opened while the two are apart, and the choice may be erased or replaced there.
    sala.edit({MoveInQueueCommand{c, a, false}});
    const auto apart = sala.bus.snapshot();
    const auto opened = CommandBus::fromSnapshot(apart);
    REQUIRE(opened);
    CHECK(opened.bus->snapshot() == apart);
    sala.edit({SetChosenTransitionCommand{b}});
    CHECK_FALSE(sala.choiceOf(b));
    REQUIRE(sala.bus.undo().ok);
    // Each song keeps one choice only.
    sala.choose(b, {TransitionType::Cut, 0, c});
}

TEST_CASE("A song that leaves the queue takes along every choice made for it", "[command_bus][queue][choice]")
{
    Sala sala;
    const Reading song{sala.add("a")};
    const auto &a = song.entry;
    const auto b = sala.add("b"), c = sala.add("c"), d = sala.add("d");
    sala.edit(song.commands());
    sala.choose(b, {TransitionType::Fade, 8, a});
    // Two songs may have a choice for the same one, because the first choice waits.
    sala.edit({MoveInQueueCommand{c, a, false}});
    sala.choose(c, {TransitionType::BassSwap, 32, a});
    sala.edit({MoveInQueueCommand{d, c, false}});
    const ChosenTransition other{TransitionType::Crossfade, 12, c};
    sala.choose(d, other);
    const auto before = sala.queue();

    // The song leaves by itself, or with its clip or its track.
    for (const auto &command : {Command(RemoveFromQueueCommand{a}), Command(DeleteClipCommand{song.clip}),
                                Command(RemoveTrackCommand{song.track})})
    {
        CAPTURE(commandName(command));
        // It also checks that one undo brings everything back.
        sala.edit({command});
        CHECK(sala.order() == "c d b");
        CHECK_FALSE(sala.choiceOf(b));
        CHECK_FALSE(sala.choiceOf(c));
        CHECK(sala.choiceOf(d) == other);
        for (const auto &id : {a, b, c})
            CHECK(std::ranges::count(sala.affected, id) == 1);
        CHECK(std::ranges::count(sala.affected, d) == 0);
        REQUIRE(sala.bus.undo().ok);
        CHECK(sala.queue() == before);
    }

    // The choice of the song that leaves goes with it. The ones before it keep theirs.
    sala.edit({RemoveFromQueueCommand{d}});
    CHECK(sala.affected == std::vector{d});
    CHECK(sala.choiceOf(c) == before[1].chosenTransition);
}

TEST_CASE("With the same song twice in the queue, a choice is for one of the places", "[command_bus][queue][choice]")
{
    Sala sala;
    const Reading first{sala.add("a")};
    const auto b = sala.add("b");
    Reading again{sala.add("a")};
    again.media = first.media;
    const auto c = sala.add("c");
    sala.edit(first.commands());
    sala.edit(again.mount());

    const ChosenTransition intoB{TransitionType::BassSwap, 16, first.entry},
        intoC{TransitionType::Fade, 2, again.entry};
    sala.choose(b, intoB);
    sala.choose(c, intoC);
    // The song is the same, but this place is not the one before.
    CHECK_FALSE(
        sala.bus.execute(SetChosenTransitionCommand{b, ChosenTransition{TransitionType::Cut, 0, again.entry}}).ok);

    sala.edit({RemoveFromQueueCommand{again.entry}});
    CHECK(sala.choiceOf(b) == intoB);
    CHECK_FALSE(sala.choiceOf(c));
    REQUIRE(sala.bus.undo().ok);
    sala.edit({DeleteClipCommand{first.clip}});
    CHECK_FALSE(sala.choiceOf(b));
    CHECK(sala.choiceOf(c) == intoC);
}

TEST_CASE("An impossible choice of transition is refused and changes nothing", "[command_bus][queue][choice]")
{
    Sala sala;
    const auto a = sala.add("a"), b = sala.add("b"), c = sala.add("c");
    const Reading song{a};
    sala.edit(song.commands());
    // What is refused below must not touch this one.
    sala.choose(b, {TransitionType::Fade, 4, a});

    const auto refuse = [&](const Id &entry, const ChosenTransition &choice, ErrorCode code) {
        CAPTURE(entry, static_cast<int>(choice.type), choice.beats, choice.previousEntryId);
        const auto before = sala.bus.snapshot();
        const auto revision = sala.bus.revision();
        const auto result = sala.bus.execute(SetChosenTransitionCommand{entry, choice});
        REQUIRE_FALSE(result.ok);
        CHECK(result.error->code == code);
        CHECK(sala.bus.snapshot() == before);
        CHECK(sala.bus.revision() == revision);
    };
    const auto cutAfter = [](const Id &previous) { return ChosenTransition{TransitionType::Cut, 0, previous}; };
    // One song between them, the one after instead of the one before, the first of the queue, and itself.
    refuse(c, cutAfter(a), ErrorCode::InvalidValue);
    refuse(b, cutAfter(c), ErrorCode::InvalidValue);
    refuse(a, cutAfter(c), ErrorCode::InvalidValue);
    refuse(b, cutAfter(b), ErrorCode::InvalidValue);
    for (const auto &[id, code] : {std::pair{Id("song"), ErrorCode::InvalidId}, std::pair{Id(), ErrorCode::InvalidId},
                                   std::pair{generateId(), ErrorCode::NotFound},
                                   // Only entries have a place in the queue.
                                   std::pair{song.media, ErrorCode::NotFound}})
    {
        refuse(id, cutAfter(a), code);
        refuse(b, cutAfter(id), code);
        CHECK_FALSE(sala.bus.execute(SetChosenTransitionCommand{id}).ok);
    }

    using enum TransitionType;
    constexpr auto kNan = std::numeric_limits<double>::quiet_NaN(), kInfinity = std::numeric_limits<double>::infinity();
    for (const auto &[type, beats] :
         {std::pair{Cut, 1.0}, std::pair{Cut, -1.0}, std::pair{Fade, 0.0}, std::pair{Fade, 3.0}, std::pair{Fade, 16.0},
          std::pair{Crossfade, 0.0}, std::pair{Crossfade, -4.0}, std::pair{BassSwap, 0.0}, std::pair{BassSwap, kNan},
          std::pair{Crossfade, kInfinity}, std::pair{static_cast<TransitionType>(99), 4.0}})
        refuse(b, {type, beats, a}, ErrorCode::InvalidValue);
}

TEST_CASE("Choosing a transition changes only the queue, so the engine has nothing to load",
          "[command_bus][queue][choice]")
{
    Sala sala;
    const auto a = sala.add("a"), b = sala.add("b");
    // Each one leaves the bus after a redo, and then after an undo.
    for (const auto &command :
         {SetChosenTransitionCommand{b, ChosenTransition{TransitionType::BassSwap, 32, a}},
          SetChosenTransitionCommand{b, ChosenTransition{TransitionType::Cut, 0, a}}, SetChosenTransitionCommand{b}})
    {
        REQUIRE(sala.bus.execute(command).ok);
        CHECK(sala.bus.onlyQueueChanged());
        REQUIRE(sala.bus.undo().ok);
        CHECK(sala.bus.onlyQueueChanged());
        REQUIRE(sala.bus.redo().ok);
        CHECK(sala.bus.onlyQueueChanged());
    }
    // Also when it is erased because the other song left.
    sala.choose(b, {TransitionType::Fade, 2, a});
    REQUIRE(sala.bus.execute(RemoveFromQueueCommand{a}).ok);
    CHECK(sala.bus.onlyQueueChanged());
    CHECK_FALSE(sala.choiceOf(b));
}
