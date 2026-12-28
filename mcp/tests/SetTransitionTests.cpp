// Acceptance tests of `set_transition`, with which the AI changes the transition between two songs (RF-10, RF-12,
// RF-20, RF-39, RNF-05, ADR 0013, #29). The desk is the one of the editor of the person, so the two can be compared.
// How a call comes through the server is in RoomToolsTests.cpp.
#include "ChoiceDesk.h"
#include "DraftSession.h"
#include "QueueChanges.h"
#include "QueueEdits.h"
#include "RoomTools.h"
#include "Server.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <optional>
#include <regex>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::choice;
using room::SongChange;
using wire::Json;
using wire::Object;
using enum TransitionType;
using Outcome = DraftSession::Outcome;
using Numbers = std::vector<double>;

// What the person already reads in the editor.
const std::string isBeingRead = "Esta música ainda está sendo lida.",
                  beforeIsBeingRead = "A música antes desta ainda está sendo lida.",
                  isBeingAnalyzed = "Esta música ainda está sendo analisada.",
                  beforeIsBeingAnalyzed = "A música antes desta ainda está sendo analisada.",
                  wasNotAnalyzed =
                      "Não conseguimos analisar esta música, então não dá para mudar a transição para ela.",
                  beforeWasNotAnalyzed =
                      "Não conseguimos analisar a música antes desta, então não dá para mudar esta transição.",
                  tooLateForLonger = "Já não dá tempo para uma troca mais longa.",
                  isStarting = "A troca começa em instantes.",
                  apart = "As velocidades são distantes, e as batidas brigariam.";

const std::map<TransitionType, std::string> kNames{
    {Cut, "cut"}, {Fade, "fade"}, {Crossfade, "crossfade"}, {BassSwap, "bassSwap"}};

// One request to the AI on the desk, put together as the app does it (app/ChatHost.cpp).
struct Ai
{
    Desk &desk;
    DraftSession drafts;
    mcp::RoomTools tools;
    std::map<std::string, mcp::Tool> byName;
    room::OrderHold hold;
    Id request;

    explicit Ai(Desk &d)
        : desk(d),
          drafts(
              d.bus, [&d](const auto &commands, const auto &after) { return d.room->assemble(commands, after); },
              [&d](const auto &commands, const auto &now) { return room::refit(commands, now, d.room->held()); }),
          tools({drafts, *d.room, d.analyses}), hold(d.room->holdOrder()), request(drafts.open("Pedido").value())
    {
        for (auto &tool : tools.tools())
            byName.emplace(tool.name, tool);
        tools.begin(request);
    }

    mcp::ToolResult call(const std::string &tool, const Object &arguments)
    {
        const auto found = byName.find(tool);
        REQUIRE(found != byName.end());
        return found->second.run(arguments);
    }
    Json use(const std::string &tool, const Object &arguments)
    {
        const auto result = call(tool, arguments);
        INFO(tool << ": " << result.text);
        REQUIRE_FALSE(result.isError);
        return wire::parse(result.text);
    }
    static Object asked(const Id &song, TransitionType type, std::optional<double> beats)
    {
        Object arguments{{"songId", song}, {"type", kNames.at(type)}};
        if (beats)
            arguments["beats"] = *beats;
        return arguments;
    }
    Json chooseFor(const Id &song, TransitionType type, std::optional<double> beats)
    {
        return use("set_transition", asked(song, type, beats));
    }
    Json choose(const std::string &name, TransitionType type, std::optional<double> beats)
    {
        return chooseFor(desk.entry(name).id, type, beats);
    }
    // What the AI reads. The request stays as it was.
    std::string refusalFor(const Id &song, TransitionType type, std::optional<double> beats)
    {
        const auto before = commands().size();
        const auto result = call("set_transition", asked(song, type, beats));
        INFO("set_transition: " << result.text);
        REQUIRE(result.isError);
        CHECK(commands().size() == before);
        return result.text;
    }
    std::string refusal(const std::string &name, TransitionType type, std::optional<double> beats)
    {
        return refusalFor(desk.entry(name).id, type, beats);
    }
    std::vector<Command> commands()
    {
        return drafts.find(request)->commands();
    }
    DraftSession::Answer apply()
    {
        DraftSession::Answer answer;
        drafts.apply(request, [&](const auto &given) { answer = given; });
        tools.end(answer.outcome);
        hold = {};
        return answer;
    }
};

// The list of transitions has no order.
ProjectSnapshot projectOf(const Desk &desk)
{
    auto project = desk.bus.snapshot();
    std::ranges::sort(project.transitions, {}, &Transition::id);
    return project;
}
void byHand(Desk &desk, const std::string &name, TransitionType type, double beats)
{
    REQUIRE_FALSE(desk.room->editTransition(desk.entry(name).id));
    REQUIRE_FALSE(desk.room->applyTransition(desk.room->state().editor.value().id, type, beats));
}

bool says(const std::string &text, const std::string &part)
{
    return text.find(part) != std::string::npos;
}
// The words of a type, so that "fade" is not found inside "crossfade".
bool offers(const std::string &text, TransitionType type)
{
    return std::regex_search(text, std::regex("\\b" + kNames.at(type) + "\\b"));
}
Numbers numbersIn(const std::string &text)
{
    static const std::regex number(R"(\d+(\.\d+)?)");
    Numbers numbers;
    for (std::sregex_iterator it(text.begin(), text.end(), number), end; it != end; ++it)
        numbers.push_back(std::stod(it->str()));
    return numbers;
}

TEST_CASE("The AI and the person who picks the same in the editor lead to the same project", "[set_transition]")
{
    struct Case
    {
        double to;
        Beat beat;
        TransitionType type;
        std::optional<double> beats;
    };
    const auto [to, beat, type, beats] =
        GENERATE(Case{124, Beat::Steady, Crossfade, 8.0}, Case{124, Beat::Steady, BassSwap, 32.0},
                 Case{90, Beat::Steady, Fade, 2.0}, Case{124, Beat::Steady, Cut, 0.0},
                 // A cut has no duration to say.
                 Case{120, Beat::None, Cut, std::nullopt});
    INFO(kNames.at(type) << " into " << to << " BPM");
    Desk desk;
    desk.add("a", 120);
    desk.add("b", to, 96, beat);
    desk.add("c", 118);
    const auto before = projectOf(desk);

    Ai ai(desk);
    const auto answer = ai.choose("b", type, beats);
    CHECK(answer["songId"].str() == desk.entry("b").id);
    CHECK(answer["transition"]["type"].str() == kNames.at(type));
    CHECK(answer["transition"]["beats"].number() == beats.value_or(0));
    // Only the request changed, and nothing opened on the screen.
    desk.turns();
    CHECK(projectOf(desk) == before);
    CHECK_FALSE(desk.room->state().editor);

    REQUIRE(ai.apply().outcome == Outcome::Applied);
    CHECK(changeInto(desk, "b") == std::optional(Record{type, beats.value_or(0)}));
    desk.turns();
    const auto byAi = projectOf(desk);
    REQUIRE(desk.undo());
    desk.turns();
    CHECK(projectOf(desk) == before);

    byHand(desk, "b", type, beats.value_or(0));
    desk.turns();
    CHECK(projectOf(desk) == byAi);
}

