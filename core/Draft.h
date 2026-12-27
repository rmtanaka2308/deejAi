#pragma once

#include "CommandBus.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

namespace deejai
{
// The project of one request to the AI (ADR 0005): a copy where its commands run under the same rules as in the
// project. Nothing reaches the project, the history of the person or the observers of the app, and the draft keeps no
// reference to the bus it came from, which may be destroyed first.
//
// The same threading contract as CommandBus. A draft has no beginTransaction(): that is for dragging, and
// executeGroup() already makes one step of several commands.
class Draft
{
  public:
    struct CreateResult
    {
        std::unique_ptr<Draft> draft;
        std::optional<CommandError> error;

        explicit operator bool() const noexcept
        {
            return draft != nullptr;
        }
    };

    static CreateResult open(const ProjectSnapshot &origin, std::uint64_t originRevision);

    CommandResult execute(const Command &command);
    CommandResult executeGroup(std::string_view label, const std::vector<Command> &commands);

    // They stop at the origin: the AI never undoes what is in the project.
    bool canUndo() const noexcept;
    bool canRedo() const noexcept;
    CommandResult undo();
    CommandResult redo();

    ProjectSnapshot snapshot() const;
    std::vector<QueueEntry> queue() const;
    const ProjectSnapshot &origin() const noexcept;
    std::uint64_t originRevision() const noexcept;

    // What is left to repeat in the project, in order. Without what was undone, refused or changed nothing.
    std::vector<Command> commands() const;
    // False when the commands left cancel each other out, so applying them would only cost the person an empty undo
    // step.
    bool changed() const;

  private:
    // The commands of one undo step.
    using Step = std::vector<Command>;

    Draft(std::unique_ptr<CommandBus> bus, ProjectSnapshot origin, std::uint64_t originRevision) noexcept;
    CommandResult keep(Step step, std::uint64_t revisionBefore, CommandResult result);

    std::unique_ptr<CommandBus> bus_;
    ProjectSnapshot origin_;
    std::uint64_t originRevision_ = 0;
    // The history of bus_, which does not say what its steps are made of. The next step to undo or redo is the last
    // one.
    std::vector<Step> done_;
    std::vector<Step> undone_;
};
} // namespace deejai
