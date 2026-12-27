#pragma once

#include "PlatformFile.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

struct AVCodecContext;
struct AVFrame;
struct AVPacket;

namespace deejai::media::detail
{
// Streams interleaved float audio into a 16-bit FLAC file, in a temporary file of the destination directory that is
// deleted unless it is published. Only for files that the app makes again by itself.
class FlacWriter
{
  public:
    bool open(const std::filesystem::path &targetPath, int sampleRate, int channels,
              std::optional<std::uint64_t> failWriteAfterBytes, std::string &errorMessage);

    // Each sample is multiplied by gain and rounded. Above full scale it is cut.
    bool write(std::span<const float> interleaved, double gain, std::string &errorMessage);

    // Writes what is missing and gives the file its name.
    bool publish(const std::filesystem::path &targetPath, std::string &errorMessage);

  private:
    // Sends the pending samples to the encoder and what it gives back to the file. The last call ends the audio.
    bool encode(bool last, std::string &errorMessage);
    bool writeHeader(std::span<const std::uint8_t> streamInfo, std::string &errorMessage);

    struct Release
    {
        void operator()(AVCodecContext *encoder) const noexcept;
        void operator()(AVFrame *frame) const noexcept;
        void operator()(AVPacket *packet) const noexcept;
    };

    // Waiting for the disk takes longer than writing, and a file damaged by a power cut is told by its checksum.
    AtomicTempFile file_{Durability::Rebuildable};
    std::unique_ptr<AVCodecContext, Release> encoder_;
    std::unique_ptr<AVFrame, Release> frame_;
    std::unique_ptr<AVPacket, Release> packet_;
    std::vector<std::int16_t> pending_;
    // Known only at the end: the length and the checksum of the audio are in it.
    std::vector<std::uint8_t> streamInfo_;
    std::int64_t framesSent_ = 0;
};
} // namespace deejai::media::detail
