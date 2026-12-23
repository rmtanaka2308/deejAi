#include "Loudness.h"

namespace deejai::media
{
// Only what the acceptance tests need to compile. The measurement comes after they are approved.
LoudnessMeter::LoudnessMeter(int, int)
{
}

void LoudnessMeter::add(std::span<const float>)
{
}

Loudness LoudnessMeter::result() const
{
    return {};
}

double gainToTarget(const Loudness &)
{
    return 0;
}
} // namespace deejai::media
