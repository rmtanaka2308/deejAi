// How a request to the AI enters the project of the person, or stays out of it (RF-12, ADR 0005). The person edits
// through the contract, as the page does, on a project that is in a folder.
#include "CommandBridge.h"
#include "DraftSession.h"
#include "Json.h"
#include "PathUtils.h"
#include "ProjectSession.h"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <filesystem>
#include <optional>
#include <ostream>
#include <string>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

namespace deejai
{
// For Catch2 to print a failure.
std::ostream &operator<<(std::ostream &out, const DraftConflict &conflict)
{
    return out << "kind " << static_cast<int>(conflict.kind) << " '" << conflict.name << "' " << conflict.id;
}
std::ostream &operator<<(std::ostream &out, DraftSession::Opening opening)
{
    constexpr const char *names[]{"Free", "Busy", "Taken"};
    return out << names[static_cast<int>(opening)];
}
std::ostream &operator<<(std::ostream &out, DraftSession::Outcome outcome)
{
    constexpr const char *names[]{"Applied", "NothingChanged", "Conflict", "Refused", "Gone"};
    return out << names[static_cast<int>(outcome)];
}
} // namespace deejai

namespace
{
using namespace deejai;
using wire::Json;
using wire::Object;
using Commands = std::vector<Command>;
using Conflicts = std::vector<DraftConflict>;
using Answer = DraftSession::Answer;
using Outcome = DraftSession::Outcome;

struct Song
{
    std::string name;
    double startBeat;
    Id media = generateId(), track = generateId(), clip = generateId(), entry = generateId();
};

struct Folder
{
    std::filesystem::path path =
        std::filesystem::temp_directory_path() / storage::utf8ToPath("deejai-draft-" + generateId());
    ~Folder()
    {
        std::error_code ignored;
        storage::removeAllLong(path, ignored);
    }
};

// All that a request may not touch when it does not enter.
struct Look
{
    ProjectSnapshot project;
    std::uint64_t revision;
    bool canUndo, canRedo;
    // How many times the app heard of a change.
    int news;

    bool operator==(const Look &) const = default;
};

// A saved project with three songs in the queue and in the mix, and whoever edits it.
struct Desk
{
    // Goes last, because the session keeps it open.
    Folder folder;
    std::chrono::minutes later{0};
    Song drums{"Drums", 0}, bass{"Bass", 16}, vocals{"Vocals", 32};
    int news = 0;
    ProjectSession session{options()};

    // A mix that is not real: it adds these to what the AI asked for, or refuses.
    Commands mix;
    std::optional<CommandError> refusal;
    // What it was given each time.
    struct Asked
    {
        std::size_t commands;
        ProjectSnapshot after;
    };
    std::vector<Asked> asked;
    // What the Sala would adjust in the request. Without it, nothing.
    DraftSession::Fit fit;
    std::vector<Answer> answers;
    DraftSession drafts{
        session.bus(),
        [this](const Commands &commands, const ProjectSnapshot &after) { return assemble(commands, after); },
        [this](const Commands &commands, const ProjectSnapshot &current) {
            return fit ? fit(commands, current) : DraftFit{commands};
        }};

    Desk()
    {
        REQUIRE(session.createProject(folder.path, {generateId(), "Mix", 48000, 120.0, {4, 4}}).ok);
        for (const auto &song : {drums, bass, vocals})
            appDoes({AddToQueueCommand{song.entry, song.name + ".mp3"},
                     ImportMediaCommand{song.media, "media/" + song.name + ".wav", "", 480000, song.name},
                     AddTrackCommand{song.track, song.name},
                     CreateClipCommand{song.clip, song.track, song.media, song.startBeat, 0, 480000},
                     LinkQueueEntryCommand{song.entry, song.media, song.clip}});
        REQUIRE(session.saveProject().ok);
        drafts.projectReplaced(session.bus());
        session.addObserver([this](const SessionChangeEvent &event) {
            if (event.projectReplaced)
                drafts.projectReplaced(session.bus());
            else
                ++news;
        });
    }

