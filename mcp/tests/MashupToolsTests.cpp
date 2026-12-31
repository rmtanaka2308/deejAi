// Acceptance tests of the tools with which the AI suggests, starts, follows and cancels a mashup (RF-10, RF-21, RF-40,
// RNF-05, RNF-06, ADR 0012, #507). The desk is the one where the person clicks, so the two can be compared. How a call
// comes through the server is in RoomToolsTests.cpp, and what the person reads in the chat is in
// chat/tests/MashupRequestTests.cpp.
#include "DraftSession.h"
#include "Json.h"
#include "MashupDesk.h"
#include "QueueEdits.h"
#include "RoomTools.h"
#include "Server.h"
#include "StemModelStatus.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::mashup;
using wire::Json;
using wire::Object;
using Step = Mashup::Step;
using Pairs = std::vector<Names>;

// In most of these tests the two songs are in a row (#536).
const std::string isReady = "Mashup adicionado entre “Maré” e “Lume”.", newSong = "Voz de Maré com a base de Lume",
                  cancelling = "Cancelar o mashup",
                  isBusy = "Espere a separação terminar ou cancele para escolher outro par.",
                  apart = "As velocidades são distantes, e as batidas brigariam.",
                  isFull = "Por enquanto, a fila aceita até 100 músicas.";
// About the two songs of a mashup that is on its way, and about a repeated one (#595).
const std::string isParted = "“Maré” e “Lume” não estão mais em seguida. O mashup ficou fora da fila.",
                  isRepeated = "Já existe um mashup com a voz de “Maré” e a base de “Lume” na fila. Use esse ou tire-o "
                               "da fila antes de fazer outro.",
                  inARow = "Os dois mashups são das mesmas músicas e tocariam um após o outro. Escolha outro lugar.";

// What the person reads about what the AI asked for.
std::string making(const std::string &voice, const std::string &base)
{
    return "Fazer um mashup com a voz de “" + voice + "” e a base de “" + base + "”";
}
// The same when the two are not in a row.
std::string makingInARow(const std::string &voice, const std::string &base)
{
    return making(voice, base) + ", levando “" + base + "” para depois de “" + voice + "”";
}

// The requests to the AI on the desk, put together as the app does it (app/ChatHost.cpp). The first one is open.
struct Ai
{
    Desk &desk;
    StemModelStatus model{.state = StemModelStatus::State::Ready};
    DraftSession drafts;
    mcp::RoomTools tools;
    std::map<std::string, mcp::Tool> byName;
    Id request;
    // Of the last one that ended.
    DraftSession::Outcome outcome = DraftSession::Outcome::Gone;
    // Why the project did not take it.
    std::string whyNot;

    explicit Ai(Desk &d)
        : desk(d),
          drafts(
              d.bus, [&d](const auto &commands, const auto &after) { return d.room->assemble(commands, after); },
              [&d](const auto &commands, const auto &now) { return room::refit(commands, now, d.room->held()); }),
          tools({drafts, *d.room, d.analyses, [this] { return model; }})
    {
        for (auto &tool : tools.tools())
            byName.emplace(tool.name, tool);
        ask();
    }
    Ai(const Ai &) = delete;
    Ai &operator=(const Ai &) = delete;

    void ask()
    {
        request = drafts.open("Pedido").value();
        tools.begin(request);
    }
    std::string call(const std::string &tool, const Object &arguments, bool fails)
    {
        INFO("The tool " << tool);
        const auto found = byName.find(tool);
        REQUIRE(found != byName.end());
        const auto result = found->second.run(arguments);
        INFO(result.text);
        REQUIRE(result.isError == fails);
        // Neither where a file is nor its hash (RNF-06).
        CHECK(result.text.find("media/") == std::string::npos);
        CHECK(result.text.find("hash-") == std::string::npos);
        return result.text;
    }
    Json use(const std::string &tool, const Object &arguments = {})
    {
        return wire::parse(call(tool, arguments, false));
    }
    std::string refusal(const std::string &tool, const Object &arguments = {})
    {
        return call(tool, arguments, true);
    }
    Object pair(const std::string &voice, const std::string &base) const
    {
        return {{"voiceId", desk.id(voice)}, {"baseId", desk.id(base)}};
    }
    // The request ends, and what it asked for enters the project.
    mcp::RoomTools::Ending apply()
    {
        mcp::RoomTools::Ending ending;
        const auto end = [&](const DraftSession::Answer &answer) {
            outcome = answer.outcome;
            whyNot = answer.error ? answer.error->message : "";
            ending = tools.end(outcome);
        };
        drafts.apply(request, end, tools.played());
        desk.turns();
        return ending;
    }
};

Pairs pairsIn(const Json &answer)
{
    Pairs pairs;
    for (const auto &pair : answer["pairs"].array())
        pairs.push_back({pair["voiceId"].str(), pair["voice"].str(), pair["baseId"].str(), pair["base"].str(),
                         pair["reason"].str()});
    return pairs;
}
// The same, in the choice that the person has open.
Pairs pairsOnScreen(const Desk &desk)
{
    const auto now = desk.room->state().mashup;
    REQUIRE(now);
    REQUIRE(now->step == Step::Choosing);
    const auto queue = desk.bus.snapshot().queue;
    const auto nameOf = [&](const Id &id) {
        const auto name = std::ranges::find(queue, id, &QueueEntry::id)->fileName;
        return name.substr(0, name.rfind('.'));
    };
    Pairs pairs;
    for (const auto &pair : now->pairs)
        pairs.push_back({pair.voice, nameOf(pair.voice), pair.base, nameOf(pair.base), pair.reason});
    return pairs;
}

// All that anyone sees of a mashup that starts now, and what it leaves in the project.
Names follow(Desk &desk)
{
    Names seen;
    const auto look = [&](Step step, const std::string &name) {
        const auto now = desk.waitStep(step);
        seen.push_back(name + ": " + now.voice + ", " + now.base + ", " + std::to_string(now.progress));
    };
    look(Step::Separating, "separating");
    desk.holdSeparating = false;
    look(Step::Building, "building");
    desk.holdBuilding = false;
    const auto end = desk.waitEnd();
    seen.push_back(end.text + (end.canUndo ? " It can be undone." : ""));
    for (const auto &entry : desk.bus.snapshot().queue)
        seen.push_back(entry.fileName + (entry.fixed ? ", in a place that the app does not change" : ""));
    for (const auto &job : desk.jobs->list())
        seen.push_back("a job of kind " + std::to_string(static_cast<int>(job.kind)));
    return seen;
}
} // namespace

TEST_CASE("The AI reads the pairs that fit and why, as the screen has them, and nothing opens nor starts",
          "[mashup_tools]")
{
    Desk desk;
    desk.add("Maré");
    desk.add("Lume", {.key = "8B"});
    desk.add("Farol", {.bpm = 124});
    desk.add("Lento", {.bpm = 90});
    desk.add("Vento", {.analysis = Known::Pending});
    desk.add("Muda", {.analysis = Known::Failed});
    desk.holdReading = true;
    desk.addFile("Nova");
    const auto jobs = desk.jobs->list().size();
    Ai ai(desk);

    const auto answer = ai.use("suggest_mashups");
    CHECK_FALSE(desk.room->state().mashup);
    // "Vento" and "Nova" may still bring other pairs, but "Muda" never will.
    CHECK(answer["stillAnalyzing"].number() == 2);
    desk.room->chooseMashup();
    const auto shown = pairsOnScreen(desk);
    REQUIRE(shown.size() == 4);
    CHECK(pairsIn(answer) == shown);

    // The choice that the person has open stays as it is.
    CHECK(pairsIn(ai.use("suggest_mashups")) == shown);
    ai.apply();
    CHECK(pairsOnScreen(desk) == shown);
    CHECK(desk.jobs->list().size() == jobs);
}

