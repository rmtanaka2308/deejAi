// Acceptance tests of automatic DJ mode (RF-10, RF-31, RF-39, RF-40, #556): the AI watches the queue and adjusts
// order for fluency, transitions and neighbor mashups on its own, reusing the draft/tool pipeline with a fake agent.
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

#include <algorithm>
#include <chrono>
#include <string>
#include <utility>
#include <vector>

namespace
{
using namespace deejai;
using namespace std::chrono_literals;
using State = chat::Turn::State;
using Step = mashup::Mashup::Step;

const mashup::Music kFast{140, "2A"};
const mashup::Music kFastNear{141, "2A"};
const mashup::Music kMid{128, "11A"};
const mashup::Music kMidNear{129, "11A"};
const mashup::Music kBaseNear{121, "8A"};

// A Sala session with analyzed songs, mashup support, real tools/draft/chat, and a fake agent controlled by the test.
struct AutoTalk
{
    int orders = 0;
    mashup::Desk desk;
    DraftSession drafts{
        desk.bus, [this](const auto &commands, const auto &after) { return desk.room->assemble(commands, after); },
        [this](const auto &commands, const auto &now) { return room::refit(commands, now, desk.room->held()); }};
    mcp::RoomTools tools{
        {drafts, *desk.room, desk.analyses, [] { return StemModelStatus{.state = StemModelStatus::State::Ready}; }}};
    chat::test::Agent agent;
    std::chrono::steady_clock::time_point now{};
    chat::Chat client{[this] { return now; }, {chat::Agent::Claude}, [](const chat::Preferences &) {}};

    explicit AutoTalk(std::vector<std::pair<std::string, mashup::Music>> songs = {{"Maré", {}},
                                                                                  {"Lume", kFast},
                                                                                  {"Vento", kBaseNear},
                                                                                  {"Brisa", kFastNear}},
                      bool ready = true, bool withAutoOrder = false)
        : desk(withAutoOrder ? room::Ordering{[this](auto work) {
                                                  ++orders;
                                                  work();
                                              },
                                              42}
                             : room::Ordering{})
    {
        agent.claude.loggedIn = ready;
        agent.onEvent([this](const agent::Event &event) { client.agentSaid(event); });
        for (const auto &[name, music] : songs)
            desk.add(name, music);
        client.attach({drafts, tools, *desk.room, agent, [] {}, [] {}}, desk.bus, desk.clock,
                      {"http://127.0.0.1:1111/mcp", "first"});
        agent.settle();
    }

    chat::Turn lastTurn() const
    {
        const auto state = client.state();
        REQUIRE_FALSE(state.turns.empty());
        return state.turns.back();
    }

    void advance(std::chrono::milliseconds elapsed)
    {
        now += elapsed;
        desk.turn();
        client.tick();
        agent.settle();
    }

    // Accepts the latest prompt sent to the fake agent and checks that the round is Working.
    void acceptLatestPrompt()
    {
        agent.settle();
        REQUIRE_FALSE(agent.accepting.empty());
        auto done = std::move(agent.accepting.back());
        agent.accepting.pop_back();
        done({});
        REQUIRE(lastTurn().state == State::Working);
    }

    std::optional<CommandError> enableAutoMode()
    {
        auto error = client.setAutoMode(true);
        agent.settle();
        return error;
    }

    mcp::ToolResult runTool(const std::string &name, const wire::Object &arguments = {})
    {
        for (const auto &tool : tools.tools())
            if (tool.name == name)
                return tool.run(arguments);
        FAIL("No such tool: " << name);
        return {};
    }

    void use(const std::string &name, const wire::Object &arguments = {})
    {
        const auto result = runTool(name, arguments);
        INFO(name << ": " << result.text);
        REQUIRE_FALSE(result.isError);
    }

    void answer(std::string text = "Ajustei a ordem e as transições.")
    {
        client.agentSaid(agent::TurnCompleted{std::move(text)});
        desk.turns();
        client.tick();
    }

    // Seconds in the timeline right after `name` finishes playing.
    double endSecondsOf(const std::string &name) const
    {
        const auto project = desk.bus.snapshot();
        const auto entry = desk.entry(name);
        REQUIRE(entry.clipId);
        for (const auto &track : project.tracks)
            for (const auto &clip : track.clips)
                if (clip.id == *entry.clipId)
                {
                    const double startSec = clip.startBeat * 60.0 / project.tempo.bpm;
                    const double lenSec = double(clip.lengthSamples) / (project.sampleRate * clip.speed);
                    return startSec + lenSec + 1.0;
                }
        FAIL("No clip found for " << name);
        return 0.0;
    }
};
} // namespace

TEST_CASE("Automatic mode starts off, applies order and transitions at once as one undo step, and refuses repeating "
          "an undone round",
          "[auto_mode]")
{
    AutoTalk talk;
    CHECK_FALSE(talk.client.state().autoMode.on);
    CHECK(talk.agent.texts.empty());

    // Even with manual approval enabled, automatic mode applies directly.
    talk.client.setAskFirst(true);
    const auto error = talk.enableAutoMode();
    INFO((error ? error->message : ""));
    REQUIRE_FALSE(error);
    CHECK(talk.client.state().autoMode.on);
    REQUIRE(talk.agent.texts.size() == 1);
    talk.acceptLatestPrompt();
    CHECK(talk.lastTurn().automatic);

    // Moving Vento (121 BPM, 8A) right after Maré (120 BPM, 8A) improves fluency over Lume (140 BPM, 2A).
    talk.use("move_in_queue", {{"songId", talk.desk.id("Vento")}, {"afterId", talk.desk.id("Maré")}});
    talk.use("set_transition", {{"songId", talk.desk.id("Vento")}, {"type", "cut"}});
    talk.answer("Coloquei Vento logo depois de Maré com corte seco.");

    const auto round = talk.lastTurn();
    CHECK(round.automatic);
    CHECK(round.state == State::Done);
    CHECK_FALSE(round.changes.empty());
    CHECK(talk.desk.names() == mashup::Names{"Maré", "Vento", "Lume", "Brisa"});
    const auto vento = talk.desk.entry("Vento");
    REQUIRE(vento.chosenTransition);
    CHECK(vento.chosenTransition->type == TransitionType::Cut);

    // One undo step takes back the whole round, and the AI does not redo it on its own.
    REQUIRE_FALSE(talk.client.undo(round.id));
    talk.desk.turns();
    CHECK(talk.desk.names() == mashup::Names{"Maré", "Lume", "Vento", "Brisa"});
    CHECK_FALSE(talk.desk.entry("Vento").chosenTransition);

    talk.advance(60s);
    CHECK(talk.agent.texts.size() == 1);
    CHECK(talk.desk.names() == mashup::Names{"Maré", "Lume", "Vento", "Brisa"});

    // A later round triggered by a new song tells the AI what was undone, and the code refuses a result that only
    // repeats those undone edits.
    talk.desk.add("Onda", kMid);
    talk.advance(20s);
    REQUIRE(talk.agent.texts.size() == 2);
    CHECK(talk.agent.texts.back().find("desfez") != std::string::npos);
    CHECK(talk.agent.texts.back().find("Vento") != std::string::npos);
    talk.acceptLatestPrompt();
    talk.use("move_in_queue", {{"songId", talk.desk.id("Vento")}, {"afterId", talk.desk.id("Maré")}});
    talk.use("set_transition", {{"songId", talk.desk.id("Vento")}, {"type", "cut"}});
    talk.answer("Tentei repetir a rodada anterior.");
    CHECK(talk.desk.names() == mashup::Names{"Maré", "Lume", "Vento", "Brisa", "Onda"});
    CHECK_FALSE(talk.desk.entry("Vento").chosenTransition);
}

