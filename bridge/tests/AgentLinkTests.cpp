#include "BridgeAgentLink.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>

#include <algorithm>
#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cstdlib>
#endif

namespace
{
using namespace deejai;
using namespace deejai::agent;

// How long a call that must not wait may take on a busy machine. What it must not wait for is always longer.
constexpr int kReturnsAtOnceMs = 1000;
// A limit short enough for a test, and long enough for a busy machine to answer the other requests in time.
constexpr int kShortLimitMs = 1000;

void pass(int ms)
{
    juce::MessageManager::getInstance()->runDispatchLoopUntil(ms);
}

// Returns as soon as the condition holds; the limit only ends a test that already failed.
bool waitUntil(const std::function<bool()> &condition, int limitMs = 5000)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(limitMs);
    while (!condition())
    {
        if (std::chrono::steady_clock::now() >= deadline)
            return false;
        pass(10);
    }
    return true;
}

void setEnvironment(const char *name, const juce::String &value)
{
#if JUCE_WINDOWS
    SetEnvironmentVariableW(juce::String(name).toWideCharPointer(),
                            value.isEmpty() ? nullptr : value.toWideCharPointer());
#else
    if (value.isEmpty())
        unsetenv(name);
    else
        setenv(name, value.toRawUTF8(), 1);
#endif
}

BridgeAgentLinkConfig scripted()
{
    return {.bridge = {NODE_EXECUTABLE_PATH, SCRIPTED_BRIDGE_SCRIPT_PATH}};
}

// What came back from one call.
struct Answer
{
    int times = 0;
    // Which one it was, among everything that came back.
    int order = 0;
    std::optional<Error> error;
    // Only from status().
    AgentStatus status;
    // Only from models().
    std::vector<Model> models;

    bool worked() const
    {
        return times == 1 && !error.has_value();
    }
    bool failed() const
    {
        return times == 1 && error.has_value() && !error->message.empty();
    }
    bool failedWith(ErrorCode code) const
    {
        return failed() && error->code == code;
    }
};

// The app side of fakeScriptedBridge.mjs. Watches what every call has to respect: see behaved().
class App
{
  public:
    using Then = std::function<void()>;

    explicit App(const std::string &script, BridgeAgentLinkConfig config = scripted())
        : link_(std::make_unique<BridgeAgentLink>(std::move(config)))
    {
        setEnvironment("FAKE_BRIDGE_SCRIPT", juce::String::fromUTF8(script.c_str()));
        setEnvironment("FAKE_BRIDGE_LOG", log_.getFullPathName());
        link_->onEvent([this](const Event &event) {
            watch();
            events.push_back(event);
            if (onNextEvent)
                std::exchange(onNextEvent, {})();
        });
    }
    ~App()
    {
        destroy();
        setEnvironment("FAKE_BRIDGE_SCRIPT", {});
        setEnvironment("FAKE_BRIDGE_LOG", {});
        log_.deleteFile();
    }

    void destroy()
    {
        link_.reset();
    }

    Answer &status(AgentKind kind)
    {
        auto &answer = answers_.emplace_back();
        call([&] {
            link_->status(kind, [this, &answer](const AgentStatus &status) {
                answer.status = status;
                take(answer, status.error);
            });
        });
        return answer;
    }
    Answer &start(AgentKind kind = AgentKind::Claude, const McpTarget &target = {"http://127.0.0.1:9/mcp", "fake"})
    {
        auto &answer = answers_.emplace_back();
        call([&] { link_->start(kind, target, into(answer)); });
        return answer;
    }
    // The list goes to `models`, and the answer itself never fails.
    Answer &models(AgentKind kind)
    {
        auto &answer = answers_.emplace_back();
        call([&] {
            link_->models(kind, [this, &answer](const std::vector<Model> &models) {
                answer.models = models;
                take(answer, {});
            });
        });
        return answer;
    }
    Answer &prompt(Then then = {}, const ModelChoice &choice = {})
    {
        auto &answer = answers_.emplace_back();
        call([&] { link_->prompt("oi", choice, into(answer, std::move(then))); });
        return answer;
    }
    Answer &interrupt()
    {
        auto &answer = answers_.emplace_back();
        call([&] { link_->interrupt(into(answer)); });
        return answer;
    }
    Answer &stop()
    {
        auto &answer = answers_.emplace_back();
        call([&] { link_->stop(into(answer)); });
        return answer;
    }

    // Starts a conversation and waits for it.
    bool converses()
    {
        const auto &started = start();
        return waitUntil([&] { return started.times > 0; }) && started.worked();
    }

    int answered() const
    {
        return static_cast<int>(
            std::count_if(answers_.begin(), answers_.end(), [](const Answer &answer) { return answer.times > 0; }));
    }
    bool allAnswered() const
    {
        return waitUntil([this] { return answered() == static_cast<int>(answers_.size()); });
    }
    // No call held the message thread or called back before returning, and each one was answered once, on that thread.
    bool behaved() const
    {
        // Long enough for a second answer.
        pass(100);
        const bool once =
            std::all_of(answers_.begin(), answers_.end(), [](const Answer &answer) { return answer.times == 1; });
        return once && calledInside_ == 0 && calledElsewhere_ == 0 && slowestCallMs_ < kReturnsAtOnceMs;
    }