    ProjectSession::Options options()
    {
        ProjectSession::Options chosen;
        chosen.clock.steadyNow = [this] { return std::chrono::steady_clock::now() + later; };
        return chosen;
    }
    std::variant<Commands, CommandError> assemble(Commands commands, const ProjectSnapshot &after)
    {
        asked.push_back({commands.size(), after});
        if (refusal)
            return *refusal;
        commands.insert(commands.end(), mix.begin(), mix.end());
        return commands;
    }

    void person(const Object &request)
    {
        const auto reply = handleRequest(session.bus(), wire::encode(request));
        INFO(reply);
        REQUIRE(wire::parse(reply)["ok"].boolean());
    }
    void person(const char *op)
    {
        person(Object{{"op", op}});
    }
    void startsDrag()
    {
        person(Object{{"op", "beginTransaction"}, {"label", "Mover"}});
    }
    void moves(const Song &song, double startBeat)
    {
        person(Object{{"op", "execute"},
                      {"command", Object{{"kind", "move_clip"},
                                         {"clipId", song.clip},
                                         {"targetTrackId", song.track},
                                         {"startBeat", startBeat}}}});
    }
    void setsVolume(const Id &target, double volumeDb)
    {
        person(Object{{"op", "execute"},
                      {"command", Object{{"kind", "set_volume"}, {"targetId", target}, {"volumeDb", volumeDb}}}});
    }
    void removes(const Song &song)
    {
        person(Object{{"op", "execute"}, {"command", Object{{"kind", "remove_track"}, {"trackId", song.track}}}});
    }
    // An edit that nobody else touches, taken back, so that there is something to redo.
    void undoesAnEdit()
    {
        setsVolume(Id{kMasterOutputId}, -9);
        person("undo");
    }
    // What the app does by itself, as an automatic step.
    void appDoes(const Commands &commands)
    {
        REQUIRE(session.bus().executeAutomaticGroup("Automatic", commands).ok);
    }

    Id opens()
    {
        const auto id = drafts.open("Pedido");
        REQUIRE(id);
        return *id;
    }
    void ai(const Id &id, const Commands &commands)
    {
        for (const auto &command : commands)
        {
            auto *draft = drafts.find(id);
            REQUIRE(draft != nullptr);
            REQUIRE(draft->execute(command).ok);
        }
    }
    // The answer that comes at once, if there is one, is the last of `answers`.
    void apply(const Id &id)
    {
        drafts.apply(id, [this](const Answer &answer) { answers.push_back(answer); });
    }
    Outcome outcome(const Id &id)
    {
        const auto before = answers.size();
        apply(id);
        REQUIRE(answers.size() == before + 1);
        return answers.back().outcome;
    }

    ProjectSnapshot project() const
    {
        return session.bus().snapshot();
    }
    Look look() const
    {
        const auto &bus = session.bus();
        return {bus.snapshot(), bus.revision(), bus.canUndo(), bus.canRedo(), news};
    }
};

const Track &trackOf(const ProjectSnapshot &project, const Song &song)
{
    const auto found = std::ranges::find(project.tracks, song.track, &Track::id);
    REQUIRE(found != project.tracks.end());
    return *found;
}
double volumeOf(const ProjectSnapshot &project, const Song &song)
{
    return trackOf(project, song).mixer.volumeDb;
}
double startOf(const ProjectSnapshot &project, const Song &song)
{
    const auto &clips = trackOf(project, song).clips;
    REQUIRE(clips.size() == 1);
    return clips.front().startBeat;
}
} // namespace

