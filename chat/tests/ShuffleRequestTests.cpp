// Acceptance tests of shuffle outside the Sala (RF-07, RF-10, RF-12, RF-31, #210): what the page asks for and hears,
// and a request to the AI that turns it on or off. The tools, the draft, the chat and the Sala are the real ones. What
// shuffle does to the queue and to the mix is in tests/RoomShuffleTests.cpp.
#include "ChatConversation.h"
#include "CommandBridge.h"
#include "Json.h"
#include "TestMusic.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::chat::test;
using State = chat::Turn::State;
using Changes = std::vector<chat::Change>;
using Ids = std::vector<Id>;
using wire::Json;
using wire::Object;

const chat::Change kTurnedOn{"Aleatório", "desligado", "ligado"}, kTurnedOff{"Aleatório", "ligado", "desligado"};

// "Sol" plays, far from its end, and eight songs are still to come. The seed of the Conversation makes every draw the
// same in all runs.
struct Shuffling : Conversation
{
    Shuffling()
    {
        for (const auto *name : {"Rio", "Sul", "Rua", "Flor", "Vento"})
            add(name);
        REQUIRE_FALSE(room.play());
        playhead.now.sample = 5 * rate;
        room.update();
    }
    Id add(const std::string &name)
    {
        const auto media = generateId(), entry = generateId();
        REQUIRE(
            bus.executeGroup("Import",
                             {ImportMediaCommand{media, "media/" + media + ".wav", "hash-" + media, 200 * rate, name},
                              AddToQueueCommand{entry, name + ".wav"}, LinkQueueEntryCommand{entry, media}})
                .ok);
        room.update();
        return entry;
    }

    // The songs still to come, in the project.
    Ids next() const
    {
        Ids ids;
        for (const auto &song : room.state().queue)
            ids.push_back(song.song.id);
        return ids;
    }
    bool isOn() const
    {
        return bus.snapshot().queueShuffle;
    }

    Json call(const std::string &name, Object arguments = {})
    {
        for (const auto &tool : tools.tools())
            if (tool.name == name)
            {
                const auto result = tool.run(std::move(arguments));
                INFO(name << ": " << result.text);
                REQUIRE_FALSE(result.isError);
                return wire::parse(result.text);
            }
        FAIL("No such tool: " << name);
        return {};
    }
    // The same, in the answer of a tool.
    static Ids nextIn(const Json &queue)
    {
        Ids ids;
        for (const auto &song : queue["next"].array())
            ids.push_back(song["id"].str());
        return ids;
    }
    // The person accepts what is on the screen.
    void accept()
    {
        client.tick();
        INFO((turn().problem ? turn().problem->text : "no problem"));
        REQUIRE(turn().state == State::Proposed);
        const auto error = client.accept(turn().proposal);
        INFO((error ? error->message : ""));
        REQUIRE_FALSE(error);
        room.update();
    }
};

Ids without(Ids ids, const Id &song)
{
    std::erase(ids, song);
    return ids;
}
} // namespace

TEST_CASE_METHOD(Shuffling, "The page turns shuffle on and off, knows that it is on, and hears why it cannot change",
                 "[shuffle_request]")
{
    BridgeServices services;
    services.room = &room;
    services.reviewHistory = [this](const auto &current, const auto &proposed) {
        return room.review(current, proposed);
    };
    const auto ask = [&](const std::string &request) {
        Json answer;
        handleRequest(bus, request, services, [&](const std::string &text) { answer = wire::parse(text); });
        INFO(request << " -> " << wire::encode(answer));
        wire::validate(answer, wire::definitions()["Response"]);
        return answer;
    };
    const auto turn = [&](bool on) {
        return ask(std::string(R"({"op":"room","action":{"kind":"setShuffle","on":)") + (on ? "true}}" : "false}}"));
    };
    const auto before = next();
    const auto calm = ask(R"({"op":"readRoom"})")["room"];
    // As with the automatic order, it is only there when it is on.
    CHECK_FALSE(calm.has("shuffle"));
    CHECK(calm["automaticOrder"].boolean());

    const auto on = turn(true);
    INFO(wire::encode(on));
    REQUIRE(on["ok"].boolean());
    CHECK(on["room"]["shuffle"].boolean());
    CHECK_FALSE(on["room"].has("automaticOrder"));
    CHECK(isOn());
    const auto drawn = next();
    CHECK(drawn != before);
    CHECK(nextIn(Object{{"next", on["room"]["queue"]}}) == drawn);
    const auto event = wire::parse(encodeRoom(services));
    wire::validate(event, wire::definitions()["RoomStatus"]);
    CHECK(event["shuffle"].boolean());
    // A second click that comes late draws nothing.
    const auto revision = bus.revision();
    CHECK(turn(true)["ok"].boolean());
    CHECK(bus.revision() == revision);

    REQUIRE(ask(R"({"op":"undo"})")["ok"].boolean());
    CHECK_FALSE(ask(R"({"op":"readRoom"})")["room"].has("shuffle"));
    CHECK(next() == before);
    REQUIRE(ask(R"({"op":"redo"})")["ok"].boolean());
    CHECK(next() == drawn);
    const auto off = turn(false);
    REQUIRE(off["ok"].boolean());
    CHECK_FALSE(off["room"].has("shuffle"));
    CHECK(off["room"]["automaticOrder"].boolean());

    REQUIRE(bus.beginTransaction("Drag").ok);
    const auto refused = turn(true);
    REQUIRE(bus.commitTransaction().ok);
    CHECK_FALSE(refused["ok"].boolean());
    CHECK(refused["error"]["message"].str() == "Não foi possível mudar o modo agora. Tente de novo.");
    CHECK_FALSE(isOn());
    CHECK(ask(R"({"op":"room","action":{"kind":"setShuffle"}})")["error"]["path"].str() == "action.on");
}

