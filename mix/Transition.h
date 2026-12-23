#pragma once

#include "AudioAnalysis.h"
#include "ProjectModel.h"

#include <cstdint>
#include <optional>
#include <span>
#include <variant>
#include <vector>

namespace deejai::mix
{
// Limits proposed in ADR 0009, to be tuned by listening.
inline constexpr double kMinSpeed = 0.94;
inline constexpr double kMaxSpeed = 1.06;
inline constexpr double kMaxBeatErrorMs = 35;

struct TransitionOptions
{
    // Size of the blocks that the transition uses, in beats of each song: 8, 16 or 32. Songs that play together do so
    // for one block of the outgoing song.
    int beats = 16;
    // Only for songs too far apart in speed to line up: 2, 4 or 8 beats of the outgoing song during which both sound.
    // The rest of the passage follows from it, see FadeTransition. The fall must fit in the block, so 8 needs beats to
    // be 16 or more.
    int sharedBeats = 4;
};

// The songs play together with their beats lined up.
struct AlignedTransition
{
    int beats = 0;
    // First beat of the chosen block of each song, in samples of that song.
    std::int64_t outgoingStart = 0, incomingStart = 0;
    // How many times faster than the original the incoming song plays.
    double incomingSpeed = 1;
    // Where incomingStart must sound, in samples of the outgoing song. Close to outgoingStart, but rarely equal: both
    // songs follow a line through their beats, not the 20 ms steps in which the analysis marks them.
    double entrySample = 0;
    // One beat of the outgoing song. The transition covers [entrySample, entrySample + beats * beatSamples).
    double beatSamples = 0;
    // Tempo of each song inside the transition, at its original speed.
    double outgoingBpm = 0, incomingBpm = 0;
    // Largest distance between the marked beats of a pair, as they will sound.
    double worstBeatErrorMs = 0;
};

// The songs are too far apart in speed to line up. The incoming one rises while the outgoing one falls, both at their
// original speed, and its bass waits until the outgoing song is over. With 4 shared beats, which is what the project
// owner chose by listening, the fall takes 5 beats of the outgoing song, the incoming one enters 1 beat after it starts
// and rises for 6 beats of its own. With 2 shared beats these are 3, 1 and 3, and with 8 they are 10, 2 and 12. The
// bass always takes 1 beat.
//
// Every curve has the shape of volumeRise or volumeFall. The songs play at their original speed and were analyzed at
// the same rate, so a sample lasts the same in both.
struct FadeTransition
{
    // In samples of the outgoing song. It falls from outgoingFadeStart to outgoingEnd, which is the end of a block and
    // may be past the end of the audio by less than one beat.
    double outgoingFadeStart = 0, outgoingEnd = 0;
    // Where incomingStart must sound: on a beat of the outgoing song.
    double entrySample = 0;
    // In samples of the incoming song. It starts to play and to rise on the first beat of a block.
    std::int64_t incomingStart = 0;
    double incomingFull = 0;
    // The bass of the incoming song is held back until bassStart and whole from bassFull on. The end of the outgoing
    // song falls halfway between them.
    double bassStart = 0, bassFull = 0;
    double outgoingBpm = 0, incomingBpm = 0;
    // Speed that the incoming song would need to play together. Always outside [kMinSpeed, kMaxSpeed].
    double neededSpeed = 1;
};

enum class Song
{
    Outgoing,
    Incoming,
};

enum class RefusalReason
{
    NoClearBeat,
    TempoChanges,
    NotFourBeatBars,
    // The beat is good, but no audible stretch of whole blocks is long enough for the transition.
    NoWholeBlock,
    // Some pair of beats would sound more than kMaxBeatErrorMs apart.
    BeatsApart,
};

struct Refusal
{
    RefusalReason reason;
    // The song to blame. Absent when the problem is the pair.
    std::optional<Song> song;
    // Only with BeatsApart.
    std::optional<double> worstBeatErrorMs;
};

// Beat i is expected at start + i * period, in samples.
struct BeatLine
{
    double start = 0, period = 0;
};

// The straight line closest to some beats in a row (least squares). Throws std::invalid_argument with fewer than two.
BeatLine fitBeats(std::span<const std::int64_t> beats);

using TransitionPlan = std::variant<AlignedTransition, FadeTransition, Refusal>;

// Pure function: it leaves on the last block of the outgoing song and enters on the first block of the incoming one.
// Half and double tempo count as the same speed. Throws std::invalid_argument when an option is out of range or when
// the songs were analyzed at different rates.
TransitionPlan planTransition(const media::AudioAnalysis &outgoing, const media::AudioAnalysis &incoming,
                              const TransitionOptions &options = {}, double outgoingSpeed = 1);

// A rise from silence to 0 dB, as points for a volume curve of the project. The gain follows sine squared, which is
// flat at both ends. The curve of the project is straight in dB between points, so this uses the fewest points that
// stay within 0.5 dB of that shape. Below -40 dB it only stays below -40 dB, because the other song covers it. Throws
// std::invalid_argument unless startBeat comes before endBeat.
std::vector<AutomationPoint> volumeRise(double startBeat, double endBeat);
// The same shape backwards, from 0 dB to silence.
std::vector<AutomationPoint> volumeFall(double startBeat, double endBeat);
} // namespace deejai::mix
