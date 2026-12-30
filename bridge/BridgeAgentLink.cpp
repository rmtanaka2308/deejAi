#include "BridgeAgentLink.h"

#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <utility>

namespace deejai::agent
{
namespace
{
using Clock = std::chrono::steady_clock;

// How often the limits are looked at.
constexpr int kTickMs = 50;
// The most that one look counts. A later one means that the computer was suspended or the window was busy, and then
// the answer may already be waiting to be read.
constexpr int kLongestTickMs = 5 * kTickMs;

constexpr std::array<std::pair<const char *, ErrorCode>, 22> kErrorCodes{{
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
    {"bridge_not_opened", ErrorCode::BridgeNotOpened},
    {"bridge_missing", ErrorCode::BridgeMissing},
    {"agent_error", ErrorCode::AgentError},
}};

constexpr std::array<std::pair<const char *, Effort>, 5> kEfforts{{
    {"low", Effort::Low},
    {"medium", Effort::Medium},
    {"high", Effort::High},
    {"xhigh", Effort::VeryHigh},
    {"max", Effort::Max},
}};

juce::String toJuce(const std::string &text)
{
    return juce::String::fromUTF8(text.data(), static_cast<int>(text.size()));
}

std::string textOf(const juce::var &value)
{
    return value.toString().toStdString();
}

ErrorCode codeOf(const std::string &name)
{
    const auto found =
        std::find_if(kErrorCodes.begin(), kErrorCodes.end(), [&](const auto &known) { return name == known.first; });
    return found == kErrorCodes.end() ? ErrorCode::Unknown : found->second;
}

Error errorOf(const juce::var &error)
{
    return {codeOf(textOf(error["code"])), textOf(error["message"]), textOf(error["hint"]), textOf(error["resetsAt"])};
}

// Nothing for what is not a list.
std::vector<Model> modelsOf(const juce::var &list)
{
    std::vector<Model> models;
    const auto *entries = list.getArray();
    if (entries == nullptr)
        return models;
    for (const auto &entry : *entries)
    {
        Model model{textOf(entry["id"]), textOf(entry["name"])};
        if (model.id.empty() || model.name.empty())
            continue;
        for (const auto &[name, effort] : kEfforts)
            if (const auto *names = entry["efforts"].getArray(); names != nullptr && names->contains(name))
                model.efforts.push_back(effort);
        model.isDefault = static_cast<bool>(entry["isDefault"]);
        model.isOld = static_cast<bool>(entry["isOld"]);
        models.push_back(std::move(model));
    }
    return models;
}

Error noConversation()
{
    return {ErrorCode::AgentError, "Nenhuma conversa com a IA está aberta.",
            "Comece uma conversa nova e envie o pedido de novo.", ""};
}

Error replacedByAnother()
{
    return {ErrorCode::AgentError, "Esta conversa deu lugar a outra antes de abrir.", "Continue na conversa nova.", ""};
}

Error notResponding()
{
    return {ErrorCode::AgentNotResponding, "A IA demorou demais para responder.", "Tente de novo daqui a pouco.", ""};
}

Error notSent()
{
    return {ErrorCode::AgentError, "O deejAi não conseguiu enviar o pedido para a IA.",
            "Espere um pouco e tente de novo, ou envie um texto menor.", ""};
}

Error bridgeLost()
{
    return {ErrorCode::BridgeCrashed, "A conexão com a IA caiu. O som continua tocando normalmente.",
            "Comece uma conversa nova.", ""};
}

const char *nameOf(AgentKind kind)
{
    switch (kind)
    {
    case AgentKind::Claude:
        return "claude";
    case AgentKind::Codex:
        return "codex";
    case AgentKind::OpenRouter:
        return "openrouter";
    }
    return "";
}

// Claude Code puts the name of the server before the one of the tool; Codex does not.
std::string toolNameOf(const juce::var &name)
{
    const juce::String text = name.toString();
    const juce::String prefix = "mcp__deejai__";
    return (text.startsWith(prefix) ? text.substring(prefix.length()) : text).toStdString();
}

SessionEnded::Reason reasonOf(const std::string &reason)
{
    if (reason == "requested")
        return SessionEnded::Reason::Requested;
    return reason == "crashed" ? SessionEnded::Reason::Crashed : SessionEnded::Reason::Exited;
}

// Nothing for a type that this version of the app does not know.
std::optional<Event> eventOf(const juce::var &event)
{
    const std::string type = textOf(event["type"]);
    if (type == "text_delta")
        return TextDelta{textOf(event["text"])};
    if (type == "tool_call")
        return ToolCall{textOf(event["id"]), toolNameOf(event["name"])};
    if (type == "tool_result")
        return ToolResult{textOf(event["id"]), toolNameOf(event["name"]), static_cast<bool>(event["isError"])};
    if (type == "isolation_blocked")
        return RequestRefused{textOf(event["tool"]), textOf(event["reason"])};
    if (type == "unsupported_request")
        return RequestRefused{textOf(event["method"]), textOf(event["reason"])};
    if (type == "turn_completed")
        return TurnCompleted{textOf(event["text"]), static_cast<bool>(event["interrupted"])};
    if (type == "error")
        return Failed{errorOf(event["error"])};
    if (type == "retrying")
        return Retrying{codeOf(textOf(event["cause"])), textOf(event["message"]), textOf(event["resetsAt"])};
    if (type == "usage_warning")
        return UsageWarning{textOf(event["message"]), textOf(event["resetsAt"])};
    if (type == "stopped")
        return SessionEnded{reasonOf(textOf(event["reason"]))};
    return std::nullopt;
}
} // namespace

// Every callback may call the link again, so the state is always up to date before one runs.
struct BridgeAgentLink::Impl final : private juce::Timer
{
    // Gets the line of the bridge, or the error that came in its place.
    using Reply = std::function<void(const juce::var &line, const std::optional<Error> &error)>;

