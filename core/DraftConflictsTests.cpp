// When a request to the AI no longer fits the project of the person (RF-12, ADR 0005).
#include "CommandBus.h"
#include "DraftConflicts.h"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <utility>
#include <vector>

namespace deejai
{
// For Catch2 to print a failure.
std::ostream &operator<<(std::ostream &out, const DraftConflict &conflict)
{
    return out << "kind " << static_cast<int>(conflict.kind) << " '" << conflict.name << "' " << conflict.id;
}
} // namespace deejai

namespace
{
using namespace deejai;
using Commands = std::vector<Command>;
using Conflicts = std::vector<DraftConflict>;
const Id kMaster{kMasterOutputId};

struct Song
{
    std::string name;
    // Empty when the file does not say it.
    std::string title;
    Id media = generateId(), track = generateId(), clip = generateId(), entry = generateId();

    // What the app adds to the project when it finishes reading a file.
    Commands mount(double startBeat) const
    {
        return {AddToQueueCommand{entry, name + ".mp3"},
                ImportMediaCommand{media, "media/" + media + ".wav", "", 480000, title}, AddTrackCommand{track, name},
                CreateClipCommand{clip, track, media, startBeat, 0, 480000}, LinkQueueEntryCommand{entry, media, clip}};
    }
};

// A project with three songs and a request open on it. The two sides never see each other.
struct Request
{
    Song drums{"Drums", "Drums loop"}, bass{"Bass", "Bass loop"}, vocals{"Vocals", ""};
    Id strings = generateId();
    Id echoes = generateId(), delay = generateId(), transition = generateId();
    Id compressor = generateId(), eq = generateId(), limiter = generateId();
    CommandBus project;
    ProjectSnapshot origin;
    std::unique_ptr<CommandBus> draft;
    Commands commands;

    // `before` is what else the project already has, one step for each command.
    explicit Request(const Commands &before = {})
    {
        personDoes(drums.mount(0));
        personDoes(bass.mount(16));
        personDoes(vocals.mount(32));
        personDoes({AddBusCommand{echoes, "Echoes"}, AddEffectCommand{delay, echoes, "delay", {}},
                    AddEffectCommand{compressor, drums.track, "compressor", {}},
                    AddEffectCommand{eq, drums.track, "eq3", {}}, AddEffectCommand{limiter, drums.track, "limiter", {}},
                    SetTransitionInfoCommand{transition, TransitionType::Crossfade, drums.clip, bass.clip, 4}});
        // The last edit before the request, for the person to undo.
        personDoes({ImportMediaCommand{strings, "media/strings.wav", "", 480000, "Strings"}});
        personDoes(before);
        origin = project.snapshot();
        draft = CommandBus::fromSnapshot(origin).bus;
        REQUIRE(draft);
    }

    void personDoes(const Commands &edits)
    {
        for (const auto &edit : edits)
            REQUIRE(project.execute(edit).ok);
    }
    void aiDoes(const Commands &edits)
    {
        for (const auto &edit : edits)
        {
            REQUIRE(draft->execute(edit).ok);
            commands.push_back(edit);
        }
    }
    // `held` are the songs that the Sala keeps in their place.
    Conflicts conflicts(const std::vector<Id> &held = {}) const
    {
        return findDraftConflicts(origin, project.snapshot(), draft->snapshot(), commands, held);
    }
};
} // namespace