TEST_CASE("Main flow: person only adds songs, slow batches coalesce, playback does not trigger, and cap waits without "
          "turning off",
          "[auto_mode]")
{
    SECTION("Whole upcoming queue re-evaluates on new songs, playback finishing does not trigger, and cap waits")
    {
        AutoTalk talk({{"Maré", {}}, {"Vento", kFast}, {"Lume", kMid}});
        REQUIRE_FALSE(talk.enableAutoMode());
        REQUIRE(talk.agent.texts.size() == 1);
        talk.acceptLatestPrompt();
        // Round 1 moves Lume (128/11A) ahead of Vento (140/2A) for better fluency.
        talk.use("move_in_queue", {{"songId", talk.desk.id("Lume")}, {"afterId", talk.desk.id("Maré")}});
        talk.answer();
        REQUIRE(talk.lastTurn().state == State::Done);
        CHECK(talk.desk.names() == mashup::Names{"Maré", "Lume", "Vento"});

        // AI edits and a song finishing playback (moving to played) do not trigger another round.
        talk.advance(60s);
        CHECK(talk.agent.texts.size() == 1);
        talk.desk.playAt(talk.endSecondsOf("Maré"));
        REQUIRE(talk.desk.room->state().played.size() == 1);
        talk.advance(60s);
        CHECK(talk.agent.texts.size() == 1);

        // Person adds a batch of songs; adding does not fix their place, and rapid additions + analyses coalesce into
        // one round that re-evaluates the whole upcoming queue (old and new songs together).
        mashup::Music brisaMusic = kMidNear;
        brisaMusic.analysis = mashup::Known::Pending;
        mashup::Music ondaMusic = kFastNear;
        ondaMusic.analysis = mashup::Known::Pending;
        talk.desk.add("Brisa", brisaMusic);
        talk.desk.add("Onda", ondaMusic);
        CHECK_FALSE(talk.desk.entry("Brisa").fixed);
        CHECK_FALSE(talk.desk.entry("Onda").fixed);
        talk.advance(500ms);
        talk.desk.learn("Brisa");
        talk.advance(500ms);
        talk.desk.learn("Onda");
        talk.advance(10s);
        REQUIRE(talk.agent.texts.size() == 2);
        talk.acceptLatestPrompt();
        // New song Brisa (129/11A) can go ahead of older unplayed Vento (140/2A), right after current Lume (128/11A).
        talk.use("move_in_queue", {{"songId", talk.desk.id("Brisa")}, {"afterId", talk.desk.id("Lume")}});
        talk.answer("Reorganizei toda a fila para fluir melhor.");
        CHECK(talk.lastTurn().state == State::Done);
        CHECK(talk.desk.names() == mashup::Names{"Maré", "Lume", "Brisa", "Vento", "Onda"});

        // Removing a song triggers a new round after cooldown and debounce.
        REQUIRE_FALSE(talk.desk.room->remove(talk.desk.id("Onda")));
        talk.advance(30s);
        REQUIRE(talk.agent.texts.size() == 3);
        talk.acceptLatestPrompt();
        talk.answer("Nada a ajustar.");

        // Hitting the 10-round/30-min cap keeps auto mode ON in waiting state, and runs once when the window frees.
        for (int i = 0; i < 12; ++i)
        {
            talk.desk.add("Extra" + std::to_string(i));
            talk.advance(30s);
            if (!talk.agent.accepting.empty())
            {
                talk.acceptLatestPrompt();
                talk.answer();
            }
        }
        CHECK(talk.agent.texts.size() == 10);
        CHECK(talk.client.state().autoMode.on);
        CHECK(talk.client.state().autoMode.waiting.has_value());
        CHECK_FALSE(talk.client.state().autoMode.problem.has_value());

        // Once the 30-min window frees up, a single round runs for what changed while waiting.
        talk.advance(30min);
        REQUIRE(talk.agent.texts.size() == 11);
        CHECK_FALSE(talk.client.state().autoMode.waiting.has_value());
        talk.acceptLatestPrompt();
        talk.answer("Ajustei as novas músicas.");
        talk.advance(60s);
        CHECK(talk.agent.texts.size() == 11);
    }

    SECTION("Ten songs analyzed every 5 s coalesce into at most two rounds")
    {
        AutoTalk talk({{"Maré", {}}, {"Lume", {}}});
        REQUIRE_FALSE(talk.enableAutoMode());
        REQUIRE(talk.agent.texts.size() == 1);
        talk.acceptLatestPrompt();
        talk.answer();

        mashup::Music pending = kBaseNear;
        pending.analysis = mashup::Known::Pending;
        for (int i = 0; i < 10; ++i)
            talk.desk.add("Lote" + std::to_string(i), pending);

        // Analyses finish one by one, 5 s apart (50 s total).
        for (int i = 0; i < 10; ++i)
        {
            talk.advance(5s);
            talk.desk.learn("Lote" + std::to_string(i));
            talk.advance(100ms);
            if (!talk.agent.accepting.empty())
            {
                talk.acceptLatestPrompt();
                talk.answer();
            }
        }
        talk.advance(10s);
        if (!talk.agent.accepting.empty())
        {
            talk.acceptLatestPrompt();
            talk.answer();
        }
        const auto batchRounds = talk.agent.texts.size() - 1;
        CHECK(batchRounds >= 1);
        CHECK(batchRounds <= 2);
    }
}

