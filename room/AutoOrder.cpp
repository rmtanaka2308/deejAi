#include "AutoOrder.h"

namespace deejai::room
{
// Not written yet: the acceptance tests of F1-19 come first.
mix::Queue queueToOrder(const std::vector<QueueEntry> & /*queue*/, std::size_t /*keep*/, std::size_t /*seen*/,
                        const std::optional<double> & /*groupBpm*/, const TraitsOf & /*traitsOf*/)
{
    return {};
}
} // namespace deejai::room