// Each row is one object, with an edit of it for each side. The edits touch different fields when they can, because the
// whole object is what conflicts.
TEST_CASE("Two sides conflict when they edit the same object, and never when the objects are different", "[draft]")
{
    struct Row
    {
        DraftConflict conflict;
        Command person;
        Command ai;
    };
    const auto rowsOf = [](const Request &r) -> std::vector<Row> {
        const auto &project = r.origin.id;
        return {
            {{ConflictKind::Tempo, project, ""}, SetTimeSignatureCommand{3, 4}, SetTimeSignatureCommand{6, 8}},
            {{ConflictKind::Master, kMaster, ""}, SetVolumeCommand{kMaster, -3}, SetVolumeCommand{kMaster, -6}},
            // With the name that the person sees now.
            {{ConflictKind::Track, r.bass.track, "Low end"},
             RenameTrackCommand{r.bass.track, "Low end"},
             SetPanCommand{r.bass.track, 0.5}},
            {{ConflictKind::Bus, r.echoes, "Echoes"}, SetVolumeCommand{r.echoes, -3}, SetMuteCommand{r.echoes, true}},
            {{ConflictKind::Effect, r.delay, "Echoes"},
             SetEffectParamsCommand{r.echoes, r.delay, {{"wetMix", 0.5}}},
             SetEffectParamsCommand{r.echoes, r.delay, {{"timeMs", 500}}}},
            // Its media has no title, so the track says which song it is.
            {{ConflictKind::Clip, r.vocals.clip, "Vocals"},
             MoveClipCommand{r.vocals.clip, r.vocals.track, 40},
             SetClipFadesCommand{r.vocals.clip, 1, 1}},
            {{ConflictKind::Curve, r.vocals.track, "Vocals"},
             AddAutomationPointsCommand{r.vocals.track, "volumeDb", {{0, 0}}},
             AddAutomationPointsCommand{r.vocals.track, "volumeDb", {{8, -6}}}},
            {{ConflictKind::Transition, r.transition, "Drums loop → Bass loop"},
             SetTransitionInfoCommand{r.transition, TransitionType::Crossfade, r.drums.clip, r.bass.clip, 2},
             SetTransitionInfoCommand{r.transition, TransitionType::BassSwap, r.drums.clip, r.bass.clip, 4}},
            {{ConflictKind::QueueEntry, r.bass.entry, "Bass.mp3"},
             SetQueueFixedCommand{r.bass.entry, true},
             LinkQueueEntryCommand{r.bass.entry, r.bass.media}},
            {{ConflictKind::TrackOrder, project, ""},
             ReorderTrackCommand{r.vocals.track, 0},
             ReorderTrackCommand{r.vocals.track, 1}},
            {{ConflictKind::EffectOrder, r.drums.track, "Drums"},
             ReorderEffectCommand{r.drums.track, r.limiter, 0},
             ReorderEffectCommand{r.drums.track, r.limiter, 1}},
            {{ConflictKind::QueueOrder, project, ""},
             MoveInQueueCommand{r.vocals.entry, std::nullopt, false},
             MoveInQueueCommand{r.vocals.entry, r.drums.entry, false}},
        };
    };
    const auto count = rowsOf(Request{}).size();
    for (std::size_t person = 0; person < count; ++person)
        for (std::size_t ai = 0; ai < count; ++ai)
        {
            Request request;
            const auto rows = rowsOf(request);
            request.personDoes({rows[person].person});
            request.aiDoes({rows[ai].ai});
            INFO("person: " << rows[person].conflict << ", AI: " << rows[ai].conflict);
            CHECK(request.conflicts() == (person == ai ? Conflicts{rows[ai].conflict} : Conflicts{}));
        }
}

TEST_CASE("New songs of both sides never conflict", "[draft]")
{
    Request request;
    // The app reading files during the request, which is not even an edit of the person.
    const Song read{"Read", "Read"}, asked{"Asked", "Asked"};
    REQUIRE(request.project.executeAutomaticGroup("Montagem", read.mount(48)).ok);
    request.aiDoes(asked.mount(64));
    request.aiDoes({MoveInQueueCommand{asked.entry, request.drums.entry}, ReorderTrackCommand{asked.track, 1}});
    CHECK(request.conflicts().empty());
}