TEST_CASE("Automatic mode protects playing and imminent songs, ready mashups and the songs of the queue, and may "
          "change what the person organized before",
          "[auto_mode]")
{
    SECTION("Protects playback and queue membership, but moves a placed song and replaces a chosen transition")
    {
        AutoTalk talk({{"Maré", {}}, {"Lume", {}}, {"Brisa", {}}, {"Vento", {}}, {"Onda", kFast}, {"Céu", kBaseNear}});
        // Person moves Vento to index 2 (fixing its place) and chooses a Cut transition into Brisa (Vento -> Brisa).
        REQUIRE_FALSE(talk.desk.room->move(talk.desk.id("Vento"), talk.desk.id("Lume")));
        talk.desk.turns();
        REQUIRE(talk.desk.names() == mashup::Names{"Maré", "Lume", "Vento", "Brisa", "Onda", "Céu"});
        REQUIRE_FALSE(talk.desk.room->editTransition(talk.desk.id("Brisa")));
        const auto editor = talk.desk.room->state().editor;
        REQUIRE(editor);
        REQUIRE_FALSE(talk.desk.room->applyTransition(editor->id, TransitionType::Cut, 0));
        talk.desk.turns();
        talk.desk.playAt(1.0);

        REQUIRE_FALSE(talk.enableAutoMode());
        REQUIRE(talk.agent.texts.size() == 1);
        talk.acceptLatestPrompt();

        // Playback and queue membership tools are refused in code.
        CHECK(talk.runTool("play").isError);
        CHECK(talk.runTool("pause").isError);
        CHECK(talk.runTool("play_next").isError);
        CHECK(talk.runTool("play_previous").isError);
        CHECK(talk.runTool("play_song", {{"songId", talk.desk.id("Onda")}}).isError);
        CHECK(talk.runTool("add_to_queue", {{"mediaId", talk.desk.media("Onda")}}).isError);
        CHECK(talk.runTool("remove_from_queue", {{"songId", talk.desk.id("Onda")}}).isError);
        CHECK(talk.runTool("set_shuffle", {{"on", true}}).isError);

        // The playing song stays, but what the person organized before the round is free (RF-31).
        CHECK(talk.runTool("move_in_queue", {{"songId", talk.desk.id("Maré")}, {"afterId", talk.desk.id("Céu")}})
                  .isError);
        talk.use("move_in_queue", {{"songId", talk.desk.id("Vento")}, {"afterId", talk.desk.id("Onda")}});
        talk.use("set_transition", {{"songId", talk.desk.id("Brisa")}, {"type", "crossfade"}, {"beats", 16}});
        talk.answer();

        CHECK(talk.lastTurn().state == State::Done);
        CHECK(talk.desk.names() == mashup::Names{"Maré", "Lume", "Brisa", "Onda", "Vento", "Céu"});
        REQUIRE(talk.desk.entry("Brisa").chosenTransition);
        CHECK(talk.desk.entry("Brisa").chosenTransition->type == TransitionType::Crossfade);
        CHECK(talk.desk.entry("Brisa").chosenTransition->previousEntryId == talk.desk.id("Lume"));
        CHECK(talk.desk.clock.now.state == Transport::State::playing);
    }

    SECTION("A move across a song that the person placed enters, and one undo brings back what they had")
    {
        AutoTalk talk(
            {{"Maré", {}}, {"Lume", {}}, {"Brisa", {}}, {"Vento", {}}, {"Onda", kBaseNear}, {"Céu", kFastNear}});
        REQUIRE_FALSE(talk.desk.room->move(talk.desk.id("Vento"), talk.desk.id("Lume")));
        talk.desk.turns();
        REQUIRE_FALSE(talk.desk.room->editTransition(talk.desk.id("Vento")));
        const auto editor = talk.desk.room->state().editor;
        REQUIRE(editor);
        REQUIRE_FALSE(talk.desk.room->applyTransition(editor->id, TransitionType::Cut, 0));
        talk.desk.turns();
        const auto before = talk.desk.names();
        REQUIRE(before == mashup::Names{"Maré", "Lume", "Vento", "Brisa", "Onda", "Céu"});
        REQUIRE_FALSE(talk.enableAutoMode());
        REQUIRE(talk.agent.texts.size() == 1);
        talk.acceptLatestPrompt();

        talk.use("move_in_queue", {{"songId", talk.desk.id("Onda")}, {"afterId", talk.desk.id("Maré")}});
        talk.use("set_transition", {{"songId", talk.desk.id("Vento")}, {"type", "crossfade"}, {"beats", 16}});
        talk.answer();
        CHECK(talk.desk.names() == mashup::Names{"Maré", "Onda", "Lume", "Vento", "Brisa", "Céu"});
        CHECK(talk.desk.entry("Vento").chosenTransition->type == TransitionType::Crossfade);

        REQUIRE_FALSE(talk.client.undo(talk.lastTurn().id));
        talk.desk.turns();
        CHECK(talk.desk.names() == before);
        CHECK(talk.desk.entry("Vento").fixed);
        REQUIRE(talk.desk.entry("Vento").chosenTransition);
        CHECK(talk.desk.entry("Vento").chosenTransition->type == TransitionType::Cut);
    }

    SECTION("A mashup may take the place of a transition that the person chose before the round")
    {
        AutoTalk talk({{"Maré", {}}, {"Lume", {}}});
        REQUIRE_FALSE(talk.desk.room->editTransition(talk.desk.id("Lume")));
        const auto editor = talk.desk.room->state().editor;
        REQUIRE(editor);
        REQUIRE_FALSE(talk.desk.room->applyTransition(editor->id, TransitionType::Cut, 0));
        talk.desk.turns();
        REQUIRE_FALSE(talk.enableAutoMode());
        REQUIRE(talk.agent.texts.size() == 1);
        talk.acceptLatestPrompt();
        talk.use("make_mashup", {{"voiceId", talk.desk.id("Maré")}, {"baseId", talk.desk.id("Lume")}});
        talk.answer();
        CHECK(talk.desk.waitEnd().text == "Mashup adicionado entre “Maré” e “Lume”.");
    }

    SECTION("A bridge mashup enters before a song that the person placed, and later rounds still reorder")
    {
        AutoTalk talk({{"Maré", {}}, {"Lume", {}}, {"Brisa", {}}, {"Vento", {}}, {"Onda", kFast}, {"Céu", kBaseNear}});
        // The person puts Vento after Lume.
        REQUIRE_FALSE(talk.desk.room->move(talk.desk.id("Vento"), talk.desk.id("Lume")));
        talk.desk.turns();
        REQUIRE_FALSE(talk.enableAutoMode());
        REQUIRE(talk.agent.texts.size() == 1);
        talk.acceptLatestPrompt();

        // A bridge mashup between Maré and Lume goes ahead of Vento.
        talk.use("make_mashup", {{"voiceId", talk.desk.id("Maré")}, {"baseId", talk.desk.id("Lume")}});
        talk.answer();
        CHECK(talk.desk.waitEnd().text == "Mashup adicionado entre “Maré” e “Lume”.");

        // Queue has Maré, Mashup, Lume, Vento, Brisa, Onda, Céu.
        const auto names = talk.desk.names();
        REQUIRE(names.size() == 7);
        CHECK(names[3] == "Vento");

        // Songs after it still reorder in a following round.
        talk.desk.add("Sol", kFastNear);
        talk.advance(30s);
        REQUIRE(talk.agent.texts.size() == 2);
        talk.acceptLatestPrompt();
        talk.use("move_in_queue", {{"songId", talk.desk.id("Céu")}, {"afterId", talk.desk.id("Brisa")}});
        talk.answer();
        CHECK(talk.lastTurn().state == State::Done);
        CHECK(talk.desk.names()[3] == "Vento");
    }

    SECTION("A later round can change a transition again, whether the AI or the person chose it")
    {
        AutoTalk talk({{"Maré", {}}, {"Lume", kFast}, {"Vento", kBaseNear}, {"Brisa", kFastNear}});
        REQUIRE_FALSE(talk.enableAutoMode());
        REQUIRE(talk.agent.texts.size() == 1);
        talk.acceptLatestPrompt();
        talk.use("move_in_queue", {{"songId", talk.desk.id("Vento")}, {"afterId", talk.desk.id("Maré")}});
        talk.use("set_transition", {{"songId", talk.desk.id("Vento")}, {"type", "cut"}});
        talk.answer();
        REQUIRE(talk.desk.entry("Vento").chosenTransition->type == TransitionType::Cut);

        // Round 2: AI can change its own transition on Vento and move Vento.
        talk.desk.add("Onda", kBaseNear);
        talk.advance(30s);
        REQUIRE(talk.agent.texts.size() == 2);
        talk.acceptLatestPrompt();
        talk.use("set_transition", {{"songId", talk.desk.id("Vento")}, {"type", "crossfade"}, {"beats", 16}});
        talk.answer();
        REQUIRE(talk.desk.entry("Vento").chosenTransition->type == TransitionType::Crossfade);

        // The person edits Vento's transition between rounds. It stays until Round 3, where the AI may change it.
        REQUIRE_FALSE(talk.desk.room->editTransition(talk.desk.id("Vento")));
        const auto editor = talk.desk.room->state().editor;
        REQUIRE(editor);
        REQUIRE_FALSE(talk.desk.room->applyTransition(editor->id, TransitionType::Cut, 0));
        talk.desk.turns();

        talk.desk.add("Céu", kFastNear);
        talk.advance(30s);
        REQUIRE(talk.agent.texts.size() == 3);
        talk.acceptLatestPrompt();
        REQUIRE(talk.desk.entry("Vento").chosenTransition->type == TransitionType::Cut);
        talk.use("set_transition", {{"songId", talk.desk.id("Vento")}, {"type", "crossfade"}, {"beats", 16}});
        talk.answer();
        CHECK(talk.desk.entry("Vento").chosenTransition->type == TransitionType::Crossfade);
    }

    SECTION("Protects an imminent transition within 30 s and a ready bridge mashup")
    {
        AutoTalk talk({{"Maré", {}}, {"Lume", {}}, {"Vento", {}}, {"Brisa", kFast}});
        REQUIRE_FALSE(talk.desk.room->makeMashup(talk.desk.id("Lume"), talk.desk.id("Vento")));
        CHECK(talk.desk.waitEnd().text == "Mashup adicionado entre “Lume” e “Vento”.");
        const auto namesBefore = talk.desk.names();
        REQUIRE(namesBefore.size() == 5);
        const auto mashupId = talk.desk.bus.snapshot().queue[2].id;

        // Play near the end of Maré (within 30 s of transition into Lume): Lume's imminent transition is protected.
        talk.desk.playAt(25.0);
        REQUIRE_FALSE(talk.enableAutoMode());
        REQUIRE(talk.agent.texts.size() == 1);
        talk.acceptLatestPrompt();

        CHECK(talk.runTool("move_in_queue", {{"songId", talk.desk.id("Brisa")}, {"afterId", talk.desk.id("Maré")}})
                  .isError);
        CHECK(talk.runTool("move_in_queue", {{"songId", mashupId}, {"afterId", talk.desk.id("Brisa")}}).isError);
        CHECK(talk.runTool("move_in_queue", {{"songId", talk.desk.id("Brisa")}, {"afterId", talk.desk.id("Lume")}})
                  .isError);
        CHECK(talk.runTool("move_in_queue", {{"songId", talk.desk.id("Brisa")}, {"afterId", mashupId}}).isError);
        // Mashup of a mashup is refused in automatic mode (#555, #556).
        CHECK(talk.runTool("make_mashup", {{"voiceId", talk.desk.id("Lume")}, {"baseId", mashupId}}).isError);
        CHECK(talk.runTool("make_mashup", {{"voiceId", mashupId}, {"baseId", talk.desk.id("Vento")}}).isError);
        talk.answer();
        CHECK(talk.desk.names() == namesBefore);
    }

    SECTION("Refuses making another automatic mashup for a pair that already has a mashup in the queue")
    {
        AutoTalk talk({{"Maré", {}}, {"Lume", {}}, {"Vento", {}}, {"Brisa", {}}});
        // Make a non-bridge mashup of Maré + Vento (goes to the end of the queue), then put Lume + Maré + Vento in
        // order via repeated copies so the same music pair sits adjacent while its mashup is already in the queue.
        REQUIRE_FALSE(talk.desk.room->makeMashup(talk.desk.id("Lume"), talk.desk.id("Brisa")));
        CHECK(talk.desk.waitEnd().text == "Mashup adicionado ao fim da fila.");
        talk.desk.addAgain("Lume");
        talk.desk.addAgain("Brisa");
        const auto queue = talk.desk.bus.snapshot().queue;
        const auto repeatLume = queue[queue.size() - 2].id;
        const auto repeatBrisa = queue[queue.size() - 1].id;

        REQUIRE_FALSE(talk.enableAutoMode());
        REQUIRE(talk.agent.texts.size() == 1);
        talk.acceptLatestPrompt();
        CHECK(talk.runTool("make_mashup", {{"voiceId", repeatLume}, {"baseId", repeatBrisa}}).isError);
        talk.answer();
    }

    SECTION("Applies the order of the AI even when the built-in fluency estimate prefers the old one")
    {
        AutoTalk talk({{"Maré", {}}, {"Lume", kBaseNear}, {"Vento", kFast}, {"Brisa", kFastNear}});
        REQUIRE_FALSE(talk.enableAutoMode());
        REQUIRE(talk.agent.texts.size() == 1);
        talk.acceptLatestPrompt();

        talk.use("move_in_queue", {{"songId", talk.desk.id("Vento")}, {"afterId", talk.desk.id("Maré")}});
        talk.answer();
        CHECK(talk.desk.names() == mashup::Names{"Maré", "Vento", "Lume", "Brisa"});
    }
}