TEST_CASE("Asking for the transition that is already there leaves nothing to undo", "[set_transition]")
{
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    REQUIRE(changeInto(desk, "b") == automatic);
    const auto revision = desk.bus.revision();
    Ai ai(desk);
    ai.choose("b", BassSwap, 16);
    CHECK(ai.apply().outcome == Outcome::NothingChanged);
    desk.turns();
    CHECK(desk.bus.revision() == revision);
}

TEST_CASE("What does not fit comes back with what does, so that the AI gets it right by itself", "[set_transition]")
{
    Desk desk;
    desk.add("a", 120);
    // Each number of the answer, sent back as it came, has to be good.
    const auto allFit = [&](Ai &ai, TransitionType type, const Numbers &numbers) {
        for (const auto beats : numbers)
            ai.choose("b", type, beats);
    };
    SECTION("Another duration of the same type")
    {
        desk.add("b", 124);
        Ai ai(desk);
        // Without one, it is the same mistake.
        for (const auto beats : {std::optional(12.0), std::optional<double>{}})
        {
            const auto text = ai.refusal("b", Crossfade, beats);
            INFO(text);
            auto numbers = numbersIn(text);
            std::erase(numbers, 12.0);
            for (const auto fits : {8.0, 16.0, 32.0})
                CHECK(std::ranges::find(numbers, fits) != numbers.end());
        }
        allFit(ai, Crossfade, {8, 16, 32});
    }
    SECTION("Another type")
    {
        desk.add("b", 90);
        Ai ai(desk);
        const auto text = ai.refusal("b", BassSwap, 8);
        INFO(text);
        CHECK(says(text, apart));
        CHECK(offers(text, Fade));
        CHECK(offers(text, Cut));
        CHECK_FALSE(offers(text, Crossfade));
        allFit(ai, Fade, {2, 4, 8});
    }
    SECTION("The only duration between songs without a beat, which is not a whole number")
    {
        Desk loose;
        loose.add("a", 123);
        loose.add("b", 124, 96, Beat::None);
        Ai ai(loose);
        const auto text = ai.refusal("b", Crossfade, 8);
        INFO(text);
        auto numbers = numbersIn(text);
        std::erase(numbers, 8.0);
        REQUIRE_FALSE(numbers.empty());
        allFit(ai, Crossfade, {numbers.front()});
        CHECK(std::abs(numbers.front() - 6.15) < 0.01);
    }
    SECTION("There is no more time for the longest one")
    {
        desk.add("b", 124);
        // "a" ends at 48 s, so the change with 32 beats would start at 32 s.
        desk.playAt(35 * rate);
        Ai ai(desk);
        const auto text = ai.refusal("b", Crossfade, 32);
        INFO(text);
        CHECK(says(text, tooLateForLonger));
        allFit(ai, Crossfade, {8, 16});
    }
    SECTION("A cut has no duration")
    {
        desk.add("b", 124);
        Ai ai(desk);
        CHECK(offers(ai.refusal("b", Cut, 8), Cut));
        ai.choose("b", Cut, {});
    }
}

TEST_CASE("The AI hears why the transition into a song cannot change", "[set_transition]")
{
    Desk desk;
    desk.add("a", 120);
    SECTION("Nothing comes before it")
    {
        desk.add("b", 124);
        Ai ai(desk);
        const auto text = ai.refusal("a", Cut, 0);
        CHECK(says(text, "primeira"));
        // Nobody heard it yet.
        CHECK_FALSE(says(text, room::kAlreadyPlayed));
        CHECK(says(ai.refusalFor(generateId(), Cut, 0), room::kNotInQueue));
    }
    SECTION("It started, or is about to")
    {
        desk.add("b", 124);
        desk.add("c", 118);
        desk.add("d", 122);
        const auto songs = desk.songs();
        desk.playAt(songs[2].start - rate);
        Ai ai(desk);
        CHECK(says(ai.refusal("a", Cut, 0), room::kAlreadyPlayed));
        CHECK(says(ai.refusal("b", Cut, 0), room::kAlreadyPlayed));
        CHECK(says(ai.refusal("c", Cut, 0), room::kChangeIsNear));
        ai.choose("d", Cut, 0);
    }
    SECTION("The app does not know the songs yet")
    {
        desk.add("b", 124, 96, Beat::Steady, false);
        desk.add("c", 118);
        desk.holdFiles = true;
        desk.tunes["x"] = {122, analysisOf("x", 122, 96, Beat::Steady)};
        desk.room->add({"x"});
        desk.add("z", 121);
        Ai ai(desk);
        CHECK(says(ai.refusal("b", Cut, 0), isBeingAnalyzed));
        CHECK(says(ai.refusal("c", Cut, 0), beforeIsBeingAnalyzed));
        CHECK(says(ai.refusal("x", Cut, 0), isBeingRead));
        CHECK(says(ai.refusal("z", Cut, 0), beforeIsBeingRead));
        desk.holdFiles = false;
    }
    SECTION("The app could not analyze one of them")
    {
        desk.add("b", 124, 96, Beat::Steady, false);
        desk.add("c", 118);
        desk.tunes.at("b").failed = true;
        desk.learn();
        Ai ai(desk);
        CHECK(says(ai.refusal("b", Cut, 0), wasNotAnalyzed));
        CHECK(says(ai.refusal("c", Cut, 0), beforeWasNotAnalyzed));
    }
}

TEST_CASE("The AI chooses for two songs that its own request put together", "[set_transition]")
{
    Desk desk;
    desk.add("a", 120);
    desk.add("far", 90);
    desk.add("c", 121);
    desk.add("d", 124);
    const auto id = [&](const std::string &name) { return desk.entry(name).id; };
    const auto before = projectOf(desk);
    Ai ai(desk);

    SECTION("It moves the song, as the person would")
    {
        ai.use("move_in_queue", {{"songId", id("d")}, {"afterId", id("a")}});
        ai.choose("d", Crossfade, 8);
        // And for the song that now comes after it.
        ai.choose("far", Fade, 2);
        REQUIRE(ai.apply().outcome == Outcome::Applied);
        CHECK(desk.order() == "a d far c");
        desk.turns();
        const auto byAi = projectOf(desk);
        // All of it is one step.
        REQUIRE(desk.undo());
        desk.turns();
        CHECK(projectOf(desk) == before);

        REQUIRE_FALSE(desk.room->move(id("d"), id("a")));
        desk.turns();
        byHand(desk, "d", Crossfade, 8);
        desk.turns();
        byHand(desk, "far", Fade, 2);
        desk.turns();
        CHECK(projectOf(desk) == byAi);
    }
    SECTION("What fits is about the two songs of the request, and not about the ones of the project")
    {
        ai.use("move_in_queue", {{"songId", id("d")}, {"afterId", id("far")}});
        CHECK(says(ai.refusal("d", Crossfade, 8), apart));
        ai.choose("d", Fade, 2);
        REQUIRE(ai.apply().outcome == Outcome::Applied);
        CHECK(changeInto(desk, "d") == std::optional(Record{Fade, 2}));
    }
    SECTION("It puts the song in the queue")
    {
        const auto added = ai.use("add_to_queue", {{"mediaId", desk.entry("a").mediaId.value()}})["songId"].str();
        ai.chooseFor(added, Crossfade, 8);
        REQUIRE(ai.apply().outcome == Outcome::Applied);
        const auto last = desk.queue().back();
        CHECK(last.id == added);
        CHECK(last.chosenTransition == ChosenTransition{Crossfade, 8, id("d")});
        const auto songs = desk.songs();
        REQUIRE(songs.size() == 5);
        CHECK(songs[3].transition.value().type == Crossfade);
        CHECK(songs[3].transition->lengthBeats == 8);
    }
    SECTION("It changes its mind")
    {
        ai.choose("d", Cut, 0);
        ai.use("undo", {});
        CHECK(ai.commands().empty());
        CHECK(ai.apply().outcome == Outcome::NothingChanged);
        CHECK(projectOf(desk) == before);
    }
}

