#include "BlockMeter.h"
#include <algorithm>
#include <functional>
#include <utility>

namespace
{
std::size_t bucketOf(double ms) noexcept
{
    const auto &edges = BlockSummary::edgesMs;
    return static_cast<std::size_t>(std::lower_bound(edges.begin(), edges.end(), ms) - edges.begin());
}
} // namespace

struct BlockMeter::State
{
    // Delay plus duration, and where the record is. Moving these is cheaper than moving whole records.
    using Entry = std::pair<double, std::size_t>;

    BlockSummary totals; // its list of worst blocks stays empty until the summary
    std::array<BlockRecord, worstKept> records;
    std::array<Entry, worstKept> heap; // the mildest of the kept blocks comes first
    std::size_t kept = 0;
};

BlockMeter::BlockMeter() : state(std::make_unique<State>())
{
}

BlockMeter::~BlockMeter() = default;

void BlockMeter::record(const BlockRecord &record) noexcept
{
    auto &s = *state;
    ++s.totals.blocks;
    s.totals.silentBlocks += record.silent;
    s.totals.cacheMissBlocks += record.cacheMissed;
    ++s.totals.late[bucketOf(record.lateMs)];
    ++s.totals.duration[bucketOf(record.durationMs)];

    const double cost = record.lateMs + record.durationMs;
    auto *first = s.heap.data();
    std::size_t slot = s.kept;
    if (s.kept == worstKept)
    {
        if (cost <= first->first)
            return;
        slot = first->second;
        std::pop_heap(first, first + s.kept, std::greater<>());
    }
    else
        ++s.kept;
    s.records[slot] = record;
    first[s.kept - 1] = {cost, slot};
    std::push_heap(first, first + s.kept, std::greater<>());
}

BlockSummary BlockMeter::summary() const
{
    auto order = state->heap;
    const auto end = order.begin() + static_cast<std::ptrdiff_t>(state->kept);
    std::sort(order.begin(), end, std::greater<>());
    auto result = state->totals;
    result.worst.reserve(state->kept);
    for (auto entry = order.begin(); entry != end; ++entry)
        result.worst.push_back(state->records[entry->second]);
    return result;
}

Blame blameFor(const BlockRecord &record, double periodMs) noexcept
{
    const double total = record.lateMs + record.durationMs;
    if (total <= periodMs)
        return {};
    // A late start is the audio thread not running when it should.
    Blame blame{Blame::Who::audioThread, -1};
    double stopped = record.lateMs + record.audio.pausedMs;
    for (int i = 0; i < record.workerCount; ++i)
    {
        const double paused = record.workers[static_cast<std::size_t>(i)].pausedMs;
        // On a tie the worker is the cause, because the audio thread waits for it.
        if (paused > 0.0 && paused >= stopped)
        {
            blame = {Blame::Who::worker, i};
            stopped = paused;
        }
    }
    // Being stopped for a small part of the time does not explain the block.
    return stopped >= total / 2.0 ? blame : Blame{Blame::Who::unexplained, -1};
}
