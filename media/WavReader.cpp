#include "WavReader.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace deejai::media::detail
{
namespace
{
// 120 dB above full scale. Anything louder is damage, and squaring it could overflow a float.
constexpr float kLargestSample = 1e6f;
constexpr std::uint16_t kWaveFormatIeeeFloat = 3;

template <typename T> T readLe(const std::uint8_t *bytes) noexcept
{
    T value{};
    std::memcpy(&value, bytes, sizeof(T)); // WavWriter already requires a little-endian machine.
    return value;
}

bool hasTag(const std::uint8_t *bytes, const char (&tag)[5]) noexcept
{
    return std::memcmp(bytes, tag, 4) == 0;
}
} // namespace

WavOpenStatus WavReader::open(const std::filesystem::path &path, std::size_t blockFrames, std::string &errorMessage)
{
    if (!file_.open(path, errorMessage))
        return WavOpenStatus::CannotOpen;
    const auto status = parseHeader(errorMessage);
    if (status == WavOpenStatus::Ok)
        block_.resize(std::max<std::size_t>(blockFrames, 1) * static_cast<std::size_t>(channels_));
    return status;
}

WavOpenStatus WavReader::parseHeader(std::string &errorMessage)
{
    std::array<std::uint8_t, 12> riff{};
    if (!readExactly(riff.data(), riff.size(), errorMessage) || !hasTag(riff.data() + 8, "WAVE") ||
        !(hasTag(riff.data(), "RIFF") || hasTag(riff.data(), "RF64")))
    {
        errorMessage = "Source is not a WAV file";
        return WavOpenStatus::Unsupported;
    }
    const bool rf64 = hasTag(riff.data(), "RF64");

    std::uint64_t position = riff.size();
    std::uint64_t rf64DataSize = 0;
    for (;;)
    {
        std::array<std::uint8_t, 8> chunk{};
        if (!readExactly(chunk.data(), chunk.size(), errorMessage))
            break;
        position += chunk.size();
        const std::uint64_t size = readLe<std::uint32_t>(chunk.data() + 4);

        if (hasTag(chunk.data(), "data"))
        {
            const auto dataSize = rf64 ? rf64DataSize : size;
            const auto bytesPerFrame = static_cast<std::uint64_t>(channels_) * sizeof(float);
            if (bytesPerFrame == 0)
                break;
            if (dataSize % bytesPerFrame != 0 || dataSize > file_.size() - position)
            {
                errorMessage = "WAV file has less audio than its header declares";
                return WavOpenStatus::Corrupted;
            }
            frames_ = remaining_ = static_cast<std::int64_t>(dataSize / bytesPerFrame);
            return WavOpenStatus::Ok;
        }

        const bool isFormat = hasTag(chunk.data(), "fmt ");
        if (isFormat || (rf64 && hasTag(chunk.data(), "ds64")))
        {
            std::array<std::uint8_t, 16> body{};
            if (size < body.size() || !readExactly(body.data(), body.size(), errorMessage))
                break;
            if (!isFormat)
                rf64DataSize = readLe<std::uint64_t>(body.data() + 8);
            else
            {
                channels_ = readLe<std::uint16_t>(body.data() + 2);
                sampleRate_ = static_cast<int>(readLe<std::uint32_t>(body.data() + 4));
                const int bits = readLe<std::uint16_t>(body.data() + 14);
                if (readLe<std::uint16_t>(body.data()) != kWaveFormatIeeeFloat || bits != 32 || channels_ < 1 ||
                    channels_ > 2)
                {
                    errorMessage = "Source is not a mono or stereo 32-bit float WAV";
                    return WavOpenStatus::Unsupported;
                }
            }
        }

        position += size + (size & 1U); // chunks are padded to an even size
        std::int64_t reached = 0;
        if (position > file_.size() ||
            !file_.seek(static_cast<std::int64_t>(position), SEEK_SET, reached, errorMessage))
            break;
    }
    errorMessage = "WAV header is damaged or incomplete";
    return WavOpenStatus::Corrupted;
}

bool WavReader::readInterleaved(float *destination, std::size_t frameCount, std::string &errorMessage)
{
    std::size_t wanted = frameCount * static_cast<std::size_t>(channels_);
    while (wanted > 0)
    {
        if (blockPosition_ == blockSize_)
        {
            const auto next = std::min(remaining_, static_cast<std::int64_t>(block_.size()) / channels_);
            if (next == 0)
            {
                std::fill_n(destination, wanted, 0.0f);
                return true;
            }
            blockSize_ = static_cast<std::size_t>(next * channels_);
            blockPosition_ = 0;
            if (!readExactly(block_.data(), blockSize_ * sizeof(float), errorMessage))
                return false;
            remaining_ -= next;
        }
        const auto count = std::min(wanted, blockSize_ - blockPosition_);
        const float *source = block_.data() + blockPosition_;
        for (std::size_t i = 0; i < count; ++i)
            destination[i] = std::abs(source[i]) <= kLargestSample ? source[i] : 0.0f; // also false for NaN
        destination += count;
        blockPosition_ += count;
        wanted -= count;
    }
    return true;
}

bool WavReader::readExactly(void *destination, std::size_t size, std::string &errorMessage)
{
    auto *cursor = static_cast<std::uint8_t *>(destination);
    while (size > 0)
    {
        std::size_t got = 0;
        if (!file_.read(cursor, size, got, errorMessage))
            return false;
        if (got == 0)
        {
            errorMessage = "Source file ended early";
            return false;
        }
        cursor += got;
        size -= got;
    }
    return true;
}
} // namespace deejai::media::detail
