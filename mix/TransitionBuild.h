#pragma once

#include "MixSong.h"
#include "ProjectModel.h"

#include <cstdint>
#include <optional>
#include <string>
#include <variant>

namespace deejai::mix
{
// The effect that a track needs when its song has a bass curve, with every parameter as the project stores it. Whoever
// puts it in the project makes the id.
Effect bassEq(Id id);

// What the person chose. The beats are the ones of a Duration in transitionChoices, and 0 in a Cut.
struct TransitionWish
{
    TransitionType type = TransitionType::Cut;
    double beats = 0;
};

struct BuiltTransition
{
    // The two songs as they have to be. The values are on the grid of the project, so a song that is already like this
    // compares equal.
    MixSong outgoing, incoming;
    // For the record of the transition. It says what plays: songs too short for the best one get a Crossfade.
    TransitionType type = TransitionType::Cut;
    double lengthBeats = 0;
};

// Pure function: how two songs in a row must be in the project for one to lead into the other. Without a wish it is
// the best transition of transitionChoices. The other result is why the wish does not fit, in Portuguese, ready to
// show.
//
// Only the end of the outgoing song and the whole place of the incoming one change. A curve goes along with the music
// that it was drawn on, and only the points inside the passage are replaced. A passage takes at most half of each song:
// without a wish, songs too short for the best one get the short crossfade.
//
// With `from` the outgoing song leaves early. It is a sample of the project as it is heard, like room::Moment::entry,
// and not of a file. Nothing of the outgoing song changes before it, and the passage starts on the next bar. The best
// transition is of the usual type, as short as possible: 8 beats together, or 4 in a Fade. When no bar serves, the
// short crossfade starts right there. The usual transition stays if it already starts on that bar. The outgoing song
// may then play for less than twice the passage, but a song that is still entering finishes that first. The incoming
// song keeps the speed of its clip when the beats allow it, because that file is ready. The transition that the songs
// already have must not have started at `from`.
//
// In a BassSwap and in a Fade only one bass plays at a time. The bass of the incoming song is held from its start, and
// in a BassSwap the one of the outgoing song is held until its end.
//
// The curves are in beats of the project and belong to the track, not to the clip. Whoever moves one of these clips
// afterwards, or changes the tempo of the project, also has to move its points. Whoever replaces a transition by one
// with another song has to remove the points of the old one first.
//
// The project must have the sample rate of the analyses. Throws std::invalid_argument when planTransition does or when
// the tempo is not one that a project accepts.
std::variant<BuiltTransition, std::string> buildTransition(const SongToMix &outgoing, const SongToMix &incoming,
                                                           double projectBpm,
                                                           const std::optional<TransitionWish> &wish = {},
                                                           const std::optional<std::int64_t> &from = {});
} // namespace deejai::mix
