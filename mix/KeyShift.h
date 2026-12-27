#pragma once

#include "KeyEnergyAnalysis.h"

#include <optional>

namespace deejai::mix
{
// Smallest shift of the first key that satisfies media::keysCompatible (RF-18).
// Zero if they already fit, down before up on a tie, absent beyond two semitones.
std::optional<int> semitonesToMatch(media::MusicalKey moving, media::MusicalKey fixed);
} // namespace deejai::mix