TEST_CASE("Automatic mode builds multiple neighbor mashups in playback order and skips those without time",
          "[auto_mode]")
{
    AutoTalk talk({{"Maré", {}}, {"Lume", {}}, {"Vento", {}}, {"Brisa", {}}, {"Céu", {}}, {"Onda", {}}});
    talk.desk.holdSeparating = true;

    REQUIRE_FALSE(talk.enableAutoMode());
    REQUIRE(talk.agent.texts.size() == 1);
    talk.acceptLatestPrompt();

    // Non-neighbor mashups are refused in automatic mode.
    CHECK(talk.runTool("make_mashup", {{"voiceId", talk.desk.id("Maré")}, {"baseId", talk.desk.id("Brisa")}}).isError);

    // Requested in reverse playback order: app must build earliest-playing first.
    talk.use("make_mashup", {{"voiceId", talk.desk.id("Céu")}, {"baseId", talk.desk.id("Onda")}});
    talk.use("make_mashup", {{"voiceId", talk.desk.id("Vento")}, {"baseId", talk.desk.id("Brisa")}});
    talk.use("make_mashup", {{"voiceId", talk.desk.id("Maré")}, {"baseId", talk.desk.id("Lume")}});
    talk.answer("Pedi três mashups entre músicas vizinhas.");

    REQUIRE(talk.lastTurn().state == State::Done);
    CHECK(talk.desk.waitStep(Step::Separating).voice == "Maré");
    talk.desk.holdSeparating = false;
    CHECK(talk.desk.waitEnd().text == "Mashup adicionado entre “Maré” e “Lume”.");

    // Advance playback past Vento before the next mashup starts: Vento + Brisa no longer has time and is skipped.
    talk.desk.holdSeparating = true;
    talk.desk.playAt(talk.endSecondsOf("Vento"));
    talk.advance(500ms);

    CHECK(talk.desk.waitStep(Step::Separating).voice == "Céu");
    talk.desk.holdSeparating = false;
    CHECK(talk.desk.waitEnd().text == "Mashup adicionado entre “Céu” e “Onda”.");

    // Mashups added by the app never trigger another automatic round.
    talk.advance(60s);
    CHECK(talk.agent.texts.size() == 1);
}

