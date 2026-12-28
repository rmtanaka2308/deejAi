#include "TestFixtures.h"

#include "PlatformFile.h"

#include <juce_audio_formats/juce_audio_formats.h>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/mem.h>
#include <libavutil/opt.h>
#include <libavutil/samplefmt.h>
#include <libavutil/sha.h>
#include <libswresample/swresample.h>
}

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <numbers>
#include <random>
#include <stdexcept>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <psapi.h>
#else
#include <unistd.h>
#endif

namespace deejai::media::test
{
namespace
{
struct OutFmtGuard
{
    AVFormatContext *ctx = nullptr;
    ~OutFmtGuard()
    {
        if (ctx != nullptr)
        {
            if (ctx->pb != nullptr)
                avio_closep(&ctx->pb);
            avformat_free_context(ctx);
        }
    }
};

struct CodecCtxGuard
{
    AVCodecContext *ctx = nullptr;
    ~CodecCtxGuard()
    {
        avcodec_free_context(&ctx);
    }
};

struct PacketGuard
{
    AVPacket *pkt = nullptr;
    ~PacketGuard()
    {
        av_packet_free(&pkt);
    }
};

struct FrameGuard
{
    AVFrame *frame = nullptr;
    ~FrameGuard()
    {
        av_frame_free(&frame);
    }
};

struct SwrGuard
{
    SwrContext *swr = nullptr;
    ~SwrGuard()
    {
        swr_free(&swr);
    }
};

void checkAv(int ret, const char *context)
{
    if (ret < 0)
    {
        char errBuf[AV_ERROR_MAX_STRING_SIZE]{};
        av_strerror(ret, errBuf, sizeof(errBuf));
        throw std::runtime_error(std::string(context) + ": " + errBuf);
    }
}

void writeLe16(std::ofstream &out, std::uint16_t v)
{
    const char b[2] = {static_cast<char>(v & 0xFFU), static_cast<char>((v >> 8U) & 0xFFU)};
    out.write(b, 2);
}

void writeLe32(std::ofstream &out, std::uint32_t v)
{
    const char b[4] = {static_cast<char>(v & 0xFFU), static_cast<char>((v >> 8U) & 0xFFU),
                       static_cast<char>((v >> 16U) & 0xFFU), static_cast<char>((v >> 24U) & 0xFFU)};
    out.write(b, 4);
}

void drainEncodedPackets(AVCodecContext *enc, AVFormatContext *fmt, AVStream *stream, AVPacket *pkt)
{
    for (;;)
    {
        const int r = avcodec_receive_packet(enc, pkt);
        if (r == AVERROR(EAGAIN) || r == AVERROR_EOF)
            break;
        checkAv(r, "avcodec_receive_packet");
        av_packet_rescale_ts(pkt, enc->time_base, stream->time_base);
        pkt->stream_index = stream->index;
        checkAv(av_interleaved_write_frame(fmt, pkt), "av_interleaved_write_frame");
        av_packet_unref(pkt);
    }
}
} // namespace

namespace
{
std::mutex waitsMutex;
std::vector<std::string> waits;
} // namespace

DeviceWaits::DeviceWaits()
{
    {
        const std::lock_guard lock(waitsMutex);
        waits.clear();
    }
    detail::onDeviceWait = [](const std::filesystem::path &path) {
        const std::lock_guard lock(waitsMutex);
        waits.push_back(detail::pathToUtf8(path.filename()));
    };
}

DeviceWaits::~DeviceWaits()
{
    detail::onDeviceWait = nullptr;
}

std::vector<std::string> DeviceWaits::names() const
{
    const std::lock_guard lock(waitsMutex);
    return waits;
}

ReadWavResult readWavWithJuce(const std::filesystem::path &path)
{
    ReadWavResult result;
    result.isRf64 = (readFourCc(path) == "RF64");

    // On Windows, juce::File accepts UTF-8 strings; pass the extended long path
    // so tests with paths > 260 chars also verify JUCE compatibility.
    const auto longUtf8 = detail::pathToUtf8(detail::toNativeLongPath(path));
    juce::File file(juce::String::fromUTF8(longUtf8.c_str()));

    juce::WavAudioFormat wavFormat;
    auto stream = file.createInputStream();
    if (!stream)
    {
        result.error = "JUCE failed to open input stream for WAV file";
        return result;
    }

    std::unique_ptr<juce::AudioFormatReader> reader(wavFormat.createReaderFor(stream.release(), true));
    if (!reader)
    {
        result.error = "JUCE WavAudioFormat failed to parse WAV/RF64 file";
        return result;
    }

    result.sampleRate = static_cast<int>(std::llround(reader->sampleRate));
    result.channels = static_cast<int>(reader->numChannels);
    result.bitsPerSample = static_cast<int>(reader->bitsPerSample);
    result.isFloat = reader->usesFloatingPointData;
    result.numFrames = static_cast<std::int64_t>(reader->lengthInSamples);

    if (result.numFrames > 0 && result.channels > 0)
    {
        juce::AudioBuffer<float> buf(result.channels, static_cast<int>(result.numFrames));
        if (!reader->read(&buf, 0, static_cast<int>(result.numFrames), 0, true, true))
        {
            result.error = "JUCE AudioFormatReader::read returned false";
            return result;
        }
        result.interleaved.resize(static_cast<std::size_t>(result.numFrames) *
                                  static_cast<std::size_t>(result.channels));
        for (std::int64_t f = 0; f < result.numFrames; ++f)
        {
            for (int c = 0; c < result.channels; ++c)
            {
                result.interleaved[static_cast<std::size_t>(f) * static_cast<std::size_t>(result.channels) +
                                   static_cast<std::size_t>(c)] = buf.getSample(c, static_cast<int>(f));
            }
        }
    }

    result.ok = true;
    return result;
}

std::string readFourCc(const std::filesystem::path &path)
{
    std::ifstream in(detail::toNativeLongPath(path), std::ios::binary);
    char tag[4]{};
    if (!in.read(tag, 4))
        return {};
    return std::string(tag, 4);
}

std::string referenceSha256(const std::filesystem::path &path)
{
    std::ifstream in(detail::toNativeLongPath(path), std::ios::binary);
    if (!in)
        throw std::runtime_error("referenceSha256: failed to open file");

    AVSHA *sha = av_sha_alloc();
    if (sha == nullptr)
        throw std::runtime_error("referenceSha256: av_sha_alloc failed");
    std::unique_ptr<AVSHA, decltype(&av_free)> guard(sha, &av_free);
    av_sha_init(sha, 256);

    std::vector<char> buf(65536);
    while (in)
    {
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const auto got = static_cast<std::size_t>(in.gcount());
        if (got > 0)
            av_sha_update(sha, reinterpret_cast<const std::uint8_t *>(buf.data()), got);
    }

    std::array<std::uint8_t, 32> digest{};
    av_sha_final(sha, digest.data());
    static constexpr char kHex[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(64);
    for (std::uint8_t b : digest)
    {
        hex.push_back(kHex[(b >> 4U) & 0xFU]);
        hex.push_back(kHex[b & 0xFU]);
    }
    return hex;
}

void writePcmWavFile(const std::filesystem::path &path, int sampleRate, int channels,
                     const std::vector<float> &interleaved, bool asFloat32)
{
    const std::size_t bytesPerSample = asFloat32 ? 4U : 2U;
    const std::uint32_t dataBytes = static_cast<std::uint32_t>(interleaved.size() * bytesPerSample);
    const std::uint16_t blockAlign = static_cast<std::uint16_t>(channels * bytesPerSample);
    const std::uint32_t byteRate = static_cast<std::uint32_t>(sampleRate) * blockAlign;

    std::ofstream out(detail::toNativeLongPath(path), std::ios::binary | std::ios::trunc);
    if (!out)
        throw std::runtime_error("writePcmWavFile: failed to create output file");

    out.write("RIFF", 4);
    writeLe32(out, 36U + dataBytes);
    out.write("WAVE", 4);
    out.write("fmt ", 4);
    writeLe32(out, 16U);
    writeLe16(out, asFloat32 ? 3U : 1U);
    writeLe16(out, static_cast<std::uint16_t>(channels));
    writeLe32(out, static_cast<std::uint32_t>(sampleRate));
    writeLe32(out, byteRate);
    writeLe16(out, blockAlign);
    writeLe16(out, static_cast<std::uint16_t>(bytesPerSample * 8U));
    out.write("data", 4);
    writeLe32(out, dataBytes);

    if (asFloat32)
    {
        out.write(reinterpret_cast<const char *>(interleaved.data()),
                  static_cast<std::streamsize>(interleaved.size() * sizeof(float)));
    }
    else
    {
        std::vector<std::int16_t> pcm(interleaved.size());
        for (std::size_t i = 0; i < interleaved.size(); ++i)
        {
            const float c = std::clamp(interleaved[i], -1.0f, 1.0f);
            pcm[i] = static_cast<std::int16_t>(std::llround(c * 32767.0));
        }
        out.write(reinterpret_cast<const char *>(pcm.data()),
                  static_cast<std::streamsize>(pcm.size() * sizeof(std::int16_t)));
    }
    out.flush();
    if (!out)
        throw std::runtime_error("writePcmWavFile: write failed");
}

void encodeAudioWithFfmpeg(const std::filesystem::path &path, const std::string &formatTag, int sampleRate,
                           int channels, const std::vector<float> &interleaved, bool withTags)
{
    const std::string outUtf8 = detail::pathToUtf8(path);

    const char *muxName = nullptr;
    AVCodecID codecId = AV_CODEC_ID_NONE;
    AVSampleFormat encFmt = AV_SAMPLE_FMT_NONE;

    if (formatTag == "flac")
    {
        muxName = "flac";
        codecId = AV_CODEC_ID_FLAC;
        encFmt = AV_SAMPLE_FMT_S16;
    }
    else if (formatTag == "aac")
    {
        muxName = "mp4";
        codecId = AV_CODEC_ID_AAC;
        encFmt = AV_SAMPLE_FMT_FLTP;
    }
    else if (formatTag == "alac")
    {
        muxName = "mp4";
        codecId = AV_CODEC_ID_ALAC;
        encFmt = AV_SAMPLE_FMT_S16P;
    }
    else
    {
        throw std::runtime_error("encodeAudioWithFfmpeg: unsupported formatTag " + formatTag);
    }

    OutFmtGuard fmt;
    checkAv(avformat_alloc_output_context2(&fmt.ctx, nullptr, muxName, outUtf8.c_str()),
            "avformat_alloc_output_context2");

    const AVCodec *codec = avcodec_find_encoder(codecId);
    if (codec == nullptr)
        throw std::runtime_error("encodeAudioWithFfmpeg: native encoder not found for " + formatTag);

    AVStream *stream = avformat_new_stream(fmt.ctx, codec);
    if (stream == nullptr)
        throw std::runtime_error("encodeAudioWithFfmpeg: avformat_new_stream failed");

    CodecCtxGuard enc;
    enc.ctx = avcodec_alloc_context3(codec);
    if (enc.ctx == nullptr)
        throw std::runtime_error("encodeAudioWithFfmpeg: avcodec_alloc_context3 failed");

    enc.ctx->sample_rate = sampleRate;
    av_channel_layout_default(&enc.ctx->ch_layout, channels);
    enc.ctx->sample_fmt = encFmt;
    enc.ctx->time_base = AVRational{1, sampleRate};
    if (codecId == AV_CODEC_ID_AAC)
        enc.ctx->bit_rate = 192000;
    if ((fmt.ctx->oformat->flags & AVFMT_GLOBALHEADER) != 0)
        enc.ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    checkAv(avcodec_open2(enc.ctx, codec, nullptr), "avcodec_open2");
    checkAv(avcodec_parameters_from_context(stream->codecpar, enc.ctx), "avcodec_parameters_from_context");
    stream->time_base = enc.ctx->time_base;

    checkAv(avio_open(&fmt.ctx->pb, outUtf8.c_str(), AVIO_FLAG_WRITE), "avio_open");
    if (withTags)
    {
        checkAv(av_dict_set(&fmt.ctx->metadata, "title", "Morning", 0), "set title");
        checkAv(av_dict_set(&fmt.ctx->metadata, "artist", "Test Artist", 0), "set artist");
    }
    checkAv(avformat_write_header(fmt.ctx, nullptr), "avformat_write_header");

    AVChannelLayout inLayout{};
    av_channel_layout_default(&inLayout, channels);
    SwrGuard swr;
    checkAv(swr_alloc_set_opts2(&swr.swr, &enc.ctx->ch_layout, enc.ctx->sample_fmt, sampleRate, &inLayout,
                                AV_SAMPLE_FMT_FLT, sampleRate, 0, nullptr),
            "swr_alloc_set_opts2");
    av_channel_layout_uninit(&inLayout);
    checkAv(swr_init(swr.swr), "swr_init");

    const int frameSize = enc.ctx->frame_size > 0 ? enc.ctx->frame_size : 4096;
    const std::int64_t totalFrames = static_cast<std::int64_t>(interleaved.size() / static_cast<std::size_t>(channels));

    FrameGuard frame;
    frame.frame = av_frame_alloc();
    PacketGuard pkt;
    pkt.pkt = av_packet_alloc();

    std::int64_t offset = 0;
    while (offset < totalFrames)
    {
        const int n = static_cast<int>(std::min<std::int64_t>(frameSize, totalFrames - offset));
        av_frame_unref(frame.frame);
        frame.frame->nb_samples = n;
        frame.frame->format = enc.ctx->sample_fmt;
        frame.frame->sample_rate = sampleRate;
        checkAv(av_channel_layout_copy(&frame.frame->ch_layout, &enc.ctx->ch_layout), "av_channel_layout_copy");
        checkAv(av_frame_get_buffer(frame.frame, 0), "av_frame_get_buffer");
        checkAv(av_frame_make_writable(frame.frame), "av_frame_make_writable");

        const std::uint8_t *inPlanes[1] = {
            reinterpret_cast<const std::uint8_t *>(interleaved.data() + offset * channels)};
        checkAv(swr_convert(swr.swr, frame.frame->extended_data, n, inPlanes, n), "swr_convert");
        frame.frame->pts = offset;

        checkAv(avcodec_send_frame(enc.ctx, frame.frame), "avcodec_send_frame");
        drainEncodedPackets(enc.ctx, fmt.ctx, stream, pkt.pkt);
        offset += n;
    }

    checkAv(avcodec_send_frame(enc.ctx, nullptr), "avcodec_send_frame(flush)");
    drainEncodedPackets(enc.ctx, fmt.ctx, stream, pkt.pkt);
    checkAv(av_write_trailer(fmt.ctx), "av_write_trailer");
}

void generateMp4VideoFile(const std::filesystem::path &path, double videoDurationSec, bool includeAudio,
                          int audioSampleRate, int audioChannels, double audioFreqHz, double audioStartOffsetSec)
{
    const std::string outUtf8 = detail::pathToUtf8(path);

    OutFmtGuard fmt;
    checkAv(avformat_alloc_output_context2(&fmt.ctx, nullptr, "mp4", outUtf8.c_str()),
            "avformat_alloc_output_context2(mp4)");

    const AVCodec *vCodec = avcodec_find_encoder(AV_CODEC_ID_MPEG4);
    if (vCodec == nullptr)
        throw std::runtime_error("Native mpeg4 video encoder not found");

    AVStream *vStream = avformat_new_stream(fmt.ctx, vCodec);
    CodecCtxGuard vEnc;
    vEnc.ctx = avcodec_alloc_context3(vCodec);
    constexpr int kFps = 10;
    vEnc.ctx->width = 64;
    vEnc.ctx->height = 64;
    vEnc.ctx->pix_fmt = AV_PIX_FMT_YUV420P;
    vEnc.ctx->time_base = AVRational{1, kFps};
    vEnc.ctx->framerate = AVRational{kFps, 1};
    vEnc.ctx->bit_rate = 100000;
    vEnc.ctx->gop_size = 5;
    if ((fmt.ctx->oformat->flags & AVFMT_GLOBALHEADER) != 0)
        vEnc.ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    checkAv(avcodec_open2(vEnc.ctx, vCodec, nullptr), "avcodec_open2(video)");
    checkAv(avcodec_parameters_from_context(vStream->codecpar, vEnc.ctx), "avcodec_parameters_from_context(video)");
    vStream->time_base = vEnc.ctx->time_base;

    AVStream *aStream = nullptr;
    CodecCtxGuard aEnc;
    if (includeAudio)
    {
        const AVCodec *aCodec = avcodec_find_encoder(AV_CODEC_ID_AAC);
        if (aCodec == nullptr)
            throw std::runtime_error("Native aac encoder not found");

        aStream = avformat_new_stream(fmt.ctx, aCodec);
        aEnc.ctx = avcodec_alloc_context3(aCodec);
        aEnc.ctx->sample_rate = audioSampleRate;
        av_channel_layout_default(&aEnc.ctx->ch_layout, audioChannels);
        aEnc.ctx->sample_fmt = AV_SAMPLE_FMT_FLTP;
        aEnc.ctx->time_base = AVRational{1, audioSampleRate};
        aEnc.ctx->bit_rate = 192000;
        if ((fmt.ctx->oformat->flags & AVFMT_GLOBALHEADER) != 0)
            aEnc.ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

        checkAv(avcodec_open2(aEnc.ctx, aCodec, nullptr), "avcodec_open2(audio)");
        checkAv(avcodec_parameters_from_context(aStream->codecpar, aEnc.ctx), "avcodec_parameters_from_context(audio)");
        aStream->time_base = aEnc.ctx->time_base;
    }

    checkAv(avio_open(&fmt.ctx->pb, outUtf8.c_str(), AVIO_FLAG_WRITE), "avio_open(mp4)");
    checkAv(avformat_write_header(fmt.ctx, nullptr), "avformat_write_header(mp4)");

    PacketGuard pkt;
    pkt.pkt = av_packet_alloc();

    // Write simple solid-color video frames from t = 0..videoDurationSec.
    const int totalVideoFrames = std::max(1, static_cast<int>(std::llround(videoDurationSec * kFps)));
    FrameGuard vFrame;
    vFrame.frame = av_frame_alloc();
    vFrame.frame->format = vEnc.ctx->pix_fmt;
    vFrame.frame->width = vEnc.ctx->width;
    vFrame.frame->height = vEnc.ctx->height;
    checkAv(av_frame_get_buffer(vFrame.frame, 0), "av_frame_get_buffer(video)");

    for (int i = 0; i < totalVideoFrames; ++i)
    {
        checkAv(av_frame_make_writable(vFrame.frame), "av_frame_make_writable(video)");
        std::memset(vFrame.frame->data[0], static_cast<int>(40 + (i * 5) % 180),
                    static_cast<std::size_t>(vFrame.frame->linesize[0] * vFrame.frame->height));
        std::memset(vFrame.frame->data[1], 128,
                    static_cast<std::size_t>(vFrame.frame->linesize[1] * (vFrame.frame->height / 2)));
        std::memset(vFrame.frame->data[2], 128,
                    static_cast<std::size_t>(vFrame.frame->linesize[2] * (vFrame.frame->height / 2)));
        vFrame.frame->pts = i;
        checkAv(avcodec_send_frame(vEnc.ctx, vFrame.frame), "avcodec_send_frame(video)");
        drainEncodedPackets(vEnc.ctx, fmt.ctx, vStream, pkt.pkt);
    }
    checkAv(avcodec_send_frame(vEnc.ctx, nullptr), "avcodec_send_frame(video flush)");
    drainEncodedPackets(vEnc.ctx, fmt.ctx, vStream, pkt.pkt);

    if (includeAudio && aEnc.ctx != nullptr && aStream != nullptr)
    {
        const double audioDurSec = std::max(0.1, videoDurationSec - audioStartOffsetSec);
        const std::int64_t startPts = static_cast<std::int64_t>(std::llround(audioStartOffsetSec * audioSampleRate));
        const std::int64_t totalAudioSamples = static_cast<std::int64_t>(std::llround(audioDurSec * audioSampleRate));
        const int frameSize = aEnc.ctx->frame_size > 0 ? aEnc.ctx->frame_size : 1024;

        FrameGuard aFrame;
        aFrame.frame = av_frame_alloc();
        std::int64_t written = 0;
        while (written < totalAudioSamples)
        {
            const int n = static_cast<int>(std::min<std::int64_t>(frameSize, totalAudioSamples - written));
            av_frame_unref(aFrame.frame);
            aFrame.frame->nb_samples = n;
            aFrame.frame->format = aEnc.ctx->sample_fmt;
            aFrame.frame->sample_rate = audioSampleRate;
            checkAv(av_channel_layout_copy(&aFrame.frame->ch_layout, &aEnc.ctx->ch_layout), "av_channel_layout_copy");
            checkAv(av_frame_get_buffer(aFrame.frame, 0), "av_frame_get_buffer(audio)");
            checkAv(av_frame_make_writable(aFrame.frame), "av_frame_make_writable(audio)");

            for (int c = 0; c < audioChannels; ++c)
            {
                auto *dst = reinterpret_cast<float *>(aFrame.frame->extended_data[c]);
                for (int i = 0; i < n; ++i)
                {
                    const double t = static_cast<double>(written + i) / static_cast<double>(audioSampleRate);
                    dst[i] = static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * audioFreqHz * t));
                }
            }
            aFrame.frame->pts = startPts + written;
            checkAv(avcodec_send_frame(aEnc.ctx, aFrame.frame), "avcodec_send_frame(audio)");
            drainEncodedPackets(aEnc.ctx, fmt.ctx, aStream, pkt.pkt);
            written += n;
        }
        checkAv(avcodec_send_frame(aEnc.ctx, nullptr), "avcodec_send_frame(audio flush)");
        drainEncodedPackets(aEnc.ctx, fmt.ctx, aStream, pkt.pkt);
    }

