#pragma once

#include "ProjectModel.h"
#include "StemCache.h"
#include "TimeStretch.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>

namespace deejai::media
{
struct StretchCacheOptions
{
    // The WAV of an imported song. The cache goes by its content, never by its path.
    std::filesystem::path sourcePath;

    // Created when missing. Anyone may delete it at any time: what is missing is made again.
    std::filesystem::path cacheDirectory;

    // The same as in StretchOptions. At a ratio of 1 with its own pitch and all its parts at 0 dB, play the source
    // itself: a copy of it would only take space.
    double speedRatio = 1.0;
    int projectSampleRate = 48000;

    // Size that all stretched files together may take. Files in use do not make the preparation fail when they alone
    // are larger: see StretchCacheResult::cacheBytes.
    std::uint64_t maxCacheBytes = 0;

    // Never decreases, stays in [0.0, 1.0] and reaches 1.0 only on success.
    std::function<void(double)> onProgress;

    // Polled before every block that is read or stretched, and one last time before the file is published.
    std::function<bool()> isCancelled;

    // The same as in StretchOptions.
    int pitchSemitones = 0;

    // The volume of each part along the song, as in Clip::stemLevels, in samples of the source. When every part stays
    // at 0 dB, the file is the same as without them.
    StemLevels stemLevels{};

    // Of the source, with at least all that is not at 0 dB. Only read to make a file, so one that is ready is found
    // without them. The cache does not tell apart the stems of two versions of the separator.
    std::shared_ptr<const CachedStems> stems = nullptr;
};

struct CachedStretch
{
    std::filesystem::path path;
    std::int64_t durationSamples = 0;
};

struct StretchCacheResult
{
    StretchStatus status = StretchStatus::Error;

    // This is how the caller says that a file is in use. While any copy of this pointer exists, no call in this process
    // deletes or changes the file, so keep one from now until the engine has let go of the file. Never drop the last
    // copy on the audio thread.
    std::shared_ptr<const CachedStretch> file;

    std::optional<StretchError> error;

    // True when the song was already there and nothing was stretched.
    bool reused = false;

    // Size of all stretched files after the cleaning. Above maxCacheBytes when what is in use does not fit in it.
    std::uint64_t cacheBytes = 0;
};

// Gives the path of an imported song at another speed, pitch or volume of its parts, making it only when the cache does
// not have it whole. Then deletes the files used the longest ago until the rest fits in the limit. Calls may overlap,
// on the same folder and even for the same song. Never throws: an exception from a callback ends the preparation with
// InternalError. Must never be called on the audio thread.
StretchCacheResult prepareStretchedWav(const StretchCacheOptions &options);
} // namespace deejai::media
