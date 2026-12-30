#pragma once
#include "Commands.h"
#include "ProjectModel.h"
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace deejai::chat
{
// What the chat with the AI shows, ready to draw (RF-09, RF-11, RF-12, RF-29). It is ChatStatus in the contract. Every
// text is for the person, in plain Portuguese, except what the person and the AI wrote. A `resetsAt` is in ISO 8601 and
// UTC, exactly as the bridge of the agents told it, and empty when the agent did not say.

enum class Agent
{
    Claude,
    Codex,
    // Only its free models, with the key of the person in OPENROUTER_API_KEY. The bridge reads the key, and nothing
    // here does.
    OpenRouter,
};

// Deterministic UUIDs for the built-in default accounts (Rule 5: UUID, never index).
inline constexpr const char *kDefaultClaudeAccountId = "00000000-0000-4000-8000-000000000001";
inline constexpr const char *kDefaultCodexAccountId = "00000000-0000-4000-8000-000000000002";
inline constexpr const char *kDefaultOpenRouterAccountId = "00000000-0000-4000-8000-000000000003";
inline constexpr const char *kDefaultClaudeAccountColor = "#d97757";
inline constexpr const char *kDefaultCodexAccountColor = "#10a37f";
inline constexpr const char *kDefaultOpenRouterAccountColor = "#6467f2";

enum class AccountState
{
    Checking,
    Connected,
    NotLoggedIn,
    AgentMissing,
    FolderMissing,
    Error,
};

struct Account
{
    Id id;
    Agent agent = Agent::Claude;
    std::string name;
    // Lowercase #rrggbb hex string.
    std::string color;
    // Empty for the built-in default accounts (inherits CLAUDE_CONFIG_DIR / CODEX_HOME from startup), and always for
    // OpenRouter, which has no folder.
    // Never saved in the project file, never sent to the AI, never logged.
    std::string folder;
    bool enabled = true;
    bool isDefault = false;
    bool operator==(const Account &) const = default;
};

// What went wrong and what the person can do about it.
struct Problem
{
    enum class Action
    {
        // Sends the same request again, on the project as it is now.
        SendAgain,
        // Puts in the project what can still change, without asking the AI.
        ApplyRest,
        CheckAgents,
        SwitchAgent,
        // Opens the choice of model, which has the default too.
        ChooseModel,
        NewConversation,
    };
    // What caused a problem with an agent or the bridge, from bridge/errors.ts.
    enum class Code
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
        IsolationRejected,
        IsolationBlocked,
        BridgeCrashed,
        BridgeNotContained,
        BridgeNotOpened,
        BridgeMissing,
        ModelRefused,
        AgentError,
    };
    std::string text;
    std::string hint;
    // When the limit of the plan comes back.
    std::string resetsAt;
    std::vector<Action> actions;
    // Absent for conflicts and other problems of the project, and for a cause that this version does not know.
    std::optional<Code> code{};
    bool operator==(const Problem &) const = default;
};

// Operating system of this computer, so the setup guide shows the right commands and Terminal shortcut.
enum class System
{
    Windows,
    Linux,
};

// Nothing failed yet.
struct Warning
{
    std::string text;
    std::string resetsAt;
    bool operator==(const Warning &) const = default;
};

// How much the AI thinks before it answers, from the least to the most.
enum class Effort
{
    Low,
    Medium,
    High,
    VeryHigh,
    Max,
};

// One that an agent offers to the account of the person. The name comes from the agent.
struct Model
{
    std::string id, name;
    // From the least to the most. Empty when it has no levels.
    std::vector<Effort> efforts{};
    // The agent uses it when the person chooses none. At most one has it.
    bool isDefault = false;
    // A newer one took its place.
    bool isOld = false;
    bool operator==(const Model &) const = default;
};

// The name is kept too, because the list may be missing.
struct ChosenModel
{
    std::string id, name;
    bool operator==(const ChosenModel &) const = default;
};

struct AgentStatus
{
    Agent agent = Agent::Claude;
    // Installed and connected to the account of the person. Without it and without a problem, it is being checked.
    bool ready = false;
    std::optional<Problem> problem{};
    // Empty while the app does not know them, and then there is only the default to choose.
    std::vector<Model> models{};
    // Of the next request. Absent for the default of the agent, and of the model.
    std::optional<ChosenModel> model{};
    std::optional<Effort> effort{};
    // Why `model` can no longer be used. It blocks the requests to this agent until the person chooses again.
    std::optional<Problem> modelProblem{};
    bool operator==(const AgentStatus &) const = default;
};