    // What the bridge received and did, in its own words and in order.
    std::vector<juce::var> log() const
    {
        std::vector<juce::var> entries;
        for (const auto &line : juce::StringArray::fromLines(log_.loadFileAsString()))
            if (const auto entry = juce::JSON::parse(line); entry.isObject())
                entries.push_back(entry);
        return entries;
    }
    int count(const char *op) const
    {
        const auto entries = log();
        return static_cast<int>(std::count_if(entries.begin(), entries.end(),
                                              [&](const juce::var &entry) { return entry["op"].toString() == op; }));
    }
    // Where in the log the op is for the nth time, or -1.
    int position(const char *op, int nth = 0) const
    {
        const auto entries = log();
        for (int i = 0; i < static_cast<int>(entries.size()); ++i)
            if (entries[static_cast<std::size_t>(i)]["op"].toString() == op && nth-- == 0)
                return i;
        return -1;
    }

    std::vector<Event> events;
    // Runs once, inside the next event.
    Then onNextEvent;

  private:
    void call(const std::function<void()> &function)
    {
        const bool outer = std::exchange(inside_, true);
        const auto begin = std::chrono::steady_clock::now();
        function();
        const auto took = std::chrono::steady_clock::now() - begin;
        slowestCallMs_ =
            std::max<long long>(slowestCallMs_, std::chrono::duration_cast<std::chrono::milliseconds>(took).count());
        inside_ = outer;
    }
    void watch()
    {
        if (inside_)
            ++calledInside_;
        if (!juce::MessageManager::getInstance()->isThisTheMessageThread())
            ++calledElsewhere_;
    }
    void take(Answer &answer, const std::optional<Error> &error)
    {
        watch();
        ++answer.times;
        answer.order = ++order_;
        answer.error = error;
    }
    AgentLink::Done into(Answer &answer, Then then = {})
    {
        return [this, &answer, then = std::move(then)](const std::optional<Error> &error) {
            take(answer, error);
            if (then)
                then();
        };
    }

    juce::File log_ = juce::File::getSpecialLocation(juce::File::tempDirectory)
                          .getChildFile("deejai-link-" + juce::Uuid().toDashedString());
    // Does not move what it holds when it grows.
    std::deque<Answer> answers_;
    int order_ = 0;
    bool inside_ = false;
    int calledInside_ = 0;
    int calledElsewhere_ = 0;
    long long slowestCallMs_ = 0;
    std::unique_ptr<BridgeAgentLink> link_;
};

// The tools of the app, by fakeMcpServer.ts. Its url is empty if it did not start.
class ToolServer
{
  public:
    ToolServer()
    {
        std::string line;
        if (process_.start(juce::StringArray{NODE_EXECUTABLE_PATH, FAKE_MCP_SERVER_SCRIPT_PATH},
                           juce::ChildProcess::wantStdOut))
            for (char ch = 0; process_.readProcessOutput(&ch, 1) == 1 && ch != '\n';)
                line.push_back(ch);
        const auto where = juce::JSON::parse(juce::String(line));
        url = where["url"].toString();
        token = where["token"].toString();
    }
    ~ToolServer()
    {
        process_.kill();
    }

    juce::String url, token;

  private:
    juce::ChildProcess process_;
};

const Event kRequested = SessionEnded{SessionEnded::Reason::Requested};
const Event kBridgeLost = SessionEnded{SessionEnded::Reason::BridgeLost};

TEST_CASE("No call to the agent holds the message thread or is answered inside itself", "[bridge][link][api]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    App app{R"({"readyAfterMs":2000})"};

    // With the bridge closed, and slow to open.
    const auto &status = app.status(AgentKind::Codex);
    const auto &start = app.start();
    const auto &earlyPrompt = app.prompt();
    const auto &earlyInterrupt = app.interrupt();
    const auto &stop = app.stop();
    CHECK(app.answered() == 0);
    REQUIRE(app.allAnswered());
    CHECK(status.worked());
    CHECK(status.status == AgentStatus{AgentKind::Codex, true, true, {}});
    CHECK(start.worked());
    CHECK(earlyPrompt.failed());
    CHECK(earlyInterrupt.failed());
    CHECK(stop.worked());

    // With a conversation open.
    REQUIRE(app.converses());
    const int before = app.answered();
    const auto &prompt = app.prompt();
    const auto &interrupt = app.interrupt();
    const auto &statusAgain = app.status(AgentKind::Claude);
    const auto &stopAgain = app.stop();
    CHECK(app.answered() == before);
    REQUIRE(app.allAnswered());
    CHECK(prompt.worked());
    CHECK(interrupt.worked());
    CHECK(statusAgain.worked());
    CHECK(stopAgain.worked());

    CHECK(app.behaved());
    CHECK(app.count("opened") == 1);
}

