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

// Whether the app leaves this song where it is: the person moved it, or it is one of the two songs of a chosen
// transition (ADR 0013).
bool staysInPlace(const std::vector<QueueEntry> &queue, std::size_t index);

// The queue of the project as mix::orderQueue() takes it (RF-31). Pure function, so that the suggestions can ask the
// same question. The first `keep` songs can no longer change, and the last of them is the one that the others follow,
// at `groupBpm` when it does not play at its own speed. The person already sees the first `seen` songs in this order,
// counted from the start of the queue, and the others just arrived.
mix::Queue queueToOrder(const std::vector<QueueEntry> &queue, std::size_t keep, std::size_t seen,
                        const std::optional<double> &groupBpm, const TraitsOf &traitsOf);
} // namespace deejai::room
