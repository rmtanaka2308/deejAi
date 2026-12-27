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

    bool operator==(const TransitionWish &) const = default;
};

struct BuiltTransition
{
    // The two songs as they have to be. The values are on the grid of the project, so a song that is already like this
    // compares equal.
    MixSong outgoing, incoming;
    // For the record of the transition. It says what plays.
    TransitionType type = TransitionType::Cut;
    double lengthBeats = 0;
    // The songs meet on their beats. A Crossfade may also be the short one, which follows no beat.
    bool onBeat = false;
    // The whole passage, as the Duration of transitionChoices says it. 0 in a Cut.
    int seconds = 0;
};

// Pure function: how two songs in a row must be in the project for one to lead into the other. Without a wish it is
// the best transition of transitionChoices. The other result is why the wish does not fit, in Portuguese, ready to
// show.
//
// Only the end of the outgoing song and the whole place of the incoming one change. A curve goes along with the music
// that it was drawn on, and only the points inside the passage are replaced.
//
// With `from` the outgoing song leaves early, for a person who asks for the next one. It is a sample of the project as
// it is heard, like room::Moment::entry, and not of a file. Nothing of the outgoing song changes before it, and the
// passage starts on the next bar. A song that is still entering finishes that first. The best transition is of the
// usual type, but shorter: 8 beats together, or 4 in a Fade. The usual one stays when it already starts on that bar.
// When no bar serves, the short crossfade starts right at `from`. The incoming song keeps the speed of its clip when
// the beats allow it, because that file is ready.
//
// The transition that the songs already have must start after `from`, or it would be taken back and come a bar later.
// Whoever calls refuses to skip when the outgoing song would already be falling at `from`. In a Fade it starts to fall
// 1 or 2 beats before the next one enters. Building again takes the same `from`: without it the song plays to its end.
//
// In a BassSwap and in a Fade only one bass plays at a time. The bass of the incoming song is held from its start, and
// in a BassSwap the one of the outgoing song is held until its end.
//
// The curves are in beats of the project and belong to the track, not to the clip. Whoever moves one of these clips
// afterwards, or changes the tempo of the project, also has to move its points.
//
// It may replace a transition by any other, even with another song: what the old one left in the curves at these two
// ends goes away. The clips are not repaired. They have to come with all the music that may play, like withoutExit and
// withoutEntry leave them, and not as the old transition cut them: of the music that was left, the usual duration may
// take more than half.
//
// The project must have the sample rate of the analyses. Throws std::invalid_argument when planTransition does or when
// the tempo is not one that a project accepts.
std::variant<BuiltTransition, std::string> buildTransition(const SongToMix &outgoing, const SongToMix &incoming,
                                                           double projectBpm,
                                                           const std::optional<TransitionWish> &wish = {},
                                                           const std::optional<std::int64_t> &from = {});

// Pure functions: a song without the transition that it left by, or entered by, when no other takes its place. Whoever
// calls them also removes the record of the transition.
//
// Without an exit the song plays until `musicEnd`, and without an entry it plays from `musicStart` on, at its own
// speed, starting at `startBeat` of the project. The two are samples of its original: 0 and the end of the file or, as
// in the Sala, where the silence at the end starts, which must leave some music in the clip. The song may then sound
// over others, and whoever calls these places it. An exit that stays after withoutEntry has to be built again, because
// the speed may be another.
//
// The curves lose only the points of the transition, and go along with the music. The points of the person that the
// transition had replaced do not come back. The transition is recognized by the shape that it was built with, so it
// stays in a curve where somebody has moved its points.
MixSong withoutExit(MixSong song, std::int64_t musicEnd);
MixSong withoutEntry(MixSong song, std::int64_t musicStart, double startBeat, int sampleRate, double projectBpm);
} // namespace deejai::mix
