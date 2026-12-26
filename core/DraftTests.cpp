// The project of one request to the AI (RF-12, ADR 0005).
#include "Draft.h"

#include <catch2/catch_test_macros.hpp>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace
{
using namespace deejai;
using Names = std::vector<std::string>;

// Every edit adds one track, so a project and a list of commands both read as the list of edits in them.
Command add(const std::string &name)
{
    return AddTrackCommand{generateId(), name};
}

Names namesIn(const ProjectSnapshot &project)
{
    Names names;
    for (const auto &track : project.tracks)
        names.push_back(track.name);
    return names;
}

Names namesIn(const std::vector<Command> &commands)
{
    Names names;
    for (const auto &command : commands)
        names.push_back(std::get<AddTrackCommand>(command).name);
    return names;
}

std::unique_ptr<Draft> openDraft(const CommandBus &project)
{
    auto created = Draft::open(project.snapshot(), project.revision());
    REQUIRE(created);
    return std::move(created.draft);
}

// The project after the commands left in the draft, one by one on a copy of the origin.
ProjectSnapshot repeated(const Draft &draft)
{
    const auto copy = CommandBus::fromSnapshot(draft.origin());
    REQUIRE(copy);
    for (const auto &command : draft.commands())
        REQUIRE(copy.bus->execute(command).ok);
    return copy.bus->snapshot();
}

template <class Project>
concept HasTransactions = requires(Project &project) { project.beginTransaction("Drag"); };
} // namespace

TEST_CASE("The project never hears of what happens in a draft, nor the draft of the project", "[draft]")
{
    auto project = std::make_unique<CommandBus>();
    REQUIRE(project->execute(add("Kept")).ok);
    REQUIRE(project->execute(add("Undone")).ok);
    REQUIRE(project->undo().ok);
    int notifications = 0;
    project->addObserver([&](const ChangeEvent &) { ++notifications; });
    const auto before = project->snapshot();
    const auto revision = project->revision();

    const auto draft = openDraft(*project);
    REQUIRE(draft->execute(add("One")).ok);
    REQUIRE(draft->executeGroup("Two at once", {add("Two"), add("Three")}).ok);
    CHECK(namesIn(draft->snapshot()) == Names{"Kept", "One", "Two", "Three"});
    REQUIRE(draft->undo().ok);
    REQUIRE(draft->redo().ok);

    CHECK(project->snapshot() == before);
    CHECK(project->revision() == revision);
    CHECK(notifications == 0);
    CHECK(project->canUndo());
    // The redo of the person is still there.
    REQUIRE(project->redo().ok);

    {
        ScopedTransaction drag(*project, "Drag");
        REQUIRE(drag);
        REQUIRE(project->execute(SetProjectTempoCommand{90}).ok);
        REQUIRE(draft->execute(add("Four")).ok);
        REQUIRE(project->execute(SetProjectTempoCommand{100}).ok);
    }
    CHECK(draft->snapshot().tempo.bpm == 120);
    CHECK(draft->origin() == before);
    CHECK(draft->originRevision() == revision);

    // Another project was opened, and a late call still reaches the draft.
    project.reset();
    REQUIRE(draft->execute(add("Five")).ok);
    CHECK(namesIn(draft->snapshot()) == Names{"Kept", "One", "Two", "Three", "Four", "Five"});
}

TEST_CASE("A draft refuses what the project would refuse, and any transaction", "[draft]")
{
    STATIC_REQUIRE(HasTransactions<CommandBus>);
    STATIC_REQUIRE_FALSE(HasTransactions<Draft>);

    CommandBus project;
    REQUIRE(project.execute(add("Of the person")).ok);
    const auto draft = openDraft(project);
    REQUIRE(draft->execute(add("Kept")).ok);
    const auto before = draft->snapshot();

    const auto missing = draft->execute(RemoveTrackCommand{generateId()});
    REQUIRE_FALSE(missing.ok);
    CHECK(missing.error->code == ErrorCode::NotFound);
    const auto group = draft->executeGroup("Half valid", {add("Lost"), SetProjectTempoCommand{999}});
    REQUIRE_FALSE(group.ok);
    CHECK(group.error->code == ErrorCode::OutOfRange);
    CHECK(draft->snapshot() == before);
    CHECK(namesIn(draft->commands()) == Names{"Kept"});

    // Not even by undoing does the AI reach what the person did before the request.
    REQUIRE(draft->undo().ok);
    CHECK_FALSE(draft->canUndo());
    CHECK_FALSE(draft->undo().ok);
    CHECK(draft->snapshot() == project.snapshot());

    auto broken = project.snapshot();
    broken.tempo.bpm = 0;
    CHECK_FALSE(Draft::open(broken, 0));
}

TEST_CASE("A draft tells which commands are left to repeat, in order", "[draft]")
{
    CommandBus project;
    const auto draft = openDraft(project);
    CHECK(draft->commands().empty());

    REQUIRE(draft->execute(add("A")).ok);
    REQUIRE(draft->executeGroup("B and C", {add("B"), add("C")}).ok);
    REQUIRE(draft->execute(add("D")).ok);
    CHECK(namesIn(draft->commands()) == Names{"A", "B", "C", "D"});

    // A group leaves and comes back whole.
    REQUIRE(draft->undo().ok);
    REQUIRE(draft->undo().ok);
    CHECK(namesIn(draft->commands()) == Names{"A"});
    REQUIRE(draft->redo().ok);
    CHECK(namesIn(draft->commands()) == Names{"A", "B", "C"});

    // What changes nothing neither enters the list nor costs the redo of D.
    REQUIRE(draft->execute(SetProjectTempoCommand{120}).ok);
    REQUIRE(draft->canRedo());
    CHECK(namesIn(draft->commands()) == Names{"A", "B", "C"});

    // A new edit discards D for good.
    REQUIRE(draft->execute(add("E")).ok);
    CHECK_FALSE(draft->canRedo());
    CHECK(namesIn(draft->commands()) == Names{"A", "B", "C", "E"});
    CHECK(repeated(*draft) == draft->snapshot());
}

