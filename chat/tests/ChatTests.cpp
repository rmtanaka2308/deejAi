// RF-12, ADR 0012. The playhead and the deadline advance independently, without waiting for wall time.
#include "ChatConversation.h"
#include "TestMusic.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>

namespace
{
using namespace deejai;
using namespace deejai::chat::test;
using namespace std::chrono_literals;
using State = chat::Turn::State;
using Action = chat::Problem::Action;
using Changes = std::vector<chat::Change>;
using Started = std::vector<chat::StartedSong>;
} // namespace

TEST_CASE_METHOD(Conversation, "The preview uses the current queue without assembling it, then waits out a drag",
                 "[chat]")
{
    begin();
    use("remove_from_queue", d);
    REQUIRE_FALSE(room.remove(b));
    const auto before = bus.snapshot();
    finish();
    const auto offer = turn();
    REQUIRE(offer.state == State::Proposed);
    CHECK(offer.changes == Changes{{"Céu", "2º lugar", "fora da fila"}});
    CHECK(offer.heard == "Você vai ouvir daqui a 2 trocas.");
    CHECK(offer.timeLeft == 120);
    CHECK(assemblies == 0);
    REQUIRE_FALSE(offer.proposal.empty());
    advance(119999ms);
    REQUIRE(turn().timeLeft == 1);
    REQUIRE(bus.beginTransaction("Drag").ok);
    REQUIRE_FALSE(client.accept(offer.proposal));
    advance(3min);
    CHECK(turn().state == State::Working);
    CHECK_FALSE(turn().timeLeft);
    CHECK(bus.snapshot() == before);
    REQUIRE(bus.commitTransaction().ok);
    client.tick();
    CHECK(turn().state == State::Done);
    CHECK(turn().changes == offer.changes);
    CHECK(assemblies == 1);
    CHECK(bus.snapshot().queue.size() == 2);
    checkFree();
}

TEST_CASE_METHOD(Conversation, "Only the monotonic clock expires the proposal and releases automatic ordering",
                 "[chat]")
{
    const int left = GENERATE(40, 90, 180);
    const int seconds = left == 40 ? 20 : left == 90 ? 60 : 120;
    CAPTURE(left);
    REQUIRE_FALSE(room.play());
    begin();
    use("remove_from_queue", d);
    advance(3min);
    playhead.now.sample = room.state().playback->changeSample - left * rate;
    finish();
    const auto offer = turn();
    REQUIRE(offer.timeLeft == seconds);
    REQUIRE_FALSE(room.pause());
    advance(1500ms);
    CHECK(turn().timeLeft == seconds - 1);
    REQUIRE_FALSE(room.play());
    if (left == 40)
        nextSong();
    else
        playhead.now.sample = 0;
    beat = std::make_shared<media::AudioAnalysis>(mix::test::music(a, 120));
    room.update();
    CHECK(orders == 0);
    const auto before = bus.snapshot();
    advance(std::chrono::seconds(seconds) - 1501ms);
    CHECK(turn().timeLeft == 1);
    advance(1ms);
    CHECK(turn().state == State::Expired);
    CHECK(turn().movedOn == (left == 40));
    CHECK(client.accept(offer.proposal));
    CHECK(bus.snapshot() == before);
    checkFree();
    room.update();
    CHECK(orders == 1);
}

TEST_CASE_METHOD(Conversation, "Stopping, declining and failures discard edits and queued playback", "[chat]")
{
    const auto end = GENERATE(State::Stopped, State::Declined, State::Failed);
    refuse = end == State::Failed && GENERATE(false, true);
    CAPTURE(end, refuse);
    const auto before = bus.snapshot();
    begin(!refuse);
    use("remove_from_queue", c);
    use("play");
    if (end == State::Stopped)
        REQUIRE_FALSE(client.stop(turn().id));
    else if (end == State::Failed && !refuse)
        client.agentSaid(agent::Failed{noConnection});
    else
    {
        finish();
        if (end == State::Declined)
            REQUIRE_FALSE(client.decline(turn().id));
    }
    CHECK(turn().state == end);
    CHECK(bus.snapshot() == before);
    CHECK(playhead.now.state == Transport::State::stopped);
    checkFree();
}

