// Acceptance tests of shuffle outside the Sala (RF-07, RF-10, RF-12, RF-31, #210): what the page asks for and hears,
// and a request to the AI that turns it on or off. The tools, the draft, the chat and the Sala are the real ones. What
// shuffle does to the queue and to the mix is in tests/RoomShuffleTests.cpp.
#include "ChatConversation.h"
#include "CommandBridge.h"
#include "Draft.h"
#include "Json.h"
#include "QueueEdits.h"
#include "TestMusic.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <memory>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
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

namespace
{
// Shuffle is on, "Sol" is over and "Lua" plays, far from its change. The AI puts "Sol" in the queue, where a song goes
// back or enters once more.
struct Adding : Shuffling
{
    const bool isNew = GENERATE(false, true);
    const Id media = *bus.snapshot().queue.front().mediaId;

    Adding()
    {
        REQUIRE_FALSE(room.setShuffle(true));
        nextSong();
        REQUIRE(room.state().played.size() == 1);
        REQUIRE(next().size() == 7);
    }
    Json put()
    {
        return call("add_to_queue", isNew ? Object{{"mediaId", media}} : Object{{"songId", a}});
    }
    // In a place that the end of the queue or its start would not explain. The AI may draw again.
    Json putInside()
    {
        for (int i = 0; i < 40; ++i)
        {
            auto answer = put();
            const auto songs = nextIn(answer);
            const auto added = answer["songId"].str();
            if (songs.front() != added && songs.back() != added)
                return answer;
            call("undo");
        }
        FAIL("Every draw was the start or the end of the queue");
        return {};
    }
    bool undo()
    {
        const auto done = bus.undo([this](const auto &now, const auto &then) { return room.review(now, then); }).ok;
        room.update();
        return done;
    }
};
// With one name for the new entry, whose id is another one each time.
Ids shown(Ids ids, const Id &added)
{
    std::ranges::replace(ids, added, Id{"new"});
    return ids;
}
} // namespace

TEST_CASE_METHOD(Adding, "With shuffle on, the AI adds a song in the same places where the person would have it drawn",
                 "[shuffle_request][adding]")
{
    const bool isNear = GENERATE(false, true);
    CAPTURE(isNew, isNear);
    // The same music at the end, a song that the person put in its place, and two with a transition between them.
    const auto again = generateId();
    REQUIRE(bus.executeGroup("Add", {AddToQueueCommand{again, "Sol.wav"}, LinkQueueEntryCommand{again, media}}).ok);
    const auto songs = next();
    REQUIRE_FALSE(room.move(songs[1], songs[2]));
    REQUIRE(bus.execute(SetChosenTransitionCommand{songs[5], ChosenTransition{TransitionType::Cut, 0, songs[4]}}).ok);
    if (isNear)
        playhead.now.sample = room.state().playback->changeSample - 20 * rate;
    room.update();
    const auto before = next();
    REQUIRE(before.back() == again);

    std::set<Ids> byPerson, byAi;
    for (int i = 0; i < 40; ++i)
    {
        REQUIRE_FALSE(room.requeueSong(a));
        const auto queue = bus.snapshot().queue;
        const auto added = std::ranges::find(queue, std::optional(a), &QueueEntry::replacesEntryId);
        REQUIRE(added != queue.end());
        byPerson.insert(shown(next(), added->id));
        REQUIRE(undo());
        REQUIRE(next() == before);
    }
    REQUIRE(byPerson.size() > 2);

    begin();
    for (int i = 0; i < 40; ++i)
    {
        const auto answer = put();
        byAi.insert(shown(nextIn(answer), answer["songId"].str()));
        call("undo");
    }
    // The person never hears it twice in a row either.
    CHECK_FALSE(byAi.contains([&] {
        auto atEnd = before;
        atEnd.push_back("new");
        return atEnd;
    }()));
    CHECK(byAi == byPerson);
}

TEST_CASE_METHOD(Adding, "The place that the AI saw for the song that it added is the one that enters, in one step",
                 "[shuffle_request][adding]")
{
    CAPTURE(isNew);
    const auto before = bus.snapshot();
    const auto theirs = next();
    begin();
    const auto answer = putInside();
    const auto added = answer["songId"].str();
    const auto drawn = nextIn(answer);
    CHECK(without(drawn, added) == theirs);
    // One thing for the AI to take back, and doing it again brings the same place.
    CHECK(nextIn(call("undo")) == theirs);
    CHECK(nextIn(call("redo")) == drawn);
    CHECK(bus.snapshot() == before);

    finish();
    REQUIRE(turn().state == State::Proposed);
    // Nothing about the songs that only made room for it.
    const auto place = std::ranges::find(drawn, added) - drawn.begin() + 1;
    CHECK(turn().changes == Changes{{"Sol", "nova na fila", std::to_string(place) + "º lugar"}});
    accept();
    REQUIRE(turn().state == State::Done);
    CHECK(next() == drawn);
    // Another draw may move all of them.
    CHECK(std::ranges::none_of(bus.snapshot().queue, &QueueEntry::fixed));

    REQUIRE_FALSE(client.undo(turn().id));
    room.update();
    CHECK(bus.snapshot().queue == before.queue);
    CHECK(isOn());
    checkFree();
}