TEST_CASE("A command that is no longer valid says what is missing", "[draft]")
{
    Request request;
    SECTION("the person deleted the track that the AI edited")
    {
        request.aiDoes({SetVolumeCommand{request.bass.track, -6}});
        request.personDoes({RemoveTrackCommand{request.bass.track}});
        CHECK(request.conflicts() == Conflicts{{ConflictKind::Track, request.bass.track, "Bass"}});
    }
    SECTION("the person deleted the track where the AI put a clip")
    {
        request.aiDoes({CreateClipCommand{generateId(), request.bass.track, request.drums.media, 64, 0, 1000}});
        request.personDoes({RemoveTrackCommand{request.bass.track}});
        CHECK(request.conflicts() == Conflicts{{ConflictKind::Track, request.bass.track, "Bass"}});
    }
    SECTION("the person undid, from before the request, the song that the AI used")
    {
        request.aiDoes({CreateClipCommand{generateId(), request.bass.track, request.strings, 64, 0, 1000}});
        REQUIRE(request.project.undo().ok);
        CHECK(request.conflicts() == Conflicts{{ConflictKind::Media, request.strings, "Strings"}});
    }
    SECTION("both deleted the same clip")
    {
        request.aiDoes({DeleteClipCommand{request.vocals.clip}});
        request.personDoes({DeleteClipCommand{request.vocals.clip}});
        CHECK(request.conflicts() == Conflicts{{ConflictKind::Clip, request.vocals.clip, "Vocals"}});
    }
    SECTION("the place that the AI chose no longer exists")
    {
        // Nothing that the command names has changed, so it says what the AI could not move.
        request.aiDoes({ReorderTrackCommand{request.bass.track, 2}});
        request.personDoes({RemoveTrackCommand{request.drums.track}});
        CHECK(request.conflicts() == Conflicts{{ConflictKind::Track, request.bass.track, "Bass"}});
    }
    SECTION("the person deleted the EQ that the AI gave a curve")
    {
        const auto &drums = request.drums;
        request.aiDoes({AddAutomationPointsCommand{drums.track, request.eq + ".lowGainDb", {{0, -24}}}});
        request.personDoes({RemoveEffectCommand{drums.track, request.eq}});
        CHECK(request.conflicts() == Conflicts{{ConflictKind::Effect, request.eq, "Drums"}});
    }
    SECTION("the AI itself deleted what it could not move")
    {
        // No project has what the command names, but the answer still has to say something.
        const Id first = generateId(), second = generateId();
        request.aiDoes({AddTrackCommand{first, "First"}, AddTrackCommand{second, "Second"},
                        ReorderTrackCommand{first, 4}, RemoveTrackCommand{first}, RemoveTrackCommand{second}});
        request.personDoes({RemoveTrackCommand{request.drums.track}});
        const DraftConflict deleted{ConflictKind::Track, request.drums.track, "Drums"};
        CHECK(std::ranges::count(request.conflicts(), deleted) == 1);
    }
}

// Every command here is still valid, so applying them would lose an edit without a word.
TEST_CASE("A request that would take an edit of the person with it conflicts", "[draft]")
{
    Request request;
    SECTION("the AI deleted the track where the person put a clip")
    {
        const auto clip = generateId();
        request.aiDoes({RemoveTrackCommand{request.drums.track}});
        request.personDoes({CreateClipCommand{clip, request.drums.track, request.bass.media, 64, 0, 1000}});
        CHECK(request.conflicts() == Conflicts{{ConflictKind::Clip, clip, "Bass loop"}});
    }
    SECTION("the AI deleted the bus where the person sent a track")
    {
        request.aiDoes({RemoveBusCommand{request.echoes}});
        request.personDoes({RouteTrackCommand{request.vocals.track, request.echoes}});
        CHECK(request.conflicts() == Conflicts{{ConflictKind::Track, request.vocals.track, "Vocals"}});
    }
    SECTION("the AI changed a volume and put it back, and the person changed it")
    {
        request.aiDoes({SetVolumeCommand{request.bass.track, -6}, SetVolumeCommand{request.bass.track, 0}});
        request.personDoes({SetVolumeCommand{request.bass.track, -3}});
        CHECK(request.conflicts() == Conflicts{{ConflictKind::Track, request.bass.track, "Bass"}});
    }
}

TEST_CASE("What ends up equal is no conflict", "[draft]")
{
    Request request;
    request.aiDoes({SetVolumeCommand{request.bass.track, -6}});
    SECTION("the person undid and redid")
    {
        REQUIRE(request.project.undo().ok);
        REQUIRE(request.project.redo().ok);
        CHECK(request.project.snapshot() == request.origin);
    }
    SECTION("the person changed the same track and put it back")
    {
        request.personDoes({SetMuteCommand{request.bass.track, true}, SetMuteCommand{request.bass.track, false}});
    }
    SECTION("both did the same")
    {
        request.personDoes({SetVolumeCommand{request.bass.track, -6}});
    }
    SECTION("the person undid what the AI does not use")
    {
        REQUIRE(request.project.undo().ok);
        CHECK(request.project.snapshot() != request.origin);
    }
    CHECK(request.conflicts().empty());
}