TEST_CASE("Each agent gets its own answer about being ready", "[bridge][link][api]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    // The second answer comes first.
    App app{R"({"status":[
        [{"ms":500},{"reply":{}}],
        [{"reply":{"status":{"agent":"codex","available":true,"loggedIn":false,
            "error":{"code":"not_logged_in","message":"Você não está conectado.","hint":"Entre na conta."}}}}]]})"};

    const auto &claude = app.status(AgentKind::Claude);
    const auto &codex = app.status(AgentKind::Codex);
    REQUIRE(app.allAnswered());
    CHECK(codex.order < claude.order);
    CHECK(claude.status == AgentStatus{AgentKind::Claude, true, true, {}});
    CHECK(codex.status ==
          AgentStatus{AgentKind::Codex, true, false,
                      Error{ErrorCode::NotLoggedIn, "Você não está conectado.", "Entre na conta.", ""}});
    CHECK(app.events.empty());
    CHECK(app.count("opened") == 1);
    CHECK(app.behaved());
}

TEST_CASE("What the agent says arrives typed, and only from the envelope", "[bridge][link][api]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    App app{R"({"prompt":[[
        {"reply":{}},
        {"raw":{"type":"error","error":{"code":"agent_error","message":"m","hint":"h"}}},
        {"raw":{"event":{"type":"text_delta","text":"sem conversa"}}},
        {"event":{"type":"text_delta","text":"Olá, "}},
        {"event":{"type":"tool_call","id":"1","name":"mcp__deejai__ping_mix","input":{"label":"x"}}},
        {"event":{"type":"tool_result","id":"1","name":"mcp__deejai__ping_mix","output":[{"type":"text","text":"x"}],"isError":false}},
        {"event":{"type":"tool_call","id":"2","name":"ping_mix","input":{}}},
        {"event":{"type":"tool_result","id":"2","name":"ping_mix","output":null,"isError":true}},
        {"event":{"type":"isolation_blocked","tool":"Read","reason":"fora do app"}},
        {"event":{"type":"unsupported_request","method":"item/novo","reason":"desconhecido"}},
        {"event":{"type":"retrying","cause":"no_connection","message":"De novo.","resetsAt":"2027-01-01T00:00:00.000Z"}},
        {"event":{"type":"retrying","cause":"algo_novo","message":"De novo."}},
        {"event":{"type":"usage_warning","message":"Perto do fim.","resetsAt":"2027-01-01T00:00:00.000Z"}},
        {"event":{"type":"algo_novo","text":"x"}},
        {"event":{"type":"turn_completed","text":"Olá, até já.","interrupted":true}},
        {"event":{"type":"turn_completed","text":"Fim."}}]]})"};
    REQUIRE(app.converses());

    const auto &prompt = app.prompt();
    const std::vector<Event> expected{
        TextDelta{"Olá, "},
        ToolCall{"1", "ping_mix"},
        ToolResult{"1", "ping_mix", false},
        ToolCall{"2", "ping_mix"},
        ToolResult{"2", "ping_mix", true},
        RequestRefused{"Read", "fora do app"},
        RequestRefused{"item/novo", "desconhecido"},
        Retrying{ErrorCode::NoConnection, "De novo.", "2027-01-01T00:00:00.000Z"},
        Retrying{ErrorCode::Unknown, "De novo.", ""},
        UsageWarning{"Perto do fim.", "2027-01-01T00:00:00.000Z"},
        TurnCompleted{"Olá, até já.", true},
        TurnCompleted{"Fim.", false},
    };
    CHECK(waitUntil([&] { return app.events.size() >= expected.size(); }));
    CHECK(prompt.worked());
    CHECK(app.events == expected);
    CHECK(app.behaved());
}

TEST_CASE("Every known problem keeps its code, and an unknown one is not taken for another", "[bridge][link][api]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    const std::vector<std::pair<std::string, ErrorCode>> codes{
        {"agent_not_installed", ErrorCode::AgentNotInstalled},
        {"agent_not_released", ErrorCode::AgentNotReleased},
        {"agent_outdated", ErrorCode::AgentOutdated},
        {"agent_not_responding", ErrorCode::AgentNotResponding},
        {"windows_cmd_unsupported", ErrorCode::WindowsCmdUnsupported},
        {"windows_shell_missing", ErrorCode::WindowsShellMissing},
        {"not_logged_in", ErrorCode::NotLoggedIn},
        {"account_folder_missing", ErrorCode::AccountFolderMissing},
        {"account_blocked", ErrorCode::AccountBlocked},
        {"usage_limit_reached", ErrorCode::UsageLimitReached},
        {"out_of_credit", ErrorCode::OutOfCredit},
        {"no_connection", ErrorCode::NoConnection},
        {"service_unavailable", ErrorCode::ServiceUnavailable},
        {"conversation_too_long", ErrorCode::ConversationTooLong},
        {"model_refused", ErrorCode::ModelRefused},
        {"isolation_rejected", ErrorCode::IsolationRejected},
        {"isolation_blocked", ErrorCode::IsolationBlocked},
        {"bridge_crashed", ErrorCode::BridgeCrashed},
        {"bridge_not_contained", ErrorCode::BridgeNotContained},
        {"agent_error", ErrorCode::AgentError},
        {"algo_novo", ErrorCode::Unknown},
    };
    std::string steps = R"({"reply":{}})";
    std::vector<Event> expected;
    for (const auto &[name, code] : codes)
    {
        steps += R"(,{"event":{"type":"error","error":{"code":")" + name +
                 R"(","message":"Não deu.","hint":"Espere.","resetsAt":"2027-01-01T00:00:00.000Z"}}})";
        expected.push_back(Failed{{code, "Não deu.", "Espere.", "2027-01-01T00:00:00.000Z"}});
    }
    App app{R"({"prompt":[[)" + steps + "]]}"};
    REQUIRE(app.converses());

    app.prompt();
    CHECK(waitUntil([&] { return app.events.size() >= expected.size(); }));
    CHECK(app.events == expected);
}

