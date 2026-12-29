// Acceptance tests for the Sala in the contract (RF-30), with a false Sala in place of the engine.
#include "CommandBridge.h"
#include "Json.h"
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::wire;
using Source = BridgeServices::SongSource;
using Paths = std::optional<std::vector<std::string>>;

struct FakeRoom final : room::Control
{
    room::State current;
    std::vector<std::string> calls;
    std::optional<CommandError> refusal;
    std::optional<double> progress;
    std::optional<double> previewElapsed;
    std::optional<std::pair<TransitionType, double>> applied;
    std::optional<std::pair<TransitionType, double>> previewed;
    bool broken = false;

    std::optional<CommandError> called(std::string call)
    {
        calls.push_back(std::move(call));
        // As in the engine, the new state can be read as soon as the call returns.
        if (!refusal)
            current.notices = {{"n", room::Notice::Tone::Info, calls.back()}};
        return refusal;
    }
    room::State state() const override
    {
        return current;
    }
    std::optional<double> readingProgress() const override
    {
        return progress;
    }
    void add(const std::vector<std::string> &paths) override
    {
        if (broken)
            throw std::runtime_error("The disk is gone");
        std::string call = "add";
        for (const auto &path : paths)
            call += " " + path;
        called(call);
    }
    std::optional<CommandError> play() override
    {
        return called("play");
    }
    std::optional<CommandError> pause() override
    {
        return called("pause");
    }
    std::optional<CommandError> next(room::SongChange change,
                                     const std::optional<room::ImmediateTransition> &transition) override
    {
        std::string call = change == room::SongChange::Cut ? "next cut" : "next";
        if (transition)
            call += " type=" + std::to_string(int(transition->type)) +
                    (transition->beats ? " beats=" + std::to_string(int(*transition->beats)) : "");
        return called(call);
    }
    std::optional<CommandError> previous() override
    {
        return called("previous");
    }
    std::optional<CommandError> playSong(const Id &song, room::SongChange change,
                                         const std::optional<room::ImmediateTransition> &transition) override
    {
        std::string call = "playSong " + song + (change == room::SongChange::Cut ? " cut" : "");
        if (transition)
            call += " type=" + std::to_string(int(transition->type)) +
                    (transition->beats ? " beats=" + std::to_string(int(*transition->beats)) : "");
        return called(call);
    }
    std::optional<CommandError> move(const Id &song, const std::optional<Id> &after) override
    {
        return called("move " + song + (after ? " after " + *after : ""));
    }
    std::optional<CommandError> requeueSong(const Id &song, const std::optional<Id> &after) override
    {
        return called("requeue " + song + (after ? " after " + *after : ""));
    }
    std::optional<CommandError> remove(const Id &song) override
    {
        return called("remove " + song);
    }
    void retryNotice(const Id &notice) override
    {
        called("retry " + notice);
    }
    void dismissNotice(const Id &notice) override
    {
        called("dismiss " + notice);
    }
    std::optional<CommandError> acceptSuggestion(const Id &suggestion) override
    {
        return called("accept " + suggestion);
    }
    void dismissSuggestion(const Id &suggestion) override
    {
        called("dismissSuggestion " + suggestion);
    }
    void setSuggestions(bool on) override
    {
        called(on ? "suggestions on" : "suggestions off");
    }
    std::optional<CommandError> editTransition(const Id &song) override
    {
        return called("edit " + song);
    }
    void cancelTransition() override
    {
        called("cancel edit");
    }
    std::optional<CommandError> applyTransition(const Id &editor, TransitionType type, double beats) override
    {
        applied = {type, beats};
        return called("apply " + editor);
    }
    std::optional<double> previewElapsedSeconds() const override
    {
        return previewElapsed;
    }
    std::optional<CommandError> previewTransition(const Id &editor, TransitionType type, double beats) override
    {
        previewed = {type, beats};
        return called("preview " + editor);
    }
    void stopPreview() override
    {
        called("stopPreview");
    }
    void setOrderWaits(bool on) override
    {
        current.orderWaitsForEditor = on;
        called(on ? "order waits" : "order goes on");
    }
    std::optional<CommandError> setShuffle(bool on) override
    {
        return called(on ? "shuffle on" : "shuffle off");
    }
    void chooseMashup() override
    {
        called("choose mashup");
    }
    std::optional<CommandError> makeMashup(const Id &voice, const Id &base) override
    {
        return called("mashup of " + voice + " over " + base);
    }
    void cancelMashup() override
    {
        called("cancel mashup");
    }
};

struct FakeProject final : ProjectControl
{
    State current;
    std::vector<std::string> calls;
    Answer done;

    State state() const override
    {
        return current;
    }
    void save(Answer answer) override
    {
        calls.push_back("save");
        done = std::move(answer);
    }
    void saveAs(Answer answer) override
    {
        calls.push_back("saveAs");
        done = std::move(answer);
    }
    void answerQuestion(Choice choice, Answer answer) override
    {
        calls.push_back(choice == Choice::Save ? "answer save" : choice == Choice::Discard ? "answer discard" : "stay");
        done = std::move(answer);
    }
    void newProject(Answer answer) override
    {
        calls.push_back("newProject");
        done = std::move(answer);
    }
    void openProject(Answer answer) override
    {
        calls.push_back("openProject");
        done = std::move(answer);
    }
    bool answerOffer(const std::string &id, Version version, Answer answer = {}) override
    {
        const std::string name = version == Version::Copy      ? "copy "
                                 : version == Version::Saved   ? "saved "
                                 : version == Version::Cancel  ? "cancel "
                                 : version == Version::Recover ? "recover "
                                 : version == Version::Delete  ? "delete "
                                                               : "later ";
        calls.push_back(name + id);
        if (!current.offer || current.offer->id != id)
            return false;
        current.offer.reset();
        if (answer)
        {
            if (nextOfferAnswer)
            {
                const auto result = *std::exchange(nextOfferAnswer, std::nullopt);
                answer(result);
            }
            else
                answer({});
        }
        return true;
    }
    std::optional<Saved> nextOfferAnswer;
    void dismissMissing() override
    {
        calls.push_back("dismissMissing");
        current.missing.clear();
        current.allMissing = false;
    }
};

struct Session
{
    CommandBus bus;
    BridgeServices services;
    std::vector<Json> answers;

    explicit Session(FakeRoom *room)
    {
        services.room = room;
    }
    void send(const std::string &request)
    {
        handleRequest(bus, request, services, [this](const std::string &text) {
            INFO(text);
            answers.push_back(parse(text));
            validate(answers.back(), definitions()["Response"]);
        });
    }
    // For what is answered at once.
    Json ask(const std::string &request)
    {
        const auto before = answers.size();
        send(request);
        REQUIRE(answers.size() == before + 1);
        return answers.back();
    }
};

const std::string readRoom = R"({"op":"readRoom"})";
std::string request(const std::string &action)
{
    return R"({"op":"room","action":)" + action + "}";
}
// The number changes from one run to the other.
std::string withoutRevision(const Json &room)
{
    auto fields = room.object();
    REQUIRE(fields.erase("revision") == 1);
    return encode(std::move(fields));
}
void refused(const Json &answer, const char *code, const std::string &message)
{
    INFO(encode(answer));
    REQUIRE_FALSE(answer["ok"].boolean());
    CHECK(answer["error"]["code"].str() == code);
    CHECK(answer["error"]["message"].str() == message);
}

