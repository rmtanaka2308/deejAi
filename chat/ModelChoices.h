#pragma once

#include "AgentLink.h"
#include "Chat.h"

#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace deejai::chat
{
// Of OpenRouter, only the free ones and without effort, whatever the bridge says.
std::vector<Model> modelsOf(Agent agent, const std::vector<agent::Model> &models);

// The status with what the person chose for the agent, checked against its models. Without a list nobody knows better,
// so the choice counts as it is. An effort that the model does not take goes back to the default.
AgentStatus withChoice(AgentStatus status, const Preferences::Choice &choice);

// What a request asks of the agent. `status` is from withChoice().
agent::ModelChoice requestOf(const AgentStatus &status);

// What to keep when the person chooses these, or why the agent does not offer them.
std::variant<Preferences::Choice, CommandError> choose(const AgentStatus &status,
                                                       const std::optional<std::string> &model,
                                                       std::optional<Effort> effort);
} // namespace deejai::chat
