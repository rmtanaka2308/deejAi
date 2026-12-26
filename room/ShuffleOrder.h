#pragma once

#include "ProjectModel.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace deejai::room
{
// The first keep entries have already played, are playing or are too close to change.
// Temporary identity operations until the acceptance tests are approved.
inline std::vector<QueueEntry> shuffleOrder(const std::vector<QueueEntry> &queue, std::size_t, std::uint64_t)
{
    return queue;
}

// Insert among free places, keeping the other free entries in their relative order.
inline std::vector<QueueEntry> insertShuffled(std::vector<QueueEntry> queue, std::size_t, const QueueEntry &incoming,
                                              std::uint64_t)
{
    queue.push_back(incoming);
    return queue;
}
} // namespace deejai::room
