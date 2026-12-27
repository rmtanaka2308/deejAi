#include "WavWriter.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <span>

namespace deejai::media::detail
{
namespace
{
static_assert(std::endian::native == std::endian::little, "WavWriter assumes little-endian IEEE 754 float layout");
static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559, "WavWriter requires 32-bit IEEE 754 float");

constexpr std::size_t kBufferCapacity = 64U * 1024U;
constexpr std::uint16_t kWaveFormatIeeeFloat = 3;
// -60 dBFS, the level that the rest of the app takes for silence.
constexpr float kSilence = 0.001f;

void putTag(std::uint8_t *dst, const char tag[4]) noexcept
{
    std::memcpy(dst, tag, 4);
}

void putLe16(std::uint8_t *dst, std::uint16_t v) noexcept
{
    dst[0] = static_cast<std::uint8_t>(v & 0xFFU);
    dst[1] = static_cast<std::uint8_t>((v >> 8U) & 0xFFU);
}

void putLe32(std::uint8_t *dst, std::uint32_t v) noexcept
{
    dst[0] = static_cast<std::uint8_t>(v & 0xFFU);
    dst[1] = static_cast<std::uint8_t>((v >> 8U) & 0xFFU);
    dst[2] = static_cast<std::uint8_t>((v >> 16U) & 0xFFU);
    dst[3] = static_cast<std::uint8_t>((v >> 24U) & 0xFFU);
}

void putLe64(std::uint8_t *dst, std::uint64_t v) noexcept
{
    for (int i = 0; i < 8; ++i)
        dst[i] = static_cast<std::uint8_t>((v >> (8U * static_cast<unsigned>(i))) & 0xFFU);
}

// The title of the song in a LIST chunk, or nothing without a title.
std::vector<std::uint8_t> titleChunk(const std::string &title)
{
    if (title.empty())
        return {};
    const auto textSize = title.size() + 1; // with the zero that ends it
    const auto paddedSize = textSize + textSize % 2;
    std::vector<std::uint8_t> chunk(20 + paddedSize);
    putTag(chunk.data(), "LIST");
    putLe32(chunk.data() + 4, static_cast<std::uint32_t>(12 + paddedSize));
    putTag(chunk.data() + 8, "INFO");
    putTag(chunk.data() + 12, "INAM");
    putLe32(chunk.data() + 16, static_cast<std::uint32_t>(textSize));
    std::memcpy(chunk.data() + 20, title.data(), title.size());
    return chunk;
}
} // namespace

bool WavWriter::open(const std::filesystem::path &targetPath, int sampleRate, int channels,
                     std::uint64_t rf64ThresholdBytes, std::optional<std::uint64_t> failWriteAfterBytes,
                     std::string &errorMessage)
{
    discard();
    if (sampleRate <= 0 || channels <= 0 || channels > 2)
    {
        errorMessage = "Invalid WAV output format parameters";
        return false;
    }

    if (!file_.createForTarget(targetPath, failWriteAfterBytes, errorMessage))
        return false;

    sampleRate_ = sampleRate;
    channels_ = channels;
    framesWritten_ = 0;
    rf64ThresholdBytes_ = rf64ThresholdBytes;
    writeBuffer_.clear();
    writeBuffer_.reserve(kBufferCapacity);

    // Write placeholder 80-byte header; overwritten in place on finalize().
    const auto header = floatWavHeader(sampleRate_, channels_, 0, std::numeric_limits<std::uint64_t>::max());
    if (!file_.writeAll(header.data(), header.size(), errorMessage))
    {
        file_.discard();
        return false;
    }

    open_ = true;
    finalized_ = false;
    return true;
}

void WavWriter::measureLoudness()
{
    meter_.emplace(sampleRate_, channels_);
}

Loudness WavWriter::loudness() const
{
    return meter_ ? meter_->result() : Loudness{};
}

