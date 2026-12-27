#include "FlacWriter.h"

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
}

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace deejai::media::detail
{
namespace
{
constexpr std::size_t kStreamInfoBytes = 34;

bool succeeded(int result, std::string &errorMessage)
{
    if (result < 0)
        errorMessage = "The FLAC encoder failed with code " + std::to_string(result);
    return result >= 0;
}
} // namespace

void FlacWriter::Release::operator()(AVCodecContext *encoder) const noexcept
{
    avcodec_free_context(&encoder);
}
void FlacWriter::Release::operator()(AVFrame *frame) const noexcept
{
    av_frame_free(&frame);
}
void FlacWriter::Release::operator()(AVPacket *packet) const noexcept
{
    av_packet_free(&packet);
}

bool FlacWriter::open(const std::filesystem::path &targetPath, int sampleRate, int channels,
                      std::optional<std::uint64_t> failWriteAfterBytes, std::string &errorMessage)
{
    const auto *codec = avcodec_find_encoder(AV_CODEC_ID_FLAC);
    encoder_.reset(avcodec_alloc_context3(codec));
    frame_.reset(av_frame_alloc());
    packet_.reset(av_packet_alloc());
    if (codec == nullptr || !encoder_ || !frame_ || !packet_)
    {
        errorMessage = "The FLAC encoder is not available";
        return false;
    }
    encoder_->sample_rate = sampleRate;
    encoder_->sample_fmt = AV_SAMPLE_FMT_S16;
    encoder_->time_base = {1, sampleRate};
    av_channel_layout_default(&encoder_->ch_layout, channels);
    if (!succeeded(avcodec_open2(encoder_.get(), codec, nullptr), errorMessage) ||
        !file_.createForTarget(targetPath, failWriteAfterBytes, errorMessage))
        return false;
    // Only holds the place until the end.
    return writeHeader(std::array<std::uint8_t, kStreamInfoBytes>{}, errorMessage);
}

// The name of the format and its only metadata block.
bool FlacWriter::writeHeader(std::span<const std::uint8_t> streamInfo, std::string &errorMessage)
{
    constexpr std::array<std::uint8_t, 8> start{'f', 'L', 'a', 'C', 0x80, 0, 0, kStreamInfoBytes};
    return file_.writeAll(start.data(), start.size(), errorMessage) &&
           file_.writeAll(streamInfo.data(), streamInfo.size(), errorMessage);
}

bool FlacWriter::write(std::span<const float> interleaved, double gain, std::string &errorMessage)
{
    const auto frameSamples =
        static_cast<std::size_t>(encoder_->frame_size) * static_cast<std::size_t>(encoder_->ch_layout.nb_channels);
    for (const auto sample : interleaved)
    {
        pending_.push_back(
            static_cast<std::int16_t>(std::clamp(std::round(sample * gain * 32768.0), -32768.0, 32767.0)));
        if (pending_.size() == frameSamples && !encode(false, errorMessage))
            return false;
    }
    return true;
}

bool FlacWriter::encode(bool last, std::string &errorMessage)
{
    if (!pending_.empty())
    {
        av_frame_unref(frame_.get());
        frame_->nb_samples = static_cast<int>(pending_.size()) / encoder_->ch_layout.nb_channels;
        frame_->format = encoder_->sample_fmt;
        frame_->sample_rate = encoder_->sample_rate;
        frame_->pts = framesSent_;
        if (!succeeded(av_channel_layout_copy(&frame_->ch_layout, &encoder_->ch_layout), errorMessage) ||
            !succeeded(av_frame_get_buffer(frame_.get(), 0), errorMessage))
            return false;
        std::memcpy(frame_->data[0], pending_.data(), pending_.size() * sizeof(std::int16_t));
        framesSent_ += frame_->nb_samples;
        pending_.clear();
        if (!succeeded(avcodec_send_frame(encoder_.get(), frame_.get()), errorMessage))
            return false;
    }
    if (last && !succeeded(avcodec_send_frame(encoder_.get(), nullptr), errorMessage))
        return false;
    for (;;)
    {
        const int result = avcodec_receive_packet(encoder_.get(), packet_.get());
        if (result == AVERROR(EAGAIN) || result == AVERROR_EOF)
            return true;
        if (!succeeded(result, errorMessage))
            return false;
        std::size_t size = 0;
        if (const auto *info = av_packet_get_side_data(packet_.get(), AV_PKT_DATA_NEW_EXTRADATA, &size))
            streamInfo_.assign(info, info + size);
        const bool written =
            packet_->size == 0 || file_.writeAll(packet_->data, static_cast<std::size_t>(packet_->size), errorMessage);
        av_packet_unref(packet_.get());
        if (!written)
            return false;
    }
}

bool FlacWriter::publish(const std::filesystem::path &targetPath, std::string &errorMessage)
{
    if (!encode(true, errorMessage))
        return false;
    if (streamInfo_.size() != kStreamInfoBytes)
    {
        errorMessage = "The FLAC encoder did not say what it wrote";
        return false;
    }
    return file_.seekToStart(errorMessage) && writeHeader(streamInfo_, errorMessage) &&
           file_.flushAndClose(errorMessage) && file_.publishNoOverwrite(targetPath, errorMessage) == PublishStatus::Ok;
}
} // namespace deejai::media::detail
