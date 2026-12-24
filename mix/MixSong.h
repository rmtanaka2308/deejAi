#pragma once

#include "AudioAnalysis.h"
#include "ProjectModel.h"

#include <vector>

namespace deejai::mix
{
// A song of the mix, which is one track with one clip (ADR 0009). The volume is the "volumeDb" curve of the track,
// empty when it has none. The fixed volume of the track is not here, because no transition changes it.
struct MixSong
{
    Clip clip;
    std::vector<AutomationPoint> volume;
    // The "<effect id>.lowGainDb" curve of the bassEq of the track. Empty when it has none, and then the track needs no
    // such effect.
    std::vector<AutomationPoint> bass{};

    bool operator==(const MixSong &) const = default;
};

struct SongToMix
{
    const media::AudioAnalysis &analysis;
    // As it is now, with all the music that may play. Without beats to line up, the outgoing song leaves at the end of
    // its clip and the incoming one enters at the start of its own.
    MixSong song;
};
} // namespace deejai::mix