    enum class Op
    {
        status,
        models,
        start,
        prompt,
        interrupt,
        stop
    };

    struct Request
    {
        std::string id;
        Op op;
        std::string line;
        int limitMs;
        Reply reply;
        bool sent = false;
        int waitedMs = 0;
    };

    // A conversation that the app asked for and that is not open yet.
    struct Start
    {
        AgentKind kind;
        std::string configDir;
        McpTarget target;
        // Empty once another start() took its place.
        Done done;
        // The stop() calls that wait for it to open.
        std::vector<Done> stops{};
        std::string id{};
    };

    // All that waits for a bridge, taken out so that what the callbacks ask for next does not mix with it.
    struct Waiting
    {
        std::vector<Request> requests;
        std::vector<Start> starts;
    };

    explicit Impl(BridgeAgentLinkConfig cfg) : config(std::move(cfg)), bridge(config.bridge)
    {
        bridge.onEvent([this](const std::string &line) { receive(line); });
        bridge.onCrash([this](const std::string &) {
            const Error error = bridgeProblem();
            auto waiting = takeWaiting();
            endConversation(SessionEnded::Reason::BridgeLost);
            fail(waiting, error);
        });
    }

    ~Impl() override
    {
        *alive = false;
        stopTimer();
    }

    void status(AgentKind kind, const std::string &configDir, StatusDone done)
    {
        openBridge();
        auto fields = agentFields(kind, configDir);
        send(Op::status, "status", std::move(fields), config.timeouts.statusMs,
             [kind, done = std::move(done)](const juce::var &line, const std::optional<Error> &error) {
                 AgentStatus status{kind, false, false, error};
                 if (!error.has_value())
                 {
                     const juce::var said = line["status"];
                     status.available = static_cast<bool>(said["available"]);
                     status.loggedIn = static_cast<bool>(said["loggedIn"]);
                     if (said["error"].isObject())
                         status.error = errorOf(said["error"]);
                 }
                 if (done)
                     done(status);
             });
    }

    void models(AgentKind kind, const std::string &configDir, ModelsDone done)
    {
        openBridge();
        send(Op::models, "models", agentFields(kind, configDir), config.timeouts.modelsMs,
             [done = std::move(done)](const juce::var &line, const std::optional<Error> &error) {
                 if (done)
                     done(error.has_value() ? std::vector<Model>{} : modelsOf(line["models"]));
             });
    }

    void start(Start next)
    {
        // The app left this one, so its end is not told, not even if the bridge was lost.
        conversation.clear();
        endIsUntold = false;
        openBridge();
        if (!current.has_value())
        {
            sendStart(std::move(next));
            return;
        }
        // The bridge only starts one at a time: with two, it would lose track of the first agent.
        later([done = std::exchange(current->done, {})] { answer(done, replacedByAnother()); });
        if (following.has_value())
            later([replaced = std::move(*following)] { leave(replaced); });
        following = std::move(next);
    }