TEST_CASE("A manual chat request preempts an automatic round, turning off stops it cleanly and keeps the AI order",
          "[auto_mode]")
{
    AutoTalk talk({{"Maré", {}}}, /*ready=*/true, /*withAutoOrder=*/true);
    // Start playing Maré first so the built-in AutoOrder does not swap song 0 before automatic mode turns on.
    talk.desk.playAt(1.0);
    talk.desk.add("Lume", kFast);
    talk.desk.add("Brisa", kFastNear);
    talk.desk.add("Vento", kBaseNear);
    // Wait for AutoOrder to settle initial queue (Maré, Vento, Lume, Brisa), then add a mismatched song for auto mode.
    talk.desk.turns();
    const auto initial = talk.desk.names();
    REQUIRE(initial.front() == "Maré");

    // Turning auto mode off mid-round discards the draft with no partial edits.
    REQUIRE_FALSE(talk.enableAutoMode());
    REQUIRE(talk.agent.texts.size() == 1);
    talk.acceptLatestPrompt();
    talk.use("move_in_queue", {{"songId", talk.desk.id("Brisa")}, {"afterId", talk.desk.id("Vento")}});
    REQUIRE_FALSE(talk.client.setAutoMode(false));
    CHECK_FALSE(talk.client.state().autoMode.on);
    CHECK(talk.drafts.canOpen() == DraftSession::Opening::Free);
    talk.answer();
    CHECK(talk.desk.names() == initial);

    // Turning auto mode off after a completed round (even with newly added unmoved songs) leaves the order as is:
    // releasing OrderHold must not let the built-in heuristic AutoOrder reshuffle what the AI kept.
    REQUIRE_FALSE(talk.enableAutoMode());
    REQUIRE(talk.agent.texts.size() == 2);
    talk.acceptLatestPrompt();
    talk.answer("Mantive a fila.");
    talk.desk.add("Onda", kBaseNear);
    talk.advance(20s);
    REQUIRE(talk.agent.texts.size() == 3);
    talk.acceptLatestPrompt();
    talk.answer("Mantive a fila como está.");
    const auto afterAi = talk.desk.names();
    const int ordersBeforeOff = talk.orders;
    REQUIRE_FALSE(talk.client.setAutoMode(false));
    talk.desk.turns();
    CHECK(talk.orders == ordersBeforeOff);
    CHECK(talk.desk.names() == afterAi);

    // A manual request from the person preempts an in-flight automatic round.
    REQUIRE_FALSE(talk.enableAutoMode());
    REQUIRE(talk.agent.texts.size() == 4);
    talk.acceptLatestPrompt();
    talk.use("move_in_queue", {{"songId", talk.desk.id("Onda")}, {"afterId", talk.desk.id("Maré")}});
    const auto sendError = talk.client.send({chat::Words{"Tira Brisa da fila"}});
    INFO((sendError ? sendError->message : ""));
    REQUIRE_FALSE(sendError);
    // The interrupted automatic turn finishes without applying its move, then the manual request runs.
    talk.client.agentSaid(agent::TurnCompleted{"", true});
    talk.advance(200ms);
    REQUIRE(talk.agent.texts.size() == 5);
    talk.acceptLatestPrompt();
    CHECK_FALSE(talk.lastTurn().automatic);
    talk.use("remove_from_queue", {{"songId", talk.desk.id("Brisa")}});
    talk.answer("Tirei Brisa da fila.");
    CHECK(talk.lastTurn().state == State::Done);
    CHECK(talk.desk.names() == mashup::Names{"Maré", "Vento", "Lume", "Onda"});
}

TEST_CASE("Without a connected AI, out of quota, or on error, auto mode reports why, stops retrying, and playback "
          "continues",
          "[auto_mode]")
{
    SECTION("No AI connected")
    {
        AutoTalk talk({{"Maré", {}}, {"Lume", {}}, {"Vento", {}}}, /*ready=*/false);
        talk.desk.playAt(5.0);
        const auto error = talk.enableAutoMode();
        CHECK(error.has_value());
        CHECK_FALSE(talk.client.state().autoMode.on);
        CHECK(talk.client.state().autoMode.problem.has_value());
        CHECK(talk.agent.texts.empty());
        CHECK(talk.desk.clock.now.state == Transport::State::playing);
    }

    SECTION("Out of quota during a round")
    {
        AutoTalk talk({{"Maré", {}}, {"Lume", {}}, {"Vento", {}}});
        talk.desk.playAt(5.0);
        REQUIRE_FALSE(talk.enableAutoMode());
        REQUIRE(talk.agent.texts.size() == 1);
        talk.acceptLatestPrompt();
        const agent::Error quota{agent::ErrorCode::UsageLimitReached, "Você atingiu o limite do seu plano.",
                                 "Tente mais tarde.", "2026-12-29T12:00:00Z"};
        talk.client.agentSaid(agent::Failed{quota});
        talk.advance(200ms);

        CHECK_FALSE(talk.client.state().autoMode.on);
        REQUIRE(talk.client.state().autoMode.problem.has_value());
        CHECK(talk.client.state().autoMode.problem->code == chat::Problem::Code::UsageLimitReached);
        CHECK(talk.desk.clock.now.state == Transport::State::playing);

        // Does not keep retrying after the failure.
        talk.desk.add("Brisa");
        talk.advance(60s);
        CHECK(talk.agent.texts.size() == 1);
    }
}

TEST_CASE("Manual chat request absorbs only its own edits and keeps pending or newly added songs for auto mode",
          "[auto_mode][review]")
{
    AutoTalk talk({{"Maré", {}}, {"Lume", kFast}, {"Vento", kBaseNear}, {"Brisa", kFastNear}});
    REQUIRE_FALSE(talk.enableAutoMode());
    REQUIRE(talk.agent.texts.size() == 1);
    talk.acceptLatestPrompt();
    talk.use("move_in_queue", {{"songId", talk.desk.id("Vento")}, {"afterId", talk.desk.id("Maré")}});
    talk.answer();

    // Person adds Onda, auto round starts, then a manual request preempts it and removes Brisa.
    talk.desk.add("Onda", kBaseNear);
    talk.advance(20s);
    REQUIRE(talk.agent.texts.size() == 2);
    talk.acceptLatestPrompt();

    REQUIRE_FALSE(talk.client.send({chat::Words{"Tira Brisa da fila"}}));
    talk.client.agentSaid(agent::TurnCompleted{"", true});
    talk.advance(200ms);
    REQUIRE(talk.agent.texts.size() == 3);
    talk.acceptLatestPrompt();
    CHECK_FALSE(talk.lastTurn().automatic);
    talk.use("remove_from_queue", {{"songId", talk.desk.id("Brisa")}});
    // Meanwhile, person also adds Céu during the manual request.
    talk.desk.add("Céu", kMid);
    talk.answer("Tirei Brisa.");
    CHECK(talk.lastTurn().state == State::Done);

    // Onda (from the interrupted auto round) and Céu (added during the manual request) must still trigger auto mode.
    talk.advance(20s);
    REQUIRE(talk.agent.texts.size() == 4);
    talk.acceptLatestPrompt();
    CHECK(talk.lastTurn().automatic);
    talk.answer("Ajustei Onda e Céu.");

    // A manual request that only removes a song (with no other pending songs) does not trigger an auto round.
    REQUIRE_FALSE(talk.client.send({chat::Words{"Tira Céu"}}));
    talk.agent.settle();
    REQUIRE(talk.agent.texts.size() == 5);
    talk.acceptLatestPrompt();
    talk.use("remove_from_queue", {{"songId", talk.desk.id("Céu")}});
    talk.answer("Tirei Céu.");
    talk.advance(60s);
    CHECK(talk.agent.texts.size() == 5);
}