bool WavWriter::writeInterleavedFrames(const float *interleavedSamples, std::size_t frameCount,
                                       std::string &errorMessage)
{
    if (!open_ || finalized_)
    {
        errorMessage = "WAV writer is not open for writing";
        return false;
    }
    if (frameCount == 0)
        return true;

    const std::size_t bytesPerFrame = static_cast<std::size_t>(channels_) * sizeof(float);
    if (frameCount > (std::numeric_limits<std::size_t>::max() / bytesPerFrame))
    {
        errorMessage = "Frame count overflow while writing WAV data";
        return false;
    }

    const std::span samples(interleavedSamples, frameCount * static_cast<std::size_t>(channels_));
    if (meter_)
        meter_->add(samples);
    if (!firstSound_)
        if (const auto heard = std::ranges::find_if(samples, [](float each) { return std::abs(each) > kSilence; });
            heard != samples.end())
            firstSound_ = framesWritten_ + (heard - samples.begin()) / channels_;

    const std::size_t totalBytes = frameCount * bytesPerFrame;
    const auto *src = reinterpret_cast<const std::uint8_t *>(interleavedSamples);

    if (writeBuffer_.size() + totalBytes <= kBufferCapacity)
    {
        writeBuffer_.insert(writeBuffer_.end(), src, src + totalBytes);
    }
    else
    {
        if (!flushBuffer(errorMessage))
            return false;

        if (totalBytes >= kBufferCapacity)
        {
            if (!file_.writeAll(src, totalBytes, errorMessage))
                return false;
        }
        else
        {
            writeBuffer_.insert(writeBuffer_.end(), src, src + totalBytes);
        }
    }

    framesWritten_ += static_cast<std::int64_t>(frameCount);
    return true;
}

bool WavWriter::writeSilenceFrames(std::int64_t frameCount, std::string &errorMessage)
{
    if (frameCount <= 0)
        return true;

    // Stream zeros from a fixed small stack buffer so memory stays bounded even
    // for long silence regions.
    constexpr std::size_t kChunkFrames = 4096;
    std::array<float, kChunkFrames * 2> zeros{};

    std::int64_t remaining = frameCount;
    while (remaining > 0)
    {
        const auto chunk = static_cast<std::size_t>(std::min<std::int64_t>(remaining, kChunkFrames));
        if (!writeInterleavedFrames(zeros.data(), chunk, errorMessage))
            return false;
        remaining -= static_cast<std::int64_t>(chunk);
    }
    return true;
}

bool WavWriter::finalize(bool &usedRf64, std::string &errorMessage)
{
    usedRf64 = false;
    if (!open_ || finalized_)
    {
        errorMessage = "WAV writer is not open for finalization";
        return false;
    }

    if (!flushBuffer(errorMessage))
        return false;

    const auto title = titleChunk(title_);
    if (!title.empty() && !file_.writeAll(title.data(), title.size(), errorMessage))
        return false;

    bool asRf64 = false;
    const auto header =
        floatWavHeader(sampleRate_, channels_, framesWritten_, rf64ThresholdBytes_, &asRf64, title.size());

    if (!file_.seekToStart(errorMessage))
        return false;
    if (!file_.writeAll(header.data(), header.size(), errorMessage))
        return false;
    if (!file_.flushAndClose(errorMessage))
        return false;

    usedRf64 = asRf64;
    finalized_ = true;
    return true;
}

PublishStatus WavWriter::publishNoOverwrite(const std::filesystem::path &targetPath, std::string &errorMessage)
{
    if (!open_ || !finalized_)
    {
        errorMessage = "WAV writer must be finalized before publishing";
        return PublishStatus::IoError;
    }
    const auto status = file_.publishNoOverwrite(targetPath, errorMessage);
    if (status == PublishStatus::Ok)
        open_ = false;
    return status;
}