TEST_CASE("The pairs are of the songs that the request leaves in the queue, and also there one can start",
          "[mashup_tools]")
{
    Desk desk;
    desk.add("Maré");
    desk.add("Lume");
    const auto lume = desk.media("Lume");
    Ai ai(desk);
    REQUIRE(pairsIn(ai.use("suggest_mashups")).size() == 2);

    ai.use("remove_from_queue", {{"songId", desk.id("Lume")}});
    // To have no pair is an answer too.
    const auto alone = ai.use("suggest_mashups");
    CHECK(pairsIn(alone).empty());
    CHECK(alone["stillAnalyzing"].number() == 0);

    const auto again = ai.use("add_to_queue", {{"mediaId", lume}})["songId"].str();
    const auto pairs = pairsIn(ai.use("suggest_mashups"));
    REQUIRE(pairs.size() == 2);
    for (const auto &pair : pairs)
        CHECK(std::ranges::count(pair, again) == 1);
    ai.use("make_mashup", {{"voiceId", desk.id("Maré")}, {"baseId", again}});
    CHECK_FALSE(ai.apply().error);
    CHECK(desk.waitEnd().text == isReady);
    CHECK(desk.names() == Names{"Maré", newSong, "Lume"});
}

TEST_CASE("A song that played and comes back to the queue is in the pairs with its new place", "[mashup_tools]")
{
    Desk desk;
    for (const auto *name : {"Maré", "Lume", "Farol"})
        desk.add(name);
    // "Lume" plays alone.
    desk.playAt(70);
    REQUIRE(desk.room->state().playback->song.name == "Lume");
    const auto old = desk.id("Maré"), farol = desk.id("Farol");
    Ai ai(desk);
    const auto back = ai.use("add_to_queue", {{"songId", old}})["songId"].str();
    REQUIRE(back != old);
    // The lists no longer show the old one, so the AI could not tell which song it is (ADR 0014). The voice of "Lume"
    // would be late for any other song, and its base cannot go to after another one while it plays (#536).
    std::set<std::pair<Id, Id>> found;
    for (const auto &pair : pairsIn(ai.use("suggest_mashups")))
        found.insert({pair[0], pair[2]});
    CHECK(found == std::set<std::pair<Id, Id>>{{farol, back}, {back, farol}});
}

TEST_CASE("The pairs of songs in a row come first, but not when there would be no time to make the mashup",
          "[mashup_tools]")
{
    Desk desk;
    // Four minutes, and then another that is closer to a song that is far from it.
    desk.add("Farol", {.beats = 480});
    desk.add("Vento", {.bpm = 124});
    desk.add("Maré");
    Ai ai(desk);
    const auto pairs = [&] {
        const auto found = pairsIn(ai.use("suggest_mashups"));
        desk.room->chooseMashup();
        CHECK(pairsOnScreen(desk) == found);
        desk.room->cancelMashup();
        Pairs names;
        for (const auto &pair : found)
            names.push_back({pair[1], pair[3]});
        return names;
    };
    const Names soonest{"Farol", "Vento"}, next{"Vento", "Maré"};
    desk.playAt(5);
    auto found = pairs();
    REQUIRE(found.size() == 4);
    CHECK(found[0] == soonest);
    CHECK(found[1] == next);

    // The voice would go on from 3 min 36 s.
    desk.playAt(130);
    found = pairs();
    CHECK(found.front() == next);
    CHECK(std::ranges::count(found, soonest) == 0);
    // The person may still try, and the app says so when it is late.
    ai.use("make_mashup", ai.pair("Farol", "Vento"));
    CHECK_FALSE(ai.apply().error);
    CHECK(desk.waitEnd().text == "Mashup adicionado entre “Farol” e “Vento”.");
    desk.finishJobs();
    CHECK(desk.names() == Names{"Farol", "Voz de Farol com a base de Vento", "Vento", "Maré"});
    // Nor again, once it is there.
    ai.ask();
    CHECK(std::ranges::count(pairs(), soonest) == 0);
}

TEST_CASE("A pair whose mashup is in the queue is not proposed until that one leaves, and no mashup is part of a pair",
          "[mashup_tools]")
{
    Desk desk;
    // Long enough for its base to come before its voice goes on in another mashup.
    desk.add("Maré", {.beats = 240});
    desk.add("Lume");
    const auto pairs = [&] {
        Ai ai(desk);
        const auto answer = ai.use("suggest_mashups");
        CHECK(answer["stillAnalyzing"].number() == 0);
        const auto found = pairsIn(answer);
        desk.room->chooseMashup();
        CHECK(pairsOnScreen(desk) == found);
        desk.room->cancelMashup();
        std::set<Names> names;
        for (const auto &pair : found)
            names.insert({pair[1], pair[3]});
        return names;
    };
    const Names pair{"Maré", "Lume"}, inverse{"Lume", "Maré"};
    const std::string inverseSong = "Voz de Lume com a base de Maré";
    const std::set<Names> both{pair, inverse};
    REQUIRE(pairs() == both);

    // Between the two, which now only play in this order. The analysis of the mashup is not something to wait for.
    desk.make("Maré", "Lume");
    REQUIRE(desk.names() == Names{"Maré", newSong, "Lume"});
    CHECK(pairs().empty());
    desk.learnNew(newSong);
    CHECK(pairs().empty());
    // Away from them it is a song like the others, and the two are free for the inverse.
    REQUIRE(desk.bus.execute(MoveInQueueCommand{desk.id(newSong), desk.id("Lume"), true}).ok);
    desk.turns();
    CHECK(pairs() == std::set{inverse});
    desk.make("Lume", "Maré");
    REQUIRE(desk.names() == Names{"Lume", inverseSong, "Maré", newSong});
    desk.learnNew(inverseSong);
    CHECK(pairs().empty());

    // Taking back the one that was made last, and then the order that it asked for.
    REQUIRE(desk.undo());
    CHECK(desk.names() == Names{"Lume", "Maré", newSong});
    CHECK(pairs() == std::set{inverse});
    REQUIRE(desk.undo());
    CHECK(desk.names() == Names{"Maré", "Lume", newSong});
    CHECK(pairs() == std::set{inverse});
    REQUIRE(desk.bus.execute(RemoveFromQueueCommand{desk.id(newSong)}).ok);
    desk.turns();
    CHECK(pairs() == both);
}

TEST_CASE("A pair whose mashup is in the queue is not proposed with another file of the same music either",
          "[mashup_tools]")
{
    Desk desk;
    desk.add("Maré");
    desk.add("Lume");
    desk.make("Maré", "Lume");
    desk.addAgain("Maré");
    REQUIRE(desk.bus.execute(RemoveFromQueueCommand{desk.id("Maré")}).ok);
    desk.turns();
    Ai ai(desk);
    const auto pairs = pairsIn(ai.use("suggest_mashups"));
    REQUIRE(pairs.size() == 1);
    CHECK(pairs.front()[1] == "Lume");
}