TEST_CASE("When the transition no longer fits, nothing of the request enters and the person knows why",
          "[set_transition]")
{
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.add("c", 118);
    desk.add("d", 122);
    desk.playAt(5 * rate);
    Ai ai(desk);
    ai.choose("b", Crossfade, 32);
    // This one could still enter.
    ai.use("remove_from_queue", {{"songId", desk.entry("d").id}});
    const auto songs = desk.songs();
    std::string why;

    SECTION("The song started")
    {
        desk.playAt(songs[1].start + rate);
        why = room::kAlreadyPlayed;
    }
    SECTION("It is about to start")
    {
        desk.playAt(songs[1].start - rate);
        why = room::kChangeIsNear;
    }
    SECTION("There is no more time for a duration this long")
    {
        desk.playAt(35 * rate);
        why = tooLateForLonger;
    }
    SECTION("The person asked for the next song")
    {
        desk.playAt(11 * rate);
        REQUIRE_FALSE(desk.room->next(SongChange::Transition));
        why = isStarting;
    }
    SECTION("The app learned that the speeds are far apart")
    {
        desk.tunes.at("b") = {90, analysisOf("b", 90, 72, Beat::Steady)};
        desk.learn();
        why = apart;
    }
    const auto before = projectOf(desk);
    const auto answer = ai.apply();
    CHECK(answer.outcome == Outcome::Refused);
    REQUIRE(answer.error);
    CHECK(answer.error->message == "O pedido não entrou por causa de “b”. " + why);
    CHECK(projectOf(desk) == before);
}

// The next change starts, or is about to, while the AI works or the person reads. What was asked for after "a" then
// goes after "b" (ADR 0012), and the choice made for it goes along (#395).
void startNextChange(Desk &desk, bool isOnlyNear = false)
{
    const auto next = desk.songs()[1];
    desk.playAt(next.start + (isOnlyNear ? -rate : rate));
    REQUIRE(desk.room->held().whyNot(next.entryId));
}
std::string reasonsOf(const DraftSession::Answer &answer)
{
    std::string text = answer.error ? answer.error->message : "no error";
    for (const auto &conflict : answer.conflicts)
        text += "; conflict with " + conflict.name;
    return text;
}

TEST_CASE("The next change starts before the request enters, and the chosen transition is for the new pair",
          "[set_transition]")
{
    const bool isOnlyNear = GENERATE(false, true);
    const bool isNew = GENERATE(false, true);
    const auto [type, beats] = GENERATE(std::pair{Crossfade, 8.0}, std::pair{Cut, 0.0});
    CAPTURE(isOnlyNear, isNew, kNames.at(type));
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 122);
    desk.add("c", 118);
    desk.add("d", 124);
    desk.playAt(5 * rate);
    const auto a = desk.entry("a").id, b = desk.entry("b").id;
    Ai ai(desk);
    auto song = desk.entry("d").id;
    if (isNew)
        song = ai.use("add_to_queue", {{"mediaId", desk.entry("d").mediaId.value()}, {"afterId", a}})["songId"].str();
    else
        ai.use("move_in_queue", {{"songId", song}, {"afterId", a}});
    ai.chooseFor(song, type, beats);
    startNextChange(desk, isOnlyNear);
    const auto before = projectOf(desk);

    const auto answer = ai.apply();
    INFO(reasonsOf(answer));
    REQUIRE(answer.outcome == Outcome::Applied);
    CHECK(desk.order() == (isNew ? "a b d c d" : "a b d c"));
    const auto entered = desk.queue()[2];
    CHECK(entered.id == song);
    CHECK(entered.chosenTransition == ChosenTransition{type, beats, b});
    // And it is what will be heard.
    const auto heard = desk.songs()[1].transition;
    REQUIRE(heard);
    CHECK(heard->type == type);
    CHECK(heard->lengthBeats == beats);
    desk.turns();
    CHECK(desk.queue()[2] == entered);

    REQUIRE(desk.undo());
    desk.turns();
    CHECK(projectOf(desk) == before);
}

TEST_CASE("The next change starts, and every choice of the request goes to the song that is now before its own",
          "[set_transition]")
{
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 122);
    desk.add("c", 118);
    desk.add("d", 124);
    desk.playAt(5 * rate);
    const auto id = [&](const std::string &name) { return desk.entry(name).id; };
    Ai ai(desk);
    ai.use("move_in_queue", {{"songId", id("d")}, {"afterId", id("a")}});
    ai.choose("d", Crossfade, 8);
    SECTION("Two songs that the request put together stay together")
    {
        ai.use("move_in_queue", {{"songId", id("c")}, {"afterId", id("d")}});
    }
    SECTION("The song after the one that started has another one before it")
    {
    }
    ai.choose("c", Cut, 0);
    startNextChange(desk);
    const auto answer = ai.apply();
    INFO(reasonsOf(answer));
    REQUIRE(answer.outcome == Outcome::Applied);
    CHECK(desk.order() == "a b d c");
    CHECK(desk.entry("d").chosenTransition == ChosenTransition{Crossfade, 8, id("b")});
    CHECK(desk.entry("c").chosenTransition == ChosenTransition{Cut, 0, id("d")});
}

TEST_CASE("The next change starts, and a choice that does not fit the new pair refuses the request for that reason",
          "[set_transition]")
{
    Desk desk;
    desk.add("a", 120);
    std::string song = "d", why;
    SECTION("The speeds of the new pair are far apart")
    {
        desk.add("b", 90);
        why = apart;
    }
    SECTION("The choice was for the song that started")
    {
        desk.add("b", 122);
        song = "b";
        why = room::kAlreadyPlayed;
    }
    desk.add("c", 118);
    desk.add("d", 124);
    desk.playAt(5 * rate);
    Ai ai(desk);
    ai.use("move_in_queue", {{"songId", desk.entry("d").id}, {"afterId", desk.entry("a").id}});
    ai.choose(song, Crossfade, 8);
    // This one could still enter.
    ai.use("remove_from_queue", {{"songId", desk.entry("c").id}});
    startNextChange(desk);
    const auto before = projectOf(desk);
    const auto answer = ai.apply();
    INFO(reasonsOf(answer));
    CHECK(answer.outcome == Outcome::Refused);
    CHECK(answer.conflicts.empty());
    REQUIRE(answer.error);
    CHECK(answer.error->message == "O pedido não entrou por causa de “" + song + "”. " + why);
    CHECK(projectOf(desk) == before);
}