TEST_CASE_METHOD(Conversation, "A started song leaves only the remaining edits to apply together or conflict again",
                 "[chat]")
{
    const bool movedAgain = GENERATE(false, true);
    REQUIRE_FALSE(room.play());
    begin(false);
    for (const auto &song : {b, c, d})
        use("remove_from_queue", song);
    nextSong();
    const auto before = bus.snapshot();
    const auto previous = bus.lastEdit();
    finish();
    const auto conflict = turn();
    REQUIRE(conflict.state == State::Conflict);
    CHECK(conflict.started == Started{{b, "Lua"}});
    CHECK(conflict.changes == Changes{{"Mar", "1º lugar", "fora da fila"}, {"Céu", "2º lugar", "fora da fila"}});
    REQUIRE(conflict.problem);
    CHECK(std::ranges::is_permutation(conflict.problem->actions, std::vector{Action::ApplyRest, Action::SendAgain}));
    CHECK(bus.snapshot() == before);
    checkFree();
    if (movedAgain)
        nextSong();
    const auto current = bus.snapshot();
    REQUIRE_FALSE(client.applyRest(conflict.id));
    if (movedAgain)
    {
        REQUIRE(turn().state == State::Conflict);
        CHECK(turn().started == Started{{c, "Mar"}});
        CHECK(turn().changes == Changes{{"Céu", "1º lugar", "fora da fila"}});
        CHECK(bus.snapshot() == current);
    }
    else
    {
        REQUIRE(turn().state == State::Done);
        CHECK(turn().changes == conflict.changes);
        REQUIRE(bus.snapshot().queue.size() == 2);
        CHECK(bus.snapshot().queue.back().id == b);
        REQUIRE_FALSE(client.undo(conflict.id));
        CHECK(bus.snapshot().queue == before.queue);
        CHECK(bus.lastEdit() == previous);
    }
    CHECK(agent.texts.size() == 1);
    checkFree();
}

TEST_CASE_METHOD(Conversation, "With no remainder a conflict offers only a new request", "[chat]")
{
    const bool started = GENERATE(true, false);
    REQUIRE_FALSE(room.play());
    begin(false);
    if (started)
    {
        use("remove_from_queue", b);
        nextSong();
    }
    else
    {
        use("move_in_queue", c);
        REQUIRE_FALSE(room.remove(c));
    }
    const auto before = bus.snapshot();
    finish();
    const auto conflict = turn();
    REQUIRE(conflict.state == State::Conflict);
    CHECK(conflict.started == (started ? Started{{b, "Lua"}} : Started{}));
    REQUIRE(conflict.problem);
    CHECK(conflict.problem->actions == std::vector{Action::SendAgain});
    CHECK(client.applyRest(conflict.id));
    CHECK(bus.snapshot() == before);
    checkFree();
}

TEST_CASE_METHOD(Conversation, "A playback failure reports what happened without offering to repeat an edit", "[chat]")
{
    const bool edited = GENERATE(false, true);
    const auto previous = bus.lastEdit();
    begin(false);
    if (edited)
    {
        for (const auto &song : {b, c, d})
            use("remove_from_queue", song);
        use("play");
    }
    use("play_next");
    const auto pending = tools.pending();
    finish();
    const auto result = turn();
    if (edited)
    {
        REQUIRE(result.state == State::Done);
        REQUIRE(pending.size() == 2);
        CHECK(result.answer.starts_with("Pronto.\n\n"));
        CHECK(result.answer.find(pending.front()) != std::string::npos);
        CHECK(result.answer.find(pending.back()) != std::string::npos);
        CHECK(result.answer.find("Não há outra música na fila.") != std::string::npos);
        CHECK_FALSE(result.problem);
        CHECK(client.sendAgain(result.id));
        CHECK(agent.texts.size() == 1);
        CHECK(bus.snapshot().queue.size() == 1);
        REQUIRE_FALSE(client.undo(result.id));
        CHECK(playhead.now.state == Transport::State::playing);
    }
    else
    {
        CHECK(result.state == State::Failed);
        REQUIRE(result.problem);
        CHECK_FALSE(result.problem->text.empty());
    }
    CHECK(bus.lastEdit() == previous);
    checkFree();
}