TEST_CASE("The page gets the whole state of the Sala, by asking and by the event", "[room]")
{
    // The same text is read by the interface in ui/room/connection.test.ts and shown in contract/README.md.
    const std::string expected =
        R"({"blocked":{"next":"A troca já começou."},"notices":[{"actions":["retry","dismiss"],"id":"n1","text":"Farol.wav não abriu.","tone":"error"},{"actions":["dismiss"],"id":"n2","text":"3 músicas não couberam na fila.","tone":"warning"}],)"
        R"("playback":{"changeSample":20688000,"endSample":20832000,"mix":{"endSample":20832000,)"
        R"("sound":{"bass":{"belowHz":180,"points":[[20750000,-48],[20774000,0]]},"mediaId":"m2","sourceOffsetSamples":96000,"speed":0.963,"startSample":20700000,"volume":[[20700000,-120],[20832000,-6.25]]},)"
        R"("startSample":20688000,"to":{"id":"s2","name":"Lume"},"type":"crossfade"},"song":{"artist":"Nina Sul","bpm":120.5,"id":"s1","name":"Maré","seconds":237},)"
        R"("sound":{"mediaId":"m1","sourceOffsetSamples":48000,"speed":1,"startSample":9456000,"volume":[[20688000,-3.5],[20832000,-120]]},"startSample":9456000,"state":"playing"},)"
        R"("played":[{"id":"s0","name":"Cais","seconds":200},{"blocked":"Por enquanto, a fila aceita até 100 músicas.","id":"s6","name":"Vento"}],)"
        R"("queue":[{"blocked":"A troca para esta música já vai começar.","id":"s3","name":"Brisa","playBlocked":"A troca já começou.","ready":true,"replacesId":"s7","seconds":232},{"id":"s4","name":"pulso.mp3","playBlocked":"Esta música ainda está sendo lida.","reading":{"progress":0.42},"ready":false},{"id":"s5","name":"farol.wav","playBlocked":"Esta música ainda está sendo lida.","ready":false}],"suggestionsOn":true})";
    FakeRoom room;
    Session session(&room);
    CHECK(withoutRevision(session.ask(readRoom)["room"]) ==
          R"({"blocked":{},"notices":[],"queue":[],"suggestionsOn":true})");

    using Tone = room::Notice::Tone;
    room.current.blocked.next = "A troca já começou.";
    room.current.playback = {Transport::State::playing, {"s1", "Maré", "Nina Sul", 237, 120.5}, 9456000, 20832000, {}};
    room.current.playback->mix = {{"s2", "Lume", {}, {}, {}}, 20688000, 20832000};
    room.current.playback->changeSample = 20688000;
    room.current.playback->sound = {"m1", 9456000, 48000, 1, {{20688000, -3.5}, {20832000, -120}}, {}};
    // The song that comes in starts a little after the change, as in a Fade.
    room.current.playback->mix->sound = {
        "m2",
        20700000,
        96000,
        0.963,
        {{20700000, -120}, {20832000, -6.25}},
        room::SongSound::Bass{180, {{20750000, -48}, {20774000, 0}}},
    };
    room.current.played = {{{"s0", "Cais", {}, 200, {}}},
                           {{"s6", "Vento", {}, {}, {}}, "Por enquanto, a fila aceita até 100 músicas."}};
    room.current.queue = {{{"s3", "Brisa", {}, 232, {}}, true, "A troca para esta música já vai começar."},
                          {{"s4", "pulso.mp3", {}, {}, {}}, false, {}, true},
                          {{"s5", "farol.wav", {}, {}, {}}, false}};
    room.current.queue[0].playBlocked = "A troca já começou.";
    room.current.queue[0].replaces = "s7";
    room.current.queue[1].playBlocked = room.current.queue[2].playBlocked = "Esta música ainda está sendo lida.";
    room.progress = 0.4237;
    room.current.notices = {{"n1", Tone::Error, "Farol.wav não abriu.", true},
                            {"n2", Tone::Warning, "3 músicas não couberam na fila.", false}};
    CHECK(withoutRevision(session.ask(readRoom)["room"]) == expected);
    const auto event = parse(encodeRoom(session.services));
    validate(event, definitions()["RoomStatus"]);
    CHECK(withoutRevision(event) == expected);

    for (const auto &[type, name] : {std::pair{TransitionType::Cut, "cut"}, std::pair{TransitionType::Fade, "fade"},
                                     std::pair{TransitionType::BassSwap, "bassSwap"}})
    {
        room.current.playback->mix->type = type;
        CHECK(session.ask(readRoom)["room"]["playback"]["mix"]["type"].str() == name);
    }
}

TEST_CASE("The page knows that the app chooses the order of the queue, and nothing about the fixed songs", "[room]")
{
    // ui/room/connection.test.ts reads the same text.
    FakeRoom room;
    Session session(&room);
    room.current.queue = {{{"s1", "Maré", {}, 237, {}}, true}};
    const auto before = session.ask(readRoom)["room"]["revision"].number();
    room.current.automaticOrder = true;
    const auto event = parse(encodeRoom(session.services));
    validate(event, definitions()["RoomStatus"]);
    CHECK(event["revision"].number() > before);
    // The person sees no mark on the songs that they moved.
    const std::string expected =
        R"({"automaticOrder":true,"blocked":{},"notices":[],"queue":[{"id":"s1","name":"Maré","ready":true,"seconds":237}],"suggestionsOn":true})";
    CHECK(withoutRevision(event) == expected);
    CHECK(withoutRevision(session.ask(readRoom)["room"]) == expected);
    room.current.automaticOrder = false;
    CHECK_FALSE(session.ask(readRoom)["room"].has("automaticOrder"));
}

TEST_CASE("The page knows the suggested song, how it would come in and why, while the suggestion holds",
          "[room][suggestions]")
{
    FakeRoom room;
    Session session(&room);
    room.current.queue = {{{"s2", "Brisa", {}, 232, {}}, true}, {{"s3", "Lume", "Caio Luz", 252, {}}, true}};
    const auto read = [&] {
        auto now = parse(encodeRoom(session.services));
        validate(now, definitions()["RoomStatus"]);
        return now;
    };
    const auto before = read();
    CHECK_FALSE(before.has("suggestion"));
    room.current.suggestion = {
        "g1", {"s3", "Lume", "Caio Luz", 252, {}}, {TransitionType::BassSwap, 32, 16}, "Mesma velocidade."};
    const auto event = read();
    CHECK(event["revision"].number() > before["revision"].number());
    // ui/room/connection.test.ts reads the same text.
    const std::string expected =
        R"({"blocked":{},"notices":[],"queue":[{"id":"s2","name":"Brisa","ready":true,"seconds":232},{"artist":"Caio Luz","id":"s3","name":"Lume","ready":true,"seconds":252}],)"
        R"("suggestion":{"id":"g1","reason":"Mesma velocidade.","song":{"artist":"Caio Luz","id":"s3","name":"Lume","seconds":252},"transition":{"beats":32,"seconds":16,"type":"bassSwap"}},"suggestionsOn":true})";
    CHECK(withoutRevision(event) == expected);
    CHECK(withoutRevision(session.ask(readRoom)["room"]) == expected);
    // The same suggestion is not news.
    CHECK(read()["revision"].number() == event["revision"].number());

    room.current.suggestion.reset();
    room.current.suggestionsOn = false;
    const auto off = read();
    CHECK(off["revision"].number() > event["revision"].number());
    CHECK_FALSE(off.has("suggestion"));
    REQUIRE(off.has("suggestionsOn"));
    CHECK_FALSE(off["suggestionsOn"].boolean());
}

TEST_CASE("A suggestion that no longer holds is refused in words for the person, and a wrong request never arrives",
          "[room][suggestions]")
{
    FakeRoom room;
    Session session(&room);
    room.refusal = CommandError{ErrorCode::InvalidTarget, "Esta sugestão não vale mais."};
    refused(session.ask(request(R"({"kind":"acceptSuggestion","suggestionId":"old"})")), "InvalidTarget",
            "Esta sugestão não vale mais.");
    CHECK(room.calls == std::vector<std::string>{"accept old"});

    room.calls.clear();
    for (const auto &[action, path] : {std::pair{R"({"kind":"acceptSuggestion"})", "action.suggestionId"},
                                       std::pair{R"({"kind":"dismissSuggestion"})", "action.suggestionId"},
                                       std::pair{R"({"kind":"setSuggestions"})", "action.on"},
                                       std::pair{R"({"kind":"setSuggestions","on":"yes"})", "action.on"}})
    {
        INFO(action);
        const auto answer = session.ask(request(action));
        REQUIRE_FALSE(answer["ok"].boolean());
        CHECK(answer["error"]["path"].str() == path);
    }
    CHECK(room.calls.empty());
    CHECK(session.bus.revision() == 0);
}

// Between two songs of distant speeds.
room::TransitionEditor openEditor()
{
    room::TransitionEditor editor{"e1", "s2", "Maré", {TransitionType::Fade, 4, 3}, {}};
    for (const auto type : {TransitionType::Crossfade, TransitionType::BassSwap})
        editor.choices[type].blocked = "As velocidades são distantes, e as batidas brigariam.";
    editor.choices[TransitionType::Fade] = {
        {{2, 2}, {4, 3}}, 4, "Já não dá tempo para uma troca mais longa.", std::nullopt};
    editor.choices[TransitionType::Cut] = {};
    return editor;
}