TEST_CASE("The song that the request moved and chose for starts, and the rest may still enter", "[set_transition]")
{
    Desk desk;
    for (const auto *name : {"a", "b", "c", "d"})
        desk.add(name, 120);
    desk.playAt(5 * rate);
    const auto b = desk.entry("b").id, c = desk.entry("c").id;
    Ai ai(desk);
    ai.use("move_in_queue", {{"songId", b}, {"afterId", desk.entry("d").id}});
    ai.choose("b", Cut, 0);
    ai.use("remove_from_queue", {{"songId", c}});
    startNextChange(desk);
    const auto before = projectOf(desk);
    const auto answer = ai.apply();
    INFO(reasonsOf(answer));
    CHECK(answer.outcome == Outcome::Conflict);
    CHECK_FALSE(answer.error);
    CHECK(answer.conflicts.empty());
    CHECK(answer.started == std::vector<Id>{b});
    REQUIRE(answer.rest.size() == 1);
    const auto *removal = std::get_if<RemoveFromQueueCommand>(&answer.rest.front());
    REQUIRE(removal);
    CHECK(removal->entryId == c);
    CHECK(projectOf(desk) == before);
}

TEST_CASE("The next change starts, and a song that the request put after the choice does not take it away",
          "[set_transition]")
{
    Desk desk;
    for (const auto *name : {"a", "b", "c", "d"})
        desk.add(name, 120);
    desk.playAt(5 * rate);
    const auto id = [&](const std::string &name) { return desk.entry(name).id; };
    Ai ai(desk);
    // In the request, "b" and "c" are still together after this.
    ai.choose("c", Cut, 0);
    ai.use("move_in_queue", {{"songId", id("d")}, {"afterId", id("a")}});
    startNextChange(desk);
    const auto answer = ai.apply();
    INFO(reasonsOf(answer));
    REQUIRE(answer.outcome == Outcome::Applied);
    CHECK(desk.order() == "a b d c");
    CHECK(desk.entry("c").chosenTransition == ChosenTransition{Cut, 0, id("d")});
    CHECK(changeInto(desk, "c") == std::optional(Record{Cut, 0}));
}

TEST_CASE("A song that the request moved starts, and the choice for the one after it is in the rest",
          "[set_transition]")
{
    Desk desk;
    for (const auto *name : {"a", "b", "c", "d"})
        desk.add(name, 120);
    desk.playAt(5 * rate);
    const auto b = desk.entry("b").id, c = desk.entry("c").id, d = desk.entry("d").id;
    Ai ai(desk);
    ai.use("move_in_queue", {{"songId", b}, {"afterId", c}});
    ai.choose("d", Cut, 0);
    startNextChange(desk);
    const auto answer = ai.apply();
    INFO(reasonsOf(answer));
    CHECK(answer.outcome == Outcome::Conflict);
    CHECK_FALSE(answer.error);
    CHECK(answer.conflicts.empty());
    CHECK(answer.started == std::vector<Id>{b});
    REQUIRE(answer.rest.size() == 1);
    const auto *choice = std::get_if<SetChosenTransitionCommand>(&answer.rest.front());
    REQUIRE(choice);
    CHECK(choice->entryId == d);
    CHECK(choice->chosenTransition == ChosenTransition{Cut, 0, c});
}

TEST_CASE("The next change starts, and a pair that the person separated is still a conflict", "[set_transition]")
{
    Desk desk;
    for (const auto *name : {"a", "b", "c", "d", "e"})
        desk.add(name, 120);
    desk.playAt(5 * rate);
    Ai ai(desk);
    ai.use("move_in_queue", {{"songId", desk.entry("e").id}, {"afterId", desk.entry("a").id}});
    ai.choose("d", Cut, 0);
    REQUIRE_FALSE(desk.room->move(desk.entry("c").id, desk.entry("d").id));
    startNextChange(desk);
    const auto before = projectOf(desk);
    const auto answer = ai.apply();
    INFO(reasonsOf(answer));
    CHECK(answer.outcome == Outcome::Conflict);
    CHECK_FALSE(answer.conflicts.empty());
    CHECK(projectOf(desk) == before);
}

TEST_CASE("The next change starts, and what the person chose for the same song is still a conflict", "[set_transition]")
{
    Desk desk;
    for (const auto *name : {"a", "b", "c", "d"})
        desk.add(name, 120);
    desk.playAt(5 * rate);
    Ai ai(desk);
    ai.use("move_in_queue", {{"songId", desk.entry("d").id}, {"afterId", desk.entry("a").id}});
    ai.choose("d", Crossfade, 8);
    byHand(desk, "d", Cut, 0);
    startNextChange(desk);
    const auto before = projectOf(desk);
    const auto answer = ai.apply();
    INFO(reasonsOf(answer));
    CHECK(answer.outcome == Outcome::Conflict);
    REQUIRE(answer.conflicts.size() == 1);
    CHECK(answer.conflicts[0].kind == ConflictKind::QueueEntry);
    CHECK(answer.conflicts[0].name == "d.wav");
    CHECK(projectOf(desk) == before);
}

TEST_CASE("The next change starts after a choice, and the AI still chooses for the other songs", "[set_transition]")
{
    Desk desk;
    for (const auto *name : {"a", "b", "c", "d", "e"})
        desk.add(name, 120);
    desk.playAt(5 * rate);
    Ai ai(desk);
    ai.use("move_in_queue", {{"songId", desk.entry("d").id}, {"afterId", desk.entry("a").id}});
    ai.choose("d", Crossfade, 8);
    startNextChange(desk);
    // "c" comes before it with and without the change.
    ai.choose("e", Cut, 0);
    const auto answer = ai.apply();
    INFO(reasonsOf(answer));
    REQUIRE(answer.outcome == Outcome::Applied);
    CHECK(desk.order() == "a b d c e");
    CHECK(desk.entry("d").chosenTransition == ChosenTransition{Crossfade, 8, desk.entry("b").id});
    CHECK(desk.entry("e").chosenTransition == ChosenTransition{Cut, 0, desk.entry("c").id});
}

TEST_CASE("What the person did to the same transition meanwhile is a conflict", "[set_transition]")
{
    Desk desk;
    for (const auto &[name, bpm] : {std::pair{"a", 120.0}, std::pair{"b", 124.0}, std::pair{"c", 118.0}})
        desk.add(name, bpm);
    Ai ai(desk);
    ai.choose("b", Crossfade, 8);
    bool conflicts = true;
    SECTION("The person chose another one")
    {
        byHand(desk, "b", BassSwap, 32);
    }
    SECTION("The person put another song between the two")
    {
        REQUIRE_FALSE(desk.room->move(desk.entry("c").id, desk.entry("a").id));
    }
    SECTION("The person chose for another song")
    {
        byHand(desk, "c", BassSwap, 32);
        conflicts = false;
    }
    desk.turns();
    const auto before = projectOf(desk);
    const auto answer = ai.apply();
    CHECK(answer.outcome == (conflicts ? Outcome::Conflict : Outcome::Applied));
    CHECK(answer.conflicts.empty() != conflicts);
    CHECK((projectOf(desk) == before) == conflicts);
}

TEST_CASE("The choice of the AI keeps the two songs together, and the editor of the person stays open",
          "[set_transition]")
{
    Desk desk(true);
    desk.add("a", 120, 160);
    desk.add("far", 90);
    REQUIRE_FALSE(desk.room->editTransition(desk.entry("far").id));
    const auto editor = desk.room->state().editor.value().id;
    Ai ai(desk);
    ai.choose("far", Fade, 2);
    // Its place, by its speed, would be right after the first one.
    desk.add("near", 121);
    CHECK(desk.room->state().editor.value().id == editor);
    REQUIRE(ai.apply().outcome == Outcome::Applied);
    CHECK(desk.room->state().editor.value().id == editor);
    CHECK(desk.room->state().editor.value().transition.beats == 2);
    desk.room->cancelTransition();
    desk.turns();
    CHECK(desk.order() == "a far near");
}