    checkAv(av_write_trailer(fmt.ctx), "av_write_trailer(mp4)");
}

void generateLongFlacFile(const std::filesystem::path &path, int sampleRate, int channels, double durationSec,
                          double freqHz)
{
    const std::string outUtf8 = detail::pathToUtf8(path);

    OutFmtGuard fmt;
    checkAv(avformat_alloc_output_context2(&fmt.ctx, nullptr, "flac", outUtf8.c_str()),
            "avformat_alloc_output_context2(long flac)");

    const AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_FLAC);
    if (codec == nullptr)
        throw std::runtime_error("Native flac encoder not found");

    AVStream *stream = avformat_new_stream(fmt.ctx, codec);
    CodecCtxGuard enc;
    enc.ctx = avcodec_alloc_context3(codec);
    enc.ctx->sample_rate = sampleRate;
    av_channel_layout_default(&enc.ctx->ch_layout, channels);
    enc.ctx->sample_fmt = AV_SAMPLE_FMT_S16;
    enc.ctx->time_base = AVRational{1, sampleRate};
    enc.ctx->compression_level = 0; // Fastest encoding for multi-minute synthetic fixture.

    checkAv(avcodec_open2(enc.ctx, codec, nullptr), "avcodec_open2(long flac)");
    checkAv(avcodec_parameters_from_context(stream->codecpar, enc.ctx), "avcodec_parameters_from_context");
    stream->time_base = enc.ctx->time_base;

    checkAv(avio_open(&fmt.ctx->pb, outUtf8.c_str(), AVIO_FLAG_WRITE), "avio_open(long flac)");
    checkAv(avformat_write_header(fmt.ctx, nullptr), "avformat_write_header(long flac)");

    const int frameSize = enc.ctx->frame_size > 0 ? enc.ctx->frame_size : 4096;
    const std::int64_t totalFrames = static_cast<std::int64_t>(std::llround(durationSec * sampleRate));

    FrameGuard frame;
    frame.frame = av_frame_alloc();
    PacketGuard pkt;
    pkt.pkt = av_packet_alloc();

    const double phaseInc = 2.0 * std::numbers::pi * freqHz / static_cast<double>(sampleRate);
    std::int64_t offset = 0;
    while (offset < totalFrames)
    {
        const int n = static_cast<int>(std::min<std::int64_t>(frameSize, totalFrames - offset));
        av_frame_unref(frame.frame);
        frame.frame->nb_samples = n;
        frame.frame->format = AV_SAMPLE_FMT_S16;
        frame.frame->sample_rate = sampleRate;
        checkAv(av_channel_layout_copy(&frame.frame->ch_layout, &enc.ctx->ch_layout), "av_channel_layout_copy");
        checkAv(av_frame_get_buffer(frame.frame, 0), "av_frame_get_buffer");
        checkAv(av_frame_make_writable(frame.frame), "av_frame_make_writable");

        auto *dst = reinterpret_cast<std::int16_t *>(frame.frame->data[0]);
        for (int i = 0; i < n; ++i)
        {
            const auto sample =
                static_cast<std::int16_t>(std::llround(16000.0 * std::sin(phaseInc * static_cast<double>(offset + i))));
            for (int c = 0; c < channels; ++c)
                dst[i * channels + c] = sample;
        }
        frame.frame->pts = offset;

        checkAv(avcodec_send_frame(enc.ctx, frame.frame), "avcodec_send_frame(long flac)");
        drainEncodedPackets(enc.ctx, fmt.ctx, stream, pkt.pkt);
        offset += n;
    }

    checkAv(avcodec_send_frame(enc.ctx, nullptr), "avcodec_send_frame(long flac flush)");
    drainEncodedPackets(enc.ctx, fmt.ctx, stream, pkt.pkt);
    checkAv(av_write_trailer(fmt.ctx), "av_write_trailer(long flac)");
}