TEST_CASE("Each agent says its models, and one that does not has none", "[bridge][link][api]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    App app{R"({"models":[
        [{"ms":300},{"reply":{"models":[
            {"id":"opus","name":"Opus 5.6","efforts":["low","medium","high","xhigh","max"],"isDefault":true,"isOld":false},
            {"id":"claude-haiku-4-5","name":"Haiku 4.5","efforts":[],"isDefault":false,"isOld":true}]}}],
        [{"reply":{"ok":false,"error":{"code":"agent_error","message":"m","hint":"h"}}}],
        [{"reply":{"models":"outro formato"}}]]})"};

    const auto &claude = app.models(AgentKind::Claude);
    const auto &failed = app.models(AgentKind::Codex);
    const auto &strange = app.models(AgentKind::Codex);
    REQUIRE(app.allAnswered());
    CHECK(claude.models == std::vector{Model{"opus",
                                             "Opus 5.6",
                                             {Effort::Low, Effort::Medium, Effort::High, Effort::VeryHigh, Effort::Max},
                                             true,
                                             false},
                                       Model{"claude-haiku-4-5", "Haiku 4.5", {}, false, true}});
    CHECK(failed.models.empty());
    CHECK(strange.models.empty());
    CHECK(app.count("models") == 3);
    CHECK(app.behaved());
}

TEST_CASE("OpenRouter goes to the bridge by its name, and its key only by the environment", "[bridge][link][api]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    struct Key
    {
        const juce::String before = juce::SystemStats::getEnvironmentVariable("OPENROUTER_API_KEY", {});
        Key()
        {
            setEnvironment("OPENROUTER_API_KEY", "fake-openrouter-key");
        }
        ~Key()
        {
            setEnvironment("OPENROUTER_API_KEY", before);
        }
    } key;
    App app{R"({"models":[[{"reply":{"models":[
        {"id":"deepseek/deepseek-chat-v3.1:free","name":"DeepSeek V3.1","efforts":[],"isDefault":false,"isOld":false}]}}]]})"};
    const auto &status = app.status(AgentKind::OpenRouter);
    const auto &models = app.models(AgentKind::OpenRouter);
    const auto &start = app.start(AgentKind::OpenRouter);
    REQUIRE(app.allAnswered());
    CHECK(status.status == AgentStatus{AgentKind::OpenRouter, true, true, {}});
    CHECK(models.models == std::vector{Model{"deepseek/deepseek-chat-v3.1:free", "DeepSeek V3.1"}});
    REQUIRE(start.worked());
    app.prompt({}, {"deepseek/deepseek-chat-v3.1:free", {}});
    REQUIRE(app.allAnswered());

    int named = 0;
    for (const auto &entry : app.log())
    {
        const auto op = entry["op"].toString();
        if (op == "opened")
            CHECK(static_cast<bool>(entry["hasOpenRouterKey"]));
        if (op == "status" || op == "models" || op == "start")
        {
            ++named;
            CHECK(entry["agent"].toString() == "openrouter");
            CHECK_FALSE(entry.hasProperty("options"));
        }
        if (op == "prompt")
            CHECK(entry["model"].toString() == "deepseek/deepseek-chat-v3.1:free");
        CHECK_FALSE(juce::JSON::toString(entry).contains("fake-openrouter-key"));
    }
    CHECK(named == 3);
    CHECK(app.behaved());
}

TEST_CASE("Each text takes its own model and effort to the agent", "[bridge][link][api]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    App app{"{}"};
    REQUIRE(app.converses());
    app.prompt({}, {"sonnet", Effort::VeryHigh});
    app.prompt({}, {"opus", {}});
    app.prompt();
    REQUIRE(app.allAnswered());

    std::vector<juce::var> sent;
    for (const auto &entry : app.log())
        if (entry["op"].toString() == "prompt")
            sent.push_back(entry);
    REQUIRE(sent.size() == 3);
    CHECK(sent[0]["model"].toString() == "sonnet");
    CHECK(sent[0]["effort"].toString() == "xhigh");
    CHECK(sent[1]["model"].toString() == "opus");
    CHECK_FALSE(sent[1].hasProperty("effort"));
    // The default is what is absent, and never an empty name.
    CHECK_FALSE(sent[2].hasProperty("model"));
    CHECK_FALSE(sent[2].hasProperty("effort"));
    CHECK(app.behaved());
}

