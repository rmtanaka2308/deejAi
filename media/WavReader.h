#pragma once

#include "PlatformFile.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace deejai::media::detail
{
enum class WavOpenStatus
{
    Ok,
    CannotOpen,
    Unsupported,
    Corrupted,
};

// Streams the mono or stereo 32-bit float WAV and RF64 files that WavWriter writes. Damaged samples, which are not
// finite or too large to be sound, come out as silence, so that the time stretch and the analysis hear the same song.
class WavReader
{
  public:
    using ByteSink = std::function<void(std::span<const std::uint8_t>)>;

    // The sink receives every byte of the file as it is, once and in order, up to the size that it had when it was
    // opened, if the song is read to the end and readRest() is called. It may throw to stop the reading.
    explicit WavReader(ByteSink sink = {}) : sink_(std::move(sink))
    {
    }

    // Receives the samples of each block that is read, interleaved, with the position of the first frame in the song,
    // and may change them before anyone else sees them. The sink still gets the bytes of the file. May throw to stop
    // the reading.
    void setEdit(std::function<void(std::int64_t, std::span<float>)> edit)
    {
        edit_ = std::move(edit);
    }

    // blockFrames is how much is read from the disk at a time.
    WavOpenStatus open(const std::filesystem::path &path, std::size_t blockFrames, std::string &errorMessage);

    int sampleRate() const noexcept
    {
        return sampleRate_;
    }

    int channels() const noexcept
    {
        return channels_;
    }

    std::int64_t frames() const noexcept
    {
        return frames_;
    }

    // Passes over the next frames without reading them, or to the end of the song. Call it before any reading.
    bool skipFrames(std::int64_t frameCount, std::string &errorMessage);

    // Fills exactly frameCount interleaved frames, with silence past the end of the song.
    bool readInterleaved(float *destination, std::size_t frameCount, std::string &errorMessage);

    // Reads the next interleaved frames. The block is empty at the end of the song and valid until the next call. Do
    // not mix with readInterleaved.
    bool nextBlock(std::span<const float> &block, std::string &errorMessage);

    // Reads what the file has after the song.
    bool readRest(std::string &errorMessage);

    // True when the last failure came from the disk, and not from what is in the file.
    bool diskFailed() const noexcept
    {
        return diskFailed_;
    }

    // True when some sample that was already read was damaged and came out as silence.
    bool damaged() const noexcept
    {
        return damaged_;
    }

  private:
    WavOpenStatus parseHeader(std::string &errorMessage);
    bool readExactly(void *destination, std::size_t size, std::string &errorMessage);
    bool skip(std::uint64_t size, std::string &errorMessage);

    ByteSink sink_;
    std::function<void(std::int64_t, std::span<float>)> edit_;
    SourceFile file_;
    std::uint64_t position_ = 0; // never past the size that the file had when it was opened
    bool diskFailed_ = false;
    bool damaged_ = false;
    std::vector<float> block_;
    std::span<const float> pending_; // the part of block_ that readInterleaved has not delivered yet
    std::int64_t remaining_ = 0;
    std::int64_t frames_ = 0;
    int sampleRate_ = 0;
    int channels_ = 0;
};
} // namespace deejai::media::detail
