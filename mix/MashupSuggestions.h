#pragma once

#include "AudioAnalysis.h"
#include "ProjectModel.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace deejai::mix
{
// Both excerpts of a mashup last at least this long in their files.
inline constexpr int kMinMashupSeconds = 20;
// What each song plays by itself before or after a mashup that joins it to another one, or it would only be heard in
// transitions. To be tuned by listening.
inline constexpr double kMinAloneSeconds = 8;

struct MashupSong
{
    Id mediaId;
    // Borrowed for this call. Null until the analysis is ready.
    const media::AudioAnalysis *analysis = nullptr;
};

// Here it starts on a downbeat and ends on a beat. On the beat itself, not on its 20 ms mark.
using deejai::MashupExcerpt;

struct MashupReason
{
    // The base plays unchanged. Count half or double tempo once before applying
    // the same kMinSpeed and kMaxSpeed as transitions (ADR 0009, ±6% by ear).
    double voiceSpeed = 1;
    int voiceSemitones = 0;
    bool sameKey = false; // Before shifting. Compatible keys can differ.
    std::string text;
    // How alike the notes of the two excerpts are, bar by bar and with the voice already shifted: 1 when they are the
    // same, about 0 when they have nothing to do with each other, and less when they avoid each other. Absent when
    // hardly any bar has clear notes.
    std::optional<double> chords{};

    bool operator==(const MashupReason &) const = default;
};

struct MashupSuggestion
{
    MashupExcerpt voice, backing;
    MashupReason reason;
    double score = 0; // Ranking only, never shown.

    bool operator==(const MashupSuggestion &) const = default;
};

// The keys fit, but the notes that sound together in these excerpts mostly do not (#137). The person may still like it.
bool chordsClash(const MashupReason &reason);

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
    // Of one song, only in matchBridge(): it has no place to change to the mashup, or from it.
    NoPlace,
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

// By how many semitones the voice of a song moves over the base of another, or nothing when their tempos or keys keep
// them apart. It takes no time, but does not look for the excerpts, so the two may still not fit.
std::optional<int> voiceShift(const media::AudioAnalysis &voice, const media::AudioAnalysis &backing);

// How far an excerpt is from what the voice of a bridge should be. 0 is as good as it gets, and absent is out of
// question.
using VoiceCost = std::function<std::optional<double>(const MashupExcerpt &)>;

// What the person asks of the voice of a bridge. Without anything, the app chooses.
struct BridgeLimits
{
    // The voice ends here or sooner, in samples of its file.
    std::optional<std::int64_t> voiceUntil{};
    // The shortest mashup that will do, close to kMinMashupSeconds, instead of the usual length.
    bool isShort = false;
};

// The mashup that plays between two songs in a row (RF-40, RF-39, #536): the voice of the first one goes on over the
// base of the second one, which then goes on from there. Two songs fit as in matchMashup(), but the excerpts are
// others. The voice is the one of lowest cost and, among those, the closest to the end of its song. The base is the
// closest to the start of its own. Neither is much quieter than the loudest one, and each song also plays alone.
//
// With `voiceUntil`, the voice ends as close to that point as it can: each second between the two costs half as much as
// one where nobody sings. That part of the song may be a quiet one, because the person chose it.
std::variant<MashupSuggestion, MashupRefusal> matchBridge(const MashupSong &voice, const MashupSong &backing,
                                                          const VoiceCost &cost, const BridgeLimits &limits = {});

// The cost of an excerpt once the voice is separated: for how many seconds nobody sings, beyond the usual rests.
// `vocals` has the level of the voice alone, in the same windows as the analysis of the song. Absent when hardly
// anybody sings, or when `vocals` does not have the whole excerpt.
std::optional<double> missingVoice(const MashupExcerpt &excerpt, std::span<const media::EnergyPoint> vocals,
                                   const media::AudioAnalysis &song);
} // namespace deejai::mix
