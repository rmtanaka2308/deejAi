#include "Agents.h"

#include "ModelChoices.h"

#include <algorithm>
#include <optional>
#include <utility>

namespace deejai::chat
{
namespace
{
using Action = Problem::Action;
using Code = agent::ErrorCode;

Problem problemOf(const agent::Error &error, std::vector<Action> actions)
{
    return {error.message, error.hint, error.resetsAt, std::move(actions)};
}

std::optional<Problem> problemOf(Agent agent, const agent::AgentStatus &status)
{
    if (status.error)
        return problemOf(*status.error, {Action::CheckAgents});
    if (!status.available)
        return Problem{"O " + nameOf(agent) + " não está instalado neste computador.",
                       "Instale e verifique de novo.",
                       "",
                       {Action::CheckAgents}};
    if (!status.loggedIn)
        return Problem{"O " + nameOf(agent) + " não está conectado à sua conta.",
                       "Entre na sua conta e verifique de novo.",
                       "",
                       {Action::CheckAgents}};
    return {};
}
} // namespace

agent::AgentKind kindOf(Agent agent)
{
    return agent == Agent::Claude ? agent::AgentKind::Claude : agent::AgentKind::Codex;
}
Agent otherThan(Agent agent)
{
    return agent == Agent::Claude ? Agent::Codex : Agent::Claude;
}
std::string nameOf(Agent agent)
{
    return agent == Agent::Claude ? "Claude Code" : "Codex";
}

bool needsPerson(Code code)
{
    switch (code)
    {
    case Code::AgentNotInstalled:
    case Code::AgentNotReleased:
    case Code::AgentOutdated:
    case Code::WindowsCmdUnsupported:
    case Code::WindowsShellMissing:
    case Code::NotLoggedIn:
    case Code::AccountBlocked:
        return true;
    default:
        return false;
    }
}

Problem failureOf(const agent::Error &error, bool otherIsReady)
{
    // Another model may work, and so may the same one later.
    if (error.code == Code::ModelRefused)
        return problemOf(error, {Action::ChooseModel, Action::SendAgain});
    std::vector<Action> actions;
    if (needsPerson(error.code))
        actions.push_back(Action::CheckAgents);
    else if (error.code == Code::ConversationTooLong)
        actions.push_back(Action::NewConversation);
    const bool isOutOfUse = error.code == Code::UsageLimitReached || error.code == Code::OutOfCredit;
    if (otherIsReady && (isOutOfUse || needsPerson(error.code)))
        actions.push_back(Action::SwitchAgent);
    // Sending again is the way out when there is no better one.
    if (actions.empty())
        actions.push_back(Action::SendAgain);
    return problemOf(error, std::move(actions));
}

void Agents::check(agent::AgentLink &link)
{
    check_ = std::make_shared<Check>();
    for (auto &status : agents_)
        // The models stay until the next list, so that a check alone hides no choice.
        status = {.agent = status.agent, .models = std::move(status.models)};
    for (const auto agent : {Agent::Claude, Agent::Codex})
        link.status(kindOf(agent),
                    [this, &link, agent, asked = std::weak_ptr(check_)](const agent::AgentStatus &answer) {
                        if (asked.expired())
                            return;
                        auto problem = problemOf(agent, answer);
                        const bool ready = !problem;
                        auto &status = find(agent);
                        status.ready = ready;
                        status.problem = std::move(problem);
                        if (!ready)
                        {
                            status.models.clear();
                            return;
                        }
                        // Nobody waits for this one: the requests already go.
                        link.models(kindOf(agent), [this, agent, asked](const std::vector<agent::Model> &models) {
                            if (!asked.expired())
                                find(agent).models = modelsOf(models);
                        });
                    });
}

void Agents::lost(Agent agent, const agent::Error &error)
{
    find(agent) = {agent, false, problemOf(error, {Action::CheckAgents})};
}

const std::vector<AgentStatus> &Agents::all() const
{
    return agents_;
}
const AgentStatus &Agents::of(Agent agent) const
{
    return *std::ranges::find(agents_, agent, &AgentStatus::agent);
}
AgentStatus &Agents::find(Agent agent)
{
    return *std::ranges::find(agents_, agent, &AgentStatus::agent);
}
bool Agents::isChecking() const
{
    return std::ranges::any_of(agents_, [](const AgentStatus &status) { return !status.ready && !status.problem; });
}
} // namespace deejai::chat