TEST_CASE("The page knows the transition of each song and all that the open editor offers", "[room][editor]")
{
    FakeRoom room;
    Session session(&room);
    room.current.automaticOrder = true;
    room.current.queue = {{{"s2", "Brisa", {}, 232, {}}, true}};
    room.current.queue[0].transition = {TransitionType::Fade, 4, 3};
    const auto read = [&] {
        auto now = parse(encodeRoom(session.services));
        validate(now, definitions()["RoomStatus"]);
        return now;
    };
    const auto before = read();
    CHECK_FALSE(before.has("editor"));

    room.current.editor = openEditor();
    const auto event = read();
    CHECK(event["revision"].number() > before["revision"].number());
    // ui/room/connection.test.ts reads the same text.
    const std::string expected =
        R"({"automaticOrder":true,"blocked":{},"editor":{"choices":{"bassSwap":{"blocked":"As velocidades são distantes, e as batidas brigariam.","durations":[]},)"
        R"("crossfade":{"blocked":"As velocidades são distantes, e as batidas brigariam.","durations":[]},"cut":{"durations":[]},)"
        R"("fade":{"durations":[{"beats":2,"seconds":2},{"beats":4,"seconds":3}],"reason":"Já não dá tempo para uma troca mais longa.","usual":4}},)"
        R"("from":"Maré","id":"e1","orderWaits":true,"songId":"s2","transition":{"beats":4,"seconds":3,"type":"fade"}},"notices":[],)"
        R"("queue":[{"id":"s2","name":"Brisa","ready":true,"seconds":232,"transition":{"beats":4,"seconds":3,"type":"fade"}}],"suggestionsOn":true})";
    CHECK(withoutRevision(event) == expected);
    CHECK(withoutRevision(session.ask(readRoom)["room"]) == expected);
    CHECK(read()["revision"].number() == event["revision"].number());

    room.current.editor.reset();
    CHECK_FALSE(read().has("editor"));
}

TEST_CASE("The editor validates waveform metadata and windows with and without bars", "[room][editor]")
{
    FakeRoom room;
    Session session(&room);
    room.current.queue = {{{"s2", "Brisa", {}, 232, {}}, true}};
    room::TransitionEditor editor{"e1", "s2", "Maré", {TransitionType::BassSwap, 16, 8}, {}};
    editor.choices[TransitionType::Cut] = {};
    editor.choices[TransitionType::Fade].blocked = "As velocidades são parecidas.";
    editor.choices[TransitionType::BassSwap] = {
        {{16, 8, room::TransitionEditor::Window{1000, 385000, 1.0, 0, 384000, 0.99, 8.0, 4}}}, 16, {}, {}};
    editor.choices[TransitionType::Crossfade] = {
        {{6, 3, room::TransitionEditor::Window{240000, 384000, 1.0, 0, 144000, 1.0, 3.0, std::nullopt}}}, 6, {}, {}};
    editor.waveforms = room::TransitionEditor::Waveforms{48000, {"m1", 0, 480000, 1.0}, {"m2", 0, 480000, 1.0}};
    room.current.editor = editor;

    const auto now = parse(encodeRoom(session.services));
    validate(now, definitions()["RoomStatus"]);
    CHECK(now["editor"]["waveforms"]["sampleRate"].number() == 48000);
    CHECK(now["editor"]["choices"]["bassSwap"]["durations"].array().at(0)["window"]["bars"].number() == 4);
    CHECK_FALSE(now["editor"]["choices"]["crossfade"]["durations"].array().at(0)["window"].has("bars"));
}

TEST_CASE("The editor previews a draft transition through the contract and sends elapsed time apart", "[room][editor]")
{
    FakeRoom room;
    Session session(&room);
    room.current.queue = {{{"s2", "Brisa", {}, 232, {}}, true}};
    room.current.editor = openEditor();

    const auto start = session.ask(
        request(R"({"kind":"previewTransition","editorId":"e1","transition":{"type":"bassSwap","beats":16}})"));
    REQUIRE(start["ok"].boolean());
    CHECK(room.calls == std::vector<std::string>{"preview e1"});
    CHECK(room.previewed == std::pair{TransitionType::BassSwap, 16.0});

    room.current.editor->preview = {
        room::TransitionEditor::Preview::State::Playing, TransitionType::BassSwap, 16, 12, 2, 2, std::nullopt};
    const auto state = parse(encodeRoom(session.services));
    validate(state, definitions()["RoomStatus"]);
    CHECK(state["editor"]["preview"]["state"].str() == "playing");
    CHECK(state["editor"]["preview"]["durationSeconds"].number() == 12);
    CHECK(state["editor"]["preview"]["contextBeforeSeconds"].number() == 2);
    CHECK(state["editor"]["preview"]["contextAfterSeconds"].number() == 2);
    CHECK_FALSE(state["editor"]["preview"].has("reason"));

    room.previewElapsed = 3.456;
    const auto tick = encodeRoomPreview(session.services);
    REQUIRE_FALSE(tick.empty());
    const auto parsedTick = parse(tick);
    validate(parsedTick, definitions()["RoomPreview"]);
    CHECK(parsedTick["revision"].number() == state["revision"].number());
    CHECK(parsedTick["elapsedSeconds"].number() == 3.46);

    room.current.editor->preview = {
        room::TransitionEditor::Preview::State::Failed, TransitionType::BassSwap, 16, 12, 2, 2, "Sem espaço em disco."};
    const auto failed = parse(encodeRoom(session.services));
    validate(failed, definitions()["RoomStatus"]);
    CHECK(failed["editor"]["preview"]["state"].str() == "failed");
    CHECK(failed["editor"]["preview"]["reason"].str() == "Sem espaço em disco.");
    CHECK(encodeRoomPreview(session.services).empty());

    room.calls.clear();
    const auto stop = session.ask(request(R"({"kind":"stopPreview"})"));
    REQUIRE(stop["ok"].boolean());
    CHECK(room.calls == std::vector<std::string>{"stopPreview"});
}

TEST_CASE("The page knows the suggestion inside the open editor, when there is one", "[room][editor][suggestions]")
{
    FakeRoom room;
    Session session(&room);
    room.current.automaticOrder = true;
    room.current.queue = {{{"s2", "Brisa", {}, 232, {}}, true}};
    room.current.queue[0].transition = {TransitionType::Cut, 0, 0};
    room.current.editor = openEditor();
    room.current.editor->transition = {TransitionType::Cut, 0, 0};
    const auto read = [&] {
        auto now = parse(encodeRoom(session.services));
        validate(now, definitions()["RoomStatus"]);
        return now;
    };
    const auto before = read();
    CHECK_FALSE(before["editor"].has("suggestion"));

    room.current.editor->suggestion = {"ts1",
                                       {TransitionType::Fade, 4, 3},
                                       "As velocidades são distantes. A atual some enquanto a próxima vem subindo."};
    const auto event = read();
    CHECK(event["revision"].number() > before["revision"].number());
    // ui/room/connection.test.ts reads the same text.
    const std::string expected =
        R"({"automaticOrder":true,"blocked":{},"editor":{"choices":{"bassSwap":{"blocked":"As velocidades são distantes, e as batidas brigariam.","durations":[]},)"
        R"("crossfade":{"blocked":"As velocidades são distantes, e as batidas brigariam.","durations":[]},"cut":{"durations":[]},)"
        R"("fade":{"durations":[{"beats":2,"seconds":2},{"beats":4,"seconds":3}],"reason":"Já não dá tempo para uma troca mais longa.","usual":4}},)"
        R"("from":"Maré","id":"e1","orderWaits":true,"songId":"s2",)"
        R"("suggestion":{"id":"ts1","reason":"As velocidades são distantes. A atual some enquanto a próxima vem subindo.","transition":{"beats":4,"seconds":3,"type":"fade"}},)"
        R"("transition":{"beats":0,"seconds":0,"type":"cut"}},"notices":[],)"
        R"("queue":[{"id":"s2","name":"Brisa","ready":true,"seconds":232,"transition":{"beats":0,"seconds":0,"type":"cut"}}],"suggestionsOn":true})";
    CHECK(withoutRevision(event) == expected);
    CHECK(withoutRevision(session.ask(readRoom)["room"]) == expected);
    CHECK(read()["revision"].number() == event["revision"].number());

    room.current.editor->suggestion.reset();
    const auto gone = read();
    CHECK(gone["revision"].number() > event["revision"].number());
    CHECK_FALSE(gone["editor"].has("suggestion"));
}

