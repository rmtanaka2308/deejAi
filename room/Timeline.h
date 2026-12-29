#pragma once

#include "Commands.h"
#include "MixSong.h"
#include "ProjectModel.h"
#include "TransitionBuild.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// The mix of the Sala as a list of songs, and the only rules about where each one goes. Pure functions: Room decides
// when to use them and sends the commands.
namespace deejai::room
{
class Changes;

// A curve of the bass and the EQ that it moves. One is no use without the other.
struct BassCurve
{
    Effect eq;
    std::vector<AutomationPoint> points;
    bool operator==(const BassCurve &) const = default;
};

// One song is one track with one clip (ADR 0009).
struct PlacedSong
{
    // Its place in the queue.
    Id entryId;
    Clip clip;
    Id trackId;
    std::string name, artist;
    // Of the track. Every song comes in with the volume that makes it as loud as the others (RF-05).
    double volumeDb = 0;
    // Of the whole file, even if the clip ends before it.
    std::int64_t fileSamples = 0;
    // Where it is heard, in samples of the project. The end is exclusive.
    std::int64_t start = 0, end = 0;
    // What a transition writes besides the clip. The curves belong to the track, in beats of the project, so they only
    // follow the song because whoever moves it takes them along.
    std::vector<AutomationPoint> volume{};
    std::optional<BassCurve> bass{};
    // The record of the change into the next song.
    std::optional<Transition> transition{};
    // Only of a mashup made to play between its two songs (ADR 0016): what it was made of.
    std::optional<MashupRecipe> bridge{};
    bool operator==(const PlacedSong &) const = default;
};

struct Timeline
{
    int sampleRate = 48000;
    double bpm = 120;
    // In the order in which they play.
    std::vector<PlacedSong> songs;
};

// What a mashup that plays between its two songs was made of. Absent for any other media.
std::optional<MashupRecipe> bridgeOf(const MediaItem &media);
// The songs of the queue that are in the mix.
Timeline readTimeline(const ProjectSnapshot &project);

// What the playback allows to change.
struct Moment
{
    std::int64_t now = 0;
    // The sound needs time to follow an edit, so while it plays nothing changes up to this sample.
    std::int64_t editable = 0;
    // Where the next song may enter, at the earliest. With the sound paused it is right after now, so that the song
    // stays in the queue and the person can still change it.
    std::int64_t entry = 0;
    // For a song that would leave silence if it waited that long.
    std::int64_t urgent = 0;
};
Moment momentAt(std::int64_t now, bool playing, int sampleRate);

// Whether two songs change on the beat. The record of any other change says nothing that is heard.
bool isOnBeat(const std::optional<Transition> &record);
// The same for the change into a song of a mix, where a Crossfade may be one that the person chose or the one of 3 s.
bool isOnBeat(const Timeline &timeline, std::size_t index);
// Where the song before this one starts to leave. In a Fade it falls before this one enters.
std::int64_t changeStart(const Timeline &timeline, std::size_t index);
// From there until this song plays alone. In a Fade its bass comes back after the other one is over.
double changeSeconds(const Timeline &timeline, std::size_t index);
// How many songs are heard up to this sample, with the one whose change already started.
std::size_t songsUntil(const Timeline &timeline, std::int64_t sample);
// Songs from the first one that started, or is about to. Their order can no longer change.
std::size_t settledSongs(const Timeline &timeline, const Moment &moment);
// Where the fade at the end of a song starts, or its end when there is none.
std::int64_t fadeOutStart(const Timeline &timeline, const PlacedSong &song);
// Whether the last settled song already falls alone, or is about to, because no other one was ready. Then the fall goes
// on to its end: the volume that is heard cannot come back up when a file arrives. The short fade of a cut is no fall.
bool isFalling(const Timeline &timeline, std::size_t settled, const Moment &moment);
// How many songs, from the first, are the same in the two.
std::size_t sameStart(const Timeline &a, const Timeline &b, std::size_t limit);
// Whether the sound of a song goes on in the file of the one right after it: its voice in the mashup that plays between
// its two songs, or the base of that mashup in the second one. No transition fits there, because nothing changes.
bool goesOn(const PlacedSong &from, const PlacedSong &to);
bool goesOn(const MediaItem &from, const MediaItem &to);
// The sample of its file that a song plays at this one of the project.
std::int64_t playedAt(const PlacedSong &song, std::int64_t sample);

// Where the music of a song ends, in samples of its file. Absent while nobody knows, and then it is the end of the
// file.
using MusicEnd = std::function<std::optional<std::int64_t>(const PlacedSong &)>;
// The transition that the person chose between two songs in a row of the mix (ADR 0013). Absent while the app chooses.
using ChoiceOf = std::function<std::optional<ChosenTransition>(const PlacedSong &from, const PlacedSong &to)>;

// For changes on the beat. Without `changes`, every song keeps its speed and its curves, and the changes last 3 s.
struct Guide
{
    Changes *changes = nullptr;
    // The project before this, whose changes stay while nobody can say better.
    const Timeline *before = nullptr;
    // The person asked for the next song, so the last settled one gives way from this sample of the project on: on the
    // next bar, or right there in 3 s.
    std::optional<std::int64_t> leaves{};
    // Some song is still being read, so the last one that is ready falls in 3 s instead of stopping at once.
    bool isMoreComing = false;
    // What isFalling() said of the mix before this.
    bool isFalling = false;
    // Without it the app chooses every change. The song that leaves early never asks: its change must come soon, and
    // the choice was made for the end of the song.
    ChoiceOf choice{};
    // A preview needs only the songs whose entry is known. Playback still needs the whole mix.
    bool knownOnly = false;
    // Transition chosen specifically for an early exit (RF-10, RF-30, RF-39). Ignored unless `leaves` applies.
    std::optional<mix::TransitionWish> exitWish{};
};
// The change into the first song that is not settled, when it can be on the beat.
struct NextChange
{
    Id mediaId;
    double speed = 1;
    // Where it starts, and where it or the one of 3 s would: whichever comes first.
    std::int64_t start = 0, sooner = 0;
    bool onBeat = false;

