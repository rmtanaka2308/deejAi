#include "BlockMeter.h"

// Stubs: the acceptance tests of #167 come before the code.
struct BlockMeter::State
{
};

BlockMeter::BlockMeter() : state(std::make_unique<State>())
{
}

BlockMeter::~BlockMeter() = default;

void BlockMeter::record(const BlockRecord &) noexcept
{
}

BlockSummary BlockMeter::summary() const
{
    return {};
}

Blame blameFor(const BlockRecord &, double) noexcept
{
    return {};
}
