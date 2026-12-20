#include "MediaImporter.h"
#include "MediaInternal.h"
#include "PlatformFile.h"
#include "TestFixtures.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <winioctl.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace
{
using namespace deejai::media;
using namespace deejai::media::test;

int countFilesInDir(const std::filesystem::path &dir)
{
    int count = 0;
    std::error_code ec;
    for (const auto &entry : std::filesystem::directory_iterator(detail::toNativeLongPath(dir), ec))
    {
        (void)entry;
        ++count;
    }
    return count;
}

std::string readTextFile(const std::filesystem::path &path)
{
    std::ifstream in(detail::toNativeLongPath(path), std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

struct ScopedCurrentPath
{
    std::filesystem::path previous;
    explicit ScopedCurrentPath(const std::filesystem::path &next) : previous(std::filesystem::current_path())
    {
        std::filesystem::current_path(next);
    }
    ~ScopedCurrentPath()
    {
        std::error_code ec;
        std::filesystem::current_path(previous, ec);
    }
};

// Kernel-level observer that detects if any code (including FFmpeg C demuxers)
// opens the target file at all:
//   - Windows: requests an exclusive RWH NTFS oplock (FSCTL_REQUEST_OPLOCK).
//     Even a read-only open by another handle immediately breaks an RWH oplock.
//     A watcher thread records the break and closes the handle immediately so
//     the opener is never stalled.
//   - POSIX: creates a FIFO at targetPath and waits in a watcher thread on
//     open(O_WRONLY), which unblocks the instant any reader opens the path.
class FileOpenProbe
{
  public:
    explicit FileOpenProbe(const std::filesystem::path &path) : path_(path)
    {
#if defined(_WIN32)
        const auto longPath = detail::toNativeLongPath(path_);
        handle_ = ::CreateFileW(longPath.c_str(), GENERIC_READ | GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                FILE_FLAG_OVERLAPPED, nullptr);
        if (handle_ == INVALID_HANDLE_VALUE)
            throw std::runtime_error("FileOpenProbe: CreateFileW failed");

        ov_.hEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        stopEvent_ = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (ov_.hEvent == nullptr || stopEvent_ == nullptr)
            throw std::runtime_error("FileOpenProbe: CreateEventW failed");

        REQUEST_OPLOCK_INPUT_BUFFER req{};
        req.StructureVersion = REQUEST_OPLOCK_CURRENT_VERSION;
        req.StructureLength = sizeof(req);
        req.RequestedOplockLevel = OPLOCK_LEVEL_CACHE_READ | OPLOCK_LEVEL_CACHE_WRITE | OPLOCK_LEVEL_CACHE_HANDLE;
        req.Flags = REQUEST_OPLOCK_INPUT_FLAG_REQUEST;

        DWORD bytesReturned = 0;
        const BOOL ok = ::DeviceIoControl(handle_, FSCTL_REQUEST_OPLOCK, &req, sizeof(req), &resp_, sizeof(resp_),
                                          &bytesReturned, &ov_);
        if (ok || ::GetLastError() != ERROR_IO_PENDING)
            throw std::runtime_error("FileOpenProbe: FSCTL_REQUEST_OPLOCK did not arm");

        watcher_ = std::thread([this] {
            HANDLE events[2] = {ov_.hEvent, stopEvent_};
            const DWORD waited = ::WaitForMultipleObjects(2, events, FALSE, INFINITE);
            if (waited == WAIT_OBJECT_0 && !stopping_.load(std::memory_order_acquire))
            {
                opened_.store(true, std::memory_order_release);
                // Close immediately to acknowledge the oplock break and unblock the opener.
                HANDLE h = handle_.exchange(INVALID_HANDLE_VALUE);
                if (h != INVALID_HANDLE_VALUE)
                    ::CloseHandle(h);
            }
        });
#else
        std::error_code ec;
        std::filesystem::remove(path_, ec);
        if (::mkfifo(path_.c_str(), 0600) != 0)
            throw std::runtime_error("FileOpenProbe: mkfifo failed");

        watcher_ = std::thread([this] {
            const int fd = ::open(path_.c_str(), O_WRONLY);
            if (fd >= 0)
            {
                if (!stopping_.load(std::memory_order_acquire))
                    opened_.store(true, std::memory_order_release);
                ::close(fd);
            }
        });
#endif
    }

    ~FileOpenProbe()
    {
        stopping_.store(true, std::memory_order_release);
#if defined(_WIN32)
        if (stopEvent_ != nullptr)
            ::SetEvent(stopEvent_);
        HANDLE h = handle_.exchange(INVALID_HANDLE_VALUE);
        if (h != INVALID_HANDLE_VALUE)
        {
            ::CancelIoEx(h, &ov_);
            ::CloseHandle(h);
        }
        if (watcher_.joinable())
            watcher_.join();
        if (ov_.hEvent != nullptr)
            ::CloseHandle(ov_.hEvent);
        if (stopEvent_ != nullptr)
            ::CloseHandle(stopEvent_);
#else
        const int dummyRd = ::open(path_.c_str(), O_RDONLY | O_NONBLOCK);
        if (watcher_.joinable())
            watcher_.join();
        if (dummyRd >= 0)
            ::close(dummyRd);
#endif
    }

    bool wasOpened() const noexcept
    {
        return opened_.load(std::memory_order_acquire);
    }

  private:
    std::filesystem::path path_;
    std::atomic<bool> stopping_{false};
    std::atomic<bool> opened_{false};
    std::thread watcher_;
#if defined(_WIN32)
    std::atomic<HANDLE> handle_{INVALID_HANDLE_VALUE};
    OVERLAPPED ov_{};
    REQUEST_OPLOCK_OUTPUT_BUFFER resp_{};
    HANDLE stopEvent_ = nullptr;
#endif
};
} // namespace

TEST_CASE("WAV mono and stereo decode cleanly and match JUCE WavAudioFormat", "[formats]")
{
    ScopedTempDir tmp("wav_basic");

    SECTION("Mono WAV stays mono at 48 kHz")
    {
        const auto src = tmp.path() / "mono.wav";
        const auto dst = tmp.path() / "mono_out.wav";
        const auto samples = generateSine(48000, 1, 24000, 440.0, 0.5);
        writePcmWavFile(src, 48000, 1, samples, false);

        std::vector<double> progressValues;
        const auto res = decodeToWav({src, dst, 48000, [&](double p) { progressValues.push_back(p); }, {}});
        REQUIRE(res.ok());
        REQUIRE(res.info.has_value());
        CHECK(res.info->sampleRate == 48000);
        CHECK(res.info->channels == 1);
        CHECK(res.info->sourceSampleRate == 48000);
        CHECK(res.info->sourceChannels == 1);
        CHECK(res.info->durationSamples == 24000);
        CHECK(res.info->codecName == "pcm_s16le");
        CHECK(res.info->sourceSha256 == referenceSha256(src));
        CHECK(res.info->warningCount == 0);
        CHECK_FALSE(res.info->truncated);
        CHECK_FALSE(res.info->usedRf64);
        REQUIRE_FALSE(progressValues.empty());
        CHECK(progressValues.front() >= 0.0);
        CHECK(progressValues.back() == Catch::Approx(1.0));
        for (std::size_t i = 1; i < progressValues.size(); ++i)
            CHECK(progressValues[i] >= progressValues[i - 1]);

        const auto wav = readWavWithJuce(dst);
        REQUIRE(wav.ok);
        CHECK(wav.sampleRate == 48000);
        CHECK(wav.channels == 1);
        CHECK(wav.bitsPerSample == 32);
        CHECK(wav.isFloat);
        CHECK_FALSE(wav.isRf64);
        CHECK(wav.numFrames == res.info->durationSamples);

        // Tolerance: 16-bit PCM quantization introduces <= 1/32768 (~3.1e-5) error per sample.
        const double freq = estimateDominantFrequencyHz(wav.interleaved, 1, 0, 48000, 1000, 20000);
        const double peak = measurePeakAmplitude(wav.interleaved, 1, 0, 1000, 20000);
        CHECK(freq == Catch::Approx(440.0).margin(0.5));
        CHECK(peak == Catch::Approx(0.5).margin(0.001));
    }

    SECTION("44.1 kHz to 48 kHz resampling preserves frequency, amplitude, duration, and click alignment")
    {
        const auto srcSine = tmp.path() / "sine_441.wav";
        const auto dstSine = tmp.path() / "sine_48.wav";
        // 1.0 s stereo 44.1 kHz sine at 440 Hz (L) and 880 Hz (R).
        std::vector<float> stereo(44100 * 2);
        for (int i = 0; i < 44100; ++i)
        {
            const double t = static_cast<double>(i) / 44100.0;
            stereo[static_cast<std::size_t>(i * 2)] =
                static_cast<float>(0.6 * std::sin(2.0 * 3.14159265358979323846 * 440.0 * t));
            stereo[static_cast<std::size_t>(i * 2 + 1)] =
                static_cast<float>(0.4 * std::sin(2.0 * 3.14159265358979323846 * 880.0 * t));
        }
        writePcmWavFile(srcSine, 44100, 2, stereo, true);

        const auto res = decodeToWav({srcSine, dstSine, 48000, {}, {}});
        REQUIRE(res.ok());
        CHECK(res.info->sampleRate == 48000);
        CHECK(res.info->channels == 2);
        CHECK(res.info->sourceSampleRate == 44100);
        CHECK(res.info->sourceChannels == 2);
        CHECK(res.info->codecName == "pcm_f32le");
        // Tolerance: polyphase resampler tail flush adds at most ~64 samples (~1.3 ms) over exact 48000.
        CHECK(std::abs(res.info->durationSamples - 48000) <= 64);

        const auto wav = readWavWithJuce(dstSine);
        REQUIRE(wav.ok);
        CHECK(wav.numFrames == res.info->durationSamples);

        // Tolerance: steady-state interior avoids resampler boundary transients; frequency within 0.5 Hz, amplitude
        // within 1%.
        const double freqL = estimateDominantFrequencyHz(wav.interleaved, 2, 0, 48000, 2400, 40000);
        const double freqR = estimateDominantFrequencyHz(wav.interleaved, 2, 1, 48000, 2400, 40000);
        const double peakL = measurePeakAmplitude(wav.interleaved, 2, 0, 2400, 40000);
        const double peakR = measurePeakAmplitude(wav.interleaved, 2, 1, 2400, 40000);
        CHECK(freqL == Catch::Approx(440.0).margin(0.5));
        CHECK(freqR == Catch::Approx(880.0).margin(0.5));
        CHECK(peakL == Catch::Approx(0.6).margin(0.01));
        CHECK(peakR == Catch::Approx(0.4).margin(0.01));

        // Click alignment: impulse at 100.0 ms (sample 4410 @ 44.1 kHz) must land at sample 4800 @ 48 kHz.
        const auto srcClick = tmp.path() / "click_441.wav";
        const auto dstClick = tmp.path() / "click_48.wav";
        writePcmWavFile(srcClick, 44100, 1, generateClick(44100, 1, 22050, 4410, 0.9), true);

        const auto clickRes = decodeToWav({srcClick, dstClick, 48000, {}, {}});
        REQUIRE(clickRes.ok());
        const auto clickWav = readWavWithJuce(dstClick);
        REQUIRE(clickWav.ok);
        const std::int64_t peakPos = findPeakFrame(clickWav.interleaved, 1, 0, 0, clickWav.numFrames);
        // Tolerance: linear-phase FIR resampler group delay / fractional sample rounding <= 4 samples (<0.1 ms).
        CHECK(std::abs(peakPos - 4800) <= 4);
    }

    SECTION("Very short 8-sample WAV resampled from 44.1 kHz to 48 kHz succeeds after resampler drain")
    {
        const auto src = tmp.path() / "tiny_8.wav";
        const auto dst = tmp.path() / "tiny_8_48k.wav";
        std::vector<float> tiny = {0.0f, 0.25f, 0.5f, 0.75f, 0.5f, 0.25f, 0.0f, -0.25f};
        writePcmWavFile(src, 44100, 1, tiny, true);

        const auto res = decodeToWav({src, dst, 48000, {}, {}});
        REQUIRE(res.ok());
        REQUIRE(res.info.has_value());
        CHECK(res.info->sampleRate == 48000);
        CHECK(res.info->channels == 1);
        CHECK(res.info->durationSamples > 0);
        // 8 samples @ 44.1 kHz ~= 8.71 samples @ 48 kHz (+ resampler filter tail <= 32 samples).
        CHECK(res.info->durationSamples <= 40);

        const auto wav = readWavWithJuce(dst);
        REQUIRE(wav.ok);
        CHECK(wav.numFrames == res.info->durationSamples);
        CHECK(measurePeakAmplitude(wav.interleaved, 1, 0, 0, wav.numFrames) > 0.2);
    }
}

TEST_CASE("FLAC and ALAC decode cleanly, and 5.1 downmix stays within 0 dBFS", "[formats]")
{
    ScopedTempDir tmp("flac_alac_51");

    SECTION("FLAC stereo 44.1 kHz -> 48 kHz")
    {
        const auto src = tmp.path() / "tone.flac";
        const auto dst = tmp.path() / "tone.wav";
        encodeAudioWithFfmpeg(src, "flac", 44100, 2, generateSine(44100, 2, 44100, 523.25, 0.5));

        const auto res = decodeToWav({src, dst, 48000, {}, {}});
        REQUIRE(res.ok());
        CHECK(res.info->codecName == "flac");
        CHECK(res.info->sourceSampleRate == 44100);
        CHECK(res.info->sourceChannels == 2);
        CHECK(res.info->channels == 2);
        CHECK(res.info->sourceSha256 == referenceSha256(src));
        CHECK(std::abs(res.info->durationSamples - 48000) <= 64);

        const auto wav = readWavWithJuce(dst);
        REQUIRE(wav.ok);
        const double freq = estimateDominantFrequencyHz(wav.interleaved, 2, 0, 48000, 2400, 40000);
        CHECK(freq == Catch::Approx(523.25).margin(0.5));
    }

    SECTION("Progress callback is not invoked when source duration is unknown")
    {
        const auto src = tmp.path() / "unknown_dur.flac";
        const auto dst = tmp.path() / "unknown_dur.wav";
        encodeAudioWithFfmpeg(src, "flac", 48000, 1, generateSine(48000, 1, 12000, 440.0, 0.5));

        // Zero the 36-bit total_samples field in FLAC STREAMINFO (bytes 21..25: low 4 bits of byte 21 + bytes 22..25).
        // Per the FLAC specification, total_samples == 0 signals an unknown stream duration.
        {
            std::fstream f(detail::toNativeLongPath(src), std::ios::binary | std::ios::in | std::ios::out);
            REQUIRE(f.good());
            f.seekg(21);
            char b21 = 0;
            f.read(&b21, 1);
            b21 = static_cast<char>(static_cast<unsigned char>(b21) & 0xF0U);
            const char zeros[5] = {b21, 0, 0, 0, 0};
            f.seekp(21);
            f.write(zeros, 5);
            f.flush();
        }

        int progressCalls = 0;
        const auto res = decodeToWav({src, dst, 48000, [&](double) { ++progressCalls; }, {}});
        REQUIRE(res.ok());
        CHECK(res.info->durationSamples == 12000);
        CHECK(progressCalls == 0);
    }

    SECTION("ALAC mono 48 kHz")
    {
        const auto src = tmp.path() / "tone.m4a";
        const auto dst = tmp.path() / "tone_alac.wav";
        encodeAudioWithFfmpeg(src, "alac", 48000, 1, generateSine(48000, 1, 24000, 330.0, 0.4));

        const auto res = decodeToWav({src, dst, 48000, {}, {}});
        REQUIRE(res.ok());
        CHECK(res.info->codecName == "alac");
        CHECK(res.info->channels == 1);
        CHECK(res.info->durationSamples == 24000);

        const auto wav = readWavWithJuce(dst);
        REQUIRE(wav.ok);
        const double freq = estimateDominantFrequencyHz(wav.interleaved, 1, 0, 48000, 1000, 20000);
        CHECK(freq == Catch::Approx(330.0).margin(0.5));
    }

    SECTION("Healthy file with multiple decoded frames per packet produces exact duration and zero warnings")
    {
        const auto src = tmp.path() / "multi_frame_packets.mkv";
        const auto dst = tmp.path() / "multi_frame_packets.wav";
        // 8 FLAC frames (~0.77 s) packed 2-per-packet in Matroska (4 packets).
        // The second frame of each packet has PTS == AV_NOPTS_VALUE; the importer
        // must advance its timestamp tracker by nb_samples/rate and not insert
        // false silence or warnings.
        constexpr std::int64_t kFrames = 4608 * 8;
        generateMultiFramePacketMkv(src, 48000, 1, generateSine(48000, 1, kFrames, 440.0, 0.5));

        const auto res = decodeToWav({src, dst, 48000, {}, {}});
        REQUIRE(res.ok());
        REQUIRE(res.info.has_value());
        CHECK(res.info->warningCount == 0);
        CHECK_FALSE(res.info->truncated);
        CHECK(res.info->durationSamples == kFrames);

        const auto wav = readWavWithJuce(dst);
        REQUIRE(wav.ok);
        CHECK(wav.numFrames == kFrames);
        const double freq = estimateDominantFrequencyHz(wav.interleaved, 1, 0, 48000, 2000, kFrames - 4000);
        CHECK(freq == Catch::Approx(440.0).margin(0.5));
    }

    SECTION("Healthy Matroska with a legitimate 5 s pause keeps second segment intact and click aligned")
    {
        // Audio in [0, 1.0 s) and [6.0 s, 7.0 s) with a sharp click at 6.5 s (sample 312000 @ 48 kHz).
        // Must fill the 5 s pause with exact silence, NOT consume the damage budget,
        // NOT mark truncated, and NOT emit damage warnings.
        const auto src = tmp.path() / "legit_pause.mkv";
        const auto dst = tmp.path() / "legit_pause.wav";
        generatePausedMkv(src, 48000, 1, 1.0, 5.0, 1.0, 0.5);

        const auto res = decodeToWav({src, dst, 48000, {}, {}});
        REQUIRE(res.ok());
        REQUIRE(res.info.has_value());
        CHECK(res.info->warningCount == 0);
        CHECK_FALSE(res.info->truncated);
        // Total duration: 7.0 s = 336000 samples (Matroska 1 ms timebase rounding <= 96 samples = 2 ms).
        CHECK(std::abs(res.info->durationSamples - 336000) <= 96);

        const auto wav = readWavWithJuce(dst);
        REQUIRE(wav.ok);
        CHECK(wav.numFrames == res.info->durationSamples);
        // Pause interior [1.2 s, 5.8 s] must be pure silence.
        CHECK(measurePeakAmplitude(wav.interleaved, 1, 0, 57600, 220800) == Catch::Approx(0.0).margin(1e-6));
        // Click at 6.5 s (sample 312000) must land within <= 48 samples (1 ms Matroska timebase precision).
        const std::int64_t peakPos = findPeakFrame(wav.interleaved, 1, 0, 288000, wav.numFrames - 288000);
        CHECK(std::abs(peakPos - 312000) <= 48);
    }

    SECTION("5.1 full-scale in-phase source downmixes to stereo without exceeding 0 dBFS")
    {
        const auto src = tmp.path() / "surround51.flac";
        const auto dst = tmp.path() / "surround51_stereo.wav";
        // Worst-case constructive interference: all 6 channels in-phase at 0.99 amplitude (-0.09 dBFS).
        // Without rematrix_maxval=1.0, L_out = FL + 0.707*FC + 0.707*BL would peak at ~2.39 (+7.5 dBFS).
        encodeAudioWithFfmpeg(src, "flac", 48000, 6, generateSine(48000, 6, 24000, 440.0, 0.99));

        const auto res = decodeToWav({src, dst, 48000, {}, {}});
        REQUIRE(res.ok());
        CHECK(res.info->sourceChannels == 6);
        CHECK(res.info->channels == 2);
        CHECK(res.info->durationSamples == 24000);

        const auto wav = readWavWithJuce(dst);
        REQUIRE(wav.ok);
        const double peakL = measurePeakAmplitude(wav.interleaved, 2, 0, 0, wav.numFrames);
        const double peakR = measurePeakAmplitude(wav.interleaved, 2, 1, 0, wav.numFrames);
        CHECK(peakL > 0.5);
        CHECK(peakR > 0.5);
        // Normalized downmix matrix guarantees peak <= 1.0 (0 dBFS) with tiny 1e-5 float rounding margin.
        CHECK(peakL <= 1.00001);
        CHECK(peakR <= 1.00001);
    }
}

TEST_CASE("MP3 and AAC respect encoder delay and padding without extra leading silence", "[formats]")
{
    ScopedTempDir tmp("mp3_aac_delay");

    SECTION("Synthetic MP3 stereo 44.1 kHz -> 48 kHz")
    {
        const auto src = testDataDir() / "sine_440hz_44100_stereo.mp3";
        const auto dst = tmp.path() / "mp3_stereo.wav";

        const auto res = decodeToWav({src, dst, 48000, {}, {}});
        REQUIRE(res.ok());
        CHECK(res.info->codecName == "mp3");
        CHECK(res.info->sourceSampleRate == 44100);
        CHECK(res.info->sourceChannels == 2);
        CHECK(res.info->channels == 2);
        CHECK(res.info->sourceSha256 == referenceSha256(src));
        // Tolerance: gapless MP3 with Xing tag trimmed + 44.1->48 kHz resampler tail <= 64 samples (~1.3 ms).
        // Without delay/padding trimming, duration would be inflated by > 2000 samples (> 40 ms).
        CHECK(std::abs(res.info->durationSamples - 48000) <= 64);

        const auto wav = readWavWithJuce(dst);
        REQUIRE(wav.ok);
        const double freqL = estimateDominantFrequencyHz(wav.interleaved, 2, 0, 48000, 4800, 38000);
        const double freqR = estimateDominantFrequencyHz(wav.interleaved, 2, 1, 48000, 4800, 38000);
        const double peakL = measurePeakAmplitude(wav.interleaved, 2, 0, 4800, 38000);
        // Tolerance: 128 kbps MP3 preserves pure sine frequency within 1 Hz and amplitude within 5%.
        CHECK(freqL == Catch::Approx(440.0).margin(1.0));
        CHECK(freqR == Catch::Approx(880.0).margin(1.0));
        CHECK(peakL == Catch::Approx(0.5).margin(0.03));
    }

    SECTION("Synthetic MP3 click preserves exact timing after trimming LAME encoder delay")
    {
        const auto src = testDataDir() / "click_44100_mono.mp3";
        const auto dst441 = tmp.path() / "click_441.wav";
        const auto dst48 = tmp.path() / "click_48.wav";

        // At native 44.1 kHz: click was synthesized at sample 4410 (100.0 ms), total 22050 samples (0.5 s).
        // LAME adds 1105 samples of encoder+decoder delay; if untrimmed, click would land at ~5515.
        const auto r441 = decodeToWav({src, dst441, 44100, {}, {}});
        REQUIRE(r441.ok());
        CHECK(r441.info->channels == 1);
        CHECK(std::abs(r441.info->durationSamples - 22050) <= 32);

        const auto w441 = readWavWithJuce(dst441);
        REQUIRE(w441.ok);
        const std::int64_t peak441 = findPeakFrame(w441.interleaved, 1, 0, 0, w441.numFrames);
        // Tolerance: MDCT windowing in 128 kbps MP3 may shift the peak by <= 16 samples (<0.4 ms),
        // far smaller than the 1105-sample (25 ms) encoder delay.
        CHECK(std::abs(peak441 - 4410) <= 16);

        // Resampled to 48 kHz: 100.0 ms = sample 4800.
        const auto r48 = decodeToWav({src, dst48, 48000, {}, {}});
        REQUIRE(r48.ok());
        const auto w48 = readWavWithJuce(dst48);
        REQUIRE(w48.ok);
        const std::int64_t peak48 = findPeakFrame(w48.interleaved, 1, 0, 0, w48.numFrames);
        CHECK(std::abs(peak48 - 4800) <= 20);
    }

    SECTION("Native AAC in MP4 trims encoder priming delay so click aligns at 100.0 ms")
    {
        const auto src = tmp.path() / "click_aac.mp4";
        const auto dst = tmp.path() / "click_aac.wav";
        // Synthesize 0.5 s mono @ 48 kHz with click at sample 4800 (100.0 ms).
        // FFmpeg's native AAC encoder adds 1024 priming samples recorded in the MP4 elst edit list.
        encodeAudioWithFfmpeg(src, "aac", 48000, 1, generateClick(48000, 1, 24000, 4800, 0.9));

        const auto res = decodeToWav({src, dst, 48000, {}, {}});
        REQUIRE(res.ok());
        CHECK(res.info->codecName == "aac");
        CHECK(res.info->channels == 1);
        // Without elst/skip_samples trimming, peak would be shifted by 1024 samples (to ~5824).
        const auto wav = readWavWithJuce(dst);
        REQUIRE(wav.ok);
        const std::int64_t peakPos = findPeakFrame(wav.interleaved, 1, 0, 0, wav.numFrames);
        CHECK(std::abs(peakPos - 4800) <= 16);
    }
}

TEST_CASE("MP4 video extraction, video-relative audio offset, and mid-stream rate change", "[formats]")
{
    ScopedTempDir tmp("mp4_video");

    SECTION("MP4 with video and audio extracts audio cleanly")
    {
        const auto src = tmp.path() / "av.mp4";
        const auto dst = tmp.path() / "av.wav";
        generateMp4VideoFile(src, 1.0, true, 48000, 2, 440.0, 0.0);

        const auto res = decodeToWav({src, dst, 48000, {}, {}});
        REQUIRE(res.ok());
        CHECK(res.info->channels == 2);
        CHECK(res.info->codecName == "aac");

        const auto wav = readWavWithJuce(dst);
        REQUIRE(wav.ok);
        const double freq = estimateDominantFrequencyHz(wav.interleaved, 2, 0, 48000, 4800, 30000);
        CHECK(freq == Catch::Approx(440.0).margin(1.5));
    }

    SECTION("MP4 where audio starts after video t=0 preserves offset with leading silence")
    {
        const auto src = tmp.path() / "delayed_audio.mp4";
        const auto dst = tmp.path() / "delayed_audio.wav";
        // Video runs 0.0..1.0 s; audio starts at +0.25 s (12000 samples @ 48 kHz).
        generateMp4VideoFile(src, 1.0, true, 48000, 1, 440.0, 0.25);

        const auto res = decodeToWav({src, dst, 48000, {}, {}});
        REQUIRE(res.ok());
        const auto wav = readWavWithJuce(dst);
        REQUIRE(wav.ok);

        // First 0.20 s (9600 samples) must be pure silence (offset is 0.25 s = 12000 samples).
        const double leadingPeak = measurePeakAmplitude(wav.interleaved, 1, 0, 0, 9600);
        CHECK(leadingPeak == Catch::Approx(0.0).margin(1e-6));

        // Audio after 0.35 s (16800 samples) must contain the 440 Hz tone.
        const double toneRms = measureRmsAmplitude(wav.interleaved, 1, 0, 16800, 20000);
        const double toneFreq = estimateDominantFrequencyHz(wav.interleaved, 1, 0, 48000, 16800, 20000);
        CHECK(toneRms > 0.2);
        CHECK(toneFreq == Catch::Approx(440.0).margin(2.0));
    }

    SECTION("Mid-stream sample rate change (44.1 kHz -> 48 kHz concatenated MP3) decodes without failing")
    {
        const auto partA = testDataDir() / "click_44100_mono.mp3";
        const auto partB = testDataDir() / "sine_660hz_48000_mono.mp3";
        const auto combined = tmp.path() / "rate_change.mp3";
        const auto dst = tmp.path() / "rate_change.wav";

        {
            std::ofstream out(detail::toNativeLongPath(combined), std::ios::binary | std::ios::trunc);
            std::ifstream inA(detail::toNativeLongPath(partA), std::ios::binary);
            std::ifstream inB(detail::toNativeLongPath(partB), std::ios::binary);
            out << inA.rdbuf() << inB.rdbuf();
        }

        const auto res = decodeToWav({combined, dst, 48000, {}, {}});
        REQUIRE(res.ok());
        CHECK(res.info->sampleRate == 48000);
        CHECK(res.info->channels == 1);
        // Combined audio is ~0.5 s + 0.3 s = 0.8 s (~38400 frames @ 48 kHz).
        CHECK(res.info->durationSamples > 30000);

        const auto wav = readWavWithJuce(dst);
        REQUIRE(wav.ok);
        // Second segment (near the end) should carry the 660 Hz tone after the 44.1->48 kHz switch.
        const std::int64_t tailStart = std::max<std::int64_t>(0, wav.numFrames - 10000);
        const double tailFreq = estimateDominantFrequencyHz(wav.interleaved, 1, 0, 48000, tailStart, 8000);
        CHECK(tailFreq == Catch::Approx(660.0).margin(5.0));
    }
}

TEST_CASE("RF64 output above threshold is valid EBU Tech 3306 and readable by JUCE", "[formats]")
{
    ScopedTempDir tmp("rf64");
    const auto src = tmp.path() / "src.wav";
    const auto dst = tmp.path() / "out_rf64.wav";
    writePcmWavFile(src, 48000, 2, generateSine(48000, 2, 4800, 440.0, 0.5), true);

    // Lower the RF64 switch threshold to 1024 bytes so we exercise the exact
    // in-place JUNK->ds64 upgrade path without writing 4 GiB to disk.
    detail::DecodeHooks hooks;
    hooks.rf64ThresholdBytes = 1024;

    const auto res = detail::decodeToWavWithHooks({src, dst, 48000, {}, {}}, hooks);
    REQUIRE(res.ok());
    CHECK(res.info->usedRf64);
    CHECK(readFourCc(dst) == "RF64");
    CHECK(res.info->durationSamples == 4800);

    const auto wav = readWavWithJuce(dst);
    REQUIRE(wav.ok);
    CHECK(wav.isRf64);
    CHECK(wav.sampleRate == 48000);
    CHECK(wav.channels == 2);
    CHECK(wav.bitsPerSample == 32);
    CHECK(wav.isFloat);
    CHECK(wav.numFrames == 4800);

    const double freq = estimateDominantFrequencyHz(wav.interleaved, 2, 0, 48000, 200, 4000);
    CHECK(freq == Catch::Approx(440.0).margin(1.0));
}

TEST_CASE("Unicode, emoji, Windows long paths (>260 chars), and parallel threads work cleanly", "[formats]")
{
    ScopedTempDir tmp("unicode_long_parallel");

    SECTION("Accents, emoji, and paths longer than 260 characters on source and destination")
    {
        // Build nested directories so the full path exceeds 280 characters on Windows.
        std::filesystem::path deepDir = tmp.path();
        for (int i = 0; i < 6; ++i)
            deepDir /= detail::utf8ToPath("pasta_música_ação_🎵_" + std::to_string(i) + "_01234567890123456789");

        std::filesystem::create_directories(detail::toNativeLongPath(deepDir));
        const auto src = deepDir / detail::utf8ToPath("faixa_áéíóú_ç_🎧.wav");
        const auto dst = deepDir / detail::utf8ToPath("saída_õãê_🎹.wav");

        REQUIRE(detail::pathToUtf8(src).size() > 260);
        REQUIRE(detail::pathToUtf8(dst).size() > 260);

        writePcmWavFile(src, 48000, 1, generateSine(48000, 1, 4800, 440.0, 0.5), true);

        const auto res = decodeToWav({src, dst, 48000, {}, {}});
        REQUIRE(res.ok());
        CHECK(res.info->durationSamples == 4800);
        CHECK(res.info->sourceSha256 == referenceSha256(src));

        const auto wav = readWavWithJuce(dst);
        REQUIRE(wav.ok);
        CHECK(wav.numFrames == 4800);
    }

    SECTION("Two simultaneous conversions on different threads succeed cleanly")
    {
        const auto src1 = tmp.path() / "t1.flac";
        const auto dst1 = tmp.path() / "t1_out.wav";
        const auto src2 = testDataDir() / "sine_440hz_44100_stereo.mp3";
        const auto dst2 = tmp.path() / "t2_out.wav";

        encodeAudioWithFfmpeg(src1, "flac", 48000, 2, generateSine(48000, 2, 48000, 330.0, 0.4));

        DecodeResult r1;
        DecodeResult r2;
        std::thread th1([&] { r1 = decodeToWav({src1, dst1, 48000, {}, {}}); });
        std::thread th2([&] { r2 = decodeToWav({src2, dst2, 48000, {}, {}}); });
        th1.join();
        th2.join();

        REQUIRE(r1.ok());
        REQUIRE(r2.ok());
        CHECK(r1.info->durationSamples == 48000);
        CHECK(std::abs(r2.info->durationSamples - 48000) <= 64);
        CHECK(r1.info->sourceSha256 == referenceSha256(src1));
        CHECK(r2.info->sourceSha256 == referenceSha256(src2));
    }
}

TEST_CASE("Error classification, playlist blocking, no-overwrite, and cleanup guarantees", "[errors]")
{
    ScopedTempDir tmp("errors");

    SECTION("Missing file returns FileNotFoundOrAccess")
    {
        const auto res = decodeToWav({tmp.path() / "does_not_exist.wav", tmp.path() / "out.wav", 48000, {}, {}});
        REQUIRE_FALSE(res.ok());
        REQUIRE(res.error.has_value());
        CHECK(res.error->code == DecodeErrorCode::FileNotFoundOrAccess);
        CHECK(countFilesInDir(tmp.path()) == 0);
    }

    SECTION("Empty file returns CorruptedData")
    {
        const auto emptyFile = tmp.path() / "empty.mp3";
        {
            std::ofstream out(detail::toNativeLongPath(emptyFile), std::ios::binary);
        }
        const auto res = decodeToWav({emptyFile, tmp.path() / "out.wav", 48000, {}, {}});
        REQUIRE_FALSE(res.ok());
        REQUIRE(res.error.has_value());
        CHECK(res.error->code == DecodeErrorCode::CorruptedData);
        CHECK(countFilesInDir(tmp.path()) == 1);
    }

    SECTION("Plain text with .mp3 extension returns UnsupportedFormat")
    {
        const auto fakeMp3 = tmp.path() / "notes.mp3";
        {
            std::ofstream out(detail::toNativeLongPath(fakeMp3), std::ios::binary);
            out << "This is plain UTF-8 text pretending to be an MP3 file.\nLine 2.\n";
        }
        const auto res = decodeToWav({fakeMp3, tmp.path() / "out.wav", 48000, {}, {}});
        REQUIRE_FALSE(res.ok());
        REQUIRE(res.error.has_value());
        CHECK(res.error->code == DecodeErrorCode::UnsupportedFormat);
        CHECK(countFilesInDir(tmp.path()) == 1);
    }

    SECTION("MP4 video-only returns NoAudioStream")
    {
        const auto videoOnly = tmp.path() / "video_only.mp4";
        generateMp4VideoFile(videoOnly, 0.5, false);

        const auto res = decodeToWav({videoOnly, tmp.path() / "out.wav", 48000, {}, {}});
        REQUIRE_FALSE(res.ok());
        REQUIRE(res.error.has_value());
        CHECK(res.error->code == DecodeErrorCode::NoAudioStream);
        CHECK(countFilesInDir(tmp.path()) == 1);
    }

    SECTION("HLS m3u8 and FFmpeg concat playlists pointing to real local audio are rejected")
    {
        const auto realAudio = tmp.path() / "secret_audio.wav";
        writePcmWavFile(realAudio, 48000, 1, generateSine(48000, 1, 4800, 440.0, 0.5), false);

        const auto hlsPlaylist = tmp.path() / "evil.m3u8";
        {
            std::ofstream out(detail::toNativeLongPath(hlsPlaylist), std::ios::binary);
            out << "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:1\n#EXTINF:0.1,\n"
                << detail::pathToUtf8(realAudio) << "\n#EXT-X-ENDLIST\n";
        }
        const auto hlsRes = decodeToWav({hlsPlaylist, tmp.path() / "out_hls.wav", 48000, {}, {}});
        REQUIRE_FALSE(hlsRes.ok());
        REQUIRE(hlsRes.error.has_value());
        CHECK(hlsRes.error->code == DecodeErrorCode::UnsupportedFormat);

        const auto concatList = tmp.path() / "evil.txt";
        {
            std::ofstream out(detail::toNativeLongPath(concatList), std::ios::binary);
            out << "ffconcat version 1.0\nfile '" << detail::pathToUtf8(realAudio) << "'\n";
        }
        const auto concatRes = decodeToWav({concatList, tmp.path() / "out_concat.wav", 48000, {}, {}});
        REQUIRE_FALSE(concatRes.ok());
        REQUIRE(concatRes.error.has_value());
        CHECK(concatRes.error->code == DecodeErrorCode::UnsupportedFormat);

        // Neither output nor temporary file exists.
        CHECK(countFilesInDir(tmp.path()) == 3);
    }

    SECTION("Relative ffconcat playlist never opens the referenced file in the current directory")
    {
        const auto relTarget = tmp.path() / "relative_target.wav";
        writePcmWavFile(relTarget, 48000, 1, generateSine(48000, 1, 4800, 440.0, 0.5), false);

        const auto concatList = tmp.path() / "relative_list.txt";
        {
            std::ofstream out(detail::toNativeLongPath(concatList), std::ios::binary);
            out << "ffconcat version 1.0\nfile 'relative_target.wav'\n";
        }

        ScopedCurrentPath cwd(tmp.path());
        FileOpenProbe probe(relTarget);

        const auto res = decodeToWav({concatList, tmp.path() / "out_rel_concat.wav", 48000, {}, {}});
        REQUIRE_FALSE(res.ok());
        REQUIRE(res.error.has_value());
        CHECK(res.error->code == DecodeErrorCode::UnsupportedFormat);
        CHECK_FALSE(probe.wasOpened());
    }

    SECTION("Existing output file is never overwritten (early check and publish-race)")
    {
        const auto src = tmp.path() / "src.wav";
        writePcmWavFile(src, 48000, 1, generateSine(48000, 1, 4800, 440.0, 0.5), false);

        // Case 1: output already exists before decode starts.
        const auto existing = tmp.path() / "existing.wav";
        {
            std::ofstream out(detail::toNativeLongPath(existing), std::ios::binary);
            out << "DO_NOT_OVERWRITE_SENTINEL";
        }
        const auto earlyRes = decodeToWav({src, existing, 48000, {}, {}});
        REQUIRE_FALSE(earlyRes.ok());
        REQUIRE(earlyRes.error.has_value());
        CHECK(earlyRes.error->code == DecodeErrorCode::OutputAlreadyExists);
        CHECK(readTextFile(existing) == "DO_NOT_OVERWRITE_SENTINEL");
        CHECK(countFilesInDir(tmp.path()) == 2);

        // Case 2: output appears concurrently right before atomic publish.
        const auto raced = tmp.path() / "raced.wav";
        detail::DecodeHooks hooks;
        hooks.beforePublish = [&] {
            std::ofstream out(detail::toNativeLongPath(raced), std::ios::binary);
            out << "CONCURRENT_CREATOR_SENTINEL";
        };
        const auto raceRes = detail::decodeToWavWithHooks({src, raced, 48000, {}, {}}, hooks);
        REQUIRE_FALSE(raceRes.ok());
        REQUIRE(raceRes.error.has_value());
        CHECK(raceRes.error->code == DecodeErrorCode::OutputAlreadyExists);
        CHECK(readTextFile(raced) == "CONCURRENT_CREATOR_SENTINEL");
        // No stray temp files remain in tmp dir.
        CHECK(countFilesInDir(tmp.path()) == 3);
    }

    SECTION("Write failure (missing parent dir, simulated disk full, callback exception) leaves no stray files")
    {
        const auto src = tmp.path() / "src.wav";
        writePcmWavFile(src, 48000, 1, generateSine(48000, 1, 24000, 440.0, 0.5), false);

        // Missing output directory -> WriteFailed.
        const auto missingDirRes = decodeToWav({src, tmp.path() / "no_such_dir" / "out.wav", 48000, {}, {}});
        REQUIRE_FALSE(missingDirRes.ok());
        REQUIRE(missingDirRes.error.has_value());
        CHECK(missingDirRes.error->code == DecodeErrorCode::WriteFailed);

        // Simulated disk full after 4096 bytes -> WriteFailed, temp removed.
        detail::DecodeHooks diskFullHooks;
        diskFullHooks.failWriteAfterBytes = 4096;
        const auto diskFullRes =
            detail::decodeToWavWithHooks({src, tmp.path() / "full.wav", 48000, {}, {}}, diskFullHooks);
        REQUIRE_FALSE(diskFullRes.ok());
        REQUIRE(diskFullRes.error.has_value());
        CHECK(diskFullRes.error->code == DecodeErrorCode::WriteFailed);
        CHECK_FALSE(std::filesystem::exists(detail::toNativeLongPath(tmp.path() / "full.wav")));
        CHECK(countFilesInDir(tmp.path()) == 1);

        // Exception thrown from user progress callback -> stack unwinds cleanly, temp file removed.
        int progressCalls = 0;
        const auto throwingDst = tmp.path() / "throws.wav";
        CHECK_THROWS_AS(decodeToWav({src,
                                     throwingDst,
                                     48000,
                                     [&](double) {
                                         if (++progressCalls >= 2)
                                             throw std::runtime_error("user callback abort");
                                     },
                                     {}}),
                        std::runtime_error);
        CHECK_FALSE(std::filesystem::exists(detail::toNativeLongPath(throwingDst)));
        CHECK(countFilesInDir(tmp.path()) == 1);

        // Exception thrown specifically on each progress == 1.0 call must happen
        // BEFORE atomic publish so neither the final WAV nor any temp file remains.
        int totalFullProgressCalls = 0;
        {
            const auto baselineDst = tmp.path() / "baseline_progress_1.wav";
            const auto baseRes = decodeToWav({src,
                                              baselineDst,
                                              48000,
                                              [&](double p) {
                                                  if (p >= 1.0)
                                                      ++totalFullProgressCalls;
                                              },
                                              {}});
            REQUIRE(baseRes.ok());
            REQUIRE(totalFullProgressCalls >= 1);
            std::filesystem::remove(detail::toNativeLongPath(baselineDst));
        }
        for (int throwOnCall = 1; throwOnCall <= totalFullProgressCalls; ++throwOnCall)
        {
            int seenFullCalls = 0;
            const auto throwAtOneDst = tmp.path() / ("throws_at_1_" + std::to_string(throwOnCall) + ".wav");
            CHECK_THROWS_AS(decodeToWav({src,
                                         throwAtOneDst,
                                         48000,
                                         [&](double p) {
                                             if (p >= 1.0 && ++seenFullCalls == throwOnCall)
                                                 throw std::runtime_error("throw at progress 1.0");
                                         },
                                         {}}),
                            std::runtime_error);
            CHECK(seenFullCalls == throwOnCall);
            CHECK_FALSE(std::filesystem::exists(detail::toNativeLongPath(throwAtOneDst)));
            CHECK(countFilesInDir(tmp.path()) == 1);
        }

        // Exception thrown from isCancelled inside FFmpeg C callbacks (read/seek/interrupt)
        // must be captured inside the C callback, abort cleanly, and rethrow in C++ without
        // leaving stray files behind.
        int cancelPolls = 0;
        const auto cancelThrowDst = tmp.path() / "cancel_throws.wav";
        CHECK_THROWS_AS(decodeToWav({src,
                                     cancelThrowDst,
                                     48000,
                                     {},
                                     [&]() -> bool {
                                         if (++cancelPolls >= 3)
                                             throw std::runtime_error("isCancelled callback failure");
                                         return false;
                                     }}),
                        std::runtime_error);
        CHECK(cancelPolls >= 3);
        CHECK_FALSE(std::filesystem::exists(detail::toNativeLongPath(cancelThrowDst)));
        CHECK(countFilesInDir(tmp.path()) == 1);
    }

    SECTION("Malicious video with excessive audio start offset is rejected without writing gigabytes")
    {
        const auto crafted = tmp.path() / "excessive_offset.mp4";
        const auto dst = tmp.path() / "excessive_offset.wav";
        // Video is 1.0 s long, but audio claims to start at +120.0 s (beyond 60 s cap and video end).
        generateMp4VideoFile(crafted, 1.0, true, 48000, 1, 440.0, 120.0);

        const auto res = decodeToWav({crafted, dst, 48000, {}, {}});
        REQUIRE_FALSE(res.ok());
        REQUIRE(res.error.has_value());
        CHECK(res.error->code == DecodeErrorCode::CorruptedData);
        CHECK_FALSE(std::filesystem::exists(detail::toNativeLongPath(dst)));
        CHECK(countFilesInDir(tmp.path()) == 1);
    }

    SECTION("Hostile Matroska with an absurd multi-hour PTS gap is rejected without generating giant output")
    {
        const auto hostile = tmp.path() / "hostile_pts_gap.mkv";
        const auto dst = tmp.path() / "hostile_pts_gap.wav";
        // 0.2 s audio, then a 10000 s (~2.8 hour) PTS jump, then 0.2 s audio.
        generatePausedMkv(hostile, 48000, 1, 0.2, 10000.0, 0.2, 0.1);

        const auto res = decodeToWav({hostile, dst, 48000, {}, {}});
        REQUIRE_FALSE(res.ok());
        REQUIRE(res.error.has_value());
        CHECK(res.error->code == DecodeErrorCode::CorruptedData);
        CHECK_FALSE(std::filesystem::exists(detail::toNativeLongPath(dst)));
        CHECK(countFilesInDir(tmp.path()) == 1);
    }
}
