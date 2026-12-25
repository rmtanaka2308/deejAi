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
    // The id of the edit that was just made.
    Id lastEdit() const
    {
        const auto edit = bus.lastEdit();
        REQUIRE(edit.has_value());
        return *edit;
    }
    Id edit(const std::string &step)
    {
        person(step);
        return lastEdit();
    }
    // `done` in the order of the edits, so its last one is the last edit of the person.
    void checkEdits(const std::vector<Id> &done, const std::vector<Id> &notDone) const
    {
        CHECK(bus.lastEdit() == (done.empty() ? std::nullopt : std::optional<Id>(done.back())));
        for (const auto &id : done)
            CHECK(bus.isDone(id));
        for (const auto &id : notDone)
            CHECK_FALSE(bus.isDone(id));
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

// Skips every result that is one of these projects, and answers `otherwise` for the others.
HistoryReview skipsOver(std::vector<Steps> unseen, HistoryDecision otherwise = {})
{
    return [unseen, otherwise](const ProjectSnapshot &, const ProjectSnapshot &proposed) {
        const bool skip = std::find(unseen.begin(), unseen.end(), stepsIn(proposed)) != unseen.end();
        // What a skipped step would add on top must not reach the project.
        return skip ? HistoryDecision{std::nullopt, {add("Skipped")}, true} : otherwise;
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

TEST_CASE("Undo and redo go past the steps that show nothing", "[command_bus][history]")
{
    const Steps one{"P1", "A1"}, two{"P1", "A1", "P2", "A2"}, three{"P1", "A1", "P2", "A2", "P3", "A3"};
    Session s;
    s.person("P1");
    s.automatic("A1");
    s.person("P2");
    s.automatic("A2");
    s.person("P3");
    s.automatic("A3");
    const auto whole = s.bus.snapshot();

    SECTION("In both directions, and the skipped step stays in the history")
    {
        s.undoesTo(one, skipsOver({two}));
        CHECK(s.affected.size() == 4);
        s.redoesTo(three, skipsOver({two}));
        CHECK(s.affected.size() == 4);
        CHECK(s.bus.snapshot() == whole);
        s.undoesTo(two);
        s.undoesTo(one);
        s.redoesTo(two);
        s.redoesTo(three);
        s.undoesTo({}, skipsOver({two, one}));
        s.redoesTo(three, skipsOver({two, one}));
    }
    SECTION("With automatic steps waiting for a redo")
    {
        s.undoesTo(two);
        s.automatic("T1");
        s.automatic("T2");
        s.undoesTo({}, skipsOver({one}));
        CHECK_FALSE(s.bus.canUndo());
        s.automatic("T3");
        s.redoesTo(two, skipsOver({one}));
        s.automatic("T4");
        s.redoesTo(three);
        CHECK(s.bus.snapshot() == whole);
    }
    SECTION("Only the last answer counts")
    {
        const HistoryDecision onTop{std::nullopt, {add("C1")}};
        s.undoesTo({"P1", "A1", "C1"}, skipsOver({two}, onTop));
        s.redoesTo(three, skipsOver({two}));
        s.undoesTo(one, skipsOver({two}));
        s.redoesTo({"P1", "A1", "P2", "A2", "P3", "A3", "C1"}, skipsOver({two}, onTop));
    }
    SECTION("A refusal after a skip changes nothing")
    {
        s.undoesTo(two);
        s.automatic("T1");
        const HistoryDecision no{"No", {}};
        s.refuses(true, ErrorCode::HistoryRefused, skipsOver({one}, no));
        // It also wins over a skip in the same answer.
        s.refuses(true, ErrorCode::HistoryRefused,
                  [](const auto &, const auto &) { return HistoryDecision{"No", {}, true}; });
        s.redoesTo(three);
        s.undoesTo({}, skipsOver({two, one}));
        s.automatic("T2");
        s.refuses(false, ErrorCode::HistoryRefused, skipsOver({one, two}, no));
        s.redoesTo(one);
        s.redoesTo(two);
        s.redoesTo(three);
    }
    SECTION("Commands that do not apply after a skip change nothing")
    {
        const HistoryDecision broken{std::nullopt, {SetProjectTempoCommand{-1.0}}};
        s.refuses(true, ErrorCode::OutOfRange, skipsOver({two}, broken));
        s.undoesTo(two);
    }
    SECTION("When every step shows nothing, there is nothing to undo or redo")
    {
        s.undoesTo(two);
        s.automatic("T1");
        ScopedTransaction drag(s.bus, "Drag");
        const auto everything = skipsOver({{}, one, two, three});
        s.refuses(true, ErrorCode::OutOfRange, everything);
        CHECK(s.travel(true, everything).error->message == "Nothing to undo");
        s.refuses(false, ErrorCode::OutOfRange, everything);
        CHECK(s.travel(false, everything).error->message == "Nothing to redo");
        CHECK(s.bus.hasActiveTransaction());
        s.redoesTo(three);
        CHECK_FALSE(s.bus.hasActiveTransaction());
    }
}

TEST_CASE("A review sees the project as it is each time that it is asked", "[command_bus][history]")
{
    Session s;
    s.person("P1");
    s.person("P2");
    s.person("P3");
    std::vector<Steps> asked;
    s.undoesTo({}, [&](const ProjectSnapshot &current, const ProjectSnapshot &proposed) {
        CHECK(stepsIn(current) == Steps{"P1", "P2", "P3"});
        CHECK(s.bus.snapshot() == current);
        CHECK(s.bus.undo().error->code == ErrorCode::ReentrancyNotAllowed);
        asked.push_back(stepsIn(proposed));
        return HistoryDecision{std::nullopt, {}, !asked.back().empty()};
    });
    CHECK(asked == std::vector<Steps>{{"P1", "P2"}, {"P1"}, {}});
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

TEST_CASE("The last edit is a step of the person, never an automatic one", "[command_bus][history][edit_id]")
{
    Session s;
    s.checkEdits({}, {generateId()});
    s.automatic("A1");
    s.checkEdits({}, {});

    const auto single = s.edit("P1");
    s.automatic("A2");
    s.checkEdits({single}, {});

    REQUIRE(s.bus.executeGroup("Group", {add("P2"), add("P3")}).ok);
    const auto group = s.lastEdit();
    s.automatic("A3");
    s.checkEdits({single, group}, {});

    // What changes nothing is not an edit.
    const auto revision = s.bus.revision();
    CHECK_FALSE(s.bus.execute(SetProjectTempoCommand{-1.0}).ok);
    CHECK(s.bus.execute(SetProjectTempoCommand{s.bus.snapshot().tempo.bpm}).ok);
    REQUIRE(s.bus.revision() == revision);
    s.checkEdits({single, group}, {});

    // A drag is one edit, from its first change on.
    REQUIRE(s.bus.beginTransaction("Drag").ok);
    s.checkEdits({single, group}, {});
    REQUIRE(s.bus.execute(SetProjectTempoCommand{121.0}).ok);
    const auto drag = s.lastEdit();
    REQUIRE(s.bus.execute(SetProjectTempoCommand{122.0}).ok);
    REQUIRE(s.bus.commitTransaction().ok);
    s.automatic("A4");
    s.checkEdits({single, group, drag}, {});

    CHECK(single != group);
    CHECK(group != drag);
    CHECK(single != drag);

    // An id kept from another project must not match an edit of this one.
    Session other;
    const auto elsewhere = other.edit("P1");
    CHECK(elsewhere != single);
    other.checkEdits({elsewhere}, {single, group, drag});
}

TEST_CASE("Undo and redo switch whether an edit is done", "[command_bus][history][edit_id]")
{
    Session s;
    const auto first = s.edit("P1");
    s.automatic("A1");
    const auto second = s.edit("P2");
    s.automatic("A2");

    // Who listens to the project already reads the new answers.
    std::vector<std::optional<Id>> lastHeard;
    std::vector<bool> secondHeard;
    s.bus.addObserver([&](const ChangeEvent &) {
        lastHeard.push_back(s.bus.lastEdit());
        secondHeard.push_back(s.bus.isDone(second));
    });

    // The same ids come back every time.
    for (int round = 0; round < 2; ++round)
    {
        CAPTURE(round);
        s.undoesTo({"P1", "A1"});
        s.checkEdits({first}, {second});
        s.undoesTo({});
        s.checkEdits({}, {first, second});
        s.redoesTo({"P1", "A1"});
        s.checkEdits({first}, {second});
        s.redoesTo({"P1", "A1", "P2", "A2"});
        s.checkEdits({first, second}, {});
    }
    const std::vector<std::optional<Id>> lastInRound{first, std::nullopt, first, second};
    auto expectedLast = lastInRound;
    expectedLast.insert(expectedLast.end(), lastInRound.begin(), lastInRound.end());
    CHECK(lastHeard == expectedLast);
    CHECK(secondHeard == std::vector<bool>{false, false, false, true, false, false, false, true});

    // Neither what the review adds nor what is assembled while a redo waits is an edit.
    s.undoesTo({"P1", "A1", "C1"}, addsOnTop({add("C1")}));
    s.automatic("T1");
    s.checkEdits({first}, {second});
    s.redoesTo({"P1", "A1", "P2", "A2", "C2"}, addsOnTop({add("C2")}));
    s.checkEdits({first, second}, {});
}

TEST_CASE("A new edit discards the redo and what was undone stays not done", "[command_bus][history][edit_id]")
{
    Session s;
    const auto first = s.edit("P1");
    const auto second = s.edit("P2");
    const auto third = s.edit("P3");
    s.undoesTo({"P1", "P2"});
    s.undoesTo({"P1"});
    s.automatic("T1");
    REQUIRE(s.bus.canRedo());
    s.checkEdits({first}, {second, third});

    const auto fresh = s.edit("P4");
    CHECK_FALSE(s.bus.canRedo());
    CHECK(fresh != second);
    CHECK(fresh != third);
    s.checkEdits({first, fresh}, {second, third});

    s.refuses(false, ErrorCode::OutOfRange);
    s.undoesTo({"P1", "T1"});
    s.checkEdits({first}, {second, third, fresh});
    s.redoesTo({"P1", "T1", "P4"});
    s.checkEdits({first, fresh}, {second, third});
}

TEST_CASE("Undo and redo that go past steps update every one of them", "[command_bus][history][edit_id]")
{
    const Steps one{"P1", "A1"}, two{"P1", "A1", "P2", "A2"}, three{"P1", "A1", "P2", "A2", "P3", "A3"};
    Session s;
    const auto first = s.edit("P1");
    s.automatic("A1");
    const auto second = s.edit("P2");
    s.automatic("A2");
    const auto third = s.edit("P3");
    s.automatic("A3");

    SECTION("When it takes effect")
    {
        s.undoesTo(one, skipsOver({two}));
        s.checkEdits({first}, {second, third});
        s.redoesTo(three, skipsOver({two}));
        s.checkEdits({first, second, third}, {});
        s.undoesTo({}, skipsOver({two, one}));
        s.checkEdits({}, {first, second, third});
        s.redoesTo(three, skipsOver({one, two}));
        s.checkEdits({first, second, third}, {});
    }
    SECTION("Not when it is refused, does not apply or finds nothing to show")
    {
        const HistoryDecision no{"No", {}}, broken{std::nullopt, {SetProjectTempoCommand{-1.0}}};
        const auto changesNothing = [&](bool undo, const std::vector<Id> &done, const std::vector<Id> &notDone) {
            CAPTURE(undo);
            int asked = 0;
            s.refuses(undo, ErrorCode::HistoryRefused,
                      [&](const ProjectSnapshot &current, const ProjectSnapshot &proposed) {
                          // While the review decides, the edits also read as before the call.
                          ++asked;
                          s.checkEdits(done, notDone);
                          return skipsOver({two}, no)(current, proposed);
                      });
            CHECK(asked == 2);
            s.checkEdits(done, notDone);
            s.refuses(undo, ErrorCode::OutOfRange, skipsOver({two}, broken));
            s.checkEdits(done, notDone);
            s.refuses(undo, ErrorCode::OutOfRange, skipsOver({{}, one, two, three}));
            s.checkEdits(done, notDone);
        };
        changesNothing(true, {first, second, third}, {});
        s.undoesTo(one, skipsOver({two}));
        changesNothing(false, {first}, {second, third});
    }
}

TEST_CASE("Undoing an open drag gives its edit up, and the next drag is another edit",
          "[command_bus][history][edit_id]")
{
    Session s;
    const auto first = s.edit("P1");
    const auto drag = [&](double bpm) {
        REQUIRE(s.bus.beginTransaction("Drag").ok);
        REQUIRE(s.bus.execute(SetProjectTempoCommand{bpm}).ok);
        return s.lastEdit();
    };
    const auto givenUp = drag(121.0);
    s.checkEdits({first, givenUp}, {});
    REQUIRE(s.bus.undo().ok);
    CHECK_FALSE(s.bus.hasActiveTransaction());
    s.checkEdits({first}, {givenUp});

    const auto next = drag(122.0);
    REQUIRE(s.bus.commitTransaction().ok);
    CHECK(next != givenUp);
    s.checkEdits({first, next}, {givenUp});
}