TEST_CASE("A request enters as one step, apart from what the person did meanwhile", "[draft]")
{
    Desk desk;
    const auto origin = desk.project();
    const auto id = desk.opens();
    // There is one draft at a time.
    CHECK_FALSE(desk.drafts.open("Outro pedido"));

    desk.ai(id, {RenameTrackCommand{desk.bass.track, "Low end"}, SetVolumeCommand{desk.bass.track, -6}});
    desk.setsVolume(desk.drums.track, -3);
    desk.ai(id, {SetQueueShuffleCommand{true}, MoveInQueueCommand{desk.vocals.entry, desk.drums.entry}});
    const auto edited = desk.look();
    CHECK(edited.news == 1);

    REQUIRE(desk.outcome(id) == Outcome::Applied);
    const auto applied = desk.project();
    CHECK(volumeOf(applied, desk.drums) == -3);
    CHECK(volumeOf(applied, desk.bass) == -6);
    CHECK(trackOf(applied, desk.bass).name == "Low end");
    CHECK(applied.queue[1].id == desk.vocals.entry);
    CHECK(applied.queueShuffle);
    CHECK(desk.news == edited.news + 1);

    desk.person("undo");
    CHECK(desk.project() == edited.project);
    desk.person("undo");
    CHECK(desk.project() == origin);
    desk.person("redo");
    desk.person("redo");
    CHECK(desk.project() == applied);

    CHECK(desk.outcome(id) == Outcome::Gone);
    CHECK(desk.project() == applied);
    CHECK(desk.drafts.open("Outro pedido"));
}

TEST_CASE("A request in conflict changes nothing and says what is in the way", "[draft]")
{
    Desk desk;
    const auto id = desk.opens();
    Conflicts expected;
    SECTION("both changed the same track")
    {
        desk.ai(id, {SetPanCommand{desk.bass.track, 0.5}});
        desk.setsVolume(desk.bass.track, -3);
        expected = {{ConflictKind::Track, desk.bass.track, "Bass"}};
    }
    SECTION("the person removed what the AI changed")
    {
        desk.ai(id, {SetVolumeCommand{desk.drums.track, -3}, SetClipFadesCommand{desk.vocals.clip, 2, 2}});
        desk.removes(desk.vocals);
        expected = {{ConflictKind::Clip, desk.vocals.clip, "Vocals"}};
    }
    desk.undoesAnEdit();
    const auto before = desk.look();
    REQUIRE(before.canRedo);

    REQUIRE(desk.outcome(id) == Outcome::Conflict);
    CHECK(desk.answers.back().conflicts == expected);
    CHECK(desk.look() == before);
    CHECK(desk.asked.empty());
    // Nothing was lost: what the person had undone still comes back.
    desk.person("redo");
    CHECK(desk.project().master.volumeDb == -9);

    // Without what was in the way, the same request enters.
    desk.person("undo");
    desk.person("undo");
    CHECK(desk.outcome(id) == Outcome::Applied);
}

TEST_CASE("A request that changes nothing in the project leaves no step and keeps the redo", "[draft]")
{
    Desk desk;
    const auto id = desk.opens();
    SECTION("the AI asked for nothing")
    {
    }
    SECTION("the AI changed a volume and put it back, and the person changed it")
    {
        desk.ai(id, {SetVolumeCommand{desk.bass.track, -6}, SetVolumeCommand{desk.bass.track, 0}});
        desk.setsVolume(desk.bass.track, -3);
    }
    SECTION("the person did the same by hand")
    {
        desk.ai(id, {SetVolumeCommand{desk.bass.track, -3}, SetVolumeCommand{desk.bass.track, -6}});
        desk.setsVolume(desk.bass.track, -6);
    }
    desk.undoesAnEdit();
    const auto before = desk.look();
    // Nor does it bring in a mix that the AI did not cause.
    desk.mix = {SetVolumeCommand{desk.drums.track, -1}};

    CHECK(desk.outcome(id) == Outcome::NothingChanged);
    CHECK(desk.look() == before);
    CHECK(desk.asked.empty());
    CHECK(desk.drafts.open("Outro pedido"));
}

