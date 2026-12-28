#pragma once

#include "AudioAnalysis.h"
#include "ProjectModel.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace deejai::mix
{
// Both excerpts of a mashup last at least this long in their files.
inline constexpr int kMinMashupSeconds = 20;

struct MashupSong
{
    Id mediaId;
    // Borrowed for this call. Null until the analysis is ready.
    const media::AudioAnalysis *analysis = nullptr;
};

struct MashupExcerpt
{
    Id mediaId;
    // Samples of the original, from a downbeat to the exclusive end. On the beat itself, not on its 20 ms mark.
    std::int64_t startSample = 0, endSample = 0;

    bool operator==(const MashupExcerpt &) const = default;
};

struct MashupReason
{
    // The base plays unchanged. Count half or double tempo once before applying
    // the same kMinSpeed and kMaxSpeed as transitions (ADR 0009, ±6% by ear).
    double voiceSpeed = 1;
    int voiceSemitones = 0;
    bool sameKey = false; // Before shifting. Compatible keys can differ.
    std::string text;

    bool operator==(const MashupReason &) const = default;
};

struct MashupSuggestion
{
    MashupExcerpt voice, backing;
    MashupReason reason;
    double score = 0; // Ranking only, never shown.

    bool operator==(const MashupSuggestion &) const = default;
};

// Pure preselection (RF-40). Both directions compete independently. Each round
// takes the highest scores first, deferring repeated songs to the next round.
// Ties follow the input order of the voice, then the backing. Whoever shows only the first ones asks for no more than
// that, because hundreds of songs make tens of thousands of pairs.
std::vector<MashupSuggestion> suggestMashups(std::span<const MashupSong> songs,
                                             std::size_t limit = std::numeric_limits<std::size_t>::max());

// Why the voice of a song does not go over the base of another.
enum class MashupObstacle
{
    SameSong,
    // Of one song alone, which then goes with no other.
    NoSteadyBeat,
    NoKey,
    // It has no kMinMashupSeconds in a row on a steady beat.
    TooShort,
    // Of the two together.
    SpeedsTooFar,
    KeysClash,
    // No excerpt of the voice lasts as long as one of the base.
    LengthsDiffer,
};

struct MashupRefusal
{
    MashupObstacle obstacle = MashupObstacle::SameSong;
    // The song that has it. Empty when it is of the two.
    Id mediaId{};

    bool operator==(const MashupRefusal &) const = default;
};

// What suggestMashups() answers about two songs that someone chose, or why it leaves them out. Both must be analyzed.
std::variant<MashupSuggestion, MashupRefusal> matchMashup(const MashupSong &voice, const MashupSong &backing);
} // namespace deejai::mix