void WavWriter::discard() noexcept
{
    file_.discard();
    writeBuffer_.clear();
    meter_.reset();
    title_.clear();
    sampleRate_ = 0;
    channels_ = 0;
    framesWritten_ = 0;
    open_ = false;
    finalized_ = false;
}

bool WavWriter::flushBuffer(std::string &errorMessage)
{
    if (writeBuffer_.empty())
        return true;
    const bool ok = file_.writeAll(writeBuffer_.data(), writeBuffer_.size(), errorMessage);
    writeBuffer_.clear();
    return ok;
}

std::array<std::uint8_t, kWavHeaderSize> floatWavHeader(int sampleRate, int channels, std::int64_t frames,
                                                        std::uint64_t rf64ThresholdBytes, bool *usedRf64,
                                                        std::uint64_t bytesAfterAudio) noexcept
{
    std::array<std::uint8_t, kWavHeaderSize> bytes{};
    auto *header = bytes.data();

    const std::uint64_t dataBytes =
        static_cast<std::uint64_t>(frames) * static_cast<std::uint64_t>(channels) * sizeof(float);
    const std::uint64_t riffPayloadSize = (kWavHeaderSize - 8U) + dataBytes + bytesAfterAudio;
    const bool asRf64 = riffPayloadSize > rf64ThresholdBytes || dataBytes > 0xFFFFFFFFULL;
    if (usedRf64)
        *usedRf64 = asRf64;
    const std::uint16_t blockAlign = static_cast<std::uint16_t>(channels * 4);
    const std::uint32_t byteRate = static_cast<std::uint32_t>(sampleRate) * static_cast<std::uint32_t>(blockAlign);

    // Bytes 0..11: RIFF or RF64 container header.
    if (asRf64)
    {
        putTag(header + 0, "RF64");
        putLe32(header + 4, 0xFFFFFFFFU);
    }
    else
    {
        putTag(header + 0, "RIFF");
        putLe32(header + 4, static_cast<std::uint32_t>(riffPayloadSize));
    }
    putTag(header + 8, "WAVE");

    // Bytes 12..47: 36-byte JUNK placeholder (RIFF) or ds64 chunk (RF64).
    if (asRf64)
    {
        putTag(header + 12, "ds64");
        putLe32(header + 16, 28U);
        putLe64(header + 20, riffPayloadSize);
        putLe64(header + 28, dataBytes);
        putLe64(header + 36, static_cast<std::uint64_t>(frames));
        putLe32(header + 44, 0U); // tableLength = 0
    }
    else
    {
        putTag(header + 12, "JUNK");
        putLe32(header + 16, 28U);
        // 28 zero bytes are already there.
    }

    // Bytes 48..71: 24-byte fmt chunk (WAVE_FORMAT_IEEE_FLOAT, 32-bit).
    putTag(header + 48, "fmt ");
    putLe32(header + 52, 16U);
    putLe16(header + 56, kWaveFormatIeeeFloat);
    putLe16(header + 58, static_cast<std::uint16_t>(channels));
    putLe32(header + 60, static_cast<std::uint32_t>(sampleRate));
    putLe32(header + 64, byteRate);
    putLe16(header + 68, blockAlign);
    putLe16(header + 70, 32U); // bitsPerSample

    // Bytes 72..79: data chunk header.
    // For RF64 files >= 4 GiB, write 0xFFFFFFFF per EBU Tech 3306; for smaller
    // RF64 files (e.g. unit tests with a lowered threshold), write the actual
    // 32-bit size so JUCE's WavAudioFormatReader chunk-bounds check passes while
    // still reading the 64-bit length from ds64.
    putTag(header + 72, "data");
    if (asRf64 && dataBytes >= 0xFFFFFFFFULL)
        putLe32(header + 76, 0xFFFFFFFFU);
    else
        putLe32(header + 76, static_cast<std::uint32_t>(dataBytes));
    return bytes;
}
} // namespace deejai::media::detail