    // On the beat until it is time to decide, so that the project asks for the file at the other speed. From then on
    // only if the file is ready, because without it the song would be silent.
    bool canBeOnBeat(const Changes &changes, const Moment &moment, int sampleRate) const;
};

// Puts every song after the first `settled` ones in its place, in the order of the list. In the settled ones, only the
// end of the last one follows the song after it.
std::optional<NextChange> arrange(Timeline &timeline, std::size_t settled, const Moment &moment,
                                  const MusicEnd &musicEnd, const Guide &guide = {});
// These two songs as arrange() asks mix/ about a change between them at the end of the first one, each at the start of
// the project.
std::pair<mix::MixSong, mix::MixSong> forChange(const Timeline &timeline, const PlacedSong &from, PlacedSong to,
                                                const MusicEnd &musicEnd);
struct Cut
{
    // Of the song that enters.
    std::int64_t start = 0;
    // Whether the playback goes there at once. Not when the sound of the song before it goes on in this one, because
    // the jump would skip a little of it.
    bool jumps = true;
};
// Makes this song start now, at the sample `firstSound` of its file and at its own speed. The one before it stops
// there. The songs after it stay where they are, so arrange() has to put them after it. With `changes`, the song after
// a mashup goes on from where its base is, and at the same speed if that file is ready.
Cut cutTo(Timeline &timeline, std::size_t index, std::int64_t now, bool playing, std::int64_t firstSound,
          const MusicEnd &musicEnd, const Changes *changes = nullptr);

// Makes the song enter from this sample of its file on, with the same end. What somebody drew on it goes along with the
// music.
void enterFrom(const Timeline &timeline, PlacedSong &song, std::int64_t offset);
// Gives the song the speed, the curves and the record of `other`, without taking it out of its place.
void soundLike(PlacedSong &song, const PlacedSong &other);
// Whether two versions of a song only differ in what a change on the beat writes, besides the speed.
bool sameBesidesChanges(const PlacedSong &a, const PlacedSong &b, const Timeline &timeline);

// What turns the project from one timeline into the other.
std::vector<Command> commandsBetween(const Timeline &before, const Timeline &after);
// The project as those commands leave it. No song of the project may be missing from the timeline.
ProjectSnapshot withSongs(ProjectSnapshot project, const Timeline &timeline);
} // namespace deejai::room