TEST_CASE_METHOD(Adding, "The queue changes while the person reads the proposal, and the added song keeps its draw",
                 "[shuffle_request][adding]")
{
    const std::string what =
        GENERATE("a song came in", "the next song started", "the person moved a song", "the person took a song out");
    CAPTURE(isNew, what);
    begin();
    const auto answer = putInside();
    const auto drawn = nextIn(answer);
    finish();
    REQUIRE(turn().state == State::Proposed);
    // As in the shuffle of the AI: the drawn songs keep their order in the places that are free now.
    const auto first = drawn.front(), last = drawn.back();
    auto expected = drawn;
    if (what == "a song came in")
        expected.push_back(add("Novo"));
    else if (what == "the next song started")
    {
        nextSong();
        REQUIRE(room.state().playback->song.id == first);
        expected = without(drawn, first);
    }
    else if (what == "the person moved a song")
    {
        REQUIRE_FALSE(room.move(last, std::nullopt));
        expected = without(drawn, last);
        expected.insert(expected.begin(), last);
    }
    else
    {
        REQUIRE_FALSE(room.remove(last));
        expected = without(drawn, last);
    }
    const auto theirs = next();
    accept();
    REQUIRE(turn().state == State::Done);
    CHECK(next() == expected);
    REQUIRE_FALSE(client.undo(turn().id));
    room.update();
    CHECK(next() == theirs);
    checkFree();
}

TEST_CASE_METHOD(Adding, "The mode that the request leaves is the one that says where a song of the AI goes",
                 "[shuffle_request][adding]")
{
    const bool on = GENERATE(false, true);
    CAPTURE(isNew, on);
    if (on)
        REQUIRE_FALSE(room.setShuffle(false));
    begin();
    call("set_shuffle", {{"on", on}});
    if (on)
        putInside();
    else
        for (int i = 0; i < 10; ++i)
        {
            const auto answer = put();
            CHECK(nextIn(answer).back() == answer["songId"].str());
            call("undo");
        }
}

TEST_CASE_METHOD(Adding, "With shuffle on, a song that the AI puts after another one stays there",
                 "[shuffle_request][adding]")
{
    CAPTURE(isNew);
    auto expected = next();
    begin();
    const auto answer =
        call("add_to_queue", {{isNew ? "mediaId" : "songId", isNew ? media : a}, {"afterId", expected[2]}});
    const auto added = answer["songId"].str();
    expected.insert(expected.begin() + 3, added);
    CHECK(nextIn(answer) == expected);
    finish();
    accept();
    CHECK(next() == expected);
    const auto queue = bus.snapshot().queue;
    CHECK(std::ranges::count_if(queue, &QueueEntry::fixed) == 1);
    CHECK(std::ranges::find(queue, added, &QueueEntry::id)->fixed);
}

TEST_CASE_METHOD(Adding, "The AI chooses the transition into the song that it added in a drawn place",
                 "[shuffle_request][adding][transition]")
{
    CAPTURE(isNew);
    beat = std::make_shared<media::AudioAnalysis>(mix::test::music(a, 120));
    room.update();
    begin();
    const auto answer = putInside();
    const auto added = answer["songId"].str();
    const auto drawn = nextIn(answer);
    const auto previous = *std::prev(std::ranges::find(drawn, added));
    call("set_transition", {{"songId", added}, {"type", "cut"}});
    finish();
    accept();
    REQUIRE(turn().state == State::Done);
    CHECK(next() == drawn);
    const auto queue = bus.snapshot().queue;
    CHECK(std::ranges::find(queue, added, &QueueEntry::id)->chosenTransition ==
          ChosenTransition{TransitionType::Cut, 0, previous});
}