TEST_CASE("The link talks to an agent through the bridge of the app", "[bridge][link][api]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    ToolServer tools;
    REQUIRE(tools.url.isNotEmpty());

    App app{"{}",
            {.bridge = {NODE_EXECUTABLE_PATH, BRIDGE_PROCESS_SCRIPT_PATH},
             .agentCommand = NODE_EXECUTABLE_PATH,
             .agentArguments = {FAKE_AGENT_SCRIPT_PATH}}};
    const auto &status = app.status(AgentKind::Claude);
    const auto &start = app.start(AgentKind::Claude, {tools.url.toStdString(), tools.token.toStdString()});
    REQUIRE(app.allAnswered());
    CHECK(status.status == AgentStatus{AgentKind::Claude, true, true, {}});
    REQUIRE(start.worked());

    const auto &prompt = app.prompt();
    // The tool only works with the address and the token given to start().
    std::vector<Event> expected{
        ToolCall{"toolu_fake_1", "ping_mix"},
        ToolResult{"toolu_fake_1", "ping_mix", false},
        TextDelta{"Mixagem conferida "},
        TextDelta{"pelo Claude."},
        TurnCompleted{"Mixagem conferida pelo Claude.", false},
    };
    CHECK(waitUntil([&] { return app.events.size() >= expected.size(); }));
    CHECK(prompt.worked());
    const auto &stop = app.stop();
    CHECK(app.allAnswered());
    CHECK(stop.worked());
    expected.push_back(kRequested);
    CHECK(app.events == expected);
    CHECK(app.behaved());
}

TEST_CASE("Nothing late from the previous conversation reaches the new one", "[bridge][link][order]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    const bool stoppedBefore = GENERATE(true, false);
    CAPTURE(stoppedBefore);
    App app{R"({"start":[[{"reply":{}}],[
        {"event":{"type":"text_delta","text":"velha"},"start":0},
        {"event":{"type":"stopped","reason":"requested"},"start":0},
        {"reply":{}},
        {"event":{"type":"turn_completed","text":"velha"},"start":0},
        {"event":{"type":"stopped","reason":"crashed"},"start":0},
        {"event":{"type":"text_delta","text":"nova"}}]]})"};
    REQUIRE(app.converses());
    std::vector<Event> expected;
    if (stoppedBefore)
    {
        app.stop();
        REQUIRE(app.allAnswered());
        expected.push_back(kRequested);
    }

    REQUIRE(app.converses());
    expected.push_back(TextDelta{"nova"});
    CHECK(waitUntil([&] { return app.events.size() >= expected.size(); }));
    CHECK(app.events == expected);
    // The end of the previous one did not close this one.
    const auto &prompt = app.prompt();
    CHECK(app.allAnswered());
    CHECK(prompt.worked());
    CHECK(app.behaved());
}

TEST_CASE("Stopping a conversation that is still opening waits for it to open", "[bridge][link][order]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    App app{R"({"start":[[{"ms":500},{"reply":{}}]]})"};
    const auto &start = app.start();
    REQUIRE(waitUntil([&] { return app.count("start") == 1; }));

    const auto &stop = app.stop();
    REQUIRE(app.allAnswered());
    CHECK(start.worked());
    CHECK(stop.worked());
    CHECK(start.order < stop.order);
    CHECK(app.count("stop") == 1);
    CHECK(app.position("answered") < app.position("stop"));
    CHECK(app.events == std::vector<Event>{kRequested});

    const auto &prompt = app.prompt();
    CHECK(app.allAnswered());
    CHECK(prompt.failed());
    CHECK(app.behaved());
}

// The bridge would keep both agents running if it got the second request before finishing the first.
TEST_CASE("A new start fails the one that still waits, and goes after it", "[bridge][link][order]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    App app{R"({"start":[[{"ms":500},{"reply":{}}]]})"};
    const auto &first = app.start(AgentKind::Claude);
    REQUIRE(waitUntil([&] { return app.count("start") == 1; }));

    const auto &second = app.start(AgentKind::Codex);
    REQUIRE(app.allAnswered());
    CHECK(first.failed());
    CHECK(second.worked());
    CHECK(first.order < second.order);
    CHECK(app.position("answered") < app.position("start", 1));
    CHECK(app.events.empty());

    const auto &prompt = app.prompt();
    CHECK(app.allAnswered());
    CHECK(prompt.worked());
    CHECK(app.behaved());
}

