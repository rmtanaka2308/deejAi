#include "Draft.h"

#include <algorithm>
#include <utility>

namespace deejai
{
Draft::Draft(std::unique_ptr<CommandBus> bus, ProjectSnapshot origin, std::uint64_t originRevision) noexcept
    : bus_(std::move(bus)), origin_(std::move(origin)), originRevision_(originRevision)
{
}

Draft::CreateResult Draft::open(const ProjectSnapshot &origin, std::uint64_t originRevision)
{
    auto created = CommandBus::fromSnapshot(origin, originRevision);
    if (!created)
        return {nullptr, std::move(created.error)};
    return {std::unique_ptr<Draft>(new Draft(std::move(created.bus), origin, originRevision)), std::nullopt};
}

CommandResult Draft::execute(const Command &command)
{
    const auto before = bus_->revision();
    return keep({command}, before, bus_->execute(command));
}

CommandResult Draft::executeGroup(std::string_view label, const std::vector<Command> &commands)
{
    const auto before = bus_->revision();
    return keep(commands, before, bus_->executeGroup(label, commands));
}

CommandResult Draft::keep(Step step, std::uint64_t revisionBefore, CommandResult result)
{
    // A command that was refused or changed nothing makes no step in the bus either.
    if (result.revision != revisionBefore)
    {
        done_.push_back(std::move(step));
        undone_.clear();
    }
    return result;
}

bool Draft::canUndo() const noexcept
{
    return bus_->canUndo();
}

bool Draft::canRedo() const noexcept
{
    return bus_->canRedo();
}

CommandResult Draft::undo()
{
    auto result = bus_->undo();
    if (result.ok)
    {
        undone_.push_back(std::move(done_.back()));
        done_.pop_back();
    }
    return result;
}

CommandResult Draft::redo()
{
    auto result = bus_->redo();
    if (result.ok)
    {
        done_.push_back(std::move(undone_.back()));
        undone_.pop_back();
    }
    return result;
}

ProjectSnapshot Draft::snapshot() const
{
    return bus_->snapshot();
}

std::vector<QueueEntry> Draft::queue() const
{
    return bus_->queue();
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
    std::vector<Command> left;
    for (const auto &step : done_)
        left.insert(left.end(), step.begin(), step.end());
    return left;
}

bool Draft::changed() const
{
    if (done_.empty())
        return false;
    // The engine finds clips by id, so their order in a track has no meaning. Nor has the one of the transitions.
    const auto comparable = [](ProjectSnapshot project) {
        for (auto &track : project.tracks)
            std::ranges::sort(track.clips, {}, &Clip::id);
        std::ranges::sort(project.transitions, {}, &Transition::id);
        return project;
    };
    return comparable(bus_->snapshot()) != comparable(origin_);
}
} // namespace deejai
