#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <utility>

namespace deejai::media
{
// Accepted speed ratios, both ends included. Once half and double tempo count as the same speed, any two songs
// are at most sqrt(2) apart, so this range covers every pair worth mixing. A ratio outside it usually means a
// tempo detected at half or double speed, and an error is better than a badly smeared song.
inline constexpr double kMinSpeedRatio = 2.0 / 3.0;
inline constexpr double kMaxSpeedRatio = 3.0 / 2.0;

// Farthest a song may be moved from its own key, up or down. Beyond this, voices stop sounding natural.
inline constexpr int kMaxPitchSemitones = 2;

enum class StretchStatus
{
    Ok,
    Cancelled,
    Error,
};

enum class StretchErrorCode
{
    InvalidArgument,      // empty path, or project sample rate outside 8000 to 192000 Hz
    RatioOutOfRange,      // not finite, or outside [kMinSpeedRatio, kMaxSpeedRatio]
    PitchOutOfRange,      // outside [-kMaxPitchSemitones, kMaxPitchSemitones]
    FileNotFoundOrAccess, // the source cannot be opened or read
    UnsupportedFormat,    // not a mono or stereo 32-bit float WAV/RF64, which is what decodeToWav() writes
    SampleRateMismatch,   // the source is not at the project sample rate
    CorruptedData,        // broken header, less audio than declared, or no audio at all
    SourceChanged,        // another program changed the source while it was being read; only the cache checks this
    OutputAlreadyExists,
    WriteFailed,
    // Only the cache gives these three.
    StemsMissing,    // the volume of a part changes where there are no stems
    StemsUnreadable, // damaged, deleted or of another song
    NoMemory,
    InternalError,
};

struct StretchError
{
    StretchErrorCode code = StretchErrorCode::InternalError;
    std::string message;
};

struct StretchOptions
{
    std::filesystem::path sourcePath;
    std::filesystem::path outputPath;

    // Playback speed: 2 would be twice as fast. Use speedRatioForBpm() to go from one tempo to another.
    double speedRatio = 1.0;

    // Must match the source: importing already converts every song to the project sample rate.
    int projectSampleRate = 48000;

    // Never decreases, stays in [0.0, 1.0] and reaches 1.0 just before the file is published.
    std::function<void(double)> onProgress;

    // Polled before every 30 ms of audio, before the final flush to disk, which cannot be interrupted, and one last
    // time before the file is published.
    std::function<bool()> isCancelled;

    // How far to move the song from its own key. It never changes where the beats land.
    int pitchSemitones = 0;

    // For an output that the caller deletes or can make again. Nobody waits for the disk to confirm it, so a power cut
    // may lose or damage it.
    bool rebuildable = false;
};

struct StretchedAudioInfo
{
    int sampleRate = 0;
    int channels = 0;
    std::int64_t sourceSamples = 0;   // frames read
    std::int64_t durationSamples = 0; // frames written, always stretchedLength(sourceSamples, speedRatio)
    bool usedRf64 = false;
};

struct StretchResult
{
    StretchStatus status = StretchStatus::Error;
    std::optional<StretchedAudioInfo> info;
    std::optional<StretchError> error;

    bool ok() const noexcept
    {
        return status == StretchStatus::Ok;
    }

    bool cancelled() const noexcept
    {
        return status == StretchStatus::Cancelled;
    }

    static StretchResult success(StretchedAudioInfo stretchedInfo)
    {
        return {StretchStatus::Ok, std::move(stretchedInfo), std::nullopt};
    }

    static StretchResult cancelledResult()
    {
        return {StretchStatus::Cancelled, std::nullopt, std::nullopt};
    }

    static StretchResult failure(StretchErrorCode code, std::string message)
    {
        return {StretchStatus::Error, std::nullopt, StretchError{code, std::move(message)}};
    }
};

// Speed that makes a song at sourceBpm play at targetBpm.
constexpr double speedRatioForBpm(double sourceBpm, double targetBpm) noexcept
{
    return targetBpm / sourceBpm;
}

// Exact length of the stretched song: sourceSamples / speedRatio rounded to the nearest frame, and at least one
// frame when the source has any. Expects a ratio in the accepted range.
std::int64_t stretchedLength(std::int64_t sourceSamples, double speedRatio) noexcept;

// Changes the speed of an imported song, and its pitch only by the semitones asked, and writes a new WAV that plays as
// plain audio. Source frame n lands on output frame n / speedRatio from the first beat to the last. Reads, processes
// and writes as a stream, so memory does not grow with the song. A ratio of exactly 1 with the same pitch copies the
// samples unchanged. Samples that are not finite, or over 120 dB above full scale, are damage and become silence at any
// ratio, because a single one would spoil the rest of the song inside the stretcher. The output appears atomically,
// never replaces an existing file, and cancelling or failing leaves nothing behind. The same input always gives the
// same samples on the same build. Must never be called on the audio thread.
StretchResult stretchWav(const StretchOptions &options);
} // namespace deejai::media
