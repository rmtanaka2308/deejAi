#pragma once

#include "AudioAnalysis.h"
#include "ProjectModel.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace deejai::mix
{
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
// Ties follow the input order of the voice, then the backing.
std::vector<MashupSuggestion> suggestMashups(std::span<const MashupSong> songs);
} // namespace deejai::mix
