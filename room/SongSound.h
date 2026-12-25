#pragma once
#include "RoomControl.h"
#include "Timeline.h"

namespace deejai::room
{
// Pure function: what is heard of a song of this timeline. It asks the same places as the engine for the fades, the
// curves and the EQ, and [bars] in tests/RoomTests.cpp compares the result with the sound that comes out. A master or
// an EQ without a curve is not here, because the Sala has none.
SongSound soundOf(const PlacedSong &song, const Timeline &timeline);
} // namespace deejai::room