void generateCorruptSilenceFloodMkv(const std::filesystem::path &path, int sampleRate, int channels,
                                    int corruptPacketCount, double packetDurationSec)
{
    const std::string outUtf8 = detail::pathToUtf8(path);

    OutFmtGuard fmt;
    checkAv(avformat_alloc_output_context2(&fmt.ctx, nullptr, "matroska", outUtf8.c_str()),
            "avformat_alloc_output_context2(mkv)");

    const AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_FLAC);
    if (codec == nullptr)
        throw std::runtime_error("Native flac encoder not found");

    AVStream *stream = avformat_new_stream(fmt.ctx, codec);
    CodecCtxGuard enc;
    enc.ctx = avcodec_alloc_context3(codec);
    enc.ctx->sample_rate = sampleRate;
    av_channel_layout_default(&enc.ctx->ch_layout, channels);
    enc.ctx->sample_fmt = AV_SAMPLE_FMT_S16;
    enc.ctx->time_base = AVRational{1, sampleRate};
    if ((fmt.ctx->oformat->flags & AVFMT_GLOBALHEADER) != 0)
        enc.ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    checkAv(avcodec_open2(enc.ctx, codec, nullptr), "avcodec_open2(mkv flac)");
    checkAv(avcodec_parameters_from_context(stream->codecpar, enc.ctx), "avcodec_parameters_from_context");
    stream->time_base = AVRational{1, 1000};

    checkAv(avio_open(&fmt.ctx->pb, outUtf8.c_str(), AVIO_FLAG_WRITE), "avio_open(mkv)");
    checkAv(avformat_write_header(fmt.ctx, nullptr), "avformat_write_header(mkv)");

    // Write 2 valid audio frames (~0.17 s) so decoding enters the steady state.
    const int frameSize = enc.ctx->frame_size > 0 ? enc.ctx->frame_size : 4096;
    FrameGuard frame;
    frame.frame = av_frame_alloc();
    PacketGuard pkt;
    pkt.pkt = av_packet_alloc();

    for (int f = 0; f < 2; ++f)
    {
        av_frame_unref(frame.frame);
        frame.frame->nb_samples = frameSize;
        frame.frame->format = AV_SAMPLE_FMT_S16;
        frame.frame->sample_rate = sampleRate;
        checkAv(av_channel_layout_copy(&frame.frame->ch_layout, &enc.ctx->ch_layout), "av_channel_layout_copy");
        checkAv(av_frame_get_buffer(frame.frame, 0), "av_frame_get_buffer");
        checkAv(av_frame_make_writable(frame.frame), "av_frame_make_writable");
        auto *dst = reinterpret_cast<std::int16_t *>(frame.frame->data[0]);
        for (int i = 0; i < frameSize * channels; ++i)
            dst[i] = static_cast<std::int16_t>(8000.0 * std::sin(2.0 * std::numbers::pi * 440.0 * i / sampleRate));
        frame.frame->pts = static_cast<std::int64_t>(f) * frameSize;
        checkAv(avcodec_send_frame(enc.ctx, frame.frame), "avcodec_send_frame(mkv)");
        drainEncodedPackets(enc.ctx, fmt.ctx, stream, pkt.pkt);
    }
    checkAv(avcodec_send_frame(enc.ctx, nullptr), "avcodec_send_frame(mkv flush)");
    drainEncodedPackets(enc.ctx, fmt.ctx, stream, pkt.pkt);

    // Append tiny invalid FLAC packets each claiming a large duration (e.g. 1.5 s).
    const std::int64_t durMs = static_cast<std::int64_t>(std::llround(packetDurationSec * 1000.0));
    std::int64_t ptsMs = 250;
    for (int i = 0; i < corruptPacketCount; ++i)
    {
        av_packet_unref(pkt.pkt);
        checkAv(av_new_packet(pkt.pkt, 32), "av_new_packet");
        std::memset(pkt.pkt->data, 0xA5, 32);
        pkt.pkt->stream_index = stream->index;
        pkt.pkt->pts = ptsMs;
        pkt.pkt->dts = ptsMs;
        pkt.pkt->duration = durMs;
        checkAv(av_interleaved_write_frame(fmt.ctx, pkt.pkt), "av_interleaved_write_frame(corrupt)");
        ptsMs += durMs;
    }

    checkAv(av_write_trailer(fmt.ctx), "av_write_trailer(mkv)");
}

