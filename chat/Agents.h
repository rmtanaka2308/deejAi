#pragma once

#include "AgentLink.h"
#include "ChatControl.h"

#include <memory>
#include <string>
#include <vector>

namespace deejai::chat
{
agent::AgentKind kindOf(Agent agent);
Agent otherThan(Agent agent);
// The one of the program, as "Claude Code".
std::string nameOf(Agent agent);

// The agent cannot be used until the person does something outside of the app, as connecting the account.
bool needsPerson(agent::ErrorCode code);
// Why the agent did not finish a request, with what solves it.
Problem failureOf(const agent::Error &error, bool otherIsReady);

// Whether each agent is installed and connected, as far as the app knows. Message thread only.
class Agents
{
  public:
    // Asks again about all of them, and then for the models of the ones that are ready. Answers to an earlier check do
    // not count any more.
    void check(agent::AgentLink &link);
    // A request found out that the agent cannot be used. It lasts until the next check().
    void lost(Agent agent, const agent::Error &error);

    // Always in the same order.
    const std::vector<AgentStatus> &all() const;
    const AgentStatus &of(Agent agent) const;
    bool isChecking() const;

  private:
    // Identifies the last check. An answer that finds it gone came late.
    struct Check
    {
    };
    AgentStatus &find(Agent agent);

    std::vector<AgentStatus> agents_{{Agent::Claude}, {Agent::Codex}};
    std::shared_ptr<Check> check_;
};
} // namespace deejai::chat
