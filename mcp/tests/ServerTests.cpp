#include "Server.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <juce_core/juce_core.h>

#include <algorithm>
#include <deque>
#include <future>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace
{
using namespace deejai;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

// Far more than anything here takes, because the computers of the CI are slow and shared.
constexpr auto kPatience = 30s;

// The part of the app that a tool runs on. The tools only run while it turns.
class MessageThread
{
  public:
    void post(std::function<void()> job)
    {
        const std::lock_guard lock(mutex_);
        jobs_.push_back(std::move(job));
    }
    bool isEmpty()
    {
        const std::lock_guard lock(mutex_);
        return jobs_.empty();
    }
    void turn()
    {
        for (;;)
        {
            std::function<void()> job;
            {
                const std::lock_guard lock(mutex_);
                if (jobs_.empty())
                    return;
                job = std::move(jobs_.front());
                jobs_.pop_front();
            }
            job();
        }
    }

  private:
    std::mutex mutex_;
    std::deque<std::function<void()>> jobs_;
};

struct Answer
{
    // 0 when the server closed the connection without one.
    int status = 0;
    std::string body;
    wire::Json json() const
    {
        return wire::parse(body);
    }
    // What the agent reads. An error of the protocol has none.
    std::string text() const
    {
        return json()["result"]["content"].array().at(0)["text"].str();
    }
    bool isToolError() const
    {
        return json()["result"]["isError"].boolean();
    }
    int errorCode() const
    {
        return static_cast<int>(json()["error"]["code"].number());
    }
};

// A client without manners: it sends exactly these bytes.
class Wire
{
  public:
    explicit Wire(int port)
    {
        connected_ = socket_.connect("127.0.0.1", port, 10000);
    }
    bool connected() const
    {
        return connected_;
    }
    bool send(const std::string &bytes)
    {
        return socket_.write(bytes.data(), static_cast<int>(bytes.size())) == static_cast<int>(bytes.size());
    }
    // Something came, which here is always the answer or the end.
    bool heard(std::chrono::milliseconds wait = 0ms)
    {
        return socket_.waitUntilReady(true, static_cast<int>(wait.count())) != 0;
    }
    // The server closed the connection. Seen without reading, because reading would let its answer go on.
    bool wasDropped()
    {
        for (const auto until = Clock::now() + kPatience; send("x"); std::this_thread::sleep_for(50ms))
            if (Clock::now() >= until)
                return false;
        return true;
    }
    Answer read()
    {
        std::string all;
        std::size_t head = std::string::npos, whole = std::string::npos;
        const auto until = Clock::now() + kPatience;
        while (all.size() < whole && Clock::now() < until)
        {
            const int ready = socket_.waitUntilReady(true, 50);
            if (ready == 0)
                continue;
            char bytes[4096];
            const int count = ready < 0 ? 0 : socket_.read(bytes, sizeof(bytes), false);
            if (count <= 0)
                return {};
            all.append(bytes, static_cast<std::size_t>(count));
            if (head == std::string::npos && (head = all.find("\r\n\r\n")) != std::string::npos)
                whole = head + 4 + std::stoul(all.substr(all.find("Content-Length: ") + 16));
        }
        if (all.size() < whole)
            return {};
        return {std::stoi(all.substr(9, 3)), all.substr(head + 4)};
    }

  private:
    juce::StreamingSocket socket_;
    bool connected_ = false;
};

struct Desk
{
    MessageThread messages;
    std::vector<std::string> said;
    std::vector<std::thread::id> ranOn;
    std::unique_ptr<mcp::Server> server;

    mcp::Server::Options options()
    {
        mcp::Server::Options options;
        options.post = [this](std::function<void()> job) { messages.post(std::move(job)); };
        options.toolWait = options.transfer = kPatience * 2;
        options.tools.push_back({"say", "Repeats a text.",
                                 wire::parse(R"({"type":"object","properties":{"text":{"type":"string","description":
                                     "What to repeat."}},"required":["text"],"additionalProperties":false})"),
                                 [this](const wire::Json &arguments) -> mcp::ToolResult {
                                     const auto &text = arguments["text"].str();
                                     said.push_back(text);
                                     ranOn.push_back(std::this_thread::get_id());
                                     if (text == "throw")
                                         throw std::runtime_error("secret detail");
                                     if (text == "fail")
                                         return {"Não deu.", true};
                                     return {text == "long" ? std::string(4'000'000, 'x') : text};
                                 }});
        return options;
    }
    void start(mcp::Server::Options with)
    {
        server = mcp::Server::start(std::move(with));
        REQUIRE(server);
        server->openRequest();
    }

    int port() const
    {
        const std::string before = "http://127.0.0.1:", after = "/mcp";
        const auto &url = server->url();
        REQUIRE(url.starts_with(before));
        REQUIRE(url.ends_with(after));
        return std::stoi(url.substr(before.size(), url.size() - before.size() - after.size()));
    }
    std::string bearer() const
    {
        return "Authorization: Bearer " + server->token() + "\r\n";
    }
    std::string post(const std::string &body) const
    {
        return "POST /mcp HTTP/1.1\r\nHost: 127.0.0.1\r\n" + bearer() +
               "Content-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
    }
    std::string call(const std::string &text) const
    {
        return post(R"({"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"say","arguments":{"text":")" +
                    text + R"("}}})");
    }
    std::string ping() const
    {
        return post(R"({"jsonrpc":"2.0","id":"p","method":"ping"})");
    }

    // Without the message thread, for what must be answered by the network alone.
    Answer ask(const std::string &bytes) const
    {
        Wire wire(port());
        REQUIRE(wire.connected());
        REQUIRE(wire.send(bytes));
        const auto answer = wire.read();
        CHECK(answer.body.find(server->token()) == std::string::npos);
        return answer;
    }
    // While the app goes on.
    template <class Work> auto during(Work work)
    {
        auto result = std::async(std::launch::async, std::move(work));
        while (result.wait_for(2ms) != std::future_status::ready)
            messages.turn();
        return result.get();
    }
    Answer askApp(const std::string &bytes)
    {
        Wire wire(port());
        REQUIRE(wire.connected());
        REQUIRE(wire.send(bytes));
        return during([&] { return wire.read(); });
    }
    void waitForCall()
    {
        const auto until = Clock::now() + kPatience;
        while (messages.isEmpty() && Clock::now() < until)
            std::this_thread::sleep_for(2ms);
        REQUIRE_FALSE(messages.isEmpty());
    }
};
} // namespace