TEST_CASE("A draft that switches shuffle back cannot overwrite the person's choice", "[draft]")
{
    Request request;
    request.aiDoes({SetQueueShuffleCommand{true}});
    request.personDoes({SetQueueShuffleCommand{true}});
    CHECK(request.conflicts().empty());
    request.aiDoes({SetQueueShuffleCommand{false}});
    CHECK(request.conflicts() == Conflicts{{ConflictKind::QueueShuffle, request.origin.id, ""}});
}

// The AI worked out its beats from the BPM that it read.
TEST_CASE("A new BPM of the person conflicts with clips, curves and transitions of the AI", "[draft]")
{
    Request request;
    const auto &vocals = request.vocals;
    const std::vector<Commands> kinds{{MoveClipCommand{vocals.clip, vocals.track, 40}},
                                      {AddAutomationPointsCommand{vocals.track, "volumeDb", {{40, -6}}}},
                                      {SetTransitionInfoCommand{request.transition, TransitionType::Crossfade,
                                                                request.drums.clip, request.bass.clip, 2}}};
    const auto &timed = kinds[GENERATE(0U, 1U, 2U)];
    const Conflicts tempo{{ConflictKind::Tempo, request.origin.id, ""}};

    SECTION("changed by the person")
    {
        request.aiDoes(timed);
        request.personDoes({SetProjectTempoCommand{128}});
        CHECK(request.conflicts() == tempo);
    }
    SECTION("changed by both, to the same")
    {
        request.aiDoes({SetProjectTempoCommand{128}});
        request.aiDoes(timed);
        request.personDoes({SetProjectTempoCommand{128}});
        CHECK(request.conflicts().empty());
    }
    SECTION("changed by the AI, with the clips edited by the person")
    {
        // The same as the person editing first and asking later.
        request.aiDoes({SetProjectTempoCommand{128}});
        request.personDoes(timed);
        CHECK(request.conflicts().empty());
    }
    SECTION("changed by the person, and the AI edited nothing with a time")
    {
        request.aiDoes({RenameTrackCommand{vocals.track, "Voice"}, SetVolumeCommand{kMaster, -6},
                        AddToQueueCommand{generateId(), "other.mp3"}});
        request.personDoes({SetProjectTempoCommand{128}});
        CHECK(request.conflicts().empty());
    }
}

// Every pair that a side put in another order has to stay in that order. A new item counts as added at the end.
TEST_CASE("Both sides may reorder a list while the two orders fit together", "[draft]")
{
    Request request;
    const auto &drums = request.drums, &bass = request.bass, &vocals = request.vocals;
    const auto &project = request.origin.id;
    SECTION("the two orders fit")
    {
        request.aiDoes({MoveInQueueCommand{drums.entry, bass.entry, false}});
        request.personDoes({MoveInQueueCommand{vocals.entry, std::nullopt, false}});
        CHECK(request.conflicts().empty());
    }
    SECTION("the song before the place that the AI chose is now the last one")
    {
        request.aiDoes({MoveInQueueCommand{vocals.entry, drums.entry, false}});
        request.personDoes({MoveInQueueCommand{drums.entry, vocals.entry, false}});
        CHECK(request.conflicts() == Conflicts{{ConflictKind::QueueOrder, project, ""}});
    }
    SECTION("a deleted track makes the number that the AI chose mean another place")
    {
        request.aiDoes({ReorderTrackCommand{vocals.track, 1}});
        request.personDoes({RemoveTrackCommand{drums.track}});
        CHECK(request.conflicts() == Conflicts{{ConflictKind::TrackOrder, project, ""}});
    }
    SECTION("the same for a new effect, which would end up after the limiter")
    {
        const auto added = generateId();
        request.aiDoes(
            {AddEffectCommand{added, drums.track, "delay", {}}, ReorderEffectCommand{drums.track, added, 2}});
        request.personDoes({RemoveEffectCommand{drums.track, request.compressor}});
        CHECK(request.conflicts() == Conflicts{{ConflictKind::EffectOrder, drums.track, "Drums"}});
    }
}