TEST_CASE_METHOD(Adding,
                 "The next change starts, and the transition goes with the song that was drawn to be the next one",
                 "[shuffle_request][adding][transition]")
{
    CAPTURE(isNew);
    beat = std::make_shared<media::AudioAnalysis>(mix::test::music(a, 120));
    room.update();
    const auto first = next().front();
    begin();
    Id added;
    Ids drawn;
    for (int i = 0; i < 60 && (added.empty() || drawn.front() != added); ++i)
    {
        if (i > 0)
            call("undo");
        const auto answer = put();
        added = answer["songId"].str();
        drawn = nextIn(answer);
    }
    REQUIRE(drawn.front() == added);
    call("set_transition", {{"songId", added}, {"type", "cut"}});
    finish();
    nextSong();
    REQUIRE(room.state().playback->song.id == first);
    accept();
    REQUIRE(turn().state == State::Done);
    CHECK(next() == without(drawn, first));
    const auto queue = bus.snapshot().queue;
    CHECK(std::ranges::find(queue, added, &QueueEntry::id)->chosenTransition ==
          ChosenTransition{TransitionType::Cut, 0, first});
}

namespace
{
Ids idsOf(const std::vector<QueueEntry> &queue)
{
    Ids ids;
    for (const auto &entry : queue)
        ids.push_back(entry.id);
    return ids;
}

// "a" plays, "b" and "c" are still to come, and a request adds other songs, without the Sala.
struct Refitting
{
    CommandBus bus;
    const Id a = song(), b = song(), c = song();
    std::unique_ptr<Draft> draft;
    room::Held held;

    explicit Refitting(bool isOn)
    {
        REQUIRE(bus.execute(SetQueueShuffleCommand{isOn}).ok);
        draft = std::move(Draft::open(bus.snapshot(), bus.revision()).draft);
        REQUIRE(draft);
        held.songs = {{a, ""}};
        held.started = 1;
    }
    Id song()
    {
        const auto media = generateId(), entry = generateId();
        REQUIRE(bus.executeGroup("Add", {ImportMediaCommand{media, "media/" + media + ".wav", {}, 48000, media},
                                         AddToQueueCommand{entry, media + ".wav"}, LinkQueueEntryCommand{entry, media}})
                    .ok);
        return entry;
    }
    // What the request leads to in the project of now.
    Ids entered() const
    {
        const auto fit = room::refit(draft->commands(), bus.snapshot(), held);
        const auto after = Draft::open(bus.snapshot(), bus.revision());
        REQUIRE(after);
        REQUIRE(after.draft->executeGroup("Request", fit.commands).ok);
        return idsOf(after.draft->queue());
    }
};
} // namespace

TEST_CASE("Whatever the draw of the added songs, the ones that came in meanwhile stay at the end, in their order",
          "[shuffle_request][adding]")
{
    const std::size_t newcomers = GENERATE(1, 2);
    CAPTURE(newcomers);
    SECTION("The example of the review")
    {
        Refitting request(false);
        const auto x = generateId(), y = generateId();
        const auto &[a, b, c] = std::tie(request.a, request.b, request.c);
        REQUIRE(request.draft
                    ->executeGroup("Request", {AddToQueueCommand{x, "x.wav"}, AddToQueueCommand{y, "y.wav"},
                                               SetQueueShuffleCommand{true}, MoveInQueueCommand{y, a, false},
                                               MoveInQueueCommand{c, y, false}, MoveInQueueCommand{x, c, false},
                                               MoveInQueueCommand{b, x, false}})
                    .ok);
        Ids expected{a, y, c, x, b};
        for (std::size_t i = 0; i < newcomers; ++i)
            expected.push_back(request.song());
        CHECK(request.entered() == expected);
    }
    SECTION("Every order of three added songs and two others")
    {
        Refitting request(false);
        Ids added{generateId(), generateId(), generateId()};
        for (const auto &song : added)
            REQUIRE(request.draft->execute(AddToQueueCommand{song, "new.wav"}).ok);
        Ids late;
        for (std::size_t i = 0; i < newcomers; ++i)
            late.push_back(request.song());
        Ids order{request.b, request.c, added[0], added[1], added[2]};
        std::ranges::sort(order);
        do
        {
            std::vector<Command> draw{SetQueueShuffleCommand{true}};
            auto last = request.a;
            for (const auto &song : order)
                draw.push_back(MoveInQueueCommand{song, std::exchange(last, song), false});
            REQUIRE(request.draft->executeGroup("Shuffle", draw).ok);
            auto expected = idsOf(request.draft->queue());
            expected.insert(expected.end(), late.begin(), late.end());
            REQUIRE(request.entered() == expected);
            REQUIRE(request.draft->undo().ok);
        } while (std::ranges::next_permutation(order).found);
    }
    SECTION("Shuffle was already on, and each added song has a draw of its own")
    {
        std::set<std::vector<std::size_t>> orders;
        for (std::uint64_t seed = 0; seed < 60; ++seed)
        {
            CAPTURE(seed);
            Refitting request(true);
            Ids added;
            for (std::uint64_t i = 0; i < 3; ++i)
            {
                const auto project = request.draft->snapshot();
                const auto edit = room::inDrawnPlace(
                    project, request.held, room::putSong(project, request.held, project.media[i].id), seed * 3 + i);
                const auto &commands = std::get<std::vector<Command>>(edit);
                REQUIRE(request.draft->executeGroup("Add", commands).ok);
                added.push_back(std::get<AddToQueueCommand>(commands.front()).id);
            }
            auto expected = idsOf(request.draft->queue());
            std::vector<std::size_t> order;
            for (const auto &song : expected)
                if (const auto place = std::ranges::find(added, song); place != added.end())
                    order.push_back(std::size_t(place - added.begin()));
            orders.insert(order);
            for (std::size_t i = 0; i < newcomers; ++i)
                expected.push_back(request.song());
            REQUIRE(request.entered() == expected);
        }
        CHECK(orders.size() == 6);
    }
}

