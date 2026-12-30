// Acceptance tests for the chat with the AI in the app (#77, #78, RF-09, RF-10, RF-12, ADR 0012): what stays from one
// project to the next, what goes away with each one, and what the page hears. The agent is false, and the tools go
// through the real server. Nothing here opens a window.
#include "ChatFakes.h"
#include "ChatHost.h"
#include "TestClient.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace
{
using namespace deejai;
using namespace std::chrono_literals;
using chat::test::Names;
using mcp::test::Answer;
using mcp::test::Wire;

const std::string sendRequest =
    R"({"op":"chat","action":{"kind":"send","request":[{"kind":"text","text":"Ajusta a fila"}]}})";
const Names asBefore{"Sol", "Lua", "Mar", "Ceu"}, moved{"Sol", "Lua", "Ceu", "Mar"};

int portOf(const agent::McpTarget &target)
{
    const std::string before = "http://127.0.0.1:";
    REQUIRE(target.url.starts_with(before));
    return std::stoi(target.url.substr(before.size()));
}

// An open project with four songs, as App has it.
struct Sala
{
    CommandBus bus;
    JobManager jobs{bus, {}};
    chat::test::Playhead playhead;
    chat::test::NoAnalyses analyses;
    room::Room room{bus,
                    jobs,
                    playhead,
                    analyses,
                    [] {},
                    [] {},
                    {[](const Id &) { return std::shared_ptr<const media::AudioAnalysis>{}; },
                     [](const Id &, double) { return true; }},
                    {[](auto work) { work(); }}};
    std::vector<Id> songs;

    Sala()
    {
        for (const auto &name : asBefore)
        {
            const auto media = generateId();
            songs.push_back(generateId());
            REQUIRE(bus.executeGroup("Import", {ImportMediaCommand{media, "media/" + media + ".wav", "hash-" + media,
                                                                   200 * chat::test::rate, name},
                                                AddToQueueCommand{songs.back(), name + ".wav"},
                                                LinkQueueEntryCommand{songs.back(), media}})
                        .ok);
        }
        room.update();
        REQUIRE(queue() == asBefore);
    }
    Names queue() const
    {
        Names names;
        for (const auto &entry : bus.snapshot().queue)
            names.push_back(entry.fileName.substr(0, entry.fileName.find('.')));
        return names;
    }
};

// The app around the chat, without its window.
struct Desk
{
    mcp::test::MessageThread messages;
    BridgeServices services;
    std::chrono::steady_clock::time_point now{};
    std::vector<chat::Preferences> saved;
    std::vector<PageEvent> heard;
    bool pageListens = true;
    // Whether the system lets the server of the tools listen.
    bool portOpens = true;
    // Of the host, and gone with it.
    chat::test::Agent *agent = nullptr;
    std::unique_ptr<Sala> sala;
    std::unique_ptr<ChatHost> host;

    // As when the app opens and the person already chose Claude.
    explicit Desk(chat::Preferences preferences = {chat::Agent::Claude})
    {
        auto link = std::make_unique<chat::test::Agent>();
        agent = link.get();
        host = std::make_unique<ChatHost>(
            services, ChatHost::Options{.agent = std::move(link),
                                        .clock = [this] { return now; },
                                        .preferences = preferences,
                                        .save = [this](const chat::Preferences &changed) { saved.push_back(changed); },
                                        .post = [this](std::function<void()> job) { messages.post(std::move(job)); },
                                        .pageListens = [this] { return pageListens; },
                                        .publish = [this](const PageEvent &event) { heard.push_back(event); },
                                        .serve =
                                            [this](mcp::Server::Options options) {
                                                return portOpens ? mcp::Server::start(std::move(options)) : nullptr;
                                            }});
    }

    // In the order of App::replaceProject.
    void open()
    {
        close();
        sala = std::make_unique<Sala>();
        host->open({sala->bus, sala->room, sala->playhead, sala->analyses});
        projectReplaced(sala->bus, services);
    }
    // The project goes right after, so whoever still used it would read freed memory.
    void close()
    {
        host->close();
        sala.reset();
    }

    wire::Json ask(const std::string &request)
    {
        // Without a project the request still needs a bus.
        CommandBus none;
        std::string reply;
        handleRequest(sala ? sala->bus : none, request, services, [&](std::string text) { reply = std::move(text); });
        return wire::parse(reply);
    }
    wire::Json chat()
    {
        const auto reply = ask(R"({"op":"readChat"})");
        INFO(wire::encode(reply));
        REQUIRE(reply["ok"].boolean());
        return reply["chat"];
    }
    std::string stateOfLast()
    {
        const auto now = chat();
        const auto &turns = now["turns"].array();
        REQUIRE_FALSE(turns.empty());
        return turns.back()["state"].str();
    }
    void send()
    {
        const auto reply = ask(sendRequest);
        INFO(wire::encode(reply));
        REQUIRE(reply["ok"].boolean());
        agent->settle();
        REQUIRE_FALSE(agent->accepting.empty());
        agent->accepting.back()({});
        REQUIRE(stateOfLast() == "working");
    }
    // With an open project, the agents checked and a request that the agent works on.
    void work(bool askFirst = false)
    {
        open();
        agent->settle();
        if (askFirst)
            REQUIRE(ask(R"({"op":"chat","action":{"kind":"setAskFirst","on":true}})")["ok"].boolean());
        send();
    }
    void tick(std::chrono::milliseconds elapsed = 100ms)
    {
        now += elapsed;
        host->tick();
    }

    // What the agent sends to the tools of the open project.
    std::string calling(const std::string &tool, const std::string &arguments) const
    {
        const std::string body = R"({"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":")" + tool +
                                 R"(","arguments":)" + arguments + "}}";
        return "POST /mcp HTTP/1.1\r\nHost: 127.0.0.1\r\nAuthorization: Bearer " + agent->starts.back().target.token +
               "\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" +
               body;
    }
    std::string moveLast() const
    {
        return calling("move_in_queue",
                       R"({"songId":")" + sala->songs[3] + R"(","afterId":")" + sala->songs[1] + R"("})");
    }
    Answer callTool()
    {
        return answerTo(moveLast());
    }
    Answer answerTo(const std::string &call)
    {
        REQUIRE_FALSE(agent->starts.empty());
        Wire wire(portOf(agent->starts.back().target));
        REQUIRE(wire.connected());
        REQUIRE(wire.send(call));
        auto answer = std::async(std::launch::async, [&] { return wire.read(); });
        // The app goes on meanwhile.
        while (answer.wait_for(2ms) != std::future_status::ready)
            messages.turn();
        return answer.get();
    }
    // The call reached the app, which did not get to it yet.
    std::unique_ptr<Wire> callWaits()
    {
        REQUIRE_FALSE(agent->starts.empty());
        auto wire = std::make_unique<Wire>(portOf(agent->starts.back().target));
        REQUIRE(wire->connected());
        REQUIRE(wire->send(moveLast()));
        const auto until = mcp::test::Clock::now() + mcp::test::kPatience;
        while (messages.isEmpty() && mcp::test::Clock::now() < until)
            std::this_thread::sleep_for(2ms);
        REQUIRE_FALSE(messages.isEmpty());
        return wire;
    }

    wire::Json lastEvent(const std::string &name) const
    {
        REQUIRE_FALSE(heard.empty());
        REQUIRE(heard.back().name == name);
        return wire::parse(heard.back().text);
    }
};
} // namespace