TEST_CASE("What the person does in the editor reaches the Sala once, with the beats exactly as they were offered",
          "[room][editor]")
{
    FakeRoom room;
    Session session(&room);
    // The engine compares them, so no digit can be lost on the way to the page and back.
    const double beats = 20.0 / 3;
    room.current.editor = openEditor();
    room.current.editor->choices[TransitionType::Crossfade] = {{{beats, 3}}, beats, std::nullopt, std::nullopt};
    const auto offered = session.ask(readRoom)["room"];
    REQUIRE(offered.has("editor"));
    const auto &duration = offered["editor"]["choices"]["crossfade"]["durations"].array()[0]["beats"];
    CHECK(duration.number() == beats);

    const auto edit = request(R"({"kind":"editTransition","songId":"s2"})");
    const auto apply = [](const std::string &type, const std::string &length) {
        return request(R"({"kind":"applyTransition","editorId":"e1","transition":{"type":")" + type + R"(","beats":)" +
                       length + "}}");
    };
    const auto check = [&](const std::string &text, const std::string &call) {
        INFO(text);
        room.calls.clear();
        const auto answer = session.ask(text);
        CHECK(answer["ok"].boolean());
        CHECK(room.calls == std::vector{call});
    };
    check(edit, "edit s2");
    check(request(R"({"kind":"cancelTransition"})"), "cancel edit");
    using enum TransitionType;
    for (const auto &[name, length, wanted] : {std::tuple{"crossfade", encode(duration), std::pair{Crossfade, beats}},
                                               std::tuple{"bassSwap", std::string("32"), std::pair{BassSwap, 32.0}},
                                               std::tuple{"fade", std::string("2"), std::pair{Fade, 2.0}},
                                               std::tuple{"cut", std::string("0"), std::pair{Cut, 0.0}}})
    {
        room.applied.reset();
        check(apply(name, length), "apply e1");
        CHECK(room.applied == wanted);
    }

    room.refusal =
        CommandError{ErrorCode::InvalidTarget, "A fila mudou enquanto você escolhia. Abra a transição de novo."};
    for (const auto &text : {edit, apply("fade", "2")})
        refused(session.ask(text), "InvalidTarget", room.refusal->message);

    room.calls.clear();
    for (const auto &[action, path] :
         {std::pair{R"({"kind":"editTransition"})", "action.songId"},
          std::pair{R"({"kind":"applyTransition","transition":{"type":"fade","beats":2}})", "action.editorId"},
          std::pair{R"({"kind":"applyTransition","editorId":"e1"})", "action.transition"},
          std::pair{R"({"kind":"applyTransition","editorId":"e1","transition":{"type":"fade"}})",
                    "action.transition.beats"},
          std::pair{R"({"kind":"applyTransition","editorId":"e1","transition":{"type":"fade","beats":-1}})",
                    "action.transition.beats"},
          std::pair{R"({"kind":"setOrderWaits","on":"no"})", "action.on"}})
    {
        INFO(action);
        const auto answer = session.ask(request(action));
        REQUIRE_FALSE(answer["ok"].boolean());
        CHECK(answer["error"]["path"].str() == path);
    }
    CHECK(room.calls.empty());
    CHECK(session.bus.revision() == 0);
}

TEST_CASE("Whether the queue waits for the editor is kept in this computer, and the project never hears of it",
          "[room][editor]")
{
    FakeRoom room;
    Session session(&room);
    std::vector<bool> kept;
    session.services.keepOrderWaits = [&](bool on) { kept.push_back(on); };
    room.current.editor = openEditor();
    for (const auto *name : {"One", "Two"})
        REQUIRE(session.bus.execute(AddTrackCommand{generateId(), name}).ok);
    REQUIRE(session.bus.undo().ok);
    const auto revision = session.bus.revision();
    for (const bool on : {false, true})
    {
        room.calls.clear();
        kept.clear();
        const auto answer =
            session.ask(request(std::string(R"({"kind":"setOrderWaits","on":)") + (on ? "true}" : "false}")));
        REQUIRE(answer["ok"].boolean());
        CHECK(room.calls == std::vector<std::string>{on ? "order waits" : "order goes on"});
        CHECK(kept == std::vector{on});
        CHECK(answer["room"]["editor"]["orderWaits"].boolean() == on);
        CHECK(session.bus.revision() == revision);
        CHECK(session.bus.canUndo());
        CHECK(session.bus.canRedo());
    }
}

TEST_CASE("The page knows why a song of the queue cannot play right now", "[room]")
{
    FakeRoom room;
    Session session(&room);
    room.current.queue = {{{"s1", "Maré", {}, 237, {}}, true}, {{"s2", "pulso.mp3", {}, {}, {}}, false}};
    room.current.queue[1].playBlocked = "Esta música ainda está sendo lida.";
    const auto queue = session.ask(readRoom)["room"]["queue"].array();
    CHECK_FALSE(queue[0].has("playBlocked"));
    // It can still be moved or removed.
    CHECK_FALSE(queue[1].has("blocked"));
    REQUIRE(queue[1].has("playBlocked"));
    CHECK(queue[1]["playBlocked"].str() == "Esta música ainda está sendo lida.");
}

TEST_CASE("The page follows a mashup from the choice of the two songs to the notice of its end", "[room][mashup]")
{
    FakeRoom room;
    Session session(&room);
    room.current.queue = {{{"s1", "Maré", {}, 237, {}}, true}, {{"s2", "Lume", {}, 252, {}}, true}};
    const std::string rest =
        R"("queue":[{"id":"s1","name":"Maré","ready":true,"seconds":237},{"id":"s2","name":"Lume","ready":true,"seconds":252}],"suggestionsOn":true})";
    double last = 0;
    // ui/room/connection.test.ts reads the same texts.
    const auto tells = [&](const std::string &expected) {
        const auto event = parse(encodeRoom(session.services));
        validate(event, definitions()["RoomStatus"]);
        CHECK(event["revision"].number() > std::exchange(last, event["revision"].number()));
        CHECK(withoutRevision(event) == expected + rest);
    };
    tells(R"({"blocked":{},"notices":[],)");

    using Step = room::Mashup::Step;
    room.current.mashup = room::Mashup{Step::Choosing, {{"s1", "s2", "Mesmo ritmo e tom."}}};
    tells(
        R"({"blocked":{},"mashup":{"kind":"choosing","pairs":[{"baseId":"s2","reason":"Mesmo ritmo e tom.","voiceId":"s1"}]},"notices":[],)");
    room.current.mashup = room::Mashup{.mashups = {"s2"}};
    tells(R"({"blocked":{},"mashup":{"kind":"choosing","mashups":["s2"],"pairs":[]},"notices":[],)");
    room.current.mashup = room::Mashup{Step::Separating, {}, "Maré", "Lume", 0.42};
    tells(
        R"({"blocked":{},"mashup":{"base":"Lume","kind":"making","progress":0.42,"step":"separating","voice":"Maré"},"notices":[],)");
    room.current.mashup = room::Mashup{Step::Building, {}, "Maré", "Lume", 0.93};
    tells(
        R"({"blocked":{},"mashup":{"base":"Lume","kind":"making","progress":0.93,"step":"building","voice":"Maré"},"notices":[],)");

    // The person can take it back, until another edit comes on top.
    room.current.mashup.reset();
    room.current.notices = {{"n1", room::Notice::Tone::Success, "Mashup adicionado ao fim da fila.", false, true}};
    tells(
        R"({"blocked":{},"notices":[{"actions":["undo","dismiss"],"id":"n1","text":"Mashup adicionado ao fim da fila.","tone":"success"}],)");
    room.current.notices[0].canUndo = false;
    tells(
        R"({"blocked":{},"notices":[{"actions":["dismiss"],"id":"n1","text":"Mashup adicionado ao fim da fila.","tone":"success"}],)");
}

TEST_CASE("The page knows why a song of the queue will not get a transition to choose", "[room]")
{
    FakeRoom room;
    Session session(&room);
    room.current.queue = {{{"s1", "Maré", {}, 237, {}}, true}, {{"s2", "Lume", {}, 200, {}}, true}};
    room.current.queue[0].transitionBlocked = "Não vai dar tempo de mudar a transição.";
    const auto queue = session.ask(readRoom)["room"]["queue"].array();
    REQUIRE(queue[0].has("transitionBlocked"));
    CHECK(queue[0]["transitionBlocked"].str() == "Não vai dar tempo de mudar a transição.");
    // Without any of the two, it is still being prepared.
    CHECK_FALSE(queue[1].has("transition"));
    CHECK_FALSE(queue[1].has("transitionBlocked"));
}

TEST_CASE("The progress of a reading goes apart, without the queue and without a new state", "[room]")
{
    FakeRoom room;
    Session session(&room);
    CHECK(encodeRoomReading(session.services).empty());
    for (int i = 0; i < 100; ++i)
        room.current.queue.push_back({{generateId(), "Uma música qualquer", {}, {}, {}}, false});
    auto &first = room.current.queue.front();
    first.reading = true;
    const auto state = parse(encodeRoom(session.services));
    // The page tells this one from the ones that wait for their turn, although nobody knows how much is missing.
    CHECK(encode(state["queue"].array()[0]["reading"]) == "{}");
    CHECK_FALSE(state["queue"].array()[1].has("reading"));
    CHECK(encodeRoomReading(session.services).empty());

    room.progress = 0.4237;
    const auto revision = encode(state["revision"]);
    const auto event = encodeRoomReading(session.services);
    // A ring cannot show more than this.
    REQUIRE(event == R"({"progress":0.42,"revision":)" + revision + R"(,"songId":")" + first.song.id + R"("})");
    validate(parse(event), definitions()["RoomReading"]);
    CHECK(event.size() < 100);

    // A page that asks gets it too. The number is the same, so the page does not draw the queue again.
    const auto asked = session.ask(readRoom)["room"];
    CHECK(encode(asked["revision"]) == revision);
    CHECK(encode(asked["queue"].array()[0]["reading"]) == R"({"progress":0.42})");
}

