// Acceptance tests of a mashup that the person asks for in the chat (RF-10, RF-12, RF-40, ADR 0012, #507): what they
// read, when it starts, and what becomes of it when they say no. The tools, the draft, the chat and the Sala are the
// real ones. What each tool answers is in mcp/tests/MashupToolsTests.cpp.
#include "Chat.h"
#include "ChatFakes.h"
#include "DraftSession.h"
#include "Json.h"
#include "MashupDesk.h"
#include "QueueEdits.h"
#include "RoomTools.h"
#include "StemModelStatus.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <chrono>
#include <map>
#include <string>
#include <vector>

namespace
{
using namespace deejai;
using State = chat::Turn::State;
using Changes = std::vector<chat::Change>;
using Step = mashup::Mashup::Step;

const std::string making = "Fazer um mashup com a voz de “Maré” e a base de “Lume”",
                  isBusy = "Espere a separação terminar ou cancele para escolher outro par.";

// The chat of an open project whose songs fit with each other, and an agent that the test controls. No separation goes
// beyond half until the test says so.
struct Talk
{
    mashup::Desk desk;
    DraftSession drafts{
        desk.bus, [this](const auto &commands, const auto &after) { return desk.room->assemble(commands, after); },
        [this](const auto &commands, const auto &now) { return room::refit(commands, now, desk.room->held()); }};
    mcp::RoomTools tools{
        {drafts, *desk.room, desk.analyses, [] { return StemModelStatus{.state = StemModelStatus::State::Ready}; }}};
    chat::test::Agent agent;
    std::chrono::steady_clock::time_point now{};
    chat::Chat client{[this] { return now; }, {chat::Agent::Claude}, [](const chat::Preferences &) {}};

    Talk()
    {
        agent.onEvent([this](const agent::Event &event) { client.agentSaid(event); });
        for (const auto *name : {"Maré", "Lume", "Vento"})
            desk.add(name);
        desk.holdSeparating = true;
        client.attach({drafts, tools, *desk.room, agent, [] {}, [] {}}, desk.bus, desk.clock,
                      {"http://127.0.0.1:1111/mcp", "first"});
        agent.settle();
    }

    chat::Turn turn() const
    {
        const auto state = client.state();
        REQUIRE_FALSE(state.turns.empty());
        return state.turns.back();
    }
    // The person writes, and the AI starts to work on it.
    void write(const std::string &text)
    {
        const auto error = client.send({chat::Words{text}});
        INFO((error ? error->message : ""));
        REQUIRE_FALSE(error);
        agent.settle();
        agent.accepting.back()({});
        REQUIRE(turn().state == State::Working);
    }
    void use(const std::string &name, const wire::Object &arguments)
    {
        for (const auto &tool : tools.tools())
            if (tool.name == name)
            {
                const auto result = tool.run(arguments);
                INFO(result.text);
                REQUIRE_FALSE(result.isError);
                return;
            }
        FAIL("No such tool: " << name);
    }
    void askForMashup()
    {
        write("Faz um mashup com a voz de Maré e a base de Lume");
        use("make_mashup", {{"voiceId", desk.id("Maré")}, {"baseId", desk.id("Lume")}});
    }
    // The AI ends its answer.
    void answer()
    {
        client.agentSaid(agent::TurnCompleted{"Pronto."});
    }
};
} // namespace

TEST_CASE("A mashup asked for in the chat starts when the person agrees, and the chat goes on meanwhile",
          "[mashup_request]")
{
    const std::string how = GENERATE("without a question", "accepted", "stopped", "declined", "no answer in time");
    CAPTURE(how);
    Talk talk;
    const bool asksFirst = how != "without a question" && how != "stopped";
    talk.client.setAskFirst(asksFirst);
    talk.askForMashup();
    talk.desk.turns();
    CHECK_FALSE(talk.desk.room->state().mashup);
    // The AI may still answer after that.
    if (how == "stopped")
        REQUIRE_FALSE(talk.client.stop(talk.turn().id));
    talk.answer();
    if (asksFirst)
    {
        const auto offer = talk.turn();
        REQUIRE(offer.state == State::Proposed);
        CHECK(offer.changes == Changes{{.what = making}});
        talk.desk.turns();
        CHECK_FALSE(talk.desk.room->state().mashup);
        if (how == "accepted")
            REQUIRE_FALSE(talk.client.accept(offer.proposal));
        else if (how == "declined")
            REQUIRE_FALSE(talk.client.decline(offer.id));
        else
        {
            talk.now += std::chrono::minutes(2);
            talk.client.tick();
        }
    }
    const std::map<std::string, State> ends{
        {"stopped", State::Stopped}, {"declined", State::Declined}, {"no answer in time", State::Expired}};
    if (const auto end = ends.find(how); end != ends.end())
    {
        CHECK(talk.turn().state == end->second);
        talk.desk.turns();
        CHECK_FALSE(talk.desk.room->state().mashup);
        CHECK(talk.desk.jobs->list().empty());
        return;
    }
    CHECK(talk.turn().state == State::Done);
    CHECK(talk.desk.waitStep(Step::Separating).voice == "Maré");
    talk.write("Como está o mashup?");
    talk.answer();
    CHECK(talk.turn().state == State::Done);
    talk.desk.holdSeparating = false;
    CHECK(talk.desk.waitEnd().text == "Mashup adicionado entre “Maré” e “Lume”.");
}

TEST_CASE("When the mashup can no longer start, the person reads why in the chat", "[mashup_request]")
{
    // What the same request did to the queue stays.
    const bool alsoMoves = GENERATE(false, true);
    CAPTURE(alsoMoves);
    Talk talk;
    talk.askForMashup();
    if (alsoMoves)
        talk.use("move_in_queue", {{"songId", talk.desk.id("Vento")}});
    // Before the AI ends its answer.
    REQUIRE_FALSE(talk.desk.room->makeMashup(talk.desk.id("Lume"), talk.desk.id("Vento")));
    talk.answer();
    const auto turn = talk.turn();
    if (alsoMoves)
    {
        CHECK(turn.state == State::Done);
        CHECK(turn.answer == "Pronto.\n\nNão foi possível: " + making + ". " + isBusy);
        CHECK(talk.desk.names() == mashup::Names{"Maré", "Vento", "Lume"});
    }
    else
    {
        CHECK(turn.state == State::Failed);
        CHECK(turn.problem.value_or(chat::Problem{}).text == isBusy);
    }
    CHECK(talk.desk.waitStep(Step::Separating).voice == "Lume");
}

TEST_CASE("While the AI looks for pairs, the person reads that it checks the songs", "[mashup_request]")
{
    Talk talk;
    talk.write("Que mashups combinam aqui?");
    talk.client.agentSaid(agent::ToolCall{"1", "suggest_mashups"});
    CHECK(talk.turn().activity == "Conferindo as músicas");
}
