#pragma once

#include "Commands.h"
#include "ProjectModel.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

// The mix of the Sala as a list of songs, and the only rules about where each one goes. Pure functions: Room decides
// when to use them and sends the commands.
namespace deejai::room
{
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
    bool operator==(const PlacedSong &) const = default;
};

struct Timeline
{
    int sampleRate = 48000;
    double bpm = 120;
    // In the order in which they play.
    std::vector<PlacedSong> songs;
};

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

// Songs from the first one that started, or is about to. Their order can no longer change.
std::size_t settledSongs(const Timeline &timeline, const Moment &moment);
// How many songs, from the first, are the same in the two.
std::size_t sameStart(const Timeline &a, const Timeline &b, std::size_t limit);

// Where the music of a song ends, in samples of its file. Absent while nobody knows, and then it is the end of the
// file.
using MusicEnd = std::function<std::optional<std::int64_t>(const PlacedSong &)>;

// Puts every song after the first `settled` ones in its place, in the order of the list. In the settled ones, only the
// end of the last one follows the song after it.
void arrange(Timeline &timeline, std::size_t settled, const Moment &moment, const MusicEnd &musicEnd);
// Cuts the last settled song short, so that the next one enters as soon as it can. Then the others follow it.
void skipToNext(Timeline &timeline, std::size_t settled, const Moment &moment, const MusicEnd &musicEnd);

// Gives the song the speed, the curves and the record of `other`, without taking it out of its place.
void soundLike(PlacedSong &song, const PlacedSong &other);

// What turns the project from one timeline into the other.
std::vector<Command> commandsBetween(const Timeline &before, const Timeline &after);
// The project as those commands leave it. No song of the project may be missing from the timeline.
ProjectSnapshot withSongs(ProjectSnapshot project, const Timeline &timeline);
} // namespace deejai::room