TEST_CASE("A request waits for the drag of the person to end, and then looks at the project again", "[draft]")
{
    Desk desk;
    const auto origin = desk.project();
    const auto id = desk.opens();
    const bool sameClip = GENERATE(false, true);
    CAPTURE(sameClip);
    if (sameClip)
        desk.ai(id, {SetClipFadesCommand{desk.bass.clip, 2, 2}});
    else
        desk.ai(id, {SetVolumeCommand{desk.drums.track, -3}});

    // Up to here nothing is in the way, so only a comparison made at the end sees the clip.
    desk.startsDrag();
    desk.apply(id);
    desk.moves(desk.bass, 20);
    desk.drafts.update();
    desk.moves(desk.bass, 24);
    CHECK(desk.answers.empty());
    CHECK(desk.asked.empty());
    CHECK(volumeOf(desk.project(), desk.drums) == 0);
    // What the person accepted no longer changes, and accepting twice does not apply twice.
    CHECK(desk.drafts.find(id) == nullptr);
    desk.drafts.apply(id, [](const Answer &answer) { CHECK(answer.outcome == Outcome::Refused); });
    desk.person("commitTransaction");
    const auto dragged = desk.look();

    desk.drafts.update();
    REQUIRE(desk.answers.size() == 1);
    if (sameClip)
    {
        CHECK(desk.answers[0].outcome == Outcome::Conflict);
        CHECK(desk.answers[0].conflicts == Conflicts{{ConflictKind::Clip, desk.bass.clip, "Bass"}});
        CHECK(desk.look() == dragged);
    }
    else
    {
        CHECK(desk.answers[0].outcome == Outcome::Applied);
        CHECK(volumeOf(desk.project(), desk.drums) == -3);
        desk.person("undo");
        CHECK(desk.project() == dragged.project);
    }
    desk.drafts.update();
    CHECK(desk.answers.size() == 1);
    desk.person("undo");
    CHECK(desk.project() == origin);
}

TEST_CASE("A request that was cancelled, or whose project was replaced, is gone for good", "[draft]")
{
    Desk desk;
    const bool waiting = GENERATE(false, true);
    CAPTURE(waiting);
    const auto old = desk.opens();
    desk.ai(old, {SetVolumeCommand{desk.drums.track, -3}});
    desk.undoesAnEdit();
    if (waiting)
    {
        desk.startsDrag();
        desk.apply(old);
    }

    Look before;
    SECTION("cancelled")
    {
        before = desk.look();
        CHECK(desk.drafts.discard(old));
    }
    SECTION("the same project was opened again")
    {
        const auto same = desk.session.projectId();
        REQUIRE(desk.session.openProject(desk.folder.path).ok);
        REQUIRE(desk.session.projectId() == same);
        before = desk.look();
    }
    CHECK(desk.answers.size() == (waiting ? 1 : 0));
    for (const auto &answer : desk.answers)
        CHECK(answer.outcome == Outcome::Gone);
    if (desk.session.bus().hasActiveTransaction())
        desk.person("commitTransaction");

    // Whatever comes late with the old id does not reach the project, nor the request that came after.
    const auto next = desk.opens();
    CHECK(next != old);
    CHECK(desk.drafts.find(old) == nullptr);
    CHECK_FALSE(desk.drafts.discard(old));
    CHECK(desk.outcome(old) == Outcome::Gone);
    desk.drafts.update();
    CHECK(desk.look() == before);

    desk.ai(next, {SetVolumeCommand{desk.bass.track, -6}});
    CHECK(desk.outcome(next) == Outcome::Applied);
    CHECK(volumeOf(desk.project(), desk.drums) == 0);
    CHECK(volumeOf(desk.project(), desk.bass) == -6);
}