TEST_CASE("The page has a chat while a project is open", "[chat_host]")
{
    Desk desk;
    CHECK_FALSE(desk.ask(R"({"op":"readChat"})")["ok"].boolean());
    CHECK(desk.services.chat == nullptr);

    desk.open();
    CHECK(desk.agent->asked.size() == 3);
    desk.agent->settle();
    const auto chat = desk.chat();
    CHECK(chat["agent"].str() == "claude");
    CHECK(chat["agents"].array().at(0)["ready"].boolean());
    CHECK(chat["turns"].array().empty());
    // Opening the app opens no conversation, which would use the plan of the person.
    CHECK(desk.agent->starts.empty());

    desk.close();
    CHECK(desk.services.chat == nullptr);
    CHECK_FALSE(desk.ask(R"({"op":"readChat"})")["ok"].boolean());
}

TEST_CASE("When the port of the tools does not open, the page says it and the rest of the app works", "[chat_host]")
{
    const std::string why = "O chat não abriu, mas a música continua. Quando puder, feche o deejAi e abra de novo.";
    Desk desk;
    desk.portOpens = false;
    desk.open();
    desk.tick();
    CHECK(desk.lastEvent("chatChanged")["failed"].str() == why);
    // The same for a page that has just loaded, and only once.
    CHECK(desk.chat()["failed"].str() == why);
    desk.heard.clear();
    for (int i = 0; i < 5; ++i)
        desk.tick();
    CHECK(desk.heard.empty());

    // Nothing reaches the agent, and what the person chose stays as it was.
    for (const std::string action :
         {R"({"kind":"send","request":[{"kind":"text","text":"Oi"}]})", R"({"kind":"setAskFirst","on":true})",
          R"({"kind":"chooseAgent","agent":"codex"})", R"({"kind":"checkAgents"})"})
    {
        INFO(action);
        const auto answer = desk.ask(R"({"op":"chat","action":)" + action + "}");
        REQUIRE_FALSE(answer["ok"].boolean());
        CHECK(answer["error"]["code"].str() == "Unavailable");
    }
    CHECK(desk.agent->starts.empty());
    CHECK(desk.saved.empty());

    // The Sala goes on.
    CHECK(desk.ask(R"({"op":"readProject"})")["ok"].boolean());
    CHECK(desk.sala->bus.execute(RemoveFromQueueCommand{desk.sala->songs[3]}).ok);
    desk.sala->room.update();
    CHECK(desk.sala->queue() == Names{"Sol", "Lua", "Mar"});

    // The next project tries again.
    desk.portOpens = true;
    desk.open();
    desk.agent->settle();
    desk.tick();
    CHECK_FALSE(desk.lastEvent("chatChanged").object().contains("failed"));
    desk.send();
    desk.agent->say(agent::TurnCompleted{"Pronto."});
    desk.tick();
    CHECK(desk.stateOfLast() == "done");
}