TEST_CASE("An added song that was drawn last stays last when the person moves the one before it",
          "[shuffle_request][adding]")
{
    Refitting request(true);
    const auto d = request.song();
    request.draft = std::move(Draft::open(request.bus.snapshot(), request.bus.revision()).draft);
    REQUIRE(request.draft);
    const auto x = generateId();
    REQUIRE(
        request.draft->executeGroup("Request", {AddToQueueCommand{x, "x.wav"}, MoveInQueueCommand{x, d, false}}).ok);
    REQUIRE(request.bus.execute(MoveInQueueCommand{d, request.a}).ok);
    CHECK(request.entered() == Ids{request.a, d, request.b, request.c, x});
}

TEST_CASE_METHOD(Shuffling,
                 "The AI adds two songs that are drawn in the other order, and what came in stays at the end",
                 "[shuffle_request][adding]")
{
    const bool wasOn = GENERATE(false, true);
    CAPTURE(wasOn);
    if (wasOn)
        REQUIRE_FALSE(room.setShuffle(true));
    const auto media = [&](const Id &song) {
        const auto queue = bus.snapshot().queue;
        return *std::ranges::find(queue, song, &QueueEntry::id)->mediaId;
    };
    const auto one = media(b), other = media(d);
    begin();
    Ids drawn;
    // Until the second one comes before the first, with another song after both.
    for (int i = 0; i < 100 && drawn.empty(); ++i)
    {
        const auto first = call("add_to_queue", {{"mediaId", one}})["songId"].str();
        auto answer = call("add_to_queue", {{"mediaId", other}});
        const auto second = answer["songId"].str();
        if (!wasOn)
            answer = call("set_shuffle", {{"on", true}});
        const auto now = nextIn(answer);
        if (std::ranges::find(now, second) < std::ranges::find(now, first) && now.back() != first)
            drawn = now;
        else
            for (int step = wasOn ? 2 : 3; step > 0; --step)
                call("undo");
    }
    REQUIRE_FALSE(drawn.empty());
    finish();
    auto expected = drawn;
    for (const auto *name : {"Novo", "Outro"})
        expected.push_back(add(name));
    const auto theirs = next();
    accept();
    REQUIRE(turn().state == State::Done);
    CHECK(next() == expected);
    REQUIRE_FALSE(client.undo(turn().id));
    room.update();
    CHECK(next() == theirs);
    checkFree();
}

TEST_CASE("A choice that the request takes back does not come again when the next change starts", "[shuffle_request]")
{
    ProjectSnapshot project;
    for (const auto *name : {"a", "b", "c", "d"})
        project.queue.push_back({generateId(), name});
    const auto id = [&](std::size_t place) { return project.queue[place].id; };
    room::Held held;
    held.songs = {{id(0), ""}, {id(1), ""}};
    held.started = 2;
    const auto fit = room::refit({SetChosenTransitionCommand{id(2), ChosenTransition{TransitionType::Cut, 0, id(1)}},
                                  SetChosenTransitionCommand{id(2), std::nullopt}, MoveInQueueCommand{id(3), id(0)}},
                                 project, held);
    REQUIRE(fit.commands.size() == 3);
    CHECK(std::holds_alternative<MoveInQueueCommand>(fit.commands.back()));
}

TEST_CASE_METHOD(Shuffling, "The AI reads that shuffle draws the place of the songs that it adds",
                 "[shuffle_request][adding]")
{
    const auto all = tools.tools();
    const auto tool = std::ranges::find(all, "add_to_queue", &mcp::Tool::name);
    REQUIRE(tool != all.end());
    INFO(tool->description);
    CHECK(tool->description.find("shuffle") != std::string::npos);
    const auto after = tool->input["properties"]["afterId"]["description"].str();
    INFO(after);
    CHECK(after.find("shuffle") != std::string::npos);
}