// ADR 0012, decision 3. The Sala does this while it reads files and keeps only some of the songs in the mix.
TEST_CASE("What the app links to a song by itself is no conflict with the AI moving it or taking it out", "[draft]")
{
    const bool removes = GENERATE(false, true);
    CAPTURE(removes);
    const Song late{"Late", "Late"};
    const auto asks = [&](Request &request, const Id &song) {
        request.aiDoes(
            {removes ? Command{RemoveFromQueueCommand{song}} : Command{MoveInQueueCommand{song, request.drums.entry}}});
    };
    const auto appDoes = [](Request &request, const Commands &commands) {
        REQUIRE(request.project.executeAutomaticGroup("Montagem", commands).ok);
    };
    // All that mount() does after the song is in the queue.
    const auto mounted = late.mount(48);
    const Commands read(mounted.begin() + 1, mounted.end());

    SECTION("the file was read")
    {
        Request request{{mounted.front()}};
        asks(request, late.entry);
        appDoes(request, read);
        CHECK(request.conflicts().empty());
    }
    SECTION("the song entered the mix")
    {
        Request request{{mounted[0], mounted[1], LinkQueueEntryCommand{late.entry, late.media}}};
        asks(request, late.entry);
        appDoes(request, {mounted[2], mounted[3], mounted[4]});
        CHECK(request.conflicts().empty());
    }
    SECTION("the song left the mix")
    {
        Request request{mounted};
        asks(request, late.entry);
        appDoes(request, {LinkQueueEntryCommand{late.entry, late.media}, RemoveTrackCommand{late.track}});
        CHECK(request.conflicts().empty());
    }
    SECTION("the song has another clip")
    {
        Request request{mounted};
        asks(request, late.entry);
        const auto clip = generateId();
        appDoes(request, {CreateClipCommand{clip, late.track, late.media, 64, 0, 480000},
                          LinkQueueEntryCommand{late.entry, late.media, clip}, DeleteClipCommand{late.clip}});
        CHECK(request.conflicts().empty());
    }

    // The song is no longer the one that the AI read about.
    const Conflicts expected{{ConflictKind::QueueEntry, late.entry, "Late.mp3"}};
    SECTION("the entry has another media")
    {
        Request request{mounted};
        asks(request, late.entry);
        appDoes(request, {LinkQueueEntryCommand{late.entry, request.strings}});
        CHECK(request.conflicts() == expected);
    }
    SECTION("the entry lost its media")
    {
        Request request{mounted};
        asks(request, late.entry);
        // The last command of mount() is the link.
        REQUIRE(request.project.undo().ok);
        CHECK(request.conflicts() == expected);
    }
}

TEST_CASE("A song that passed one that was not read is no conflict with the order of the AI", "[draft]")
{
    const Song strings{"Strings", ""};
    Request request{strings.mount(48)};
    // "Bass" was not read in time, so "Vocals" plays after "Drums".
    const auto &drums = request.drums, &bass = request.bass, &vocals = request.vocals;
    request.aiDoes({MoveInQueueCommand{strings.entry, bass.entry}});
    REQUIRE(
        request.project.executeAutomaticGroup("Montagem", {MoveInQueueCommand{vocals.entry, drums.entry, false}}).ok);
    CHECK(request.conflicts({drums.entry, vocals.entry}).empty());
    // Only what plays is excused.
    CHECK(request.conflicts() == Conflicts{{ConflictKind::QueueOrder, request.origin.id, ""}});
}

