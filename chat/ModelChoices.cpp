#include "ModelChoices.h"

#include "Agents.h"

#include <algorithm>
#include <iterator>
#include <string_view>

namespace deejai::chat
{
namespace
{
static_assert(int(Effort::Low) == int(agent::Effort::Low) && int(Effort::Medium) == int(agent::Effort::Medium) &&
              int(Effort::High) == int(agent::Effort::High) && int(Effort::VeryHigh) == int(agent::Effort::VeryHigh) &&
              int(Effort::Max) == int(agent::Effort::Max));

const Model *find(const std::vector<Model> &models, const std::string &id)
{
    const auto found = std::ranges::find(models, id, &Model::id);
    return found == models.end() ? nullptr : &*found;
}
const Model *findDefault(const std::vector<Model> &models)
{
    const auto found = std::ranges::find(models, true, &Model::isDefault);
    return found == models.end() ? nullptr : &*found;
}
bool takes(const Model *model, Effort effort)
{
    return model && std::ranges::find(model->efforts, effort) != model->efforts.end();
}
// The key is of the person, and the app never spends its credit.
bool isFree(const std::string &id)
{
    constexpr std::string_view suffix = ":free";
    return id == "openrouter/free" || (id.size() > suffix.size() && id.ends_with(suffix));
}
} // namespace

std::vector<Model> modelsOf(Agent agent, const std::vector<agent::Model> &models)
{
    std::vector<Model> result;
    for (const auto &[id, name, efforts, isDefault, isOld] : models)
    {
        if (agent == Agent::OpenRouter && !isFree(id))
            continue;
        Model model{.id = id, .name = name, .isDefault = isDefault, .isOld = isOld};
        if (agent != Agent::OpenRouter)
            std::ranges::transform(efforts, std::back_inserter(model.efforts),
                                   [](agent::Effort effort) { return static_cast<Effort>(effort); });
        result.push_back(std::move(model));
    }
    return result;
}

AgentStatus withChoice(AgentStatus status, const Preferences::Choice &choice)
{
    status.model = choice.model;
    status.effort = choice.effort;
    const bool isPaid = status.agent == Agent::OpenRouter && choice.model && !isFree(choice.model->id);
    if (status.agent == Agent::OpenRouter)
        status.effort.reset();
    if (status.models.empty() && !isPaid)
        return status;
    const auto *model = choice.model ? find(status.models, choice.model->id) : findDefault(status.models);
    if (choice.model && !model)
        status.modelProblem =
            Problem{"O modelo " + choice.model->name + " não está mais disponível no " + nameOf(status.agent) + ".",
                    "Escolha outro modelo ou volte ao padrão.",
                    "",
                    {Problem::Action::ChooseModel}};
    else if (choice.effort && !takes(model, *choice.effort))
        status.effort.reset();
    return status;
}

agent::ModelChoice requestOf(const AgentStatus &status)
{
    agent::ModelChoice choice;
    if (status.model)
        choice.model = status.model->id;
    if (status.effort)
        choice.effort = static_cast<agent::Effort>(*status.effort);
    return choice;
}

std::variant<Preferences::Choice, CommandError> choose(const AgentStatus &status,
                                                       const std::optional<std::string> &model,
                                                       std::optional<Effort> effort)
{
    const auto *found = model ? find(status.models, *model) : findDefault(status.models);
    if (model && !found)
        return CommandError{ErrorCode::NotFound, "Este modelo não está disponível agora. Escolha outro da lista."};
    if (effort && !takes(found, *effort))
        return CommandError{ErrorCode::InvalidValue, "Este modelo não aceita esse esforço. Escolha outro."};
    Preferences::Choice choice{.effort = effort};
    if (model)
        choice.model = ChosenModel{found->id, found->name};
    return choice;
}
} // namespace deejai::chat