TEST_CASE("The client of the bridge finds the tools, uses them and hears their errors", "[mcp]")
{
    Desk desk;
    desk.start(desk.options());
    const juce::TemporaryFile file(".json");
    REQUIRE(file.getFile().replaceWithText(juce::String::fromUTF8(
        wire::encode(wire::Object{{"url", desk.server->url()}, {"token", desk.server->token()}}).c_str())));

    const auto output = desk.during([&] {
        juce::ChildProcess node;
        const juce::StringArray command{NODE_EXECUTABLE_PATH, MCP_CLIENT_PATH, file.getFile().getFullPathName()};
        return node.start(command) ? node.readAllProcessOutput().toStdString() : std::string{};
    });
    INFO(output.substr(0, 2000));
    const auto heard = wire::parse(output);

    const auto &tools = heard["tools"].array();
    REQUIRE(tools.size() == 1);
    CHECK(tools[0]["name"].str() == "say");
    CHECK(tools[0]["description"].str() == "Repeats a text.");
    CHECK(tools[0]["inputSchema"]["required"].array().at(0).str() == "text");

    const auto text = [&](const char *key) { return heard[key]["content"].array().at(0)["text"].str(); };
    CHECK_FALSE(heard["said"]["isError"].boolean());
    CHECK(text("said") == "Olá, “Sala” 🎧\n");
    CHECK(text("long").size() == 400000);
    CHECK(heard["refused"]["isError"].boolean());
    CHECK(text("refused") == "Não deu.");
    CHECK(heard["broken"]["isError"].boolean());
    CHECK(text("broken").find("secret") == std::string::npos);
    // Says which field, so that the agent can correct itself.
    CHECK(heard["wrong"]["isError"].boolean());
    CHECK(text("wrong").find("text") != std::string::npos);
    CHECK(heard["unknown"].has("failed"));

    CHECK(desk.said.size() == 4);
    CHECK(std::ranges::count(desk.ranOn, std::this_thread::get_id()) == 4);
}

