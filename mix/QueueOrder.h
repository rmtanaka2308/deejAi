#pragma once

#include "AudioAnalysis.h"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace deejai::mix
{
// Every number that decides the order of the queue, to be tuned by listening. They are costs: the app looks for the
// order with the lowest sum. In a pair of songs, a rule never costs more than one unit of the rule above it, and that
// is what gives them a priority. The limits of speed inside a group are in Transition.h.
struct OrderWeights
{
    // 1. Speed. Paid each time two songs in a row cannot play with their beats aligned: too far apart in speed, or
    // without a reliable beat.
    double groupChange = 150;
    // Added when the speeds are too far apart. This is for the farthest possible pair, half an octave; closer ones pay
    // less.
    double speedJump = 30;
    // For a song stretched to the limit of 6%; less stretching pays less. It chooses the first song of a group, because
    // the others follow its speed.
    double stretch = 2;

    // 2. Key. Only between songs that sound at the same time, so never when one fades out before the other.
    double keyClash = 15;
    double keyUnknown = 7;

    // 3. Energy. For each dB that a song is weaker than the one before it. The dB beyond sharpDropDb cost
    // sharpDropFactor times as much, and the sum stops at maxDrop. When nothing is playing, the first song pays for the
    // dB that it has above the weakest one.
    double dropPerDb = 1;
    double sharpDropDb = 3;
    double sharpDropFactor = 1.5;
    double maxDrop = 14;

    // The same music twice in a row. It falls evenly to zero when repeatGap other songs play in between.
    double repeat = 200;
    int repeatGap = 10;

    // What keeps the queue still. A song that the person already sees in the queue only leaves its order for a gain of
    // at least this much. With 10, a clash of keys is worth it and a drop of a few dB is not, and one group less is
    // worth moving 15 songs.
    double moveCost = 10;
};

// What the order needs to know about a music. Small, so the room can keep it for the whole queue.
struct SongTraits
{
    // Tells when two entries of the queue are the same music.
    std::string audioSha256;
    // Absent when planTransition would refuse the beat of this music.
    std::optional<double> bpm;
    std::optional<media::MusicalKey> key;
    // Mean power of the audible music.
    double energyDbfs = -120;
};

SongTraits describeSong(const media::AudioAnalysis &analysis);
// Its tempo alone, which takes no time.
std::optional<double> trustedBpm(const media::AudioAnalysis &analysis);

// Playback speed relative to the original, counting half and double tempo as equal.
// A pair allows one octave. A group can span several through successive pairs.
double speedToFollow(double tempo, double bpm, int octaves = 1);

struct QueuedSong
{
    // Of the entry in the queue, not of the music, which can be there twice.
    std::string id;
    // Absent until the analysis is ready.
    std::optional<SongTraits> traits;
    // The person put it where it is.
    bool pinned = false;
};

// The last song that can no longer change: the one that plays or, once a transition starts, the one coming in.
struct PlayingSong
{
    std::optional<SongTraits> traits;
    // Speed of its group. Absent when it plays at its original speed.
    std::optional<double> groupBpm;
};

struct Queue
{
    std::optional<PlayingSong> playing;
    // What comes next, in the order of now. New songs go at the end.
    std::vector<QueuedSong> songs;
    // How many of them, from the first, the person already sees in this order. The others just arrived.
    std::size_t seen = 0;
};

enum class Place
{
    Chosen,
    // By the person. The rest of the reason still says how the song fits there.
    Pinned,
    // Not analyzed yet, so it waits at the end of the queue.
    WaitingForAnalysis,
};

// How a song follows the one before it.
enum class Meeting
{
    // Nothing plays before it.
    Opening,
    // Same group: the beats play together.
    Together,
    // Too far apart in speed: one fades out, the other fades in and starts a group.
    Fade,
    // One of the two has no reliable beat.
    ShortCrossfade,
    // One of the two was not analyzed yet.
    Unknown,
};

enum class KeyMatch
{
    // Nothing plays before it, or one of the two has no key.
    Unknown,
    Compatible,
    Clashing,
};

struct OrderReason
{
    Place place = Place::Chosen;
    Meeting meeting = Meeting::Unknown;
    // With Together, how many times faster than the original it plays. With Fade, what it would need to play in the
    // group before it, always outside the limits.
    std::optional<double> speed;
    // A fact about the pair. It did not weigh in the choice with Fade.
    KeyMatch key = KeyMatch::Unknown;
    // Positive when the energy rises.
    std::optional<double> energyChangeDb;
};

struct OrderedSong
{
    std::string id;
    // Speed of its group, which is the original one of the first song in it. Absent without a reliable beat.
    std::optional<double> groupBpm;
    OrderReason reason;
};

// Pure function. A pinned song keeps its index in queue.songs, and the others take the places that are left. Songs that
// fit equally well stay in the order of arrival, and a queue that is already in order comes back the same.
std::vector<OrderedSong> orderQueue(const Queue &queue, const OrderWeights &weights = {});

struct NextSuggestion
{
    // Of the entry in the queue.
    std::string id;
    // How it would follow the song that plays.
    OrderReason reason;
};

// Pure function: the song that is worth playing next, when the person arranges the queue by hand (RF-39). It only moves
// that song to the front, and the others stay in the order given. The whole queue has to cost at least moveCost less,
// whatever `seen` says. Between equal costs, the song that is already closer to the front. A song without traits or
// pinned is never suggested, so whoever calls pins the ones that playback holds. Absent when nothing is worth it.
std::optional<NextSuggestion> suggestNext(const Queue &queue, const OrderWeights &weights = {});
} // namespace deejai::mix