TEST_CASE("The app never hears of a draft, and it never reaches the disk", "[draft]")
{
    Desk desk;
    const auto id = desk.opens();
    const auto before = desk.look();
    desk.ai(id, {SetVolumeCommand{desk.drums.track, -3}, RemoveTrackCommand{desk.bass.track}});
    CHECK(desk.look() == before);
    CHECK_FALSE(desk.session.hasUnsavedChanges());
    desk.later = std::chrono::hours(1);
    CHECK_FALSE(desk.session.pollAutosave());

    // Not even when the person saves in the middle of the request.
    desk.setsVolume(desk.vocals.track, -1);
    const auto edited = desk.project();
    REQUIRE(desk.session.saveProject().ok);
    REQUIRE(desk.session.openProject(desk.folder.path).ok);
    CHECK(desk.project() == edited);
}

TEST_CASE("The mix enters in the step of the request, and never counts as a conflict", "[draft]")
{
    Desk desk;
    const auto id = desk.opens();
    desk.ai(id, {MoveInQueueCommand{desk.vocals.entry, desk.drums.entry}});
    // The mix moves two clips that changed during the request, one of them by hand.
    desk.moves(desk.vocals, 40);
    desk.appDoes({MoveClipCommand{desk.bass.clip, desk.bass.track, 18}});
    desk.mix = {MoveClipCommand{desk.vocals.clip, desk.vocals.track, 16},
                MoveClipCommand{desk.bass.clip, desk.bass.track, 32}};
    const auto before = desk.look();

    SECTION("it enters")
    {
        REQUIRE(desk.outcome(id) == Outcome::Applied);
        const auto applied = desk.project();
        CHECK(applied.queue[1].id == desk.vocals.entry);
        CHECK(startOf(applied, desk.vocals) == 16);
        CHECK(startOf(applied, desk.bass) == 32);
        CHECK(desk.news == before.news + 1);

        // It was made for the project with the edits of both sides.
        REQUIRE(desk.asked.size() == 1);
        CHECK(desk.asked[0].commands == 1);
        CHECK(desk.asked[0].after.queue == applied.queue);
        CHECK(desk.asked[0].after.tracks == before.project.tracks);

        desk.person("undo");
        CHECK(desk.project() == before.project);
    }
    SECTION("it does not fit what is playing")
    {
        desk.refusal = CommandError{ErrorCode::InvalidTarget, "Essa música já começou."};
        REQUIRE(desk.outcome(id) == Outcome::Refused);
        REQUIRE(desk.answers.back().error);
        CHECK(desk.answers.back().error->message == "Essa música já começou.");
        CHECK(desk.look() == before);
    }
    SECTION("it has a command that the project refuses, after others that are valid")
    {
        desk.mix.push_back(DeleteClipCommand{generateId()});
        REQUIRE(desk.outcome(id) == Outcome::Refused);
        REQUIRE(desk.answers.back().error);
        CHECK(desk.answers.back().error->code == ErrorCode::NotFound);
        CHECK(desk.look() == before);
    }
}

TEST_CASE("Whoever gets the answer may already open the next request or discard this one", "[draft]")
{
    Desk desk;
    const auto id = desk.opens();
    desk.ai(id, {SetVolumeCommand{desk.bass.track, -6}});
    auto expected = Outcome::Applied;
    // Only a request that did not enter is still there to discard.
    bool stillOpen = false;
    SECTION("it entered")
    {
    }
    SECTION("it is in conflict")
    {
        desk.setsVolume(desk.bass.track, -3);
        expected = Outcome::Conflict;
        stillOpen = true;
    }
    SECTION("it was cancelled while it waited")
    {
        desk.startsDrag();
        expected = Outcome::Gone;
    }

    std::optional<Id> next;
    int answered = 0;
    desk.drafts.apply(id, [&](const Answer &answer) {
        ++answered;
        CHECK(answer.outcome == expected);
        CHECK(desk.drafts.discard(id) == stillOpen);
        next = desk.drafts.open("Outro pedido");
        // Still whole, although its request is gone.
        CHECK(answer.conflicts.size() == (expected == Outcome::Conflict ? 1 : 0));
    });
    if (expected == Outcome::Gone)
    {
        CHECK(desk.drafts.discard(id));
        // The person still drags, so the next request has to wait too (ADR 0012).
        CHECK_FALSE(next);
        desk.person("commitTransaction");
        next = desk.drafts.open("Outro pedido");
    }
    CHECK(answered == 1);
    REQUIRE(next);
    CHECK(desk.drafts.find(*next) != nullptr);
    desk.drafts.update();
    CHECK(answered == 1);
}

