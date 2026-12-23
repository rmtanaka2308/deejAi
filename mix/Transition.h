#pragma once

#include "AudioAnalysis.h"

#include <cstdint>
#include <optional>
#include <span>
#include <variant>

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
    // Only for songs too far apart in speed to play together. From 1 to beats, in beats of the song that fades.
    int fadeOutBeats = 8;
    int fadeInBeats = 4;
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

// The songs are too far apart in speed, so one fades out and the other fades in after it. Both play at their original
// speed and never together.
struct FadeTransition
{
    // The outgoing song fades over the last beats of a block and is silent from outgoingEnd on, which is where the
    // incoming song starts. In samples of the outgoing song.
    double outgoingFadeStart = 0, outgoingEnd = 0;
    // First beat of a block, where the incoming song starts to play and to fade in, and the length of that fade. In
    // samples of the incoming song.
    std::int64_t incomingStart = 0;
    double incomingFade = 0;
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
                              const TransitionOptions &options = {});
} // namespace deejai::mix