TEST_CASE("The number of the state grows with each change, also in the next session", "[room]")
{
    FakeRoom room;
    Session session(&room);
    const auto event = [&] { return parse(encodeRoom(session.services))["revision"].number(); };
    const auto first = session.ask(readRoom)["room"]["revision"].number();
    CHECK(session.ask(readRoom)["room"]["revision"].number() == first);
    CHECK(event() == first);

    room.current.blocked.play = "Ainda não há músicas.";
    const auto second = event();
    CHECK(second > first);
    CHECK(session.ask(readRoom)["room"]["revision"].number() == second);
    // Going back to what it was is also news.
    room.current = {};
    const auto third = event();
    CHECK(third > second);

    // The page stays open when another project opens.
    FakeRoom other;
    Session next(&other);
    CHECK(next.ask(readRoom)["room"]["revision"].number() > third);
}

TEST_CASE("Each request reaches the Sala once and brings the new state, or the reason of the refusal", "[room]")
{
    FakeRoom room;
    Session session(&room);
    const auto check = [&](const std::string &action, const std::string &call) {
        INFO(action);
        room.calls.clear();
        const auto answer = session.ask(request(action));
        CHECK(answer["ok"].boolean());
        CHECK(room.calls == std::vector{call});
        CHECK(answer["room"]["notices"].array().front()["text"].str() == call);
    };
    const std::vector<std::pair<std::string, std::string>> refusable{
        {R"({"kind":"play"})", "play"},
        {R"({"kind":"pause"})", "pause"},
        {R"({"kind":"next"})", "next"},
        {R"({"kind":"next","change":"transition"})", "next"},
        {R"({"kind":"next","change":"cut"})", "next cut"},
        {R"({"kind":"next","type":"crossfade"})", "next type=2"},
        {R"({"kind":"next","type":"bassSwap","beats":16})", "next type=3 beats=16"},
        {R"({"kind":"next","change":"cut","type":"cut"})", "next cut type=0"},
        {R"({"kind":"previous"})", "previous"},
        {R"({"kind":"playSong","songId":"a","change":"transition"})", "playSong a"},
        {R"({"kind":"playSong","songId":"a","change":"cut"})", "playSong a cut"},
        {R"({"kind":"playSong","songId":"a","change":"transition","type":"fade","beats":2})",
         "playSong a type=1 beats=2"},
        {R"({"kind":"moveSong","songId":"a","afterId":"b"})", "move a after b"},
        {R"({"kind":"moveSong","songId":"a"})", "move a"},
        {R"({"kind":"requeueSong","songId":"a","afterId":"b"})", "requeue a after b"},
        {R"({"kind":"requeueSong","songId":"a"})", "requeue a"},
        {R"({"kind":"removeSong","songId":"a"})", "remove a"},
        {R"({"kind":"acceptSuggestion","suggestionId":"g"})", "accept g"},
        {R"({"kind":"makeMashup","voiceId":"a","baseId":"b"})", "mashup of a over b"},
    };
    for (const auto &[action, call] : refusable)
        check(action, call);
    check(R"({"kind":"retryNotice","noticeId":"n"})", "retry n");
    check(R"({"kind":"dismissNotice","noticeId":"n"})", "dismiss n");
    check(R"({"kind":"dismissSuggestion","suggestionId":"g"})", "dismissSuggestion g");
    check(R"({"kind":"setSuggestions","on":false})", "suggestions off");
    check(R"({"kind":"setSuggestions","on":true})", "suggestions on");
    check(R"({"kind":"chooseMashup"})", "choose mashup");
    check(R"({"kind":"cancelMashup"})", "cancel mashup");

    room.refusal = CommandError{ErrorCode::InvalidTarget, "A troca para esta música já vai começar."};
    for (const auto &[action, call] : refusable)
        refused(session.ask(request(action)), "InvalidTarget", room.refusal->message);

    room.calls.clear();
    const auto incomplete = session.ask(request(R"({"kind":"removeSong"})"));
    REQUIRE_FALSE(incomplete["ok"].boolean());
    CHECK(incomplete["error"]["path"].str() == "action.songId");
    CHECK(room.calls.empty());
    CHECK(session.bus.revision() == 0);

    // beats without type, and change contradicting type, are refused without calling the Room.
    for (const auto &[bad, message] :
         {std::pair{R"({"kind":"next","beats":8})", "Informe o tipo da transição (type) junto com beats."},
          std::pair{R"({"kind":"next","change":"cut","type":"fade"})",
                    "change pede corte seco (cut), mas type pede transição."},
          std::pair{R"({"kind":"next","change":"transition","type":"cut"})",
                    "change pede transição, mas type pede corte seco (cut)."},
          std::pair{R"({"kind":"playSong","songId":"a","change":"transition","beats":8})",
                    "Informe o tipo da transição (type) junto com beats."},
          std::pair{R"({"kind":"playSong","songId":"a","change":"cut","type":"crossfade"})",
                    "change pede corte seco (cut), mas type pede transição."}})
        refused(session.ask(request(bad)), "InvalidValue", message);
    CHECK(room.calls.empty());
}

TEST_CASE("Songs that the person chooses, finds in a folder or drops go to the queue when they finish", "[room]")
{
    FakeRoom room;
    Session session(&room);
    std::vector<Source> opened;
    std::function<void(Paths)> finish;
    session.services.chooseSongs = [&](Source source, auto done) {
        opened.push_back(source);
        finish = std::move(done);
    };
    for (const auto &[kind, source] : {std::pair{"addSongs", Source::Files}, std::pair{"addFolder", Source::Folder},
                                       std::pair{"addDragged", Source::Drag}})
    {
        INFO(kind);
        const auto action = request(R"({"kind":")" + std::string(kind) + R"("})");
        const auto begin = [&] {
            room.calls.clear();
            opened.clear();
            session.answers.clear();
            session.send(action);
            REQUIRE(opened == std::vector{source});
            REQUIRE(session.answers.empty());
        };
        begin();
        // The page may do anything else meanwhile.
        CHECK(session.ask(readRoom)["ok"].boolean());
        session.answers.clear();
        finish(Paths({"C:/Músicas/b.mp3", "C:/Músicas/a.mp3"}));
        REQUIRE(session.answers.size() == 1);
        CHECK(room.calls == std::vector<std::string>{"add C:/Músicas/b.mp3 C:/Músicas/a.mp3"});
        CHECK(session.answers[0]["room"]["notices"].array().front()["text"].str() == room.calls[0]);

        begin();
        finish(std::nullopt);
        REQUIRE(session.answers.size() == 1);
        CHECK(session.answers[0]["ok"].boolean());
        CHECK(session.answers[0]["cancelled"].boolean());

        begin();
        finish(Paths(std::in_place));
        REQUIRE(session.answers.size() == 1);
        refused(session.answers[0], "NotFound", "Não encontramos nenhuma música no que você escolheu.");
        // A second call back changes nothing.
        finish(Paths({"C:/late.mp3"}));
        CHECK(session.answers.size() == 1);
        CHECK(room.calls.empty());
    }
}

TEST_CASE("Each choice of songs gets its own answer, in any order", "[room]")
{
    // Someone may drop more songs while a big folder is still being read.
    FakeRoom room;
    Session session(&room);
    std::vector<std::function<void(Paths)>> waiting;
    session.services.chooseSongs = [&](Source, auto done) { waiting.push_back(std::move(done)); };
    std::vector<std::string> answers;
    for (const auto *kind : {"addFolder", "addDragged", "addSongs"})
        handleRequest(session.bus, request(R"({"kind":")" + std::string(kind) + R"("})"), session.services,
                      [&answers, kind](const std::string &text) {
                          INFO(text);
                          const auto answer = parse(text);
                          REQUIRE(answer["ok"].boolean());
                          answers.push_back(kind + (answer.has("cancelled")
                                                        ? std::string(" cancelled")
                                                        : ": " + answer["room"]["notices"].array()[0]["text"].str()));
                      });
    REQUIRE(waiting.size() == 3);
    REQUIRE(answers.empty());
    waiting[1](Paths({"C:/dropped.mp3"}));
    waiting[2](std::nullopt);
    waiting[0](Paths({"C:/folder.mp3"}));
    CHECK(answers == std::vector<std::string>{"addDragged: add C:/dropped.mp3", "addSongs cancelled",
                                              "addFolder: add C:/folder.mp3"});
}

TEST_CASE("Songs that cannot go in still get an answer, in words for the person", "[room]")
{
    FakeRoom room;
    room.broken = true;
    Session session(&room);
    session.services.chooseSongs = [](Source, auto done) { done(Paths({"C:/a.mp3"})); };
    refused(session.ask(request(R"({"kind":"addSongs"})")), "InternalError", "Algo deu errado. Tente de novo.");
}

