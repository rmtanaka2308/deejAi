#include "QueueEdits.h"

namespace deejai::room
{
namespace
{
const CommandError kNotYet{ErrorCode::InternalError, "Not written yet"};
}

QueueEdit putSong(const ProjectSnapshot &, const Held &, const Id &, const std::optional<Id> &)
{
    return kNotYet;
}
QueueEdit moveSong(const std::vector<QueueEntry> &, const Held &, const Id &, const std::optional<Id> &)
{
    return kNotYet;
}
QueueEdit removeSong(const std::vector<QueueEntry> &, const Held &, const Id &)
{
    return kNotYet;
}
} // namespace deejai::room