TEST_CASE_METHOD(Shuffling, "The AI turns shuffle on in its request: the order that it saw enters in one step",
                 "[shuffle_request]")
{
    const auto before = bus.snapshot();
    begin();
    // A place that was asked for stays, as one that the person chose.
    use("move_in_queue", d);
    const auto moved = nextIn(call("get_queue"));
    REQUIRE(moved.front() == d);
    const auto answer = call("set_shuffle", {{"on", true}});
    CHECK(answer["shuffle"].boolean());
    const auto drawn = nextIn(answer);
    CHECK(drawn != moved);
    CHECK(drawn.front() == d);
    CHECK(std::ranges::is_permutation(drawn, moved));
    // It is already on, so nothing is drawn again.
    CHECK(nextIn(call("set_shuffle", {{"on", true}})) == drawn);
    // One thing for the AI to take back, and doing it again brings the same order.
    const auto undone = call("undo");
    CHECK_FALSE(undone["shuffle"].boolean());
    CHECK(nextIn(undone) == moved);
    CHECK(nextIn(call("redo")) == drawn);
    CHECK(call("get_queue")["shuffle"].boolean());
    CHECK(bus.snapshot() == before);

    finish();
    REQUIRE(turn().state == State::Proposed);
    // One line for the mode, however many songs it moves.
    CHECK(turn().changes == Changes{{"Céu", "3º lugar", "1º lugar"}, kTurnedOn});
    CHECK(turn().heard == "Você vai ouvir na próxima troca.");
    accept();
    REQUIRE(turn().state == State::Done);
    CHECK(turn().changes == Changes{{"Céu", "3º lugar", "1º lugar"}, kTurnedOn});
    CHECK(isOn());
    CHECK(next() == drawn);
    // The drawn songs are still free.
    const auto queue = bus.snapshot().queue;
    CHECK(std::ranges::count_if(queue, &QueueEntry::fixed) == 1);

    REQUIRE_FALSE(client.undo(turn().id));
    CHECK_FALSE(isOn());
    CHECK(bus.snapshot().queue == before.queue);
    checkFree();
}

TEST_CASE_METHOD(Shuffling, "The queue changes while the person reads the proposal, and the drawn order still enters",
                 "[shuffle_request]")
{
    const std::string what = GENERATE("a song came in", "a drawn song started", "the person moved a song",
                                      "the person took a song out", "the person turned shuffle on");
    CAPTURE(what);
    begin();
    const auto drawn = nextIn(call("set_shuffle", {{"on", true}}));
    finish();
    REQUIRE(turn().state == State::Proposed);
    REQUIRE(turn().changes == Changes{kTurnedOn});

    // What nobody asked for by name is in the way of nothing: the rest keeps the order that the AI saw.
    auto expected = drawn;
    if (what == "a song came in")
        expected.push_back(add("Novo"));
    else if (what == "a drawn song started")
    {
        nextSong();
        REQUIRE(room.state().playback->song.id == b);
        expected = without(drawn, b);
    }
    else if (what == "the person moved a song")
    {
        // As in any shuffle, it stays where they put it.
        REQUIRE_FALSE(room.move(c, std::nullopt));
        expected = without(drawn, c);
        expected.insert(expected.begin(), c);
    }
    else if (what == "the person took a song out")
    {
        REQUIRE_FALSE(room.remove(c));
        expected = without(drawn, c);
    }
    else
    {
        REQUIRE_FALSE(room.setShuffle(true));
        // It is what the person already hears, so there is nothing left to ask.
        const auto theirs = bus.snapshot();
        client.tick();
        CHECK(turn().state == State::Done);
        CHECK(turn().changes.empty());
        CHECK(bus.snapshot() == theirs);
        return checkFree();
    }
    const auto theirs = next();
    accept();
    REQUIRE(turn().state == State::Done);
    CHECK(turn().changes == Changes{kTurnedOn});
    CHECK(isOn());
    CHECK(next() == expected);

    // What happened meanwhile stays.
    REQUIRE_FALSE(client.undo(turn().id));
    room.update();
    CHECK_FALSE(isOn());
    CHECK(next() == theirs);
    checkFree();
}