TEST_CASE("A mashup cannot be made of another one, by hand nor by the AI", "[mashup_tools]")
{
    Desk desk;
    desk.add("Maré");
    desk.add("Lume");
    desk.make("Maré", "Lume");
    const auto why = "“" + newSong + "” já é um mashup. Escolha uma música que não seja um.";
    const auto check = [&] {
        for (const auto &[voice, base] : {std::pair{newSong, std::string("Lume")}, {std::string("Lume"), newSong}})
        {
            CAPTURE(voice);
            const auto byHand = desk.room->makeMashup(desk.id(voice), desk.id(base));
            REQUIRE(byHand);
            CHECK(byHand->message == why);
            Ai ai(desk);
            CHECK(ai.refusal("make_mashup", ai.pair(voice, base)).find(why) != std::string::npos);
        }
        CHECK_FALSE(desk.room->state().mashup);
    };
    // Whether or not the app knows its rhythm by then.
    check();
    desk.learnNew(newSong);
    check();
}

TEST_CASE("A mashup asked for in the chat goes as with the button, and the chat goes on meanwhile", "[mashup_tools]")
{
    Desk byHand, desk;
    for (auto *each : {&byHand, &desk})
    {
        each->add("Maré");
        each->add("Lume");
        each->holdSeparating = each->holdBuilding = true;
    }
    REQUIRE_FALSE(byHand.room->makeMashup(byHand.id("Maré"), byHand.id("Lume")));
    const auto expected = follow(byHand);

    const auto before = desk.bus.snapshot();
    Ai ai(desk);
    const auto answer = ai.use("make_mashup", ai.pair("Maré", "Lume"));
    CHECK(answer["voice"].str() == "Maré");
    CHECK(answer["base"].str() == "Lume");
    CHECK(answer["reason"].str() == "Mesmo ritmo e tom.");
    // Only when the request ends, because until then the person can still say no (ADR 0012).
    desk.turns();
    CHECK_FALSE(desk.room->state().mashup);
    CHECK(desk.jobs->list().empty());
    CHECK(ai.tools.pending() == Names{making("Maré", "Lume")});

    const auto ending = ai.apply();
    CHECK_FALSE(ending.error);
    CHECK(ending.happened == Names{making("Maré", "Lume")});
    CHECK(desk.bus.snapshot() == before);
    // Another request does not wait for it.
    desk.waitStep(Step::Separating);
    REQUIRE(ai.drafts.canOpen() == DraftSession::Opening::Free);
    ai.ask();
    ai.use("get_queue");
    CHECK_FALSE(ai.apply().error);
    CHECK(follow(desk) == expected);
    // They are in a row (#536).
    CHECK(desk.names() == Names{"Maré", newSong, "Lume"});
}

// The owner of the project decided on 31/12/2026 that every new mashup plays between its two songs (ADR 0016).
TEST_CASE("When the base is somewhere else in the queue, the AI reads that it moves, and it moves with the request",
          "[mashup_tools]")
{
    const bool hasEdits = GENERATE(false, true);
    CAPTURE(hasEdits);
    Desk desk;
    for (const auto *name : {"Maré", "Farol", "Lume", "Vento"})
        desk.add(name);
    const auto before = desk.bus.snapshot();
    desk.holdSeparating = true;
    Ai ai(desk);
    if (hasEdits)
        ai.use("remove_from_queue", {{"songId", desk.id("Vento")}});
    CHECK_FALSE(ai.use("make_mashup", ai.pair("Maré", "Farol")).has("movesBase"));
    const auto answer = ai.use("make_mashup", ai.pair("Maré", "Lume"));
    REQUIRE(answer.has("movesBase"));
    CHECK(answer["movesBase"].boolean());
    REQUIRE_FALSE(ai.tools.pending().empty());
    CHECK(ai.tools.pending().back() == makingInARow("Maré", "Lume"));
    // Like the mashup itself, only when the request ends.
    CHECK(desk.bus.snapshot() == before);

    const auto ending = ai.apply();
    CHECK_FALSE(ending.error);
    CHECK(ending.madeStep != hasEdits);
    desk.waitStep(Step::Separating);
    CHECK(desk.names() == (hasEdits ? Names{"Maré", "Lume", "Farol"} : Names{"Maré", "Lume", "Farol", "Vento"}));
    // One undo takes back all that the request changed so far. The two are apart again, so the mashup stays out.
    REQUIRE(desk.undo());
    CHECK(desk.bus.snapshot() == before);
    desk.holdSeparating = false;
    CHECK(desk.waitEnd().text == isParted);
    CHECK(desk.bus.snapshot() == before);
}

TEST_CASE("The AI passes on where the person wants the mashup to end, and that they want a short one", "[mashup_tools]")
{
    Desk desk;
    desk.add("Maré");
    desk.add("Lume");
    Ai ai(desk);
    const auto asking = [&](Object limits) {
        limits.merge(ai.pair("Maré", "Lume"));
        return limits;
    };
    CHECK(
        ai.refusal("make_mashup", asking({{"voiceEndSeconds", 20}})) ==
        "Até o ponto escolhido de “Maré” não há 20 segundos que sirvam para um mashup. Escolha um ponto mais adiante.");
    CHECK(ai.refusal("make_mashup", asking({{"voiceEndSeconds", 500}, {"short", true}})) ==
          "O ponto escolhido para terminar o mashup fica fora de “Maré”. Escolha outro.");
    CHECK(ai.tools.pending().empty());

    ai.use("make_mashup", asking({{"voiceEndSeconds", 36.5}, {"short", true}}));
    CHECK_FALSE(ai.apply().error);
    CHECK(desk.waitEnd().text == isReady);
    const auto media = desk.bus.snapshot().media;
    const auto recipe = std::ranges::find(media, desk.media(newSong), &MediaItem::id)->mashup.value();
    // The last bar until there, and the least that a mashup lasts.
    CHECK(recipe.voice.endSample == std::llround(36.24 * rate));
    CHECK(recipe.voice.endSample - recipe.voice.startSample == 20 * rate);
}

TEST_CASE("In automatic mode the app chooses the passage of each mashup, so the AI cannot ask for another",
          "[mashup_tools]")
{
    Desk desk;
    desk.add("Maré");
    desk.add("Lume");
    Ai ai(desk);
    mcp::RoomTools::Restrictions restrictions;
    restrictions.automatic = true;
    ai.tools.begin(ai.request, restrictions);
    for (const Object &limit : {Object{{"voiceEndSeconds", 36.5}}, Object{{"short", true}}})
    {
        auto asked = limit;
        asked.merge(ai.pair("Maré", "Lume"));
        CHECK(ai.refusal("make_mashup", asked).find("o app escolhe o trecho") != std::string::npos);
    }
    CHECK(ai.tools.pendingMashups().empty());
    auto asked = ai.pair("Maré", "Lume");
    asked.emplace("short", false);
    ai.use("make_mashup", asked);
    CHECK(ai.tools.pendingMashups().size() == 1);
}

