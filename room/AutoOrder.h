#pragma once

#include "Commands.h"
#include "ProjectModel.h"
#include "QueueOrder.h"

#include <cstddef>
#include <functional>
#include <optional>
#include <vector>

namespace deejai::room
{
// What mix/ needs to know about a music. Absent while it was not analyzed, and for good when the analysis failed.
using TraitsOf = std::function<std::optional<mix::SongTraits>(const Id &mediaId)>;

// The queue of the project as mix::orderQueue() takes it (RF-31). Pure function, so that the suggestions can ask the
// same question. The first `keep` songs can no longer change, and the last of them is the one that the others follow,
// at `groupBpm` when it does not play at its own speed. The person already sees the first `seen` songs in this order,
// counted from the start of the queue, and the others just arrived.
// The two songs of a chosen transition stay where they are, like the ones that the person moved (ADR 0013).
mix::Queue queueToOrder(const std::vector<QueueEntry> &queue, std::size_t keep, std::size_t seen,
                        const std::optional<double> &groupBpm, const TraitsOf &traitsOf);
} // namespace deejai::room