TEST_CASE_METHOD(Shuffling, "The AI turns shuffle off, and the automatic order comes back when the request enters",
                 "[shuffle_request]")
{
    REQUIRE_FALSE(room.setShuffle(true));
    const auto drawn = next();
    beat = std::make_shared<media::AudioAnalysis>(mix::test::music(a, 120));
    room.update();
    REQUIRE(orders == 0);
    begin();
    const auto queue = call("get_queue");
    CHECK((queue.has("shuffle") && queue["shuffle"].boolean()));
    const auto answer = call("set_shuffle", {{"on", false}});
    CHECK_FALSE(answer["shuffle"].boolean());
    // The app chooses the order only when the request ends.
    CHECK(nextIn(answer) == drawn);
    finish();
    REQUIRE(turn().state == State::Proposed);
    CHECK(turn().changes == Changes{kTurnedOff});
    room.update();
    CHECK(orders == 0);
    accept();
    REQUIRE(turn().state == State::Done);
    room.update();
    CHECK_FALSE(isOn());
    CHECK(room.state().automaticOrder);
    CHECK(orders == 1);

    REQUIRE_FALSE(client.undo(turn().id));
    CHECK(isOn());
    CHECK(next() == drawn);
    checkFree();
}

TEST_CASE_METHOD(Shuffling, "A draw of the AI leaves the next song and the open editor alone, also when it enters late",
                 "[shuffle_request]")
{
    // Before the draw, or while the person reads the proposal.
    const bool isLate = GENERATE(false, true);
    const bool isEditor = GENERATE(false, true);
    CAPTURE(isLate, isEditor);
    beat = std::make_shared<media::AudioAnalysis>(mix::test::music(a, 120));
    room.update();
    const auto before = next();
    const auto happen = [&] {
        if (isEditor)
        {
            const auto error = room.editTransition(c);
            INFO((error ? error->message : ""));
            REQUIRE_FALSE(error);
        }
        else
            playhead.now.sample = room.state().playback->changeSample - 20 * rate;
        room.update();
    };
    if (!isLate)
        happen();
    begin();
    const auto drawn = nextIn(call("set_shuffle", {{"on", true}}));
    CHECK(drawn != before);
    finish();
    if (isLate)
        happen();
    accept();
    REQUIRE(turn().state == State::Done);
    const auto now = next();
    CHECK(now != before);
    CHECK(now.front() == b);
    if (isEditor)
    {
        CHECK(now[1] == c);
        CHECK(room.state().editor);
    }
    // The others are in the order that the AI saw.
    const auto rest = [&](Ids ids) { return without(isEditor ? without(std::move(ids), c) : std::move(ids), b); };
    CHECK(rest(now) == rest(drawn));
}

TEST_CASE_METHOD(Shuffling,
                 "A song that the AI and the person moved is still a conflict when the request also shuffles",
                 "[shuffle_request]")
{
    begin();
    use("move_in_queue", d);
    call("set_shuffle", {{"on", true}});
    finish();
    REQUIRE_FALSE(room.move(d, next().back()));
    const auto theirs = bus.snapshot();
    client.tick();
    CHECK(turn().state == State::Conflict);
    CHECK(bus.snapshot() == theirs);
    checkFree();
}

TEST_CASE_METHOD(Shuffling,
                 "The AI draws again by turning shuffle off and on, and the person reads that the order changed",
                 "[shuffle_request]")
{
    REQUIRE_FALSE(room.setShuffle(true));
    const auto before = next();
    begin();
    call("set_shuffle", {{"on", false}});
    const auto drawn = nextIn(call("set_shuffle", {{"on", true}}));
    CHECK(drawn != before);
    finish();
    CHECK(turn().changes == Changes{{.what = "A ordem da fila mudou"}});
    accept();
    REQUIRE(turn().state == State::Done);
    CHECK(isOn());
    CHECK(next() == drawn);
    REQUIRE_FALSE(client.undo(turn().id));
    CHECK(isOn());
    CHECK(next() == before);
}