TEST_CASE_METHOD(Conversation, "Chat follows undo and redo but never crosses another edit", "[chat]")
{
    const bool skip = GENERATE(false, true);
    const auto before = bus.snapshot();
    begin(false);
    use("move_in_queue", c);
    finish();
    REQUIRE(turn().state == State::Done);
    const auto id = turn().id;
    const auto edit = bus.lastEdit();
    REQUIRE(bus.snapshot().queue.at(1).id == c);
    if (skip)
    {
        // Automatic ordering returned the song to its old place. A normal undo would reach the previous edit.
        REQUIRE(bus.executeAutomaticGroup("Order", {MoveInQueueCommand{c, b, false}}).ok);
        room.update();
        REQUIRE(room.review(bus.snapshot(), before).skip);
        REQUIRE(bus.lastEdit() == edit);
    }
    else
    {
        REQUIRE(bus.undo().ok);
        client.tick();
        CHECK(turn().state == State::Undone);
        REQUIRE(bus.redo().ok);
        client.tick();
        CHECK(turn().state == State::Done);
        CHECK_FALSE(turn().undoBlocked);
        REQUIRE_FALSE(room.remove(d));
        REQUIRE(bus.lastEdit() != edit);
    }
    client.tick();
    const auto revision = bus.revision();
    REQUIRE(client.undo(id));
    CHECK(turn().undoBlocked);
    CHECK(turn().state == State::Done);
    CHECK(bus.revision() == revision);
}

TEST_CASE_METHOD(Conversation, "Changing projects drops both active work and a pending remainder without retry",
                 "[chat]")
{
    const bool conflict = GENERATE(false, true);
    REQUIRE_FALSE(room.play());
    begin(false);
    use("remove_from_queue", b);
    use("remove_from_queue", c);
    if (conflict)
    {
        nextSong();
        finish();
        REQUIRE(turn().state == State::Conflict);
    }
    const auto before = bus.snapshot();
    client.detach();
    const auto failed = turn();
    REQUIRE(failed.state == State::Failed);
    REQUIRE(failed.problem);
    CHECK(failed.problem->actions.empty());
    CHECK(client.sendAgain(failed.id));
    CHECK(client.applyRest(failed.id));
    CHECK(bus.snapshot() == before);
    checkFree();
}

TEST_CASE_METHOD(Conversation, "A proposal follows what the person does to the queue while it waits", "[chat]")
{
    begin();
    const bool moves = GENERATE(false, true);
    use(moves ? "move_in_queue" : "remove_from_queue", d);
    finish();
    const auto old = turn();
    REQUIRE(old.state == State::Proposed);
    advance(5s);
    REQUIRE(turn().proposal == old.proposal);
    if (moves)
    {
        REQUIRE_FALSE(room.remove(d));
        client.tick();
        CHECK(turn().state == State::Conflict);
        CHECK(turn().changes == old.changes);
        CHECK(turn().problem->actions == std::vector{Action::SendAgain});
    }
    else
    {
        REQUIRE_FALSE(room.remove(b));
        // Also without a tick() since then.
        CHECK(client.accept(old.proposal));
        CHECK(turn().state == State::Proposed);
        CHECK(turn().proposal != old.proposal);
        CHECK(turn().changes == Changes{{"Céu", "2º lugar", "fora da fila"}});
        CHECK(turn().timeLeft == 115);
        // The person does the same by hand, so nothing is left to answer.
        REQUIRE_FALSE(room.remove(d));
        client.tick();
        CHECK(turn().state == State::Done);
        CHECK(turn().changes.empty());
    }
    checkFree();
}

TEST_CASE_METHOD(Conversation, "The rest waits out a drag and never undoes what the person did after the conflict",
                 "[chat]")
{
    const bool changed = GENERATE(false, true);
    // The song starts before the answer of the AI, or while the proposal that has it waits for the person.
    const bool proposed = GENERATE(false, true);
    CAPTURE(changed, proposed);
    REQUIRE_FALSE(room.play());
    begin(proposed);
    use("remove_from_queue", b);
    use("move_in_queue", d);
    if (proposed)
    {
        finish();
        REQUIRE(turn().changes.size() == 2);
        nextSong();
        client.tick();
    }
    else
    {
        nextSong();
        finish();
    }
    const auto conflict = turn();
    REQUIRE(conflict.state == State::Conflict);
    REQUIRE(conflict.changes == Changes{{"Céu", "2º lugar", "1º lugar"}});
    if (changed)
        REQUIRE_FALSE(room.remove(d));
    const auto before = bus.snapshot();
    REQUIRE(bus.beginTransaction("Drag").ok);
    REQUIRE_FALSE(client.applyRest(conflict.id));
    client.tick();
    CHECK(turn().state == State::Working);
    CHECK(client.send({chat::Words{"Outra coisa"}}));
    CHECK(bus.snapshot() == before);
    REQUIRE(bus.commitTransaction().ok);
    client.tick();
    if (changed)
    {
        CHECK(turn().state == State::Conflict);
        CHECK(turn().problem->actions == std::vector{Action::SendAgain});
        // Only what was left to apply, without the song that had already started.
        CHECK(turn().changes == conflict.changes);
        // By the name on the screen, also for a song that is no longer in the queue.
        CHECK(turn().problem->text.find("“Céu”") != std::string::npos);
        CHECK(turn().problem->text.find("Céu.wav") == std::string::npos);
        CHECK(bus.snapshot() == before);
    }
    else
    {
        CHECK(turn().state == State::Done);
        CHECK(turn().changes == conflict.changes);
        CHECK(bus.snapshot().queue.at(2).id == d);
    }
    CHECK(agent.texts.size() == 1);
    checkFree();
}