void generateMultiFramePacketMkv(const std::filesystem::path &path, int sampleRate, int channels,
                                 const std::vector<float> &interleaved)
{
    const std::string outUtf8 = detail::pathToUtf8(path);

    const AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_FLAC);
    if (codec == nullptr)
        throw std::runtime_error("Native flac encoder not found");

    CodecCtxGuard enc;
    enc.ctx = avcodec_alloc_context3(codec);
    enc.ctx->sample_rate = sampleRate;
    av_channel_layout_default(&enc.ctx->ch_layout, channels);
    enc.ctx->sample_fmt = AV_SAMPLE_FMT_S16;
    enc.ctx->time_base = AVRational{1, sampleRate};
    enc.ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    checkAv(avcodec_open2(enc.ctx, codec, nullptr), "avcodec_open2(multi-frame flac)");

    const int frameSize = enc.ctx->frame_size > 0 ? enc.ctx->frame_size : 4096;
    const std::int64_t totalFrames = static_cast<std::int64_t>(interleaved.size() / static_cast<std::size_t>(channels));

    // Encode all individual FLAC frames into memory first.
    struct EncodedFrame
    {
        std::vector<std::uint8_t> bytes;
        std::int64_t pts = 0;
        std::int64_t duration = 0;
    };
    std::vector<EncodedFrame> encodedFrames;

    FrameGuard frame;
    frame.frame = av_frame_alloc();
    PacketGuard pkt;
    pkt.pkt = av_packet_alloc();

    auto collect = [&] {
        for (;;)
        {
            const int r = avcodec_receive_packet(enc.ctx, pkt.pkt);
            if (r == AVERROR(EAGAIN) || r == AVERROR_EOF)
                break;
            checkAv(r, "avcodec_receive_packet(multi-frame)");
            EncodedFrame ef;
            ef.bytes.assign(pkt.pkt->data, pkt.pkt->data + pkt.pkt->size);
            ef.pts = pkt.pkt->pts;
            ef.duration = pkt.pkt->duration;
            encodedFrames.push_back(std::move(ef));
            av_packet_unref(pkt.pkt);
        }
    };

    for (std::int64_t offset = 0; offset < totalFrames;)
    {
        const int n = static_cast<int>(std::min<std::int64_t>(frameSize, totalFrames - offset));
        av_frame_unref(frame.frame);
        frame.frame->nb_samples = n;
        frame.frame->format = AV_SAMPLE_FMT_S16;
        frame.frame->sample_rate = sampleRate;
        checkAv(av_channel_layout_copy(&frame.frame->ch_layout, &enc.ctx->ch_layout), "av_channel_layout_copy");
        checkAv(av_frame_get_buffer(frame.frame, 0), "av_frame_get_buffer");
        checkAv(av_frame_make_writable(frame.frame), "av_frame_make_writable");

        auto *dst = reinterpret_cast<std::int16_t *>(frame.frame->data[0]);
        for (int i = 0; i < n * channels; ++i)
        {
            const float c = std::clamp(interleaved[static_cast<std::size_t>(offset * channels + i)], -1.0f, 1.0f);
            dst[i] = static_cast<std::int16_t>(std::llround(c * 32767.0));
        }
        frame.frame->pts = offset;
        checkAv(avcodec_send_frame(enc.ctx, frame.frame), "avcodec_send_frame(multi-frame)");
        collect();
        offset += n;
    }
    checkAv(avcodec_send_frame(enc.ctx, nullptr), "avcodec_send_frame(multi-frame flush)");
    collect();

    // Mux into Matroska bundling 2 consecutive FLAC frames per MKV packet.
    // Matroska does not re-parse FLAC blocks, so the decoder receives 2 frames
    // per packet and clears PTS on the second frame (libavcodec/decode.c:518-526).
    OutFmtGuard fmt;
    checkAv(avformat_alloc_output_context2(&fmt.ctx, nullptr, "matroska", outUtf8.c_str()),
            "avformat_alloc_output_context2(multi-frame mkv)");
    AVStream *stream = avformat_new_stream(fmt.ctx, codec);
    checkAv(avcodec_parameters_from_context(stream->codecpar, enc.ctx), "avcodec_parameters_from_context");
    stream->time_base = AVRational{1, sampleRate};

    checkAv(avio_open(&fmt.ctx->pb, outUtf8.c_str(), AVIO_FLAG_WRITE), "avio_open(multi-frame mkv)");
    checkAv(avformat_write_header(fmt.ctx, nullptr), "avformat_write_header(multi-frame mkv)");

    for (std::size_t i = 0; i < encodedFrames.size(); i += 2)
    {
        const bool hasPair = (i + 1) < encodedFrames.size();
        const std::size_t totalBytes =
            encodedFrames[i].bytes.size() + (hasPair ? encodedFrames[i + 1].bytes.size() : 0);

        av_packet_unref(pkt.pkt);
        checkAv(av_new_packet(pkt.pkt, static_cast<int>(totalBytes)), "av_new_packet(multi-frame)");
        std::memcpy(pkt.pkt->data, encodedFrames[i].bytes.data(), encodedFrames[i].bytes.size());
        if (hasPair)
        {
            std::memcpy(pkt.pkt->data + encodedFrames[i].bytes.size(), encodedFrames[i + 1].bytes.data(),
                        encodedFrames[i + 1].bytes.size());
        }
        pkt.pkt->stream_index = stream->index;
        pkt.pkt->pts = av_rescale_q(encodedFrames[i].pts, enc.ctx->time_base, stream->time_base);
        pkt.pkt->dts = pkt.pkt->pts;
        const std::int64_t combinedDur = encodedFrames[i].duration + (hasPair ? encodedFrames[i + 1].duration : 0);
        pkt.pkt->duration = av_rescale_q(combinedDur, enc.ctx->time_base, stream->time_base);
        checkAv(av_interleaved_write_frame(fmt.ctx, pkt.pkt), "av_interleaved_write_frame(multi-frame)");
    }

    checkAv(av_write_trailer(fmt.ctx), "av_write_trailer(multi-frame mkv)");
}

void generatePausedMkv(const std::filesystem::path &path, int sampleRate, int channels, double seg1Sec, double pauseSec,
                       double seg2Sec, double clickOffsetInSeg2Sec)
{
    generatePerturbedMkv(path, sampleRate, channels, seg1Sec, pauseSec, seg2Sec, clickOffsetInSeg2Sec,
                         PtsPerturbationMode::None, 0.0);
}