TEST_CASE("A draft knows when its edits leave nothing to apply", "[draft]")
{
    const Id track = generateId(), other = generateId(), media = generateId(), clip = generateId();
    CommandBus project;
    REQUIRE(project
                .executeGroup("Project",
                              {ImportMediaCommand{media, "media/a.wav", "", 480000}, AddTrackCommand{track, "Track"},
                               AddTrackCommand{other, "Other"}, CreateClipCommand{clip, track, media, 0, 0, 1000},
                               CreateClipCommand{generateId(), track, media, 8, 0, 1000}})
                .ok);
    const auto draft = openDraft(project);
    CHECK_FALSE(draft->changed());

    SECTION("a real change")
    {
        REQUIRE(draft->execute(ReorderTrackCommand{other, 0}).ok);
        CHECK(draft->changed());
        REQUIRE(draft->undo().ok);
        CHECK_FALSE(draft->changed());
        REQUIRE(draft->redo().ok);
        CHECK(draft->changed());
    }
    SECTION("a value that goes back")
    {
        REQUIRE(draft->execute(SetVolumeCommand{track, -6}).ok);
        CHECK(draft->changed());
        REQUIRE(draft->execute(SetVolumeCommand{track, 0}).ok);
        CHECK_FALSE(draft->changed());
    }
    SECTION("something that comes and goes")
    {
        const auto added = generateId();
        REQUIRE(draft->executeGroup("In and out", {AddTrackCommand{added, "Added"}, RemoveTrackCommand{added}}).ok);
        CHECK_FALSE(draft->changed());
    }
    SECTION("a clip that goes to another track and back")
    {
        // It returns after the clips that stayed, and that order means nothing.
        REQUIRE(draft->execute(MoveClipCommand{clip, other, 0}).ok);
        CHECK(draft->changed());
        REQUIRE(draft->execute(MoveClipCommand{clip, track, 0}).ok);
        CHECK_FALSE(draft->changed());
    }
}

// The reference is the list of steps, each with its commands and the project after it.
TEST_CASE("Repeating what is left of a random draft gives the same project", "[draft]")
{
    struct Step
    {
        std::vector<Command> commands;
        ProjectSnapshot after;
    };
    int travels = 0, nothingLeft = 0;
    for (const std::uint64_t seed : {5ULL, 1999ULL, 20261224ULL})
    {
        INFO("seed=" << seed);
        std::mt19937_64 rng(seed);
        CommandBus project;
        std::vector<Id> tracks;
        for (int i = 0; i < 2; ++i)
        {
            tracks.push_back(generateId());
            REQUIRE(project.execute(AddTrackCommand{tracks.back(), "Track"}).ok);
        }
        const auto draft = openDraft(project);
        const auto origin = project.snapshot();
        std::vector<Step> steps;
        std::size_t done = 0;
        const auto now = [&] { return done == 0 ? origin : steps[done - 1].after; };

        // Few values, so that edits often change nothing or cancel out.
        const auto randomCommand = [&]() -> Command {
            const auto &track = tracks[rng() % tracks.size()];
            switch (rng() % 4)
            {
            case 2:
                return SetQueueShuffleCommand{rng() % 2 == 0};
            case 0:
                return SetVolumeCommand{track, rng() % 2 == 0 ? 0.0 : -6.0};
            case 1:
                return ReorderTrackCommand{track, rng() % 3};
            default:
                return SetProjectTempoCommand{rng() % 2 == 0 ? 120.0 : 128.0};
            }
        };
        for (int turn = 0; turn < 120; ++turn)
        {
            INFO("turn=" << turn);
            const auto kind = rng() % 6;
            if (kind < 2)
            {
                const bool undo = kind == 0;
                const bool possible = undo ? done > 0 : done < steps.size();
                REQUIRE((undo ? draft->undo() : draft->redo()).ok == possible);
                if (possible)
                {
                    done = undo ? done - 1 : done + 1;
                    ++travels;
                }
            }
            else
            {
                std::vector<Command> group{randomCommand()};
                while (kind == 2 && group.size() < 3)
                    group.push_back(randomCommand());
                const auto reference = CommandBus::fromSnapshot(now());
                const auto expected = reference.bus->executeGroup("Reference", group);
                REQUIRE((kind == 2 ? draft->executeGroup("Group", group) : draft->execute(group.front())).ok ==
                        expected.ok);
                if (expected.ok && expected.revision > 0)
                {
                    steps.resize(done);
                    steps.push_back({group, reference.bus->snapshot()});
                    ++done;
                }
            }
            REQUIRE(draft->snapshot() == now());
            REQUIRE(draft->canUndo() == (done > 0));
            REQUIRE(draft->canRedo() == (done < steps.size()));
            REQUIRE(repeated(*draft) == now());
            REQUIRE(draft->changed() == (now() != origin));
            nothingLeft += done > 0 && now() == origin ? 1 : 0;
        }
    }
    // Guards against sequences that stop exercising the rules.
    CHECK(travels > 50);
    CHECK(nothingLeft > 5);
}