// ADR 0012, decision 6.
TEST_CASE("A request only opens after the drag, from where the person left things", "[draft]")
{
    using Opening = DraftSession::Opening;
    Desk desk;
    CHECK(desk.drafts.canOpen() == Opening::Free);
    desk.startsDrag();
    desk.moves(desk.bass, 20);
    CHECK(desk.drafts.canOpen() == Opening::Busy);
    CHECK_FALSE(desk.drafts.open("Pedido"));
    desk.moves(desk.bass, 24);
    desk.person("commitTransaction");
    CHECK(desk.drafts.canOpen() == Opening::Free);

    // The refused one left nothing behind.
    const auto id = desk.drafts.open("Pedido");
    REQUIRE(id);
    CHECK(startOf(desk.drafts.find(*id)->origin(), desk.bass) == 24);
    CHECK(desk.drafts.canOpen() == Opening::Taken);
    desk.startsDrag();
    CHECK(desk.drafts.canOpen() == Opening::Taken);
    desk.person("commitTransaction");

    // Not a conflict with the drag that already ended.
    desk.ai(*id, {SetClipFadesCommand{desk.bass.clip, 2, 2}});
    CHECK(desk.outcome(*id) == Outcome::Applied);
    CHECK(startOf(desk.project(), desk.bass) == 24);
}

TEST_CASE("A request does not open while the app hears of a change", "[draft]")
{
    Desk desk;
    std::optional<Id> opened;
    auto seen = DraftSession::Opening::Free;
    const auto token = desk.session.bus().addObserver([&](const ChangeEvent &) {
        seen = desk.drafts.canOpen();
        opened = desk.drafts.open("Pedido");
    });
    desk.setsVolume(desk.bass.track, -3);
    desk.session.bus().removeObserver(token);
    CHECK(seen == DraftSession::Opening::Busy);
    CHECK_FALSE(opened);
}

// ADR 0012, decisions 4 and 5. What the Sala adjusts is in the tests of the Sala.
TEST_CASE("A request enters as it was adjusted to the project of now", "[draft]")
{
    Desk desk;
    const auto id = desk.opens();
    desk.ai(id, {MoveInQueueCommand{desk.vocals.entry, std::nullopt}});
    desk.setsVolume(desk.drums.track, -3);
    ProjectSnapshot given;
    desk.fit = [&](const Commands &commands, const ProjectSnapshot &current) {
        CHECK(commands.size() == 1);
        given = current;
        return DraftFit{{MoveInQueueCommand{desk.vocals.entry, desk.drums.entry}}, {}, {desk.drums.entry}};
    };
    const auto before = desk.project();
    REQUIRE(desk.outcome(id) == Outcome::Applied);
    CHECK(given == before);
    CHECK(desk.project().queue[0].id == desk.drums.entry);
    CHECK(desk.project().queue[1].id == desk.vocals.entry);
    // The mix is made for what enters.
    REQUIRE(desk.asked.size() == 1);
    CHECK(desk.asked[0].after.queue == desk.project().queue);
}