TEST_CASE_METHOD(Conversation, "A text refused before the call returns fails its own turn and no other", "[chat]")
{
    const bool hasEarlier = GENERATE(true, false);
    if (hasEarlier)
    {
        begin(false);
        finish();
        REQUIRE(turn().state == State::Done);
    }
    agent.refusesAtOnce = noConnection;
    REQUIRE_FALSE(client.send({chat::Words{"Outro pedido"}}));
    agent.settle();
    const auto turns = client.state().turns;
    REQUIRE(turns.size() == (hasEarlier ? 2 : 1));
    CHECK(turns.back().state == State::Failed);
    REQUIRE(turns.back().problem);
    CHECK(turns.back().problem->text == noConnection.message);
    if (hasEarlier)
    {
        CHECK(turns.front().state == State::Done);
        CHECK_FALSE(turns.front().problem);
    }
    CHECK_FALSE(client.state().blocked);
    CHECK(drafts.canOpen() == DraftSession::Opening::Free);
}

TEST_CASE_METHOD(Conversation, "A text that cannot be sent leaves the conflict as it was", "[chat]")
{
    REQUIRE_FALSE(room.play());
    begin(false);
    use("remove_from_queue", b);
    use("remove_from_queue", c);
    nextSong();
    finish();
    const auto conflict = turn();
    REQUIRE(conflict.state == State::Conflict);
    // Something else holds the only draft.
    const auto other = drafts.open("Outro");
    REQUIRE(other);
    CHECK(client.send({chat::Words{"Outro pedido"}}));
    CHECK(turn() == conflict);
    REQUIRE(drafts.discard(*other));
    REQUIRE_FALSE(client.send({chat::Words{"Outro pedido"}}));
    REQUIRE(client.state().turns.size() == 2);
    CHECK(client.state().turns.front().state == State::Declined);
    CHECK(client.state().turns.back().state == State::Working);
}

TEST_CASE_METHOD(Conversation, "After another project opens, only what is still done says why it stays", "[chat]")
{
    const bool undone = GENERATE(false, true);
    begin(false);
    use("remove_from_queue", d);
    finish();
    const auto id = turn().id;
    if (undone)
        REQUIRE_FALSE(client.undo(id));
    client.detach();
    CHECK(turn().state == (undone ? State::Undone : State::Done));
    CHECK(turn().undoBlocked.has_value() == !undone);
    CHECK(client.undo(id));
}

TEST_CASE_METHOD(Conversation, "A warning about the plan does not touch what the request is doing", "[chat]")
{
    const bool retries = GENERATE(false, true);
    begin();
    if (retries)
        client.agentSaid(agent::Retrying{agent::ErrorCode::NoConnection, "Tentando de novo.", ""});
    else
        client.agentSaid(agent::ToolCall{"1", "get_queue"});
    const auto before = turn();
    REQUIRE(before.retrying.has_value() == retries);
    REQUIRE(before.activity.empty() == retries);
    client.agentSaid(agent::UsageWarning{"Perto do limite.", ""});
    CHECK(turn() == before);
    REQUIRE(client.state().warning);
    CHECK(client.state().warning->text == "Perto do limite.");
}