struct AccountStatus
{
    Id id;
    Agent agent = Agent::Claude;
    std::string name;
    std::string color;
    std::string folder;
    bool enabled = true;
    bool isDefault = false;
    AccountState state = AccountState::Checking;
    std::optional<Problem> problem{};
    std::vector<Model> models{};
    std::optional<ChosenModel> model{};
    std::optional<Effort> effort{};
    std::optional<Problem> modelProblem{};
    // In-memory only (never persisted to disk): set when this account hit a plan limit or ran out of credit.
    bool quotaExhausted = false;
    std::string quotaResetsAt{};
    bool operator==(const AccountStatus &) const = default;
};

// What the person wrote, cut where something is mentioned. The ids are of places in the queue, as in room::Song, and
// they are what counts. The name is only what the person saw when writing.
struct Words
{
    std::string text;
    bool operator==(const Words &) const = default;
};
struct SongMention
{
    Id id;
    std::string name;
    bool operator==(const SongMention &) const = default;
};
// The change from one song to the one right after it.
struct TransitionMention
{
    Id from, to;
    std::string name;
    bool operator==(const TransitionMention &) const = default;
};
using Piece = std::variant<Words, SongMention, TransitionMention>;

// One line of what a request changes, as "Pulso", "3º lugar" and "2º lugar". Without before and after, `what` says it
// all.
struct Change
{
    std::string what, before, after;
    bool operator==(const Change &) const = default;
};

// A song that a request would move or take out, but that already started or is about to. The id is of its place in the
// queue, because two songs can have the same name.
struct StartedSong
{
    Id id;
    std::string name;
    bool operator==(const StartedSong &) const = default;
};

// A request and all that came out of it.
struct Turn
{
    enum class State
    {
        // From the moment it is sent, also while the agent tries again by itself and while the result waits to enter.
        Working,
        // Waits for the person to accept or decline. It also happens without `askFirst`, when `question` says why.
        Proposed,
        // It ended well, maybe only with an answer.
        Done,
        // It entered the project, and then the person undid it.
        Undone,
        Stopped,
        Declined,
        // Nobody answered the proposal in time. Nothing entered.
        Expired,
        // It did not enter, because the person changed the same things or a song already started. It can be sent again
        // or declined, and it blocks nothing: another request declines it.
        Conflict,
        // Nothing entered. Also when the project was replaced in the middle.
        Failed,
    };
    Id id;
    std::vector<Piece> request;
    // Started by automatic mode rather than written by the person.
    bool automatic = false;
    State state = State::Working;
    // What the AI wrote so far. Text only, never HTML.
    std::string answer;
    // What it is doing now, as "Conferindo a fila". Only while it works.
    std::string activity;
    // The agent is trying again by itself, for as long as it takes. Only while it works.
    std::optional<Warning> retrying{};
    // Of this version of the proposal. An answer to an older one is refused. Only while it waits for the person.
    Id proposal;
    // Whole seconds left to answer, rounded up, so the last one is 1. Whoever implements the chat counts them. Only
    // while Proposed.
    std::optional<int> timeLeft{};
    // The music moved on while the proposal waited, so the page can say so. Only when Expired.
    bool movedOn = false;
    // As "A troca já começou. Quer alongar a próxima, de Lume para Brisa?".
    std::string question;
    // What it would change, while Proposed and Conflict. What it changed, when Done and Undone. In the other states,
    // what stayed in spite of them.
    std::vector<Change> changes;
    // Why it did not enter, in the order to show. Only in Conflict, and empty when the cause was another.
    std::vector<StartedSong> started;
    // When the person hears it, as "Você vai ouvir na próxima troca.".
    std::string heard;
    // Why undo() is refused now. It only matters when Done with changes.
    std::optional<std::string> undoBlocked{};
    // Always there in Conflict and Failed.
    std::optional<Problem> problem{};
    bool operator==(const Turn &) const = default;
};

// Automatic DJ mode (RF-10, RF-31, RF-39, RF-40): the connected AI watches the queue and adjusts order, transitions
// and neighbor mashups on its own, using the person's quota.
struct AutoMode
{
    struct Mashup
    {
        enum class Status
        {
            Queued,
            Preparing,
            Ready,
            Failed,
            Cancelled,
            Skipped
        };
        Id voiceId, baseId;
        std::string voice, base;
        Status status = Status::Queued;
        bool operator==(const Mashup &) const = default;
    };
    bool on = false;
    // Why it is temporarily waiting (e.g. round cap) while staying on.
    std::optional<std::string> waiting{};
    // Why it could not turn on or stopped by itself (no AI connected, quota limit, error).
    std::optional<Problem> problem{};
    std::vector<Mashup> mashups{};
    bool operator==(const AutoMode &) const = default;
};