TEST_CASE("The next round may move a song that the person dragged, like any other", "[auto_mode][review]")
{
    AutoTalk talk({{"Maré", {}}, {"Lume", kFast}, {"Vento", kBaseNear}, {"Brisa", kFastNear}, {"Onda", kMid}});
    REQUIRE_FALSE(talk.enableAutoMode());
    REQUIRE(talk.agent.texts.size() == 1);
    talk.acceptLatestPrompt();
    // The AI moves Vento and Brisa.
    talk.use("move_in_queue", {{"songId", talk.desk.id("Vento")}, {"afterId", talk.desk.id("Maré")}});
    talk.use("move_in_queue", {{"songId", talk.desk.id("Brisa")}, {"afterId", talk.desk.id("Lume")}});
    talk.answer();
    REQUIRE(talk.desk.names() == mashup::Names{"Maré", "Vento", "Lume", "Brisa", "Onda"});

    // Person drags Onda from the end to right after Maré, shifting Vento, Lume and Brisa down by one slot.
    REQUIRE_FALSE(talk.desk.room->move(talk.desk.id("Onda"), talk.desk.id("Maré")));
    talk.desk.turns();
    REQUIRE(talk.desk.names() == mashup::Names{"Maré", "Onda", "Vento", "Lume", "Brisa"});

    // Next round: the whole queue is free, whoever put each song in its place.
    talk.desk.add("Céu", kFastNear);
    talk.advance(20s);
    REQUIRE(talk.agent.texts.size() == 2);
    talk.acceptLatestPrompt();
    talk.use("move_in_queue", {{"songId", talk.desk.id("Onda")}, {"afterId", talk.desk.id("Brisa")}});
    talk.use("move_in_queue", {{"songId", talk.desk.id("Vento")}, {"afterId", talk.desk.id("Céu")}});
    talk.answer();
    CHECK(talk.desk.names() == mashup::Names{"Maré", "Lume", "Brisa", "Onda", "Céu", "Vento"});
}

TEST_CASE("A rejected draft replaces misleading AI text, and an order that enters brings its mashups along",
          "[auto_mode][review]")
{
    SECTION("Hard rejection replaces AI text so it does not claim changes that did not happen")
    {
        AutoTalk talk;
        REQUIRE_FALSE(talk.enableAutoMode());
        REQUIRE(talk.agent.texts.size() == 1);
        talk.acceptLatestPrompt();
        talk.use("move_in_queue", {{"songId", talk.desk.id("Vento")}, {"afterId", talk.desk.id("Maré")}});
        talk.answer();
        REQUIRE_FALSE(talk.client.undo(talk.lastTurn().id));
        talk.desk.turns();

        // The AI insists on what the person took back.
        talk.desk.add("Onda", kMid);
        talk.advance(20s);
        REQUIRE(talk.agent.texts.size() == 2);
        talk.acceptLatestPrompt();
        const auto before = talk.desk.names();
        talk.use("move_in_queue", {{"songId", talk.desk.id("Vento")}, {"afterId", talk.desk.id("Maré")}});
        talk.answer("Coloquei Vento logo depois de Maré.");

        const auto round = talk.lastTurn();
        CHECK(round.state == State::Done);
        CHECK(round.changes.empty());
        CHECK(round.answer.find("Coloquei Vento") == std::string::npos);
        CHECK(round.answer.find("como estava") != std::string::npos);
        CHECK(talk.desk.names() == before);
    }

    SECTION("The new order and the mashup of the same round both enter")
    {
        AutoTalk talk({{"Maré", {}}, {"Lume", kBaseNear}, {"Vento", kFast}, {"Brisa", kFastNear}});
        talk.desk.holdSeparating = true;
        REQUIRE_FALSE(talk.enableAutoMode());
        REQUIRE(talk.agent.texts.size() == 1);
        talk.acceptLatestPrompt();

        // The order gains nothing in the fluency estimate, which used to keep the queue as it was.
        talk.use("make_mashup", {{"voiceId", talk.desk.id("Maré")}, {"baseId", talk.desk.id("Lume")}});
        talk.use("move_in_queue", {{"songId", talk.desk.id("Brisa")}, {"afterId", talk.desk.id("Lume")}});
        talk.answer("Troquei a ordem e pedi um mashup.");

        const auto round = talk.lastTurn();
        CHECK(round.state == State::Done);
        CHECK(talk.desk.names() == mashup::Names{"Maré", "Lume", "Brisa", "Vento"});
        CHECK(round.answer.find("Troquei a ordem") != std::string::npos);
        CHECK(round.answer.find("Mantive a ordem") == std::string::npos);
        CHECK(talk.desk.waitStep(Step::Separating).voice == "Maré");
        talk.desk.holdSeparating = false;
        CHECK(talk.desk.waitEnd().text == "Mashup adicionado entre “Maré” e “Lume”.");
    }
}

TEST_CASE("Automatic mashups wait while the mashup picker or transition editor is open", "[auto_mode][review]")
{
    AutoTalk talk({{"Maré", {}}, {"Lume", {}}, {"Vento", {}}, {"Brisa", {}}});
    talk.desk.holdSeparating = true;
    REQUIRE_FALSE(talk.enableAutoMode());
    REQUIRE(talk.agent.texts.size() == 1);
    talk.acceptLatestPrompt();
    talk.use("make_mashup", {{"voiceId", talk.desk.id("Maré")}, {"baseId", talk.desk.id("Lume")}});
    talk.use("make_mashup", {{"voiceId", talk.desk.id("Vento")}, {"baseId", talk.desk.id("Brisa")}});
    talk.answer();

    // First mashup finishes.
    CHECK(talk.desk.waitStep(Step::Separating).voice == "Maré");
    talk.desk.holdSeparating = false;
    CHECK(talk.desk.waitEnd().text == "Mashup adicionado entre “Maré” e “Lume”.");

    // Person opens the mashup picker before the second automatic mashup starts: auto mode must wait.
    talk.desk.holdSeparating = true;
    talk.desk.room->chooseMashup();
    talk.desk.turns();
    REQUIRE(talk.desk.room->state().mashup);
    REQUIRE(talk.desk.room->state().mashup->step == Step::Choosing);
    talk.advance(5s);
    REQUIRE(talk.desk.room->state().mashup);
    CHECK(talk.desk.room->state().mashup->step == Step::Choosing);

    // Person closes mashup picker and opens the transition editor: auto mode must still wait.
    talk.desk.room->cancelMashup();
    REQUIRE_FALSE(talk.desk.room->editTransition(talk.desk.id("Brisa")));
    talk.desk.turns();
    REQUIRE(talk.desk.room->state().editor.has_value());
    talk.advance(5s);
    CHECK(talk.desk.room->state().editor.has_value());
    CHECK_FALSE(talk.desk.room->state().mashup.has_value());

    // Once the transition editor closes, the queued mashup starts cleanly.
    talk.desk.room->cancelTransition();
    talk.advance(500ms);
    CHECK(talk.desk.waitStep(Step::Separating).voice == "Vento");
    talk.desk.holdSeparating = false;
    CHECK(talk.desk.waitEnd().text == "Mashup adicionado entre “Vento” e “Brisa”.");
}

TEST_CASE("Auto mode stays on during agent checks, new conversation, and switching to a ready agent",
          "[auto_mode][review]")
{
    AutoTalk talk({{"Maré", {}}, {"Lume", kFast}, {"Vento", kBaseNear}});
    REQUIRE_FALSE(talk.enableAutoMode());
    REQUIRE(talk.agent.texts.size() == 1);
    talk.acceptLatestPrompt();
    talk.answer();

    // Re-checking agents must not turn auto mode off while verification is pending.
    talk.client.checkAgents();
    talk.advance(1s);
    CHECK(talk.client.state().autoMode.on);
    CHECK_FALSE(talk.client.state().autoMode.problem.has_value());
    talk.agent.settle();
    CHECK(talk.client.state().autoMode.on);

    // Starting a new conversation keeps auto mode on and resumes on the next trigger.
    talk.client.newConversation();
    CHECK(talk.client.state().autoMode.on);
    talk.desk.add("Brisa", kFastNear);
    talk.advance(20s);
    REQUIRE(talk.agent.texts.size() == 2);
    talk.acceptLatestPrompt();
    talk.answer();

    // Switching to another ready agent keeps auto mode on and runs future rounds on the new agent.
    REQUIRE_FALSE(talk.client.chooseAgent(chat::Agent::Codex));
    CHECK(talk.client.state().autoMode.on);
    talk.desk.add("Onda", kMid);
    talk.advance(20s);
    REQUIRE(talk.agent.texts.size() == 3);
    CHECK(talk.agent.readers.back() == agent::AgentKind::Codex);
    talk.acceptLatestPrompt();
    talk.answer();
}