TEST_CASE("Until the request ends, the AI can change the songs of the mashup or give it up", "[mashup_tools]")
{
    Desk desk;
    desk.add("Maré");
    desk.add("Lume");
    desk.add("Farol", {.bpm = 124});
    desk.add("Lento", {.bpm = 90});
    desk.holdSeparating = true;
    Ai ai(desk);
    ai.use("make_mashup", ai.pair("Maré", "Lume"));
    const auto starts = [&](const std::string &voice, const std::string &base, bool inARow = true) {
        CHECK(ai.tools.pending() == Names{(inARow ? making : makingInARow)(voice, base)});
        CHECK_FALSE(ai.apply().error);
        const auto now = desk.waitStep(Step::Separating);
        CHECK(now.voice == voice);
        CHECK(now.base == base);
    };

    SECTION("Another base")
    {
        ai.use("make_mashup", ai.pair("Maré", "Farol"));
        starts("Maré", "Farol", false);
        CHECK(desk.names() == Names{"Maré", "Farol", "Lume", "Lento"});
    }
    SECTION("Another voice")
    {
        ai.use("make_mashup", ai.pair("Farol", "Lume"));
        starts("Farol", "Lume", false);
        CHECK(desk.names() == Names{"Maré", "Farol", "Lume", "Lento"});
    }
    SECTION("A pair that does not fit takes nothing away")
    {
        CHECK(ai.refusal("make_mashup", ai.pair("Maré", "Lento")) == apart);
        starts("Maré", "Lume");
    }
    SECTION("It is no change of the queue for `undo` to take back")
    {
        CHECK(ai.refusal("undo") == "Nada para desfazer.");
        starts("Maré", "Lume");
    }
    SECTION("It gives up")
    {
        const auto answer = ai.use("cancel_mashup");
        CHECK(answer["voice"].str() == "Maré");
        CHECK(answer["base"].str() == "Lume");
        CHECK(ai.tools.pending().empty());
        CHECK_FALSE(ai.apply().error);
        CHECK_FALSE(desk.room->state().mashup);
        CHECK(desk.jobs->list().empty());
    }
}

TEST_CASE("The AI reads how the mashup goes and how it ended, whoever started it", "[mashup_tools]")
{
    const auto [ending, told] = GENERATE(
        table<std::string, std::string>({{"done", isReady},
                                         {"failed", "Não foi possível guardar o mashup. Libere espaço no disco e tente "
                                                    "de novo."},
                                         {"cancelled", "Mashup cancelado"}}));
    CAPTURE(ending);
    Desk desk;
    desk.add("Maré");
    desk.add("Lume");
    desk.holdSeparating = desk.holdBuilding = true;
    Ai ai(desk);
    CHECK_FALSE(ai.use("get_queue").has("mashup"));
    // The choice is only for the screen.
    desk.room->chooseMashup();
    CHECK_FALSE(ai.use("get_queue").has("mashup"));

    const auto read = [&] {
        const auto queue = ai.use("get_queue");
        REQUIRE(queue.has("mashup"));
        CHECK(queue["mashup"]["voice"].str() == "Maré");
        CHECK(queue["mashup"]["base"].str() == "Lume");
        return queue["mashup"];
    };
    REQUIRE_FALSE(desk.room->makeMashup(desk.id("Maré"), desk.id("Lume")));
    const auto separating = desk.waitStep(Step::Separating);
    CHECK(read()["step"].str() == "separating");
    CHECK(read()["progress"].number() == separating.progress);
    desk.holdSeparating = false;
    const auto building = desk.waitStep(Step::Building);
    CHECK(read()["step"].str() == "building");
    CHECK(read()["progress"].number() == building.progress);

    if (ending == "cancelled")
        desk.room->cancelMashup();
    desk.failBuilding = ending == "failed";
    desk.holdBuilding = false;
    const auto notice = desk.waitEnd();
    REQUIRE(notice.text == told);
    // Also after the person read the notice and closed it.
    desk.room->dismissNotice(notice.id);
    desk.turns();
    CHECK(read()["step"].str() == ending);
    CHECK(read()["message"].str() == told);
    CHECK_FALSE(read().has("progress"));
    // Without the new song in the queue, it would be wrong to say that it is there.
    if (ending == "done")
    {
        REQUIRE(desk.undo());
        CHECK_FALSE(ai.use("get_queue").has("mashup"));
    }
}

TEST_CASE("The mashup that the AI cancels stops when the request ends, and leaves nothing in the project",
          "[mashup_tools]")
{
    const auto step = GENERATE(Step::Separating, Step::Building);
    CAPTURE(static_cast<int>(step));
    Desk desk;
    desk.add("Maré");
    desk.add("Lume");
    const auto before = desk.bus.snapshot();
    const auto revision = desk.bus.revision();
    const auto files = desk.files();
    desk.holdSeparating = step == Step::Separating;
    desk.holdBuilding = true;
    Ai ai(desk);
    CHECK(ai.refusal("cancel_mashup") == "Nenhum mashup está sendo feito.");
    ai.use("make_mashup", ai.pair("Maré", "Lume"));
    CHECK_FALSE(ai.apply().error);
    desk.waitStep(step);

    ai.ask();
    const auto answer = ai.use("cancel_mashup");
    CHECK(answer["voice"].str() == "Maré");
    CHECK(answer["base"].str() == "Lume");
    CHECK(ai.tools.pending() == Names{cancelling});
    desk.turns();
    CHECK(desk.room->state().mashup);

    const auto ending = ai.apply();
    CHECK_FALSE(ending.error);
    CHECK(ending.happened == Names{cancelling});
    CHECK(desk.waitEnd().text == (step == Step::Separating ? "Separação cancelada" : "Mashup cancelado"));
    desk.finishJobs();
    CHECK(desk.bus.snapshot() == before);
    CHECK(desk.bus.revision() == revision);
    CHECK(desk.files() == files);
}

// It could only play before a song that is still to come, so there is nothing to wait for (ADR 0010, ADR 0016).
TEST_CASE("The end of the queue does not wait for a mashup, which is then late", "[mashup_tools][mashupWait]")
{
    const bool isCancelled = GENERATE(false, true);
    CAPTURE(isCancelled);
    Desk desk;
    desk.add("Maré");
    desk.add("Lume");
    desk.holdBuilding = true;
    Ai ai(desk);
    ai.use("make_mashup", ai.pair("Maré", "Lume"));
    REQUIRE_FALSE(ai.apply().error);
    desk.waitStep(Step::Building);
    const auto before = desk.bus.snapshot();
    // Past the end of both 48-second songs, even without a transition.
    desk.playAt(100);
    CHECK(desk.clock.now.state != Transport::State::playing);
    CHECK(desk.room->state().playback->state != Transport::State::playing);
    CHECK(desk.room->state().notices.empty());
    if (isCancelled)
    {
        ai.ask();
        ai.use("cancel_mashup");
        REQUIRE_FALSE(ai.apply().error);
    }
    desk.holdBuilding = false;
    CHECK(desk.waitEnd().text ==
          (isCancelled ? "Mashup cancelado" : "“Maré” já passou do ponto em que o mashup entraria."));
    CHECK(desk.room->state().notices.size() == 1);
    CHECK(desk.room->state().playback->state != Transport::State::playing);
    CHECK(desk.clock.now.state != Transport::State::playing);
    CHECK(desk.bus.snapshot() == before);
}

