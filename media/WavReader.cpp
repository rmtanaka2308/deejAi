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
// WavWriter puts two chunks before the audio. A file made only of empty chunks would take minutes to walk.
constexpr int kMaxHeaderChunks = 1000;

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

    std::uint64_t rf64DataSize = 0;
    for (int chunks = 0; chunks < kMaxHeaderChunks; ++chunks)
    {
        std::array<std::uint8_t, 8> chunk{};
        if (!readExactly(chunk.data(), chunk.size(), errorMessage))
            break;
        const std::uint64_t size = readLe<std::uint32_t>(chunk.data() + 4);

        if (hasTag(chunk.data(), "data"))
        {
            const auto dataSize = rf64 ? rf64DataSize : size;
            const auto bytesPerFrame = static_cast<std::uint64_t>(channels_) * sizeof(float);
            if (bytesPerFrame == 0)
                break;
            if (dataSize % bytesPerFrame != 0 || dataSize > file_.size() - position_)
            {
                errorMessage = "WAV file has less audio than its header declares";
                return WavOpenStatus::Corrupted;
            }
            frames_ = remaining_ = static_cast<std::int64_t>(dataSize / bytesPerFrame);
            return WavOpenStatus::Ok;
        }

        std::uint64_t unread = size + (size & 1U); // chunks are padded to an even size
        const bool isFormat = hasTag(chunk.data(), "fmt ");
        if (isFormat || (rf64 && hasTag(chunk.data(), "ds64")))
        {
            std::array<std::uint8_t, 16> body{};
            if (size < body.size() || !readExactly(body.data(), body.size(), errorMessage))
                break;
            unread -= body.size();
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

        if (!skip(unread, errorMessage))
            break;
    }
    errorMessage = "WAV header is damaged or incomplete";
    return WavOpenStatus::Corrupted;
}

bool WavReader::skipFrames(std::int64_t frameCount, std::string &errorMessage)
{
    const auto frames = std::clamp<std::int64_t>(frameCount, 0, remaining_);
    if (!skip(static_cast<std::uint64_t>(frames) * static_cast<std::uint64_t>(channels_) * sizeof(float), errorMessage))
        return false;
    remaining_ -= frames;
    return true;
}

bool WavReader::readInterleaved(float *destination, std::size_t frameCount, std::string &errorMessage)
{
    std::size_t wanted = frameCount * static_cast<std::size_t>(channels_);
    while (wanted > 0)
    {
        if (pending_.empty())
        {
            if (!nextBlock(pending_, errorMessage))
                return false;
            if (pending_.empty())
            {
                std::fill_n(destination, wanted, 0.0f);
                return true;
            }
        }
        const auto count = std::min(wanted, pending_.size());
        destination = std::copy_n(pending_.data(), count, destination);
        pending_ = pending_.subspan(count);
        wanted -= count;
    }
    return true;
}

bool WavReader::nextBlock(std::span<const float> &block, std::string &errorMessage)
{
    const auto frames = std::min(remaining_, static_cast<std::int64_t>(block_.size()) / channels_);
    const auto samples = std::span(block_).first(static_cast<std::size_t>(frames * channels_));
    if (!readExactly(samples.data(), samples.size_bytes(), errorMessage))
        return false;
    for (auto &sample : samples)
        if (!(std::abs(sample) <= kLargestSample)) // also true for NaN
        {
            sample = 0;
            damaged_ = true;
        }
    if (edit_ && !samples.empty())
        edit_(frames_ - remaining_, samples);
    block = samples;
    remaining_ -= frames;
    return true;
}

bool WavReader::readRest(std::string &errorMessage)
{
    return skip(file_.size() - position_, errorMessage);
}

bool WavReader::readExactly(void *destination, std::size_t size, std::string &errorMessage)
{
    auto *cursor = static_cast<std::uint8_t *>(destination);
    const std::span<const std::uint8_t> bytes(cursor, size);
    // Another program may be growing the file.
    if (size > file_.size() - position_)
    {
        errorMessage = "Source file ended early";
        return false;
    }
    while (size > 0)
    {
        std::size_t got = 0;
        if (!file_.read(cursor, size, got, errorMessage))
        {
            diskFailed_ = true;
            return false;
        }
        if (got == 0)
        {
            errorMessage = "Source file ended early";
            return false;
        }
        cursor += got;
        size -= got;
    }
    position_ += bytes.size();
    if (sink_ && !bytes.empty())
        sink_(bytes);
    return true;
}

bool WavReader::skip(std::uint64_t size, std::string &errorMessage)
{
    if (size > file_.size() - position_)
    {
        errorMessage = "Source file ended early";
        return false;
    }
    if (!sink_)
    {
        std::int64_t reached = 0;
        position_ += size;
        return file_.seek(static_cast<std::int64_t>(position_), SEEK_SET, reached, errorMessage);
    }
    std::vector<std::uint8_t> unused(static_cast<std::size_t>(std::min<std::uint64_t>(size, 64 * 1024)));
    while (size > 0)
    {
        const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(size, unused.size()));
        if (!readExactly(unused.data(), count, errorMessage))
            return false;
        size -= count;
    }
    return true;
}
} // namespace deejai::media::detail
