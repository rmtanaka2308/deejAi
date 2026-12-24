#pragma once

// The curves of a song, for buildTransition and for whoever reads what it wrote.
#include "MixSong.h"

#include <optional>
#include <vector>

namespace deejai::mix
{
using Curve = std::vector<AutomationPoint>;

double levelAt(const Curve &curve, double beat);

// The shape of volumeRise or volumeFall, down to the lowest gain that the EQ accepts. Two of them that cross add up to
// one bass. Straight lines in dB would leave a hole of 21 dB between the songs.
Curve bassCurve(Curve shape);

// The song without what a transition left in its curves where it enters, or where it leaves. The clip stays as it is.
MixSong withoutEntryCurves(MixSong song);
MixSong withoutExitCurves(MixSong song);
// The beat of the project from which the song plays whole and alone, after the transition that it entered by.
double entryEnd(const MixSong &song);
// Where the volume of the song starts to fall, in a Fade. The next song only enters later.
std::optional<double> fallStart(const MixSong &song);
} // namespace deejai::mix