// The song goes on from one to the other, so there is nothing to choose (#536).
TEST_CASE("Around a mashup that joins two songs nobody can choose a transition, and everyone reads why",
          "[mashup_tools]")
{
    const std::string goesOn = "O mashup liga as duas músicas sem troca.";
    Desk desk;
    for (const auto *name : {"Maré", "Lume", "Farol"})
        desk.add(name);
    REQUIRE_FALSE(desk.room->makeMashup(desk.id("Maré"), desk.id("Lume")));
    CHECK(desk.waitEnd().text == isReady);
    desk.turns();
    REQUIRE(desk.names() == Names{"Maré", newSong, "Lume", "Farol"});

    // After the current one, which is the first of the four.
    const auto onScreen = desk.room->state().queue;
    REQUIRE(onScreen.size() == 3);
    Ai ai(desk);
    const auto read = ai.use("get_queue");
    const auto next = read["next"].array();
    REQUIRE(next.size() == 3);
    for (const std::size_t i : {0, 1})
    {
        CAPTURE(i);
        const auto &song = onScreen[i].song.id;
        CHECK_FALSE(onScreen[i].transition);
        CHECK(onScreen[i].transitionBlocked == goesOn);
        const auto error = desk.room->editTransition(song);
        if (i == 0)
        {
            REQUIRE(error);
            CHECK(error->message == goesOn);
        }
        else
        {
            // Editing the song after a bridge opens the pair's editor so the person can return to a common transition
            // (#554).
            CHECK_FALSE(error);
            desk.room->cancelTransition();
        }
        CHECK(next[i]["id"].str() == song);
        CHECK_FALSE(next[i].has("transition"));
        const auto refusal = ai.refusal("set_transition", {{"songId", song}, {"type", "cut"}});
        CHECK(refusal.find(goesOn) != std::string::npos);
    }
    // The next change is one like any other.
    CHECK(onScreen[2].transition);
    CHECK_FALSE(onScreen[2].transitionBlocked);
    CHECK(next[2].has("transition"));
}

TEST_CASE("When a finished mashup cannot be imported, only a pending song keeps the wait", "[mashup_tools][mashupWait]")
{
    const bool reading = GENERATE(false, true);
    CAPTURE(reading);
    Desk desk;
    desk.add("Maré");
    desk.add("Lume");
    desk.holdBuilding = true;
    Ai ai(desk);
    ai.use("make_mashup", ai.pair("Maré", "Lume"));
    REQUIRE_FALSE(ai.apply().error);
    desk.waitStep(Step::Building);
    if (reading)
    {
        desk.holdReading = true;
        desk.addFile("Nova");
    }
    desk.playAt(100);
    const auto notices = desk.room->state().notices;
    REQUIRE(notices.size() == (reading ? 1 : 0));
    if (reading)
        CHECK(notices.front().text == "A próxima música ainda está sendo lida. O som volta sozinho.");
    // The render writes to the cache, but the import cannot create the media directory.
    REQUIRE(std::ofstream(desk.folder / "media").good());
    desk.holdBuilding = false;
    CHECK(desk.waitEnd().tone == room::Notice::Tone::Error);
    const auto now = desk.room->state();
    CHECK((now.playback->state == Transport::State::playing) == reading);
    CHECK(desk.clock.now.state != Transport::State::playing);
    REQUIRE(now.notices.size() == (reading ? 2 : 1));
    if (reading)
    {
        CHECK(now.notices.front() == notices.front());
        desk.holdReading = false;
        REQUIRE(desk.waitUntil([&] { return desk.clock.now.state == Transport::State::playing; }));
    }
}

TEST_CASE("A pair that will not do comes back with the reason, for the AI to pass on, and nothing starts",
          "[mashup_tools]")
{
    Desk desk;
    desk.add("Maré");
    desk.add("Lume");
    desk.add("Maré de novo", {.sound = "Maré"});
    desk.add("Lento", {.bpm = 90});
    desk.add("Outro tom", {.key = "5B"});
    desk.add("Sem tom", {.key = ""});
    desk.add("Solto", {.beat = Beat::None});
    desk.add("Curto", {.beats = 32});
    desk.add("Vento", {.analysis = Known::Pending});
    desk.add("Muda", {.analysis = Known::Failed});
    desk.holdReading = true;
    desk.addFile("Nova");
    const auto jobs = desk.jobs->list().size();
    Ai ai(desk);
    const auto refuses = [&](const Object &pair, const std::string &reason) {
        CHECK(ai.refusal("make_mashup", pair) == reason);
        CHECK(ai.tools.pending().empty());
    };

    refuses(ai.pair("Maré", "Maré"), "Escolha duas músicas diferentes.");
    refuses(ai.pair("Maré", "Maré de novo"), "Escolha duas músicas diferentes.");
    refuses(ai.pair("Maré", "Lento"), apart);
    refuses(ai.pair("Maré", "Outro tom"), "Os tons não combinam, e a voz soaria desafinada.");
    refuses(ai.pair("Sem tom", "Maré"),
            "Não conseguimos descobrir o tom de “Sem tom”, então ela não pode entrar em um mashup.");
    refuses(ai.pair("Solto", "Maré"), "Não dá para confiar nas batidas de “Solto”.");
    refuses(ai.pair("Maré", "Curto"), "“Curto” não tem 20 segundos seguidos com batida firme.");
    refuses(ai.pair("Maré", "Nova"), "“Nova” ainda está sendo lida. Tente de novo daqui a pouco.");
    refuses(ai.pair("Vento", "Maré"), "“Vento” ainda está sendo analisada. Tente de novo daqui a pouco.");
    refuses(ai.pair("Muda", "Maré"), "Não conseguimos analisar “Muda”, então ela não pode entrar em um mashup.");
    // An id that is of nothing, one of the other kind, and a song that this request took out.
    refuses({{"voiceId", generateId()}, {"baseId", desk.id("Lume")}}, room::kNotInQueue);
    refuses({{"voiceId", desk.media("Maré")}, {"baseId", desk.id("Lume")}}, room::kNotInQueue);
    ai.use("remove_from_queue", {{"songId", desk.id("Lento")}});
    refuses(ai.pair("Lento", "Lume"), room::kNotInQueue);
    CHECK_FALSE(desk.room->state().mashup);
    CHECK(desk.jobs->list().size() == jobs);

    // One at a time.
    desk.holdSeparating = true;
    REQUIRE_FALSE(desk.room->makeMashup(desk.id("Lume"), desk.id("Maré")));
    refuses(ai.pair("Maré", "Lume"), isBusy);
    CHECK(desk.room->state().mashup.value().voice == "Lume");
}

TEST_CASE("In a full queue there is no place for a mashup, until the request makes one", "[mashup_tools]")
{
    std::vector<std::pair<std::string, Music>> songs{{"Maré", {}}, {"Lume", {}}};
    // The first one is the one that plays, so it does not count.
    while (songs.size() <= room::kMaxQueued)
        songs.push_back({"Outra " + std::to_string(songs.size()), {.analysis = Known::Pending}});
    Desk desk;
    desk.add(songs);
    REQUIRE(room::songsToCome(desk.bus.snapshot().queue, desk.room->held()) == room::kMaxQueued);
    Ai ai(desk);
    CHECK(ai.refusal("make_mashup", ai.pair("Maré", "Lume")) == isFull);
    CHECK(ai.tools.pending().empty());

    ai.use("remove_from_queue", {{"songId", desk.id("Outra 100")}});
    ai.use("make_mashup", ai.pair("Maré", "Lume"));
    CHECK_FALSE(ai.apply().error);
    CHECK(desk.waitEnd().text == isReady);
    CHECK(desk.names()[1] == newSong);
}