TEST_CASE("The AI and the person moving the same song conflict, whatever is playing", "[draft]")
{
    const Song strings{"Strings", ""};
    Request request{strings.mount(48)};
    const auto &drums = request.drums, &bass = request.bass;
    const Command next = MoveInQueueCommand{strings.entry, drums.entry},
                  later = MoveInQueueCommand{strings.entry, bass.entry};
    SECTION("the AI puts it before the place that the person chose")
    {
        request.personDoes({later});
        request.aiDoes({next});
    }
    SECTION("the AI puts it after the place that the person chose")
    {
        request.personDoes({next});
        request.aiDoes({later});
    }
    CHECK_FALSE(request.conflicts({drums.entry}).empty());
}

// ADR 0013: the choice is part of the queue entry of the song that comes in.
TEST_CASE("The transition chosen for a song conflicts like any other edit of its place in the queue", "[draft]")
{
    Request request;
    const auto &drums = request.drums, &bass = request.bass, &vocals = request.vocals;
    const auto choose = [&](TransitionType type, double beats) -> Command {
        return SetChosenTransitionCommand{bass.entry, ChosenTransition{type, beats, drums.entry}};
    };
    const Conflicts onBass{{ConflictKind::QueueEntry, bass.entry, "Bass.mp3"}};

    SECTION("the two sides chose differently")
    {
        request.personDoes({choose(TransitionType::BassSwap, 32)});
        request.aiDoes({choose(TransitionType::BassSwap, 16)});
        CHECK(request.conflicts() == onBass);
    }
    SECTION("the two sides chose the same")
    {
        request.personDoes({choose(TransitionType::BassSwap, 32)});
        request.aiDoes({choose(TransitionType::BassSwap, 32)});
        CHECK(request.conflicts().empty());
    }
    SECTION("the person chose, and the AI moved the song")
    {
        request.personDoes({choose(TransitionType::Fade, 4)});
        request.aiDoes({MoveInQueueCommand{bass.entry, vocals.entry}});
        CHECK(request.conflicts() == onBass);
    }
    // Only the order changes, so both edits fit and the choice waits for the two songs to meet again.
    SECTION("the person chose, and the AI moved the song, which already had its place fixed")
    {
        request.personDoes({SetQueueFixedCommand{bass.entry, true}});
        request.origin = request.project.snapshot();
        request.draft = CommandBus::fromSnapshot(request.origin).bus;
        REQUIRE(request.draft);

        request.personDoes({choose(TransitionType::Fade, 4)});
        request.aiDoes({MoveInQueueCommand{bass.entry, vocals.entry}});
        CHECK(request.conflicts().empty());
        REQUIRE(request.project.executeGroup("AI", request.commands).ok);
        const auto queue = request.project.snapshot().queue;
        CHECK(queue.at(2).id == bass.entry);
        CHECK(queue[2].chosenTransition == ChosenTransition{TransitionType::Fade, 4, drums.entry});
    }
    SECTION("the person chose for one song, and the AI for another")
    {
        request.personDoes({choose(TransitionType::Fade, 4)});
        request.aiDoes(
            {SetChosenTransitionCommand{vocals.entry, ChosenTransition{TransitionType::Cut, 0, bass.entry}}});
        CHECK(request.conflicts().empty());
    }
    SECTION("the AI took out the other song, and the choice of the person would go with it")
    {
        request.personDoes({choose(TransitionType::Fade, 4)});
        request.aiDoes({RemoveFromQueueCommand{drums.entry}});
        CHECK(request.conflicts() == onBass);
    }
    SECTION("the person took out the song that the AI chose to come from")
    {
        request.aiDoes({choose(TransitionType::Fade, 4)});
        request.personDoes({RemoveFromQueueCommand{drums.entry}});
        CHECK(request.conflicts() == Conflicts{{ConflictKind::QueueEntry, drums.entry, "Drums.mp3"}});
    }
    SECTION("the person put a song between the two that the AI chose for")
    {
        request.aiDoes({choose(TransitionType::Fade, 4)});
        request.personDoes({MoveInQueueCommand{vocals.entry, drums.entry}});
        CHECK_FALSE(request.conflicts().empty());
    }
}

