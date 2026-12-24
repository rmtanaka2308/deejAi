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
// Limits of ADR 0009, which the project owner approved by listening. Each speed is relative to the original song.
inline constexpr double kMinSpeed = 0.94;
inline constexpr double kMaxSpeed = 1.06;
inline constexpr double kMaxBeatErrorMs = 35;

// How a song leaves when the person asks for the next one, in beats of it. The project owner decided on 2026-12-24 that
// a short wait is worth more than a whole phrase (ADR 0009).
inline constexpr int kEarlyGrid = 4; // It starts on one of these: 4 for any bar, 8 for the start of a block.
inline constexpr int kEarlyBeats = 8;
inline constexpr int kEarlyFadeBeats = 4;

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

// The songs are too far apart in speed to line up. The incoming one, at its original speed, rises while the outgoing
// one falls, and its bass waits until the outgoing song is over. The lengths depend on the beats that the songs share.
// The rise is counted in beats of the faster song, because in beats of a slower incoming song it would leave a hole:
//
// | Shared | Fall, in beats of the outgoing song | Beats before the entry | Rise, in beats of the faster song |
// | 2      | 3                                   | 1                      | 3                                 |
// | 4      | 5                                   | 1                      | 6                                 |
// | 8      | 10                                  | 2                      | 12                                |
//
// The bass always takes 1 beat of the outgoing song. Every curve has the shape of volumeRise or volumeFall. Here the
// beats are the ones that are heard, so the outgoing song counts at the speed at which it plays.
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
// Half and double tempo count as the same speed. outgoingSpeed is how many times faster than the original the outgoing
// song already plays, because inside a group it may be stretched. The incoming song follows it as it sounds, but every
// position in the plan is in samples of the original of each song. Throws std::invalid_argument when an argument is out
// of range or when the songs were analyzed at different rates.
TransitionPlan planTransition(const media::AudioAnalysis &outgoing, const media::AudioAnalysis &incoming,
                              const TransitionOptions &options = {}, double outgoingSpeed = 1);

// The same passage as in `usual`, but on the first place of the grid of kEarlyGrid where the outgoing song would start
// to change at or after `from`, in samples of its original. A Refusal when that is more than one step of the grid away.
// The number of beats is the one of `usual`: TransitionOptions::beats, or sharedBeats in a FadeTransition. The incoming
// song enters where it did, at the first of `speeds` that keeps the beats within kMaxBeatErrorMs. A FadeTransition
// keeps its own speed.
TransitionPlan planEarlier(const TransitionPlan &usual, const media::AudioAnalysis &outgoing,
                           const media::AudioAnalysis &incoming, double from, std::span<const double> speeds,
                           double outgoingSpeed = 1);

// A rise from silence to 0 dB, as points for a volume curve of the project. The gain follows sine squared, which is
// flat at both ends. The curve of the project is straight in dB between points, so this uses the fewest points that
// stay within 0.5 dB of that shape. Below -40 dB it only stays below -40 dB, because the other song covers it. Throws
// std::invalid_argument unless startBeat comes before endBeat.
std::vector<AutomationPoint> volumeRise(double startBeat, double endBeat);
// The same shape backwards, from 0 dB to silence.
std::vector<AutomationPoint> volumeFall(double startBeat, double endBeat);
} // namespace deejai::mix
