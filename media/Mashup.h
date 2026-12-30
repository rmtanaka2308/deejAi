#pragma once

#include "StemCache.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace deejai::media
{
// What to separate of a song whose voice is heard in this part: a little more on each side, so that the edges of the
// voice sound like its middle at another speed. It may pass the ends of the song. Of the base, only the part itself.
SampleRange withVoiceMargin(const SampleRange &heard, int sampleRate);

// The part of a song that is heard, in samples of its WAV. Starts on the first beat of a bar, and the end is exclusive.
struct MashupPart
{
    std::int64_t startSample = 0, endSample = 0;
    // They have at least what the part needs. See withVoiceMargin(). With those of the whole song, only the rounding of
    // the stems to 16 bits may change. Holding them keeps the cache from deleting the files meanwhile.
    std::shared_ptr<const CachedStems> stems;
    // Name of the song in UTF-8, only for the title.
    std::string songTitle;
};

// How much louder than in its own song each part gets.
struct MashupVolumes
{
    double voiceDb = 0, baseDb = 0;
};

struct MashupOptions
{
    // Only its vocals are read.
    MashupPart voice;
    // Plays at its own speed and pitch.
    MashupPart backing;
    // The WAV that the backing stems were made from. The base is this song minus its vocals, so nothing that the
    // separator failed to put in a stem is lost.
    std::filesystem::path backingSongPath;

    // What makes the voice follow the base, with the limits of StretchOptions. At this speed the voice must last as
    // long as the base, give or take 10 ms.
    double voiceSpeed = 1;
    int voiceSemitones = 0;
    // For parts that go on as loud as their songs play around the mashup. The file then has exactly these volumes, and
    // the sum may pass full scale there: it is limited where it is heard, like the sum of any two songs. Absent, the
    // voice gets the loudness of the base, and the sum fits.
    std::optional<MashupVolumes> volumes;
    // Keep the shared voice at the start and base at the end complementary to the room's 5 ms fades.
    bool bridge = false;

    // Never overwritten. Temporary files go to the same folder and are gone when the call returns.
    std::filesystem::path outputPath;

    // Never decreases, stays in [0.0, 1.0] and reaches 1.0 just before the file is published.
    std::function<void(double)> onProgress;

    // Polled before every block, and one last time before the file is published.
    std::function<bool()> isCancelled;
};

struct MashupInfo
{
    int sampleRate = 0;
    // Two unless both songs are mono.
    int channels = 0;
    // Always the length of the backing part.
    std::int64_t durationSamples = 0;
    // "Voz de X com a base de Y", the same text that is in the file.
    std::string title;
    // How much louder than in its own song each part ended up.
    double voiceVolumeDb = 0, baseVolumeDb = 0;
};

enum class MashupStatus
{
    Ok,
    Cancelled,
    Error,
};

enum class MashupErrorCode
{
    // An empty path or title, a part outside its song or its stems, a speed or pitch out of range, or parts of
    // different lengths.
    InvalidArgument,
    SourceUnreadable,
    // The songs have different sample rates, or the backing stems do not match the backing song.
    SourceMismatch,
    // Nobody sings in this part, so there is no mashup to hear.
    SilentVoice,
    // Without its vocals, nothing is left of the backing part.
    SilentBacking,
    OutputAlreadyExists,
    WriteFailed,
    InternalError,
};

struct MashupError
{
    MashupErrorCode code = MashupErrorCode::InternalError;
    // For the log. The person never sees it.
    std::string message;
};

struct MashupResult
{
    MashupStatus status = MashupStatus::Error;
    std::optional<MashupInfo> info;
    std::optional<MashupError> error;
};

// Writes a WAV with the voice of one song over the base of another (RF-40, ADR 0016). It chooses nothing: the parts,
// the speed and the pitch come from mix::suggestMashups. Unless the volumes come too, the voice gets the loudness of
// the base, but is never raised by more than kMaxLoudnessGainDb. The base keeps its volume, unless the sum would pass
// full scale: then both are turned down together by one fixed gain. Reads and writes in blocks, so memory grows neither
// with the songs nor with the parts. The output appears atomically, and cancelling or failing leaves nothing behind.
// Never throws, and must never be called on the audio thread.
MashupResult renderMashup(const MashupOptions &options);

// How loud the voice of a song is alone, for whoever chooses a part where somebody sings. In the windows of
// KeyEnergyAnalysis::energy that the stems have whole, and as loud as in the song, whatever the cache did to them.
// Empty when it was cancelled or the vocals could not be read. Works in a temporary folder inside `folder`, which is
// gone when the call returns. Never throws, and must never be called on the audio thread.
std::vector<EnergyPoint> measureVocals(const CachedStems &stems, const std::filesystem::path &folder,
                                       const std::function<bool()> &isCancelled);
} // namespace deejai::media
