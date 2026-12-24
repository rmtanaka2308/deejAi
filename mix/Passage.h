#pragma once

// What transitionChoices and buildTransition have to agree on. Only for them.
#include "MixSong.h"
#include "Ruler.h"
#include "Transition.h"

#include <cstdint>
#include <optional>

namespace deejai::mix
{
// Where each song changes, in samples of its own original.
struct Passage
{
    // The outgoing song starts to fall and ends.
    double fall = 0, end = 0;
    // The incoming song plays from `start` on, which sounds together with `entry` of the outgoing one, and is alone or
    // at its full volume at `full`.
    double entry = 0;
    std::int64_t start = 0;
    double full = 0;
    double speed = 1;
    // The basses change songs, in samples of the incoming one.
    double bassStart = 0, bassFull = 0;
};

// Absent when the beats cannot be lined up.
std::optional<Passage> passageOf(const TransitionPlan &plan, double outgoingSpeed);

// A passage takes at most half of what each song plays, or a song would still be entering when it has to leave. Says
// which one is too short for this passage, if any. A song that the person asked to leave may have played for less,
// because earliestExit already waits for it to enter.
std::optional<Song> tooShort(const Passage &passage, const SongToMix &outgoing, const SongToMix &incoming, bool asked);

// The first sample of the project where a song may start to leave when it is asked to at `from`.
std::int64_t earliestExit(const MixSong &song, const Ruler &ruler, std::int64_t from);
} // namespace deejai::mix
