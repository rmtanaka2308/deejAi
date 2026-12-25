#include "AutoOrder.h"

namespace deejai::room
{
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
        result.songs.push_back({queue[i].id, traits(queue[i]), queue[i].fixed});
    result.seen = seen > keep ? seen - keep : 0;
    return result;
}
} // namespace deejai::room