TEST_CASE("A project whose chat does not open drops the request of the one before", "[chat_host]")
{
    Desk desk;
    desk.work();
    desk.portOpens = false;
    desk.open();
    CHECK(desk.chat().object().contains("failed"));
    CHECK(desk.stateOfLast() == "failed");
    // Late words of the agent change nothing.
    desk.agent->say(agent::TurnCompleted{"Pronto."});
    desk.tick();
    CHECK(desk.stateOfLast() == "failed");
    CHECK(desk.sala->queue() == asBefore);
    desk.close();
    CHECK(desk.services.chat == nullptr);
}

TEST_CASE("What the AI does with the tools enters the project as one step, and the page hears of it", "[chat_host]")
{
    Desk desk;
    desk.work();
    const auto answer = desk.callTool();
    REQUIRE(answer.status == 200);
    INFO(answer.body);
    CHECK_FALSE(answer.isToolError());
    // Only in the draft so far.
    CHECK(desk.sala->queue() == asBefore);

    desk.agent->say(agent::TurnCompleted{"Pronto."});
    desk.tick();
    CHECK(desk.sala->queue() == moved);
    const auto chat = desk.lastEvent("chatChanged");
    const auto &turn = chat["turns"].array().at(0);
    CHECK(turn["state"].str() == "done");
    CHECK(turn["answer"].str() == "Pronto.");
    CHECK_FALSE(turn["changes"].array().empty());

    // The request ended, so the tools do nothing any more.
    CHECK(desk.callTool().isToolError());
    CHECK(desk.sala->queue() == moved);
    CHECK(desk.sala->bus.undo().ok);
    CHECK(desk.sala->queue() == asBefore);
}

