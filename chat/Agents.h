#pragma once

#include "AgentLink.h"
#include "ChatControl.h"

#include <array>
#include <chrono>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace deejai::chat
{
// In the order to show.
inline constexpr std::array kAgents{Agent::Claude, Agent::Codex, Agent::OpenRouter};

agent::AgentKind kindOf(Agent agent);
// The one of the program, as "Claude Code".
std::string nameOf(Agent agent);

// The agent cannot be used until the person does something outside of the app, as connecting the account.
bool needsPerson(agent::ErrorCode code);
// Why the agent did not finish a request, with what solves it.
Problem failureOf(const agent::Error &error, bool otherIsReady);

// Whether each agent and account is installed and connected, as far as the app knows. Message thread only.
class Agents
{
  public:
    // Asks again about all of them, and then for the models of the ones that are ready. Answers to an earlier check do
    // not count any more.
    void check(agent::AgentLink &link);
    void checkAll(agent::AgentLink &link, const std::vector<Account> &accounts);
    void checkAccount(agent::AgentLink &link, const Account &account);
    void removeAccount(const Id &id);
    // A request found out that the agent or account cannot be used. It lasts until the next check().
    void lost(Agent agent, const agent::Error &error);
    void lostAccount(const Id &id, Agent agent, const agent::Error &error);

    // Per-account quota state (in-memory only, never persisted to disk).
    void markQuota(const Id &id, const std::string &resetsAt);
    void clearQuota(const Id &id);
    void expireQuotas(std::chrono::system_clock::time_point now);
    bool isQuotaExhausted(const Id &id) const;
    std::string quotaResetsAt(const Id &id) const;

    // Status of one account id. Falls back to the legacy per-program status if not checked separately.
    AgentStatus statusOfAccount(const Id &id, Agent agent) const;
    void syncLegacy(const std::optional<Id> &activeId, const std::optional<Id> &lastClaude,
                    const std::optional<Id> &lastCodex, const std::vector<Account> &accounts);

    static AccountState accountStateOf(const AgentStatus &status);

    // Always in the same order.
    const std::vector<AgentStatus> &all() const;
    const AgentStatus &of(Agent agent) const;
    bool isChecking() const;

  private:
    // Identifies the last check. An answer that finds it gone came late.
    struct Check
    {
    };
    struct Quota
    {
        bool exhausted = false;
        std::string resetsAt{};
    };
    AgentStatus &find(Agent agent);

    std::vector<AgentStatus> agents_{{Agent::Claude}, {Agent::Codex}, {Agent::OpenRouter}};
    std::shared_ptr<Check> check_;
    std::map<Id, AgentStatus> accountStatuses_{};
    std::map<Id, std::shared_ptr<Check>> accountChecks_{};
    std::map<Id, Quota> quotas_{};
};
} // namespace deejai::chat