TEST_CASE("Without an open conversation, prompt and interrupt fail right away", "[bridge][link][order]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    const std::string when = GENERATE("never opened", "still opening", "stopped", "agent left", "agent crashed");
    CAPTURE(when);
    std::string script = "{}";
    std::vector<Event> expected;
    if (when == "still opening")
        script = R"({"start":[[{"ms":1500},{"reply":{}}]]})";
    if (when == "stopped")
        expected = {kRequested};
    if (when == "agent left")
    {
        script = R"({"start":[[{"reply":{}},{"event":{"type":"stopped","reason":"exited"}}]]})";
        expected = {SessionEnded{SessionEnded::Reason::Exited}};
    }
    if (when == "agent crashed")
    {
        script = R"({"start":[[{"reply":{}},{"event":{"type":"stopped","reason":"crashed"}}]]})";
        expected = {SessionEnded{SessionEnded::Reason::Crashed}};
    }
    App app{script};
    if (when == "still opening")
    {
        app.start();
        REQUIRE(waitUntil([&] { return app.count("start") == 1; }));
    }
    else if (when != "never opened")
    {
        REQUIRE(app.converses());
        if (when == "stopped")
            app.stop();
        REQUIRE(waitUntil([&] { return app.events.size() == 1; }));
        REQUIRE(app.allAnswered());
    }

    const auto &prompt = app.prompt();
    const auto &interrupt = app.interrupt();
    REQUIRE(waitUntil([&] { return prompt.times > 0 && interrupt.times > 0; }));
    CHECK(prompt.failed());
    CHECK(interrupt.failed());
    // Neither asked the bridge, nor waited for the conversation that was opening.
    CHECK(app.count("prompt") + app.count("interrupt") == 0);
    CHECK(app.count("answered") == (when == "never opened" || when == "still opening" ? 0 : when == "stopped" ? 2 : 1));

    // There is nothing to stop anymore, or yet, and that is fine.
    const auto &stop = app.stop();
    CHECK(app.allAnswered());
    CHECK(stop.worked());
    if (when == "still opening")
        expected = {kRequested};
    CHECK(app.events == expected);
    CHECK(app.count("opened") == (when == "never opened" ? 0 : 1));
    CHECK(app.behaved());
}

TEST_CASE("Interrupting does not wait for the prompt", "[bridge][link][order]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    // The prompt is only accepted after the interrupt arrives.
    App app{R"({"prompt":[[{"until":"interrupt"},{"reply":{}}]]})"};
    REQUIRE(app.converses());

    const auto &prompt = app.prompt();
    const auto &interrupt = app.interrupt();
    CHECK(app.allAnswered());
    CHECK(prompt.worked());
    CHECK(interrupt.worked());
    CHECK(app.position("prompt") < app.position("interrupt"));
    CHECK(app.behaved());
}

// The adapters say the same problem in an event and in the answer.
TEST_CASE("A conversation that does not open says why only once", "[bridge][link][order]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    App app{R"({"start":[[
        {"event":{"type":"error","error":{"code":"agent_outdated","message":"Versão antiga.","hint":"Atualize."}}},
        {"event":{"type":"stopped","reason":"exited"}},
        {"reply":{"ok":false,"error":{"code":"agent_outdated","message":"Versão antiga.","hint":"Atualize."}}}]]})"};

    const auto &start = app.start();
    REQUIRE(app.allAnswered());
    CHECK(start.error == Error{ErrorCode::AgentOutdated, "Versão antiga.", "Atualize.", ""});
    const auto &prompt = app.prompt();
    CHECK(app.allAnswered());
    CHECK(prompt.failed());
    CHECK(app.converses());
    CHECK(app.events.empty());
    CHECK(app.behaved());
}

TEST_CASE("An agent that takes too long to say its state does not take the bridge down", "[bridge][link][limit]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    auto config = scripted();
    config.timeouts.statusMs = kShortLimitMs;
    App app{R"({"status":[[{"ms":2000},{"reply":{}}]]})", config};
    REQUIRE(app.converses());

    const auto &late = app.status(AgentKind::Codex);
    REQUIRE(app.allAnswered());
    CHECK(late.failedWith(ErrorCode::AgentNotResponding));
    CHECK(late.status.agent == AgentKind::Codex);
    CHECK_FALSE(late.status.available);

    // The answer that comes after the limit changes nothing, and the conversation goes on.
    REQUIRE(waitUntil([&] { return app.count("answered") == 2; }));
    const auto &again = app.status(AgentKind::Codex);
    const auto &prompt = app.prompt();
    CHECK(app.allAnswered());
    CHECK(again.worked());
    CHECK(prompt.worked());
    CHECK(app.events.empty());
    CHECK(app.count("opened") == 1);
    CHECK(app.behaved());
}

TEST_CASE("A list of models that never comes is as none, and holds up nothing", "[bridge][link][limit]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    auto config = scripted();
    config.timeouts.modelsMs = kShortLimitMs;
    App app{R"({"models":[[]]})", config};
    const auto &models = app.models(AgentKind::Claude);
    REQUIRE(app.converses());
    const auto &prompt = app.prompt();
    REQUIRE(waitUntil([&] { return prompt.times == 1; }));
    CHECK(prompt.worked());
    // The conversation opened and took the text while the list was still missing.
    CHECK(models.times == 0);
    REQUIRE(app.allAnswered());
    CHECK(models.models.empty());
    CHECK(app.count("opened") == 1);
    CHECK(app.events.empty());
    CHECK(app.behaved());
}

