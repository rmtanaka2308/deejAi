#include "QueueOrder.h"

namespace deejai::mix
{
// Only the interface, for the acceptance tests of F1-19: nothing is described, and the queue stays as it came.
SongTraits describeSong(const media::AudioAnalysis &)
{
    return {};
}

std::vector<OrderedSong> orderQueue(const Queue &queue, const OrderWeights &)
{
    std::vector<OrderedSong> order;
    for (const auto &song : queue.songs)
        order.push_back({song.id, {}, {}});
    return order;
}
} // namespace deejai::mix