TEST_CASE("Destroying Chat without detach removes its CommandBus observer cleanly", "[auto_mode][review]")
{
    mashup::Desk desk;
    desk.add("Maré");
    desk.add("Lume");
    DraftSession drafts{
        desk.bus, [&](const auto &commands, const auto &after) { return desk.room->assemble(commands, after); },
        [&](const auto &commands, const auto &now) { return room::refit(commands, now, desk.room->held()); }};
    mcp::RoomTools tools{
        {drafts, *desk.room, desk.analyses, [] { return StemModelStatus{.state = StemModelStatus::State::Ready}; }}};
    chat::test::Agent agent;
    std::chrono::steady_clock::time_point now{};
    int clockReads = 0;

    {
        auto client = std::make_unique<chat::Chat>(
            [&] {
                ++clockReads;
                return now;
            },
            chat::Preferences{chat::Agent::Claude}, [](const chat::Preferences &) {});
        agent.onEvent([&](const agent::Event &event) { client->agentSaid(event); });
        client->attach({drafts, tools, *desk.room, agent, [] {}, [] {}}, desk.bus, desk.clock,
                       {"http://127.0.0.1:1111/mcp", "first"});
        agent.settle();
        REQUIRE_FALSE(client->setAutoMode(true));
        agent.settle();
        // Intentionally destroy `client` without calling detach().
        agent.onEvent([](const agent::Event &) {});
    }

    const int readsAfterDestroy = clockReads;
    REQUIRE(desk.bus.execute(AddToQueueCommand{generateId(), "Nova.wav"}).ok);
    CHECK(clockReads == readsAfterDestroy);
}

TEST_CASE("With shuffle enabled, auto mode keeps queue order and still adjusts transitions and neighbor mashups",
          "[auto_mode][review]")
{
    AutoTalk talk({{"Maré", {}}, {"Lume", {}}, {"Vento", {}}, {"Brisa", {}}});
    REQUIRE_FALSE(talk.desk.room->setShuffle(true));
    talk.desk.turns();
    const auto shuffledOrder = talk.desk.names();
    const auto queue = talk.desk.bus.snapshot().queue;
    REQUIRE(queue.size() == 4);

    REQUIRE_FALSE(talk.enableAutoMode());
    REQUIRE(talk.agent.texts.size() == 1);
    talk.acceptLatestPrompt();

    // Order changes are refused while shuffle is on.
    CHECK(talk.runTool("move_in_queue", {{"songId", queue[3].id}, {"afterId", queue[0].id}}).isError);
    // Transitions and neighbor mashups still work.
    talk.use("set_transition", {{"songId", queue[1].id}, {"type", "cut"}});
    talk.use("make_mashup", {{"voiceId", queue[2].id}, {"baseId", queue[3].id}});
    talk.answer();

    CHECK(talk.lastTurn().state == State::Done);
    CHECK(talk.desk.names() == shuffledOrder);
    REQUIRE(talk.desk.bus.snapshot().queue[1].chosenTransition);
    CHECK(talk.desk.bus.snapshot().queue[1].chosenTransition->type == TransitionType::Cut);
    CHECK(talk.desk.waitEnd().text.find("Mashup adicionado entre") != std::string::npos);
}

namespace
{
using Pair = std::pair<std::string, std::string>;

// "M1" to "M<count>". All alike, so that any two in a row fit and only their places tell them apart.
std::vector<std::pair<std::string, mashup::Music>> alikeSongs(int count)
{
    std::vector<std::pair<std::string, mashup::Music>> songs;
    for (int i = 1; i <= count; ++i)
        songs.emplace_back("M" + std::to_string(i), mashup::Music{});
    return songs;
}

// Goes on by itself until nothing else happens. The AI answers every round with what `suggest_mashups` gives it, and
// each mashup stops halfway, so that the test sees all of them. Only looks at the mashups that start: whether they
// come from new rounds of the AI or from a list that the app keeps is up to the app.
struct BatchRun
{
    enum class Ending
    {
        Done,
        Failed,
        Cancelled,
    };
    struct Attempt
    {
        Pair songs;
        // Of the voice, among the songs of the queue that are not mashups, when the mashup started.
        std::size_t place = 0;
    };

    AutoTalk &talk;
    // How the first mashup ends. The others end well.
    Ending first = Ending::Done;
    std::vector<Attempt> attempts{};
    // An AI that forgets asks for this pair again in every round.
    std::optional<Pair> insisted{};

    void askForMashups()
    {
        if (insisted)
            talk.runTool("make_mashup",
                         {{"voiceId", talk.desk.id(insisted->first)}, {"baseId", talk.desk.id(insisted->second)}});
        const auto suggested = talk.runTool("suggest_mashups");
        INFO(suggested.text);
        REQUIRE_FALSE(suggested.isError);
        // The app refuses the ones that do not go in this round.
        const auto answer = wire::parse(suggested.text);
        for (const auto &pair : answer["pairs"].array())
            talk.runTool("make_mashup", {{"voiceId", pair["voiceId"].str()}, {"baseId", pair["baseId"].str()}});
    }

    void finishMashup()
    {
        const auto mashup = talk.desk.waitStep(Step::Building);
        const auto project = talk.desk.bus.snapshot();
        std::size_t place = 0;
        for (const auto &entry : project.queue)
        {
            if (entry.fileName == mashup.voice + ".wav")
                break;
            const auto media = std::ranges::find(project.media, entry.mediaId.value(), &MediaItem::id);
            REQUIRE(media != project.media.end());
            place += media->mashup ? 0 : 1;
        }
        const auto ending = attempts.empty() ? first : Ending::Done;
        attempts.push_back({{mashup.voice, mashup.base}, place});

        if (ending != Ending::Done)
            insisted = attempts.back().songs;
        if (ending == Ending::Cancelled)
            talk.desk.room->cancelMashup();
        talk.desk.failBuilding = ending == Ending::Failed;
        talk.desk.holdBuilding = false;
        const auto tone = talk.desk.waitEnd().tone;
        talk.desk.failBuilding = false;
        talk.desk.holdBuilding = true;
        CHECK(tone == (ending == Ending::Done     ? room::Notice::Tone::Success
                       : ending == Ending::Failed ? room::Notice::Tone::Error
                                                  : room::Notice::Tone::Info));
    }

    void untilQuiet()
    {
        talk.desk.holdBuilding = true;
        // More than the pause between two rounds, for a few times in a row.
        int quiet = 0;
        for (int step = 0; step < 150 && quiet < 4; ++step)
        {
            if (talk.desk.room->state().mashup)
                finishMashup();
            else if (!talk.agent.accepting.empty())
            {
                talk.acceptLatestPrompt();
                askForMashups();
                talk.answer("Pedi mashups.");
            }
            else
            {
                talk.advance(20s);
                const bool goesOn = talk.desk.room->state().mashup || !talk.agent.accepting.empty();
                quiet = goesOn ? 0 : quiet + 1;
            }
        }
        INFO("Mashups started: " << attempts.size());
        REQUIRE(quiet == 4);
    }