// The words wait for the approval of the owner of the project. Without them, the proposal would be an empty list.
TEST_CASE("The person reads which transition the request changes", "[set_transition]")
{
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.add("c", 118);
    Ai ai(desk);
    ai.choose("c", Cut, 0);
    ai.choose("b", Crossfade, 8);
    const auto &draft = *ai.drafts.find(ai.request);
    const auto held = desk.room->held();
    CHECK(room::queueChanges(draft.origin(), draft.snapshot(), draft.commands(), held) ==
          std::vector<chat::Change>{{"Transição para “c”: corte seco", "", ""},
                                    {"Transição para “b”: troca suave, 8 batidas", "", ""}});
    CHECK(room::whenHeard(draft.origin(), draft.snapshot(), held) == "Você vai ouvir na próxima troca.");
}

TEST_CASE("Shuffle does not separate the two songs of a choice of the AI", "[set_transition]")
{
    Desk desk;
    for (const auto *name : {"a", "b", "c", "d", "e", "f", "g", "h"})
        desk.add(name, 120);
    const bool wasOn = GENERATE(false, true);
    INFO("Shuffle was " << (wasOn ? "on" : "off"));
    if (wasOn)
    {
        REQUIRE_FALSE(desk.room->setShuffle(true));
        desk.turns();
    }
    const auto queue = desk.queue();
    Ai ai(desk);
    ai.chooseFor(queue[4].id, Crossfade, 8);
    REQUIRE(ai.apply().outcome == Outcome::Applied);
    desk.turns();
    // The choice by itself moves nothing.
    CHECK(std::ranges::equal(desk.queue(), queue, {}, &QueueEntry::id, &QueueEntry::id));
    if (wasOn)
        REQUIRE_FALSE(desk.room->setShuffle(false));
    for (int draw = 0; draw < 4; ++draw)
    {
        REQUIRE_FALSE(desk.room->setShuffle(true));
        desk.turns();
        const auto drawn = desk.queue();
        const auto place = std::ranges::find(drawn, queue[4].id, &QueueEntry::id);
        REQUIRE(place != drawn.begin());
        CHECK(std::prev(place)->id == queue[3].id);
        CHECK(place->chosenTransition == ChosenTransition{Crossfade, 8, queue[3].id});
        REQUIRE_FALSE(desk.room->setShuffle(false));
    }
}

TEST_CASE("A choice whose songs the request separates later only waits", "[set_transition]")
{
    Desk desk;
    for (const auto *name : {"a", "b", "c", "d"})
        desk.add(name, 120);
    Ai ai(desk);
    ai.choose("c", Crossfade, 8);
    ai.use("move_in_queue", {{"songId", desk.entry("d").id}, {"afterId", desk.entry("b").id}});
    const auto &draft = *ai.drafts.find(ai.request);
    // The person does not read about a transition that they will not hear.
    CHECK(room::queueChanges(draft.origin(), draft.snapshot(), draft.commands(), desk.room->held()) ==
          std::vector<chat::Change>{{"d", "3º lugar", "2º lugar"}});
    REQUIRE(ai.apply().outcome == Outcome::Applied);
    desk.turns();
    CHECK(desk.order() == "a b d c");
    CHECK(desk.entry("c").chosenTransition == ChosenTransition{Crossfade, 8, desk.entry("b").id});
    CHECK(changeInto(desk, "c") == automatic);
}

TEST_CASE("The AI hears that the person changed the same transition during the request, and undo stays right",
          "[set_transition]")
{
    Desk desk;
    for (const auto *name : {"a", "b", "c", "d"})
        desk.add(name, 120);
    const auto id = [&](const std::string &name) { return desk.entry(name).id; };
    byHand(desk, "b", Cut, 0);
    Ai ai(desk);
    ai.use("move_in_queue", {{"songId", id("d")}, {"afterId", id("b")}});
    const auto moved = ai.commands().size();
    // What the request still has, what now plays, and something else.
    const auto [type, beats] = GENERATE(std::pair{Cut, 0.0}, std::pair{BassSwap, 16.0}, std::pair{Crossfade, 8.0});
    INFO(kNames.at(type));
    SECTION("The person chose another one")
    {
        byHand(desk, "b", BassSwap, 16);
    }
    SECTION("The person put another song between the two")
    {
        REQUIRE_FALSE(desk.room->move(id("c"), id("a")));
        REQUIRE(desk.order() == "a c b d");
    }
    desk.turns();
    const auto before = projectOf(desk);
    const auto text = ai.refusal("b", type, beats);
    INFO(text);
    CHECK(says(text, "mudou durante o pedido"));
    CHECK(says(text, "get_queue"));
    // Trying again would never work.
    CHECK_FALSE(says(text, "Tente de novo"));
    CHECK(ai.commands().size() == moved);
    const auto &draft = *ai.drafts.find(ai.request);
    CHECK(draft.queue() == draft.snapshot().queue);
    // The last thing that the AI did is the move, and there is nothing before it.
    ai.use("undo", {});
    CHECK(ai.commands().empty());
    CHECK(ai.call("undo", {}).isError);
    CHECK(ai.apply().outcome == Outcome::NothingChanged);
    CHECK(projectOf(desk) == before);
}

// All in one step, with a transition into each of them.
void addHundred(Desk &desk)
{
    std::vector<Command> all;
    for (int i = 0; i < 100; ++i)
    {
        const auto name = "s" + std::to_string(i);
        const double bpm = 118 + i % 7;
        desk.tunes[name] = {bpm, analysisOf(name, bpm, 96, Beat::Steady)};
        const auto media = generateId(), entry = generateId();
        desk.names[media] = name;
        all.push_back(
            ImportMediaCommand{media, "media/" + name + ".wav", {}, desk.tunes[name].analysis->durationSamples, name});
        all.push_back(AddToQueueCommand{entry, name + ".wav"});
        all.push_back(LinkQueueEntryCommand{entry, media});
    }
    REQUIRE(desk.bus.executeGroup("Add", all).ok);
    // A few changes at a time.
    desk.turns(60);
    REQUIRE(changeInto(desk, "s99"));
}

TEST_CASE("With 100 songs, set_transition answers in far less than 100 ms", "[set_transition]")
{
    Desk desk;
    addHundred(desk);

    Ai ai(desk);
    std::map<std::string, std::vector<double>> times;
    const auto time = [&](const std::string &what, const std::string &song, TransitionType type, double beats,
                          bool fails = false) {
        const auto arguments = Ai::asked(desk.entry(song).id, type, beats);
        const auto from = std::chrono::steady_clock::now();
        const auto result = ai.call("set_transition", arguments);
        const std::chrono::duration<double, std::milli> taken = std::chrono::steady_clock::now() - from;
        INFO(what << ": " << result.text.substr(0, 200));
        REQUIRE(result.isError == fails);
        times[what].push_back(taken.count());
    };
    for (int round = 0; round < 5; ++round)
    {
        time("the last song", "s99", Crossfade, 8);
        time("refused", "s50", Crossfade, 12, true);
        // From one end of the queue to the other, so that everything after it may change.
        ai.use("move_in_queue", {{"songId", desk.entry("s98").id}, {"afterId", desk.entry("s0").id}});
        time("a song that was moved", "s98", Crossfade, 8);
        for (int i = 0; i < 3; ++i)
            ai.use("undo", {});
    }
    for (auto &[what, taken] : times)
    {
        std::ranges::sort(taken);
        INFO(what << ": from " << taken.front() << " to " << taken.back() << " ms");
        // As in RoomToolsTests.cpp: RNF-05 gives 100 ms, half of it is for the rest of the way, and the fastest of 5 is
        // what the tool costs, also in debug.
        CHECK(taken.front() < 50);
    }
}

