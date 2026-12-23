#include "MediaImporter.h"
#include "PlatformFile.h"
#include "TestFixtures.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <random>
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

#include <psapi.h>
#else
#include <sys/resource.h>
#endif

namespace
{
using namespace deejai::media;
using namespace deejai::media::test;

std::vector<std::uint8_t> readAllBytes(const std::filesystem::path &path)
{
    std::ifstream in(detail::toNativeLongPath(path), std::ios::binary);
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void writeAllBytes(const std::filesystem::path &path, const std::uint8_t *data, std::size_t size)
{
    std::ofstream out(detail::toNativeLongPath(path), std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char *>(data), static_cast<std::streamsize>(size));
}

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

std::uint64_t currentWorkingSetBytes()
{
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS pmc{};
    if (::GetProcessMemoryInfo(::GetCurrentProcess(), &pmc, sizeof(pmc)))
        return static_cast<std::uint64_t>(pmc.WorkingSetSize);
    return 0;
#else
    struct rusage ru
    {
    };
    if (::getrusage(RUSAGE_SELF, &ru) == 0)
        return static_cast<std::uint64_t>(ru.ru_maxrss) * 1024ULL;
    return 0;
#endif
}
} // namespace

TEST_CASE("Corrupted packet in the middle produces warning and silence-fills without shifting later audio",
          "[robustness]")
{
    ScopedTempDir tmp("corrupt_mid");

    SECTION("Corrupted FLAC frame in the middle preserves alignment of a click near the end")
    {
        // Build 1.5 s mono @ 48 kHz:
        //   - quiet tone throughout
        //   - sharp click at 1.25 s (sample 60000)
        constexpr int kSr = 48000;
        constexpr std::int64_t kFrames = 72000;
        constexpr std::int64_t kClickFrame = 60000;
        auto samples = generateSine(kSr, 1, kFrames, 220.0, 0.15);
        for (int k = -3; k <= 3; ++k)
        {
            const double w = 0.5 * (1.0 + std::cos(3.14159265358979323846 * static_cast<double>(k) / 4.0));
            samples[static_cast<std::size_t>(kClickFrame + k)] = static_cast<float>(0.95 * w);
        }

        const auto cleanFlac = tmp.path() / "clean.flac";
        encodeAudioWithFfmpeg(cleanFlac, "flac", kSr, 1, samples);

        auto bytes = readAllBytes(cleanFlac);
        REQUIRE(bytes.size() > 4096);

        // Corrupt a small slice near ~35% into the file (well after headers and well before the click at 83%).
        const std::size_t corruptOffset = (bytes.size() * 35) / 100;
        for (std::size_t i = 0; i < 64 && corruptOffset + i < bytes.size(); ++i)
            bytes[corruptOffset + i] ^= 0xFFU;

        const auto corruptFlac = tmp.path() / "corrupt_mid.flac";
        writeAllBytes(corruptFlac, bytes.data(), bytes.size());

        const auto dst = tmp.path() / "corrupt_mid.wav";
        const auto res = decodeToWav({corruptFlac, dst, kSr, {}, {}});
        REQUIRE(res.ok());
        REQUIRE(res.info.has_value());
        CHECK(res.info->warningCount > 0);
        CHECK_FALSE(res.info->warningSummary.empty());

        const auto wav = readWavWithJuce(dst);
        REQUIRE(wav.ok);
        // FLAC frame headers carry exact sample indices, so PTS-based silence fill
        // keeps the click after the damaged region sample-aligned (<= 8 samples, <0.17 ms).
        const std::int64_t peakPos = findPeakFrame(wav.interleaved, 1, 0, 48000, wav.numFrames - 48000);
        CHECK(std::abs(peakPos - kClickFrame) <= 8);
    }

    SECTION(
        "Corrupted 44.1 kHz FLAC resampled to 48 kHz recreates resampler cleanly, keeps click aligned and full tail")
    {
        // 1.5 s mono @ 44.1 kHz (66150 samples) -> 72000 samples @ 48 kHz.
        // Click at 1.25 s (sample 55125 @ 44.1 kHz -> sample 60000 @ 48 kHz),
        // plus a second click 30 samples before the end (sample 66120 @ 44.1 kHz ->
        // sample 71967 @ 48 kHz) to verify the final EOF resampler flush works
        // after a mid-stream drain (swr->flushed must not stay stuck at 1).
        constexpr int kSrcSr = 44100;
        constexpr int kDstSr = 48000;
        constexpr std::int64_t kSrcFrames = 66150;
        constexpr std::int64_t kExpectedDstFrames = 72000;
        constexpr std::int64_t kSrcClick1 = 55125; // 1.25 s -> 60000 @ 48 kHz
        constexpr std::int64_t kExpectedDstClick1 = 60000;
        constexpr std::int64_t kSrcTailClick = 66120; // 1.49932 s -> ~71967 @ 48 kHz
        constexpr std::int64_t kExpectedDstTailClick = 71967;

        auto samples = generateSine(kSrcSr, 1, kSrcFrames, 220.0, 0.15);
        for (std::int64_t center : {kSrcClick1, kSrcTailClick})
        {
            for (int k = -3; k <= 3; ++k)
            {
                const double w = 0.5 * (1.0 + std::cos(3.14159265358979323846 * static_cast<double>(k) / 4.0));
                samples[static_cast<std::size_t>(center + k)] = static_cast<float>(0.95 * w);
            }
        }

        const auto cleanFlac = tmp.path() / "clean_441.flac";
        encodeAudioWithFfmpeg(cleanFlac, "flac", kSrcSr, 1, samples);

        auto bytes = readAllBytes(cleanFlac);
        REQUIRE(bytes.size() > 64);
        // Walk FLAC metadata blocks (4-byte header: bit 7 = isLast, 24-bit BE length)
        // to find the exact byte offset where audio frames begin.
        std::size_t audioStart = 4;
        while (audioStart + 4 <= bytes.size())
        {
            const bool isLast = (bytes[audioStart] & 0x80U) != 0;
            const std::size_t blockLen = (static_cast<std::size_t>(bytes[audioStart + 1]) << 16U) |
                                         (static_cast<std::size_t>(bytes[audioStart + 2]) << 8U) |
                                         static_cast<std::size_t>(bytes[audioStart + 3]);
            audioStart += 4 + blockLen;
            if (isLast)
                break;
        }
        REQUIRE(audioStart < bytes.size());
        // Locate a middle FLAC frame header (0xFF 0xF8 sync past ~35% of audio
        // payload, after several valid frames have warmed up the 44.1->48 kHz
        // resampler, yet well before the click at 1.25 s) and corrupt it.
        std::size_t corruptOffset = audioStart + ((bytes.size() - audioStart) * 35) / 100;
        while (corruptOffset + 64 < bytes.size() &&
               !(bytes[corruptOffset] == 0xFFU && (bytes[corruptOffset + 1] & 0xFEU) == 0xF8U))
        {
            ++corruptOffset;
        }
        REQUIRE(corruptOffset + 64 < bytes.size());
        for (std::size_t i = 0; i < 64; ++i)
            bytes[corruptOffset + i] ^= 0xFFU;

        const auto corruptFlac = tmp.path() / "corrupt_441.flac";
        writeAllBytes(corruptFlac, bytes.data(), bytes.size());

        const auto dst = tmp.path() / "corrupt_441_to_48.wav";
        const auto res = decodeToWav({corruptFlac, dst, kDstSr, {}, {}});
        REQUIRE(res.ok());
        REQUIRE(res.info.has_value());
        CHECK(res.info->warningCount > 0);
        CHECK_FALSE(res.info->warningSummary.empty());

        const auto wav = readWavWithJuce(dst);
        REQUIRE(wav.ok);
        CHECK(wav.numFrames == res.info->durationSamples);

        // Total duration must include the full resampled tail (if SwrContext stayed
        // flushed=1 after mid-stream drain, the final ~16-32 samples at EOF are lost
        // and total duration falls short). Tolerance: <= 12 samples (0.25 ms) for
        // polyphase filter boundary rounding across two resampler segments.
        CHECK(std::abs(wav.numFrames - kExpectedDstFrames) <= 12);

        // Click 1 at 1.25 s must stay aligned within <= 8 samples (<0.17 ms) after
        // PTS-based silence fill + fresh resampler segment.
        const std::int64_t peak1 = findPeakFrame(wav.interleaved, 1, 0, 58000, 4000);
        CHECK(std::abs(peak1 - kExpectedDstClick1) <= 8);

        // Tail click 33 samples before EOF must be present and aligned (proves the
        // final resampler drain actually flushed the tail of the second segment).
        REQUIRE(wav.numFrames > 71900);
        const std::int64_t tailPeak = findPeakFrame(wav.interleaved, 1, 0, 71900, wav.numFrames - 71900);
        const double tailAmp = measurePeakAmplitude(wav.interleaved, 1, 0, 71900, wav.numFrames - 71900);
        CHECK(tailAmp > 0.5);
        CHECK(std::abs(tailPeak - kExpectedDstTailClick) <= 8);
    }

    SECTION("Corrupted bytes inside MP3 payload produce warning without crashing")
    {
        auto bytes = readAllBytes(testDataDir() / "sine_440hz_44100_stereo.mp3");
        REQUIRE(bytes.size() > 2048);

        // Locate an actual MPEG-1 Layer III frame sync (0xFF 0xFB) near the middle
        // and corrupt its 32-byte side info (bytes 4..35, keeping the 4-byte header
        // intact) so big_values/block_type validation triggers AVERROR_INVALIDDATA.
        std::size_t frameStart = bytes.size() / 2;
        while (frameStart + 64 < bytes.size() && !(bytes[frameStart] == 0xFFU && bytes[frameStart + 1] == 0xFBU))
        {
            ++frameStart;
        }
        REQUIRE(frameStart + 64 < bytes.size());
        for (std::size_t i = 4; i < 36; ++i)
            bytes[frameStart + i] = 0xFFU;

        const auto corruptMp3 = tmp.path() / "corrupt_mid.mp3";
        writeAllBytes(corruptMp3, bytes.data(), bytes.size());

        const auto dst = tmp.path() / "corrupt_mp3.wav";
        const auto res = decodeToWav({corruptMp3, dst, 48000, {}, {}});
        REQUIRE(res.ok());
        CHECK(res.info->warningCount > 0);
        CHECK_FALSE(res.info->warningSummary.empty());
        CHECK(res.info->durationSamples > 24000);
    }

    SECTION("Small malicious file with many large-duration corrupt packets stops at damage silence cap")
    {
        const auto crafted = tmp.path() / "silence_flood.mkv";
        const auto dst = tmp.path() / "silence_flood.wav";
        // Tiny file (~6 KiB) with 80 corrupt packets claiming 1.5 s each (120 s total).
        // Must stop well below the 120 s flood and mark the result truncated with warnings.
        generateCorruptSilenceFloodMkv(crafted, 48000, 1, 80, 1.5);
        REQUIRE(std::filesystem::file_size(detail::toNativeLongPath(crafted)) < 64ULL * 1024ULL);

        const auto res = decodeToWav({crafted, dst, 48000, {}, {}});
        REQUIRE(res.ok());
        REQUIRE(res.info.has_value());
        CHECK(res.info->truncated);
        CHECK(res.info->warningCount > 0);
        // Output must stay bounded by the damage-silence cap (<= 60 s absolute cap;
        // for a ~120 s declared MKV duration, 25% cap is ~30 s, far below 120 s).
        CHECK(res.info->durationSamples <= 35LL * 48000LL);
    }

    SECTION("Corrupted first packet preserves alignment of later click (audio-only and video+audio)")
    {
        // Audio-only: packet 0 [0.0, 0.1 s) is corrupted, valid audio [0.1, 1.0 s)
        // has a sharp click at 0.50 s (sample 24000 @ 48 kHz).
        const auto audioSrc = tmp.path() / "lead_corrupt_audio.mkv";
        const auto audioDst = tmp.path() / "lead_corrupt_audio.wav";
        generateLeadingCorruptMkv(audioSrc, 48000, 1, false, 0.0, 0.0, 0.1, 0.9, 0.50);

        const auto audioRes = decodeToWav({audioSrc, audioDst, 48000, {}, {}});
        REQUIRE(audioRes.ok());
        REQUIRE(audioRes.info.has_value());
        CHECK(audioRes.info->warningCount > 0);

        const auto audioWav = readWavWithJuce(audioDst);
        REQUIRE(audioWav.ok);
        // Tolerance: <= 48 samples (1 ms Matroska timebase precision); without leading
        // damage fill, the click shifts early by 4800 samples (100 ms).
        const std::int64_t audioPeak = findPeakFrame(audioWav.interleaved, 1, 0, 16000, audioWav.numFrames - 16000);
        CHECK(std::abs(audioPeak - 24000) <= 48);

        // Video + delayed audio: video starts at 0.0 s, audio starts at 0.25 s,
        // packet 0 [0.25, 0.35 s) is corrupted, valid audio [0.35, 1.25 s) has a
        // sharp click at 0.75 s (sample 36000 @ 48 kHz). Must align at 36000 without
        // shifting early OR double-counting the 0.10 s interval.
        const auto videoSrc = tmp.path() / "lead_corrupt_video.mkv";
        const auto videoDst = tmp.path() / "lead_corrupt_video.wav";
        generateLeadingCorruptMkv(videoSrc, 48000, 1, true, 1.5, 0.25, 0.1, 0.9, 0.75);

        const auto videoRes = decodeToWav({videoSrc, videoDst, 48000, {}, {}});
        REQUIRE(videoRes.ok());
        REQUIRE(videoRes.info.has_value());
        CHECK(videoRes.info->warningCount > 0);

        const auto videoWav = readWavWithJuce(videoDst);
        REQUIRE(videoWav.ok);
        const std::int64_t videoPeak = findPeakFrame(videoWav.interleaved, 1, 0, 24000, videoWav.numFrames - 24000);
        CHECK(std::abs(videoPeak - 36000) <= 48);
    }

    SECTION("Recognized header with completely unusable payload returns CorruptedData")
    {
        std::vector<std::uint8_t> brokenFlac(2048, 0xCC);
        brokenFlac[0] = 'f';
        brokenFlac[1] = 'L';
        brokenFlac[2] = 'a';
        brokenFlac[3] = 'C';
        const auto src = tmp.path() / "broken.flac";
        writeAllBytes(src, brokenFlac.data(), brokenFlac.size());

        const auto res = decodeToWav({src, tmp.path() / "broken.wav", 48000, {}, {}});
        REQUIRE_FALSE(res.ok());
        REQUIRE(res.error.has_value());
        CHECK(res.error->code == DecodeErrorCode::CorruptedData);
        CHECK_FALSE(std::filesystem::exists(detail::toNativeLongPath(tmp.path() / "broken.wav")));
    }
}

TEST_CASE("Truncated files that play up to a point are imported with a truncation warning", "[robustness]")
{
    ScopedTempDir tmp("truncated");

    SECTION("Truncated WAV (cut at 50%) imports first half with warning")
    {
        const auto fullWav = tmp.path() / "full.wav";
        writePcmWavFile(fullWav, 48000, 1, generateSine(48000, 1, 48000, 440.0, 0.5), false);
        auto bytes = readAllBytes(fullWav);

        const auto truncWav = tmp.path() / "trunc.wav";
        writeAllBytes(truncWav, bytes.data(), bytes.size() / 2);

        const auto dst = tmp.path() / "trunc_out.wav";
        const auto res = decodeToWav({truncWav, dst, 48000, {}, {}});
        REQUIRE(res.ok());
        CHECK(res.info->truncated);
        CHECK(res.info->warningCount > 0);
        CHECK(res.info->durationSamples > 18000);
        CHECK(res.info->durationSamples < 30000);
    }

    SECTION("Truncated FLAC (cut at 50%) imports first half with warning")
    {
        // Use 2.0 s so that 50% of bytes (after FLAC's 8 KiB metadata padding block)
        // contains substantial real audio without relying on trailing silence padding.
        const auto fullFlac = tmp.path() / "full.flac";
        encodeAudioWithFfmpeg(fullFlac, "flac", 48000, 2, generateSine(48000, 2, 96000, 440.0, 0.5));
        auto bytes = readAllBytes(fullFlac);

        const auto truncFlac = tmp.path() / "trunc.flac";
        writeAllBytes(truncFlac, bytes.data(), bytes.size() / 2);

        const auto dst = tmp.path() / "trunc_flac_out.wav";
        const auto res = decodeToWav({truncFlac, dst, 48000, {}, {}});
        REQUIRE(res.ok());
        CHECK(res.info->truncated);
        CHECK(res.info->warningCount > 0);
        CHECK(res.info->durationSamples > 20000);
        CHECK(res.info->durationSamples < 70000);
    }

    SECTION("Truncated MP3 (cut mid-frame near 50%) imports readable prefix with warning")
    {
        auto bytes = readAllBytes(testDataDir() / "sine_440hz_44100_stereo.mp3");
        REQUIRE(bytes.size() > 4096);

        const auto truncMp3 = tmp.path() / "trunc.mp3";
        writeAllBytes(truncMp3, bytes.data(), (bytes.size() / 2) + 17);

        const auto dst = tmp.path() / "trunc_mp3_out.wav";
        const auto res = decodeToWav({truncMp3, dst, 48000, {}, {}});
        REQUIRE(res.ok());
        CHECK(res.info->truncated);
        CHECK(res.info->warningCount > 0);
        CHECK(res.info->durationSamples > 12000);
        CHECK(res.info->durationSamples < 36000);
    }
}

TEST_CASE("Cancellation responds in under 100 ms and multi-minute streaming uses bounded memory", "[robustness]")
{
    ScopedTempDir tmp("long_stream");

    // Generate a 4-minute stereo 48 kHz FLAC (~11.52M frames -> ~92 MB float32 WAV output).
    const auto longFlac = tmp.path() / "four_minutes.flac";
    generateLongFlacFile(longFlac, 48000, 2, 240.0, 220.0);

    SECTION("Cancellation aborts in under 100 ms and leaves no temp or output files")
    {
        const auto outDir = tmp.path() / "cancel_out";
        std::filesystem::create_directories(detail::toNativeLongPath(outDir));
        const auto dst = outDir / "cancelled.wav";

        std::atomic<bool> cancelFlag{false};
        std::chrono::steady_clock::time_point cancelRequestedAt;
        bool requested = false;

        const auto res = decodeToWav({longFlac, dst, 48000,
                                      [&](double p) {
                                          if (!requested && p >= 0.05)
                                          {
                                              requested = true;
                                              cancelRequestedAt = std::chrono::steady_clock::now();
                                              cancelFlag.store(true, std::memory_order_release);
                                          }
                                      },
                                      [&] { return cancelFlag.load(std::memory_order_acquire); }});

        const auto cancelReturnedAt = std::chrono::steady_clock::now();
        REQUIRE(requested);
        REQUIRE(res.cancelled());
        const auto elapsedMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(cancelReturnedAt - cancelRequestedAt).count();
        CHECK(elapsedMs < 100);
        CHECK(countFilesInDir(outDir) == 0);
    }

    SECTION("Full 4-minute stereo decode streams with bounded memory and exact duration")
    {
        const auto dst = tmp.path() / "four_minutes.wav";
        const std::uint64_t memBefore = currentWorkingSetBytes();

        const auto res = decodeToWav({longFlac, dst, 48000, {}, {}});
        const std::uint64_t memAfter = currentWorkingSetBytes();

        REQUIRE(res.ok());
        CHECK(res.info->durationSamples == 240LL * 48000LL);
        CHECK(res.info->channels == 2);
        CHECK(res.info->sampleRate == 48000);
        CHECK(res.info->warningCount == 0);

        // Output WAV is ~92 MiB; streaming must not buffer the full audio in RAM.
        // Allow up to 48 MiB working-set growth (well below the 92 MiB uncompressed output).
        if (memBefore > 0 && memAfter > memBefore)
            CHECK((memAfter - memBefore) < (48ULL * 1024ULL * 1024ULL));
    }
}

TEST_CASE("Fixed-seed fuzzing with random bytes and random cuts never crashes, hangs, or leaks temp files",
          "[robustness]")
{
    ScopedTempDir tmp("fuzz");
    const auto outDir = tmp.path() / "out";
    std::filesystem::create_directories(detail::toNativeLongPath(outDir));

    // Seed valid samples of each major format to mutate and truncate.
    const auto seedWav = tmp.path() / "seed.wav";
    const auto seedFlac = tmp.path() / "seed.flac";
    const auto seedMp4 = tmp.path() / "seed.mp4";
    writePcmWavFile(seedWav, 44100, 1, generateSine(44100, 1, 4410, 440.0, 0.5), false);
    encodeAudioWithFfmpeg(seedFlac, "flac", 44100, 1, generateSine(44100, 1, 4410, 440.0, 0.5));
    encodeAudioWithFfmpeg(seedMp4, "aac", 44100, 1, generateSine(44100, 1, 4410, 440.0, 0.5));

    const std::vector<std::vector<std::uint8_t>> seeds = {
        readAllBytes(seedWav),
        readAllBytes(seedFlac),
        readAllBytes(seedMp4),
        readAllBytes(testDataDir() / "click_44100_mono.mp3"),
    };

    std::mt19937_64 rng(0xDEEA1F14ULL);
    std::uniform_int_distribution<int> byteDist(0, 255);

    // 1. Pure random byte blobs of varying sizes.
    const std::vector<std::size_t> randomSizes = {1, 2, 4, 15, 64, 256, 1024, 8192, 32768};
    for (std::size_t i = 0; i < randomSizes.size(); ++i)
    {
        std::vector<std::uint8_t> blob(randomSizes[i]);
        for (auto &b : blob)
            b = static_cast<std::uint8_t>(byteDist(rng));

        const auto inPath = tmp.path() / ("rand_" + std::to_string(i) + ".bin");
        const auto outPath = outDir / ("rand_" + std::to_string(i) + ".wav");
        writeAllBytes(inPath, blob.data(), blob.size());

        const auto res = decodeToWav({inPath, outPath, 48000, {}, {}});
        if (res.ok())
            std::filesystem::remove(detail::toNativeLongPath(outPath));
        CHECK(countFilesInDir(outDir) == 0);
    }

    // 2. Truncations and random byte mutations across all 4 format seeds.
    for (std::size_t s = 0; s < seeds.size(); ++s)
    {
        const auto &base = seeds[s];
        REQUIRE_FALSE(base.empty());

        for (int trial = 0; trial < 12; ++trial)
        {
            std::vector<std::uint8_t> mutated = base;
            if (trial < 6)
            {
                // Cut at varied positions from tiny header prefixes to near-EOF.
                const std::size_t cut =
                    std::min<std::size_t>(base.size() - 1, (base.size() * static_cast<std::size_t>(trial + 1)) / 7);
                mutated.resize(std::max<std::size_t>(1, cut));
            }
            else
            {
                // Flip 1..32 random byte positions.
                const int flips = 1 + (trial - 6) * 5;
                std::uniform_int_distribution<std::size_t> posDist(0, mutated.size() - 1);
                for (int f = 0; f < flips; ++f)
                    mutated[posDist(rng)] ^= static_cast<std::uint8_t>(1 + (byteDist(rng) & 0xFE));
            }

            const auto inPath = tmp.path() / ("mut_" + std::to_string(s) + "_" + std::to_string(trial) + ".dat");
            const auto outPath = outDir / ("mut_" + std::to_string(s) + "_" + std::to_string(trial) + ".wav");
            writeAllBytes(inPath, mutated.data(), mutated.size());

            const auto res = decodeToWav({inPath, outPath, 48000, {}, {}});
            if (res.ok())
            {
                REQUIRE(res.info.has_value());
                CHECK(res.info->durationSamples > 0);
                std::filesystem::remove(detail::toNativeLongPath(outPath));
            }
            else
            {
                CHECK_FALSE(std::filesystem::exists(detail::toNativeLongPath(outPath)));
            }
            // No temp file may ever remain behind in outDir.
            CHECK(countFilesInDir(outDir) == 0);
        }
    }
}

TEST_CASE("Container PTS jitter and slow clock drift do not insert spurious silence", "[robustness]")
{
    ScopedTempDir tmp("pts_jitter");

    SECTION("Alternating 8 ms, alternating 15 ms, and pseudorandom 20 ms jitter over ~60 s stay aligned")
    {
        constexpr int kRate = 48000;
        constexpr double kSeg1Sec = 29.952;
        constexpr double kSeg2Sec = 29.952;
        constexpr double kClickInSeg2Sec = 29.0;
        constexpr std::int64_t kExpectedDuration = 2875392; // 59.904 s @ 48 kHz
        constexpr std::int64_t kExpectedClick = 2829696;    // 58.952 s @ 48 kHz
        // Tolerance: <= 20 ms (960 samples @ 48 kHz) as specified; also verify
        // zero inserted silence runs (>= 5 ms = 240 samples) in the continuous sine.
        constexpr std::int64_t kMaxDriftSamples = 960;

        struct JitterCase
        {
            const char *name;
            PtsPerturbationMode mode;
            double paramMs;
        };
        const JitterCase cases[] = {
            {"alt_8ms", PtsPerturbationMode::AlternatingDelayMs, 8.0},
            {"alt_15ms", PtsPerturbationMode::AlternatingDelayMs, 15.0},
            {"prng_20ms", PtsPerturbationMode::PseudoRandomJitterMs, 20.0},
        };

        for (const auto &tc : cases)
        {
            DYNAMIC_SECTION(tc.name)
            {
                const auto src = tmp.path() / (std::string(tc.name) + ".mkv");
                const auto dst = tmp.path() / (std::string(tc.name) + ".wav");
                generatePerturbedMkv(src, kRate, 1, kSeg1Sec, 0.0, kSeg2Sec, kClickInSeg2Sec, tc.mode, tc.paramMs,
                                     0x20260419U);

                const auto res = decodeToWav({src, dst, kRate, {}, {}});
                REQUIRE(res.ok());
                REQUIRE(res.info.has_value());
                CHECK(res.info->warningCount == 0);
                CHECK_FALSE(res.info->truncated);
                CHECK(std::abs(res.info->durationSamples - kExpectedDuration) <= kMaxDriftSamples);

                const auto wav = readWavWithJuce(dst);
                REQUIRE(wav.ok);
                CHECK(wav.numFrames == res.info->durationSamples);
                const std::int64_t searchStart = kRate * 40;
                const std::int64_t peak =
                    findPeakFrame(wav.interleaved, 1, 0, searchStart, wav.numFrames - searchStart);
                CHECK(std::abs(peak - kExpectedClick) <= kMaxDriftSamples);
                CHECK_FALSE(hasSilentGap(wav.interleaved, 1, 0, wav.numFrames, 240));
            }
        }
    }

    SECTION("Legitimate 5 s pause combined with 8 ms alternating jitter keeps post-pause click within 20 ms")
    {
        constexpr int kRate = 48000;
        constexpr std::int64_t kExpectedDuration = 336000; // 7.0 s @ 48 kHz
        constexpr std::int64_t kExpectedClick = 312000;    // 6.5 s @ 48 kHz
        constexpr std::int64_t kMaxErrorSamples = 960;     // 20 ms @ 48 kHz

        const auto src = tmp.path() / "pause_5s_jitter_8ms.mkv";
        const auto dst = tmp.path() / "pause_5s_jitter_8ms.wav";
        generatePerturbedMkv(src, kRate, 1, 1.0, 5.0, 1.0, 0.50, PtsPerturbationMode::AlternatingDelayMs, 8.0);

        const auto res = decodeToWav({src, dst, kRate, {}, {}});
        REQUIRE(res.ok());
        REQUIRE(res.info.has_value());
        CHECK(res.info->warningCount == 0);
        CHECK_FALSE(res.info->truncated);
        CHECK(std::abs(res.info->durationSamples - kExpectedDuration) <= kMaxErrorSamples);

        const auto wav = readWavWithJuce(dst);
        REQUIRE(wav.ok);
        const std::int64_t peak = findPeakFrame(wav.interleaved, 1, 0, 280000, wav.numFrames - 280000);
        CHECK(std::abs(peak - kExpectedClick) <= kMaxErrorSamples);
        // Pause region [1.2 s, 5.8 s) is silent, while both active audio segments stay continuous.
        CHECK(measurePeakAmplitude(wav.interleaved, 1, 0, 57600, 220800) < 1e-5);
        CHECK_FALSE(hasSilentGap(wav.interleaved, 1, 0, 44000, 240));
        CHECK_FALSE(hasSilentGap(wav.interleaved, 1, 294000, 38000, 240));
    }

    SECTION("Slow +0.02% clock drift over 10 minutes inserts no silence")
    {
        // 8 kHz mono keeps 10 minutes (600 s = 4,800,000 samples) fast while
        // accumulating +120 ms of total PTS drift (> 2x the 50 ms anchor cap).
        constexpr int kRate = 8000;
        constexpr double kDurationSec = 600.0;
        constexpr double kClickSec = 595.0;
        constexpr std::int64_t kExpectedDuration = 4800000;
        constexpr std::int64_t kExpectedClick = 4760000;

        const auto src = tmp.path() / "slow_drift_10min.mkv";
        const auto dst = tmp.path() / "slow_drift_10min.wav";
        generatePerturbedMkv(src, kRate, 1, kDurationSec, 0.0, 0.0, kClickSec, PtsPerturbationMode::LinearDriftFraction,
                             0.0002);

        const auto res = decodeToWav({src, dst, kRate, {}, {}});
        REQUIRE(res.ok());
        REQUIRE(res.info.has_value());
        CHECK(res.info->warningCount == 0);
        CHECK_FALSE(res.info->truncated);
        CHECK(res.info->durationSamples == kExpectedDuration);

        const auto wav = readWavWithJuce(dst);
        REQUIRE(wav.ok);
        const std::int64_t peak = findPeakFrame(wav.interleaved, 1, 0, 4700000, wav.numFrames - 4700000);
        CHECK(std::abs(peak - kExpectedClick) <= 16);
        // No >= 5 ms (40 samples @ 8 kHz) silent hole anywhere in the 10-minute sine wave.
        CHECK_FALSE(hasSilentGap(wav.interleaved, 1, 0, wav.numFrames, 40));
    }
}

TEST_CASE("Corrupted packet adjacent to a container pause splits damage and pause budgets", "[robustness]")
{
    ScopedTempDir tmp("pause_plus_damage");

    SECTION("4.992 s audio + 5 s pause + 4.992 s audio with corrupted first packet of seg2 preserves full audio")
    {
        constexpr int kRate = 48000;
        constexpr double kSegSec = 4.992;                  // 239,616 samples (exact multiple of 4608)
        constexpr double kPauseSec = 5.0;                  // 240,000 samples (> 25% damage budget of ~3.75 s)
        constexpr double kClickInSeg2 = 2.5;               // 12.492 s = 599,616 samples
        constexpr std::int64_t kExpectedDuration = 719232; // 14.984 s @ 48 kHz
        constexpr std::int64_t kExpectedClick = 599616;    // 12.492 s @ 48 kHz
        constexpr std::int64_t kMaxErrorSamples = 960;     // 20 ms @ 48 kHz

        const auto src = tmp.path() / "pause_5s_corrupt_seg2_first.mkv";
        const auto dst = tmp.path() / "pause_5s_corrupt_seg2_first.wav";
        generatePerturbedMkv(src, kRate, 1, kSegSec, kPauseSec, kSegSec, kClickInSeg2, PtsPerturbationMode::None, 0.0,
                             0xDEED1234U, true);

        const auto res = decodeToWav({src, dst, kRate, {}, {}});
        REQUIRE(res.ok());
        REQUIRE(res.info.has_value());
        CHECK(res.info->warningCount >= 1);
        CHECK_FALSE(res.info->truncated);
        CHECK(std::abs(res.info->durationSamples - kExpectedDuration) <= kMaxErrorSamples);

        const auto wav = readWavWithJuce(dst);
        REQUIRE(wav.ok);
        CHECK(wav.numFrames == res.info->durationSamples);
        const std::int64_t searchStart = 480000; // 10.0 s (start of seg2)
        const std::int64_t peak = findPeakFrame(wav.interleaved, 1, 0, searchStart, wav.numFrames - searchStart);
        CHECK(std::abs(peak - kExpectedClick) <= kMaxErrorSamples);
    }

    SECTION("Absurd PTS jump after damage truncates with warning and preserves audio already decoded")
    {
        constexpr int kRate = 48000;
        constexpr double kSeg1Sec = 1.0;         // 48,000 samples
        constexpr double kAbsurdPause = 10000.0; // exceeds 600 s pause cap
        constexpr std::int64_t kExpectedSeg1 = 48000;

        const auto src = tmp.path() / "absurd_pts_after_damage.mkv";
        const auto dst = tmp.path() / "absurd_pts_after_damage.wav";
        generatePerturbedMkv(src, kRate, 1, kSeg1Sec, kAbsurdPause, 1.0, 0.5, PtsPerturbationMode::None, 0.0,
                             0xDEED1234U, true);

        const auto res = decodeToWav({src, dst, kRate, {}, {}});
        REQUIRE(res.ok());
        REQUIRE(res.info.has_value());
        CHECK(res.info->truncated);
        CHECK(res.info->warningCount >= 1);
        CHECK(std::abs(res.info->durationSamples - kExpectedSeg1) <= 96);

        const auto wav = readWavWithJuce(dst);
        REQUIRE(wav.ok);
        CHECK(wav.numFrames == res.info->durationSamples);
    }
}

namespace
{
struct ImportedRecording
{
    DecodeResult result;
    ReadWavResult wav;
    int progressCalls = 0;

