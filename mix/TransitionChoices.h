#pragma once

#include "MixSong.h"
#include "ProjectModel.h"
#include "Transition.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace deejai::mix
{
// Length of the crossfade between songs that cannot be lined up. By ADR 0009.
inline constexpr double kShortCrossfadeSeconds = 3;

struct Duration
{
    // For how many beats of the outgoing song both songs sound, as in the transition records: 2, 4 or 8 in a Fade and
    // 8, 16 or 32 in a Crossfade or a BassSwap. The short crossfade follows no beat, so its number is seldom whole.
    double beats = 0;
    // The whole passage as it is heard, from the first change in the outgoing song to the incoming one alone. Rounded,
    // because it is only for reading.
    int seconds = 0;
    // What planTransition or planEarlier answers for this duration, ready to be built. A Refusal only in the short
    // crossfade.
    TransitionPlan plan;
};

// The texts are in Portuguese, ready to show, as the screen expects them.
struct TransitionChoice
{
    // From the shortest to the longest. Empty for a Cut and for a blocked type.
    std::vector<Duration> durations;
    // The beats of the duration that this type starts with. Absent only when there are no durations.
    std::optional<double> usual;
    // Why there is no longer or shorter one.
    std::optional<std::string> reason;
    // Why this type cannot be used between these two songs.
    std::optional<std::string> blocked;
};

// The duration with these beats, but for what the number loses on its way to the screen and back. Null without one.
const Duration *findDuration(const TransitionChoice &choice, double beats);
// Where the outgoing song starts to change, in samples of its original. Absent in the short crossfade.
std::optional<double> fallOf(const Duration &duration, double outgoingSpeed);

struct TransitionChoices
{
    // Always the four types.
    std::map<TransitionType, TransitionChoice> types;
    // What ADR 0009 uses between these two songs, with the usual duration of the type. Never a Cut, which only the
    // person chooses.
    TransitionType best = TransitionType::Crossfade;
    std::string reason;
};

// Pure function: what fits between two songs as they are in the project, and what fits best. It offers what
// buildTransition accepts with the same arguments, and nothing else. A passage takes at most half of what each song
// plays: songs too short for the usual duration get a shorter one and, without any, the short crossfade. With `from`,
// which is explained there, this is only about the incoming song. Throws when planTransition does and, with `from`,
// when the tempo is not one that a project accepts.
TransitionChoices transitionChoices(const SongToMix &outgoing, const SongToMix &incoming, double projectBpm,
                                    const std::optional<std::int64_t> &from = {});
} // namespace deejai::mix