// What already was going to play (#464), so that the AI does not say that it changed what stays the same.

struct Planned
{
    Record record;
    double seconds = 0;
    bool chosen = false;
};
Planned plannedFrom(const Json &transition)
{
    const auto type =
        std::ranges::find(kNames, transition["type"].str(), &std::pair<const TransitionType, std::string>::second);
    REQUIRE(type != kNames.end());
    return {
        {type->first, transition["beats"].number()}, transition["seconds"].number(), transition["chosen"].boolean()};
}
// The transition into this song of `next`, or nothing when the AI is not told of any.
std::optional<Planned> plannedInto(const Json &queue, const Id &song)
{
    for (const auto &next : queue["next"].array())
        if (next["id"].str() == song)
            return next.has("transition") ? std::optional(plannedFrom(next["transition"])) : std::nullopt;
    FAIL("Not in next: " << song);
    return {};
}
std::optional<Record> recordOf(const std::optional<Planned> &planned)
{
    return planned ? std::optional(planned->record) : std::nullopt;
}
// The person sees it in the row of the song.
void checkAsOnScreen(const Desk &desk, const std::optional<Planned> &planned, const std::string &name, bool chosen)
{
    INFO("into " << name);
    const auto state = desk.room->state();
    const auto row = std::ranges::find(state.queue, desk.entry(name).id,
                                       [](const room::QueuedSong &queued) { return queued.song.id; });
    REQUIRE(row != state.queue.end());
    // As when the app does not know one of the two yet.
    if (!row->transition)
    {
        CHECK_FALSE(planned);
        return;
    }
    CHECK(recordOf(planned) == std::optional(Record{row->transition->type, row->transition->beats}));
    if (!planned)
        return;
    // They are rounded, and only for reading.
    CHECK(std::abs(planned->seconds - row->transition->seconds) <= 1);
    CHECK(planned->chosen == chosen);
}

TEST_CASE("The AI reads the transition into each next song, as the person sees it, and whether it was chosen",
          "[set_transition][planned]")
{
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.add("c", 122);
    desk.add("far", 90);
    desk.add("loose", 91, 96, Beat::None);
    byHand(desk, "b", Crossfade, 8);
    desk.turns();
    Ai ai(desk);
    auto queue = ai.use("get_queue", {});
    // Nothing leads into the first one.
    CHECK_FALSE(queue["current"].has("transition"));
    CHECK(recordOf(plannedInto(queue, desk.entry("b").id)) == std::optional(Record{Crossfade, 8}));
    CHECK(recordOf(plannedInto(queue, desk.entry("c").id)) == automatic);
    CHECK(recordOf(plannedInto(queue, desk.entry("far").id)) == automaticFar);
    for (const auto *name : {"b", "c", "far", "loose"})
        checkAsOnScreen(desk, plannedInto(queue, desk.entry(name).id), name, name == std::string("b"));

    // Only the songs to come have one.
    desk.playAt(desk.songs()[1].start + 20 * rate);
    queue = ai.use("get_queue", {});
    REQUIRE(queue["current"]["name"].str() == "b");
    CHECK_FALSE(queue["current"].has("transition"));
    CHECK_FALSE(queue["played"].array().at(0).has("transition"));
    checkAsOnScreen(desk, plannedInto(queue, desk.entry("c").id), "c", false);
}

TEST_CASE("The AI is told of no transition while the app does not know the two songs", "[set_transition][planned]")
{
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124, 96, Beat::Steady, false);
    desk.add("c", 118);
    desk.add("d", 122);
    desk.holdFiles = true;
    desk.tunes["x"] = {122, analysisOf("x", 122, 96, Beat::Steady)};
    desk.room->add({"x"});
    desk.turns();
    Ai ai(desk);
    auto queue = ai.use("get_queue", {});
    CHECK_FALSE(plannedInto(queue, desk.entry("b").id));
    CHECK_FALSE(plannedInto(queue, desk.entry("c").id));
    CHECK_FALSE(plannedInto(queue, desk.entry("x").id));
    checkAsOnScreen(desk, plannedInto(queue, desk.entry("d").id), "d", false);

    // Neither is the person.
    for (const auto *name : {"b", "c", "x"})
        checkAsOnScreen(desk, plannedInto(queue, desk.entry(name).id), name, false);

    SECTION("The analysis ends")
    {
        desk.learn({"b"});
        queue = ai.use("get_queue", {});
        CHECK(recordOf(plannedInto(queue, desk.entry("b").id)) == automatic);
        CHECK(recordOf(plannedInto(queue, desk.entry("c").id)) == automatic);
    }
    SECTION("The analysis fails, and the app only plays the two together for a moment")
    {
        desk.tunes.at("b").failed = true;
        desk.learn();
        queue = ai.use("get_queue", {});
        CHECK_FALSE(plannedInto(queue, desk.entry("b").id));
        CHECK_FALSE(plannedInto(queue, desk.entry("c").id));
    }
    for (const auto *name : {"b", "c", "d"})
        checkAsOnScreen(desk, plannedInto(queue, desk.entry(name).id), name, false);
    CHECK_FALSE(plannedInto(queue, desk.entry("x").id));
    desk.holdFiles = false;
}

TEST_CASE("The transitions that the AI reads are the ones of the queue that its request leaves",
          "[set_transition][planned]")
{
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 122);
    desk.add("far", 90);
    desk.add("d", 121);
    byHand(desk, "b", Cut, 0);
    desk.turns();
    const auto b = desk.entry("b").id, far = desk.entry("far").id;
    Ai ai(desk);
    REQUIRE(recordOf(plannedInto(ai.use("get_queue", {}), b)) == std::optional(Record{Cut, 0}));

    // The answer of an edit has the queue too, and may leave the transitions out, but not tell an old one.
    const auto moved = ai.use("move_in_queue", {{"songId", far}, {"afterId", desk.entry("a").id}});
    // Chosen for the pair that is no longer there (ADR 0013).
    CHECK(recordOf(plannedInto(moved, b)) != std::optional(Record{Cut, 0}));
    CHECK(recordOf(plannedInto(ai.use("get_queue", {}), b)) != std::optional(Record{Cut, 0}));
    ai.use("undo", {});
    CHECK(recordOf(plannedInto(ai.use("get_queue", {}), b)) == std::optional(Record{Cut, 0}));
    ai.use("redo", {});
    ai.choose("d", Crossfade, 8);

    const auto read = ai.use("get_queue", {});
    REQUIRE(ai.apply().outcome == Outcome::Applied);
    desk.turns();
    REQUIRE(desk.order() == "a far b d");
    checkAsOnScreen(desk, plannedInto(read, far), "far", false);
    checkAsOnScreen(desk, plannedInto(read, b), "b", false);
    checkAsOnScreen(desk, plannedInto(read, desk.entry("d").id), "d", true);
}