TEST_CASE("The tools of the AI know whether the model that separates the songs is on this computer", "[chat_host]")
{
    Desk desk;
    StemModelStatus model;
    desk.services.stemModel = [&] { return model; };
    desk.work();
    const auto refusal = [&] {
        const auto answer =
            desk.answerTo(desk.calling("make_mashup", R"({"voiceId":")" + desk.sala->songs[0] + R"(","baseId":")" +
                                                          desk.sala->songs[1] + R"("})"));
        REQUIRE(answer.status == 200);
        INFO(answer.body);
        REQUIRE(answer.json().has("result"));
        REQUIRE(answer.isToolError());
        return answer.text();
    };
    // As in the Sala, it comes before the choice of the songs.
    CHECK(refusal().starts_with("Falta baixar o modelo"));
    // The person may download it at any moment.
    model.state = StemModelStatus::State::Downloading;
    CHECK(refusal().find("ainda está sendo baixado") != std::string::npos);
    model.state = StemModelStatus::State::Ready;
    CHECK(refusal().find("ainda está sendo analisada") != std::string::npos);
}

TEST_CASE("The clock of the app ends a proposal that nobody answered", "[chat_host]")
{
    Desk desk;
    desk.work(true);
    REQUIRE_FALSE(desk.callTool().isToolError());
    desk.agent->say(agent::TurnCompleted{"Pronto."});
    desk.tick();
    CHECK(desk.stateOfLast() == "proposed");
    CHECK(desk.sala->queue() == asBefore);

    desk.tick(120s);
    const auto chat = desk.lastEvent("chatChanged");
    CHECK(chat["turns"].array().at(0)["state"].str() == "expired");
    CHECK(desk.sala->queue() == asBefore);
    desk.send();
}

TEST_CASE("The page hears the text of the AI in small pieces, at most once for each turn of the clock", "[chat_host]")
{
    Desk desk;
    desk.work();
    desk.tick();
    desk.heard.clear();
    desk.tick();
    CHECK(desk.heard.empty());

    std::string written;
    int turns = 0;
    // One second, with an agent that writes much faster than the page can draw.
    for (; turns < 10; ++turns)
    {
        const auto before = desk.heard.size();
        for (int piece = 0; piece < 30; ++piece)
        {
            const auto text = std::to_string(turns * 30 + piece) + " é ";
            written += text;
            desk.agent->say(agent::TextDelta{text});
        }
        // Not from inside of what the agent says.
        CHECK(desk.heard.size() == before);
        desk.tick();
    }
    std::string arrived;
    for (const auto &event : desk.heard)
    {
        CHECK(event.name == "chatText");
        arrived += wire::parse(event.text)["text"].str();
    }
    CHECK(desk.heard.size() == static_cast<std::size_t>(turns));
    CHECK(arrived == written);

    desk.heard.clear();
    for (int i = 0; i < 5; ++i)
        desk.tick();
    CHECK(desk.heard.empty());
}

TEST_CASE("A page that was hidden gets all it missed at once, and only once", "[chat_host]")
{
    Desk desk;
    desk.work();
    desk.tick();
    const auto known = desk.chat()["revision"].number();
    desk.heard.clear();

    desk.pageListens = false;
    desk.agent->say(agent::TextDelta{"Vou olhar "});
    desk.tick();
    desk.agent->say(agent::TextDelta{"a fila."});
    desk.tick();
    CHECK(desk.heard.empty());
    SECTION("only text")
    {
        desk.pageListens = true;
        desk.tick();
        const auto text = desk.lastEvent("chatText");
        CHECK(text["text"].str() == "Vou olhar a fila.");
        // Right after the state that the page has, or it would think that it lost a piece.
        CHECK(text["revision"].number() == known + 1);
    }
    SECTION("also the end")
    {
        desk.agent->say(agent::TurnCompleted{"Vou olhar a fila."});
        desk.tick();
        CHECK(desk.heard.empty());
        // The clock of the request does not stop because nobody looks.
        CHECK(desk.stateOfLast() == "done");
        desk.agent->say(agent::UsageWarning{"Falta pouco.", ""});
        desk.pageListens = true;
        desk.tick();
        const auto chat = desk.lastEvent("chatChanged");
        CHECK(chat["turns"].array().at(0)["answer"].str() == "Vou olhar a fila.");
        CHECK(chat["warning"]["text"].str() == "Falta pouco.");
    }
    CHECK(desk.heard.size() == 1);
    desk.tick();
    CHECK(desk.heard.size() == 1);
}