    void sendStart(Start next)
    {
        auto fields = agentFields(next.kind, next.configDir);
        auto *target = new juce::DynamicObject();
        target->setProperty("url", toJuce(next.target.url));
        target->setProperty("token", toJuce(next.target.token));
        fields->setProperty("mcp", juce::var(target));
        next.id = juce::Uuid().toDashedString().toStdString();
        const std::string id = next.id;
        current = std::move(next);
        send(
            Op::start, "start", std::move(fields), config.timeouts.startMs,
            [this](const juce::var &, const std::optional<Error> &error) { started(error); }, id);
    }

    void started(const std::optional<Error> &error)
    {
        Start opened = std::move(*std::exchange(current, std::nullopt));
        if (following.has_value())
        {
            // The bridge ends the first conversation when it gets the second.
            sendStart(std::move(*std::exchange(following, std::nullopt)));
            leave(opened);
            return;
        }
        if (error.has_value())
        {
            answer(opened.done, error);
            answerAll(opened.stops);
            return;
        }
        conversation = opened.id;
        // Goes first, so that nothing that the answer below asks for reaches the bridge before it.
        for (auto &done : opened.stops)
            stop(std::move(done));
        answer(opened.done, std::nullopt);
    }

    // For prompt() and interrupt().
    void sendToConversation(Op op, const char *name, juce::DynamicObject::Ptr fields, int limitMs, Done done)
    {
        if (conversation.empty())
        {
            later([done = std::move(done)] { answer(done, noConversation()); });
            return;
        }
        send(op, name, std::move(fields), limitMs,
             [done = std::move(done)](const juce::var &, const std::optional<Error> &error) { answer(done, error); });
    }

    void stop(Done done)
    {
        if (following.has_value() || current.has_value())
        {
            (following.has_value() ? *following : *current).stops.push_back(std::move(done));
            return;
        }
        if (conversation.empty())
        {
            later([done = std::move(done)] { answer(done, std::nullopt); });
            return;
        }
        stopping = conversation;
        send(Op::stop, "stop", new juce::DynamicObject(), config.timeouts.stopMs,
             [this, stopped = conversation, done = std::move(done)](const juce::var &line,
                                                                    const std::optional<Error> &error) {
                 // The bridge tells the end before this answer. This is for when it had nothing left to end.
                 if (!error.has_value() && line.isObject() && conversation == stopped)
                     endConversation(SessionEnded::Reason::Requested);
                 answer(done, error);
             });
    }

    // Opens the bridge if it is closed. What waited for one that was lost fails here, because BridgeProcess drops the
    // notice of a crash when another bridge opens before the notice arrives.
    void openBridge()
    {
        if (opening || bridge.isRunning())
            return;
        const Error error = bridgeProblem();
        endIsUntold = endIsUntold || !std::exchange(conversation, {}).empty();
        later([this, error, waiting = std::make_shared<Waiting>(takeWaiting())] {
            if (std::exchange(endIsUntold, false))
                emit(SessionEnded{SessionEnded::Reason::BridgeLost});
            fail(*waiting, error);
        });

        opening = true;
        bridge.open([this](bool ok) {
            opening = false;
            if (!ok)
            {
                const Error problem = bridgeProblem();
                auto waiting = takeWaiting();
                fail(waiting, problem);
                return;
            }
            // Sending calls nobody back, so the list stays as it is.
            for (auto &request : requests)
                handOver(request);
        });
    }

    juce::DynamicObject::Ptr agentFields(AgentKind kind, const std::string &configDir) const
    {
        juce::DynamicObject::Ptr fields = new juce::DynamicObject();
        fields->setProperty("agent", nameOf(kind));
        if (!config.agentCommand.empty() || !configDir.empty())
        {
            auto *options = new juce::DynamicObject();
            if (!config.agentCommand.empty())
            {
                juce::Array<juce::var> arguments;
                for (const auto &argument : config.agentArguments)
                    arguments.add(toJuce(argument));
                options->setProperty("command", toJuce(config.agentCommand));
                options->setProperty("commandArgsPrefix", arguments);
            }
            if (!configDir.empty())
                options->setProperty("configDir", toJuce(configDir));
            fields->setProperty("options", juce::var(options));
        }
        return fields;
    }

