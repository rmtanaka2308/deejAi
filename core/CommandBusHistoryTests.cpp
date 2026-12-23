#include "CommandBus.h"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
using namespace deejai;
using Steps = std::vector<std::string>;

// Every step adds one track, so the project reads as the list of steps it contains.
Command add(const std::string &step)
{
    return AddTrackCommand{generateId(), step};
}

Steps stepsIn(const ProjectSnapshot &project)
{
    Steps names;
    for (const auto &track : project.tracks)
        names.push_back(track.name);
    return names;
}

struct Session
{
    CommandBus bus;
    // What the observers heard since the last call to undo or redo.
    std::vector<Steps> heard;
    std::vector<Id> affected;

    Session()
    {
        bus.addObserver([this](const ChangeEvent &event) {
            heard.push_back(steps());
            affected = event.affectedIds;
        });
    }

    Steps steps() const
    {
        return stepsIn(bus.snapshot());
    }
    void person(const std::string &step)
    {
        REQUIRE(bus.execute(add(step)).ok);
    }
    void automatic(const std::string &step)
    {
        REQUIRE(bus.executeAutomaticGroup("Montagem", {add(step)}).ok);
    }
    CommandResult travel(bool undo, const HistoryReview &review = {})
    {
        heard.clear();
        return undo ? bus.undo(review) : bus.redo(review);
    }
    // One undo or redo is one revision and one notification, with the final project.
    void travelsTo(bool undo, const Steps &expected, const HistoryReview &review = {})
    {
        const auto revision = bus.revision();
        const auto result = travel(undo, review);
        REQUIRE(result.ok);
        CHECK(steps() == expected);
        CHECK(result.revision == revision + 1);
        CHECK(heard == std::vector<Steps>{expected});
    }
    void undoesTo(const Steps &expected, const HistoryReview &review = {})
    {
        travelsTo(true, expected, review);
    }
    void redoesTo(const Steps &expected, const HistoryReview &review = {})
    {
        travelsTo(false, expected, review);
    }
    void refuses(bool undo, ErrorCode code, const HistoryReview &review = {})
    {
        const auto before = bus.snapshot();
        const auto revision = bus.revision();
        const bool couldUndo = bus.canUndo(), couldRedo = bus.canRedo();
        const auto result = travel(undo, review);
        REQUIRE_FALSE(result.ok);
        CHECK(result.error->code == code);
        CHECK(result.revision == revision);
        CHECK(bus.revision() == revision);
        CHECK(bus.snapshot() == before);
        CHECK(bus.canUndo() == couldUndo);
        CHECK(bus.canRedo() == couldRedo);
        CHECK(heard.empty());
    }
};

HistoryReview addsOnTop(std::vector<Command> commands)
{
    return [commands](const ProjectSnapshot &, const ProjectSnapshot &) {
        return HistoryDecision{std::nullopt, commands};
    };
}
} // namespace

TEST_CASE("Undo and redo carry the automatic steps along with the person's edit", "[command_bus][history]")
{
    Session s;
    s.person("P1");
    s.automatic("A1");
    s.person("P2");
    s.automatic("A2");
    s.automatic("A3");
    std::vector<Id> lastThree;
    for (const auto &track : s.bus.snapshot().tracks)
        if (track.name != "P1" && track.name != "A1")
            lastThree.push_back(track.id);

    s.undoesTo({"P1", "A1"});
    CHECK(std::is_permutation(s.affected.begin(), s.affected.end(), lastThree.begin(), lastThree.end()));
    s.undoesTo({});
    CHECK_FALSE(s.bus.canUndo());
    s.redoesTo({"P1", "A1"});
    s.redoesTo({"P1", "A1", "P2", "A2", "A3"});
    CHECK(std::is_permutation(s.affected.begin(), s.affected.end(), lastThree.begin(), lastThree.end()));
    CHECK_FALSE(s.bus.canRedo());
}

