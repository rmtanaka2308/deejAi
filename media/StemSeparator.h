#pragma once

#include "SampleRange.h"

#include <array>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace deejai::media
{
enum class Stem
{
    Vocals,
    Drums,
    Bass,
    Other,
};

inline constexpr std::size_t kStemCount = 4;
// In the order of Stem. The files of the cache and its manifest use these names.
inline constexpr std::array<std::string_view, kStemCount> kStemNames{"vocals", "drums", "bass", "other"};

// What makes the stems of one separator different from those of another. The cache redoes a song when the model or the
// version changes. Both are printable ASCII without quotes or backslashes.
struct SeparatorIdentity
{
    std::string model;
    // Raise it for everything that changes the sound: other weights, other settings, another way to join the pieces.
    std::string version;
    // The only rate that the model works at. Whoever calls it converts the song to this rate and the stems back.
    int sampleRate = 44100;
};

struct SeparationRequest
{
    // A 32-bit float WAV, mono or stereo, at the rate of the identity. Read only.
    std::filesystem::path input;

    // Where each stem goes, in the order of Stem. The files do not exist yet and the folder does. Each one must be a
    // 32-bit float WAV with the same rate and channels as the input. Without a part, it also has the same number of
    // frames, and frame n of a stem must be the sound of frame n of the input: any delay of the model is removed before
    // writing. Values above 1 are fine.
    // Temporary files may be in that folder during the work, but are gone when separate() returns, also after an error
    // or a cancellation, and no file is still open. The caller then deletes the folder, and only takes the four stems.
    std::array<std::filesystem::path, kStemCount> outputs;

    // From 0 to 1, in any thread that separate() waits for. The caller ignores a step back.
    std::function<void(double)> onProgress;

    // Poll it at least every 200 ms, and return Cancelled soon after it becomes true.
    std::function<bool()> isCancelled;

    // Only these frames of the input, all of them inside it, which takes less time. Each stem then has only them, and
    // they must sound as they do when the whole input is separated. Without it, all of the input.
    std::optional<SampleRange> part = std::nullopt;
};

enum class SeparationStatus
{
    Ok,
    Cancelled,
    Error,
};

enum class SeparationErrorCode
{
    // Something it needs is not on this computer, or cannot be opened. Bringing the model again does not help.
    Unavailable,
    // Only the model is missing, or what was in its place was something else, and is gone.
    ModelMissing,
    // It came with another version of the app, and does not know something that this one asks for.
    OtherVersion,
    // An output could not be written, most likely because the disk is full.
    WriteFailed,
    // The disk of the outputs is of a kind that the separator cannot use. Making room in it does not help.
    UnsupportedDisk,
    NoMemory,
    Failed,
};

struct SeparationError
{
    SeparationErrorCode code = SeparationErrorCode::Failed;
    // For the log. The person never sees it.
    std::string message;
};

struct SeparationResult
{
    SeparationStatus status = SeparationStatus::Error;
    std::optional<SeparationError> error;
};

// Splits a song in four. Nothing outside the implementation knows which model it is, nor whether it runs here, in
// another process or in another computer.
class StemSeparator
{
  public:
    virtual ~StemSeparator() = default;

    // Always the same answer, right away and from any thread, even when separate() would say Unavailable: stems that
    // are ready can be used without the model.
    virtual SeparatorIdentity identity() const = 0;

    // Why separate() could not even start, asked before anything is given up for it. May read the whole model, so it
    // calls poll all along, which may throw to stop.
    virtual std::optional<SeparationError> missing([[maybe_unused]] const std::function<void()> &poll) const
    {
        return {};
    }

    // Takes minutes. Runs on a low-priority thread, never on the audio thread. The app runs one at a time.
    virtual SeparationResult separate(const SeparationRequest &request) = 0;
};
} // namespace deejai::media