TEST_CASE("The answer of set_transition says what there was before and whether the sound changes",
          "[set_transition][planned]")
{
    struct Case
    {
        double to;
        Record before, asked;
        bool changes;
    };
    const auto [to, before, asked, changes] =
        GENERATE(Case{124, {BassSwap, 16}, {BassSwap, 16}, false}, Case{124, {BassSwap, 16}, {BassSwap, 32}, true},
                 Case{124, {BassSwap, 16}, {Crossfade, 16}, true},
                 // The one that the owner of the project saw.
                 Case{90, {Fade, 4}, {Fade, 4}, false}, Case{90, {Fade, 4}, {Cut, 0}, true});
    INFO("into " << to << " BPM: " << kNames.at(asked.type) << ", " << asked.beats);
    Desk desk;
    desk.add("a", 120);
    desk.add("b", to);
    REQUIRE(changeInto(desk, "b") == std::optional(before));
    Ai ai(desk);
    const auto first = ai.choose("b", asked.type, asked.beats);
    // The one that is already there is not an edit.
    CHECK(ai.commands().empty() == !changes);
    REQUIRE(first.has("before"));
    CHECK(std::optional(plannedFrom(first["before"]).record) == std::optional(before));
    CHECK_FALSE(plannedFrom(first["before"]).chosen);
    CHECK(first["soundChanges"].boolean() == changes);

    // Of the request as it is now, so the same again changes nothing.
    const auto again = ai.choose("b", asked.type, asked.beats);
    CHECK(std::optional(plannedFrom(again["before"]).record) == std::optional(asked));
    CHECK_FALSE(again["soundChanges"].boolean());
    if (changes)
    {
        CHECK(plannedFrom(again["before"]).chosen);
        const auto back = ai.choose("b", before.type, before.beats);
        CHECK(std::optional(plannedFrom(back["before"]).record) == std::optional(asked));
        CHECK(back["soundChanges"].boolean());
    }
}

TEST_CASE("For two songs that the request put together, what there was before is about them",
          "[set_transition][planned]")
{
    const auto addAll = [](Desk &desk) {
        desk.add("a", 120);
        desk.add("b", 122);
        desk.add("far", 90);
    };
    // The same move by the person, to know what the app does there.
    Desk moved;
    addAll(moved);
    REQUIRE_FALSE(moved.room->move(moved.entry("far").id, moved.entry("a").id));
    moved.turns();
    const auto there = changeInto(moved, "b");
    REQUIRE(there);

    Desk desk;
    addAll(desk);
    REQUIRE(changeInto(desk, "b") == automatic);
    REQUIRE(there != automatic);
    Ai ai(desk);
    ai.use("move_in_queue", {{"songId", desk.entry("far").id}, {"afterId", desk.entry("a").id}});
    const auto answer = ai.choose("b", there->type, there->beats);
    REQUIRE(answer.has("before"));
    CHECK(std::optional(plannedFrom(answer["before"]).record) == there);
    CHECK_FALSE(answer["soundChanges"].boolean());
}

TEST_CASE("After a draw, the AI reads only transitions that will play in the new order", "[set_transition][planned]")
{
    Desk desk;
    for (int i = 0; i < 14; ++i)
        desk.add("s" + std::to_string(i), i % 3 == 2 ? 90 : 118 + i % 5, 96, i % 5 == 4 ? Beat::None : Beat::Steady);
    byHand(desk, "s4", Cut, 0);
    desk.turns();
    Ai ai(desk);
    ai.use("set_shuffle", {{"on", true}});
    // More pairs than the app works out at once, so each reading knows some more.
    std::vector<Json> readings;
    for (int i = 0; i < 4; ++i)
        readings.push_back(ai.use("get_queue", {}));
    REQUIRE(ai.apply().outcome == Outcome::Applied);
    desk.turns();
    int told = 0;
    for (const auto &queue : readings)
        for (const auto &next : queue["next"].array())
            if (next.has("transition"))
            {
                ++told;
                const auto name = next["name"].str();
                checkAsOnScreen(desk, plannedFrom(next["transition"]), name, name == "s4");
            }
    CHECK(told > 13);
}

TEST_CASE("The AI also reads the transitions of the songs that are not in the mix yet", "[set_transition][planned]")
{
    Desk limited(false, 3), whole;
    for (auto *desk : {&limited, &whole})
        for (int i = 0; i < 9; ++i)
            desk->add("s" + std::to_string(i), i % 4 == 3 ? 90 : 118 + i);
    REQUIRE_FALSE(changeInto(limited, "s8"));
    Ai ai(limited), other(whole);
    const auto some = ai.use("get_queue", {}), all = other.use("get_queue", {});
    for (int i = 1; i < 9; ++i)
    {
        const auto name = "s" + std::to_string(i);
        INFO(name);
        const auto expected = plannedInto(all, whole.entry(name).id);
        CHECK(expected);
        CHECK(recordOf(plannedInto(some, limited.entry(name).id)) == recordOf(expected));
    }
}

TEST_CASE("With 100 songs and their transitions, get_queue answers in far less than 100 ms",
          "[set_transition][planned]")
{
    Desk desk;
    addHundred(desk);
    Ai ai(desk);
    std::map<std::string, std::vector<double>> times;
    const auto time = [&](const std::string &what, const std::string &tool, const Object &arguments) {
        const auto from = std::chrono::steady_clock::now();
        const auto result = ai.call(tool, arguments);
        const std::chrono::duration<double, std::milli> taken = std::chrono::steady_clock::now() - from;
        REQUIRE_FALSE(result.isError);
        times[what].push_back(taken.count());
        return wire::parse(result.text);
    };
    const Object move{{"songId", desk.entry("s98").id}, {"afterId", desk.entry("s0").id}};
    Json untouched, moved;
    for (int round = 0; round < 5; ++round)
    {
        untouched = time("get_queue", "get_queue", {});
        time("move_in_queue", "move_in_queue", move);
        moved = time("get_queue after a move", "get_queue", {});
        time("undo", "undo", {});
        // Almost every song gets another one before it. RoomToolsTests.cpp has the time of the draw itself.
        ai.use("set_shuffle", {{"on", true}});
        time("get_queue after a draw", "get_queue", {});
        ai.use("undo", {});
    }
    for (auto &[what, taken] : times)
    {
        std::ranges::sort(taken);
        INFO(what << ": from " << taken.front() << " to " << taken.back() << " ms");
        // As above.
        CHECK(taken.front() < 50);
    }
    // Fast because it knows, and not because it leaves them out.
    CHECK(plannedInto(untouched, desk.entry("s99").id));
    CHECK(plannedInto(moved, desk.entry("s50").id));
}

TEST_CASE("A late analysis leaves the three-second change and no time for the usual bass swap",
          "[set_transition][planned][lateAnalysis]")
{
    Desk desk;
    desk.add("a", 120, 96);
    desk.playAt(25 * rate);
    desk.add("c", 122, 96, Beat::Steady, false);
    desk.playAt(41 * rate);
    desk.learn({"c"});
    const auto songs = desk.songs();
    REQUIRE(songs.size() == 2);
    REQUIRE_FALSE(songs[0].transition);
    REQUIRE(songs[0].end - songs[1].start == 3 * rate);
    Ai ai(desk);
    const auto plain = std::optional(Record{Crossfade, 6});
    CHECK(recordOf(plannedInto(ai.use("get_queue", {}), desk.entry("c").id)) == plain);
    SECTION("Asking for the longer change")
    {
        CHECK(says(ai.refusal("c", BassSwap, 16), tooLateForLonger));
    }
    SECTION("Choosing a cut")
    {
        const auto answer = ai.choose("c", Cut, 0);
        REQUIRE(answer.has("before"));
        CHECK(recordOf(plannedFrom(answer["before"])) == plain);
        CHECK(answer["before"]["seconds"].number() == 3);
        CHECK(answer["soundChanges"].boolean());
    }
}