    bool repeated() const
    {
        std::vector<Pair> pairs;
        for (const auto &attempt : attempts)
            pairs.push_back(attempt.songs);
        std::ranges::sort(pairs);
        return std::ranges::adjacent_find(pairs) != pairs.end();
    }
};
} // namespace

TEST_CASE("The first automatic mashups are not all at the start when the rest of the queue fits as well",
          "[auto_mode][batches]")
{
    constexpr std::size_t songs = 12;
    AutoTalk talk(alikeSongs(songs));
    BatchRun run{talk};
    talk.desk.holdBuilding = true;
    REQUIRE_FALSE(talk.enableAutoMode());
    REQUIRE(talk.agent.texts.size() == 1);

    SECTION("The AI follows the suggestions of the app")
    {
    }
    SECTION("The AI brings three pairs together at the start by changing the order")
    {
        talk.acceptLatestPrompt();
        // M1 M7 M2 M8 M3 M9 M4 M5 M6 M10 M11 M12. The app may refuse any of these.
        const std::vector<Pair> grouped{{"M1", "M7"}, {"M2", "M8"}, {"M3", "M9"}};
        for (const auto &[voice, base] : grouped)
            talk.runTool("move_in_queue", {{"songId", talk.desk.id(base)}, {"afterId", talk.desk.id(voice)}});
        for (const auto &[voice, base] : grouped)
            talk.runTool("make_mashup", {{"voiceId", talk.desk.id(voice)}, {"baseId", talk.desk.id(base)}});
        // What was refused gives way to what the app suggests.
        run.askForMashups();
        talk.answer("Juntei três duplas no começo.");
    }

    run.untilQuiet();
    REQUIRE(run.attempts.size() >= 2);
    // The first batch only: a later one that gets to the end of the queue does not make up for it.
    const auto batch = std::min<std::size_t>(run.attempts.size(), 3);
    std::string places;
    for (std::size_t i = 0; i < batch; ++i)
        places += run.attempts[i].songs.first + "+" + run.attempts[i].songs.second + " at " +
                  std::to_string(run.attempts[i].place) + "; ";
    INFO(places);
    CHECK(std::any_of(run.attempts.begin(), run.attempts.begin() + std::ptrdiff_t(batch),
                      [](const auto &attempt) { return attempt.place >= songs / 2; }));
}

TEST_CASE("Automatic mashups go on in batches after one is done, fails or is cancelled, and never repeat a pair",
          "[auto_mode][batches]")
{
    // Many more good pairs than what fits in one batch of three.
    AutoTalk talk(alikeSongs(24));
    BatchRun run{talk};
    SECTION("Done")
    {
        run.first = BatchRun::Ending::Done;
    }
    SECTION("Failed")
    {
        run.first = BatchRun::Ending::Failed;
    }
    SECTION("Cancelled by the person")
    {
        run.first = BatchRun::Ending::Cancelled;
    }

    talk.desk.holdBuilding = true;
    REQUIRE_FALSE(talk.enableAutoMode());
    run.untilQuiet();
    REQUIRE_FALSE(run.attempts.empty());

    // Nobody touched the queue, so only the end of the mashups can have brought the next batch.
    CHECK(run.attempts.size() > 3);
    CHECK_FALSE(run.repeated());
    CHECK(talk.client.state().autoMode.on);

    // A new song brings a new round, where the AI insists on the pair that did not work.
    const auto prompts = talk.agent.texts.size();
    talk.desk.add("Nova");
    run.untilQuiet();
    CHECK(talk.agent.texts.size() > prompts);
    CHECK_FALSE(run.repeated());
}

TEST_CASE("Three pairs fit in six songs but not in the first six of a long set", "[auto_mode][batches]")
{
    const auto count = GENERATE(6, 52);
    AutoTalk talk(alikeSongs(count));
    REQUIRE_FALSE(talk.enableAutoMode());
    talk.acceptLatestPrompt();
    for (int n = 1; n <= 5; n += 2)
    {
        const auto reply = talk.runTool("make_mashup", {{"voiceId", talk.desk.id("M" + std::to_string(n))},
                                                        {"baseId", talk.desk.id("M" + std::to_string(n + 1))}});
        CHECK(reply.isError == (count == 52 && n > 1));
    }
}

TEST_CASE("A transition chosen during preparation survives the batches under way, and the next round may change it",
          "[auto_mode][batches]")
{
    AutoTalk talk(alikeSongs(12));
    BatchRun run{talk};
    talk.desk.holdBuilding = true;
    REQUIRE_FALSE(talk.enableAutoMode());
    talk.acceptLatestPrompt();
    talk.use("make_mashup", {{"voiceId", talk.desk.id("M1")}, {"baseId", talk.desk.id("M2")}});
    talk.use("make_mashup", {{"voiceId", talk.desk.id("M11")}, {"baseId", talk.desk.id("M12")}});
    talk.answer();
    run.finishMashup();
    REQUIRE_FALSE(talk.desk.room->editTransition(talk.desk.id("M12")));
    const auto editor = talk.desk.room->state().editor;
    REQUIRE(editor);
    REQUIRE_FALSE(talk.desk.room->applyTransition(editor->id, TransitionType::Cut, 0));
    run.untilQuiet();
    CHECK(run.attempts.size() >= 2);
    CHECK(std::ranges::find(run.attempts, Pair{"M11", "M12"}, &BatchRun::Attempt::songs) == run.attempts.end());
    const auto choice = talk.desk.entry("M12").chosenTransition;
    REQUIRE(choice);
    CHECK(choice->type == TransitionType::Cut);

    // A new round looks at the whole queue again.
    const auto prompts = talk.agent.texts.size();
    talk.desk.add("Nova");
    talk.advance(20s);
    REQUIRE(talk.agent.texts.size() == prompts + 1);
    talk.acceptLatestPrompt();
    talk.use("set_transition", {{"songId", talk.desk.id("M12")}, {"type", "crossfade"}, {"beats", 16}});
    talk.answer();
    CHECK(talk.desk.entry("M12").chosenTransition->type == TransitionType::Crossfade);
}

TEST_CASE("The DJ announces all batches and reports each result without adding surprise pairs", "[auto_mode][plan]")
{
    using Status = chat::AutoMode::Mashup::Status;
    AutoTalk talk(alikeSongs(24));
    BatchRun run{talk};
    talk.desk.holdBuilding = true;
    REQUIRE_FALSE(talk.enableAutoMode());
    talk.acceptLatestPrompt();
    run.askForMashups();
    talk.answer("Pedi mashups.");
    const auto announced = talk.client.state().autoMode.mashups;
    REQUIRE(announced.size() > 3);
    CHECK(announced.front().status == Status::Preparing);
    CHECK(announced.back().status == Status::Queued);
    CHECK(talk.lastTurn().answer.find(std::to_string(announced.size()) + " mashups") != std::string::npos);
    CHECK(talk.lastTurn().answer.find("próximos lotes") != std::string::npos);
    run.first = BatchRun::Ending::Cancelled;
    run.untilQuiet();
    const auto finished = talk.client.state().autoMode.mashups;
    REQUIRE(finished.size() == announced.size());
    REQUIRE(run.attempts.size() == announced.size());
    for (std::size_t i = 0; i < finished.size(); ++i)
    {
        CHECK(run.attempts[i].songs == Pair{announced[i].voice, announced[i].base});
        CHECK(finished[i].status == (i == 0 ? Status::Cancelled : Status::Ready));
    }
    REQUIRE_FALSE(talk.client.setAutoMode(false));
    CHECK(talk.client.state().autoMode.mashups.empty());
}