TEST_CASE("Songs chosen after the session closed go nowhere", "[room]")
{
    auto room = std::make_unique<FakeRoom>();
    auto session = std::make_unique<Session>(room.get());
    std::function<void(Paths)> finish;
    session->services.chooseSongs = [&](Source, auto done) { finish = std::move(done); };
    session->send(request(R"({"kind":"addSongs"})"));
    REQUIRE(finish);
    session.reset();
    room.reset();
    // It would write to freed memory if it still used the session.
    finish(Paths({"C:/a.mp3"}));
}

TEST_CASE("Without a Sala, its requests are refused with a message ready to show", "[room]")
{
    Session session(nullptr);
    bool opened = false;
    session.services.chooseSongs = [&](Source, auto) { opened = true; };
    const std::string message = "O motor de som não abriu. Reinicie o deejAi e tente de novo.";
    refused(session.ask(readRoom), "Unavailable", message);
    for (const auto *action :
         {R"({"kind":"play"})", R"({"kind":"removeSong","songId":"a"})", R"({"kind":"addFolder"})"})
        refused(session.ask(request(action)), "Unavailable", message);
    CHECK_FALSE(opened);
    refused(parse(handleRequest(session.bus, readRoom)), "Unavailable", message);

    // The Sala exists, but nothing here can open files.
    FakeRoom room;
    Session closed(&room);
    const std::string noChooser = "Não dá para escolher músicas agora.";
    refused(closed.ask(request(R"({"kind":"addSongs"})")), "Unavailable", noChooser);
    // What the system said would mean nothing to the person.
    closed.services.chooseSongs = [](Source, auto) { throw std::runtime_error("0x80070005"); };
    refused(closed.ask(request(R"({"kind":"addSongs"})")), "InternalError", noChooser);
    CHECK(room.calls.empty());
}

// The volume of the app, as the app keeps it outside the project (#284).
struct FakeOutput
{
    OutputVolume volume{-5.81, false};
    int changes = 0;

    explicit FakeOutput(BridgeServices &services)
    {
        services.outputVolume = [this] { return volume; };
        services.setOutputVolume = [this](const OutputVolume &wanted) {
            volume = wanted;
            ++changes;
        };
    }
};
std::string outputRequest(const std::string &fields)
{
    return R"({"op":"setOutputVolume",)" + fields + "}";
}

TEST_CASE("The person changes the volume of the app, and the project never hears of it", "[output]")
{
    FakeRoom room;
    Session session(&room);
    // Without the service there is nothing to show, and the page hides the control.
    CHECK_FALSE(session.ask(readRoom)["room"].has("output"));
    FakeOutput output(session.services);
    const auto first = session.ask(readRoom)["room"];
    REQUIRE(first.has("output"));
    // ui/room/connection.test.ts reads the same text.
    CHECK(withoutRevision(first) ==
          R"({"blocked":{},"notices":[],"output":{"muted":false,"volumeDb":-5.81},"queue":[],"suggestionsOn":true})");

    // Something to undo, something to redo and an open edit, for the volume to leave alone.
    for (const auto *name : {"One", "Two"})
        REQUIRE(session.bus.execute(AddTrackCommand{generateId(), name}).ok);
    REQUIRE(session.bus.undo().ok);
    const auto revision = session.bus.revision();
    const auto before = session.bus.snapshot();
    const auto same = [&] {
        return session.bus.revision() == revision && session.bus.canUndo() && session.bus.canRedo() &&
               session.bus.snapshot() == before;
    };
    REQUIRE(same());
    for (const auto &[fields, wanted] : {std::pair{R"("volumeDb":-18.06,"muted":false)", OutputVolume{-18.06, false}},
                                         std::pair{R"("volumeDb":-18.06,"muted":true)", OutputVolume{-18.06, true}},
                                         std::pair{R"("volumeDb":0,"muted":false)", OutputVolume{0, false}},
                                         std::pair{R"("volumeDb":-120,"muted":false)", OutputVolume{-120, false}}})
    {
        INFO(fields);
        const auto answer = session.ask(outputRequest(fields));
        REQUIRE(answer["ok"].boolean());
        CHECK(output.volume == wanted);
        // The answer already brings the new state, as after any action of the Sala.
        const auto &shown = answer["room"]["output"];
        CHECK(shown["volumeDb"].number() == wanted.volumeDb);
        CHECK(shown["muted"].boolean() == wanted.muted);
        CHECK(same());
    }
    CHECK(output.changes == 4);
    CHECK(room.calls.empty());
}

TEST_CASE("The number of the state grows when the volume of the app changes, and only then", "[output]")
{
    FakeRoom room;
    Session session(&room);
    FakeOutput output(session.services);
    const auto event = [&] {
        const auto state = parse(encodeRoom(session.services));
        validate(state, definitions()["RoomStatus"]);
        return state["revision"].number();
    };
    auto last = event();
    CHECK(event() == last);
    for (const auto &volume : {OutputVolume{-12, false}, OutputVolume{-12, true}, OutputVolume{-12, false}})
    {
        output.volume = volume;
        const auto now = event();
        CHECK(now > last);
        CHECK(event() == now);
        last = now;
    }
    const auto answer = session.ask(outputRequest(R"("volumeDb":-12,"muted":false)"));
    REQUIRE(answer["ok"].boolean());
    CHECK(answer["room"]["revision"].number() == last);
}

TEST_CASE("A volume that is not a number from silence to 0 dB is refused, and the one before stays", "[output]")
{
    FakeRoom room;
    Session session(&room);
    FakeOutput output(session.services);
    for (const auto &[fields, code] : {
             std::pair{R"("volumeDb":NaN,"muted":false)", "InvalidJson"},
             std::pair{R"("volumeDb":-Infinity,"muted":false)", "InvalidJson"},
             std::pair{R"("volumeDb":-1e999,"muted":false)", "InvalidJson"},
             std::pair{R"("volumeDb":"NaN","muted":false)", "WrongType"},
             std::pair{R"("volumeDb":"-6","muted":false)", "WrongType"},
             std::pair{R"("volumeDb":null,"muted":false)", "WrongType"},
             std::pair{R"("volumeDb":-6,"muted":0)", "WrongType"},
             std::pair{R"("volumeDb":0.01,"muted":false)", "OutOfRange"},
             std::pair{R"("volumeDb":-120.5,"muted":false)", "OutOfRange"},
             std::pair{R"("volumeDb":-6)", "MissingField"},
             std::pair{R"("muted":true)", "MissingField"},
         })
    {
        INFO(fields);
        const auto answer = session.ask(outputRequest(fields));
        CHECK_FALSE(answer["ok"].boolean());
        CHECK(answer["error"]["code"].str() == code);
    }
    // The AI has a tool for each action of the Sala, and this is not one of them.
    CHECK(session.ask(request(R"({"kind":"setOutputVolume","volumeDb":-6,"muted":false})"))["error"]["code"].str() ==
          "UnknownCommand");
    CHECK(output.changes == 0);
    CHECK(output.volume == OutputVolume{-5.81, false});

    const auto valid = outputRequest(R"("volumeDb":-6,"muted":false)");
    Session without(&room);
    refused(without.ask(valid), "Unavailable", "Não dá para mudar o volume agora.");
    Session silent(nullptr);
    FakeOutput unheard(silent.services);
    refused(silent.ask(valid), "Unavailable", "O motor de som não abriu. Reinicie o deejAi e tente de novo.");
    CHECK(unheard.changes == 0);
}

TEST_CASE("The page knows the name of the project and hears how each save ended", "[project]")
{
    using Outcome = ProjectControl::Saved::Outcome;
    FakeRoom room;
    FakeProject project;
    Session session(&room);
    // Without the service there is nothing to show, and the page hides the menu.
    CHECK_FALSE(session.ask(readRoom)["room"].has("project"));
    session.services.project = &project;
    const auto shown = [&] { return encode(session.ask(readRoom)["room"]["project"]); };
    const auto revision = [&] { return parse(encodeRoom(session.services))["revision"].number(); };
    CHECK(shown() == R"({"saving":false,"unsaved":false})");
    const auto before = revision();
    project.current = {"Fim de tarde", true, true};
    CHECK(revision() > before);
    CHECK(shown() == R"({"name":"Fim de tarde","saving":true,"unsaved":true})");

    for (const auto &[op, call] : {std::pair{"saveProject", "save"}, std::pair{"saveProjectAs", "saveAs"}})
    {
        INFO(op);
        const auto finish = [&](const ProjectControl::Saved &saved) {
            project.calls.clear();
            project.done = nullptr;
            session.answers.clear();
            session.send(R"({"op":")" + std::string(op) + R"("})");
            REQUIRE(project.calls == std::vector<std::string>{call});
            REQUIRE(session.answers.empty());
            // The page may do anything else meanwhile.
            CHECK(session.ask(readRoom)["ok"].boolean());
            session.answers.clear();
            project.done(saved);
            REQUIRE(session.answers.size() == 1);
            return session.answers[0];
        };
        project.current = {"Fim de tarde", false, false};
        const auto done = finish({Outcome::Done, {}});
        CHECK(done["ok"].boolean());
        CHECK_FALSE(done.has("cancelled"));
        CHECK(encode(done["room"]["project"]) == R"({"name":"Fim de tarde","saving":false,"unsaved":false})");
        const auto gaveUp = finish({Outcome::GaveUp, {}});
        CHECK(gaveUp["ok"].boolean());
        CHECK(gaveUp["cancelled"].boolean());
        refused(finish({Outcome::Failed, "Escolha outro lugar."}), "SaveFailed", "Escolha outro lugar.");
    }
    // Saving is not an edit.
    CHECK(session.bus.revision() == 0);
    CHECK_FALSE(session.bus.canUndo());
}