void generatePerturbedMkv(const std::filesystem::path &path, int sampleRate, int channels, double seg1Sec,
                          double pauseSec, double seg2Sec, double clickOffsetInSeg2Sec, PtsPerturbationMode mode,
                          double param, std::uint32_t seed, bool corruptFirstSeg2Packet)
{
    const std::string outUtf8 = detail::pathToUtf8(path);

    const AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_FLAC);
    if (codec == nullptr)
        throw std::runtime_error("Native flac encoder not found");

    CodecCtxGuard enc;
    enc.ctx = avcodec_alloc_context3(codec);
    enc.ctx->sample_rate = sampleRate;
    av_channel_layout_default(&enc.ctx->ch_layout, channels);
    enc.ctx->sample_fmt = AV_SAMPLE_FMT_S16;
    enc.ctx->time_base = AVRational{1, sampleRate};
    enc.ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    checkAv(avcodec_open2(enc.ctx, codec, nullptr), "avcodec_open2(perturbed flac)");

    OutFmtGuard fmt;
    checkAv(avformat_alloc_output_context2(&fmt.ctx, nullptr, "matroska", outUtf8.c_str()),
            "avformat_alloc_output_context2(perturbed mkv)");
    AVStream *stream = avformat_new_stream(fmt.ctx, codec);
    checkAv(avcodec_parameters_from_context(stream->codecpar, enc.ctx), "avcodec_parameters_from_context");
    stream->time_base = AVRational{1, 1000};

    checkAv(avio_open(&fmt.ctx->pb, outUtf8.c_str(), AVIO_FLAG_WRITE), "avio_open(perturbed mkv)");
    checkAv(avformat_write_header(fmt.ctx, nullptr), "avformat_write_header(perturbed mkv)");

    const int frameSize = enc.ctx->frame_size > 0 ? enc.ctx->frame_size : 4096;
    FrameGuard frame;
    frame.frame = av_frame_alloc();
    PacketGuard pkt;
    pkt.pkt = av_packet_alloc();

    std::mt19937 rng(seed);
    std::int64_t packetIndex = 0;
    std::int64_t lastWrittenPtsMs = -1;

    auto writeSegment = [&](const std::vector<float> &samples, double startTimeSec, bool corruptFirstPacket) {
        // Re-open encoder per segment so FLAC frame sample numbering resets cleanly
        // and Matroska packet timestamps define the exact sparse timeline.
        CodecCtxGuard segEnc;
        segEnc.ctx = avcodec_alloc_context3(codec);
        segEnc.ctx->sample_rate = sampleRate;
        av_channel_layout_default(&segEnc.ctx->ch_layout, channels);
        segEnc.ctx->sample_fmt = AV_SAMPLE_FMT_S16;
        segEnc.ctx->time_base = AVRational{1, sampleRate};
        segEnc.ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        checkAv(avcodec_open2(segEnc.ctx, codec, nullptr), "avcodec_open2(perturbed segment)");

        const std::int64_t totalFrames = static_cast<std::int64_t>(samples.size() / static_cast<std::size_t>(channels));
        const std::int64_t basePtsSamples = static_cast<std::int64_t>(std::llround(startTimeSec * sampleRate));
        std::int64_t segPacketIndex = 0;

        auto drainSeg = [&] {
            for (;;)
            {
                const int r = avcodec_receive_packet(segEnc.ctx, pkt.pkt);
                if (r == AVERROR(EAGAIN) || r == AVERROR_EOF)
                    break;
                checkAv(r, "avcodec_receive_packet(perturbed)");
                if (corruptFirstPacket && segPacketIndex == 0 && pkt.pkt->data != nullptr && pkt.pkt->size > 0)
                {
                    checkAv(av_packet_make_writable(pkt.pkt), "av_packet_make_writable(perturbed corrupt)");
                    std::memset(pkt.pkt->data, 0xAA, static_cast<std::size_t>(pkt.pkt->size));
                }
                pkt.pkt->pts += basePtsSamples;
                const double nominalSec = static_cast<double>(pkt.pkt->pts) / static_cast<double>(sampleRate);
                std::int64_t ptsMs = av_rescale_q(pkt.pkt->pts, segEnc.ctx->time_base, stream->time_base);

                switch (mode)
                {
                case PtsPerturbationMode::None:
                    break;
                case PtsPerturbationMode::AlternatingDelayMs:
                    if ((packetIndex % 2) == 1)
                        ptsMs += static_cast<std::int64_t>(std::llround(param));
                    break;
                case PtsPerturbationMode::PseudoRandomJitterMs: {
                    const int maxJitter = static_cast<int>(std::llround(param));
                    std::uniform_int_distribution<int> dist(-maxJitter, maxJitter);
                    ptsMs += dist(rng);
                    if (ptsMs < 0)
                        ptsMs = 0;
                    if (lastWrittenPtsMs >= 0 && ptsMs <= lastWrittenPtsMs)
                        ptsMs = lastWrittenPtsMs + 1;
                    break;
                }
                case PtsPerturbationMode::LinearDriftFraction:
                    ptsMs = static_cast<std::int64_t>(std::llround(nominalSec * (1.0 + param) * 1000.0));
                    if (lastWrittenPtsMs >= 0 && ptsMs <= lastWrittenPtsMs)
                        ptsMs = lastWrittenPtsMs + 1;
                    break;
                }

                pkt.pkt->pts = ptsMs;
                pkt.pkt->dts = ptsMs;
                pkt.pkt->duration = av_rescale_q(pkt.pkt->duration, segEnc.ctx->time_base, stream->time_base);
                pkt.pkt->stream_index = stream->index;
                lastWrittenPtsMs = ptsMs;
                ++packetIndex;
                ++segPacketIndex;
                checkAv(av_interleaved_write_frame(fmt.ctx, pkt.pkt), "av_interleaved_write_frame(perturbed)");
                av_packet_unref(pkt.pkt);
            }
        };

        for (std::int64_t offset = 0; offset < totalFrames;)
        {
            const int n = static_cast<int>(std::min<std::int64_t>(frameSize, totalFrames - offset));
            av_frame_unref(frame.frame);
            frame.frame->nb_samples = n;
            frame.frame->format = AV_SAMPLE_FMT_S16;
            frame.frame->sample_rate = sampleRate;
            checkAv(av_channel_layout_copy(&frame.frame->ch_layout, &segEnc.ctx->ch_layout), "av_channel_layout_copy");
            checkAv(av_frame_get_buffer(frame.frame, 0), "av_frame_get_buffer");
            checkAv(av_frame_make_writable(frame.frame), "av_frame_make_writable");

            auto *dst = reinterpret_cast<std::int16_t *>(frame.frame->data[0]);
            for (int i = 0; i < n * channels; ++i)
            {
                const float c = std::clamp(samples[static_cast<std::size_t>(offset * channels + i)], -1.0f, 1.0f);
                dst[i] = static_cast<std::int16_t>(std::llround(c * 32767.0));
            }
            frame.frame->pts = offset;
            checkAv(avcodec_send_frame(segEnc.ctx, frame.frame), "avcodec_send_frame(perturbed)");
            drainSeg();
            offset += n;
        }
        checkAv(avcodec_send_frame(segEnc.ctx, nullptr), "avcodec_send_frame(perturbed flush)");
        drainSeg();
    };

    const auto injectClick = [&](std::vector<float> &buf, std::int64_t totalFrames, double clickOffsetSec) {
        if (clickOffsetSec < 0.0)
            return;
        const auto clickFrame = static_cast<std::int64_t>(std::llround(clickOffsetSec * sampleRate));
        for (int k = -3; k <= 3; ++k)
        {
            const std::int64_t idx = clickFrame + k;
            if (idx < 0 || idx >= totalFrames)
                continue;
            const double w = 0.5 * (1.0 + std::cos(std::numbers::pi * static_cast<double>(k) / 4.0));
            for (int c = 0; c < channels; ++c)
            {
                buf[static_cast<std::size_t>(idx) * static_cast<std::size_t>(channels) + static_cast<std::size_t>(c)] =
                    static_cast<float>(0.95 * w);
            }
        }
    };

    const auto seg1Frames = static_cast<std::int64_t>(std::llround(seg1Sec * sampleRate));
    auto seg1 = generateSine(sampleRate, channels, seg1Frames, 220.0, 0.2);
    if (seg2Sec <= 0.0)
    {
        injectClick(seg1, seg1Frames, clickOffsetInSeg2Sec);
        writeSegment(seg1, 0.0, false);
    }
    else
    {
        const auto seg2Frames = static_cast<std::int64_t>(std::llround(seg2Sec * sampleRate));
        auto seg2 = generateSine(sampleRate, channels, seg2Frames, 220.0, 0.15);
        injectClick(seg2, seg2Frames, clickOffsetInSeg2Sec);
        writeSegment(seg1, 0.0, false);
        writeSegment(seg2, seg1Sec + pauseSec, corruptFirstSeg2Packet);
    }
    checkAv(av_write_trailer(fmt.ctx), "av_write_trailer(perturbed mkv)");
}