TEST_CASE("Without the model that separates the songs, the AI hears what to tell the person, and downloads nothing",
          "[mashup_tools]")
{
    Desk desk;
    desk.add("Maré");
    desk.add("Lume");
    Ai ai(desk);
    ai.model.state = StemModelStatus::State::Missing;
    CHECK(ai.refusal("make_mashup", ai.pair("Maré", "Lume")) ==
          "Falta baixar o modelo que separa a voz e os instrumentos. Na Sala, abra Mashup, escolha a voz e a base e "
          "clique em Aceitar mashup. Se aceitar o download, o preparo começa assim que ele terminar.");
    ai.model.state = StemModelStatus::State::Downloading;
    CHECK(ai.refusal("make_mashup", ai.pair("Maré", "Lume")) ==
          "O modelo que separa a voz e os instrumentos ainda está sendo baixado. Acompanhe o progresso na Sala.");
    // Finding the pairs does not need it.
    CHECK(pairsIn(ai.use("suggest_mashups")).size() == 2);
    CHECK(ai.tools.pending().empty());
    CHECK_FALSE(ai.apply().error);
    CHECK_FALSE(desk.room->state().mashup);
    CHECK(desk.jobs->list().empty());

    ai.model.state = StemModelStatus::State::Ready;
    ai.ask();
    ai.use("make_mashup", ai.pair("Maré", "Lume"));
    CHECK_FALSE(ai.apply().error);
    CHECK(desk.waitEnd().text == isReady);
}

TEST_CASE("A request that takes out a song of its own mashup hears it, and the rest of it stays", "[mashup_tools]")
{
    Desk desk;
    for (const auto *name : {"Farol", "Maré", "Lume", "Vento"})
        desk.add(name);
    const auto before = desk.bus.snapshot();
    Ai ai(desk);
    ai.use("make_mashup", ai.pair("Maré", "Lume"));
    ai.use("remove_from_queue", {{"songId", desk.id("Lume")}});
    const auto ending = ai.apply();
    REQUIRE(ending.error);
    CHECK(ending.error->message == "“Lume” não está mais na fila.");
    CHECK(ending.couldNot == making("Maré", "Lume"));
    CHECK_FALSE(desk.room->state().mashup);
    CHECK(desk.jobs->list().empty());
    CHECK(desk.names() == Names{"Farol", "Maré", "Vento"});
    REQUIRE(desk.undo());
    CHECK(desk.bus.snapshot() == before);
}

TEST_CASE("Removing both songs keeps the pending bridge out of the queue and undo history", "[mashup_tools]")
{
    Desk desk;
    for (const auto *name : {"Farol", "Maré", "Lume", "Vento"})
        desk.add(name);
    const auto before = desk.bus.snapshot();
    desk.holdSeparating = true;
    Ai ai(desk);
    ai.use("make_mashup", ai.pair("Maré", "Lume"));
    CHECK_FALSE(ai.apply().error);
    ai.ask();
    ai.use("remove_from_queue", {{"songId", desk.id("Lume")}});
    ai.use("move_in_queue", {{"songId", desk.id("Vento")}});
    CHECK_FALSE(ai.apply().error);
    const auto edited = desk.bus.snapshot();
    REQUIRE(desk.names() == Names{"Farol", "Vento", "Maré"});
    REQUIRE_FALSE(desk.room->remove(desk.id("Maré")));
    desk.turns();
    const auto withoutBoth = desk.bus.snapshot();

    desk.holdSeparating = false;
    const auto notice = desk.waitEnd();
    CHECK(notice.text == isParted);
    CHECK_FALSE(notice.canUndo);
    CHECK(desk.names() == Names{"Farol", "Vento"});
    CHECK(desk.bus.snapshot() == withoutBoth);
    // Then what the person did, and only after that what the request did.
    REQUIRE(desk.undo());
    CHECK(desk.bus.snapshot() == edited);
    REQUIRE(desk.undo());
    CHECK(desk.bus.snapshot() == before);
}

TEST_CASE("The person and the AI act on the mashup at the same time, and none takes over what the other one started",
          "[mashup_tools]")
{
    Desk desk;
    for (const auto *name : {"Maré", "Lume", "Farol"})
        desk.add(name);
    const auto personMakes = [&](const std::string &voice, const std::string &base) {
        REQUIRE_FALSE(desk.room->makeMashup(desk.id(voice), desk.id(base)));
    };
    desk.holdSeparating = desk.holdBuilding = true;
    Ai ai(desk);

    SECTION("The person starts another one before the request ends")
    {
        ai.use("make_mashup", ai.pair("Maré", "Lume"));
        personMakes("Farol", "Lume");
        const auto ending = ai.apply();
        REQUIRE(ending.error);
        CHECK(ending.error->message == isBusy);
        CHECK(ending.couldNot == making("Maré", "Lume"));
        CHECK(desk.waitStep(Step::Separating).voice == "Farol");
    }
    SECTION("The person takes out a song that the same request moves, so nothing of it enters")
    {
        ai.use("move_in_queue", {{"songId", desk.id("Farol")}});
        ai.use("make_mashup", ai.pair("Maré", "Lume"));
        REQUIRE_FALSE(desk.room->remove(desk.id("Farol")));
        CHECK(ai.apply().happened.empty());
        REQUIRE(ai.outcome == DraftSession::Outcome::Conflict);
        CHECK_FALSE(desk.room->state().mashup);
        CHECK(desk.jobs->list().empty());
    }
    SECTION("The person cancels the one that the AI is about to cancel, and starts another")
    {
        personMakes("Maré", "Lume");
        ai.use("cancel_mashup");
        desk.room->cancelMashup();
        personMakes("Farol", "Lume");
        CHECK_FALSE(ai.apply().error);
        CHECK(desk.waitStep(Step::Separating).voice == "Farol");
    }
    SECTION("It is ready before the request that cancels it ends")
    {
        personMakes("Maré", "Lume");
        ai.use("cancel_mashup");
        desk.holdSeparating = desk.holdBuilding = false;
        REQUIRE(desk.waitEnd().text == isReady);
        const auto ending = ai.apply();
        REQUIRE(ending.error);
        CHECK(ending.error->message == "O mashup já ficou pronto e entrou na fila.");
        CHECK(ending.couldNot == cancelling);
        CHECK(desk.names()[1] == newSong);
    }
    SECTION("The person has the choice open")
    {
        desk.room->chooseMashup();
        CHECK(ai.refusal("cancel_mashup") == "Nenhum mashup está sendo feito.");
        ai.use("make_mashup", ai.pair("Maré", "Lume"));
        CHECK(pairsOnScreen(desk).size() == 4);
        // As with the button, the progress takes the place of the choice.
        CHECK_FALSE(ai.apply().error);
        CHECK(desk.waitStep(Step::Separating).voice == "Maré");
    }
    SECTION("The AI changes the songs of the one that is being made")
    {
        const auto step = GENERATE(Step::Separating, Step::Building);
        CAPTURE(static_cast<int>(step));
        desk.holdSeparating = step == Step::Separating;
        personMakes("Maré", "Lume");
        desk.waitStep(step);
        ai.use("cancel_mashup");
        ai.use("make_mashup", ai.pair("Maré", "Farol"));
        CHECK(ai.tools.pending() == Names{cancelling, makingInARow("Maré", "Farol")});
        CHECK_FALSE(ai.apply().error);
        desk.holdSeparating = desk.holdBuilding = false;
        REQUIRE(desk.waitUntil([&] { return desk.names().size() == 4; }));
        desk.finishJobs();
        CHECK(desk.names() == Names{"Maré", "Voz de Maré com a base de Farol", "Farol", "Lume"});
    }
}

