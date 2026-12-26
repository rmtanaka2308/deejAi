#include "QueueChanges.h"

namespace deejai::room
{
// Only declared for the acceptance tests (#77). The words come after these are approved.
std::vector<chat::Change> queueChanges(const ProjectSnapshot &, const ProjectSnapshot &, const std::vector<Command> &,
                                       const Held &)
{
    return {};
}

std::string whenHeard(const ProjectSnapshot &, const ProjectSnapshot &, const Held &)
{
    return {};
}
} // namespace deejai::room