    void send(Op op, const char *name, juce::DynamicObject::Ptr fields, int limitMs, Reply reply, std::string id = {})
    {
        if (id.empty())
            id = juce::Uuid().toDashedString().toStdString();
        fields->setProperty("op", name);
        fields->setProperty("id", toJuce(id));
        auto &request = requests.emplace_back(Request{std::move(id), op,
                                                      juce::JSON::toString(juce::var(fields.get()), true).toStdString(),
                                                      limitMs, std::move(reply)});
        if (!opening)
            handOver(request);
    }

    void handOver(Request &request)
    {
        request.sent = true;
        const bool accepted = bridge.sendLine(request.line);
        // It may have the token of the session, or a long text.
        request.line = {};
        if (!isTimerRunning())
        {
            lastTick = Clock::now();
            startTimer(kTickMs);
        }
        // Too large, or the bridge was just lost. A stop() stays until its limit, which ends the bridge.
        if (!accepted && request.op != Op::stop)
            later([this, id = request.id] {
                if (auto refused = take(id))
                    refused->reply({}, bridge.isRunning() ? notSent() : bridgeProblem());
            });
    }

    std::optional<Request> take(const std::string &id)
    {
        const auto found =
            std::find_if(requests.begin(), requests.end(), [&](const Request &request) { return request.id == id; });
        if (found == requests.end())
            return std::nullopt;
        Request request = std::move(*found);
        requests.erase(found);
        return request;
    }

    void receive(const std::string &text)
    {
        const juce::var line = juce::JSON::parse(toJuce(text));
        if (line["event"].isObject())
        {
            // Only of the open conversation: one that did not open says why in the answer to start().
            if (conversation.empty() || textOf(line["session"]) != conversation)
                return;
            const auto event = eventOf(line["event"]);
            if (!event.has_value())
                return;
            if (std::holds_alternative<SessionEnded>(*event))
                conversation.clear();
            emit(*event);
            return;
        }
        // An answer after its limit finds no request. An error of BridgeProcess has no id, and comes by onCrash() or
        // open() too.
        if (auto request = take(textOf(line["id"])))
            request->reply(line, static_cast<bool>(line["ok"]) ? std::nullopt : std::optional(errorOf(line["error"])));
    }

    void timerCallback() override
    {
        const auto now = Clock::now();
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastTick).count();
        lastTick = now;
        const int counted = static_cast<int>(std::min<long long>(elapsed, kLongestTickMs));
        std::vector<std::string> expired;
        for (auto &request : requests)
            if (request.sent && (request.waitedMs += counted) >= request.limitMs)
                expired.push_back(request.id);
        // One of them may already have ended with another.
        for (const auto &id : expired)
            if (auto request = take(id))
                expire(*request);
        if (requests.empty())
            stopTimer();
    }

    void expire(Request &request)
    {
        if (request.op != Op::stop && request.op != Op::start)
        {
            request.reply({}, notResponding());
            return;
        }

        // Only ending the bridge makes sure that no agent goes on by itself. It does not tell that it ended when the
        // app is who asked, so what waited for it fails here.
        bridge.giveUp();
        if (request.op == Op::start)
        {
            Start late = std::move(*std::exchange(current, std::nullopt));
            auto next = std::exchange(following, std::nullopt);
            auto waiting = takeWaiting();
            // It never reached this bridge, so it can still open in another.
            if (next.has_value())
            {
                openBridge();
                sendStart(std::move(*next));
            }
            answer(late.done, notResponding());
            answerAll(late.stops);
            fail(waiting, bridgeLost());
            return;
        }
        auto waiting = takeWaiting();
        endConversation(conversation == stopping ? SessionEnded::Reason::Requested : SessionEnded::Reason::BridgeLost);
        request.reply({}, std::nullopt);
        fail(waiting, bridgeLost());
    }

    Waiting takeWaiting()
    {
        Waiting waiting;
        waiting.requests = std::exchange(requests, {});
        // The request of a start() has no more than what is in `current`.
        std::erase_if(waiting.requests, [](const Request &request) { return request.op == Op::start; });
        for (auto *start : {&current, &following})
            if (start->has_value())
                waiting.starts.push_back(std::move(*std::exchange(*start, std::nullopt)));
        return waiting;
    }