TEST_CASE("When some songs of a request already started, nothing enters until the person asks for the rest", "[draft]")
{
    Desk desk;
    const auto id = desk.opens();
    desk.ai(id, {RemoveFromQueueCommand{desk.drums.entry}, RemoveFromQueueCommand{desk.vocals.entry}});
    desk.fit = [&](const Commands &, const ProjectSnapshot &) {
        return DraftFit{{RemoveFromQueueCommand{desk.vocals.entry}}, {desk.drums.entry}, {desk.drums.entry}};
    };
    desk.undoesAnEdit();
    const auto before = desk.look();

    REQUIRE(desk.outcome(id) == Outcome::Conflict);
    const auto answer = desk.answers.back();
    CHECK(answer.started == std::vector{desk.drums.entry});
    // The rest has nothing in its way.
    CHECK(answer.conflicts.empty());
    REQUIRE(answer.rest.size() == 1);
    CHECK(std::get<RemoveFromQueueCommand>(answer.rest.front()).entryId == desk.vocals.entry);
    CHECK(desk.look() == before);
    CHECK(desk.asked.empty());
    CHECK(desk.drafts.discard(id));

    desk.fit = {};
    const auto rest = desk.opens();
    desk.ai(rest, answer.rest);
    CHECK(desk.outcome(rest) == Outcome::Applied);
    CHECK(desk.project().queue.size() == 2);
    desk.person("undo");
    CHECK(desk.project() == before.project);
}

TEST_CASE("When all the songs of a request already started, there is no rest to ask for", "[draft]")
{
    Desk desk;
    const auto id = desk.opens();
    desk.ai(id, {RemoveFromQueueCommand{desk.drums.entry}});
    desk.fit = [&](const Commands &, const ProjectSnapshot &) {
        return DraftFit{{}, {desk.drums.entry}, {desk.drums.entry}};
    };
    const auto before = desk.look();
    REQUIRE(desk.outcome(id) == Outcome::Conflict);
    CHECK(desk.answers.back().started == std::vector{desk.drums.entry});
    CHECK(desk.answers.back().conflicts.empty());
    CHECK(desk.answers.back().rest.empty());
    CHECK(desk.look() == before);
}

TEST_CASE("A rehearsal says what would enter, changes nothing and never asks for the mix", "[draft]")
{
    Desk desk;
    const auto id = desk.opens();
    desk.ai(id, {RemoveFromQueueCommand{desk.vocals.entry}});
    auto before = desk.look();
    const auto answer = desk.drafts.rehearse(id);
    CHECK(answer.outcome == Outcome::Applied);
    REQUIRE(answer.rest.size() == 1);
    CHECK(std::get<RemoveFromQueueCommand>(answer.rest.front()).entryId == desk.vocals.entry);
    CHECK(desk.drafts.rehearse(id, {desk.bass.entry}).outcome == Outcome::Applied);
    CHECK(desk.look() == before);

    desk.person(
        Object{{"op", "execute"}, {"command", Object{{"kind", "remove_from_queue"}, {"entryId", desk.vocals.entry}}}});
    before = desk.look();
    CHECK(desk.drafts.rehearse(id).outcome == Outcome::Conflict);
    CHECK(desk.look() == before);
    CHECK(desk.asked.empty());
    CHECK(desk.drafts.discard(id));
    CHECK(desk.drafts.rehearse(id).outcome == Outcome::Gone);
}

TEST_CASE("A request that starts from an earlier copy conflicts with what the person did since then", "[draft]")
{
    Desk desk;
    const auto from = desk.project();
    desk.setsVolume(desk.drums.track, -3);
    const auto before = desk.look();
    const auto open = [&](const Id &track) {
        const auto id = desk.drafts.open("Pedido", from);
        REQUIRE(id);
        desk.ai(*id, {SetVolumeCommand{track, -6}});
        return *id;
    };
    const auto taken = open(desk.drums.track);
    CHECK(desk.outcome(taken) == Outcome::Conflict);
    CHECK(desk.look() == before);
    CHECK(desk.drafts.discard(taken));
    CHECK(desk.outcome(open(desk.bass.track)) == Outcome::Applied);
    CHECK(volumeOf(desk.project(), desk.drums) == -3);
}
