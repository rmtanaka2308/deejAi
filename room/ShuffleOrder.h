#pragma once

#include "ProjectModel.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace deejai::room
{
// The first keep entries have already played, are playing or are too close to change.
std::vector<QueueEntry> shuffleOrder(std::vector<QueueEntry> queue, std::size_t keep, std::uint64_t seed);

// Insert among free places, keeping the other free entries in their relative order.
std::vector<QueueEntry> insertShuffled(std::vector<QueueEntry> queue, std::size_t keep, const QueueEntry &incoming,
                                       std::uint64_t seed);

// Takes back insertShuffled() for a song that never got to play. The ones after it return over the songs that hold
// their places, and the order that was there before comes back.
std::vector<QueueEntry> withoutInserted(std::vector<QueueEntry> queue, std::size_t keep, const Id &song);
} // namespace deejai::room