    static void fail(Waiting &waiting, const Error &error)
    {
        for (auto &request : waiting.requests)
            request.reply({}, error);
        for (auto &start : waiting.starts)
        {
            answer(start.done, error);
            // There is nothing left to stop.
            answerAll(start.stops);
        }
    }

    // Answers a start() that gave its place to another.
    static void leave(const Start &start)
    {
        answer(start.done, replacedByAnother());
        answerAll(start.stops);
    }

    static void answer(const Done &done, const std::optional<Error> &error)
    {
        if (done)
            done(error);
    }

    static void answerAll(const std::vector<Done> &stops)
    {
        for (const auto &done : stops)
            answer(done, std::nullopt);
    }

    void endConversation(SessionEnded::Reason reason)
    {
        if (!std::exchange(conversation, {}).empty())
            emit(SessionEnded{reason});
    }

    void emit(const Event &event) const
    {
        // A copy, because it may put another in its place.
        if (const auto callback = eventCallback)
            callback(event);
    }

    // Why there is no bridge.
    Error bridgeProblem() const
    {
        const auto crash = bridge.lastCrash();
        return crash.has_value() ? Error{codeOf(crash->code), crash->message, crash->hint, ""} : bridgeLost();
    }

    void later(std::function<void()> function) const
    {
        juce::MessageManager::callAsync([token = alive, function = std::move(function)] {
            if (*token)
                function();
        });
    }

    BridgeAgentLinkConfig config;
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);
    EventCallback eventCallback;

    // In the order they were asked for. Those of a bridge that still opens were not sent.
    std::vector<Request> requests;
    Clock::time_point lastTick;

    bool opening = false;
    // The start() that the bridge is working on, and the one that goes after it.
    std::optional<Start> current;
    std::optional<Start> following;
    // The id of the start() that opened it. Empty without one.
    std::string conversation;
    // The one that the last stop() asked to end.
    std::string stopping;
    // A conversation was lost with its bridge, and the app was not told yet.
    bool endIsUntold = false;

    // The last, so that it ends before what its callbacks use.
    BridgeProcess bridge;
};

BridgeAgentLink::BridgeAgentLink(BridgeAgentLinkConfig config) : impl_(std::make_unique<Impl>(std::move(config)))
{
}

BridgeAgentLink::~BridgeAgentLink() = default;

void BridgeAgentLink::onEvent(EventCallback callback)
{
    impl_->eventCallback = std::move(callback);
}

void BridgeAgentLink::status(AgentKind kind, StatusDone done)
{
    status(kind, "", std::move(done));
}

void BridgeAgentLink::status(AgentKind kind, const std::string &configDir, StatusDone done)
{
    impl_->status(kind, configDir, std::move(done));
}

void BridgeAgentLink::models(AgentKind kind, ModelsDone done)
{
    models(kind, "", std::move(done));
}

void BridgeAgentLink::models(AgentKind kind, const std::string &configDir, ModelsDone done)
{
    impl_->models(kind, configDir, std::move(done));
}

void BridgeAgentLink::start(AgentKind kind, const McpTarget &target, Done done)
{
    start(kind, "", target, std::move(done));
}

void BridgeAgentLink::start(AgentKind kind, const std::string &configDir, const McpTarget &target, Done done)
{
    impl_->start({kind, configDir, target, std::move(done)});
}

void BridgeAgentLink::prompt(const std::string &text, const ModelChoice &choice, Done done)
{
    juce::DynamicObject::Ptr fields = new juce::DynamicObject();
    fields->setProperty("text", toJuce(text));
    if (!choice.model.empty())
        fields->setProperty("model", toJuce(choice.model));
    if (choice.effort)
        fields->setProperty("effort", std::ranges::find(kEfforts, *choice.effort, [](const auto &known) {
                                          return known.second;
                                      })->first);
    impl_->sendToConversation(Impl::Op::prompt, "prompt", std::move(fields), impl_->config.timeouts.promptMs,
                              std::move(done));
}

void BridgeAgentLink::interrupt(Done done)
{
    impl_->sendToConversation(Impl::Op::interrupt, "interrupt", new juce::DynamicObject(),
                              impl_->config.timeouts.interruptMs, std::move(done));
}

void BridgeAgentLink::stop(Done done)
{
    impl_->stop(std::move(done));
}
} // namespace deejai::agent