TEST_CASE_METHOD(Shuffling, "The AI shuffles and changes a transition of the order that it saw, in one step",
                 "[shuffle_request][transition]")
{
    // The draw may also come after the choice, and a request that plays a song is compared in one more way.
    const std::string order = GENERATE("shuffle first", "transition first", "shuffle, transition and play");
    CAPTURE(order);
    beat = std::make_shared<media::AudioAnalysis>(mix::test::music(a, 120));
    room.update();
    const auto before = bus.snapshot();
    const auto theirs = next();
    begin();
    const auto isFirst = order != "transition first";
    auto drawn = isFirst ? nextIn(call("set_shuffle", {{"on", true}})) : theirs;
    CHECK((drawn != theirs) == isFirst);
    const auto previous = drawn[1], song = drawn[2];
    call("set_transition", {{"songId", song}, {"type", "cut"}});
    if (!isFirst)
        drawn = nextIn(call("set_shuffle", {{"on", true}}));
    const bool plays = order == "shuffle, transition and play";
    if (plays)
        call("play_song", {{"songId", drawn.back()}});
    CHECK(bus.snapshot() == before);
    finish();
    INFO((turn().problem ? turn().problem->text : "no problem"));
    REQUIRE(turn().state == State::Proposed);
    accept();
    REQUIRE(turn().state == State::Done);
    CHECK(isOn());
    const auto queue = bus.snapshot().queue;
    const auto entry = std::ranges::find(queue, song, &QueueEntry::id);
    REQUIRE(entry->chosenTransition);
    CHECK(entry->chosenTransition->type == TransitionType::Cut);
    CHECK(entry->chosenTransition->previousEntryId == previous);
    if (plays)
        drawn = without(drawn, drawn.back());
    CHECK((plays ? without(next(), room.state().playback->song.id) : next()).size() >= drawn.size());
    Ids kept;
    for (const auto &each : queue)
        if (std::ranges::find(drawn, each.id) != drawn.end())
            kept.push_back(each.id);
    CHECK(kept == drawn);

    REQUIRE_FALSE(client.undo(turn().id));
    CHECK_FALSE(isOn());
    if (!plays)
        CHECK(bus.snapshot().queue == before.queue);
    checkFree();
}

TEST_CASE_METHOD(Shuffling, "A transition of the drawn order enters while its two songs are still together",
                 "[shuffle_request][transition]")
{
    const std::string what =
        GENERATE("a song came in", "the person moved another song", "the person moved the song before it");
    CAPTURE(what);
    beat = std::make_shared<media::AudioAnalysis>(mix::test::music(a, 120));
    room.update();
    begin();
    const auto drawn = nextIn(call("set_shuffle", {{"on", true}}));
    const auto previous = drawn[drawn.size() - 2], song = drawn.back();
    call("set_transition", {{"songId", song}, {"type", "cut"}});
    finish();
    REQUIRE(turn().state == State::Proposed);
    const auto untouched = bus.revision();
    if (what == "a song came in")
        add("Novo");
    else
    {
        const auto moved = what == "the person moved another song" ? drawn[1] : previous;
        const auto now = next();
        // The first song goes to the end, or it would already be there.
        REQUIRE_FALSE(room.move(moved, now.front() == moved ? std::optional(now.back()) : std::nullopt));
    }
    REQUIRE(bus.revision() != untouched);
    const auto theirs = bus.snapshot();
    if (what == "the person moved the song before it")
    {
        client.tick();
        CHECK(turn().state == State::Conflict);
        CHECK(bus.snapshot() == theirs);
        return checkFree();
    }
    accept();
    REQUIRE(turn().state == State::Done);
    const auto now = next();
    const auto place = std::ranges::find(now, song);
    REQUIRE(place != now.begin());
    CHECK(*std::prev(place) == previous);
    const auto queue = bus.snapshot().queue;
    CHECK(std::ranges::find(queue, song, &QueueEntry::id)->chosenTransition);
}

TEST_CASE_METHOD(Shuffling, "The AI and the person put a song in the same place, and the shuffled request still enters",
                 "[shuffle_request]")
{
    begin();
    use("move_in_queue", d);
    const auto drawn = nextIn(call("set_shuffle", {{"on", true}}));
    finish();
    REQUIRE_FALSE(room.move(d, std::nullopt));
    accept();
    REQUIRE(turn().state == State::Done);
    CHECK(isOn());
    CHECK(next() == drawn);
}