TEST_CASE_METHOD(Conversation, "The next change starts while a proposal with a transition waits, and it still enters",
                 "[chat]")
{
    beat = std::make_shared<media::AudioAnalysis>(mix::test::music(a, 120));
    REQUIRE_FALSE(room.play());
    room.update();
    begin();
    use("move_in_queue", d);
    for (const auto &tool : tools.tools())
        if (tool.name == "set_transition")
        {
            const auto result = tool.run(wire::Object{{"songId", d}, {"type", "cut"}});
            INFO(result.text);
            REQUIRE_FALSE(result.isError);
        }
    finish();
    REQUIRE(turn().state == State::Proposed);
    CHECK(turn().changes == Changes{{"Céu", "3º lugar", "1º lugar"}, {"Transição para “Céu”: corte seco", "", ""}});
    nextSong();
    REQUIRE(room.state().playback->song.id == b);
    client.tick();
    INFO((turn().problem ? turn().problem->text : "no problem"));
    // The person is not told that they changed something.
    REQUIRE(turn().state == State::Proposed);
    CHECK(turn().changes == Changes{{"Céu", "2º lugar", "1º lugar"}, {"Transição para “Céu”: corte seco", "", ""}});
    REQUIRE_FALSE(client.accept(turn().proposal));
    REQUIRE(turn().state == State::Done);
    const auto queue = bus.snapshot().queue;
    REQUIRE(queue.size() == 4);
    CHECK(queue[2].id == d);
    CHECK(queue[2].chosenTransition == ChosenTransition{TransitionType::Cut, 0, b});
    checkFree();
}

// A choice equal to what was going to play is only kept (RF-39, #464).
namespace
{
struct Mixed : Conversation
{
    Mixed()
    {
        beat = std::make_shared<media::AudioAnalysis>(mix::test::music(a, 120));
        JobStatus analyzed;
        analyzed.kind = JobKind::AnalyzeMedia;
        analyzed.state = JobState::Done;
        room.jobChanged(analyzed);
        for (int i = 0; i < 12; ++i)
            room.update();
        // What the app does by itself into each song.
        for (const auto &queued : room.state().queue)
        {
            REQUIRE(queued.transition);
            REQUIRE(queued.transition->type == TransitionType::BassSwap);
            REQUIRE(queued.transition->beats == 16);
        }
        begin();
    }
    void choose(const Id &song, const std::string &type, double beats)
    {
        for (const auto &tool : tools.tools())
            if (tool.name == "set_transition")
            {
                const auto result = tool.run(wire::Object{{"songId", song}, {"type", type}, {"beats", beats}});
                INFO(result.text);
                REQUIRE_FALSE(result.isError);
            }
    }
};
const chat::Change kept{"Transição para “Lua” continua igual: troca de graves, 16 batidas. A escolha fica guardada.",
                        "", ""};
} // namespace

TEST_CASE_METHOD(Mixed, "A transition that was already going to play is told as kept, and not as a change", "[chat]")
{
    // The AI tries another one and comes back.
    choose(b, "cut", 0);
    choose(b, "bassSwap", 16);
    SECTION("Alone, there is nothing new to hear")
    {
        finish();
        REQUIRE(turn().state == State::Proposed);
        CHECK(turn().changes == Changes{kept});
        CHECK(turn().heard.empty());
    }
    SECTION("With one that changes, the person hears that one")
    {
        choose(c, "crossfade", 8);
        finish();
        REQUIRE(turn().state == State::Proposed);
        CHECK(turn().changes == Changes{kept, {"Transição para “Mar”: troca suave, 8 batidas", "", ""}});
        CHECK(turn().heard == "Você vai ouvir daqui a 2 trocas.");
    }
    // The words stay when it is in the project, where the two are the same.
    const auto offer = turn();
    REQUIRE_FALSE(client.accept(offer.proposal));
    REQUIRE(turn().state == State::Done);
    CHECK(turn().changes == offer.changes);
    CHECK(turn().heard == offer.heard);
    const auto queue = bus.snapshot().queue;
    CHECK(queue[1].chosenTransition == ChosenTransition{TransitionType::BassSwap, 16, a});
    checkFree();
}

TEST_CASE_METHOD(Mixed, "A choice for two songs that the request puts together is still told as a change", "[chat]")
{
    use("move_in_queue", d);
    choose(d, "cut", 0);
    choose(d, "bassSwap", 16);
    finish();
    REQUIRE(turn().state == State::Proposed);
    // Nothing was going to play between them before.
    CHECK(turn().changes ==
          Changes{{"Céu", "3º lugar", "1º lugar"}, {"Transição para “Céu”: troca de graves, 16 batidas", "", ""}});
    CHECK(turn().heard == "Você vai ouvir na próxima troca.");
}