// ADR 0014: the new entry points to the one that it replaces, and each one is replaced once at most.
TEST_CASE("A song that goes back to the queue conflicts only when the other side changed the old one", "[draft]")
{
    Request request;
    const auto &drums = request.drums, &bass = request.bass;
    const auto putBack = [&] { return AddToQueueCommand{generateId(), "Drums.mp3", drums.entry}; };
    const Conflicts onDrums{{ConflictKind::QueueEntry, drums.entry, "Drums.mp3"}};

    SECTION("both put the same song back")
    {
        request.aiDoes({putBack()});
        request.personDoes({putBack()});
        CHECK(request.conflicts() == onDrums);
    }
    SECTION("the person took out the song that the AI put back")
    {
        request.aiDoes({putBack()});
        request.personDoes({RemoveFromQueueCommand{drums.entry}});
        CHECK(request.conflicts() == onDrums);
    }
    SECTION("each side put back another song")
    {
        request.aiDoes({putBack()});
        request.personDoes({AddToQueueCommand{generateId(), "Bass.mp3", bass.entry}});
        CHECK(request.conflicts().empty());
    }
    SECTION("both took out a song that had been put back, and the AI moved the new one")
    {
        const auto again = putBack();
        request.personDoes({again});
        request.origin = request.project.snapshot();
        request.draft = CommandBus::fromSnapshot(request.origin).bus;
        REQUIRE(request.draft);

        const Command takeOut = RemoveFromQueueCommand{drums.entry};
        request.aiDoes({takeOut, MoveInQueueCommand{again.id}});
        request.personDoes({takeOut});
        // As the Sala does before it compares: the song is already out.
        std::erase_if(request.commands,
                      [](const Command &command) { return std::holds_alternative<RemoveFromQueueCommand>(command); });
        CHECK(request.conflicts().empty());
    }
}

// Taking a song out also takes the choice made for the pair, so that alone is no edit of the song that came after it.
TEST_CASE("A choice that left with the song it came from conflicts only when the AI kept that song", "[draft]")
{
    Request request;
    const auto &drums = request.drums, &bass = request.bass, &vocals = request.vocals;
    request.personDoes(
        {SetChosenTransitionCommand{vocals.entry, ChosenTransition{TransitionType::Fade, 4, bass.entry}}});
    request.origin = request.project.snapshot();
    request.draft = CommandBus::fromSnapshot(request.origin).bus;
    REQUIRE(request.draft);
    const Command takeOut = RemoveFromQueueCommand{bass.entry}, clear = SetChosenTransitionCommand{vocals.entry},
                  toStart = MoveInQueueCommand{vocals.entry};
    const Conflicts onVocals{{ConflictKind::QueueEntry, vocals.entry, "Vocals.mp3"}};
    // As the Sala does before it compares: the song is already out, so taking it out again is left out.
    const auto dropTakeOut = [&] {
        std::erase_if(request.commands,
                      [](const Command &command) { return std::holds_alternative<RemoveFromQueueCommand>(command); });
    };

    SECTION("both took it out, and the AI moved the song that came after it")
    {
        request.aiDoes({takeOut, toStart});
        request.personDoes({takeOut});
        dropTakeOut();
        CHECK(request.conflicts().empty());
        REQUIRE(request.project.executeGroup("AI", request.commands).ok);
        CHECK(request.project.snapshot().queue == request.draft->snapshot().queue);
    }
    SECTION("both took it out, and the person then chose another transition")
    {
        const bool moves = GENERATE(false, true);
        CAPTURE(moves);
        request.aiDoes({takeOut});
        if (moves)
            request.aiDoes({toStart});
        request.personDoes(
            {takeOut, SetChosenTransitionCommand{vocals.entry, ChosenTransition{TransitionType::Cut, 0, drums.entry}}});
        dropTakeOut();
        CHECK(request.conflicts() == (moves ? onVocals : Conflicts{}));
    }
    SECTION("the person only cleared the choice")
    {
        const bool takesOut = GENERATE(false, true);
        CAPTURE(takesOut);
        if (takesOut)
            request.aiDoes({takeOut});
        request.aiDoes({toStart});
        request.personDoes({clear});
        CHECK(request.conflicts() == onVocals);
    }
    SECTION("only the person took it out")
    {
        request.aiDoes({toStart});
        request.personDoes({takeOut});
        CHECK(request.conflicts() == onVocals);
    }
}