TEST_CASE("Only who has the token of this session gets in, and the others are sent away before their body", "[mcp]")
{
    Desk before, desk;
    before.start(before.options());
    desk.start(desk.options());
    CHECK(desk.server->token().size() >= 32);
    REQUIRE(desk.server->token() != before.server->token());

    // The body never comes, so an answer means that nobody waited for it.
    const auto announce = [](const std::string &headers) {
        return "POST /mcp HTTP/1.1\r\nHost: 127.0.0.1\r\n" + headers + "Content-Length: 100\r\n\r\n";
    };
    auto almost = desk.bearer();
    almost[almost.size() - 3] = almost[almost.size() - 3] == 'a' ? 'b' : 'a';
    CHECK(desk.ask(announce("")).status == 401);
    CHECK(desk.ask(announce("Authorization: Bearer \r\n")).status == 401);
    CHECK(desk.ask(announce(almost)).status == 401);
    CHECK(desk.ask(announce(desk.bearer().substr(0, 40) + "\r\n")).status == 401);
    CHECK(desk.ask(announce(before.bearer())).status == 401);
    // A page in the browser of the person, even if it found the token.
    CHECK(desk.ask(announce(desk.bearer() + "Origin: http://127.0.0.1\r\n")).status == 403);
    CHECK(desk.ask(desk.ping()).status == 200);
    CHECK(desk.messages.isEmpty());

    // This address is also of this computer, but the server is not there. On every address, it would answer.
    juce::StreamingSocket elsewhere;
    CHECK_FALSE(elsewhere.connect("127.0.0.2", desk.port(), 500));
}

TEST_CASE("A request that is wrong gets the right answer, and the next one works", "[mcp]")
{
    Desk desk;
    auto options = desk.options();
    options.maxBody = 1000;
    // Only the slow ones get here.
    options.transfer = 2s;
    desk.start(std::move(options));
    const auto head = [&](const std::string &line, const std::string &headers) {
        return line + " HTTP/1.1\r\nHost: 127.0.0.1\r\n" + desk.bearer() + headers + "\r\n";
    };

    CHECK(desk.ask(head("GET /mcp", "")).status == 405);
    CHECK(desk.ask(head("POST /other", "Content-Length: 2\r\n") + "{}").status == 404);
    CHECK(desk.ask(head("POST /mcp", "")).status == 411);
    CHECK(desk.ask(head("POST /mcp", "Content-Length: -1\r\n")).status == 400);
    CHECK(desk.ask(head("POST /mcp", "Content-Length: 1001\r\n")).status == 413);
    CHECK(desk.ask(head("POST /mcp", "Content-Length: 99999999999999999999999\r\n")).status == 413);
    CHECK(desk.ask("nonsense\r\n\r\n").status == 400);
    CHECK(desk.ask("POST /mcp HTTP/1.1\r\nX: " + std::string(20000, 'x')).status == 431);

    for (const auto &[body, status, code] :
         {std::tuple{"{\"jsonrpc\":", 400, -32700},
          {"[]", 400, -32600},
          {R"({"jsonrpc":"2.0","id":1})", 400, -32600},
          {R"({"jsonrpc":"2.0","id":1,"method":"prompts/list"})", 200, -32601},
          {R"({"jsonrpc":"2.0","id":1,"method":"tools/call"})", 200, -32602},
          {R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":[]})", 200, -32602}})
    {
        INFO(body);
        const auto answer = desk.ask(desk.post(body));
        CHECK(answer.status == status);
        CHECK(answer.errorCode() == code);
    }
    // Nobody waits for the answer of a notification.
    CHECK(desk.ask(desk.post(R"({"jsonrpc":"2.0","method":"notifications/initialized"})")).status == 202);

    // Cut in the middle, in the head and in the body.
    for (const auto &part : {std::string("POST /mc"), desk.ping().substr(0, desk.ping().size() - 5)})
        REQUIRE(Wire(desk.port()).send(part));
    // Gone before a long answer.
    {
        Wire gone(desk.port());
        REQUIRE(gone.send(desk.call("long")));
        desk.waitForCall();
    }
    desk.messages.turn();
    CHECK(desk.ask(desk.ping()).status == 200);
    // Stays, and never reads its long answer.
    Wire stuck(desk.port());
    REQUIRE(stuck.send(desk.call("long")));
    desk.waitForCall();
    desk.messages.turn();
    REQUIRE(stuck.heard(kPatience));
    CHECK(desk.ask(desk.ping()).status == 200);
    CHECK(stuck.wasDropped());

    // One byte at a time would never end.
    Wire slow(desk.port());
    const auto until = Clock::now() + kPatience;
    for (const char *next = "POST /mcp HTTP/1.1\r\nX: "; !slow.heard() && Clock::now() < until; next = "x")
    {
        slow.send(next);
        std::this_thread::sleep_for(50ms);
    }
    // Heard while it was still sending, not because it gave up.
    CHECK(slow.heard());
    CHECK(slow.read().status == 408);
    CHECK(desk.ask(desk.ping()).status == 200);
}