void generateLeadingCorruptMkv(const std::filesystem::path &path, int sampleRate, int channels, bool includeVideo,
                               double videoDurationSec, double audioStartOffsetSec, double corruptFirstDurationSec,
                               double validDurationSec, double clickTimeFromZeroSec)
{
    const std::string outUtf8 = detail::pathToUtf8(path);

    OutFmtGuard fmt;
    checkAv(avformat_alloc_output_context2(&fmt.ctx, nullptr, "matroska", outUtf8.c_str()),
            "avformat_alloc_output_context2(leading corrupt mkv)");

    AVStream *vStream = nullptr;
    CodecCtxGuard vEnc;
    constexpr int kFps = 10;
    if (includeVideo)
    {
        const AVCodec *vCodec = avcodec_find_encoder(AV_CODEC_ID_MPEG4);
        if (vCodec == nullptr)
            throw std::runtime_error("Native mpeg4 video encoder not found");
        vStream = avformat_new_stream(fmt.ctx, vCodec);
        vEnc.ctx = avcodec_alloc_context3(vCodec);
        vEnc.ctx->width = 64;
        vEnc.ctx->height = 64;
        vEnc.ctx->pix_fmt = AV_PIX_FMT_YUV420P;
        vEnc.ctx->time_base = AVRational{1, kFps};
        vEnc.ctx->framerate = AVRational{kFps, 1};
        vEnc.ctx->bit_rate = 100000;
        vEnc.ctx->gop_size = 5;
        vEnc.ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        checkAv(avcodec_open2(vEnc.ctx, vCodec, nullptr), "avcodec_open2(leading corrupt video)");
        checkAv(avcodec_parameters_from_context(vStream->codecpar, vEnc.ctx), "avcodec_parameters_from_context(video)");
        vStream->time_base = AVRational{1, 1000};
    }

    const AVCodec *aCodec = avcodec_find_encoder(AV_CODEC_ID_FLAC);
    if (aCodec == nullptr)
        throw std::runtime_error("Native flac encoder not found");

    AVStream *aStream = avformat_new_stream(fmt.ctx, aCodec);
    CodecCtxGuard aEnc;
    aEnc.ctx = avcodec_alloc_context3(aCodec);
    aEnc.ctx->sample_rate = sampleRate;
    av_channel_layout_default(&aEnc.ctx->ch_layout, channels);
    aEnc.ctx->sample_fmt = AV_SAMPLE_FMT_S16;
    aEnc.ctx->time_base = AVRational{1, sampleRate};
    aEnc.ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    checkAv(avcodec_open2(aEnc.ctx, aCodec, nullptr), "avcodec_open2(leading corrupt audio)");
    checkAv(avcodec_parameters_from_context(aStream->codecpar, aEnc.ctx), "avcodec_parameters_from_context(audio)");
    aStream->time_base = AVRational{1, 1000};

    checkAv(avio_open(&fmt.ctx->pb, outUtf8.c_str(), AVIO_FLAG_WRITE), "avio_open(leading corrupt mkv)");
    checkAv(avformat_write_header(fmt.ctx, nullptr), "avformat_write_header(leading corrupt mkv)");

    PacketGuard pkt;
    pkt.pkt = av_packet_alloc();

    if (includeVideo && vEnc.ctx != nullptr && vStream != nullptr)
    {
        const int totalVideoFrames = std::max(1, static_cast<int>(std::llround(videoDurationSec * kFps)));
        FrameGuard vFrame;
        vFrame.frame = av_frame_alloc();
        vFrame.frame->format = vEnc.ctx->pix_fmt;
        vFrame.frame->width = vEnc.ctx->width;
        vFrame.frame->height = vEnc.ctx->height;
        checkAv(av_frame_get_buffer(vFrame.frame, 0), "av_frame_get_buffer(video)");
        for (int i = 0; i < totalVideoFrames; ++i)
        {
            checkAv(av_frame_make_writable(vFrame.frame), "av_frame_make_writable(video)");
            std::memset(vFrame.frame->data[0], 80,
                        static_cast<std::size_t>(vFrame.frame->linesize[0] * vFrame.frame->height));
            std::memset(vFrame.frame->data[1], 128,
                        static_cast<std::size_t>(vFrame.frame->linesize[1] * (vFrame.frame->height / 2)));
            std::memset(vFrame.frame->data[2], 128,
                        static_cast<std::size_t>(vFrame.frame->linesize[2] * (vFrame.frame->height / 2)));
            vFrame.frame->pts = i;
            checkAv(avcodec_send_frame(vEnc.ctx, vFrame.frame), "avcodec_send_frame(video)");
            drainEncodedPackets(vEnc.ctx, fmt.ctx, vStream, pkt.pkt);
        }
        checkAv(avcodec_send_frame(vEnc.ctx, nullptr), "avcodec_send_frame(video flush)");
        drainEncodedPackets(vEnc.ctx, fmt.ctx, vStream, pkt.pkt);
    }

    // Packet 0: undecodable garbage at audioStartOffsetSec lasting corruptFirstDurationSec.
    const std::int64_t corruptPtsMs = static_cast<std::int64_t>(std::llround(audioStartOffsetSec * 1000.0));
    const std::int64_t corruptDurMs = static_cast<std::int64_t>(std::llround(corruptFirstDurationSec * 1000.0));
    av_packet_unref(pkt.pkt);
    checkAv(av_new_packet(pkt.pkt, 32), "av_new_packet(leading corrupt)");
    std::memset(pkt.pkt->data, 0xA5, 32);
    pkt.pkt->stream_index = aStream->index;
    pkt.pkt->pts = corruptPtsMs;
    pkt.pkt->dts = corruptPtsMs;
    pkt.pkt->duration = corruptDurMs;
    checkAv(av_interleaved_write_frame(fmt.ctx, pkt.pkt), "av_interleaved_write_frame(leading corrupt)");

    // Valid audio starting at audioStartOffsetSec + corruptFirstDurationSec,
    // containing a sharp click at clickTimeFromZeroSec.
    const double validStartSec = audioStartOffsetSec + corruptFirstDurationSec;
    const auto validFrames = static_cast<std::int64_t>(std::llround(validDurationSec * sampleRate));
    auto validSamples = generateSine(sampleRate, channels, validFrames, 220.0, 0.15);
    const auto clickInValid =
        static_cast<std::int64_t>(std::llround((clickTimeFromZeroSec - validStartSec) * sampleRate));
    for (int k = -3; k <= 3; ++k)
    {
        const std::int64_t idx = clickInValid + k;
        if (idx < 0 || idx >= validFrames)
            continue;
        const double w = 0.5 * (1.0 + std::cos(std::numbers::pi * static_cast<double>(k) / 4.0));
        for (int c = 0; c < channels; ++c)
            validSamples[static_cast<std::size_t>(idx) * static_cast<std::size_t>(channels) +
                         static_cast<std::size_t>(c)] = static_cast<float>(0.95 * w);
    }

    const int frameSize = aEnc.ctx->frame_size > 0 ? aEnc.ctx->frame_size : 4096;
    const std::int64_t basePtsSamples = static_cast<std::int64_t>(std::llround(validStartSec * sampleRate));
    FrameGuard aFrame;
    aFrame.frame = av_frame_alloc();

    auto drainValid = [&] {
        for (;;)
        {
            const int r = avcodec_receive_packet(aEnc.ctx, pkt.pkt);
            if (r == AVERROR(EAGAIN) || r == AVERROR_EOF)
                break;
            checkAv(r, "avcodec_receive_packet(leading valid)");
            pkt.pkt->pts += basePtsSamples;
            pkt.pkt->dts = pkt.pkt->pts;
            av_packet_rescale_ts(pkt.pkt, aEnc.ctx->time_base, aStream->time_base);
            pkt.pkt->stream_index = aStream->index;
            checkAv(av_interleaved_write_frame(fmt.ctx, pkt.pkt), "av_interleaved_write_frame(leading valid)");
            av_packet_unref(pkt.pkt);
        }
    };

    for (std::int64_t offset = 0; offset < validFrames;)
    {
        const int n = static_cast<int>(std::min<std::int64_t>(frameSize, validFrames - offset));
        av_frame_unref(aFrame.frame);
        aFrame.frame->nb_samples = n;
        aFrame.frame->format = AV_SAMPLE_FMT_S16;
        aFrame.frame->sample_rate = sampleRate;
        checkAv(av_channel_layout_copy(&aFrame.frame->ch_layout, &aEnc.ctx->ch_layout), "av_channel_layout_copy");
        checkAv(av_frame_get_buffer(aFrame.frame, 0), "av_frame_get_buffer");
        checkAv(av_frame_make_writable(aFrame.frame), "av_frame_make_writable");
        auto *dst = reinterpret_cast<std::int16_t *>(aFrame.frame->data[0]);
        for (int i = 0; i < n * channels; ++i)
        {
            const float c = std::clamp(validSamples[static_cast<std::size_t>(offset * channels + i)], -1.0f, 1.0f);
            dst[i] = static_cast<std::int16_t>(std::llround(c * 32767.0));
        }
        aFrame.frame->pts = offset;
        checkAv(avcodec_send_frame(aEnc.ctx, aFrame.frame), "avcodec_send_frame(leading valid)");
        drainValid();
        offset += n;
    }
    checkAv(avcodec_send_frame(aEnc.ctx, nullptr), "avcodec_send_frame(leading valid flush)");
    drainValid();

    checkAv(av_write_trailer(fmt.ctx), "av_write_trailer(leading corrupt mkv)");
}

std::vector<float> recordedAudio(const MkvRecording &recording)
{
    const auto toFrame = [&](double sec) {
        return static_cast<std::int64_t>(std::llround(sec * recording.sampleRate));
    };
    const auto &last = recording.segments.back();
    std::vector<float> audio(static_cast<std::size_t>(toFrame(last.startSec + last.durationSec)), 0.0F);
    for (const auto &segment : recording.segments)
    {
        const std::int64_t end = toFrame(segment.startSec + segment.durationSec);
        for (std::int64_t i = toFrame(segment.startSec); i < end; ++i)
        {
            const double phase = 2.0 * std::numbers::pi * 220.0 * static_cast<double>(i) / recording.sampleRate;
            audio[static_cast<std::size_t>(i)] = static_cast<float>(0.2 * std::sin(phase));
        }
    }
    const std::int64_t click = toFrame(recording.clickSec);
    for (int k = -3; k <= 3; ++k)
        audio.at(static_cast<std::size_t>(click + k)) =
            static_cast<float>(0.475 * (1.0 + std::cos(std::numbers::pi * static_cast<double>(k) / 4.0)));
    // The file stores 16 bits, so this is exactly what comes back.
    for (float &sample : audio)
        sample = std::round(sample * 32768.0F) / 32768.0F;
    return audio;
}

