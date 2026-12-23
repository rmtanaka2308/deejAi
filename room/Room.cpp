#include "Room.h"

namespace deejai::room
{
// Only enough to compile the acceptance tests. The code comes after they are approved.
struct Room::Impl
{
};

Room::Room(CommandBus &, JobManager &, Transport &, const SongAnalyses &, std::function<void()>)
    : impl_(std::make_unique<Impl>())
{
}
Room::~Room() = default;

static CommandError missing()
{
    return {ErrorCode::InternalError, "Ainda não existe"};
}
void Room::add(const std::vector<std::string> &)
{
}
std::optional<CommandError> Room::play()
{
    return missing();
}
std::optional<CommandError> Room::pause()
{
    return missing();
}
std::optional<CommandError> Room::next()
{
    return missing();
}
std::optional<CommandError> Room::move(const Id &, const std::optional<Id> &)
{
    return missing();
}
std::optional<CommandError> Room::remove(const Id &)
{
    return missing();
}
void Room::retryNotice(const Id &)
{
}
void Room::dismissNotice(const Id &)
{
}
HistoryDecision Room::review(const ProjectSnapshot &, const ProjectSnapshot &) const
{
    return {};
}
void Room::jobChanged(const JobStatus &)
{
}
void Room::update()
{
}
State Room::state() const
{
    return {};
}
} // namespace deejai::room