    std::int64_t clickFrame() const
    {
        return findPeakFrame(wav.interleaved, 1, 0, 0, wav.numFrames);
    }
};

// The first frame where the import differs from the expected audio, or -1. Comparing the vectors directly
// would print every sample when a test fails.
std::int64_t firstDifference(const ImportedRecording &imported, const std::vector<float> &expected)
{
    const auto &actual = imported.wav.interleaved;
    const auto [a, e] = std::mismatch(actual.begin(), actual.end(), expected.begin(), expected.end());
    return a == actual.end() && e == expected.end() ? -1 : a - actual.begin();
}

ImportedRecording importRecording(const MkvRecording &recording, const ScopedTempDir &tmp)
{
    const auto src = tmp.path() / "recording.mkv";
    const auto dst = tmp.path() / "recording.wav";
    generateRecordingMkv(src, recording);
    ImportedRecording imported;
    imported.result = decodeToWav({src, dst, recording.sampleRate, [&](double) { ++imported.progressCalls; }, {}});
    INFO((imported.result.error ? imported.result.error->message : std::string()));
    REQUIRE(imported.result.ok());
    imported.wav = readWavWithJuce(dst);
    REQUIRE(imported.wav.ok);
    CHECK(imported.wav.numFrames == imported.result.info->durationSamples);
    return imported;
}

// Clock drift plus a random delay of 0..maxDelayMs, repeatable on every platform.
std::function<double(std::int64_t, double)> driftWithDelay(double driftFraction, unsigned maxDelayMs)
{
    return [=, rng = std::mt19937(80U)](std::int64_t, double sec) mutable {
        return sec * driftFraction * 1000.0 + static_cast<double>(rng() % (maxDelayMs + 1U));
    };
}

// 20 ms at 8 kHz, the same tolerance as the oscillation tests above.
constexpr std::int64_t kInPlace = 160;
} // namespace

TEST_CASE("A clock that drifts and oscillates at once opens no holes", "[robustness]")
{
    struct Clock
    {
        double driftFraction;
        unsigned maxDelayMs;
    };
    const auto clock = GENERATE(Clock{0.0002, 16}, Clock{0.0002, 40}, Clock{0.001, 40});
    CAPTURE(clock.driftFraction, clock.maxDelayMs);

    ScopedTempDir tmp("drift_and_delay");
    MkvRecording recording;
    recording.segments = {{0.0, 600.0}};
    recording.clickSec = 595.0;
    recording.timestampErrorMs = driftWithDelay(clock.driftFraction, clock.maxDelayMs);

    const auto imported = importRecording(recording, tmp);
    CHECK(imported.result.info->warningCount == 0);
    CHECK(imported.result.info->durationSamples == 4800000);
    CHECK(imported.clickFrame() == 4760000);
    CHECK_FALSE(hasSilentGap(imported.wav.interleaved, 1, 0, imported.wav.numFrames, 40));
}

TEST_CASE("Timestamps that stay late for seconds and come back open no holes", "[robustness]")
{
    // Nothing is missing. A step up looks like a lost packet, and only the step back tells them apart.
    const double lateMs = GENERATE(10.0, 20.0);
    const double periodSec = GENERATE(5.0, 20.0);
    CAPTURE(lateMs, periodSec);

    ScopedTempDir tmp("timestamp_plateaus");
    MkvRecording recording;
    recording.segments = {{0.0, 600.0}};
    recording.clickSec = 595.0;
    recording.timestampErrorMs = [=](std::int64_t, double sec) {
        return static_cast<std::int64_t>(sec / periodSec) % 2 == 1 ? lateMs : 0.0;
    };

    const auto imported = importRecording(recording, tmp);
    CHECK(imported.result.info->warningCount == 0);
    CHECK(imported.result.info->durationSamples == 4800000);
    CHECK(firstDifference(imported, recordedAudio(recording)) == -1);
}

TEST_CASE("One packet with an early timestamp does not delay the rest", "[robustness]")
{
    ScopedTempDir tmp("isolated_jump");
    MkvRecording recording;
    recording.segments = {{0.0, 9.96}};
    recording.clickSec = 9.0;

    SECTION("In the middle of the audio")
    {
        const double jumpMs = GENERATE(80.0, 3000.0);
        CAPTURE(jumpMs);
        recording.timestampErrorMs = [=](std::int64_t packet, double) { return packet == 10 ? jumpMs : 0.0; };

        const auto imported = importRecording(recording, tmp);
        CHECK(imported.result.info->warningCount == 0);
        CHECK(firstDifference(imported, recordedAudio(recording)) == -1);
    }

    SECTION("Right after a pause, ahead or behind")
    {
        struct WrongPacket
        {
            std::int64_t index;
            double errorMs;
        };
        const auto wrong = GENERATE(WrongPacket{50, 80.0}, WrongPacket{52, 3000.0}, WrongPacket{52, -3000.0});
        CAPTURE(wrong.index, wrong.errorMs);
        recording.segments = {{0.0, 3.0}, {8.0, 3.0}};
        recording.timestampErrorMs = [=](std::int64_t packet, double) {
            return packet == wrong.index ? wrong.errorMs : 0.0;
        };

        const auto imported = importRecording(recording, tmp);
        CHECK(imported.result.info->warningCount == 0);
        CHECK(firstDifference(imported, recordedAudio(recording)) == -1);
    }

    SECTION("At the start of a video whose audio begins 0.24 s late")
    {
        recording.segments = {{0.24, 9.72}};
        recording.withVideo = true;
        recording.timestampErrorMs = [](std::int64_t packet, double) { return packet == 0 ? 80.0 : 0.0; };

        const auto imported = importRecording(recording, tmp);
        CHECK(imported.result.info->warningCount == 0);
        CHECK(firstDifference(imported, recordedAudio(recording)) == -1);
    }
}

TEST_CASE("Real pauses and lost packets still become silence", "[robustness]")
{
    ScopedTempDir tmp("real_pauses");
    MkvRecording recording;

    SECTION("A healthy file with pauses is reproduced sample by sample")
    {
        // One packet alone between two pauses, and one alone at the end, have few neighbors to confirm them.
        recording.segments = {{0.0, 3.0}, {8.0, 0.06}, {9.0, 3.0}, {12.06, 3.0}, {20.0, 0.06}};
        recording.clickSec = 14.0;

        const auto imported = importRecording(recording, tmp);
        CHECK(imported.result.info->warningCount == 0);
        CHECK(firstDifference(imported, recordedAudio(recording)) == -1);
    }

    SECTION("A corrupted packet among the ones that confirm a pause becomes silence in its own place")
    {
        const std::int64_t corrupt = GENERATE(50, 51, 53);
        CAPTURE(corrupt);
        recording.segments = {{0.0, 3.0}, {8.0, 3.0}};
        recording.clickSec = 9.0;
        recording.isCorrupt = [=](std::int64_t packet) { return packet == corrupt; };

        const auto imported = importRecording(recording, tmp);
        CHECK(imported.result.info->warningCount == 1);
        CHECK_FALSE(imported.result.info->truncated);
        auto expected = recordedAudio(recording);
        const auto silent = expected.begin() + 64000 + (corrupt - 50) * 480;
        std::fill(silent, silent + 480, 0.0F);
        CHECK(firstDifference(imported, expected) == -1);
    }

    SECTION("A change to stereo among the packets that confirm a pause keeps every sample")
    {
        recording.segments = {{0.0, 3.0}, {8.0, 3.0}};
        recording.clickSec = 9.0;
        recording.stereoFromPacket = 52;

        const auto imported = importRecording(recording, tmp);
        CHECK(imported.result.info->warningCount == 0);
        const auto expected = recordedAudio(recording);
        // Joining the two channels again rounds the last bits.
        CHECK(std::equal(imported.wav.interleaved.begin(), imported.wav.interleaved.end(), expected.begin(),
                         expected.end(), [](float a, float b) { return std::abs(a - b) < 1e-5F; }));
    }

    SECTION("Cancelling while packets wait to confirm a pause leaves nothing behind")
    {
        recording.segments = {{0.0, 3.0}, {8.0, 3.0}};
        recording.clickSec = 9.0;
        const auto src = tmp.path() / "cancelled.mkv";
        generateRecordingMkv(src, recording);

        // The progress stops just before the pause, at 3 s of 11 s, with the next packets already read.
        bool cancel = false;
        const auto result =
            decodeToWav({src, tmp.path() / "cancelled.wav", recording.sampleRate,
                         [&](double progress) { cancel = cancel || progress > 0.25; }, [&] { return cancel; }});
        CHECK(result.cancelled());
        CHECK(countFilesInDir(tmp.path()) == 1);
    }

    SECTION("A pause after minutes of drift keeps its own length")
    {
        // The 60 ms of drift gathered before the pause must not be added to it, or taken from it when the
        // clock runs slow: the beat would come late or early.
        const double driftFraction = GENERATE(0.0002, -0.0002);
        CAPTURE(driftFraction);
        recording.segments = {{0.0, 300.0}, {305.0, 60.0}};
        recording.clickSec = 306.0;
        recording.timestampErrorMs = driftWithDelay(driftFraction, 16);

        const auto imported = importRecording(recording, tmp);
        CHECK(imported.result.info->warningCount == 0);
        CHECK(std::abs(imported.clickFrame() - 2448000) <= kInPlace);
        CHECK_FALSE(hasSilentGap(imported.wav.interleaved, 1, 0, 2400000, 40));
        CHECK(measurePeakAmplitude(imported.wav.interleaved, 1, 0, 2400000 + kInPlace, 40000 - 2 * kInPlace) == 0.0);
    }

    SECTION("Many pauses with oscillating timestamps do not add up their errors")
    {
        for (int i = 0; i < 100; ++i)
            recording.segments.push_back({i * 3.0, 1.5});
        recording.clickSec = 298.0;
        recording.timestampErrorMs = driftWithDelay(0.0, 16);

        const auto imported = importRecording(recording, tmp);
        CHECK(imported.result.info->warningCount == 0);
        CHECK(std::abs(imported.clickFrame() - 2384000) <= kInPlace);
    }

    SECTION("Packets lost one by one do not pull the audio ahead")
    {
        // 20 ms packets, each loss below the 50 ms limit. A rule that takes every slow change for clock drift
        // ends 0.8 s early in the first case and 6 s early in the second.
        struct Loss
        {
            std::int64_t everyPackets;
            unsigned maxDelayMs;
            std::int64_t allowedFrames; // 50 ms is what the rule leaves uncorrected; oscillation hides a little more.
        };
        const auto loss = GENERATE(Loss{750, 0, 400}, Loss{100, 16, 800});
        CAPTURE(loss.everyPackets, loss.maxDelayMs);
        recording.samplesPerPacket = 160;
        recording.segments = {{0.0, 600.0}};
        recording.clickSec = 599.0;
        recording.timestampErrorMs = driftWithDelay(0.0, loss.maxDelayMs);
        recording.isLost = [=](std::int64_t packet) { return packet % loss.everyPackets == loss.everyPackets - 1; };

        const auto imported = importRecording(recording, tmp);
        CHECK(std::abs(imported.clickFrame() - 4792000) <= loss.allowedFrames);
    }

    SECTION("Packets lost after minutes of drift do not bring the drift back as silence")
    {
        // 0.6 s of drift, then 20 ms lost every 2 s in the last 10 s.
        recording.samplesPerPacket = 160;
        recording.segments = {{0.0, 600.0}};
        recording.clickSec = 599.0;
        recording.timestampErrorMs = driftWithDelay(0.001, 0);
        recording.isLost = [](std::int64_t packet) { return packet >= 29500 && packet % 100 == 99; };

        const auto imported = importRecording(recording, tmp);
        CHECK(std::abs(imported.clickFrame() - 4792000) <= 400);
    }
}

TEST_CASE("A long pause in a file without a declared duration does not refuse the import", "[robustness]")
{
    ScopedTempDir tmp("unknown_duration_pause");
    MkvRecording recording;
    recording.omitDuration = true;
    recording.clickSec = 2.0;

    SECTION("90 s: the whole recording is imported, like in a file that declares its duration")
    {
        recording.segments = {{0.0, 3.0}, {93.0, 3.0}};
        recording.clickSec = 95.0;

        const auto imported = importRecording(recording, tmp);
        CHECK(imported.progressCalls == 0);
        CHECK(imported.result.info->warningCount == 0);
        CHECK(firstDifference(imported, recordedAudio(recording)) == -1);
    }

    SECTION("Over 600 s: the audio before the pause is imported, with a warning")
    {
        recording.segments = {{0.0, 3.0}, {703.0, 3.0}};

        const auto imported = importRecording(recording, tmp);
        CHECK(imported.progressCalls == 0);
        CHECK(imported.result.info->truncated);
        CHECK(imported.result.info->warningCount > 0);
        CHECK(imported.result.info->warningSummary.find("pause") != std::string::npos);

        auto expected = recordedAudio(recording);
        expected.resize(24000);
        CHECK(firstDifference(imported, expected) == -1);
    }
}