void generateRecordingMkv(const std::filesystem::path &path, const MkvRecording &recording)
{
    const std::string outUtf8 = detail::pathToUtf8(path);
    const std::vector<float> audio = recordedAudio(recording);

    const AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_FLAC);
    if (codec == nullptr)
        throw std::runtime_error("Native flac encoder not found");
    CodecCtxGuard encoders[2]; // Mono and stereo.
    for (int channels = 1; channels <= 2; ++channels)
    {
        auto *ctx = encoders[channels - 1].ctx = avcodec_alloc_context3(codec);
        ctx->sample_rate = recording.sampleRate;
        av_channel_layout_default(&ctx->ch_layout, channels);
        ctx->sample_fmt = AV_SAMPLE_FMT_S16;
        ctx->time_base = AVRational{1, recording.sampleRate};
        ctx->frame_size = recording.samplesPerPacket;
        ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        checkAv(avcodec_open2(ctx, codec, nullptr), "avcodec_open2(recording)");
    }

    OutFmtGuard fmt;
    checkAv(avformat_alloc_output_context2(&fmt.ctx, nullptr, "matroska", outUtf8.c_str()),
            "avformat_alloc_output_context2(recording)");
    AVStream *stream = avformat_new_stream(fmt.ctx, codec);
    checkAv(avcodec_parameters_from_context(stream->codecpar, encoders[0].ctx),
            "avcodec_parameters_from_context(recording)");
    stream->time_base = AVRational{1, 1000};

    constexpr int kVideoSize = 16;
    AVStream *video = nullptr;
    if (recording.withVideo)
    {
        video = avformat_new_stream(fmt.ctx, nullptr);
        video->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
        video->codecpar->codec_id = AV_CODEC_ID_RAWVIDEO;
        video->codecpar->codec_tag = MKTAG('Y', '8', '0', '0');
        video->codecpar->format = AV_PIX_FMT_GRAY8;
        video->codecpar->width = kVideoSize;
        video->codecpar->height = kVideoSize;
        video->time_base = AVRational{1, 1000};
    }

    // Matroska stores only the PTS. A DTS that just counts packets, below any PTS, lets the muxer accept timestamps
    // that go back.
    constexpr std::int64_t kFirstDts = -1000000000;
    fmt.ctx->avoid_negative_ts = AVFMT_AVOID_NEG_TS_DISABLED;

    checkAv(avio_open(&fmt.ctx->pb, outUtf8.c_str(), AVIO_FLAG_WRITE), "avio_open(recording)");
    AVDictionary *muxerOptions = nullptr;
    if (recording.omitDuration)
        av_dict_set(&muxerOptions, "live", "1", 0);
    const int headerRet = avformat_write_header(fmt.ctx, &muxerOptions);
    av_dict_free(&muxerOptions);
    checkAv(headerRet, "avformat_write_header(recording)");

    PacketGuard pkt;
    pkt.pkt = av_packet_alloc();
    if (video != nullptr)
    {
        checkAv(av_new_packet(pkt.pkt, kVideoSize * kVideoSize), "av_new_packet(recording video)");
        std::memset(pkt.pkt->data, 0, static_cast<std::size_t>(pkt.pkt->size));
        pkt.pkt->stream_index = video->index;
        pkt.pkt->pts = 0;
        pkt.pkt->dts = kFirstDts;
        pkt.pkt->flags |= AV_PKT_FLAG_KEY;
        checkAv(av_interleaved_write_frame(fmt.ctx, pkt.pkt), "av_interleaved_write_frame(recording video)");
    }

    FrameGuard frame;
    frame.frame = av_frame_alloc();
    std::int64_t packetIndex = 0;
    for (const auto &segment : recording.segments)
    {
        const auto start = static_cast<std::int64_t>(std::llround(segment.startSec * recording.sampleRate));
        const auto length = static_cast<std::int64_t>(std::llround(segment.durationSec * recording.sampleRate));
        if (length % recording.samplesPerPacket != 0)
            throw std::runtime_error("A recording segment must be a whole number of packets");

        for (std::int64_t offset = start; offset < start + length; offset += recording.samplesPerPacket, ++packetIndex)
        {
            const int channels = packetIndex >= recording.stereoFromPacket ? 2 : 1;
            const auto &enc = encoders[channels - 1];
            av_frame_unref(frame.frame);
            frame.frame->nb_samples = recording.samplesPerPacket;
            frame.frame->format = AV_SAMPLE_FMT_S16;
            frame.frame->sample_rate = recording.sampleRate;
            checkAv(av_channel_layout_copy(&frame.frame->ch_layout, &enc.ctx->ch_layout), "av_channel_layout_copy");
            checkAv(av_frame_get_buffer(frame.frame, 0), "av_frame_get_buffer(recording)");
            auto *dst = reinterpret_cast<std::int16_t *>(frame.frame->data[0]);
            for (int i = 0; i < recording.samplesPerPacket * channels; ++i)
                dst[i] = static_cast<std::int16_t>(audio[static_cast<std::size_t>(offset + i / channels)] * 32768.0F);
            frame.frame->pts = offset;
            checkAv(avcodec_send_frame(enc.ctx, frame.frame), "avcodec_send_frame(recording)");
            checkAv(avcodec_receive_packet(enc.ctx, pkt.pkt), "avcodec_receive_packet(recording)");

            if (recording.isCorrupt && recording.isCorrupt(packetIndex))
            {
                checkAv(av_packet_make_writable(pkt.pkt), "av_packet_make_writable(recording)");
                std::memset(pkt.pkt->data, 0xAA, static_cast<std::size_t>(pkt.pkt->size));
            }
            if (!recording.isLost || !recording.isLost(packetIndex))
            {
                const double sec = static_cast<double>(offset) / recording.sampleRate;
                const double errorMs = recording.timestampErrorMs ? recording.timestampErrorMs(packetIndex, sec) : 0.0;
                pkt.pkt->dts = kFirstDts + 1 + packetIndex;
                pkt.pkt->pts = std::llround(sec * 1000.0 + errorMs);
                pkt.pkt->duration = av_rescale_q(recording.samplesPerPacket, enc.ctx->time_base, stream->time_base);
                pkt.pkt->stream_index = stream->index;
                checkAv(av_interleaved_write_frame(fmt.ctx, pkt.pkt), "av_interleaved_write_frame(recording)");
            }
            av_packet_unref(pkt.pkt);
        }
    }
    checkAv(av_write_trailer(fmt.ctx), "av_write_trailer(recording)");
}

std::vector<float> generateSine(int sampleRate, int channels, std::int64_t frames, double freqHz, double amplitude)
{
    std::vector<float> out(static_cast<std::size_t>(frames) * static_cast<std::size_t>(channels), 0.0f);
    for (std::int64_t f = 0; f < frames; ++f)
    {
        const double t = static_cast<double>(f) / static_cast<double>(sampleRate);
        const auto s = static_cast<float>(amplitude * std::sin(2.0 * std::numbers::pi * freqHz * t));
        for (int c = 0; c < channels; ++c)
            out[static_cast<std::size_t>(f) * static_cast<std::size_t>(channels) + static_cast<std::size_t>(c)] = s;
    }
    return out;
}

std::vector<float> generateClick(int sampleRate, int channels, std::int64_t frames, std::int64_t clickCenterFrame,
                                 double amplitude)
{
    (void)sampleRate;
    std::vector<float> out(static_cast<std::size_t>(frames) * static_cast<std::size_t>(channels), 0.0f);
    for (int k = -3; k <= 3; ++k)
    {
        const std::int64_t idx = clickCenterFrame + k;
        if (idx < 0 || idx >= frames)
            continue;
        const double w = 0.5 * (1.0 + std::cos(std::numbers::pi * static_cast<double>(k) / 4.0));
        const auto s = static_cast<float>(amplitude * w);
        for (int c = 0; c < channels; ++c)
            out[static_cast<std::size_t>(idx) * static_cast<std::size_t>(channels) + static_cast<std::size_t>(c)] = s;
    }
    return out;
}

double estimateDominantFrequencyHz(const std::vector<float> &interleaved, int channels, int channelIndex,
                                   int sampleRate, std::int64_t startFrame, std::int64_t frameCount)
{
    // Zero-crossing estimator over a clean steady-state window of a pure sine wave.
    const std::int64_t totalFrames = static_cast<std::int64_t>(interleaved.size() / static_cast<std::size_t>(channels));
    const std::int64_t endFrame = std::min(totalFrames, startFrame + frameCount);
    if (endFrame - startFrame < 16)
        return 0.0;

    auto sampleAt = [&](std::int64_t f) -> double {
        return static_cast<double>(interleaved[static_cast<std::size_t>(f) * static_cast<std::size_t>(channels) +
                                               static_cast<std::size_t>(channelIndex)]);
    };

    double firstCrossing = -1.0;
    double lastCrossing = -1.0;
    int crossings = 0;
    double prev = sampleAt(startFrame);
    for (std::int64_t f = startFrame + 1; f < endFrame; ++f)
    {
        const double cur = sampleAt(f);
        if (prev <= 0.0 && cur > 0.0)
        {
            const double frac = (cur - prev) > 0.0 ? (-prev / (cur - prev)) : 0.0;
            const double exact = static_cast<double>(f - 1) + frac;
            if (firstCrossing < 0.0)
                firstCrossing = exact;
            lastCrossing = exact;
            ++crossings;
        }
        prev = cur;
    }

    if (crossings < 2 || lastCrossing <= firstCrossing)
        return 0.0;

    const double avgPeriodSamples = (lastCrossing - firstCrossing) / static_cast<double>(crossings - 1);
    return static_cast<double>(sampleRate) / avgPeriodSamples;
}