TEST_CASE("A request without an answer fails at its limit and keeps the conversation", "[bridge][link][limit]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    const bool isPrompt = GENERATE(true, false);
    CAPTURE(isPrompt);
    auto config = scripted();
    (isPrompt ? config.timeouts.promptMs : config.timeouts.interruptMs) = kShortLimitMs;
    App app{R"({"prompt":[[]],"interrupt":[[]]})", config};
    REQUIRE(app.converses());

    const auto &unanswered = isPrompt ? app.prompt() : app.interrupt();
    REQUIRE(app.allAnswered());
    CHECK(unanswered.failedWith(ErrorCode::AgentNotResponding));
    const auto &again = isPrompt ? app.prompt() : app.interrupt();
    CHECK(app.allAnswered());
    CHECK(again.worked());
    CHECK(app.events.empty());
    CHECK(app.count("opened") == 1);
    CHECK(app.behaved());
}

TEST_CASE("A conversation that opens after its limit does not stay open", "[bridge][link][limit]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    auto config = scripted();
    config.timeouts.startMs = kShortLimitMs;
    App app{R"({"start":[[{"ms":2000},{"reply":{}},{"event":{"type":"text_delta","text":"tarde"}}]]})", config};

    const auto &late = app.start();
    REQUIRE(app.allAnswered());
    CHECK(late.failedWith(ErrorCode::AgentNotResponding));
    const auto &prompt = app.prompt();
    CHECK(app.allAnswered());
    CHECK(prompt.failed());
    // Either way, no agent goes on without the app knowing.
    CHECK(waitUntil([&] { return app.count("stop") + app.count("left") > 0; }));
    CHECK(app.events.empty());
    CHECK(app.behaved());
}

TEST_CASE("A conversation that does not end takes the bridge with it", "[bridge][link][limit]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    auto config = scripted();
    config.timeouts.stopMs = kShortLimitMs;
    App app{R"({"stop":[[]],"status":[[]]})", config};
    REQUIRE(app.converses());

    // The bridge does not tell that it ended when the app is who gave up on it.
    const auto &status = app.status(AgentKind::Claude);
    const auto &stop = app.stop();
    REQUIRE(app.allAnswered());
    CHECK(stop.worked());
    CHECK(status.failed());
    CHECK(waitUntil([&] { return app.count("left") == 1; }));
    CHECK(app.events == std::vector<Event>{kRequested});

    CHECK(app.converses());
    CHECK(app.count("opened") == 2);
    CHECK(app.events.size() == 1);
    CHECK(app.behaved());
}

TEST_CASE("Losing the bridge answers what waits, and only the next request opens another", "[bridge][link][loss]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    const std::string reopens = GENERATE("later", "inside the event", "inside the answer");
    CAPTURE(reopens);
    App app{R"({"status":[[]],"prompt":[[{"exit":true}]]})"};
    REQUIRE(app.converses());

    const Answer *again = nullptr;
    std::size_t eventsBeforeAnswer = 0;
    if (reopens == "inside the event")
        app.onNextEvent = [&] { again = &app.start(); };
    const auto &status = app.status(AgentKind::Codex);
    const auto &prompt = app.prompt([&] {
        eventsBeforeAnswer = app.events.size();
        if (reopens == "inside the answer")
            again = &app.start();
    });
    REQUIRE(waitUntil([&] { return status.times > 0 && prompt.times > 0; }));
    CHECK(status.failedWith(ErrorCode::BridgeCrashed));
    CHECK(status.status.agent == AgentKind::Codex);
    CHECK(prompt.failedWith(ErrorCode::BridgeCrashed));
    CHECK(app.events == std::vector<Event>{kBridgeLost});
    // So that the end never seems to be of a conversation started inside an answer.
    CHECK(eventsBeforeAnswer == 1);

    if (reopens == "later")
    {
        pass(1000);
        CHECK(app.count("opened") == 1);
        again = &app.start();
    }
    REQUIRE(again != nullptr);
    CHECK(app.allAnswered());
    CHECK(again->worked());
    CHECK(app.count("opened") == 2);
    CHECK(app.events.size() == 1);
    CHECK(app.behaved());
}

// BridgeProcess drops the notice of the crash when another bridge opens before it arrives.
TEST_CASE("What waited on a lost bridge is answered even if the app asks again first", "[bridge][link][loss]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    App app{R"({"prompt":[[{"exit":true}]]})"};
    REQUIRE(app.converses());
    const auto &prompt = app.prompt();
    // The messages do not run, so the notice still waits when the app asks for the status.
    for (int i = 0; i < 500 && app.count("left") == 0; ++i)
        juce::Thread::sleep(10);
    REQUIRE(app.count("left") == 1);
    juce::Thread::sleep(500);
    REQUIRE(prompt.times == 0);

    const auto &status = app.status(AgentKind::Claude);
    REQUIRE(app.allAnswered());
    CHECK(prompt.failedWith(ErrorCode::BridgeCrashed));
    CHECK(status.worked());
    CHECK(app.events == std::vector<Event>{kBridgeLost});
    CHECK(app.count("opened") == 2);
    CHECK(app.behaved());
}

