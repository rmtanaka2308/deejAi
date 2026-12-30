#pragma once

#include <functional>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace deejai::agent
{
enum class AgentKind
{
    Claude,
    Codex,
    // Its key goes to the bridge in the environment that the app opened with, and never in a request.
    OpenRouter,
};

enum class ErrorCode
{
    AgentNotInstalled,
    AgentNotReleased,
    AgentOutdated,
    AgentNotResponding,
    WindowsCmdUnsupported,
    WindowsShellMissing,
    NotLoggedIn,
    AccountFolderMissing,
    AccountBlocked,
    UsageLimitReached,
    OutOfCredit,
    NoConnection,
    ServiceUnavailable,
    ConversationTooLong,
    // The account or the program does not take the chosen model. The conversation goes on with another.
    ModelRefused,
    IsolationRejected,
    IsolationBlocked,
    BridgeCrashed,
    BridgeNotContained,
    BridgeNotOpened,
    BridgeMissing,
    AgentError,
    // A code that this version of the app does not know, from a newer bridge. The texts still tell what happened.
    Unknown,
};

// The texts are for the person, in plain Portuguese.
struct Error
{
    ErrorCode code = ErrorCode::AgentError;
    std::string message;
    std::string hint;
    // When the limit of the plan comes back, in ISO 8601 and UTC. Empty when the agent did not say.
    std::string resetsAt;
    bool operator==(const Error &) const = default;
};

struct AgentStatus
{
    AgentKind agent = AgentKind::Claude;
    bool available = false;
    bool loggedIn = false;
    // Why the agent cannot be used, or why the question had no answer.
    std::optional<Error> error;
    bool operator==(const AgentStatus &) const = default;
};

// From the least to the most.
enum class Effort
{
    Low,
    Medium,
    High,
    VeryHigh,
    Max,
};

struct Model
{
    std::string id, name;
    std::vector<Effort> efforts{};
    bool isDefault = false;
    bool isOld = false;
    bool operator==(const Model &) const = default;
};

// What a request asks for. An empty model is the default of the agent, and no effort is the default of the model.
struct ModelChoice
{
    std::string model{};
    std::optional<Effort> effort{};
    bool operator==(const ModelChoice &) const = default;
};

// Where the agent finds the tools of the app. The token is a secret: it never goes to a log or an error.
struct McpTarget
{
    std::string url;
    std::string token;
};

struct TextDelta
{
    std::string text;
    bool operator==(const TextDelta &) const = default;
};
// `name` is the one the app gave to the tool, whatever the agent calls it. What goes in and out of a tool stays out
// of here, because the app itself ran it.
struct ToolCall
{
    std::string id, name;
    bool operator==(const ToolCall &) const = default;
};
struct ToolResult
{
    std::string id, name;
    bool isError = false;
    bool operator==(const ToolResult &) const = default;
};
// The agent asked for something that is not a tool of the app, and the bridge refused.
struct RequestRefused
{
    std::string what, reason;
    bool operator==(const RequestRefused &) const = default;
};
struct TurnCompleted
{
    std::string text;
    bool interrupted = false;
    bool operator==(const TurnCompleted &) const = default;
};
// The turn ended without an answer.
struct Failed
{
    Error error;
    bool operator==(const Failed &) const = default;
};
// The agent tries again by itself, so nothing failed yet.
struct Retrying
{
    ErrorCode cause = ErrorCode::AgentError;
    std::string message, resetsAt;
    bool operator==(const Retrying &) const = default;
};
struct UsageWarning
{
    std::string message, resetsAt;
    bool operator==(const UsageWarning &) const = default;
};
// Comes once for each conversation that opened, unless start() replaced it.
struct SessionEnded
{
    enum class Reason
    {
        Requested,
        Exited,
        Crashed,
        BridgeLost,
    };
    Reason reason = Reason::Requested;
    bool operator==(const SessionEnded &) const = default;
};
using Event = std::variant<TextDelta, ToolCall, ToolResult, RequestRefused, TurnCompleted, Failed, Retrying,
                           UsageWarning, SessionEnded>;

// One conversation at a time with an agent of the person.
//
// Only for the message thread, where it also calls back. No call waits, and none calls back before it returns. Each
// callback given to a call runs exactly once, unless this object is destroyed first: then nothing runs anymore.
class AgentLink
{
  public:
    // Without an error, it worked.
    using Done = std::function<void(const std::optional<Error> &)>;
    using StatusDone = std::function<void(const AgentStatus &)>;
    using ModelsDone = std::function<void(const std::vector<Model> &)>;
    using EventCallback = std::function<void(const Event &)>;

    virtual ~AgentLink() = default;

    // What the open conversation says, from the success of start() on.
    virtual void onEvent(EventCallback callback) = 0;

    // Whether the agent is installed and connected to the account of the person. Needs no conversation.
    virtual void status(AgentKind kind, StatusDone done) = 0;
    // Same as status(), using the given account folder (CLAUDE_CONFIG_DIR / CODEX_HOME). Empty means the default
    // account, inheriting the app's startup environment.
    virtual void status(AgentKind kind, const std::string & /*configDir*/, StatusDone done)
    {
        status(kind, std::move(done));
    }
    // The models that the agent offers to the account of the person, without asking the AI anything. Empty when it does
    // not say, for whatever reason. Needs no conversation, and holds up no other call.
    virtual void models(AgentKind kind, ModelsDone done) = 0;
    virtual void models(AgentKind kind, const std::string & /*configDir*/, ModelsDone done)
    {
        models(kind, std::move(done));
    }
    // Opens a new conversation in place of the current one, whose events stop here. If another start() still waits,
    // that one fails.
    virtual void start(AgentKind kind, const McpTarget &target, Done done) = 0;
    virtual void start(AgentKind kind, const std::string & /*configDir*/, const McpTarget &target, Done done)
    {
        start(kind, target, std::move(done));
    }
    // `choice` counts for this text only, so each one brings its own. When the agent refuses it, the text is not sent.
    // Done when the agent accepts the text. The answer comes as events. Fails right away without an open conversation.
    virtual void prompt(const std::string &text, const ModelChoice &choice, Done done) = 0;
    // Stops the answer, not the conversation. Never waits for prompt(). Fails right away without an open conversation.
    virtual void interrupt(Done done) = 0;
    // Ends the conversation, also one that is still opening. Without any, there is nothing to do and it works.
    virtual void stop(Done done) = 0;
};
} // namespace deejai::agent