double measurePeakAmplitude(const std::vector<float> &interleaved, int channels, int channelIndex,
                            std::int64_t startFrame, std::int64_t frameCount)
{
    const std::int64_t totalFrames = static_cast<std::int64_t>(interleaved.size() / static_cast<std::size_t>(channels));
    const std::int64_t endFrame = std::min(totalFrames, startFrame + frameCount);
    double peak = 0.0;
    for (std::int64_t f = startFrame; f < endFrame; ++f)
    {
        const double v =
            std::abs(static_cast<double>(interleaved[static_cast<std::size_t>(f) * static_cast<std::size_t>(channels) +
                                                     static_cast<std::size_t>(channelIndex)]));
        if (v > peak)
            peak = v;
    }
    return peak;
}

double measureRmsAmplitude(const std::vector<float> &interleaved, int channels, int channelIndex,
                           std::int64_t startFrame, std::int64_t frameCount)
{
    const std::int64_t totalFrames = static_cast<std::int64_t>(interleaved.size() / static_cast<std::size_t>(channels));
    const std::int64_t endFrame = std::min(totalFrames, startFrame + frameCount);
    if (endFrame <= startFrame)
        return 0.0;

    double sumSq = 0.0;
    for (std::int64_t f = startFrame; f < endFrame; ++f)
    {
        const double v =
            static_cast<double>(interleaved[static_cast<std::size_t>(f) * static_cast<std::size_t>(channels) +
                                            static_cast<std::size_t>(channelIndex)]);
        sumSq += v * v;
    }
    return std::sqrt(sumSq / static_cast<double>(endFrame - startFrame));
}

std::int64_t findPeakFrame(const std::vector<float> &interleaved, int channels, int channelIndex,
                           std::int64_t startFrame, std::int64_t frameCount)
{
    const std::int64_t totalFrames = static_cast<std::int64_t>(interleaved.size() / static_cast<std::size_t>(channels));
    const std::int64_t endFrame = std::min(totalFrames, startFrame + frameCount);
    double peak = -1.0;
    std::int64_t peakIdx = startFrame;
    for (std::int64_t f = startFrame; f < endFrame; ++f)
    {
        const double v =
            std::abs(static_cast<double>(interleaved[static_cast<std::size_t>(f) * static_cast<std::size_t>(channels) +
                                                     static_cast<std::size_t>(channelIndex)]));
        if (v > peak)
        {
            peak = v;
            peakIdx = f;
        }
    }
    return peakIdx;
}

bool hasSilentGap(const std::vector<float> &interleaved, int channels, std::int64_t startFrame, std::int64_t frameCount,
                  std::int64_t minSilentFrames, float threshold)
{
    const std::int64_t totalFrames = static_cast<std::int64_t>(interleaved.size() / static_cast<std::size_t>(channels));
    const std::int64_t endFrame = std::min(totalFrames, startFrame + frameCount);
    std::int64_t run = 0;
    for (std::int64_t f = std::max<std::int64_t>(0, startFrame); f < endFrame; ++f)
    {
        bool silent = true;
        for (int c = 0; c < channels; ++c)
        {
            if (std::fabs(interleaved[static_cast<std::size_t>(f) * static_cast<std::size_t>(channels) +
                                      static_cast<std::size_t>(c)]) >= threshold)
            {
                silent = false;
                break;
            }
        }
        if (silent)
        {
            if (++run >= minSilentFrames)
                return true;
        }
        else
        {
            run = 0;
        }
    }
    return false;
}

ScopedTempDir::ScopedTempDir(const std::string &prefix)
{
    static std::atomic<std::uint64_t> counter{0};
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto seq = counter.fetch_add(1);
    path_ = std::filesystem::temp_directory_path() /
            ("deejai_" + prefix + "_" + std::to_string(stamp) + "_" + std::to_string(seq));
    std::filesystem::create_directories(detail::toNativeLongPath(path_));
}

ScopedTempDir::~ScopedTempDir()
{
    std::error_code ec;
    std::filesystem::remove_all(detail::toNativeLongPath(path_), ec);
}

std::filesystem::path testDataDir()
{
    return std::filesystem::path(DEEJAI_MEDIA_TESTDATA_DIR);
}

std::filesystem::path beatModelPath()
{
    // MSVC compiles the literal as UTF-8, which the narrow path constructor would misread.
    return detail::utf8ToPath(DEEJAI_BEAT_MODEL);
}

bool setDrumHit(std::vector<float> &mono, int sampleRate, double seconds, DrumHit hit)
{
    const auto start = static_cast<std::size_t>(std::lround(sampleRate * seconds));
    const auto length = static_cast<unsigned>(sampleRate / 10);
    if (start + length > mono.size())
        return false;
    for (unsigned i = 0; i < length; ++i)
    {
        const double t = static_cast<double>(i) / sampleRate;
        constexpr double tau = 2 * std::numbers::pi;
        // Fixed unsigned arithmetic keeps the noise identical across platforms.
        const unsigned seed = i * 1664525u + 1013904223u;
        const double noise = (seed * seed % 65536u) / 32768.0 - 1;
        double x = 0.09 * std::exp(-90 * t) * noise;
        if (hit == DrumHit::Downbeat || hit == DrumHit::Kick)
            x += (hit == DrumHit::Downbeat ? 0.5 : 0.23) * std::exp(-25 * t) *
                 std::sin(tau * (55 * t - 2 * std::exp(-60 * t)));
        if (hit == DrumHit::Snare)
            x += 0.35 * std::exp(-30 * t) * noise;
        if (hit == DrumHit::Downbeat)
            x += 0.3 * std::exp(-10 * t) * noise + 0.18 * std::sin(tau * 440 * t);
        mono[start + i] = static_cast<std::int16_t>(x * 32767) / 32768.0f;
    }
    return true;
}

void addBeats(std::vector<DrumBeat> &beats, double start, double bpm, int count, int position)
{
    for (int i = 0; i < count; ++i)
        beats.push_back({start + i * 60 / bpm, (position + i) % 4});
}

std::vector<float> drumTrack(int sampleRate, double seconds, const std::vector<DrumBeat> &beats)
{
    using enum DrumHit;
    constexpr std::array bar{Downbeat, Snare, Kick, Snare};
    std::vector<float> mono(static_cast<std::size_t>(std::lround(seconds * sampleRate)));
    for (std::size_t i = 0; i < beats.size(); ++i)
    {
        const auto [time, position] = beats[i];
        setDrumHit(mono, sampleRate, time, bar.at(static_cast<std::size_t>(position)));
        if (i + 1 < beats.size() && beats[i + 1].seconds - time < 1.2)
            setDrumHit(mono, sampleRate, (time + beats[i + 1].seconds) / 2, Hat);
    }
    return mono;
}

void addPad(std::vector<float> &mono, int sampleRate)
{
    for (std::size_t i = 0; i < mono.size(); ++i)
    {
        const double t = static_cast<double>(i) / sampleRate;
        double x = 0;
        for (const double hz : {220.0, 261.63, 329.63})
            x += std::sin(2 * std::numbers::pi * hz * t);
        mono[i] += static_cast<float>(0.06 * x * (0.8 + 0.2 * std::sin(2 * std::numbers::pi * 0.07 * t)));
    }
}

Onset findOnset(const std::vector<float> &stereo, int channel, double expected, double hz, int rate)
{
    constexpr double tau = 2 * std::numbers::pi;
    const int window = rate / 2000;
    const auto total = static_cast<std::int64_t>(stereo.size() / 2);
    const auto first = std::llround(expected - 0.03 * rate);
    const int length = static_cast<int>(0.06 * rate);
    std::vector<double> level(static_cast<std::size_t>(length));
    std::vector<std::array<double, 2>> products(static_cast<std::size_t>(length));
    double inPhase = 0;
    double quadrature = 0;
    for (int k = 0; k < length; ++k)
    {
        const auto frame = first + k;
        const double x = frame >= 0 && frame < total ? stereo[static_cast<std::size_t>(frame * 2 + channel)] : 0.0;
        auto &product = products[static_cast<std::size_t>(k)];
        product = {x * std::cos(tau * hz * k / rate), x * std::sin(tau * hz * k / rate)};
        inPhase += product[0];
        quadrature += product[1];
        if (k >= window)
        {
            inPhase -= products[static_cast<std::size_t>(k - window)][0];
            quadrature -= products[static_cast<std::size_t>(k - window)][1];
        }
        level[static_cast<std::size_t>(std::max(0, k - window / 2))] = 2.0 / window * std::hypot(inPhase, quadrature);
    }
    const auto top = std::max_element(level.begin(), level.end());
    auto at = static_cast<std::size_t>(top - level.begin());
    while (at > 0 && level[at] > 0.5 * *top)
        --at;
    const double rise = level[at + 1] - level[at];
    const double fraction = rise > 0 ? (0.5 * *top - level[at]) / rise : 0.0;
    return {static_cast<double>(first) + static_cast<double>(at) + fraction, *top};
}

std::int64_t residentBytes()
{
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS counters{};
    ::GetProcessMemoryInfo(::GetCurrentProcess(), &counters, sizeof(counters));
    return static_cast<std::int64_t>(counters.WorkingSetSize);
#else
    std::ifstream in("/proc/self/statm");
    std::int64_t pages = 0;
    std::int64_t resident = 0;
    in >> pages >> resident;
    return resident * ::sysconf(_SC_PAGESIZE);
#endif
}
} // namespace deejai::media::test