TEST_CASE("Another project has other tools, and nothing of the one before reaches it", "[chat_host]")
{
    Desk desk;
    desk.work();
    const auto before = desk.agent->starts.back().target;
    const auto late = desk.callWaits();

    desk.close();
    // Between two projects, with the agent still talking.
    desk.agent->say(agent::TextDelta{"Tarde demais"});
    desk.host->tick();
    CHECK_FALSE(Wire(portOf(before)).connected());
    desk.open();
    desk.messages.turn();
    // Also the end of the conversation of the first project, which comes only now.
    desk.agent->settle();
    desk.tick();
    CHECK(desk.sala->queue() == asBefore);

    // What was said stays, and says that it did not enter.
    const auto chat = desk.lastEvent("chatChanged");
    REQUIRE(chat["turns"].array().size() == 1);
    CHECK(chat["turns"].array().at(0)["state"].str() == "failed");
    CHECK(chat["turns"].array().at(0)["answer"].str().empty());

    desk.send();
    REQUIRE(desk.agent->starts.size() == 2);
    const auto &after = desk.agent->starts.back().target;
    CHECK_FALSE(after.token.empty());
    CHECK(after.token != before.token);
    CHECK_FALSE(desk.callTool().isToolError());
    desk.agent->say(agent::TurnCompleted{"Pronto."});
    desk.tick();
    CHECK(desk.sala->queue() == moved);
}

TEST_CASE("The app closes in the middle of a request without changing the project", "[chat_host]")
{
    // Not sections, because Catch goes once more without any when they fail, and then no project would be open.
    const std::string moment = GENERATE("opening", "a tool waits", "proposed");
    CAPTURE(moment);
    Desk desk;
    std::unique_ptr<Wire> late;
    if (moment == "opening")
    {
        desk.open();
        for (auto &[kind, configDir, done] : std::exchange(desk.agent->questions, {}))
            done(desk.agent->claude);
        REQUIRE(desk.ask(sendRequest)["ok"].boolean());
        REQUIRE(desk.agent->starts.size() == 1);
    }
    else
        desk.work(moment == "proposed");
    if (moment == "a tool waits")
        late = desk.callWaits();
    if (moment == "proposed")
    {
        REQUIRE_FALSE(desk.callTool().isToolError());
        desk.agent->say(agent::TurnCompleted{"Pronto."});
        desk.tick();
        REQUIRE(desk.stateOfLast() == "proposed");
    }
    // Without close(), because the app may also go away by an error.
    const auto revision = desk.sala->bus.revision();
    desk.host.reset();
    CHECK(desk.services.chat == nullptr);
    CHECK(desk.sala->bus.revision() == revision);
    CHECK(desk.sala->queue() == asBefore);
    desk.sala.reset();
    desk.messages.turn();
}

TEST_CASE("What the person chooses in the chat goes to the preferences, and comes back from them", "[chat_host]")
{
    using Preferences = chat::Preferences;
    Desk desk{Preferences{}};
    desk.open();
    desk.agent->settle();
    CHECK_FALSE(desk.ask(sendRequest)["ok"].boolean());
    CHECK(desk.ask(R"({"op":"chat","action":{"kind":"chooseAgent","agent":"codex"}})")["ok"].boolean());
    CHECK(desk.ask(R"({"op":"chat","action":{"kind":"setAskFirst","on":true}})")["ok"].boolean());
    CHECK(desk.saved == std::vector{Preferences{chat::Agent::Codex}, Preferences{chat::Agent::Codex, true}});

    Desk next{Preferences{chat::Agent::Codex, true}};
    next.open();
    next.agent->settle();
    const auto chat = next.chat();
    CHECK(chat["agent"].str() == "codex");
    CHECK(chat["askFirst"].boolean());
    next.send();
    CHECK(next.agent->starts.back().kind == agent::AgentKind::Codex);
    CHECK(next.saved.empty());
}