// The two songs of a mashup that is on its way (#595).

TEST_CASE("While a mashup is made, neither shuffle nor the automatic order parts the two songs that it joins",
          "[mashup_tools]")
{
    const bool shuffles = GENERATE(true, false);
    // The answer about the order may also come from before the mashup started.
    const bool asksBefore = GENERATE(true, false);
    if (shuffles && asksBefore)
        return;
    CAPTURE(shuffles, asksBefore);
    std::vector<std::function<void()>> orders;
    room::Ordering ordering;
    ordering.randomSeed = 7;
    if (!shuffles)
        ordering.inBackground = [&](std::function<void()> work) { orders.push_back(std::move(work)); };
    Desk desk(std::move(ordering));
    const auto answer = [&] {
        for (int i = 0; i < 4; ++i)
        {
            for (const auto &work : std::exchange(orders, {}))
                work();
            desk.turns();
        }
    };
    desk.add("Maré");
    desk.playAt(1);
    desk.add("Lume", {.bpm = 126, .key = "3A"});
    answer();
    REQUIRE(desk.names() == Names{"Maré", "Lume"});
    // Closer to the first song than the second one is, so the app would put them between the two.
    const auto addOthers = [&] {
        for (const auto *name : {"Farol", "Vento", "Brisa", "Areia"})
            desk.add(name);
    };
    desk.holdSeparating = true;
    if (asksBefore)
    {
        addOthers();
        REQUIRE_FALSE(orders.empty());
    }
    REQUIRE_FALSE(desk.room->makeMashup(desk.id("Maré"), desk.id("Lume")));
    if (!asksBefore)
        addOthers();
    answer();
    for (int i = 0; shuffles && i < 6; ++i)
    {
        REQUIRE_FALSE(desk.room->setShuffle(i % 2 == 0));
        desk.turns();
    }
    const auto now = desk.names();
    REQUIRE(now.size() == 6);
    CHECK(Names{now[0], now[1]} == Names{"Maré", "Lume"});
    desk.holdSeparating = false;
    CHECK(desk.waitEnd().text == isReady);
    const auto then = desk.names();
    CHECK(Names{then[0], then[1], then[2]} == Names{"Maré", newSong, "Lume"});
}

TEST_CASE("A mashup whose songs the person parted stays out and explains why", "[mashup_tools]")
{
    const auto step = GENERATE(Step::Separating, Step::Building);
    CAPTURE(static_cast<int>(step));
    Desk desk;
    for (const auto *name : {"Maré", "Lume", "Farol"})
        desk.add(name);
    desk.playAt(1);
    const auto files = desk.files();
    (step == Step::Separating ? desk.holdSeparating : desk.holdBuilding) = true;
    REQUIRE_FALSE(desk.room->makeMashup(desk.id("Maré"), desk.id("Lume")));
    desk.waitStep(step);
    REQUIRE_FALSE(desk.room->move(desk.id("Farol"), desk.id("Maré")));
    desk.holdSeparating = desk.holdBuilding = false;
    const auto notice = desk.waitEnd();
    CHECK(notice.tone == room::Notice::Tone::Error);
    CHECK(notice.text == isParted);
    CHECK_FALSE(notice.canUndo);
    CHECK_FALSE(notice.canRetry);
    REQUIRE(desk.names() == Names{"Maré", "Farol", "Lume"});
    CHECK(desk.files() == files);
    REQUIRE(desk.undo());
    CHECK(desk.names() == Names{"Maré", "Lume", "Farol"});
}

TEST_CASE("A pair whose mashup is still to come gets no other one, wherever that one is", "[mashup_tools]")
{
    Desk desk;
    for (const auto *name : {"Maré", "Lume", "Farol"})
        desk.add(name);
    desk.make("Maré", "Lume");
    const auto isRefused = [&] {
        const auto before = desk.jobs->list().size();
        const auto error = desk.room->makeMashup(desk.id("Maré"), desk.id("Lume"));
        REQUIRE(error);
        CHECK(error->message == isRepeated);
        Ai ai(desk);
        CHECK(ai.refusal("make_mashup", ai.pair("Maré", "Lume")) == isRepeated);
        CHECK(desk.jobs->list().size() == before);
    };

    SECTION("Away from its two songs, which are in a row again")
    {
        REQUIRE(desk.bus.execute(MoveInQueueCommand{desk.id(newSong), desk.id("Farol")}).ok);
        desk.turns();
        REQUIRE(desk.names() == Names{"Maré", "Lume", "Farol", newSong});
        isRefused();
        // Without it, they get one again.
        REQUIRE_FALSE(desk.room->remove(desk.id(newSong)));
        desk.make("Maré", "Lume");
        CHECK(desk.names() == Names{"Maré", newSong, "Lume", "Farol"});
    }
    SECTION("When only one of the two is next to it")
    {
        REQUIRE(desk.bus.execute(MoveInQueueCommand{desk.id("Lume"), desk.id("Farol")}).ok);
        desk.turns();
        REQUIRE(desk.names() == Names{"Maré", newSong, "Farol", "Lume"});
        isRefused();
    }
    SECTION("When it comes back while the other one is made")
    {
        const auto step = GENERATE(Step::Separating, Step::Building);
        CAPTURE(static_cast<int>(step));
        REQUIRE_FALSE(desk.room->remove(desk.id(newSong)));
        desk.turns();
        const auto files = desk.files();
        (step == Step::Separating ? desk.holdSeparating : desk.holdBuilding) = true;
        REQUIRE_FALSE(desk.room->makeMashup(desk.id("Maré"), desk.id("Lume")));
        desk.waitStep(step);
        REQUIRE(desk.undo());
        const auto before = desk.bus.snapshot();
        REQUIRE(desk.names() == Names{"Maré", newSong, "Lume", "Farol"});
        desk.holdSeparating = desk.holdBuilding = false;
        const auto notice = desk.waitEnd();
        CHECK(notice.tone == room::Notice::Tone::Error);
        CHECK(notice.text == isRepeated);
        CHECK_FALSE(notice.canRetry);
        CHECK((desk.bus.snapshot() == before));
        CHECK(desk.files() == files);
    }
    SECTION("When the request of the AI ends after the person made it")
    {
        REQUIRE_FALSE(desk.room->remove(desk.id(newSong)));
        desk.turns();
        Ai ai(desk);
        ai.use("make_mashup", ai.pair("Maré", "Lume"));
        desk.make("Maré", "Lume");
        const auto ending = ai.apply();
        REQUIRE(ending.error);
        CHECK(ending.error->message == isRepeated);
        CHECK(desk.names() == Names{"Maré", newSong, "Lume", "Farol"});
    }
}