TEST_CASE("The page knows that the automatic copies fail, until they work again", "[project]")
{
    FakeRoom room;
    FakeProject project;
    Session session(&room);
    session.services.project = &project;
    const auto read = [&] {
        auto now = parse(encodeRoom(session.services));
        validate(now, definitions()["RoomStatus"]);
        return now;
    };
    project.current = {"Fim de tarde", true, false};
    const auto before = read();
    project.current.copyProblem = "Confira o disco.";
    const auto failing = read();
    CHECK(failing["revision"].number() > before["revision"].number());
    CHECK(encode(failing["project"]) ==
          R"({"copyProblem":"Confira o disco.","name":"Fim de tarde","saving":false,"unsaved":true})");
    // The same problem is not news.
    CHECK(read()["revision"].number() == failing["revision"].number());
    project.current.copyProblem.reset();
    const auto after = read();
    CHECK(after["revision"].number() > failing["revision"].number());
    CHECK(encode(after["project"]) == encode(before["project"]));
}

TEST_CASE("The page knows which songs have no file, until a project opens with all of them", "[project][missing]")
{
    FakeRoom room;
    FakeProject project;
    Session session(&room);
    session.services.project = &project;
    const auto read = [&] {
        auto now = parse(encodeRoom(session.services));
        validate(now, definitions()["RoomStatus"]);
        return now;
    };
    project.current = {"Fim de tarde", false, false};
    const auto whole = read();
    CHECK_FALSE(whole["project"].has("missing"));
    project.current.missing = {"Aurora", "Maré alta"};
    const auto opened = read();
    CHECK(opened["revision"].number() > whole["revision"].number());
    // ui/room/connection.test.ts reads the same text. The project is not marked as changed.
    CHECK(encode(opened["project"]) ==
          R"({"missing":["Aurora","Maré alta"],"name":"Fim de tarde","saving":false,"unsaved":false})");
    // The same songs are not news.
    CHECK(read()["revision"].number() == opened["revision"].number());
    project.current.allMissing = true;
    CHECK(encode(read()["project"]) == R"({"allMissing":true,"missing":["Aurora","Maré alta"],"name":"Fim de tarde",)"
                                       R"("saving":false,"unsaved":false})");
    project.current.allMissing = false;
    project.current.missing.clear();
    const auto after = read();
    CHECK(after["revision"].number() > opened["revision"].number());
    CHECK(encode(after["project"]) == encode(whole["project"]));
}

TEST_CASE("The person dismisses the warning about the songs without a file, and the project stays as it was",
          "[project][missing]")
{
    constexpr auto dismiss = R"({"op":"dismissMissingSongs"})";
    FakeRoom room;
    FakeProject project;
    Session session(&room);
    // Something to undo and something to redo, for the answer to leave alone.
    for (const auto *name : {"One", "Two"})
        REQUIRE(session.bus.execute(AddTrackCommand{generateId(), name}).ok);
    REQUIRE(session.bus.undo().ok);
    const auto revision = session.bus.revision();
    const auto before = session.bus.snapshot();
    CHECK(session.ask(dismiss)["error"]["code"].str() == "Unavailable");

    session.services.project = &project;
    project.current = {"Fim de tarde", false, false};
    project.current.missing = {"Aurora", "Maré alta"};
    const auto answer = session.ask(dismiss);
    CHECK(project.calls == std::vector<std::string>{"dismissMissing"});
    // It is about the project, so the Sala does not hear of it.
    CHECK(room.calls.empty());
    CHECK(session.bus.revision() == revision);
    CHECK(session.bus.snapshot() == before);
    CHECK(session.bus.canUndo());
    CHECK(session.bus.canRedo());
    // The answer already brings the new state.
    REQUIRE(answer["ok"].boolean());
    CHECK(encode(answer["room"]["project"]) == R"({"name":"Fim de tarde","saving":false,"unsaved":false})");
}

TEST_CASE("The page knows that the app asks before closing, and gives it the answer of the person", "[project]")
{
    using Outcome = ProjectControl::Saved::Outcome;
    FakeRoom room;
    FakeProject project;
    Session session(&room);
    session.services.project = &project;
    const auto before = parse(encodeRoom(session.services))["revision"].number();
    project.current = {"Fim de tarde", true, false, true};
    const auto asking = parse(encodeRoom(session.services));
    CHECK(asking["revision"].number() > before);
    CHECK(encode(asking["project"]) == R"({"asking":true,"name":"Fim de tarde","saving":false,"unsaved":true})");

    const auto answer = [&](const std::string &choice, const ProjectControl::Saved &saved) {
        project.done = nullptr;
        session.answers.clear();
        session.send(R"({"op":"answerSaveQuestion","answer":")" + choice + R"("})");
        REQUIRE(project.done);
        REQUIRE(session.answers.empty());
        project.done(saved);
        REQUIRE(session.answers.size() == 1);
        return session.answers[0];
    };
    CHECK(answer("save", {Outcome::Done, {}}).has("room"));
    refused(answer("save", {Outcome::Failed, "Escolha outro lugar."}), "SaveFailed", "Escolha outro lugar.");
    CHECK(answer("discard", {Outcome::Done, {}})["ok"].boolean());
    CHECK(answer("cancel", {Outcome::GaveUp, {}})["cancelled"].boolean());
    CHECK(project.calls == std::vector<std::string>{"answer save", "answer save", "answer discard", "stay"});
    CHECK(session.ask(R"({"op":"answerSaveQuestion"})")["error"]["code"].str() == "MissingField");
    CHECK(session.ask(R"({"op":"answerSaveQuestion","answer":"maybe"})")["error"]["code"].str() == "InvalidValue");
    CHECK(project.calls.size() == 4);
}

const ProjectControl::Offer offered{.id = "o1",
                                    .kind = ProjectControl::Offer::Kind::Version,
                                    .name = "Praia",
                                    .copiedAt = "2026-12-26T00:40:00Z",
                                    .savedAt = "2026-12-24T22:05:00Z"};

TEST_CASE("The page knows that the project to open has a newer copy, and the open one stays as it was",
          "[project][version]")
{
    FakeRoom room;
    FakeProject project;
    Session session(&room);
    session.services.project = &project;
    const auto read = [&] {
        auto now = parse(encodeRoom(session.services));
        validate(now, definitions()["RoomStatus"]);
        return now;
    };
    project.current = {"Fim de tarde", false, false};
    const auto before = read();
    CHECK_FALSE(before["project"].has("offer"));
    project.current.offer = offered;
    const auto asking = read();
    CHECK(asking["revision"].number() > before["revision"].number());
    // ui/room/connection.test.ts reads the same text. The name and `unsaved` are still those of the open project.
    CHECK(encode(asking["project"]) ==
          R"({"name":"Fim de tarde","offer":{"copiedAt":"2026-12-26T00:40:00Z","id":"o1","kind":"version",)"
          R"("name":"Praia","savedAt":"2026-12-24T22:05:00Z"},"saving":false,"unsaved":false})");
    // The same offer is not news, but the one of another project is.
    CHECK(read()["revision"].number() == asking["revision"].number());
    project.current.offer->id = "o2";
    CHECK(read()["revision"].number() > asking["revision"].number());
    project.current.offer.reset();
    CHECK(encode(read()["project"]) == encode(before["project"]));
}