struct State
{
    // In the order to show, always the same.
    std::vector<AgentStatus> agents;
    // The one that gets the requests. Absent until the person chooses.
    std::optional<Agent> agent{};
    // Each request waits for the person before it changes the project.
    bool askFirst = false;
    AutoMode autoMode{};
    // Why send() is refused now. Absent when it can happen.
    std::optional<std::string> blocked{};
    // The limit of the plan is close to its end.
    std::optional<Warning> warning{};
    // The conversation, from the first to the last. It lives as long as the app is open.
    std::vector<Turn> turns;
    // Why the chat did not open for this project. Then nothing else here matters, and nothing can be asked of it.
    std::optional<std::string> failed{};
    // Operating system of this computer, for the setup guide. Absent when the host did not say.
    std::optional<System> system{};
    // All configured accounts in display order (defaults included).
    std::vector<AccountStatus> accounts{};
    // The single active account across the app. Absent until the person chooses.
    std::optional<Id> activeAccountId{};
    bool operator==(const State &) const = default;
};

// What the page can ask of the chat. An error means that nothing happened, and its message is ready to show. The sound
// never waits for any of it. Message thread only.
//
// The page cannot see these, so whoever implements it makes sure that:
// - the chosen agent, the model and the effort of each one and `askFirst` are still there the next time that the app
// opens, and the conversation is not;
// - undoing or doing again from the top of the screen also takes the request from Done to Undone and back.
class Control
{
  public:
    virtual ~Control() = default;
    virtual State state() const = 0;

    // Starts a new conversation, because an agent does not know what was said to the other.
    virtual std::optional<CommandError> chooseAgent(Agent agent) = 0;

    struct AccountUpdate
    {
        std::optional<std::string> name{};
        std::optional<std::string> color{};
        std::optional<std::string> folder{};
        std::optional<bool> enabled{};
    };
    virtual std::optional<CommandError> addAccount(Agent agent, const std::string &name, const std::string &color,
                                                   const std::string &folder, bool enabled = true)
    {
        (void)agent;
        (void)name;
        (void)color;
        (void)folder;
        (void)enabled;
        return CommandError{ErrorCode::InvalidValue, "Esta ação não está disponível."};
    }
    virtual std::optional<CommandError> updateAccount(const Id &id, const AccountUpdate &update)
    {
        (void)id;
        (void)update;
        return CommandError{ErrorCode::InvalidValue, "Esta ação não está disponível."};
    }
    virtual std::optional<CommandError> removeAccount(const Id &id)
    {
        (void)id;
        return CommandError{ErrorCode::InvalidValue, "Esta ação não está disponível."};
    }
    virtual std::optional<CommandError> chooseAccount(const Id &id, bool resumeAutoMode = false)
    {
        (void)id;
        (void)resumeAutoMode;
        return CommandError{ErrorCode::InvalidValue, "Esta ação não está disponível."};
    }
    // Counts from the next request on, and never for the one in progress. The conversation goes on, unless the agent is
    // another one, and then it is also a chooseAgent(). What is absent goes back to the default. Fails when the agent
    // does not offer it.
    virtual std::optional<CommandError> chooseModel(Agent agent, const std::optional<std::string> &model,
                                                    std::optional<Effort> effort) = 0;
    // Looks again whether the agents are installed and connected, and which models they offer.
    virtual void checkAgents() = 0;
    // Counts from the next request on.
    virtual void setAskFirst(bool on) = 0;
    // Turns automatic DJ mode on or off. Starts off.
    virtual std::optional<CommandError> setAutoMode(bool on) = 0;

    // One request at a time. One in Conflict does not count: it becomes Declined.
    virtual std::optional<CommandError> send(const std::vector<Piece> &request) = 0;
    // After Conflict or Failed.
    virtual std::optional<CommandError> sendAgain(const Id &turn) = 0;
    // After a Conflict that offers ApplyRest. It never calls the AI, enters as one step, and can end in Conflict again.
    virtual std::optional<CommandError> applyRest(const Id &turn) = 0;
    // Drops what did not enter the project yet.
    virtual std::optional<CommandError> stop(const Id &turn) = 0;
    virtual std::optional<CommandError> accept(const Id &proposal) = 0;
    virtual std::optional<CommandError> decline(const Id &turn) = 0;
    // Takes back all the edits of the request at once. Only while they are the last step of the project: after any
    // other edit it is refused, and `undoBlocked` says why.
    virtual std::optional<CommandError> undo(const Id &turn) = 0;
    // Stops what is going on and forgets the conversation. The project stays as it is.
    virtual void newConversation() = 0;
};
} // namespace deejai::chat