TEST_CASE("Automatic steps alone leave nothing to undo", "[command_bus][history]")
{
    Session s;
    s.automatic("A1");
    s.automatic("A2");
    CHECK_FALSE(s.bus.canUndo());
    s.refuses(true, ErrorCode::OutOfRange);

    s.person("P1");
    CHECK(s.bus.canUndo());
    s.undoesTo({"A1", "A2"});
    CHECK_FALSE(s.bus.canUndo());
    s.refuses(true, ErrorCode::OutOfRange);
    s.redoesTo({"A1", "A2", "P1"});
}

TEST_CASE("Automatic steps after an undo keep the redo until the person edits", "[command_bus][history]")
{
    Session s;
    s.person("P1");
    s.automatic("A1");
    s.person("P2");
    s.automatic("A2");
    s.undoesTo({"P1", "A1"});
    s.automatic("T1");
    s.automatic("T2");
    REQUIRE(s.steps() == Steps{"P1", "A1", "T1", "T2"});
    CHECK(s.bus.canRedo());

    SECTION("Redo brings the edit back without what was assembled in its place")
    {
        s.redoesTo({"P1", "A1", "P2", "A2"});
        CHECK_FALSE(s.bus.canRedo());
        s.undoesTo({"P1", "A1"});
    }
    SECTION("Undo goes on to the edit before")
    {
        s.undoesTo({});
        s.automatic("T3");
        CHECK_FALSE(s.bus.canUndo());
        s.redoesTo({"P1", "A1"});
        s.redoesTo({"P1", "A1", "P2", "A2"});
    }
    SECTION("An edit of the person discards the redo and keeps what is under it")
    {
        s.person("P3");
        CHECK_FALSE(s.bus.canRedo());
        s.refuses(false, ErrorCode::OutOfRange);
        s.undoesTo({"P1", "A1", "T1", "T2"});
        s.undoesTo({});
        s.redoesTo({"P1", "A1", "T1", "T2"});
        s.redoesTo({"P1", "A1", "T1", "T2", "P3"});
    }
}

TEST_CASE("A review sees both projects and its refusal changes nothing", "[command_bus][history]")
{
    const bool undo = GENERATE(true, false);
    const bool assembledAfterUndo = GENERATE(true, false);
    CAPTURE(undo, assembledAfterUndo);
    Session s;
    s.person("P1");
    s.automatic("A1");
    s.person("P2");
    s.automatic("A2");
    s.undoesTo({"P1", "A1"});
    if (assembledAfterUndo)
        s.automatic("T1");
    const auto now = s.steps();

    int reviews = 0;
    const HistoryReview refuse = [&](const ProjectSnapshot &current, const ProjectSnapshot &proposed) {
        ++reviews;
        CHECK(stepsIn(current) == now);
        CHECK(stepsIn(proposed) == (undo ? Steps{} : Steps{"P1", "A1", "P2", "A2"}));
        CHECK(s.bus.snapshot() == current);
        for (const auto &result : {s.bus.execute(add("X")), s.bus.undo()})
        {
            REQUIRE_FALSE(result.ok);
            CHECK(result.error->code == ErrorCode::ReentrancyNotAllowed);
        }
        return HistoryDecision{"Esse trecho já tocou.", {add("X")}};
    };
    for (int attempt = 0; attempt < 2; ++attempt)
        s.refuses(undo, ErrorCode::HistoryRefused, refuse);
    CHECK(s.travel(undo, refuse).error->message == "Esse trecho já tocou.");
    CHECK(reviews == 3);

    // The history is whole: the app can go on assembling, and nothing of the person was lost.
    s.automatic("T2");
    s.redoesTo({"P1", "A1", "P2", "A2"});
    s.undoesTo({"P1", "A1"});
    s.undoesTo({});
    // With nothing to undo there is nothing to decide.
    s.refuses(true, ErrorCode::OutOfRange, refuse);
    CHECK(reviews == 3);
}