TEST_CASE("A bridge that fails without a conversation is told only in the answers", "[bridge][link][loss]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    const std::string problem = GENERATE("missing file", "never ready", "crash");
    CAPTURE(problem);
    auto config = scripted();
    std::string script = R"({"start":[[]],"status":[[{"until":"start"},{"exit":true}]]})";
    auto code = ErrorCode::BridgeCrashed;
    if (problem == "missing file")
    {
        config.bridge.scriptPath += ".missing";
        code = ErrorCode::BridgeMissing;
    }
    if (problem == "never ready")
    {
        config.bridge.startupTimeoutMs = 500;
        script = R"({"readyAfterMs":20000})";
        code = ErrorCode::BridgeNotOpened;
    }
    App app{script, config};

    const auto &status = app.status(AgentKind::Claude);
    const auto &start = app.start();
    REQUIRE(app.allAnswered());
    CHECK(status.failedWith(code));
    CHECK(start.failedWith(code));
    CHECK(app.behaved());
    CHECK(app.events.empty());
}

TEST_CASE("Nothing is called back after the link is gone", "[bridge][link][loss]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    auto config = scripted();
    config.timeouts.promptMs = kShortLimitMs;
    App app{R"({"prompt":[[]],"interrupt":[[{"event":{"type":"text_delta","text":"x"}},{"reply":{}}]]})", config};
    REQUIRE(app.converses());

    const auto &unanswered = app.prompt();
    const auto &answered = app.interrupt();
    // The messages do not run, so what the bridge said still waits when the link goes.
    for (int i = 0; i < 500 && app.count("answered") < 2; ++i)
        juce::Thread::sleep(10);
    REQUIRE(app.count("answered") == 2);
    juce::Thread::sleep(200);
    app.destroy();
    // Past the limit of the prompt.
    pass(kShortLimitMs + 500);
    CHECK(unanswered.times + answered.times == 0);
    CHECK(app.events.empty());
}

TEST_CASE("Account folder is forwarded only when set, and omitted for the default account", "[bridge][link][api]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    auto config = scripted();
    const juce::TemporaryFile logFile;
    const juce::File log = logFile.getFile();
    setEnvironment("FAKE_BRIDGE_SCRIPT", "{}");
    setEnvironment("FAKE_BRIDGE_LOG", log.getFullPathName());
    struct EnvReset
    {
        ~EnvReset()
        {
            setEnvironment("FAKE_BRIDGE_LOG", "");
            setEnvironment("FAKE_BRIDGE_SCRIPT", "");
        }
    } envReset;

    auto link = std::make_unique<BridgeAgentLink>(config);
    int answered = 0;
    const McpTarget target{"http://127.0.0.1:1/mcp", "tok"};
    link->status(AgentKind::Claude, "C:\\accounts\\work", [&](const AgentStatus &s) {
        CHECK(s.loggedIn);
        ++answered;
    });
    link->status(AgentKind::Claude, [&](const AgentStatus &s) {
        CHECK(s.loggedIn);
        ++answered;
    });
    link->models(AgentKind::Codex, "C:\\accounts\\codex-work", [&](const std::vector<Model> &) { ++answered; });
    link->models(AgentKind::Codex, [&](const std::vector<Model> &) { ++answered; });
    link->start(AgentKind::Claude, "C:\\accounts\\work", target, [&](const std::optional<Error> &err) {
        CHECK(!err.has_value());
        ++answered;
    });
    REQUIRE(waitUntil([&] { return answered == 5; }));
    link->start(AgentKind::Claude, target, [&](const std::optional<Error> &err) {
        CHECK(!err.has_value());
        ++answered;
    });
    REQUIRE(waitUntil([&] { return answered == 6; }));

    std::vector<juce::var> sent;
    for (const auto &line : juce::StringArray::fromLines(log.loadFileAsString()))
    {
        const auto entry = juce::JSON::parse(line);
        const auto op = entry["op"].toString();
        if (op == "status" || op == "models" || op == "start")
            sent.push_back(entry);
    }
    REQUIRE(sent.size() == 6);
    std::vector<juce::var> statuses, models, starts;
    for (const auto &entry : sent)
    {
        const auto op = entry["op"].toString();
        if (op == "status")
            statuses.push_back(entry);
        else if (op == "models")
            models.push_back(entry);
        else
            starts.push_back(entry);
    }
    REQUIRE(statuses.size() == 2);
    REQUIRE(models.size() == 2);
    REQUIRE(starts.size() == 2);
    auto hasConfigDir = [](const std::vector<juce::var> &items, const juce::String &expected) {
        return std::any_of(items.begin(), items.end(), [&](const juce::var &item) {
            return expected.isEmpty() ? !item.hasProperty("options")
                                      : item["options"]["configDir"].toString() == expected;
        });
    };
    CHECK(hasConfigDir(statuses, "C:\\accounts\\work"));
    CHECK(hasConfigDir(statuses, ""));
    CHECK(hasConfigDir(models, "C:\\accounts\\codex-work"));
    CHECK(hasConfigDir(models, ""));
    CHECK(starts[0]["options"]["configDir"].toString() == "C:\\accounts\\work");
    CHECK(!starts[1].hasProperty("options"));
}
} // namespace
