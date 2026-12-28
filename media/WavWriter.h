#pragma once

#include "Loudness.h"
#include "PlatformFile.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace deejai::media::detail
{
inline constexpr std::size_t kWavHeaderSize = 80;

// What comes before the samples in every WAV of the app: 32-bit float, in RF64 when it does not fit in a RIFF of
// rf64ThresholdBytes. bytesAfterAudio is the size of the chunks that follow the samples.
std::array<std::uint8_t, kWavHeaderSize> floatWavHeader(int sampleRate, int channels, std::int64_t frames,
                                                        std::uint64_t rf64ThresholdBytes = 0xFFFFFFFFULL,
                                                        bool *usedRf64 = nullptr,
                                                        std::uint64_t bytesAfterAudio = 0) noexcept;

// Streams 32-bit IEEE float interleaved PCM into a temporary WAV file in the
// destination directory, upgrading the reserved 36-byte JUNK chunk in place to
// an EBU Tech 3306 RF64 ds64 chunk if the RIFF payload exceeds 4 GiB (or a
// custom threshold in tests). Readable by JUCE's WavAudioFormat.
class WavWriter
{
  public:
    // By default the file is safe from a power cut once finalize() and publishNoOverwrite() return. See Durability.
    explicit WavWriter(Durability durability = Durability::Durable) : file_(durability)
    {
    }
    ~WavWriter() = default;

    WavWriter(const WavWriter &) = delete;
    WavWriter &operator=(const WavWriter &) = delete;

    bool open(const std::filesystem::path &targetPath, int sampleRate, int channels, std::uint64_t rf64ThresholdBytes,
              std::optional<std::uint64_t> failWriteAfterBytes, std::string &errorMessage);

    // Call it right after open(), to know in the end how loud everything written is, silence included.
    void measureLoudness();
    Loudness loudness() const;
    // The first frame written that can be heard. Absent while all is silence.
    std::optional<std::int64_t> firstSound() const noexcept
    {
        return firstSound_;
    }

    // Call it after open(). In UTF-8, which is how the importer reads it. Goes after the samples, so the header stays
    // the same in every WAV of the app.
    void setTitle(std::string title)
    {
        title_ = std::move(title);
    }

    bool writeInterleavedFrames(const float *interleavedSamples, std::size_t frameCount, std::string &errorMessage);
    bool writeSilenceFrames(std::int64_t frameCount, std::string &errorMessage);

    // Flushes buffered audio, writes the final RIFF or RF64 header, waits for
    // the disk when durable, and closes the temporary file ready for publishNoOverwrite().
    bool finalize(bool &usedRf64, std::string &errorMessage);

    PublishStatus publishNoOverwrite(const std::filesystem::path &targetPath, std::string &errorMessage);

    void discard() noexcept;

    bool isOpen() const noexcept
    {
        return open_;
    }

    const std::filesystem::path &tempPath() const noexcept
    {
        return file_.tempPath();
    }

    std::int64_t framesWritten() const noexcept
    {
        return framesWritten_;
    }

  private:
    bool flushBuffer(std::string &errorMessage);

    AtomicTempFile file_;
    std::vector<std::uint8_t> writeBuffer_;
    std::optional<LoudnessMeter> meter_;
    std::optional<std::int64_t> firstSound_;
    std::string title_;
    int sampleRate_ = 0;
    int channels_ = 0;
    std::int64_t framesWritten_ = 0;
    std::uint64_t rf64ThresholdBytes_ = 0xFFFFFFFFULL;
    bool open_ = false;
    bool finalized_ = false;
};
} // namespace deejai::media::detail
