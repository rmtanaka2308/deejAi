#include "Draft.h"

#include <utility>

// Only the shape, for the acceptance tests to compile.
namespace deejai
{
Draft::Draft(ProjectSnapshot origin, std::uint64_t originRevision)
    : origin_(std::move(origin)), originRevision_(originRevision)
{
}

Draft::CreateResult Draft::open(const ProjectSnapshot &origin, std::uint64_t originRevision)
{
    return {std::unique_ptr<Draft>(new Draft(origin, originRevision)), std::nullopt};
}

CommandResult Draft::execute(const Command &)
{
    return CommandResult::failure(ErrorCode::InternalError, "Draft is not implemented", originRevision_);
}

CommandResult Draft::executeGroup(std::string_view, const std::vector<Command> &)
{
    return CommandResult::failure(ErrorCode::InternalError, "Draft is not implemented", originRevision_);
}

bool Draft::canUndo() const noexcept
{
    return false;
}

bool Draft::canRedo() const noexcept
{
    return false;
}

CommandResult Draft::undo()
{
    return CommandResult::failure(ErrorCode::InternalError, "Draft is not implemented", originRevision_);
}

CommandResult Draft::redo()
{
    return CommandResult::failure(ErrorCode::InternalError, "Draft is not implemented", originRevision_);
}

ProjectSnapshot Draft::snapshot() const
{
    return origin_;
}

const ProjectSnapshot &Draft::origin() const noexcept
{
    return origin_;
}

std::uint64_t Draft::originRevision() const noexcept
{
    return originRevision_;
}

std::vector<Command> Draft::commands() const
{
    return {};
}

bool Draft::changed() const
{
    return true;
}
} // namespace deejai
