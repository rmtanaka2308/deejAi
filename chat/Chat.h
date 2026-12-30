#pragma once

#include "Accounts.h"
#include "AiRequest.h"
#include "ChatControl.h"
#include "CommandBus.h"
#include "Transport.h"

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace deejai::chat
{
// What the chat keeps for the next time that the app opens. Whoever has the settings of the app reads and writes it.
struct Preferences
{
    // Absent until the person chooses.
    std::optional<Agent> agent{};
    bool askFirst = false;
    // Of each agent, so that going back to one brings its own.
    struct Choice
    {
        // Absent for the default, as in AgentStatus.
        std::optional<ChosenModel> model{};
        std::optional<Effort> effort{};
        bool operator==(const Choice &) const = default;
    };
    Choice claude{}, codex{}, openRouter{};
    // Configured accounts (including built-in defaults). Empty means defaults only.
    std::vector<Account> accounts{};
    // The single active account across the app. Absent until chosen.
    std::optional<Id> activeAccountId{};
    // Per-account model/effort choices, keyed by account UUID.
    std::map<Id, Choice> accountChoices{};
    // Last-used account per program, used by legacy chooseAgent().
    std::optional<Id> lastClaudeAccountId{};
    std::optional<Id> lastCodexAccountId{};
    bool operator==(const Preferences &) const = default;
};

// The conversation with the AI (RF-12, ADR 0012): what became of each request, the proposals with their deadlines, the
// conflicts and the way back. The request itself is of AiRequest.
//
// The conversation with the agent opens with the first request and again after it ended, never by itself, so that an
// agent that always crashes does not open forever.
//
// Message thread only.
class Chat final : public Control
{
  public:
    // It must never go back, as the one of the system does.
    using Clock = std::function<std::chrono::steady_clock::time_point()>;
    using WallClock = std::function<std::chrono::system_clock::time_point()>;

    // Gets all the preferences each time that the person changes one.
    using SavePreferences = std::function<void(const Preferences &)>;

    Chat(Clock clock, Preferences preferences, SavePreferences save, WallClock wallClock = {},
         std::optional<DefaultFolders> defaultFolders = std::nullopt);
    ~Chat() override;

    // The open project. All of it must stay alive until detach(). `tools` is where the agent finds the tools of this
    // project, and no other project has the same. The first time, it also checks the agents.
    void attach(AiRequest::Services services, CommandBus &bus, const Transport &transport, agent::McpTarget tools);
    // Instead of attach(), when the agent cannot reach the tools of the project. `why` is ready to show, and stays in
    // state() until the next attach() or detach().
    void couldNotOpen(std::string why);
    // Call it before the project is replaced or closed. What did not enter it fails, and nothing of it can be undone or
    // applied from here any more. What was said stays, but the agent forgets it, because its conversation ends.
    void detach();
    // For AgentLink::onEvent.
    void agentSaid(const agent::Event &event);
    // Call it about ten times per second. It also updates the AiRequest.
    void tick();

    State state() const override;
    std::optional<CommandError> chooseAgent(Agent agent) override;
    std::optional<CommandError> addAccount(Agent agent, const std::string &name, const std::string &color,
                                           const std::string &folder, bool enabled = true) override;
    std::optional<CommandError> updateAccount(const Id &id, const AccountUpdate &update) override;
    std::optional<CommandError> removeAccount(const Id &id) override;
    std::optional<CommandError> chooseAccount(const Id &id, bool resumeAutoMode = false) override;
    std::optional<CommandError> chooseModel(Agent agent, const std::optional<std::string> &model,
                                            std::optional<Effort> effort) override;
    void checkAgents() override;
    void setAskFirst(bool on) override;
    std::optional<CommandError> setAutoMode(bool on) override;
    std::optional<CommandError> send(const std::vector<Piece> &request) override;
    std::optional<CommandError> sendAgain(const Id &turn) override;
    std::optional<CommandError> applyRest(const Id &turn) override;
    std::optional<CommandError> stop(const Id &turn) override;
    std::optional<CommandError> accept(const Id &proposal) override;
    std::optional<CommandError> decline(const Id &turn) override;
    std::optional<CommandError> undo(const Id &turn) override;
    void newConversation() override;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace deejai::chat
