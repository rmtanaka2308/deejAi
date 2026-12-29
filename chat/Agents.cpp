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

// Nothing for a code that this version does not know: the page shows the texts without choosing a cause.
std::optional<Problem::Code> causeOf(Code code)
{
    switch (code)
    {
    case Code::AgentNotInstalled:
        return Problem::Code::AgentNotInstalled;
    case Code::AgentNotReleased:
        return Problem::Code::AgentNotReleased;
    case Code::AgentOutdated:
        return Problem::Code::AgentOutdated;
    case Code::AgentNotResponding:
        return Problem::Code::AgentNotResponding;
    case Code::WindowsCmdUnsupported:
        return Problem::Code::WindowsCmdUnsupported;
    case Code::WindowsShellMissing:
        return Problem::Code::WindowsShellMissing;
    case Code::NotLoggedIn:
        return Problem::Code::NotLoggedIn;
    case Code::AccountFolderMissing:
        break;
    case Code::AccountBlocked:
        return Problem::Code::AccountBlocked;
    case Code::UsageLimitReached:
        return Problem::Code::UsageLimitReached;
    case Code::OutOfCredit:
        return Problem::Code::OutOfCredit;
    case Code::NoConnection:
        return Problem::Code::NoConnection;
    case Code::ServiceUnavailable:
        return Problem::Code::ServiceUnavailable;
    case Code::ConversationTooLong:
        return Problem::Code::ConversationTooLong;
    case Code::IsolationRejected:
        return Problem::Code::IsolationRejected;
    case Code::IsolationBlocked:
        return Problem::Code::IsolationBlocked;
    case Code::BridgeCrashed:
        return Problem::Code::BridgeCrashed;
    case Code::BridgeNotContained:
        return Problem::Code::BridgeNotContained;
    case Code::BridgeNotOpened:
        return Problem::Code::BridgeNotOpened;
    case Code::BridgeMissing:
        return Problem::Code::BridgeMissing;
    case Code::ModelRefused:
        return Problem::Code::ModelRefused;
    case Code::AgentError:
        return Problem::Code::AgentError;
    case Code::Unknown:
        break;
    }
    return {};
}

Problem problemOf(const agent::Error &error, std::vector<Action> actions)
{
    return {error.message, error.hint, error.resetsAt, std::move(actions), causeOf(error.code)};
}

std::optional<Problem> problemOf(Agent agent, const agent::AgentStatus &status)
{
    if (status.error)
        return problemOf(*status.error, {Action::CheckAgents});
    if (!status.available)
        return Problem{"O " + nameOf(agent) + " não está instalado neste computador.",
                       "Instale e verifique de novo.",
                       "",
                       {Action::CheckAgents},
                       Problem::Code::AgentNotInstalled};
    if (!status.loggedIn)
        return Problem{"O " + nameOf(agent) + " não está conectado à sua conta.",
                       "Entre na sua conta e verifique de novo.",
                       "",
                       {Action::CheckAgents},
                       Problem::Code::NotLoggedIn};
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