TEST_CASE("An error that nobody expected loses only its own call", "[mcp]")
{
    Desk desk;
    auto options = desk.options();
    // Our mistake: the schema does not say what `text` is.
    options.tools[0].input = wire::parse(R"({"type":"object","properties":{"text":{}}})");
    desk.start(std::move(options));
    const auto answer = desk.ask(desk.call("Olá"));
    CHECK(answer.status == 500);
    CHECK(answer.errorCode() == -32603);
    // Without the detail.
    CHECK(answer.json()["error"]["message"].str() == "Internal error");
    CHECK(desk.ask(desk.ping()).status == 200);
    CHECK(desk.messages.isEmpty());
}

TEST_CASE("Connections that say nothing do not hold the next one", "[mcp]")
{
    Desk desk;
    desk.start(desk.options());
    const Wire silent[]{Wire(desk.port()), Wire(desk.port()), Wire(desk.port())};
    CHECK(std::ranges::all_of(silent, &Wire::connected));
    CHECK(desk.askApp(desk.call("Olá")).text() == "Olá");
}

TEST_CASE("A call that waited too long is refused, and never runs", "[mcp]")
{
    Desk desk;
    auto options = desk.options();
    options.toolWait = 200ms;
    desk.start(std::move(options));
    // The app is busy all this time.
    CHECK(desk.ask(desk.call("late")).isToolError());
    REQUIRE_FALSE(desk.messages.isEmpty());
    desk.messages.turn();
    CHECK(desk.said.empty());
}

TEST_CASE("A call only runs in the request of the person that it came in", "[mcp]")
{
    Desk desk;
    desk.start(desk.options());
    CHECK(desk.askApp(desk.call("first")).text() == "first");
    desk.server->closeRequest();
    CHECK(desk.askApp(desk.call("nobody asked")).isToolError());
    // The bridge looks at the tools before the first request.
    CHECK(desk.ask(desk.post(R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})"))
              .json()["result"]["tools"]
              .array()
              .size() == 1);

    // This one comes in time, but the app only gets to it in the next request.
    const bool closes = GENERATE(true, false);
    desk.server->openRequest();
    Wire wire(desk.port());
    REQUIRE(wire.send(desk.call("late")));
    desk.waitForCall();
    if (closes)
        desk.server->closeRequest();
    desk.server->openRequest();
    CHECK(desk.during([&] { return wire.read(); }).isToolError());
    CHECK(desk.askApp(desk.call("second")).text() == "second");
    CHECK(desk.said == std::vector<std::string>{"first", "second"});
}

TEST_CASE("The server closes at once, whatever is going on", "[mcp]")
{
    Desk desk;
    desk.start(desk.options());
    const auto port = desk.port();
    Wire silent(port), half(port), stuck(port), waiting(port);
    REQUIRE(silent.connected());
    REQUIRE(half.send("POST /mcp HTTP/1.1\r\n"));
    // Never reads its long answer.
    REQUIRE(stuck.send(desk.call("long")));
    desk.waitForCall();
    desk.messages.turn();
    REQUIRE(stuck.heard(kPatience));
    REQUIRE(waiting.send(desk.call("late")));
    desk.waitForCall();

    // Here the message thread waits for the network, and the call waits for the message thread.
    const auto start = Clock::now();
    desk.server.reset();
    CHECK(Clock::now() - start < 5s);
    desk.messages.turn();
    CHECK(desk.said == std::vector<std::string>{"long"});
    CHECK(silent.read().status == 0);
    juce::StreamingSocket again;
    CHECK_FALSE(again.connect("127.0.0.1", port, 500));
}