// Moving "far" changes the speed of each song up to "c". The longer chain takes more than one preview.
void addChain(Desk &desk, bool farFirst, int count)
{
    desk.add("s0", 120);
    if (farFirst)
        desk.add("far", 90);
    for (int i = 1; i <= count; ++i)
        desk.add("s" + std::to_string(i), 126);
    desk.add("c", 132);
    if (!farFirst)
        desk.add("far", 90);
    desk.turns(30);
}

TEST_CASE("After a move the AI never reads a transition for a provisional speed",
          "[set_transition][planned][speedChain]")
{
    const bool farFirst = GENERATE(false, true);
    const int count = GENERATE(7, 14);
    CAPTURE(farFirst, count);
    Desk desk;
    addChain(desk, farFirst, count);
    REQUIRE(changeInto(desk, "c") == (farFirst ? automatic : automaticFar));
    const auto plays = farFirst ? automaticFar : automatic;
    Ai ai(desk);
    ai.use("move_in_queue", {{"songId", desk.entry("far").id}, {"afterId", desk.entry(farFirst ? "c" : "s0").id}});
    SECTION("Reading the queue while the app works out the changes")
    {
        const auto first = ai.use("get_queue", {}), second = ai.use("get_queue", {});
        REQUIRE(ai.apply().outcome == Outcome::Applied);
        desk.turns(30);
        REQUIRE(changeInto(desk, "c") == plays);
        for (const auto &entry : first["next"].array())
        {
            const auto name = entry["name"].str();
            CAPTURE(name);
            for (const auto *read : {&first, &second})
                if (const auto planned = plannedInto(*read, desk.entry(name).id))
                    CHECK(recordOf(planned) == changeInto(desk, name));
        }
        CHECK(recordOf(plannedInto(second, desk.entry("c").id)) == plays);
    }
    SECTION("Asking for the bass swap")
    {
        // While the speed is unknown the request must not leave a speculative choice.
        if (count == 14)
            CHECK(says(ai.refusal("c", BassSwap, 16), "calculando"));
        if (farFirst)
            CHECK(says(ai.refusal("c", BassSwap, 16), apart));
        const auto answer = ai.choose("c", plays->type, plays->beats);
        REQUIRE(answer.has("before"));
        CHECK(recordOf(plannedFrom(answer["before"])) == plays);
        CHECK_FALSE(answer["soundChanges"].boolean());
        CHECK(ai.commands().size() == 1);
    }
}

TEST_CASE("A pending choice never brings the old transition back into get_queue",
          "[set_transition][planned][pendingChoices]")
{
    Desk desk;
    const bool longer = GENERATE(false, true);
    for (int i = 0; i < (longer ? 24 : 14); ++i)
        desk.add("s" + std::to_string(i), 120 + i % 3);
    desk.turns(30);
    Ai ai(desk);
    std::vector<std::string> chosen{"s11", "s8", "s3", "s2"};
    if (longer)
        chosen.insert(chosen.begin(), {"s23", "s21", "s19", "s17", "s15", "s13"});
    for (const auto &name : chosen)
        ai.choose(name, Cut, 0);
    const auto read = ai.use("get_queue", {});
    const auto again = ai.use("get_queue", {});
    for (const auto &name : chosen)
    {
        CAPTURE(name);
        CHECK(recordOf(plannedInto(again, desk.entry(name).id)) == std::optional(Record{Cut, 0}));
        if (const auto planned = plannedInto(read, desk.entry(name).id))
        {
            CHECK(recordOf(planned) == std::optional(Record{Cut, 0}));
            CHECK(planned->chosen);
        }
    }
}

TEST_CASE("After a move that was undone, the transition that is there again changes nothing",
          "[set_transition][planned][undoneMove]")
{
    enum class By
    {
        Nobody,
        Ai,
        Person
    };
    const auto by = GENERATE(By::Nobody, By::Ai, By::Person);
    CAPTURE(int(by));
    Desk desk;
    desk.add("a", 124);
    desk.add("b", 130);
    desk.add("c", 130);
    desk.add("far", 90);
    desk.turns(30);
    const auto there = changeInto(desk, "c");
    REQUIRE(there);
    const auto c = desk.entry("c").id;
    const auto secondsOnScreen = [&] {
        const auto state = desk.room->state();
        const auto row =
            std::ranges::find(state.queue, c, [](const room::QueuedSong &queued) { return queued.song.id; });
        REQUIRE(row != state.queue.end());
        return row->transition.value().seconds;
    };
    REQUIRE(secondsOnScreen() == 8);
    // With "far" before them, "b" plays at another speed, and the same beats between "b" and "c" take 7 s.
    if (by == By::Person)
    {
        REQUIRE_FALSE(desk.room->move(desk.entry("far").id, desk.entry("a").id));
        desk.turns();
        REQUIRE(changeInto(desk, "c") == there);
        CHECK(secondsOnScreen() == 7);
        REQUIRE(desk.undo());
        desk.turns();
    }
    Ai ai(desk);
    if (by == By::Ai)
    {
        ai.use("move_in_queue", {{"songId", desk.entry("far").id}, {"afterId", desk.entry("a").id}});
        const auto moved = plannedInto(ai.use("get_queue", {}), c);
        REQUIRE(recordOf(moved) == there);
        CHECK(moved->seconds == 7);
        ai.use("undo", {});
    }
    REQUIRE(changeInto(desk, "c") == there);
    CHECK(secondsOnScreen() == 8);
    const auto told = plannedInto(ai.use("get_queue", {}), c);
    REQUIRE(recordOf(told) == there);
    CHECK(told->seconds == 8);
    const auto answer = ai.choose("c", there->type, there->beats);
    CHECK(answer["before"]["seconds"].number() == 8);
    CHECK_FALSE(answer["soundChanges"].boolean());
    CHECK(ai.commands().empty());
    CHECK_FALSE(desk.entry("c").chosenTransition);
}

TEST_CASE("Between songs that do not line up, the crossfade that is already there changes nothing",
          "[set_transition][planned][plainCrossfade]")
{
    // The record keeps fewer decimals of the beats than the last one has.
    const double bpm = GENERATE(120., 97., 123.45678912345);
    CAPTURE(bpm);
    Desk desk;
    desk.add("a", bpm);
    desk.add("b", 124, 96, Beat::None);
    const auto there = changeInto(desk, "b");
    REQUIRE(there);
    REQUIRE(there->type == Crossfade);
    Ai ai(desk);
    const auto told = plannedInto(ai.use("get_queue", {}), desk.entry("b").id);
    REQUIRE(recordOf(told) == there);
    const auto answer = ai.choose("b", Crossfade, told->record.beats);
    CHECK(answer["before"]["seconds"].number() == 3);
    CHECK_FALSE(answer["soundChanges"].boolean());
    CHECK(ai.commands().empty());
    CHECK_FALSE(desk.entry("b").chosenTransition);
}
} // namespace
