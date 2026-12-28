#pragma once

#include "Loudness.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <utility>

namespace deejai::media
{
// Range of the rates that decodeToWav reads and writes, in Hz.
inline constexpr int kMinSampleRate = 1000;
inline constexpr int kMaxSampleRate = 768000;

enum class DecodeStatus
{
    Ok,
    Cancelled,
    Error,
};

enum class DecodeErrorCode
{
    InvalidArgument,
    FileNotFoundOrAccess,
    UnsupportedFormat,
    NoAudioStream,
    CorruptedData,
    OutputAlreadyExists,
    WriteFailed,
    InternalError,
};

struct DecodeError
{
    DecodeErrorCode code = DecodeErrorCode::InternalError;
    std::string message;
};

struct DecodeOptions
{
    std::filesystem::path sourcePath;
    std::filesystem::path outputPath;
    int targetSampleRate = 48000;

    // Called with progress in [0.0, 1.0] only when the source duration is known.
    std::function<void(double)> onProgress;

    // Polled frequently during I/O, demuxing, decoding, resampling, and hashing.
    std::function<bool()> isCancelled;

    // For an output that the caller deletes or can make again. Nobody waits for the disk to confirm it, so a power cut
    // may lose or damage it.
    bool rebuildable = false;
};

struct DecodedMediaInfo
{
    int sampleRate = 0;
    int channels = 0;
    std::int64_t durationSamples = 0;
    // Of the whole WAV.
    Loudness loudness;
    // What comes before this sample is silence. 0 also for a file without any sound.
    std::int64_t firstSoundSample = 0;

    int sourceSampleRate = 0;
    int sourceChannels = 0;
    std::string codecName;
    std::string title;
    std::string artist;

    // Lowercase 64-character hex SHA-256 of the raw source file bytes.
    std::string sourceSha256;

    // Non-fatal recovery count (corrupt packets replaced with silence, or truncation).
    std::uint64_t warningCount = 0;
    std::string warningSummary;
    bool truncated = false;
    bool usedRf64 = false;
};

struct DecodeResult
{
    DecodeStatus status = DecodeStatus::Error;
    std::optional<DecodedMediaInfo> info;
    std::optional<DecodeError> error;

    bool ok() const noexcept
    {
        return status == DecodeStatus::Ok;
    }

    bool cancelled() const noexcept
    {
        return status == DecodeStatus::Cancelled;
    }

    static DecodeResult success(DecodedMediaInfo decodedInfo)
    {
        return {DecodeStatus::Ok, std::move(decodedInfo), std::nullopt};
    }

    static DecodeResult cancelledResult()
    {
        return {DecodeStatus::Cancelled, std::nullopt, std::nullopt};
    }

    static DecodeResult failure(DecodeErrorCode code, std::string message)
    {
        return {DecodeStatus::Error, std::nullopt, DecodeError{code, std::move(message)}};
    }
};

// Opens any audio or video file readable by FFmpeg, extracts the primary audio
// stream, resamples/downmixes it to 32-bit IEEE float PCM at targetSampleRate,
// and writes it atomically to outputPath without overwriting an existing file.
// Must never be called on the real-time audio thread.
DecodeResult decodeToWav(const DecodeOptions &options);
} // namespace deejai::media
