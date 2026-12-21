#include "KeyEnergyAnalysis.h"

namespace deejai::media
{
std::string_view camelot(MusicalKey)
{
    return {};
}

bool keysCompatible(MusicalKey, MusicalKey)
{
    return false;
}

KeyEnergyAnalysis analyzeKeyEnergy(std::span<const float>, int)
{
    return {};
}
} // namespace deejai::media
