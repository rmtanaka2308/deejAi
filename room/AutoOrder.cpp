#include "AutoOrder.h"

namespace deejai::room
{
bool staysInPlace(const std::vector<QueueEntry> &queue, std::size_t index)
{
    // Whether the transition into this song was chosen for the one right before it.
    const auto isChosen = [&](std::size_t i) {
        return i > 0 && i < queue.size() && queue[i].chosenTransition &&
               queue[i].chosenTransition->previousEntryId == queue[i - 1].id;
    };
    return queue[index].fixed || isChosen(index) || isChosen(index + 1);
}

mix::Queue queueToOrder(const std::vector<QueueEntry> &queue, std::size_t keep, std::size_t seen,
                        const std::optional<double> &groupBpm, const TraitsOf &traitsOf)
{
    const auto traits = [&](const QueueEntry &entry) {
        return entry.mediaId ? traitsOf(*entry.mediaId) : std::nullopt;
    };
    mix::Queue result;
    if (keep > 0)
        result.playing = mix::PlayingSong{traits(queue[keep - 1]), groupBpm};
    for (auto i = keep; i < queue.size(); ++i)
        result.songs.push_back({queue[i].id, traits(queue[i]), staysInPlace(queue, i)});
    result.seen = seen > keep ? seen - keep : 0;
    return result;
}
} // namespace deejai::room