TEST_CASE("The person chooses which version to open, and the open project does not change by it", "[project][version]")
{
    const auto request = [](const std::string &answer, const std::string &id = "o1") {
        return R"({"op":"answerProjectOffer","id":")" + id + R"(","answer":")" + answer + R"("})";
    };
    FakeRoom room;
    FakeProject project;
    Session session(&room);
    // Something to undo and something to redo, for the answer to leave alone.
    for (const auto *name : {"One", "Two"})
        REQUIRE(session.bus.execute(AddTrackCommand{generateId(), name}).ok);
    REQUIRE(session.bus.undo().ok);
    const auto revision = session.bus.revision();
    const auto before = session.bus.snapshot();
    refused(session.ask(request("copy")), "Unavailable", "Não dá para abrir projetos agora.");

    session.services.project = &project;
    project.current = {"Fim de tarde", false, false};
    for (const std::string answer : {"copy", "saved", "cancel"})
    {
        INFO(answer);
        project.calls.clear();
        project.current.offer = offered;
        const auto response = session.ask(request(answer));
        CHECK(project.calls == std::vector{answer + " o1"});
        // The question leaves the page at once. How the opening ended is in the answer to openProject.
        REQUIRE(response["ok"].boolean());
        CHECK_FALSE(response.has("cancelled"));
        CHECK(encode(response["room"]["project"]) == R"({"name":"Fim de tarde","saving":false,"unsaved":false})");
    }

    // A second click arrives after another project was offered, and decides nothing about it.
    project.current.offer = offered;
    project.current.offer->id = "o2";
    const auto late = session.ask(request("copy"));
    REQUIRE(late["ok"].boolean());
    CHECK(late["cancelled"].boolean());
    CHECK(project.current.offer.has_value());

    project.calls.clear();
    CHECK(session.ask(request("maybe"))["error"]["code"].str() == "InvalidValue");
    CHECK(session.ask(R"({"op":"answerProjectOffer","answer":"copy"})")["error"]["code"].str() == "MissingField");
    CHECK(session.ask(R"({"op":"answerProjectOffer","id":"o2"})")["error"]["code"].str() == "MissingField");
    CHECK(project.calls.empty());
    CHECK(room.calls.empty());
    CHECK(session.bus.revision() == revision);
    CHECK(session.bus.snapshot() == before);
    CHECK(session.bus.canUndo());
    CHECK(session.bus.canRedo());
}

TEST_CASE("The page receives a recovery offer and answers recover, delete, or later", "[project][recovery]")
{
    FakeRoom room;
    FakeProject project;
    Session session(&room);
    session.services.project = &project;

    const ProjectControl::Offer recovery{
        .id = "r1", .kind = ProjectControl::Offer::Kind::Recovery, .songCount = 8, .copiedAt = "2026-12-26T21:40:00Z"};
    project.current = {std::nullopt, false, false};
    project.current.offer = recovery;
    auto roomNow = parse(encodeRoom(session.services));
    validate(roomNow, definitions()["RoomStatus"]);
    CHECK(encode(roomNow["project"]) ==
          R"({"offer":{"copiedAt":"2026-12-26T21:40:00Z","id":"r1","kind":"recovery","songCount":8},)"
          R"("saving":false,"unsaved":false})");

    const auto request = [](const std::string &answer, const std::string &id = "r1") {
        return R"({"op":"answerProjectOffer","id":")" + id + R"(","answer":")" + answer + R"("})";
    };
    for (const std::string answer : {"recover", "delete", "later"})
    {
        INFO(answer);
        project.calls.clear();
        project.current.offer = recovery;
        const auto response = session.ask(request(answer));
        CHECK(project.calls == std::vector{answer + " r1"});
        REQUIRE(response["ok"].boolean());
        CHECK_FALSE(response.has("cancelled"));
    }

    // Recovery failure returns OpenFailed with the approved message.
    project.current.offer = recovery;
    project.nextOfferAnswer = ProjectControl::Saved{ProjectControl::Saved::Outcome::Failed,
                                                    "Não deu para recuperar esta mixagem. Ela continua guardada."};
    refused(session.ask(request("recover")), "OpenFailed",
            "Não deu para recuperar esta mixagem. Ela continua guardada.");

    // Double-click with a stale id returns cancelled without touching the next offer.
    project.current.offer = recovery;
    project.current.offer->id = "r2";
    const auto stale = session.ask(request("delete", "r1"));
    REQUIRE(stale["ok"].boolean());
    CHECK(stale["cancelled"].boolean());
    CHECK(project.current.offer.has_value());
}

TEST_CASE("The page asks for another project, and hears how it ended", "[project]")
{
    using Outcome = ProjectControl::Saved::Outcome;
    FakeRoom room;
    FakeProject project;
    Session session(&room);
    session.services.project = &project;
    for (const std::string op : {"newProject", "openProject"})
    {
        INFO(op);
        const auto finish = [&](const ProjectControl::Saved &saved) {
            project.calls.clear();
            session.answers.clear();
            session.send(R"({"op":")" + op + R"("})");
            REQUIRE(project.calls == std::vector{op});
            // The person may still have to choose, and to answer what to do with what is not saved.
            REQUIRE(session.answers.empty());
            project.done(saved);
            REQUIRE(session.answers.size() == 1);
            return session.answers[0];
        };
        const auto done = finish({Outcome::Done, {}});
        CHECK(done["ok"].boolean());
        CHECK(done.has("room"));
        CHECK_FALSE(done.has("cancelled"));
        CHECK(finish({Outcome::GaveUp, {}})["cancelled"].boolean());
        refused(finish({Outcome::Failed, "Este projeto já está aberto."}), "OpenFailed",
                "Este projeto já está aberto.");
    }
}

TEST_CASE("A save that nobody can do is refused, and one that ends after the session closed goes nowhere", "[project]")
{
    for (const auto *op :
         {R"({"op":"saveProject"})", R"({"op":"saveProjectAs"})", R"({"op":"answerSaveQuestion","answer":"save"})"})
    {
        FakeRoom room;
        FakeProject project;
        auto session = std::make_unique<Session>(&room);
        refused(session->ask(op), "Unavailable", "Não dá para salvar agora.");
        session->services.project = &project;
        session->send(op);
        REQUIRE(project.done);
        session.reset();
        // It would write to freed memory if it still used the session.
        project.done({});
    }
}

TEST_CASE("The page knows when a mashup bridges two neighbouring songs or plays between them", "[room][bridge]")
{
    FakeRoom room;
    Session session(&room);
    const auto read = [&] {
        auto now = parse(encodeRoom(session.services));
        validate(now, definitions()["RoomStatus"]);
        return now;
    };
    room.current.queue = {
        {{"s1", "Maré", {}, 237, {}}, true},
        {{"m1", "Voz de Maré com a base de Lume", {}, 20, {}}, true},
        {{"s2", "Lume", {}, 252, {}}, true},
    };
    room.current.queue[1].bridge = room::Bridge{"Maré", "Lume"};
    const auto queued = read();
    CHECK_FALSE(queued["queue"].array()[0].has("bridge"));
    REQUIRE(queued["queue"].array()[1].has("bridge"));
    CHECK(encode(queued["queue"].array()[1]["bridge"]) == R"({"base":"Lume","voice":"Maré"})");
    CHECK_FALSE(queued["queue"].array()[2].has("bridge"));
    CHECK(encode(session.ask(readRoom)["room"]["queue"].array()[1]["bridge"]) == R"({"base":"Lume","voice":"Maré"})");

    // When the bridge itself plays, playback carries the same bridge info.
    room.current.playback = {
        Transport::State::playing, {"m1", "Voz de Maré com a base de Lume", {}, 20, {}}, 0, 20 * 48000, {}};
    room.current.playback->sound = {"mm", 0, 0, 1, {{0, 0}}, {}};
    room.current.playback->bridge = room::Bridge{"Maré", "Lume"};
    room.current.queue = {{{"s2", "Lume", {}, 252, {}}, true}};
    const auto playing = read();
    REQUIRE(playing["playback"].has("bridge"));
    CHECK(encode(playing["playback"]["bridge"]) == R"({"base":"Lume","voice":"Maré"})");

    // Once separated or not a bridge, the field is absent.
    room.current.playback->bridge.reset();
    CHECK_FALSE(read()["playback"].has("bridge"));
}

TEST_CASE("The open editor tells whether a mashup fits, why it does not, or which bridge is already there",
          "[room][editor][bridge]")
{
    FakeRoom room;
    Session session(&room);
    room.current.queue = {{{"s2", "Brisa", {}, 232, {}}, true}};
    room.current.editor = openEditor();
    const auto read = [&] {
        auto now = parse(encodeRoom(session.services));
        validate(now, definitions()["RoomStatus"]);
        return now;
    };
    CHECK_FALSE(read()["editor"].has("mashup"));

    room.current.editor->mashup =
        room::TransitionEditor::Mashup{"s1", std::nullopt, "Mesmo ritmo e tom.", std::nullopt};
    CHECK(encode(read()["editor"]["mashup"]) == R"({"reason":"Mesmo ritmo e tom.","voiceId":"s1"})");

    room.current.editor->mashup =
        room::TransitionEditor::Mashup{"s1", std::nullopt, std::nullopt, "Os tons não combinam."};
    CHECK(encode(read()["editor"]["mashup"]) == R"({"blocked":"Os tons não combinam.","voiceId":"s1"})");

    room.current.editor->mashup = room::TransitionEditor::Mashup{"s1", "m1", std::nullopt, std::nullopt};
    CHECK(encode(read()["editor"]["mashup"]) == R"({"bridgeId":"m1","voiceId":"s1"})");
}
} // namespace