TEST_CASE("A review that throws leaves everything as it was", "[command_bus][history]")
{
    Session s;
    s.person("P1");
    s.person("P2");
    s.undoesTo({"P1"});
    s.automatic("T1");
    REQUIRE(s.bus.beginTransaction("Arraste").ok);

    const HistoryReview broken = [](const ProjectSnapshot &, const ProjectSnapshot &) -> HistoryDecision {
        throw std::runtime_error("review");
    };
    const auto throwsWithoutChanges = [&](bool undo) {
        const auto before = s.bus.snapshot();
        const auto revision = s.bus.revision();
        const bool couldRedo = s.bus.canRedo();
        CHECK_THROWS_AS(s.travel(undo, broken), std::runtime_error);
        CHECK(s.bus.snapshot() == before);
        CHECK(s.bus.revision() == revision);
        CHECK(s.bus.canUndo());
        CHECK(s.bus.canRedo() == couldRedo);
        CHECK(s.bus.hasActiveTransaction());
        CHECK_FALSE(s.bus.isNotifying());
        CHECK(s.heard.empty());
    };
    throwsWithoutChanges(true);
    throwsWithoutChanges(false);

    SECTION("The histories are whole")
    {
        s.redoesTo({"P1", "P2"});
        s.undoesTo({"P1"});
        s.undoesTo({});
    }
    SECTION("The drag is still one step")
    {
        const auto before = s.bus.snapshot();
        REQUIRE(s.bus.execute(SetProjectTempoCommand{121.0}).ok);
        throwsWithoutChanges(true);
        REQUIRE(s.bus.execute(SetProjectTempoCommand{122.0}).ok);
        REQUIRE(s.bus.undo().ok);
        CHECK(s.bus.snapshot() == before);
    }
}

TEST_CASE("A review adds automatic commands to the same undo or redo", "[command_bus][history]")
{
    Session s;
    s.person("P1");
    s.person("P2");

    SECTION("On an undo")
    {
        s.undoesTo({"P1", "C1", "C2"}, addsOnTop({add("C1"), add("C2")}));
        SECTION("Redo gives back exactly what was undone")
        {
            s.redoesTo({"P1", "P2"});
        }
        SECTION("Another undo reaches the edit before")
        {
            s.undoesTo({"C3"}, addsOnTop({add("C3")}));
            CHECK_FALSE(s.bus.canUndo());
            s.redoesTo({"P1"});
            s.redoesTo({"P1", "P2"});
        }
    }
    SECTION("On a redo")
    {
        s.undoesTo({"P1"});
        s.redoesTo({"P1", "P2", "C1"}, addsOnTop({add("C1")}));
        s.undoesTo({"P1"});
        s.redoesTo({"P1", "P2", "C1"});
    }
    SECTION("A command that does not apply cancels everything")
    {
        const auto broken = addsOnTop({add("C1"), SetProjectTempoCommand{-1.0}});
        s.refuses(true, ErrorCode::OutOfRange, broken);
        s.undoesTo({"P1"});
        s.refuses(false, ErrorCode::OutOfRange, broken);
        s.redoesTo({"P1", "P2"});
    }
}

TEST_CASE("An automatic step never enters or splits an open drag", "[command_bus][history]")
{
    Session s;
    s.person("P1");
    const auto before = s.bus.snapshot();
    ScopedTransaction drag(s.bus, "Arraste");
    REQUIRE(s.bus.execute(SetProjectTempoCommand{121.0}).ok);

    const auto refused = s.bus.executeAutomaticGroup("Montagem", {add("A1")});
    REQUIRE_FALSE(refused.ok);
    CHECK(refused.error->code == ErrorCode::GroupAlreadyActive);
    CHECK(s.steps() == Steps{"P1"});

    // An undo refused in the middle of the drag does not end it either.
    s.refuses(true, ErrorCode::HistoryRefused,
              [](const ProjectSnapshot &, const ProjectSnapshot &) { return HistoryDecision{"Agora não.", {}}; });
    CHECK(s.bus.hasActiveTransaction());
    REQUIRE(s.bus.execute(SetProjectTempoCommand{122.0}).ok);
    REQUIRE(s.bus.commitTransaction().ok);
    s.automatic("A1");
    const auto after = s.bus.snapshot();

    REQUIRE(s.bus.undo().ok);
    CHECK(s.bus.snapshot() == before);
    REQUIRE(s.bus.redo().ok);
    CHECK(s.bus.snapshot() == after);
}
