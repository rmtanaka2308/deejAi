#include "BeatGrid.h"

namespace deejai::media
{
BeatGrid buildBeatGrid(const BeatAnalysis &, std::span<const EnergyPoint>, std::int64_t, int)
{
    return {};
}
} // namespace deejai::media