TEST_CASE("Moving a song never leaves two mashups of the same pair one after the other", "[mashup_tools]")
{
    Desk desk;
    for (const auto *name : {"Maré", "Lume", "Farol"})
        desk.add(name);
    desk.make("Maré", "Lume");
    const auto media = desk.media(newSong);
    const auto copy = generateId();
    REQUIRE(desk.bus.executeGroup("Add", {AddToQueueCommand{copy, "Outra vez.wav"}, LinkQueueEntryCommand{copy, media}})
                .ok);
    desk.turns();
    // Inside an active bridge block, moving another song there is refused because it would split the mashup.
    for (const auto &after : {desk.id(newSong), desk.id("Maré")})
    {
        const auto error = desk.room->move(copy, after);
        REQUIRE(error);
        CHECK(error->message == room::kSplitsMashup);
    }
    // Away from the pair, two standalone mashups of the same pair still cannot end up in a row.
    REQUIRE(desk.bus.execute(MoveInQueueCommand{desk.id(newSong), desk.id("Farol")}).ok);
    REQUIRE(desk.bus.execute(MoveInQueueCommand{copy, desk.id("Lume")}).ok);
    desk.turns();
    const Names before{"Maré", "Lume", "Outra vez", "Farol", newSong};
    REQUIRE(desk.names() == before);
    for (const auto &after : {desk.id("Farol"), desk.id(newSong)})
    {
        const auto error = desk.room->move(copy, after);
        REQUIRE(error);
        CHECK(error->message == inARow);
        Ai ai(desk);
        ai.use("move_in_queue", {{"songId", copy}, {"afterId", after}});
        CHECK(ai.apply().happened.empty());
        CHECK(ai.outcome == DraftSession::Outcome::Refused);
        CHECK(ai.whyNot == "O pedido não entrou. " + inARow);
        CHECK(desk.names() == before);
    }
    // Elsewhere it is a choice like any other.
    CHECK_FALSE(desk.room->move(copy, desk.id("Maré")));
    CHECK(desk.names() == Names{"Maré", "Outra vez", "Lume", "Farol", newSong});
}

TEST_CASE("Other pairs, other places of the same songs and a mashup that played do not count as a repeated one",
          "[mashup_tools]")
{
    Desk desk;
    for (const auto *name : {"Maré", "Lume", "Farol", "Vento"})
        desk.add(name);
    desk.make("Maré", "Lume");

    SECTION("Another pair, also of songs that are not in a row")
    {
        desk.make("Vento", "Farol");
        CHECK(desk.names() == Names{"Maré", newSong, "Lume", "Vento", "Voz de Vento com a base de Farol", "Farol"});
    }
    SECTION("The same songs once more in the queue")
    {
        desk.addAgain("Maré");
        desk.addAgain("Lume");
        desk.make("Maré (2)", "Lume (2)");
        CHECK(desk.names() == Names{"Maré", newSong, "Lume", "Farol", "Vento", "Maré (2)", newSong, "Lume (2)"});
    }
    SECTION("After it played")
    {
        const auto start = [&](const std::string &name) {
            for (const auto &track : desk.bus.snapshot().tracks)
                for (const auto &clip : track.clips)
                    if (clip.mediaId == desk.media(name))
                        return clip.startBeat * 60 / desk.bus.snapshot().tempo.bpm;
            FAIL("Not in the mix");
            return 0.0;
        };
        desk.playAt(start("Farol") + 10);
        REQUIRE(desk.room->state().playback->song.name == "Farol");
        const auto again = [&](const std::string &name) {
            const auto old = desk.id(name);
            REQUIRE_FALSE(desk.room->requeueSong(old, std::nullopt));
            desk.turns();
            const auto queue = desk.bus.snapshot().queue;
            return std::ranges::find(queue, old, &QueueEntry::replacesEntryId)->id;
        };
        const auto voice = again("Maré"), base = again("Lume");
        CHECK_FALSE(desk.room->makeMashup(voice, base));
        CHECK(desk.waitEnd().text == isReady);
    }
}

TEST_CASE("The AI reads that a mashup is only for when the person asks, because it takes minutes", "[mashup_tools]")
{
    Desk desk;
    Ai ai(desk);
    const auto tool = ai.byName.find("make_mashup");
    REQUIRE(tool != ai.byName.end());
    INFO(tool->second.description);
    CHECK(tool->second.description.find("Only when the person asks") != std::string::npos);
    CHECK(tool->second.description.find("minutes") != std::string::npos);
}

TEST_CASE("The AI reads that a mashup always plays between its two songs, and how to say where it ends",
          "[mashup_tools]")
{
    Desk desk;
    Ai ai(desk);
    for (const auto *name : {"suggest_mashups", "make_mashup"})
    {
        const auto &text = ai.byName.at(name).description;
        INFO(text);
        CHECK(text.find("end of the queue") == std::string::npos);
        CHECK(text.find("always") != std::string::npos);
        CHECK(text.find("right after the voice") != std::string::npos);
    }
    const auto &fields = ai.byName.at("make_mashup").input["properties"];
    CHECK(fields.has("voiceEndSeconds"));
    CHECK(fields.has("short"));
}

TEST_CASE("With 100 songs of four minutes, the tools of the mashups answer in far less than 100 ms", "[mashup_tools]")
{
    // Either all of them fit with each other, or no song fits the next one, and each of these pairs is looked at in
    // vain.
    const bool fitsNext = GENERATE(true, false);
    CAPTURE(fitsNext);
    std::vector<std::pair<std::string, Music>> songs;
    for (int i = 0; i < 100; ++i)
        songs.push_back({"s" + std::to_string(i),
                         {.bpm = (fitsNext || i % 4 < 2 ? 120.0 : 140.0) + i % 7,
                          .key = i % 2 == 0 ? "3B"
                                 : fitsNext ? "8B"
                                            : "12B",
                          .beats = 480}});
    Desk desk;
    desk.add(songs);
    Ai ai(desk);
    std::map<std::string, std::vector<double>> times;
    const auto time = [&](const std::string &tool, const Object &arguments = {}) {
        const auto from = std::chrono::steady_clock::now();
        ai.use(tool, arguments);
        const std::chrono::duration<double, std::milli> taken = std::chrono::steady_clock::now() - from;
        times[tool].push_back(taken.count());
    };
    for (int round = 0; round < 5; ++round)
    {
        // Or the pairs could be the ones of the round before.
        desk.learn("s" + std::to_string(round));
        time("suggest_mashups");
        time("make_mashup", fitsNext ? ai.pair("s98", "s99") : ai.pair("s92", "s96"));
        time("cancel_mashup");
    }
    for (auto &[tool, taken] : times)
    {
        std::ranges::sort(taken);
        INFO(tool << ": from " << taken.front() << " to " << taken.back() << " ms");
        // As in RoomToolsTests.cpp: RNF-05 gives 100 ms, half of it is for the rest of the way, and the fastest of 5 is
        // what the tool costs, also in debug.
        CHECK(taken.front() < 50);
    }
}
