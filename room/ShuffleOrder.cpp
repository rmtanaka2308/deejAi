#include "ShuffleOrder.h"

#include "AutoOrder.h"

#include <algorithm>
#include <random>
#include <utility>

namespace deejai::room
{
namespace
{
using Queue = std::vector<QueueEntry>;
using Places = std::vector<std::size_t>;

Places freePlaces(const Queue &queue, std::size_t keep)
{
    Places free;
    for (auto i = keep; i < queue.size(); ++i)
        if (!staysInPlace(queue, i))
            free.push_back(i);
    return free;
}

bool sameSong(const QueueEntry &a, const QueueEntry &b)
{
    return a.mediaId && b.mediaId ? a.mediaId == b.mediaId : a.fileName == b.fileName;
}

// Only these edges can change when two songs trade places. The edge between them never changes.
int beside(const Queue &queue, std::size_t i, std::size_t other)
{
    return int(i > 0 && i - 1 != other && sameSong(queue[i - 1], queue[i])) +
           int(i + 1 < queue.size() && i + 1 != other && sameSong(queue[i], queue[i + 1]));
}

std::size_t repeats(const Queue &queue, const Places &free)
{
    std::size_t count = 0;
    for (const auto i : free)
    {
        if (i > 0 && sameSong(queue[i - 1], queue[i]))
            ++count;
        if (i + 1 < queue.size() && !std::binary_search(free.begin(), free.end(), i + 1) &&
            sameSong(queue[i], queue[i + 1]))
            ++count;
    }
    return count;
}

// Each accepted swap removes at least one repeat. Even an impossible queue takes at most two passes per free song.
void separate(Queue &queue, const Places &free)
{
    bool improved;
    do
    {
        improved = false;
        for (const auto i : free)
        {
            if (beside(queue, i, i) == 0)
                continue;
            for (const auto j : free)
            {
                if (sameSong(queue[i], queue[j]))
                    continue;
                const auto cost = [&] { return beside(queue, i, j) + beside(queue, j, i); };
                const auto before = cost();
                std::swap(queue[i], queue[j]);
                if (cost() < before)
                {
                    improved = true;
                    break;
                }
                std::swap(queue[i], queue[j]);
            }
        }
    } while (improved);
}
} // namespace

std::vector<QueueEntry> shuffleOrder(Queue queue, std::size_t keep, std::uint64_t seed)
{
    const auto free = freePlaces(queue, keep);
    if (free.size() < 2)
        return queue;

    std::mt19937_64 random(seed);
    // Even a difficult set of pins must never make an already playable order worse.
    Queue best = queue;
    auto fewest = repeats(queue, free);
    // Another start can escape a local minimum between fixed songs. Never wait for a perfect order.
    for (int attempt = 0; attempt < 8; ++attempt)
    {
        // The engine is portable, the standard library shuffle and distributions are not.
        for (auto n = free.size(); n > 1; --n)
            std::swap(queue[free[n - 1]], queue[free[random() % n]]);
        separate(queue, free);
        const auto count = repeats(queue, free);
        if (count == 0)
            return queue;
        if (count <= fewest)
        {
            fewest = count;
            best = queue;
        }
    }
    return best;
}

std::vector<QueueEntry> insertShuffled(Queue queue, std::size_t keep, const QueueEntry &incoming, std::uint64_t seed)
{
    auto free = freePlaces(queue, keep);
    free.push_back(queue.size());
    queue.push_back(incoming);
    // Slide the incoming song back one free place at a time, then draw among the best positions.
    Places candidates;
    auto fewest = queue.size();
    for (auto n = free.size(); n > 0; --n)
    {
        const auto count = repeats(queue, free);
        if (count < fewest)
        {
            fewest = count;
            candidates.clear();
        }
        if (count == fewest)
            candidates.push_back(n - 1);
        if (n > 1)
            std::swap(queue[free[n - 1]], queue[free[n - 2]]);
    }
    const auto chosen = candidates[candidates.size() - 1 - std::mt19937_64(seed)() % candidates.size()];
    for (std::size_t i = 0; i < chosen; ++i)
        std::swap(queue[free[i]], queue[free[i + 1]]);
    return queue;
}

std::vector<QueueEntry> withoutInserted(Queue queue, std::size_t keep, const Id &song)
{
    const auto free = freePlaces(queue, keep);
    auto place = std::size_t(std::ranges::find(queue, song, &QueueEntry::id) - queue.begin());
    // One that is not free was put there by the person, and the others only close the gap.
    if (std::ranges::binary_search(free, place))
        for (const auto i : free)
            if (i > place)
                std::swap(queue[std::exchange(place, i)], queue[i]);
    std::erase_if(queue, [&](const QueueEntry &entry) { return entry.id == song; });
    return queue;
}
} // namespace deejai::room
