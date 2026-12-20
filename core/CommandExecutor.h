#pragma once

#include "Commands.h"

#include <functional>
#include <juce_data_structures/juce_data_structures.h>
#include <optional>
#include <string_view>
#include <vector>

namespace deejai::internal
{
// Returns true if text is valid UTF-8 and contains no NUL bytes (empty is valid).
bool isValidUtf8Text(std::string_view text);
struct ExecutionOutcome
{
    bool ok = false;
    bool changed = false;
    std::vector<Id> affectedIds;
    std::optional<CommandError> error;

    static ExecutionOutcome failure(ErrorCode code, std::string message)
    {
        ExecutionOutcome out;
        out.error = CommandError{code, std::move(message)};
        return out;
    }

    static ExecutionOutcome noOp()
    {
        ExecutionOutcome out;
        out.ok = true;
        out.changed = false;
        return out;
    }

    static ExecutionOutcome mutated(std::vector<Id> ids)
    {
        ExecutionOutcome out;
        out.ok = true;
        out.changed = true;
        out.affectedIds = std::move(ids);
        return out;
    }
};

std::optional<CommandError> validateProjectInit(const ProjectInit &init);

// Validates all model invariants on a full ProjectSnapshot before hydrating a
// CommandBus directly (without replaying commands). Fades may exceed clip length
// because split/trim/tempo changes can leave valid clips in that state.
std::optional<CommandError> validateProjectSnapshot(const ProjectSnapshot &snapshot);

// Validates and applies a command to `root`.
// If validation fails or the command is a no-op, `root`, `undoManager`, and
// `beforeMutate` are never touched.
ExecutionOutcome applyCommand(juce::ValueTree &root, juce::UndoManager *undoManager, const Command &command,
                              const std::function<void()> &beforeMutate = {});

void appendUniqueId(std::vector<Id> &target, const Id &id);
} // namespace deejai::internal
