#pragma once

#include "KeyEnergyAnalysis.h"
#include "StemSeparator.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace deejai::media
{
// What to separate of a song of this length for whoever asks for this part of it, which may pass the ends of the song.
// Empty for the whole song, also when that is what the part has of it. When the part has nothing of the song, the
// length of the answer is 0 or less.
std::optional<SampleRange> partOfSong(const std::optional<SampleRange> &asked, std::int64_t durationSamples);

// What someone asked for and that waits for its turn.
struct WaitingStems
{
    // The WAV of the song.
    std::filesystem::path sourcePath;
    // As partOfSong() answers.
    std::optional<SampleRange> part = std::nullopt;
};

struct StemCacheOptions
{
    // The WAV of an imported song. The cache goes by its content, never by its path.
    std::filesystem::path sourcePath;

    // Created when missing. Anyone may delete it at any time: what is missing is made again.
    std::filesystem::path cacheDirectory;

    std::shared_ptr<StemSeparator> separator;

    // Size that the stems of all songs together may take. Those in use stay even when they alone are larger.
    std::uint64_t maxCacheBytes = 0;

    // Never decreases, stays in [0.0, 1.0] and reaches 1.0 only on success.
    std::function<void(double)> onProgress;

    std::function<bool()> isCancelled;

    // Other songs that someone asked for and that wait for their turn. The stems that serve them do not leave to make
    // room. Called on the thread of this call, and only when something may have to leave. It is asked again until the
    // list has nothing new, with the caches locked, so it has to answer from memory and must not call a cache.
    std::function<std::vector<WaitingStems>()> waitingSongs = nullptr;

    // Only gives stems that are ready. Without them, the answer is NotReady: nothing was separated, and no song left.
    // What an interrupted separation left half made is still cleaned.
    bool onlyReady = false;

    // Only this part of the song, which takes less time. It may pass the ends of the song, where there is nothing to
    // separate. The answer may have more than that, when a larger part or the whole song is ready. Without it, the
    // whole song.
    std::optional<SampleRange> part = std::nullopt;
};

struct CachedStems
{
    // 16-bit FLAC, in the order of Stem, with the rate and channels of the song. Without a part, they have the length
    // of the song, and sample n of each one is the sound of sample n of the song.
    std::array<std::filesystem::path, kStemCount> files;
    int sampleRate = 0;
    int channels = 0;
    std::int64_t durationSamples = 0;
    // A stem may be louder than what 16 bits can hold, even when the song is not. All four were then turned down by
    // this much, 0 or less, so that they still add up to the song. Whoever plays or measures them takes it away first,
    // because it depends on all that was separated together: a part and its whole song may have different ones.
    double gainDb = 0;
    // What the files have, when it is not the whole song. Sample n of each one is then the sound of sample
    // part->startSample + n of the song, and durationSamples is still the length of the whole song.
    std::optional<SampleRange> part = std::nullopt;
    // How loud the voice is alone. See measureVocals(). Only ProjectStems measures it, and it is empty when nobody did.
    std::vector<EnergyPoint> vocals{};

    // What the files have, in samples of the song.
    SampleRange range() const noexcept
    {
        return part.value_or(SampleRange{0, durationSamples});
    }
};

enum class StemStatus
{
    Ok,
    Cancelled,
    Error,
};

enum class StemErrorCode
{
    InvalidArgument,
    SourceUnreadable,
    // Another program changed the song while it was being separated.
    SourceChanged,
    SeparatorUnavailable,
    // The separator only needs its model, which can be downloaded.
    ModelMissing,
    // The separator came with another version of the app, and does not know what this one asks for.
    SeparatorOtherVersion,
    // It gave up, or what it wrote does not have the length, rate or channels of the song, or cannot be sound.
    SeparatorFailed,
    WriteFailed,
    // The separator cannot use the disk of the cache.
    UnsupportedDisk,
    NoMemory,
    // Only with onlyReady.
    NotReady,
    InternalError,
};

struct StemError
{
    StemErrorCode code = StemErrorCode::InternalError;
    std::string message;
};

struct StemCacheResult
{
    StemStatus status = StemStatus::Error;

    // While any copy of this pointer exists, no call in this process deletes or changes the files. Never drop the last
    // copy on the audio thread.
    std::shared_ptr<const CachedStems> stems;

    std::optional<StemError> error;

    // True when the stems were already there and the separator did not run.
    bool reused = false;

    // Size of the stems of all songs after the cleaning.
    std::uint64_t cacheBytes = 0;
};

// Gives the four stems of an imported song, separating it only when the cache does not have them whole and made by this
// separator. They appear in the folder all at once, in <SHA-256 of the WAV>/, or not at all. Then deletes the songs
// used the longest ago until the rest fits in the limit. It also deletes them before separating, as few as it can, when
// the disk has no space for the work, and none when that would not be enough. Calls may overlap, on the same folder and
// even for the same song. Never throws, and must never be called on the audio thread.
//
// Each part of a song is kept by itself, in <SHA-256 of the WAV>-<startSample>-<endSample>/, and leaves by itself. It
// is never taken for the whole song. It only serves who wants something inside it.
//
// The person may keep files of their own in the same place. Only a folder that has one of these names and nothing else
// than what the cache writes ever leaves, and only such folders count in the limit.
StemCacheResult prepareStems(const StemCacheOptions &options);

// The name of the folder in the cache with the stems of this WAV, which it reads whole. Numbers may follow it: those of
// a part, and one more when an old folder holds the name, as in <name>-2 or <name>-<startSample>-<endSample>-2. See
// readStemsFolderName(). Empty when the WAV cannot be read. Never throws.
std::optional<std::string> stemsFolderOf(const std::filesystem::path &wav);
} // namespace deejai::media
