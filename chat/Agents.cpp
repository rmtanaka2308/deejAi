#include "Agents.h"

#include "Accounts.h"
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
        return Problem::Code::AccountFolderMissing;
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
    // It has no program to install and no login, only the key.
    if (agent == Agent::OpenRouter && !status.available)
        return Problem{"O OpenRouter não está disponível agora.",
                       "Espere um pouco e verifique de novo.",
                       "",
                       {Action::CheckAgents},
                       Problem::Code::AgentError};
    if (agent == Agent::OpenRouter && !status.loggedIn)
        return Problem{"Falta a chave do OpenRouter neste computador.",
                       "Guarde a sua chave na variável de ambiente OPENROUTER_API_KEY e abra o deejAi de novo.",
                       "",
                       {Action::CheckAgents},
                       Problem::Code::NotLoggedIn};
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
    switch (agent)
    {
    case Agent::Claude:
        return agent::AgentKind::Claude;
    case Agent::Codex:
        return agent::AgentKind::Codex;
    case Agent::OpenRouter:
        return agent::AgentKind::OpenRouter;
    }
    return agent::AgentKind::Claude;
}
std::string nameOf(Agent agent)
{
    switch (agent)
    {
    case Agent::Claude:
        return "Claude Code";
    case Agent::Codex:
        return "Codex";
    case Agent::OpenRouter:
        return "OpenRouter";
    }
    return {};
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
    for (const auto agent : kAgents)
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
                                find(agent).models = modelsOf(agent, models);
                        });
                    });
}

void Agents::checkAll(agent::AgentLink &link, const std::vector<Account> &accounts)
{
    for (const auto &account : accounts)
        checkAccount(link, account);
}

void Agents::checkAccount(agent::AgentLink &link, const Account &account)
{
    auto token = std::make_shared<Check>();
    accountChecks_[account.id] = token;
    auto existingModels =
        accountStatuses_.contains(account.id) ? std::move(accountStatuses_[account.id].models) : std::vector<Model>{};
    accountStatuses_[account.id] = {.agent = account.agent, .models = std::move(existingModels)};

    link.status(kindOf(account.agent), account.folder,
                [this, &link, id = account.id, agent = account.agent, folder = account.folder,
                 asked = std::weak_ptr(token)](const agent::AgentStatus &answer) {
                    if (asked.expired())
                        return;
                    auto problem = problemOf(agent, answer);
                    const bool ready = !problem;
                    auto &status = accountStatuses_[id];
                    status.agent = agent;
                    status.ready = ready;
                    status.problem = std::move(problem);
                    if (!ready)
                    {
                        status.models.clear();
                        return;
                    }
                    link.models(kindOf(agent), folder,
                                [this, id, agent, asked](const std::vector<agent::Model> &models) {
                                    if (!asked.expired() && accountStatuses_.contains(id))
                                        accountStatuses_[id].models = modelsOf(agent, models);
                                });
                });
}

void Agents::removeAccount(const Id &id)
{
    accountChecks_.erase(id);
    accountStatuses_.erase(id);
    quotas_.erase(id);
}

void Agents::lost(Agent agent, const agent::Error &error)
{
    find(agent) = {agent, false, problemOf(error, {Action::CheckAgents})};
}

void Agents::lostAccount(const Id &id, Agent agent, const agent::Error &error)
{
    accountChecks_.erase(id);
    accountStatuses_[id] = {agent, false, problemOf(error, {Action::CheckAgents})};
}

void Agents::markQuota(const Id &id, const std::string &resetsAt)
{
    quotas_[id] = {.exhausted = true, .resetsAt = resetsAt};
}

void Agents::clearQuota(const Id &id)
{
    quotas_.erase(id);
}

void Agents::expireQuotas(std::chrono::system_clock::time_point now)
{
    for (auto it = quotas_.begin(); it != quotas_.end();)
    {
        if (!it->second.resetsAt.empty())
        {
            const auto resets = parseIsoUtc(it->second.resetsAt);
            if (resets && now >= *resets)
            {
                it = quotas_.erase(it);
                continue;
            }
        }
        ++it;
    }
}

bool Agents::isQuotaExhausted(const Id &id) const
{
    const auto found = quotas_.find(id);
    return found != quotas_.end() && found->second.exhausted;
}

std::string Agents::quotaResetsAt(const Id &id) const
{
    const auto found = quotas_.find(id);
    return found != quotas_.end() ? found->second.resetsAt : std::string{};
}

AgentStatus Agents::statusOfAccount(const Id &id, Agent agent) const
{
    if (const auto found = accountStatuses_.find(id); found != accountStatuses_.end())
        return found->second;
    return of(agent);
}

void Agents::syncLegacy(const std::optional<Id> &activeId, const std::optional<Id> &lastClaude,
                        const std::optional<Id> &lastCodex, const std::vector<Account> &accounts)
{
    const auto pickFor = [&](Agent agent, const std::optional<Id> &last) -> std::optional<Id> {
        if (activeId)
        {
            if (const auto it = std::ranges::find(accounts, *activeId, &Account::id);
                it != accounts.end() && it->agent == agent)
                return it->id;
        }
        if (last)
        {
            if (const auto it = std::ranges::find(accounts, *last, &Account::id);
                it != accounts.end() && it->agent == agent)
                return it->id;
        }
        return defaultAccountId(agent);
    };
    for (const auto agent : kAgents)
    {
        const auto id = pickFor(agent, agent == Agent::Claude  ? lastClaude
                                       : agent == Agent::Codex ? lastCodex
                                                               : std::nullopt);
        if (id)
            if (const auto found = accountStatuses_.find(*id); found != accountStatuses_.end())
                find(agent) = found->second;
    }
}

AccountState Agents::accountStateOf(const AgentStatus &status)
{
    if (!status.ready && !status.problem)
        return AccountState::Checking;
    if (status.ready)
        return AccountState::Connected;
    if (!status.problem || !status.problem->code)
        return AccountState::Error;
    switch (*status.problem->code)
    {
    case Problem::Code::AccountFolderMissing:
        return AccountState::FolderMissing;
    case Problem::Code::NotLoggedIn:
        return AccountState::NotLoggedIn;
    case Problem::Code::AgentNotInstalled:
    case Problem::Code::AgentOutdated:
    case Problem::Code::AgentNotReleased:
    case Problem::Code::WindowsCmdUnsupported:
    case Problem::Code::WindowsShellMissing:
        return AccountState::AgentMissing;
    default:
        return AccountState::Error;
    }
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
    if (std::ranges::any_of(agents_, [](const AgentStatus &status) { return !status.ready && !status.problem; }))
        return true;
    return std::ranges::any_of(accountStatuses_,
                               [](const auto &pair) { return !pair.second.ready && !pair.second.problem; });
}
} // namespace deejai::chat
