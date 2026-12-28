#include "MediaImporter.h"

#include "MediaInternal.h"
#include "PlatformFile.h"
#include "Sha256.h"
#include "WavWriter.h"

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avstring.h>
#include <libavutil/channel_layout.h>
#include <libavutil/error.h>
#include <libavutil/mem.h>
#include <libavutil/opt.h>
#include <libavutil/rational.h>
#include <libavutil/samplefmt.h>
#include <libswresample/swresample.h>
}

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace deejai::media
{
namespace
{
constexpr int kMaxSourceChannels = 64;
constexpr int kAvioBufferSize = 64 * 1024;
constexpr std::int64_t kMaxProbeSizeBytes = 4 * 1024 * 1024;
constexpr std::int64_t kMaxAnalyzeDurationUs = 5 * AV_TIME_BASE;
constexpr int kMaxProbePackets = 2500;
constexpr std::uint64_t kMinReadBudgetBytes = 64ULL * 1024ULL * 1024ULL;
constexpr std::uint64_t kReadAmplificationFactor = 16ULL;
constexpr std::uint64_t kMaxConsecutiveBadPackets = 1024;
constexpr std::uint64_t kMaxTotalBadPackets = 100000;

// Cap leading audio offset in videos to 60 s (~23 MiB stereo float32) so a tiny
// crafted MP4 header cannot expand into gigabytes of leading silence on disk.
constexpr double kMaxVideoAudioOffsetSec = 60.0;

// Cap synthesized silence per corrupt packet and across the entire file so a
// small malicious file with many damaged packets cannot fill the disk.
constexpr int kMaxBadPacketSilenceSec = 2;
constexpr double kMinKnownDamageSilenceCapSec = 2.0;
constexpr double kMaxAbsoluteDamageSilenceCapSec = 60.0;
constexpr double kUnknownDurationDamageSilenceCapSec = 10.0;
constexpr double kKnownDurationDamageSilenceRatio = 0.25;

// Dedicated safety cap for legitimate container PTS pauses (separate from the
// damage silence budget so healthy sparse tracks are never truncated).
// - When container/stream duration is known: allow at most declared duration
//   plus 1 s of tolerance, capped absolutely at 10 minutes (600 s).
// - When it is not declared (common in browser recordings): the same 600 s. A
//   hostile file can declare any duration, so a lower cap would protect nothing.
//   Past the cap, the audio before the pause is kept and the result is truncated.
// - Also enforce a 256 MiB output ceiling across all sample rates/channels so
//   even high-rate hostile files cannot expand into gigabytes of silence.
constexpr double kMaxAbsoluteTimelineGapSilenceSec = 600.0;
constexpr std::uint64_t kMaxTimelineGapSilenceBytes = 256ULL * 1024ULL * 1024ULL;

// Thresholds for telling real pauses and lost packets from inexact timestamps in
// sparse-capable containers (Matroska, MP4, Ogg, etc.). See ContainerClock.
// - 50 ms stays safely above +/-20 ms (40 ms peak-to-peak) PTS jitter seen in
//   mobile/browser recordings.
// - 10 ms single-frame forward step marks where the audio is missing, so slow
//   clock drift alone never opens a hole.
constexpr double kContainerTimelineGapAnchorThresholdSec = 0.050;
constexpr double kContainerTimelineGapStepThresholdSec = 0.010;
// Frames held in memory to confirm a jump, and past frames that show how much the timestamps oscillate.
constexpr std::size_t kContainerLookaheadFrames = 7;
constexpr std::size_t kContainerHistoryFrames = 16;
// Just above the 0.1% of the worst real clocks. The faster the clock may drift, the more lost audio looks like drift.
constexpr double kMaxClockDrift = 0.0012;
// Containers that store milliseconds put consecutive timestamps up to 1 ms off, on either side.
constexpr double kPtsRoundingSec = 0.002;
constexpr double kLostPacketStepSec = 0.003;
// How fast a small jump is forgotten: 1 ms every 5 s. Without it, timestamps that stay late for seconds and come
// back add up their errors when the clock also drifts, and a hole opens in continuous audio.
constexpr double kLostPacketForgetRate = 0.0002;

constexpr int kMaxResamplerChunkFrames = 65536;

// Protocol whitelist name that matches no compiled FFmpeg protocol. Copied to
// child AVFormatContexts by ff_copy_whiteblacklists as defense-in-depth.
constexpr const char *kDisallowAllProtocolsWhitelist = "none";

void silentAvLog(void *, int, const char *, va_list) noexcept
{
}

void initFfmpegLoggingOnce()
{
    static std::once_flag once;
    std::call_once(once, [] {
        av_log_set_level(AV_LOG_QUIET);
        av_log_set_callback(&silentAvLog);
    });
}

std::string avErrorToString(int errnum)
{
    char buf[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(errnum, buf, sizeof(buf));
    return std::string(buf);
}

struct AvFormatDeleter
{
    void operator()(AVFormatContext *ctx) const noexcept
    {
        if (ctx != nullptr)
        {
            // Detach our custom AVIOContext before closing so avformat_close_input
            // never touches memory owned by AvIoGuard.
            ctx->pb = nullptr;
            avformat_close_input(&ctx);
        }
    }
};

struct AvIoGuard
{
    AVIOContext *ctx = nullptr;
    ~AvIoGuard() noexcept
    {
        if (ctx != nullptr)
        {
            av_freep(&ctx->buffer);
            avio_context_free(&ctx);
        }
    }
    AvIoGuard() = default;
    AvIoGuard(const AvIoGuard &) = delete;
    AvIoGuard &operator=(const AvIoGuard &) = delete;
};

struct AvCodecContextDeleter
{
    void operator()(AVCodecContext *ctx) const noexcept
    {
        avcodec_free_context(&ctx);
    }
};

struct AvPacketDeleter
{
    void operator()(AVPacket *pkt) const noexcept
    {
        av_packet_free(&pkt);
    }
};

struct AvFrameDeleter
{
    void operator()(AVFrame *frame) const noexcept
    {
        av_frame_free(&frame);
    }
};

struct SwrContextDeleter
{
    void operator()(SwrContext *swr) const noexcept
    {
        swr_free(&swr);
    }
};

struct AvDictGuard
{
    AVDictionary *dict = nullptr;
    ~AvDictGuard() noexcept
    {
        av_dict_free(&dict);
    }
    AvDictGuard() = default;
    AvDictGuard(const AvDictGuard &) = delete;
    AvDictGuard &operator=(const AvDictGuard &) = delete;
};

struct AvChannelLayoutGuard
{
    AVChannelLayout layout{};
    ~AvChannelLayoutGuard() noexcept
    {
        av_channel_layout_uninit(&layout);
    }
    AvChannelLayoutGuard() = default;
    AvChannelLayoutGuard(const AvChannelLayoutGuard &) = delete;
    AvChannelLayoutGuard &operator=(const AvChannelLayoutGuard &) = delete;
};

struct SafeSourceIo
{
    detail::SourceFile *file = nullptr;
    const std::function<bool()> *isCancelled = nullptr;
    std::uint64_t totalBytesRead = 0;
    std::uint64_t maxBytesRead = kMinReadBudgetBytes;
    bool cancelled = false;
    bool subOpenAttempted = false;
    bool readLimitExceeded = false;
    bool ioError = false;
    std::string ioErrorMessage;
    std::exception_ptr callbackException;

    // Never lets a C++ exception escape through FFmpeg C stack frames.
    bool checkCancelled() noexcept
    {
        if (cancelled || callbackException != nullptr)
            return true;
        if (isCancelled != nullptr && *isCancelled)
        {
            try
            {
                if ((*isCancelled)())
                {
                    cancelled = true;
                    return true;
                }
            }
            catch (...)
            {
                callbackException = std::current_exception();
                return true;
            }
        }
        return false;
    }

    void rethrowIfCallbackThrew() const
    {
        if (callbackException != nullptr)
            std::rethrow_exception(callbackException);
    }
};

int readPacketCallback(void *opaque, std::uint8_t *buf, int bufSize) noexcept
{
    auto *io = static_cast<SafeSourceIo *>(opaque);
    if (io == nullptr || io->file == nullptr || bufSize <= 0)
        return AVERROR(EINVAL);

    if (io->checkCancelled())
        return AVERROR_EXIT;

    if (io->totalBytesRead >= io->maxBytesRead)
    {
        io->readLimitExceeded = true;
        return AVERROR_INVALIDDATA;
    }

    const std::uint64_t remainingBudget = io->maxBytesRead - io->totalBytesRead;
    const std::size_t toRead =
        static_cast<std::size_t>(std::min<std::uint64_t>(static_cast<std::uint64_t>(bufSize), remainingBudget));

    try
    {
        std::size_t got = 0;
        std::string err;
        if (!io->file->read(buf, toRead, got, err))
        {
            io->ioError = true;
            io->ioErrorMessage = std::move(err);
            return AVERROR(EIO);
        }
        if (got == 0)
            return AVERROR_EOF;

        io->totalBytesRead += got;
        return static_cast<int>(got);
    }
    catch (...)
    {
        io->callbackException = std::current_exception();
        return AVERROR_EXIT;
    }
}

std::int64_t seekCallback(void *opaque, std::int64_t offset, int whence) noexcept
{
    auto *io = static_cast<SafeSourceIo *>(opaque);
    if (io == nullptr || io->file == nullptr)
        return AVERROR(EINVAL);

    if (io->checkCancelled())
        return AVERROR_EXIT;

    if ((whence & AVSEEK_SIZE) != 0)
        return static_cast<std::int64_t>(io->file->size());

    const int origin = whence & ~AVSEEK_FORCE;
    if (origin != SEEK_SET && origin != SEEK_CUR && origin != SEEK_END)
        return AVERROR(EINVAL);

    if (origin == SEEK_SET && offset < 0)
        return AVERROR(EINVAL);

    try
    {
        std::int64_t newPos = -1;
        std::string err;
        if (!io->file->seek(offset, origin, newPos, err))
            return AVERROR(EIO);
        return newPos;
    }
    catch (...)
    {
        io->callbackException = std::current_exception();
        return AVERROR_EXIT;
    }
}

int interruptCallback(void *opaque) noexcept
{
    auto *io = static_cast<SafeSourceIo *>(opaque);
    if (io == nullptr)
        return 0;
    if (io->checkCancelled() || io->readLimitExceeded || io->subOpenAttempted)
        return 1;
    return 0;
}

int rejectSubOpenCallback(AVFormatContext *s, AVIOContext **, const char *, int, AVDictionary **) noexcept
{
    if (s != nullptr && s->opaque != nullptr)
    {
        auto *io = static_cast<SafeSourceIo *>(s->opaque);
        io->subOpenAttempted = true;
    }
    return AVERROR(EPERM);
}

int noopSubCloseCallback(AVFormatContext *, AVIOContext *) noexcept
{
    return 0;
}

bool isBlockedDemuxerName(const char *formatNames)
{
    if (formatNames == nullptr)
        return true;

    // Reject playlist, multi-file, sub-context, network, device, image-sequence,
    // and text/subtitle demuxers BEFORE avformat_open_input runs read_header.
    static constexpr std::string_view kBlocked[] = {
        "hls",        "applehttp", "dash",      "concat",     "imf",     "vobsub",      "sap",    "rdt",
        "sdp",        "rtp",       "rtsp",      "dvdvideo",   "image2",  "image2pipe",  "mlv",    "tty",
        "ffmetadata", "bintext",   "xbin",      "adf",        "idf",     "srt",         "webvtt", "ass",
        "lrc",        "microdvd",  "subviewer", "subviewer1", "jacosub", "mpl2",        "mpsub",  "pjs",
        "realtext",   "sami",      "stl",       "vplayer",    "aqtitle", "tedcaptions", "scc",    "mcc",
    };

    std::string_view all(formatNames);
    std::size_t pos = 0;
    while (pos < all.size())
    {
        std::size_t comma = all.find(',', pos);
        if (comma == std::string_view::npos)
            comma = all.size();
        const std::string_view token = all.substr(pos, comma - pos);
        for (std::string_view blocked : kBlocked)
        {
            if (token == blocked)
                return true;
        }
        pos = comma + 1;
    }
    return false;
}

bool isExactDurationDemuxer(const char *formatNames)
{
    if (formatNames == nullptr)
        return false;
    static constexpr std::string_view kExact[] = {"wav", "flac", "aiff"};
    std::string_view all(formatNames);
    std::size_t pos = 0;
    while (pos < all.size())
    {
        std::size_t comma = all.find(',', pos);
        if (comma == std::string_view::npos)
            comma = all.size();
        const std::string_view token = all.substr(pos, comma - pos);
        for (std::string_view name : kExact)
        {
            if (token == name)
                return true;
        }
        pos = comma + 1;
    }
    return false;
}

bool isContiguousElementaryAudioDemuxer(const char *formatNames)
{
    if (formatNames == nullptr)
        return false;
    static constexpr std::string_view kContiguous[] = {"flac", "wav", "aiff", "mp3", "aac"};
    std::string_view all(formatNames);
    std::size_t pos = 0;
    while (pos < all.size())
    {
        std::size_t comma = all.find(',', pos);
        if (comma == std::string_view::npos)
            comma = all.size();
        const std::string_view token = all.substr(pos, comma - pos);
        for (std::string_view name : kContiguous)
        {
            if (token == name)
                return true;
        }
        pos = comma + 1;
    }
    return false;
}

bool hasTruncatedContainerHeader(detail::SourceFile &file, const char *formatNames)
{
    if (formatNames == nullptr)
        return false;

    std::int64_t pos = 0;
    std::string err;
    if (!file.seek(0, SEEK_SET, pos, err))
        return false;

    std::array<std::uint8_t, 36> header{};
    std::size_t got = 0;
    if (!file.read(header.data(), header.size(), got, err) || got < 12)
        return false;

    const auto readLe32 = [](const std::uint8_t *p) -> std::uint32_t {
        return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8U) |
               (static_cast<std::uint32_t>(p[2]) << 16U) | (static_cast<std::uint32_t>(p[3]) << 24U);
    };
    const auto readLe64 = [](const std::uint8_t *p) -> std::uint64_t {
        std::uint64_t v = 0;
        for (int i = 0; i < 8; ++i)
            v |= static_cast<std::uint64_t>(p[i]) << (8U * static_cast<unsigned>(i));
        return v;
    };
    const auto readBe32 = [](const std::uint8_t *p) -> std::uint32_t {
        return (static_cast<std::uint32_t>(p[0]) << 24U) | (static_cast<std::uint32_t>(p[1]) << 16U) |
               (static_cast<std::uint32_t>(p[2]) << 8U) | static_cast<std::uint32_t>(p[3]);
    };

    const std::uint64_t actualSize = file.size();
    if (isExactDurationDemuxer(formatNames))
    {
        if (std::memcmp(header.data(), "RIFF", 4) == 0 && std::memcmp(header.data() + 8, "WAVE", 4) == 0)
        {
            const std::uint32_t riffSize = readLe32(header.data() + 4);
            if (riffSize != 0xFFFFFFFFU && (8ULL + static_cast<std::uint64_t>(riffSize)) > actualSize)
                return true;
        }
        else if (got >= 28 && std::memcmp(header.data(), "RF64", 4) == 0 &&
                 std::memcmp(header.data() + 8, "WAVE", 4) == 0 && std::memcmp(header.data() + 12, "ds64", 4) == 0)
        {
            const std::uint64_t riffSize64 = readLe64(header.data() + 20);
            if (riffSize64 > 0 && riffSize64 <= (std::numeric_limits<std::uint64_t>::max() - 8ULL) &&
                (8ULL + riffSize64) > actualSize)
                return true;
        }
        else if (std::memcmp(header.data(), "FORM", 4) == 0 &&
                 (std::memcmp(header.data() + 8, "AIFF", 4) == 0 || std::memcmp(header.data() + 8, "AIFC", 4) == 0))
        {
            const std::uint32_t formSize = readBe32(header.data() + 4);
            if (formSize != 0xFFFFFFFFU && (8ULL + static_cast<std::uint64_t>(formSize)) > actualSize)
                return true;
        }
        return false;
    }

    // For MP3 with a Xing/Info header, compare the declared stream byte count
    // against the actual file size on disk.
    if (std::string_view(formatNames) == "mp3")
    {
        std::uint64_t scanStart = 0;
        if (std::memcmp(header.data(), "ID3", 3) == 0)
        {
            const std::uint64_t tagSize = (static_cast<std::uint64_t>(header[6] & 0x7FU) << 21U) |
                                          (static_cast<std::uint64_t>(header[7] & 0x7FU) << 14U) |
                                          (static_cast<std::uint64_t>(header[8] & 0x7FU) << 7U) |
                                          static_cast<std::uint64_t>(header[9] & 0x7FU);
            scanStart = 10ULL + tagSize;
        }
        if (scanStart < actualSize && file.seek(static_cast<std::int64_t>(scanStart), SEEK_SET, pos, err))
        {
            std::array<std::uint8_t, 512> probe{};
            std::size_t probeGot = 0;
            if (file.read(probe.data(), probe.size(), probeGot, err) && probeGot >= 16)
            {
                for (std::size_t i = 0; i + 16 <= probeGot; ++i)
                {
                    if (std::memcmp(probe.data() + i, "Xing", 4) == 0 || std::memcmp(probe.data() + i, "Info", 4) == 0)
                    {
                        const std::uint32_t flags = readBe32(probe.data() + i + 4);
                        const bool hasFrames = (flags & 0x01U) != 0;
                        const bool hasBytes = (flags & 0x02U) != 0;
                        const std::size_t bytesOff = i + 8U + (hasFrames ? 4U : 0U);
                        if (hasBytes && bytesOff + 4U <= probeGot)
                        {
                            const std::uint32_t xingBytes = readBe32(probe.data() + bytesOff);
                            if (xingBytes > 0 && scanStart + static_cast<std::uint64_t>(xingBytes) > actualSize)
                                return true;
                        }
                        break;
                    }
                }
            }
        }
    }
    return false;
}

bool hasKnownMediaContainerMagic(detail::SourceFile &file)
{
    std::int64_t pos = 0;
    std::string err;
    if (!file.seek(0, SEEK_SET, pos, err))
        return false;

    std::array<std::uint8_t, 64> header{};
    std::size_t got = 0;
    if (!file.read(header.data(), header.size(), got, err) || got < 4)
        return false;

    const auto match = [&](std::size_t offset, std::string_view sig) {
        return got >= offset + sig.size() && std::memcmp(header.data() + offset, sig.data(), sig.size()) == 0;
    };

    if (match(0, "RIFF") && match(8, "WAVE"))
        return true;
    if (match(0, "RF64") && match(8, "WAVE"))
        return true;
    if (match(0, "fLaC"))
        return true;
    if (match(0, "OggS"))
        return true;
    if (match(0, "ID3"))
        return true;
    if (match(0, "FORM") && (match(8, "AIFF") || match(8, "AIFC")))
        return true;
    if (match(4, "ftyp") || match(4, "moov") || match(4, "mdat") || match(4, "wide") || match(4, "free"))
        return true;
    if (header[0] == 0x1A && header[1] == 0x45 && header[2] == 0xDF && header[3] == 0xA3)
        return true;
    if (got >= 8 && header[0] == 0x30 && header[1] == 0x26 && header[2] == 0xB2 && header[3] == 0x75 &&
        header[4] == 0x8E && header[5] == 0x66 && header[6] == 0xCF && header[7] == 0x11)
        return true;
    return false;
}

bool normalizeChannelLayout(const AVChannelLayout &src, AVChannelLayout &dst)
{
    av_channel_layout_uninit(&dst);
    if (src.nb_channels <= 0 || src.nb_channels > kMaxSourceChannels)
        return false;

    if (src.order == AV_CHANNEL_ORDER_UNSPEC)
    {
        av_channel_layout_default(&dst, src.nb_channels);
        return dst.nb_channels == src.nb_channels;
    }
    return av_channel_layout_copy(&dst, &src) >= 0;
}

bool channelLayoutsEqual(const AVChannelLayout &a, const AVChannelLayout &b)
{
    return av_channel_layout_compare(&a, &b) == 0;
}

class ProgressTracker
{
  public:
    ProgressTracker(const std::function<void(double)> *cb, double totalDurationSec)
        : callback_(cb), totalDurationSec_(totalDurationSec), known_(totalDurationSec > 0.0)
    {
    }

    void report(double value)
    {
        if (!known_ || callback_ == nullptr || !(*callback_))
            return;
        const double clamped = std::clamp(value, 0.0, 1.0);
        if (hasReported_ && clamped <= lastReported_)
            return;
        if (hasReported_ && clamped < 1.0 && (clamped - lastReported_) < 0.01)
            return;
        lastReported_ = clamped;
        hasReported_ = true;
        (*callback_)(clamped);
    }

    void reportDecodedSeconds(double decodedSec)
    {
        if (!known_ || totalDurationSec_ <= 0.0)
            return;
        const double frac = std::clamp(decodedSec / totalDurationSec_, 0.0, 1.0);
        report(frac * 0.98);
    }

  private:
    const std::function<void(double)> *callback_ = nullptr;
    double totalDurationSec_ = 0.0;
    bool known_ = false;
    bool hasReported_ = false;
    double lastReported_ = 0.0;
};

// Decides how much audio is missing before a frame of a container whose timestamps are inexact: the clock
// drifts against the samples, every timestamp oscillates, and a single one can be plain wrong.
//
// It works on leads: how far a timestamp is ahead of the audio written so far. A pause raises the lead of the
// frame and of all the frames after it. Drift raises it slowly, and is not missing audio.
class ContainerClock
{
  public:
    struct Reading
    {
        double levelSec = 0.0;   // The lead, without the oscillation of this one frame.
        double medianSec = 0.0;  // The middle of the leads of this frame and the ones after it.
        double lowestSec = 0.0;  // The lead that the frames after it confirm.
        double missingSec = 0.0; // The part of the level that is not drift.
        bool isPause = false;
    };

    // `leads` starts with the current frame and goes on with the frames after it, up to the next jump.
    Reading read(const std::vector<double> &leads, double stepSec) const
    {
        std::vector<double> sorted(leads);
        std::sort(sorted.begin(), sorted.end());
        Reading reading;
        reading.lowestSec = sorted.front();
        // One wrong timestamp, far below several others, must not hide a pause either.
        if (sorted.size() > 3 && sorted[1] - sorted[0] > kContainerTimelineGapAnchorThresholdSec)
            reading.lowestSec = sorted[1];
        // A healthy file keeps its exact timestamp. The middle of the group is only for frames that disagree.
        const auto agrees = [&](double lead) { return std::abs(lead - leads.front()) <= kPtsRoundingSec; };
        const auto next = leads.begin() + 1;
        reading.medianSec = median(sorted);
        reading.levelSec = std::all_of(next, next + std::min<std::ptrdiff_t>(2, leads.end() - next), agrees)
                               ? leads.front()
                               : reading.medianSec;
        reading.missingSec = reading.levelSec - driftSec_;
        reading.isPause = stepSec > kContainerTimelineGapStepThresholdSec &&
                          leads.front() - driftSec_ > kContainerTimelineGapAnchorThresholdSec &&
                          reading.lowestSec - driftSec_ > kContainerTimelineGapAnchorThresholdSec - kPtsRoundingSec;

        // No clear jump adds up to the lead, yet it grew faster than a clock drifts: packets were lost one by
        // one, and part of what was taken for drift meanwhile was lost audio too. Only part of it: after a long
        // time, most of it is real drift.
        if (reading.isPause && !history_.empty() &&
            reading.lowestSec - lostSec_ - maxHistory() < kContainerTimelineGapAnchorThresholdSec - kPtsRoundingSec)
        {
            reading.missingSec += std::clamp(driftSec_ - driftAtLastFillSec_, -kContainerTimelineGapAnchorThresholdSec,
                                             kContainerTimelineGapAnchorThresholdSec);
        }
        return reading;
    }

    // Records the frame once placed. `filled` tells whether missingSec of silence went before it, and
    // `leadSec` is what is left of its own lead.
    void advance(const Reading &reading, double leadSec, bool filled)
    {
        if (filled)
        {
            driftSec_ = driftAtLastFillSec_ = reading.levelSec - reading.missingSec;
            lostSec_ = 0.0;
            history_.clear();
        }
        else if (history_.size() > kContainerLookaheadFrames &&
                 reading.lowestSec - lostSec_ - maxHistory() > kLostPacketStepSec)
        {
            // A jump too small to fill yet. Remembering it keeps it from being taken for drift.
            std::vector<double> sorted(history_);
            std::sort(sorted.begin(), sorted.end());
            lostSec_ = reading.levelSec - median(sorted);
        }

        // A lost packet never comes back, but a late timestamp does. So the memory never exceeds what the timestamps
        // are above the drift. Otherwise it would pull the drift below them, and the next step would look like a pause.
        lostSec_ = std::max(0.0, std::min(lostSec_ - kLostPacketForgetRate * unreadAudioSec_,
                                          reading.medianSec - driftSec_ - kPtsRoundingSec));

        if (history_.size() == kContainerHistoryFrames)
            history_.erase(history_.begin());
        history_.push_back(leadSec - lostSec_);

        // The drift moves only when every recent timestamp is on the same side of it.
        if (history_.size() == kContainerHistoryFrames)
        {
            const auto [low, high] = std::minmax_element(history_.begin(), history_.end());
            const double maxMoveSec = kMaxClockDrift * unreadAudioSec_;
            if (driftSec_ < *low - kPtsRoundingSec)
                driftSec_ += std::min(maxMoveSec, *low - kPtsRoundingSec - driftSec_);
            else if (driftSec_ > *high + kPtsRoundingSec)
                driftSec_ -= std::min(maxMoveSec, driftSec_ - *high - kPtsRoundingSec);
        }
        unreadAudioSec_ = 0.0;
    }

    void addAudio(double seconds)
    {
        unreadAudioSec_ += seconds;
    }

  private:
    static double median(const std::vector<double> &sorted)
    {
        return sorted[(sorted.size() - 1) / 2];
    }

    double maxHistory() const
    {
        return *std::max_element(history_.begin(), history_.end());
    }

    std::vector<double> history_; // Recent leads without the jumps in lostSec_.
    double driftSec_ = 0.0;
    double driftAtLastFillSec_ = 0.0;
    double lostSec_ = 0.0;
    double unreadAudioSec_ = 0.0;
};

struct DecodedFrame
{
    std::unique_ptr<AVFrame, AvFrameDeleter> frame;
    std::optional<double> ptsSec;
    double durationSec = 0.0;
};

struct ResamplerState
{
    std::unique_ptr<SwrContext, SwrContextDeleter> swr;
    AvChannelLayoutGuard inLayout;
    AVSampleFormat inFormat = AV_SAMPLE_FMT_NONE;
    int inRate = 0;
    int outChannels = 0;
    int outRate = 0;
    std::int64_t totalInputFrames = 0;
    std::int64_t totalOutputFrames = 0;
    std::vector<float> outBuffer;

    std::optional<DecodeError> drain(detail::WavWriter &writer)
    {
        if (!swr)
            return std::nullopt;

        const std::size_t requiredSamples =
            static_cast<std::size_t>(kMaxResamplerChunkFrames) * static_cast<std::size_t>(outChannels);
        if (outBuffer.size() < requiredSamples)
            outBuffer.resize(requiredSamples);

        for (;;)
        {
            std::uint8_t *outPlanes[1] = {reinterpret_cast<std::uint8_t *>(outBuffer.data())};
            const int converted = swr_convert(swr.get(), outPlanes, kMaxResamplerChunkFrames, nullptr, 0);
            if (converted < 0)
            {
                return DecodeError{DecodeErrorCode::InternalError,
                                   "Failed to flush audio resampler: " + avErrorToString(converted)};
            }
            if (converted == 0)
                break;

            std::string writeErr;
            if (!writer.writeInterleavedFrames(outBuffer.data(), static_cast<std::size_t>(converted), writeErr))
                return DecodeError{DecodeErrorCode::WriteFailed, std::move(writeErr)};
            totalOutputFrames += converted;
        }

        // Work around libswresample's invert_initial_buffer() limitation: when
        // an entire stream has fewer input samples than filter_length + 1 (e.g.
        // an 8-sample 44.1 kHz WAV resampled to 48 kHz), even EOF flush returns
        // 0 samples. Feed format-aware silence until the initial FIR buffer
        // unlocks, and emit only the expected resampled frame count.
        if (totalInputFrames > 0 && totalOutputFrames == 0 && inRate > 0 && outRate > 0 && inRate != outRate &&
            inLayout.layout.nb_channels > 0 && inFormat != AV_SAMPLE_FMT_NONE)
        {
            const std::int64_t expectedOutFrames =
                std::max<std::int64_t>(1, av_rescale_rnd(totalInputFrames, outRate, inRate, AV_ROUND_NEAR_INF));
            const double factor =
                std::clamp((static_cast<double>(outRate) * 0.97) / static_cast<double>(inRate), 1e-4, 1.0);
            const auto estFilterLen = static_cast<std::int64_t>(std::ceil(32.0 / factor));
            const std::int64_t maxPadFrames = std::clamp<std::int64_t>(estFilterLen * 2 + 128, 128, 65536);

            std::unique_ptr<AVFrame, AvFrameDeleter> padFrame(av_frame_alloc());
            if (!padFrame)
                return DecodeError{DecodeErrorCode::InternalError, "Failed to allocate resampler pad frame"};

            const int padChunkFrames = static_cast<int>(std::min<std::int64_t>(maxPadFrames, 1024));
            padFrame->format = inFormat;
            padFrame->sample_rate = inRate;
            padFrame->nb_samples = padChunkFrames;
            if (av_channel_layout_copy(&padFrame->ch_layout, &inLayout.layout) < 0 ||
                av_frame_get_buffer(padFrame.get(), 0) < 0)
            {
                return DecodeError{DecodeErrorCode::InternalError, "Failed to allocate resampler pad buffer"};
            }
            av_samples_set_silence(padFrame->extended_data, 0, padChunkFrames, inLayout.layout.nb_channels, inFormat);

            std::int64_t padFed = 0;
            std::int64_t remainingExpected = expectedOutFrames;
            while (remainingExpected > 0 && padFed < maxPadFrames)
            {
                const int feedNow = static_cast<int>(std::min<std::int64_t>(padChunkFrames, maxPadFrames - padFed));
                std::uint8_t *outPlanes[1] = {reinterpret_cast<std::uint8_t *>(outBuffer.data())};
                const int converted = swr_convert(swr.get(), outPlanes, kMaxResamplerChunkFrames,
                                                  const_cast<const std::uint8_t **>(padFrame->extended_data), feedNow);
                if (converted < 0)
                {
                    return DecodeError{DecodeErrorCode::InternalError,
                                       "Failed to flush short audio resampler: " + avErrorToString(converted)};
                }
                padFed += feedNow;
                if (converted > 0)
                {
                    const auto toWrite = std::min<std::int64_t>(converted, remainingExpected);
                    std::string writeErr;
                    if (!writer.writeInterleavedFrames(outBuffer.data(), static_cast<std::size_t>(toWrite), writeErr))
                        return DecodeError{DecodeErrorCode::WriteFailed, std::move(writeErr)};
                    totalOutputFrames += toWrite;
                    remainingExpected -= toWrite;
                }
            }
        }

        // FFmpeg's swr_convert(..., nullptr, 0) sets s->flushed = 1 permanently,
        // so the SwrContext cannot be reused after draining without corrupting
        // subsequent audio or skipping the final EOF flush. Reset swr so the
        // next frame allocates a fresh context while preserving inRate for
        // lost-packet duration estimation.
        swr.reset();
        totalInputFrames = 0;
        totalOutputFrames = 0;
        return std::nullopt;
    }

    std::optional<DecodeError> configure(const AVChannelLayout &srcLayout, AVSampleFormat srcFormat, int srcRate,
                                         int targetChannels, int targetRate, detail::WavWriter &writer)
    {
        if (srcRate < kMinSampleRate || srcRate > kMaxSampleRate)
        {
            return DecodeError{DecodeErrorCode::CorruptedData,
                               "Unsupported source audio sample rate: " + std::to_string(srcRate)};
        }
        if (srcFormat == AV_SAMPLE_FMT_NONE)
            return DecodeError{DecodeErrorCode::CorruptedData, "Unsupported source audio sample format"};

        AvChannelLayoutGuard normalized;
        if (!normalizeChannelLayout(srcLayout, normalized.layout))
            return DecodeError{DecodeErrorCode::CorruptedData, "Unsupported source audio channel layout"};

        if (swr && inFormat == srcFormat && inRate == srcRate && outChannels == targetChannels &&
            outRate == targetRate && channelLayoutsEqual(inLayout.layout, normalized.layout))
        {
            return std::nullopt;
        }

        // Mid-stream format/rate/channel change: flush buffered samples from the
        // previous configuration before switching to the new resampler.
        if (swr && writer.isOpen())
        {
            if (auto err = drain(writer))
                return err;
        }

        swr.reset();

        AvChannelLayoutGuard outLayout;
        if (targetChannels == 1)
            outLayout.layout = AV_CHANNEL_LAYOUT_MONO;
        else
            outLayout.layout = AV_CHANNEL_LAYOUT_STEREO;

        SwrContext *rawSwr = nullptr;
        int ret = swr_alloc_set_opts2(&rawSwr, &outLayout.layout, AV_SAMPLE_FMT_FLT, targetRate, &normalized.layout,
                                      srcFormat, srcRate, 0, nullptr);
        if (ret < 0 || rawSwr == nullptr)
        {
            return DecodeError{DecodeErrorCode::InternalError,
                               "Failed to allocate audio resampler: " + avErrorToString(ret)};
        }
        std::unique_ptr<SwrContext, SwrContextDeleter> nextSwr(rawSwr);

        // Normalize downmix rows so mixing >2 channels into stereo never exceeds
        // 0 dBFS when none of the source channels exceed 0 dBFS.
        ret = av_opt_set_double(nextSwr.get(), "rematrix_maxval", 1.0, 0);
        if (ret < 0)
        {
            return DecodeError{DecodeErrorCode::InternalError,
                               "Failed to configure resampler downmix normalization: " + avErrorToString(ret)};
        }

        ret = swr_init(nextSwr.get());
        if (ret < 0)
        {
            return DecodeError{DecodeErrorCode::InternalError,
                               "Failed to initialize audio resampler: " + avErrorToString(ret)};
        }

        av_channel_layout_uninit(&inLayout.layout);
        if (av_channel_layout_copy(&inLayout.layout, &normalized.layout) < 0)
            return DecodeError{DecodeErrorCode::InternalError, "Failed to copy channel layout"};

        inFormat = srcFormat;
        inRate = srcRate;
        outChannels = targetChannels;
        outRate = targetRate;
        totalInputFrames = 0;
        totalOutputFrames = 0;
        swr = std::move(nextSwr);
        return std::nullopt;
    }

    std::optional<DecodeError> convertFrame(const AVFrame *frame, detail::WavWriter &writer)
    {
        if (!swr || frame == nullptr || frame->nb_samples <= 0)
            return std::nullopt;

        const int delaySamples =
            static_cast<int>(std::clamp<std::int64_t>(swr_get_delay(swr.get(), inRate), 0, inRate));
        const std::int64_t estimatedOut =
            av_rescale_rnd(static_cast<std::int64_t>(frame->nb_samples) + delaySamples, outRate, inRate, AV_ROUND_UP);
        if (estimatedOut <= 0 || estimatedOut > 64LL * 1024LL * 1024LL)
        {
            return DecodeError{DecodeErrorCode::CorruptedData,
                               "Decoded audio frame produced an invalid resampled length"};
        }

        const int firstChunkCap = static_cast<int>(std::min<std::int64_t>(estimatedOut + 64, kMaxResamplerChunkFrames));
        const std::size_t firstSamples =
            static_cast<std::size_t>(firstChunkCap) * static_cast<std::size_t>(outChannels);
        if (outBuffer.size() < firstSamples)
            outBuffer.resize(firstSamples);

        std::uint8_t *outPlanes[1] = {reinterpret_cast<std::uint8_t *>(outBuffer.data())};
        int converted = swr_convert(swr.get(), outPlanes, firstChunkCap,
                                    const_cast<const std::uint8_t **>(frame->extended_data), frame->nb_samples);
        if (converted < 0)
            return DecodeError{DecodeErrorCode::CorruptedData,
                               "Audio resampling failed: " + avErrorToString(converted)};

        totalInputFrames += frame->nb_samples;

        if (converted > 0)
        {
            std::string writeErr;
            if (!writer.writeInterleavedFrames(outBuffer.data(), static_cast<std::size_t>(converted), writeErr))
                return DecodeError{DecodeErrorCode::WriteFailed, std::move(writeErr)};
            totalOutputFrames += converted;
        }

        // Always ensure outBuffer holds at least kMaxResamplerChunkFrames before
        // draining buffered excess samples with kMaxResamplerChunkFrames.
        // Pass a non-null input pointer with count 0 so libswresample pulls
        // buffered output without entering EOF flush mode (s->flushed = 1).
        while (swr_get_out_samples(swr.get(), 0) >= kMaxResamplerChunkFrames)
        {
            const std::size_t drainSamples =
                static_cast<std::size_t>(kMaxResamplerChunkFrames) * static_cast<std::size_t>(outChannels);
            if (outBuffer.size() < drainSamples)
                outBuffer.resize(drainSamples);

            std::uint8_t *drainPlanes[1] = {reinterpret_cast<std::uint8_t *>(outBuffer.data())};
            converted = swr_convert(swr.get(), drainPlanes, kMaxResamplerChunkFrames,
                                    const_cast<const std::uint8_t **>(frame->extended_data), 0);
            if (converted < 0)
            {
                return DecodeError{DecodeErrorCode::CorruptedData,
                                   "Audio resampling continuation failed: " + avErrorToString(converted)};
            }
            if (converted == 0)
                break;

            std::string writeErr;
            if (!writer.writeInterleavedFrames(outBuffer.data(), static_cast<std::size_t>(converted), writeErr))
                return DecodeError{DecodeErrorCode::WriteFailed, std::move(writeErr)};
            totalOutputFrames += converted;
        }
        return std::nullopt;
    }
};

enum class HashStatus
{
    Ok,
    Cancelled,
    IoError,
};

HashStatus computeSourceSha256(detail::SourceFile &file, const std::function<bool()> *isCancelled,
                               ProgressTracker &progress, std::string &hexOut, std::string &errorMessage)
{
    hexOut.clear();
    std::int64_t pos = 0;
    if (!file.seek(0, SEEK_SET, pos, errorMessage))
        return HashStatus::IoError;

    detail::Sha256 sha;
    std::vector<std::uint8_t> chunk(64 * 1024);
    const std::uint64_t totalSize = file.size();
    std::uint64_t hashedBytes = 0;

    for (;;)
    {
        if (isCancelled != nullptr && *isCancelled && (*isCancelled)())
            return HashStatus::Cancelled;

        std::size_t got = 0;
        if (!file.read(chunk.data(), chunk.size(), got, errorMessage))
            return HashStatus::IoError;
        if (got == 0)
            break;

        sha.update(chunk.data(), got);
        hashedBytes += got;
        if (totalSize > 0)
        {
            const double hashFrac =
                std::clamp(static_cast<double>(hashedBytes) / static_cast<double>(totalSize), 0.0, 1.0);
            // Reserve 1.0 strictly for the single pre-publish completion report.
            progress.report(0.98 + 0.015 * hashFrac);
        }
    }

    hexOut = sha.hexDigest();
    return HashStatus::Ok;
}

std::optional<double> streamStartSeconds(const AVStream *stream, const AVFormatContext *fmtCtx)
{
    if (stream != nullptr && stream->start_time != AV_NOPTS_VALUE && stream->time_base.den > 0)
        return static_cast<double>(stream->start_time) * av_q2d(stream->time_base);
    if (fmtCtx != nullptr && fmtCtx->start_time != AV_NOPTS_VALUE)
        return static_cast<double>(fmtCtx->start_time) / static_cast<double>(AV_TIME_BASE);
    return std::nullopt;
}

double resolveKnownDurationSeconds(const AVStream *stream, const AVFormatContext *fmtCtx)
{
    if (stream != nullptr && stream->duration != AV_NOPTS_VALUE && stream->duration > 0 && stream->time_base.den > 0)
    {
        const double sec = static_cast<double>(stream->duration) * av_q2d(stream->time_base);
        if (std::isfinite(sec) && sec > 0.0)
            return sec;
    }
    if (fmtCtx != nullptr && fmtCtx->duration != AV_NOPTS_VALUE && fmtCtx->duration > 0)
    {
        const double sec = static_cast<double>(fmtCtx->duration) / static_cast<double>(AV_TIME_BASE);
        if (std::isfinite(sec) && sec > 0.0)
            return sec;
    }
    return 0.0;
}

std::int64_t computeMaxDamageSilenceSamples(double knownDurationSec, int targetSampleRate)
{
    const double capSec = knownDurationSec > 0.0
                              ? std::clamp(knownDurationSec * kKnownDurationDamageSilenceRatio,
                                           kMinKnownDamageSilenceCapSec, kMaxAbsoluteDamageSilenceCapSec)
                              : kUnknownDurationDamageSilenceCapSec;
    return static_cast<std::int64_t>(std::llround(capSec * static_cast<double>(targetSampleRate)));
}

std::int64_t computeMaxTimelineGapSilenceSamples(double knownDurationSec, int targetSampleRate, int outputChannels)
{
    const double timeCapSec = knownDurationSec > 0.0
                                  ? std::min(knownDurationSec + 1.0, kMaxAbsoluteTimelineGapSilenceSec)
                                  : kMaxAbsoluteTimelineGapSilenceSec;
    const auto timeCapSamples =
        static_cast<std::int64_t>(std::llround(timeCapSec * static_cast<double>(targetSampleRate)));
    const std::uint64_t bytesPerFrame = static_cast<std::uint64_t>(std::max(1, outputChannels)) * sizeof(float);
    const auto byteCapSamples = static_cast<std::int64_t>(kMaxTimelineGapSilenceBytes / bytesPerFrame);
    return std::min(timeCapSamples, byteCapSamples);
}

std::string buildWarningSummary(std::uint64_t corruptPackets, bool truncated, bool stoppedAtPause,
                                std::int64_t silenceFilledSamples)
{
    std::string summary;
    if (corruptPackets > 0)
    {
        summary += std::to_string(corruptPackets) + " corrupted audio packet(s) skipped";
        if (silenceFilledSamples > 0)
            summary += " (" + std::to_string(silenceFilledSamples) + " samples replaced with silence)";
    }
    if (truncated)
    {
        if (!summary.empty())
            summary += "; ";
        summary += stoppedAtPause ? "audio after a pause over the safety limit was not imported (truncated)"
                                  : "source stream ended unexpectedly (truncated)";
    }
    return summary;
}
} // namespace

namespace detail
{
DecodeResult decodeToWavWithHooks(const DecodeOptions &options, const DecodeHooks &hooks)
{
    try
    {
        initFfmpegLoggingOnce();

        if (options.sourcePath.empty())
            return DecodeResult::failure(DecodeErrorCode::InvalidArgument, "Source path is empty");
        if (options.outputPath.empty() || options.outputPath.filename().empty())
            return DecodeResult::failure(DecodeErrorCode::InvalidArgument, "Output path is empty");
        if (options.targetSampleRate < kMinSampleRate || options.targetSampleRate > kMaxSampleRate)
        {
            return DecodeResult::failure(DecodeErrorCode::InvalidArgument,
                                         "Target sample rate is out of supported range (1000..768000 Hz)");
        }

        const auto checkCancelled = [&]() -> bool { return options.isCancelled && options.isCancelled(); };
        if (checkCancelled())
            return DecodeResult::cancelledResult();

        // Fail fast if output already exists or parent directory is invalid,
        // without touching any pre-existing file.
        {
            std::string inspectErr;
            const auto outStatus = inspectPathNoFollow(options.outputPath, inspectErr);
            if (outStatus == PathStatus::Exists)
            {
                return DecodeResult::failure(DecodeErrorCode::OutputAlreadyExists,
                                             "Output file already exists and will not be overwritten");
            }
            if (outStatus == PathStatus::Error)
                return DecodeResult::failure(DecodeErrorCode::WriteFailed, std::move(inspectErr));

            const auto parentDir = options.outputPath.parent_path();
            std::error_code dirEc;
            if (parentDir.empty() || !std::filesystem::is_directory(toNativeLongPath(parentDir), dirEc) || dirEc)
            {
                return DecodeResult::failure(DecodeErrorCode::WriteFailed, "Output parent directory does not exist");
            }
        }

        SourceFile sourceFile;
        {
            std::string openErr;
            if (!sourceFile.open(options.sourcePath, openErr))
                return DecodeResult::failure(DecodeErrorCode::FileNotFoundOrAccess, std::move(openErr));
        }

        if (sourceFile.size() == 0)
            return DecodeResult::failure(DecodeErrorCode::CorruptedData, "Source file is empty");

        if (checkCancelled())
            return DecodeResult::cancelledResult();

        SafeSourceIo ioState;
        ioState.file = &sourceFile;
        ioState.isCancelled = options.isCancelled ? &options.isCancelled : nullptr;
        ioState.maxBytesRead = std::max<std::uint64_t>(
            kMinReadBudgetBytes,
            sourceFile.size() > (std::numeric_limits<std::uint64_t>::max() / kReadAmplificationFactor)
                ? std::numeric_limits<std::uint64_t>::max()
                : sourceFile.size() * kReadAmplificationFactor);

        // AvIoGuard MUST be declared before AvFormatGuard so formatCtx closes
        // before the custom AVIOContext is freed.
        AvIoGuard avioGuard;
        {
            auto *ioBuf = static_cast<std::uint8_t *>(av_malloc(kAvioBufferSize));
            if (ioBuf == nullptr)
                return DecodeResult::failure(DecodeErrorCode::InternalError, "Failed to allocate AVIO buffer");

            avioGuard.ctx =
                avio_alloc_context(ioBuf, kAvioBufferSize, 0, &ioState, &readPacketCallback, nullptr, &seekCallback);
            if (avioGuard.ctx == nullptr)
            {
                av_free(ioBuf);
                return DecodeResult::failure(DecodeErrorCode::InternalError, "Failed to allocate AVIOContext");
            }
            avioGuard.ctx->seekable = AVIO_SEEKABLE_NORMAL;
            // Disallow all URL protocols (copied into child contexts as defense-in-depth).
            avioGuard.ctx->protocol_whitelist = av_strdup(kDisallowAllProtocolsWhitelist);
            if (avioGuard.ctx->protocol_whitelist == nullptr)
                return DecodeResult::failure(DecodeErrorCode::InternalError, "Failed to set AVIO protocol whitelist");
        }

        std::unique_ptr<AVFormatContext, AvFormatDeleter> formatCtx(avformat_alloc_context());
        if (!formatCtx)
            return DecodeResult::failure(DecodeErrorCode::InternalError, "Failed to allocate AVFormatContext");

        formatCtx->pb = avioGuard.ctx;
        formatCtx->opaque = &ioState;
        formatCtx->flags |= AVFMT_FLAG_CUSTOM_IO;
        formatCtx->io_open = &rejectSubOpenCallback;
        formatCtx->io_close2 = &noopSubCloseCallback;
        formatCtx->probesize = kMaxProbeSizeBytes;
        formatCtx->max_analyze_duration = kMaxAnalyzeDurationUs;
        formatCtx->max_probe_packets = kMaxProbePackets;
        formatCtx->interrupt_callback.callback = &interruptCallback;
        formatCtx->interrupt_callback.opaque = &ioState;

        if (av_opt_set(formatCtx.get(), "protocol_whitelist", kDisallowAllProtocolsWhitelist, 0) < 0)
            return DecodeResult::failure(DecodeErrorCode::InternalError, "Failed to set format protocol whitelist");

        // Layer 1 defense: probe our custom AVIOContext BEFORE avformat_open_input
        // so playlist/multi-file demuxers (concat, hls, dash, imf, vobsub, etc.)
        // are rejected before read_header can ever open a secondary file.
        const AVInputFormat *probedFormat = nullptr;
        int ret = av_probe_input_buffer2(avioGuard.ctx, &probedFormat, nullptr, formatCtx.get(), 0,
                                         static_cast<unsigned int>(kMaxProbeSizeBytes));
        ioState.rethrowIfCallbackThrew();
        if (ret < 0 || probedFormat == nullptr)
        {
            if (ioState.cancelled || checkCancelled())
                return DecodeResult::cancelledResult();
            if (ioState.readLimitExceeded)
                return DecodeResult::failure(DecodeErrorCode::CorruptedData, "Source file exceeded safe read limit");
            if (ioState.ioError)
                return DecodeResult::failure(DecodeErrorCode::FileNotFoundOrAccess, ioState.ioErrorMessage);
            if (hasKnownMediaContainerMagic(sourceFile))
            {
                return DecodeResult::failure(DecodeErrorCode::CorruptedData,
                                             "Corrupted media container: " + avErrorToString(ret));
            }
            return DecodeResult::failure(DecodeErrorCode::UnsupportedFormat,
                                         "Unrecognized media format: " + avErrorToString(ret));
        }

        if (isBlockedDemuxerName(probedFormat->name))
        {
            return DecodeResult::failure(DecodeErrorCode::UnsupportedFormat,
                                         "Playlists, text formats, and external media references are not supported");
        }

        AvDictGuard openOpts;
        av_dict_set(&openOpts.dict, "enable_drefs", "0", 0);
        av_dict_set(&openOpts.dict, "safe", "1", 0);

        // Pass nullptr as URL and the pre-approved probedFormat so FFmpeg never
        // trusts the file extension, re-probes into a blocked demuxer, or opens paths.
        AVFormatContext *rawFmt = formatCtx.release();
        ret = avformat_open_input(&rawFmt, nullptr, probedFormat, &openOpts.dict);
        formatCtx.reset(rawFmt);
        ioState.rethrowIfCallbackThrew();
        if (ret < 0)
        {
            if (ioState.cancelled || checkCancelled())
                return DecodeResult::cancelledResult();
            if (ioState.subOpenAttempted)
            {
                return DecodeResult::failure(DecodeErrorCode::UnsupportedFormat,
                                             "Playlists and external media references are not allowed");
            }
            if (ioState.readLimitExceeded)
                return DecodeResult::failure(DecodeErrorCode::CorruptedData, "Source file exceeded safe read limit");
            if (ioState.ioError)
                return DecodeResult::failure(DecodeErrorCode::FileNotFoundOrAccess, ioState.ioErrorMessage);

            if (hasKnownMediaContainerMagic(sourceFile))
            {
                return DecodeResult::failure(DecodeErrorCode::CorruptedData,
                                             "Corrupted media container: " + avErrorToString(ret));
            }
            return DecodeResult::failure(DecodeErrorCode::UnsupportedFormat,
                                         "Unrecognized media format: " + avErrorToString(ret));
        }

        if (ioState.subOpenAttempted ||
            (formatCtx->iformat != nullptr && isBlockedDemuxerName(formatCtx->iformat->name)))
        {
            return DecodeResult::failure(DecodeErrorCode::UnsupportedFormat,
                                         "Playlists, text formats, and external media references are not supported");
        }

        ret = avformat_find_stream_info(formatCtx.get(), nullptr);
        ioState.rethrowIfCallbackThrew();
        if (ioState.cancelled || checkCancelled())
            return DecodeResult::cancelledResult();
        if (ioState.subOpenAttempted)
        {
            return DecodeResult::failure(DecodeErrorCode::UnsupportedFormat,
                                         "Playlists and external media references are not allowed");
        }
        if (ioState.readLimitExceeded)
            return DecodeResult::failure(DecodeErrorCode::CorruptedData, "Source file exceeded safe read limit");
        if (ioState.ioError)
            return DecodeResult::failure(DecodeErrorCode::FileNotFoundOrAccess, ioState.ioErrorMessage);
        if (ret < 0)
        {
            return DecodeResult::failure(DecodeErrorCode::CorruptedData,
                                         "Failed to inspect media streams: " + avErrorToString(ret));
        }

        bool hasRealVideoStream = false;
        const AVStream *primaryVideoStream = nullptr;
        for (unsigned int i = 0; i < formatCtx->nb_streams; ++i)
        {
            const AVStream *st = formatCtx->streams[i];
            if (st == nullptr || st->codecpar == nullptr)
                continue;
            const bool isAttachedPic = (st->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0;
            if (st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && !isAttachedPic)
            {
                hasRealVideoStream = true;
                if (primaryVideoStream == nullptr)
                    primaryVideoStream = st;
            }
        }

        const AVCodec *decoder = nullptr;
        const int audioStreamIndex = av_find_best_stream(formatCtx.get(), AVMEDIA_TYPE_AUDIO, -1, -1, &decoder, 0);
        if (audioStreamIndex == AVERROR_STREAM_NOT_FOUND)
        {
            if (hasRealVideoStream)
                return DecodeResult::failure(DecodeErrorCode::NoAudioStream, "Media file contains no audio stream");
            return DecodeResult::failure(DecodeErrorCode::UnsupportedFormat,
                                         "No supported audio or video streams found");
        }
        if (audioStreamIndex == AVERROR_DECODER_NOT_FOUND || decoder == nullptr)
        {
            return DecodeResult::failure(DecodeErrorCode::UnsupportedFormat, "Audio stream uses an unsupported codec");
        }
        if (audioStreamIndex < 0)
        {
            return DecodeResult::failure(DecodeErrorCode::CorruptedData,
                                         "Failed to select audio stream: " + avErrorToString(audioStreamIndex));
        }

        const AVStream *audioStream = formatCtx->streams[audioStreamIndex];
        if (audioStream == nullptr || audioStream->codecpar == nullptr)
            return DecodeResult::failure(DecodeErrorCode::CorruptedData, "Selected audio stream is invalid");

        // Capture video timing metadata before discarding non-audio packets.
        const std::optional<double> videoStartSec =
            hasRealVideoStream ? streamStartSeconds(primaryVideoStream, formatCtx.get()) : std::nullopt;
        const double videoDurationSec =
            hasRealVideoStream ? resolveKnownDurationSeconds(primaryVideoStream, formatCtx.get()) : 0.0;

        // Discard all non-selected streams (video, subtitles, extra audio) so
        // demuxers skip reading heavy video payloads from large media files.
        for (unsigned int i = 0; i < formatCtx->nb_streams; ++i)
        {
            if (static_cast<int>(i) != audioStreamIndex && formatCtx->streams[i] != nullptr)
                formatCtx->streams[i]->discard = AVDISCARD_ALL;
        }

        std::unique_ptr<AVCodecContext, AvCodecContextDeleter> codecCtx(avcodec_alloc_context3(decoder));
        if (!codecCtx)
            return DecodeResult::failure(DecodeErrorCode::InternalError, "Failed to allocate AVCodecContext");

        ret = avcodec_parameters_to_context(codecCtx.get(), audioStream->codecpar);
        if (ret < 0)
        {
            return DecodeResult::failure(DecodeErrorCode::CorruptedData,
                                         "Failed to copy audio codec parameters: " + avErrorToString(ret));
        }

        // Setting pkt_timebase allows libavcodec to keep frame PTS accurate when
        // trimming AV_PKT_DATA_SKIP_SAMPLES (encoder delay / padding).
        codecCtx->pkt_timebase = audioStream->time_base;
        codecCtx->thread_count = 1;

        ret = avcodec_open2(codecCtx.get(), decoder, nullptr);
        if (ret < 0)
        {
            return DecodeResult::failure(DecodeErrorCode::UnsupportedFormat,
                                         "Failed to open audio decoder: " + avErrorToString(ret));
        }

        const double knownDurationSec = resolveKnownDurationSeconds(audioStream, formatCtx.get());
        const std::int64_t maxDamageSilenceSamples =
            computeMaxDamageSilenceSamples(knownDurationSec, options.targetSampleRate);

        ProgressTracker progress(options.onProgress ? &options.onProgress : nullptr, knownDurationSec);
        progress.report(0.0);

        std::unique_ptr<AVPacket, AvPacketDeleter> packet(av_packet_alloc());
        std::unique_ptr<AVFrame, AvFrameDeleter> frame(av_frame_alloc());
        if (!packet || !frame)
            return DecodeResult::failure(DecodeErrorCode::InternalError, "Failed to allocate AVPacket/AVFrame");

        WavWriter writer(options.rebuildable ? Durability::Rebuildable : Durability::Durable);
        ResamplerState resampler;

        int initialSourceRate = audioStream->codecpar->sample_rate;
        int initialSourceChannels = audioStream->codecpar->ch_layout.nb_channels;
        int outputChannels = 0;
        std::uint64_t goodFramesDecoded = 0;
        std::int64_t lastGoodFrameSourceSamples = codecCtx->frame_size > 0 ? codecCtx->frame_size : 0;
        std::uint64_t corruptPackets = 0;
        std::uint64_t consecutiveBadPackets = 0;
        std::int64_t silenceFilledSamples = 0;
        std::int64_t timelineGapSilenceSamples = 0;
        bool truncated = false;
        bool lastPacketFailed = false;
        bool hitSilenceLimit = false;
        bool stoppedAtPause = false;
        std::int64_t leadingOffsetSamples = 0;

        // Track both the previous frame end (for contiguous elementary streams
        // and single-step jump detection) and an anchored continuous timeline
        // (anchorPts + exact source duration decoded since anchor) for container
        // formats whose packet PTS can jitter or drift. There, frames wait in a
        // short queue so that the ones after a jump can confirm it.
        const bool isContiguousElementary =
            formatCtx->iformat != nullptr && isContiguousElementaryAudioDemuxer(formatCtx->iformat->name);
        std::deque<DecodedFrame> queuedFrames;
        ContainerClock containerClock;
        std::optional<double> lastGoodFrameEndSec;
        std::optional<double> anchorPtsSec;
        double anchorDecodedBaseSec = 0.0;
        std::int64_t anchorDecodedSamples = 0;
        int anchorSampleRate = 0;
        std::optional<double> firstLostPacketPtsSec;
        bool pendingDamageDetected = false;
        std::int64_t pendingEstimatedLostTargetSamples = 0;
        double silenceRemainder = 0.0;

        std::optional<DecodeError> fatalError;

        auto expectedAnchorEndSec = [&]() -> std::optional<double> {
            if (!anchorPtsSec.has_value())
                return std::nullopt;
            double decodedSec = anchorDecodedBaseSec;
            if (anchorSampleRate > 0 && anchorDecodedSamples > 0)
                decodedSec += static_cast<double>(anchorDecodedSamples) / static_cast<double>(anchorSampleRate);
            return *anchorPtsSec + decodedSec;
        };

        auto emitBoundedDamageSilence = [&](std::int64_t samplesToWrite) -> bool {
            if (samplesToWrite <= 0 || !writer.isOpen())
                return true;

            if (silenceFilledSamples >= maxDamageSilenceSamples ||
                samplesToWrite > (maxDamageSilenceSamples - silenceFilledSamples))
            {
                truncated = true;
                hitSilenceLimit = true;
                return false;
            }

            // Flush resampler delay before inserting silence so the gap lands
            // cleanly between the previous and next audio segments.
            if (auto err = resampler.drain(writer))
            {
                fatalError = std::move(*err);
                return false;
            }

            std::string writeErr;
            if (!writer.writeSilenceFrames(samplesToWrite, writeErr))
            {
                fatalError = DecodeError{DecodeErrorCode::WriteFailed, std::move(writeErr)};
                return false;
            }
            silenceFilledSamples += samplesToWrite;
            return true;
        };

        auto writeTimelineGapSamples = [&](std::int64_t samplesToWrite) -> bool {
            if (samplesToWrite <= 0 || !writer.isOpen())
                return true;

            // Flush resampler delay before inserting pause silence so the gap
            // lands cleanly between adjacent segments and SwrContext resets.
            if (auto err = resampler.drain(writer))
            {
                fatalError = std::move(*err);
                return false;
            }

            std::string writeErr;
            if (!writer.writeSilenceFrames(samplesToWrite, writeErr))
            {
                fatalError = DecodeError{DecodeErrorCode::WriteFailed, std::move(writeErr)};
                return false;
            }
            timelineGapSilenceSamples += samplesToWrite;
            return true;
        };

        auto emitTimelineGapSilence = [&](double gapSec) -> bool {
            if (!writer.isOpen() || gapSec <= 0.0)
                return true;

            const std::int64_t maxGapSamples =
                computeMaxTimelineGapSilenceSamples(knownDurationSec, options.targetSampleRate, outputChannels);
            const double maxGapSec = static_cast<double>(maxGapSamples) / static_cast<double>(options.targetSampleRate);
            // A file that declares its duration contradicts itself with a gap this long. One that does not is
            // still good up to the pause.
            const auto refuseGap = [&] {
                if (knownDurationSec > 0.0)
                {
                    fatalError =
                        DecodeError{DecodeErrorCode::CorruptedData, "Audio timeline PTS gap exceeds safety limit"};
                }
                else
                {
                    truncated = true;
                    hitSilenceLimit = true;
                    stoppedAtPause = true;
                }
                return false;
            };
            if (!std::isfinite(gapSec) || gapSec > maxGapSec + 1.0)
                return refuseGap();

            const auto samplesToWrite =
                static_cast<std::int64_t>(std::llround(gapSec * static_cast<double>(options.targetSampleRate)));
            if (samplesToWrite <= 0)
                return true;

            if (timelineGapSilenceSamples >= maxGapSamples ||
                samplesToWrite > (maxGapSamples - timelineGapSilenceSamples))
            {
                return refuseGap();
            }

            return writeTimelineGapSamples(samplesToWrite);
        };

        auto recordLostPacketEstimate = [&](const AVPacket *pkt) -> bool {
            pendingDamageDetected = true;
            if (goodFramesDecoded == 0 && !firstLostPacketPtsSec.has_value() && pkt != nullptr &&
                audioStream->time_base.den > 0)
            {
                const std::int64_t rawPktPts = pkt->pts != AV_NOPTS_VALUE ? pkt->pts : pkt->dts;
                if (rawPktPts != AV_NOPTS_VALUE)
                {
                    const double sec = static_cast<double>(rawPktPts) * av_q2d(audioStream->time_base);
                    if (std::isfinite(sec))
                        firstLostPacketPtsSec = sec;
                }
            }

            const int rate = resampler.inRate > 0 ? resampler.inRate : initialSourceRate;
            if (rate <= 0)
                return true;

            std::int64_t lostSourceSamples = 0;
            if (pkt != nullptr && pkt->duration > 0 && audioStream->time_base.den > 0)
                lostSourceSamples = av_rescale_q(pkt->duration, audioStream->time_base, AVRational{1, rate});
            if (lostSourceSamples <= 0)
            {
                lostSourceSamples =
                    lastGoodFrameSourceSamples > 0
                        ? lastGoodFrameSourceSamples
                        : (codecCtx->frame_size > 0 ? codecCtx->frame_size : audioStream->codecpar->frame_size);
            }

            const std::int64_t maxLost = static_cast<std::int64_t>(rate) * kMaxBadPacketSilenceSec;
            lostSourceSamples = std::clamp<std::int64_t>(lostSourceSamples, 0, maxLost);
            if (lostSourceSamples <= 0)
                return true;

            const double exactTarget =
                (static_cast<double>(lostSourceSamples) * static_cast<double>(options.targetSampleRate)) /
                    static_cast<double>(rate) +
                silenceRemainder;
            const auto targetSilence = static_cast<std::int64_t>(std::floor(exactTarget));
            silenceRemainder = exactTarget - static_cast<double>(targetSilence);

            const std::int64_t remainingBudget = maxDamageSilenceSamples - silenceFilledSamples;
            if (targetSilence > remainingBudget - pendingEstimatedLostTargetSamples)
            {
                truncated = true;
                hitSilenceLimit = true;
                return false;
            }
            pendingEstimatedLostTargetSamples += targetSilence;
            return true;
        };

        // Leads of a frame and of the queued frames after it, as if no silence came before them.
        // Stops at the next jump, which belongs to a later pause.
        std::vector<double> leads;
        auto collectLeads = [&](double framePtsSec, double audioEndSec, double frameDurationSec) {
            leads.assign(1, framePtsSec - audioEndSec);
            double highest = leads.front();
            double endSec = audioEndSec + frameDurationSec;
            for (const auto &next : queuedFrames)
            {
                if (next.ptsSec.has_value())
                {
                    const double lead = *next.ptsSec - endSec;
                    if (lead - highest > kContainerTimelineGapAnchorThresholdSec)
                        break;
                    highest = std::max(highest, lead);
                    leads.push_back(lead);
                }
                endSec += next.durationSec;
            }
        };

        auto processDecodedFrame = [&](const DecodedFrame &current) -> bool {
            const AVFrame *decoded = current.frame.get();
            const int frameRate = decoded->sample_rate;
            const int frameChannels = decoded->ch_layout.nb_channels;
            const auto frameFmt = static_cast<AVSampleFormat>(decoded->format);
            std::optional<double> framePtsSec = current.ptsSec;

            // Where the audio already written ends on the container timeline, and what the timestamps say.
            const std::optional<double> audioEndSec = expectedAnchorEndSec();
            const bool readsContainerClock =
                !isContiguousElementary && framePtsSec.has_value() && audioEndSec.has_value();
            ContainerClock::Reading clockReading;
            double leadSec = 0.0;

            bool reanchorToCurrentFrame = false;

            if (goodFramesDecoded == 0)
            {
                reanchorToCurrentFrame = true;
                if (framePtsSec.has_value())
                {
                    // The first timestamp places the whole audio, so do not trust it alone against all the others.
                    collectLeads(*framePtsSec, *framePtsSec, current.durationSec);
                    std::sort(leads.begin(), leads.end());
                    if (leads.size() > 2 && leads[leads.size() - 2] < -kContainerTimelineGapAnchorThresholdSec)
                        *framePtsSec += leads[(leads.size() - 1) / 2];
                }
                initialSourceRate = frameRate;
                initialSourceChannels = frameChannels;
                outputChannels = (frameChannels == 1) ? 1 : 2;

                std::string openOutErr;
                if (!writer.open(options.outputPath, options.targetSampleRate, outputChannels, hooks.rf64ThresholdBytes,
                                 hooks.failWriteAfterBytes, openOutErr))
                {
                    fatalError = DecodeError{DecodeErrorCode::WriteFailed, std::move(openOutErr)};
                    return false;
                }
                writer.measureLoudness();

                const double maxDamageSec =
                    static_cast<double>(maxDamageSilenceSamples) / static_cast<double>(options.targetSampleRate);

                // Preserve audio start offset relative to video start when a video
                // stream exists and audio begins after the video, and also account
                // for any leading damaged packet(s) without double-counting.
                if (hasRealVideoStream && videoStartSec.has_value())
                {
                    if (framePtsSec.has_value())
                    {
                        const double totalOffsetSec = *framePtsSec - *videoStartSec;
                        if (!std::isfinite(totalOffsetSec))
                        {
                            fatalError = DecodeError{DecodeErrorCode::CorruptedData,
                                                     "Audio start offset relative to video exceeds safety limit"};
                            return false;
                        }

                        if (!pendingDamageDetected)
                        {
                            const bool exceedsVideoDuration =
                                videoDurationSec > 0.0 && totalOffsetSec > (videoDurationSec + 1.0);
                            if (totalOffsetSec > kMaxVideoAudioOffsetSec || exceedsVideoDuration)
                            {
                                fatalError = DecodeError{DecodeErrorCode::CorruptedData,
                                                         "Audio start offset relative to video exceeds safety limit"};
                                return false;
                            }
                            if (totalOffsetSec > 0.0)
                            {
                                const auto leadSamples =
                                    static_cast<std::int64_t>(std::llround(totalOffsetSec * options.targetSampleRate));
                                if (leadSamples > 0)
                                {
                                    std::string writeErr;
                                    if (!writer.writeSilenceFrames(leadSamples, writeErr))
                                    {
                                        fatalError = DecodeError{DecodeErrorCode::WriteFailed, std::move(writeErr)};
                                        return false;
                                    }
                                    leadingOffsetSamples = leadSamples;
                                }
                            }
                        }
                        else
                        {
                            // Split totalOffsetSec into legitimate video-to-audio start
                            // offset and leading damage silence so the damaged interval
                            // is never counted twice.
                            double videoOffsetSec = 0.0;
                            double damageLeadSec = 0.0;
                            if (totalOffsetSec > 0.0)
                            {
                                if (firstLostPacketPtsSec.has_value() && *framePtsSec > *firstLostPacketPtsSec)
                                {
                                    videoOffsetSec = std::max(0.0, *firstLostPacketPtsSec - *videoStartSec);
                                    damageLeadSec = *framePtsSec - std::max(*videoStartSec, *firstLostPacketPtsSec);
                                }
                                else
                                {
                                    const double estDamageSec = static_cast<double>(pendingEstimatedLostTargetSamples) /
                                                                static_cast<double>(options.targetSampleRate);
                                    damageLeadSec = std::min(totalOffsetSec, std::max(0.0, estDamageSec));
                                    videoOffsetSec = totalOffsetSec - damageLeadSec;
                                }
                            }
                            else if (firstLostPacketPtsSec.has_value() && *framePtsSec > *firstLostPacketPtsSec)
                            {
                                damageLeadSec = *framePtsSec - *firstLostPacketPtsSec;
                            }
                            else
                            {
                                damageLeadSec = static_cast<double>(pendingEstimatedLostTargetSamples) /
                                                static_cast<double>(options.targetSampleRate);
                            }

                            const bool exceedsVideoDuration =
                                videoDurationSec > 0.0 && videoOffsetSec > (videoDurationSec + 1.0);
                            if (!std::isfinite(videoOffsetSec) || videoOffsetSec > kMaxVideoAudioOffsetSec ||
                                exceedsVideoDuration)
                            {
                                fatalError = DecodeError{DecodeErrorCode::CorruptedData,
                                                         "Audio start offset relative to video exceeds safety limit"};
                                return false;
                            }
                            if (!std::isfinite(damageLeadSec) || damageLeadSec > maxDamageSec + 1.0)
                            {
                                truncated = true;
                                hitSilenceLimit = true;
                                return false;
                            }

                            if (videoOffsetSec > 0.0)
                            {
                                const auto leadSamples =
                                    static_cast<std::int64_t>(std::llround(videoOffsetSec * options.targetSampleRate));
                                if (leadSamples > 0)
                                {
                                    std::string writeErr;
                                    if (!writer.writeSilenceFrames(leadSamples, writeErr))
                                    {
                                        fatalError = DecodeError{DecodeErrorCode::WriteFailed, std::move(writeErr)};
                                        return false;
                                    }
                                    leadingOffsetSamples = leadSamples;
                                }
                            }

                            std::int64_t damageLeadSamples = 0;
                            if (damageLeadSec > 0.0005)
                            {
                                damageLeadSamples = static_cast<std::int64_t>(
                                    std::llround(damageLeadSec * static_cast<double>(options.targetSampleRate)));
                            }
                            if (damageLeadSamples > 0 && !emitBoundedDamageSilence(damageLeadSamples))
                                return false;
                        }
                    }
                    else
                    {
                        const std::optional<double> firstAudioSec =
                            firstLostPacketPtsSec.has_value() ? firstLostPacketPtsSec
                                                              : streamStartSeconds(audioStream, formatCtx.get());
                        if (firstAudioSec.has_value())
                        {
                            const double offsetSec = *firstAudioSec - *videoStartSec;
                            const bool exceedsVideoDuration =
                                videoDurationSec > 0.0 && offsetSec > (videoDurationSec + 1.0);
                            if (!std::isfinite(offsetSec) || offsetSec > kMaxVideoAudioOffsetSec ||
                                exceedsVideoDuration)
                            {
                                fatalError = DecodeError{DecodeErrorCode::CorruptedData,
                                                         "Audio start offset relative to video exceeds safety limit"};
                                return false;
                            }
                            if (offsetSec > 0.0)
                            {
                                const auto leadSamples =
                                    static_cast<std::int64_t>(std::llround(offsetSec * options.targetSampleRate));
                                if (leadSamples > 0)
                                {
                                    std::string writeErr;
                                    if (!writer.writeSilenceFrames(leadSamples, writeErr))
                                    {
                                        fatalError = DecodeError{DecodeErrorCode::WriteFailed, std::move(writeErr)};
                                        return false;
                                    }
                                    leadingOffsetSamples = leadSamples;
                                }
                            }
                        }

                        if (pendingDamageDetected && pendingEstimatedLostTargetSamples > 0)
                        {
                            if (!emitBoundedDamageSilence(pendingEstimatedLostTargetSamples))
                                return false;
                        }
                    }
                }
                else if (pendingDamageDetected)
                {
                    // Audio-only stream with recorded loss before the first good
                    // frame: fill leading silence from reliable PTS delta or fall
                    // back to accumulated lost-packet estimate, within damage cap.
                    // Without recorded loss, nothing is emitted so MP3/AAC priming
                    // delay is never turned into silence.
                    std::int64_t damageLeadSamples = 0;
                    if (framePtsSec.has_value())
                    {
                        const double originSec = firstLostPacketPtsSec.value_or(
                            streamStartSeconds(audioStream, formatCtx.get()).value_or(0.0));
                        const double gapSec = *framePtsSec - originSec;
                        if (!std::isfinite(gapSec) || gapSec > maxDamageSec + 1.0)
                        {
                            truncated = true;
                            hitSilenceLimit = true;
                            return false;
                        }
                        if (gapSec > 0.0005)
                        {
                            damageLeadSamples = static_cast<std::int64_t>(
                                std::llround(gapSec * static_cast<double>(options.targetSampleRate)));
                        }
                    }
                    if (damageLeadSamples <= 0)
                        damageLeadSamples = pendingEstimatedLostTargetSamples;

                    if (damageLeadSamples > 0 && !emitBoundedDamageSilence(damageLeadSamples))
                        return false;
                }

                pendingDamageDetected = false;
                pendingEstimatedLostTargetSamples = 0;
            }
            else if (pendingDamageDetected || (lastGoodFrameEndSec.has_value() && framePtsSec.has_value()))
            {
                const bool hasStepGap = lastGoodFrameEndSec.has_value() && framePtsSec.has_value();
                const double stepGapSec = hasStepGap ? (*framePtsSec - *lastGoodFrameEndSec) : 0.0;
                if (readsContainerClock)
                {
                    leadSec = *framePtsSec - *audioEndSec;
                    collectLeads(*framePtsSec, *audioEndSec, current.durationSec);
                    clockReading = containerClock.read(leads, stepGapSec);
                }
                const double anchorGapSec = clockReading.missingSec;
                const double maxDamageSec =
                    static_cast<double>(maxDamageSilenceSamples) / static_cast<double>(options.targetSampleRate);

                if (pendingDamageDetected)
                {
                    const std::int64_t estimatedLost = pendingEstimatedLostTargetSamples;
                    pendingDamageDetected = false;
                    pendingEstimatedLostTargetSamples = 0;

                    if (readsContainerClock)
                    {
                        // Anchored container recovery: charge at most the
                        // estimated lost duration to the damage budget and
                        // treat the remainder (or the full gap when no estimate
                        // exists) as a timeline pause under its own cap, then
                        // re-anchor. Exceeding either cap truncates with a
                        // warning so audio already decoded is preserved.
                        if (anchorGapSec > 0.0005)
                        {
                            const std::int64_t maxGapSamples = computeMaxTimelineGapSilenceSamples(
                                knownDurationSec, options.targetSampleRate, outputChannels);
                            const std::int64_t remainingGapBudget =
                                std::max<std::int64_t>(0, maxGapSamples - timelineGapSilenceSamples);
                            const std::int64_t remainingDamageBudget =
                                std::max<std::int64_t>(0, maxDamageSilenceSamples - silenceFilledSamples);
                            const double maxCombinedSec =
                                static_cast<double>(remainingDamageBudget + remainingGapBudget) /
                                static_cast<double>(options.targetSampleRate);
                            if (!std::isfinite(anchorGapSec) || anchorGapSec > maxCombinedSec + 1.0)
                            {
                                truncated = true;
                                hitSilenceLimit = true;
                                return false;
                            }

                            const auto totalGapSamples = static_cast<std::int64_t>(
                                std::llround(anchorGapSec * static_cast<double>(options.targetSampleRate)));
                            if (totalGapSamples > 0)
                            {
                                const std::int64_t damagePart =
                                    estimatedLost > 0 ? std::min(totalGapSamples, estimatedLost) : 0;
                                const std::int64_t pausePart = totalGapSamples - damagePart;

                                if (damagePart > remainingDamageBudget || pausePart > remainingGapBudget)
                                {
                                    truncated = true;
                                    hitSilenceLimit = true;
                                    return false;
                                }

                                if (damagePart > 0 && !emitBoundedDamageSilence(damagePart))
                                    return false;
                                if (pausePart > 0 && !writeTimelineGapSamples(pausePart))
                                    return false;
                                reanchorToCurrentFrame = true;
                            }
                        }
                        else if (estimatedLost > 0)
                        {
                            if (!emitBoundedDamageSilence(estimatedLost))
                                return false;
                            const double filledSec =
                                static_cast<double>(estimatedLost) / static_cast<double>(options.targetSampleRate);
                            anchorDecodedBaseSec += filledSec;
                            leadSec -= filledSec;
                        }
                    }
                    else
                    {
                        // Contiguous elementary streams (raw FLAC, WAV, AIFF,
                        // MP3, AAC) or unanchored fallback: use frame-to-frame
                        // PTS gap or fall back to lost-packet estimate.
                        std::int64_t silenceToEmit = 0;
                        bool usedPtsGap = false;
                        if (hasStepGap && stepGapSec > 0.0005)
                        {
                            if (!std::isfinite(stepGapSec) || stepGapSec > maxDamageSec + 1.0)
                            {
                                truncated = true;
                                hitSilenceLimit = true;
                                return false;
                            }
                            silenceToEmit = static_cast<std::int64_t>(
                                std::llround(stepGapSec * static_cast<double>(options.targetSampleRate)));
                            usedPtsGap = silenceToEmit > 0;
                        }
                        if (silenceToEmit <= 0)
                            silenceToEmit = estimatedLost;

                        if (silenceToEmit > 0)
                        {
                            if (!emitBoundedDamageSilence(silenceToEmit))
                                return false;
                            if (usedPtsGap)
                                reanchorToCurrentFrame = true;
                            else if (anchorPtsSec.has_value())
                                anchorDecodedBaseSec +=
                                    static_cast<double>(silenceToEmit) / static_cast<double>(options.targetSampleRate);
                        }
                    }
                }
                else if (isContiguousElementary)
                {
                    if (hasStepGap && stepGapSec > 0.005)
                    {
                        // Elementary audio streams (e.g. raw FLAC) have no sparse
                        // container timeline; a PTS jump > 5 ms without an explicit
                        // packet error means the parser silently skipped damaged
                        // frame(s) during resync.
                        ++corruptPackets;
                        if (!std::isfinite(stepGapSec) || stepGapSec > maxDamageSec + 1.0)
                        {
                            truncated = true;
                            hitSilenceLimit = true;
                            return false;
                        }
                        const auto silenceToEmit = static_cast<std::int64_t>(
                            std::llround(stepGapSec * static_cast<double>(options.targetSampleRate)));
                        if (silenceToEmit > 0 && !emitBoundedDamageSilence(silenceToEmit))
                            return false;
                    }
                }
                else if (clockReading.isPause)
                {
                    // Legitimate timeline pause (or silently dropped frames) in
                    // a sparse-capable container: emit what is missing without
                    // consuming the damage budget or marking truncated, then
                    // re-anchor so rounding never accumulates.
                    if (!emitTimelineGapSilence(anchorGapSec))
                        return false;
                    reanchorToCurrentFrame = true;
                }

                if (readsContainerClock)
                {
                    if (reanchorToCurrentFrame)
                        leadSec -= clockReading.missingSec;
                    containerClock.advance(clockReading, leadSec, reanchorToCurrentFrame);
                }
            }

            if (auto err = resampler.configure(decoded->ch_layout, frameFmt, frameRate, outputChannels,
                                               options.targetSampleRate, writer))
            {
                fatalError = std::move(*err);
                return false;
            }

            if (auto err = resampler.convertFrame(decoded, writer))
            {
                fatalError = std::move(*err);
                return false;
            }

            ++goodFramesDecoded;
            lastGoodFrameSourceSamples = decoded->nb_samples;
            containerClock.addAudio(current.durationSec);
            if (framePtsSec.has_value())
                lastGoodFrameEndSec = *framePtsSec + current.durationSec;
            else if (lastGoodFrameEndSec.has_value())
                *lastGoodFrameEndSec += current.durationSec;

            if ((reanchorToCurrentFrame || !anchorPtsSec.has_value()) && framePtsSec.has_value())
            {
                // What is left of the lead is drift or oscillation, and stays.
                anchorPtsSec = *framePtsSec - leadSec;
                anchorDecodedBaseSec = 0.0;
                anchorSampleRate = frameRate;
                anchorDecodedSamples = decoded->nb_samples;
            }
            else if (anchorPtsSec.has_value())
            {
                if (anchorSampleRate == frameRate)
                {
                    anchorDecodedSamples += decoded->nb_samples;
                }
                else
                {
                    if (anchorSampleRate > 0 && anchorDecodedSamples > 0)
                    {
                        anchorDecodedBaseSec +=
                            static_cast<double>(anchorDecodedSamples) / static_cast<double>(anchorSampleRate);
                    }
                    anchorSampleRate = frameRate;
                    anchorDecodedSamples = decoded->nb_samples;
                }
            }

            const double decodedSec =
                static_cast<double>(writer.framesWritten() - leadingOffsetSamples) / options.targetSampleRate;
            progress.reportDecodedSeconds(decodedSec);
            return true;
        };

        // Writes queued frames until only `keep` are left. After a failure nothing else may be written.
        auto processQueuedFrames = [&](std::size_t keep) -> bool {
            while (queuedFrames.size() > keep)
            {
                const DecodedFrame current = std::move(queuedFrames.front());
                queuedFrames.pop_front();
                if (!processDecodedFrame(current))
                {
                    queuedFrames.clear();
                    return false;
                }
            }
            return true;
        };

        auto acceptDecodedFrame = [&](AVFrame *decoded) -> bool {
            if (decoded->nb_samples <= 0)
                return true;

            if (decoded->sample_rate <= 0)
                decoded->sample_rate = codecCtx->sample_rate;
            if (decoded->sample_rate < kMinSampleRate || decoded->sample_rate > kMaxSampleRate ||
                decoded->ch_layout.nb_channels <= 0 || decoded->ch_layout.nb_channels > kMaxSourceChannels ||
                decoded->format == AV_SAMPLE_FMT_NONE)
            {
                ++corruptPackets;
                return true;
            }

            DecodedFrame next;
            const std::int64_t rawPts =
                decoded->best_effort_timestamp != AV_NOPTS_VALUE ? decoded->best_effort_timestamp : decoded->pts;
            if (rawPts != AV_NOPTS_VALUE && audioStream->time_base.den > 0)
            {
                const double sec = static_cast<double>(rawPts) * av_q2d(audioStream->time_base);
                if (std::isfinite(sec))
                    next.ptsSec = sec;
            }
            next.durationSec = static_cast<double>(decoded->nb_samples) / decoded->sample_rate;
            next.frame.reset(av_frame_alloc());
            if (!next.frame)
            {
                fatalError = DecodeError{DecodeErrorCode::InternalError, "Failed to allocate AVFrame"};
                return false;
            }
            av_frame_move_ref(next.frame.get(), decoded);
            queuedFrames.push_back(std::move(next));
            return processQueuedFrames(isContiguousElementary ? 0 : kContainerLookaheadFrames);
        };

        // The frames before a lost packet must be written first, or the silence would land before them.
        auto recordLostPacket = [&](const AVPacket *pkt) -> bool {
            return processQueuedFrames(0) && recordLostPacketEstimate(pkt);
        };

        auto drainCodecFrames = [&](bool &producedAnyFrame) -> int {
            producedAnyFrame = false;
            for (;;)
            {
                if (ioState.cancelled || checkCancelled())
                    return AVERROR_EXIT;

                const int recvRet = avcodec_receive_frame(codecCtx.get(), frame.get());
                ioState.rethrowIfCallbackThrew();
                if (recvRet == AVERROR(EAGAIN) || recvRet == AVERROR_EOF)
                    return 0;
                if (recvRet < 0)
                    return recvRet;

                producedAnyFrame = true;
                const bool ok = acceptDecodedFrame(frame.get());
                av_frame_unref(frame.get());
                if (!ok)
                    return AVERROR_EXTERNAL;
            }
        };

        // Main demux + decode loop.
        for (;;)
        {
            if (ioState.cancelled || checkCancelled())
                return DecodeResult::cancelledResult();

            const int readRet = av_read_frame(formatCtx.get(), packet.get());
            ioState.rethrowIfCallbackThrew();
            if (readRet == AVERROR_EOF)
                break;
            if (readRet < 0)
            {
                if (ioState.cancelled || checkCancelled())
                    return DecodeResult::cancelledResult();
                if (ioState.subOpenAttempted)
                {
                    return DecodeResult::failure(DecodeErrorCode::UnsupportedFormat,
                                                 "Playlists and external media references are not allowed");
                }
                if (ioState.readLimitExceeded)
                    return DecodeResult::failure(DecodeErrorCode::CorruptedData,
                                                 "Source file exceeded safe read limit");
                if (ioState.ioError)
                    return DecodeResult::failure(DecodeErrorCode::FileNotFoundOrAccess, ioState.ioErrorMessage);

                if (!processQueuedFrames(0))
                    break;
                if (goodFramesDecoded > 0)
                {
                    truncated = true;
                    break;
                }
                return DecodeResult::failure(DecodeErrorCode::CorruptedData,
                                             "Failed while reading media packets: " + avErrorToString(readRet));
            }

            if (packet->stream_index != audioStreamIndex)
            {
                av_packet_unref(packet.get());
                continue;
            }

            const bool flaggedCorrupt = (packet->flags & AV_PKT_FLAG_CORRUPT) != 0;
            const int sendRet = avcodec_send_packet(codecCtx.get(), packet.get());
            if (sendRet < 0 && sendRet != AVERROR(EAGAIN))
            {
                ++corruptPackets;
                ++consecutiveBadPackets;
                lastPacketFailed = true;
                if (!recordLostPacket(packet.get()))
                {
                    av_packet_unref(packet.get());
                    break;
                }
                av_packet_unref(packet.get());

                if (consecutiveBadPackets >= kMaxConsecutiveBadPackets || corruptPackets >= kMaxTotalBadPackets)
                {
                    if (goodFramesDecoded > 0)
                    {
                        truncated = true;
                        break;
                    }
                    return DecodeResult::failure(DecodeErrorCode::CorruptedData,
                                                 "Audio stream contains too many consecutive corrupted packets");
                }
                continue;
            }

            bool produced = false;
            const int recvStatus = drainCodecFrames(produced);
            if (recvStatus == AVERROR_EXIT)
            {
                av_packet_unref(packet.get());
                return DecodeResult::cancelledResult();
            }
            if (recvStatus == AVERROR_EXTERNAL)
            {
                av_packet_unref(packet.get());
                break;
            }
            if (recvStatus < 0)
            {
                ++corruptPackets;
                ++consecutiveBadPackets;
                lastPacketFailed = true;
                if (!produced && !recordLostPacket(packet.get()))
                {
                    av_packet_unref(packet.get());
                    break;
                }
            }
            else
            {
                if (flaggedCorrupt)
                {
                    ++corruptPackets;
                    if (!produced && !recordLostPacket(packet.get()))
                    {
                        av_packet_unref(packet.get());
                        break;
                    }
                }
                if (produced)
                {
                    consecutiveBadPackets = 0;
                    lastPacketFailed = false;
                }
            }

            av_packet_unref(packet.get());
        }

        if (fatalError.has_value())
            return DecodeResult::failure(fatalError->code, std::move(fatalError->message));

        if (ioState.cancelled || checkCancelled())
            return DecodeResult::cancelledResult();

        // Drain decoder at EOF (unless we already stopped due to damage silence cap).
        if (!hitSilenceLimit && avcodec_send_packet(codecCtx.get(), nullptr) >= 0)
        {
            bool produced = false;
            const int drainStatus = drainCodecFrames(produced);
            if (drainStatus == AVERROR_EXIT)
                return DecodeResult::cancelledResult();
            if (drainStatus == AVERROR_EXTERNAL && fatalError.has_value())
                return DecodeResult::failure(fatalError->code, std::move(fatalError->message));
            // AVERROR_EXTERNAL is our own stop at a silence limit, which already marked the truncation.
            if (drainStatus < 0 && drainStatus != AVERROR_EXTERNAL)
            {
                ++corruptPackets;
                lastPacketFailed = true;
            }
        }

        // No more frames will come to confirm a jump.
        if (!processQueuedFrames(0) && fatalError.has_value())
            return DecodeResult::failure(fatalError->code, std::move(fatalError->message));

        if (goodFramesDecoded == 0 || !writer.isOpen())
        {
            return DecodeResult::failure(DecodeErrorCode::CorruptedData,
                                         "Audio stream yielded no decodable audio samples");
        }

        // Drain resampler at EOF BEFORE checking writer.framesWritten() so very
        // short inputs whose samples stay buffered in the FIR delay line until
        // EOF are flushed out and accepted.
        if (auto err = resampler.drain(writer))
            return DecodeResult::failure(err->code, std::move(err->message));

        if (writer.framesWritten() <= 0)
        {
            return DecodeResult::failure(DecodeErrorCode::CorruptedData,
                                         "Audio stream yielded no decodable audio samples");
        }

        if (lastPacketFailed || pendingDamageDetected)
            truncated = true;

        // Detect clean-EOF truncation via exact-duration headers (WAV/FLAC/AIFF)
        // and container/Xing declared byte sizes.
        if (!truncated && formatCtx->iformat != nullptr)
        {
            if (isExactDurationDemuxer(formatCtx->iformat->name) && audioStream->duration != AV_NOPTS_VALUE &&
                audioStream->duration > 0 && audioStream->time_base.den > 0)
            {
                const std::int64_t expectedTargetSamples = av_rescale_q(audioStream->duration, audioStream->time_base,
                                                                        AVRational{1, options.targetSampleRate});
                const std::int64_t decodedAudioSamples = writer.framesWritten() - leadingOffsetSamples;
                const std::int64_t tolerance =
                    std::max<std::int64_t>(2048, static_cast<std::int64_t>(options.targetSampleRate) / 20);
                if (expectedTargetSamples > tolerance && decodedAudioSamples + tolerance < expectedTargetSamples)
                    truncated = true;
            }
            if (!truncated && hasTruncatedContainerHeader(sourceFile, formatCtx->iformat->name))
                truncated = true;
        }

        // Hash the entire source file from the same already-open OS handle.
        std::string sha256Hex;
        {
            std::string hashErr;
            const auto hashStatus = computeSourceSha256(sourceFile, ioState.isCancelled, progress, sha256Hex, hashErr);
            if (hashStatus == HashStatus::Cancelled)
                return DecodeResult::cancelledResult();
            if (hashStatus == HashStatus::IoError)
                return DecodeResult::failure(DecodeErrorCode::FileNotFoundOrAccess, std::move(hashErr));
        }

        if (checkCancelled())
            return DecodeResult::cancelledResult();

        bool usedRf64 = false;
        {
            std::string finErr;
            if (!writer.finalize(usedRf64, finErr))
                return DecodeResult::failure(DecodeErrorCode::WriteFailed, std::move(finErr));
        }

        // Assemble the entire result and run all user-facing callbacks (including
        // the 100% progress notification) BEFORE atomic publish so any exception
        // or OOM unwinds cleanly and deletes the temporary file without leaving
        // a published output behind.
        static_assert(std::is_nothrow_move_constructible_v<DecodeResult>,
                      "DecodeResult must be nothrow move-constructible after publish");

        DecodedMediaInfo info;
        info.sampleRate = options.targetSampleRate;
        info.channels = outputChannels;
        info.durationSamples = writer.framesWritten();
        info.loudness = writer.loudness();
        info.firstSoundSample = writer.firstSound().value_or(0);
        info.sourceSampleRate = initialSourceRate;
        info.sourceChannels = initialSourceChannels;
        const char *canonicalCodec = avcodec_get_name(audioStream->codecpar->codec_id);
        info.codecName = (canonicalCodec != nullptr && canonicalCodec[0] != '\0')
                             ? canonicalCodec
                             : (decoder->name != nullptr ? decoder->name : "unknown");
        // Prefer container tags, falling back to the selected audio stream. Malformed
        // text should not prevent importing otherwise playable audio.
        const auto tag = [&](const char *key) -> std::string {
            for (const auto *metadata : {formatCtx->metadata, audioStream->metadata})
            {
                const auto *entry = av_dict_get(metadata, key, nullptr, 0);
                if (!entry || !entry->value || !*entry->value)
                    continue;
                const auto size = std::strlen(entry->value);
                if (size > 4096)
                    continue;
                const auto *cursor = reinterpret_cast<const std::uint8_t *>(entry->value);
                const auto *end = cursor + size;
                std::int32_t codepoint;
                bool valid = true;
                while (valid && cursor < end)
                    valid = av_utf8_decode(&codepoint, &cursor, end, 0) >= 0;
                if (valid)
                    return entry->value;
            }
            return {};
        };
        info.title = tag("title");
        info.artist = tag("artist");
        info.sourceSha256 = std::move(sha256Hex);
        info.truncated = truncated;
        info.warningCount = corruptPackets + (truncated && corruptPackets == 0 ? 1ULL : 0ULL);
        info.warningSummary = buildWarningSummary(corruptPackets, truncated, stoppedAtPause, silenceFilledSamples);
        info.usedRf64 = usedRf64;
        DecodeResult successResult = DecodeResult::success(std::move(info));

        if (hooks.beforePublish)
            hooks.beforePublish();

        if (checkCancelled())
            return DecodeResult::cancelledResult();

        progress.report(1.0);

        if (checkCancelled())
            return DecodeResult::cancelledResult();

        {
            std::string pubErr;
            const auto pubStatus = writer.publishNoOverwrite(options.outputPath, pubErr);
            if (pubStatus == PublishStatus::AlreadyExists)
                return DecodeResult::failure(DecodeErrorCode::OutputAlreadyExists, std::move(pubErr));
            if (pubStatus != PublishStatus::Ok)
                return DecodeResult::failure(DecodeErrorCode::WriteFailed, std::move(pubErr));
        }

        return successResult;
    }
    catch (const std::bad_alloc &)
    {
        return DecodeResult::failure(DecodeErrorCode::InternalError, "Out of memory while decoding media");
    }
}
} // namespace detail

DecodeResult decodeToWav(const DecodeOptions &options)
{
    return detail::decodeToWavWithHooks(options, detail::DecodeHooks{});
}
} // namespace deejai::media
