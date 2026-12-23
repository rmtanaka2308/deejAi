#pragma once

#include "PlatformFile.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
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

// Streams the mono or stereo 32-bit float WAV and RF64 files that WavWriter writes.
class WavReader
{
  public:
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

    // Fills exactly frameCount interleaved frames, with silence past the end of the song. Samples that are not
    // finite, or too large to be sound, also become silence.
    bool readInterleaved(float *destination, std::size_t frameCount, std::string &errorMessage);

  private:
    WavOpenStatus parseHeader(std::string &errorMessage);
    bool readExactly(void *destination, std::size_t size, std::string &errorMessage);

    SourceFile file_;
    std::vector<float> block_;
    std::size_t blockPosition_ = 0;
    std::size_t blockSize_ = 0;
    std::int64_t remaining_ = 0;
    std::int64_t frames_ = 0;
    int sampleRate_ = 0;
    int channels_ = 0;
};
} // namespace deejai::media::detail
