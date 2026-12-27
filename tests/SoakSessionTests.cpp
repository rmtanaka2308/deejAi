// Simulated long-run (soak) tests for the Sala (RNF-01, RNF-13, #32).
// Exercises room::Room + PlaybackSession + CommandBus + JobManager + TestDevice faster than real time.
#include "ImportJob.h"
#include "PlatformFile.h"
#include "PlaybackSession.h"
#include "ProjectAnalyses.h"
#include "Room.h"
#include "TestDevice.h"
#include "TestMusic.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <juce_audio_formats/juce_audio_formats.h>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace
{
using namespace deejai;

constexpr int kSampleRate = 48000;
constexpr int kBlockSize = 256;
constexpr int kWriteChunkFrames = 16384;
// Call Room::update() roughly every ~85 ms of simulated audio (~12 Hz, matching Room.h guidance).
constexpr int kUpdateEveryBlocks = 16;
// Flush JUCE's message queue without sleeping every ~340 ms of simulated audio.
constexpr int kDispatchEveryBlocks = 64;

constexpr float kSafePeak = 1.05f;
constexpr float kSilenceThresholdDb = -60.0f;
constexpr float kToneLevelDb = -18.0f;
constexpr double kMaxAllowedSilenceMs = 20.0;
constexpr double kTwoPi = 6.28318530717958647692;

float dbToGain(float db)
{
    return std::pow(10.0f, db / 20.0f);
}

struct TempDirGuard
{
    juce::File dir;

    explicit TempDirGuard(const juce::String &prefix)
        : dir(juce::File::getSpecialLocation(juce::File::tempDirectory)
                  .getChildFile(prefix + "-" + juce::Uuid().toString()))
    {
        REQUIRE(dir.createDirectory());
    }

    ~TempDirGuard()
    {
        std::error_code ignored;
        std::filesystem::remove_all(media::detail::utf8ToPath(dir.getFullPathName().toStdString()), ignored);
    }

    TempDirGuard(const TempDirGuard &) = delete;
    TempDirGuard &operator=(const TempDirGuard &) = delete;
};

class SilenceDetector
{
  public:
    explicit SilenceDetector(int sampleRate, float thresholdLinear = dbToGain(kSilenceThresholdDb))
        : sampleRate_(sampleRate), threshold_(thresholdLinear)
    {
    }

    void processBlock(const juce::AudioBuffer<float> &buffer)
    {
        const int numChannels = buffer.getNumChannels();
        const int numSamples = buffer.getNumSamples();
        const float *const *channels = buffer.getArrayOfReadPointers();
        for (int i = 0; i < numSamples; ++i)
        {
            float samplePeak = 0.0f;
            for (int ch = 0; ch < numChannels; ++ch)
            {
                const float sample = channels[ch][i];
                if (!std::isfinite(sample))
                    continue;
                samplePeak = std::max(samplePeak, std::abs(sample));
            }
            processSamplePeak(samplePeak);
        }
    }

    void processSamplePeak(float samplePeak)
    {
        if (samplePeak < threshold_)
        {
            ++currentSilentSamples_;
            if (currentSilentSamples_ > maxSilentSamples_)
                maxSilentSamples_ = currentSilentSamples_;
        }
        else
        {
            currentSilentSamples_ = 0;
        }
    }

    double longestSilenceMs() const
    {
        return static_cast<double>(maxSilentSamples_) * 1000.0 / static_cast<double>(sampleRate_);
    }

  private:
    int sampleRate_ = kSampleRate;
    float threshold_ = 0.001f;
    std::int64_t currentSilentSamples_ = 0;
    std::int64_t maxSilentSamples_ = 0;
};

struct BlockMetrics
{
    bool hasNonFinite = false;
    float peak = 0.0f;
    std::int64_t nonFiniteBlock = -1;
    std::int64_t peakExceededBlock = -1;
};

void inspectBlock(const juce::AudioBuffer<float> &buffer, std::int64_t blockIndex, SilenceDetector &silence,
                  BlockMetrics &metrics)
{
    const int numChannels = buffer.getNumChannels();
    const int numSamples = buffer.getNumSamples();
    const float *const *channels = buffer.getArrayOfReadPointers();
    for (int i = 0; i < numSamples; ++i)
    {
        float samplePeak = 0.0f;
        for (int ch = 0; ch < numChannels; ++ch)
        {
            const float sample = channels[ch][i];
            if (!std::isfinite(sample))
            {
                if (!metrics.hasNonFinite)
                {
                    metrics.hasNonFinite = true;
                    metrics.nonFiniteBlock = blockIndex;
                }
                continue;
            }
            const float absSample = std::abs(sample);
            if (absSample > samplePeak)
                samplePeak = absSample;
        }
        if (samplePeak > metrics.peak)
            metrics.peak = samplePeak;
        if (samplePeak > kSafePeak && metrics.peakExceededBlock < 0)
            metrics.peakExceededBlock = blockIndex;
        silence.processSamplePeak(samplePeak);
    }
}

// Streams a stereo 16-bit PCM sine WAV directly to disk using a small scratch buffer to keep RAM low.
std::string writeStreamingSineWav(const juce::File &file, double frequencyHz, float levelDb, std::int64_t totalFrames)
{
    std::unique_ptr<juce::OutputStream> stream(std::make_unique<juce::FileOutputStream>(file));
    auto *fileStream = static_cast<juce::FileOutputStream *>(stream.get());
    REQUIRE(fileStream->openedOk());

    auto writer = juce::WavAudioFormat{}.createWriterFor(
        stream, juce::AudioFormatWriterOptions{}.withSampleRate(kSampleRate).withNumChannels(2).withBitsPerSample(16));
    REQUIRE(writer);

    const float amplitude = dbToGain(levelDb);
    const double phaseInc = kTwoPi * frequencyHz / static_cast<double>(kSampleRate);
    const double cosStep = std::cos(phaseInc);
    const double sinStep = std::sin(phaseInc);
    juce::AudioBuffer<float> chunk(2, kWriteChunkFrames);

    std::int64_t written = 0;
    while (written < totalFrames)
    {
        const int frames = static_cast<int>(std::min<std::int64_t>(kWriteChunkFrames, totalFrames - written));
        float *left = chunk.getWritePointer(0);
        float *right = chunk.getWritePointer(1);
        const double startPhase = phaseInc * static_cast<double>(written);
        double sinVal = std::sin(startPhase);
        double cosVal = std::cos(startPhase);
        for (int i = 0; i < frames; ++i)
        {
            const float value = amplitude * static_cast<float>(sinVal);
            left[i] = value;
            right[i] = value;
            const double nextSin = sinVal * cosStep + cosVal * sinStep;
            const double nextCos = cosVal * cosStep - sinVal * sinStep;
            sinVal = nextSin;
            cosVal = nextCos;
        }
        REQUIRE(writer->writeFromAudioSampleBuffer(chunk, 0, frames));
        written += frames;
    }
    return file.getFullPathName().toStdString();
}

struct TrackFixture
{
    std::string fileName;
    std::string fullPath;
    std::shared_ptr<const media::AudioAnalysis> analysis;
};

struct SoakMetrics
{
    int songsStarted = 0;
    int transitionsPlayed = 0;
    double longestSilenceMs = 0.0;
    float peak = 0.0f;
    double wallSeconds = 0.0;
    std::int64_t blocksRendered = 0;
    std::vector<std::string> errorNotices;
};

struct SoakSession
{
    juce::ScopedJuceInitialiser_GUI gui;
    TempDirGuard temp{"deejai-soak"};
    CommandBus bus;
    std::unique_ptr<JobManager> jobs;
    TestManager *devices = nullptr;
    std::unique_ptr<PlaybackSession> playback;
    std::unique_ptr<media::ProjectAnalyses> analyses;
    std::unique_ptr<room::Room> room;

    std::map<std::string, std::shared_ptr<const media::AudioAnalysis>> analysesByName;
    std::map<Id, std::string> nameByMediaId;
    std::string currentReadingName;

    SoakSession()
    {
        const auto projectFile = temp.dir.getChildFile("project");
        REQUIRE(projectFile.createDirectory());
        const auto projectDir = media::detail::utf8ToPath(projectFile.getFullPathName().toStdString());

        JobManager::Options options;
        options.prepare = [this, projectDir](const JobRequest &request, const CommandBus &current) {
            if (const auto *analyze = std::get_if<AnalyzeJob>(&request))
                return analyses->prepare(*analyze);
            if (const auto *import = std::get_if<ImportJob>(&request))
                currentReadingName =
                    juce::File(juce::String::fromUTF8(import->path.c_str())).getFileName().toStdString();
            auto prepared = media::prepareImportJob(request, current, projectDir);
            if (auto *job = std::get_if<JobDefinition>(&prepared))
            {
                job->run = [read = std::move(job->run)](JobContext &context) -> JobOutcome {
                    auto outcome = read(context);
                    // Constant sine levels do not reflect real music loudness; keep nominal gain so output stays at
                    // -18 dBFS.
                    if (auto *done = std::get_if<JobSuccess>(&outcome))
                        std::get<ImportResult>(done->result).gainDb = 0.0;
                    return outcome;
                };
            }
            return prepared;
        };
        options.onChange = [this](const JobStatus &status) {
            if (status.result)
                if (const auto *imported = std::get_if<ImportResult>(&*status.result))
                    nameByMediaId[imported->mediaId] = currentReadingName;
            if (analyses)
                analyses->jobChanged(status);
            if (room)
                room->jobChanged(status);
        };

        jobs = std::make_unique<JobManager>(bus, std::move(options));
        analyses = std::make_unique<media::ProjectAnalyses>(*jobs, bus, projectDir, projectDir / "missing.onnx");
        auto manager = std::make_unique<TestManager>();
        devices = manager.get();
        playback = std::make_unique<PlaybackSession>(
            bus, [projectDir](const std::string &file) { return projectDir / media::detail::utf8ToPath(file); },
            std::move(manager));

        room::Rhythm rhythm{[this](const Id &mediaId) -> std::shared_ptr<const media::AudioAnalysis> {
                                const auto nameIt = nameByMediaId.find(mediaId);
                                if (nameIt == nameByMediaId.end())
                                    return nullptr;
                                const auto analysisIt = analysesByName.find(nameIt->second);
                                return analysisIt != analysesByName.end() ? analysisIt->second : nullptr;
                            },
                            [](const Id &, double) { return false; }};

        room = std::make_unique<room::Room>(bus, *jobs, *playback, *analyses, [] {}, [] {}, std::move(rhythm));
    }

    ~SoakSession()
    {
        room.reset();
        playback.reset();
        analyses.reset();
        jobs.reset();
    }

    std::vector<TrackFixture> createFixtures()
    {
        struct Spec
        {
            const char *name;
            int beats;
            double freqHz;
            const char *key;
        };
        constexpr std::array<Spec, 3> specs{{
            {"track_a.wav", 384, 220.0, "8A"},
            {"track_b.wav", 400, 277.18, "8A"},
            {"track_c.wav", 416, 329.63, "9A"},
        }};

        std::vector<TrackFixture> fixtures;
        fixtures.reserve(specs.size());
        for (const auto &spec : specs)
        {
            // All songs share 120 BPM so beat-matched transitions run at speed 1.0 without time-stretching overhead.
            auto analysis = std::make_shared<const media::AudioAnalysis>(
                mix::test::music(spec.name, 120.0, spec.key, mix::test::Beat::Steady, spec.beats));
            const auto fullPath = writeStreamingSineWav(temp.dir.getChildFile(spec.name), spec.freqHz, kToneLevelDb,
                                                        analysis->durationSamples + 1);
            analysesByName[spec.name] = analysis;
            fixtures.push_back({spec.name, fullPath, std::move(analysis)});
        }
        return fixtures;
    }

    void turn(bool waitForMessages)
    {
        juce::MessageManager::getInstance()->runDispatchLoopUntil(waitForMessages ? 1 : 0);
        jobs->pump();
        room->update();
    }

    template <class Pred> bool waitUntil(Pred &&pred, int timeoutSeconds = 30)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeoutSeconds);
        while (!pred())
        {
            if (std::chrono::steady_clock::now() >= deadline)
                return false;
            turn(true);
        }
        return true;
    }

    SoakMetrics runSoak(double durationSeconds)
    {
        const auto startWall = std::chrono::steady_clock::now();
        const auto fixtures = createFixtures();

        // Seed 3 songs upfront so the queue is never close to empty when playback begins.
        std::size_t nextFixture = 0;
        std::vector<std::string> initialPaths;
        for (int i = 0; i < 3; ++i)
            initialPaths.push_back(fixtures[nextFixture++ % fixtures.size()].fullPath);
        room->add(initialPaths);

        REQUIRE(waitUntil([&] {
            const auto state = room->state();
            return state.playback.has_value() && state.queue.size() == 2 &&
                   std::ranges::all_of(state.queue, &room::QueuedSong::ready);
        }));

        REQUIRE_FALSE(room->play());
        REQUIRE(waitUntil([&] { return devices->device().deliver(kBlockSize).getMagnitude(0, kBlockSize) > 0.01f; }));

        const auto totalBlocks =
            static_cast<std::int64_t>(std::llround(durationSeconds * static_cast<double>(kSampleRate) / kBlockSize));

        SilenceDetector silence(kSampleRate);
        BlockMetrics blockMetrics;
        SoakMetrics metrics;
        metrics.blocksRendered = totalBlocks;

        Id lastSongId;
        Id lastMixToId;
        bool inMix = false;

        auto observeState = [&] {
            const auto state = room->state();
            for (const auto &notice : state.notices)
            {
                if (notice.tone == room::Notice::Tone::Error &&
                    std::ranges::find(metrics.errorNotices, notice.text) == metrics.errorNotices.end())
                    metrics.errorNotices.push_back(notice.text);
            }

            if (state.playback)
            {
                if (state.playback->song.id != lastSongId)
                {
                    ++metrics.songsStarted;
                    lastSongId = state.playback->song.id;
                }
                if (state.playback->mix)
                {
                    if (!inMix || state.playback->mix->to.id != lastMixToId)
                    {
                        ++metrics.transitionsPlayed;
                        inMix = true;
                        lastMixToId = state.playback->mix->to.id;
                    }
                }
                else
                {
                    inMix = false;
                }
            }

            const bool isReading = std::ranges::any_of(state.queue, &room::QueuedSong::reading);
            if (!isReading && state.queue.size() < 2)
                room->add({fixtures[nextFixture++ % fixtures.size()].fullPath});
        };

        observeState();

        for (std::int64_t blockIndex = 0; blockIndex < totalBlocks; ++blockIndex)
        {
            if (blockIndex % kDispatchEveryBlocks == 0)
            {
                turn(false);
                observeState();
            }
            else if (blockIndex % kUpdateEveryBlocks == 0)
            {
                jobs->pump();
                room->update();
                observeState();
            }

            const auto out = devices->device().deliver(kBlockSize);
            inspectBlock(out, blockIndex, silence, blockMetrics);
        }

        const auto endWall = std::chrono::steady_clock::now();
        metrics.wallSeconds = std::chrono::duration<double>(endWall - startWall).count();
        metrics.longestSilenceMs = silence.longestSilenceMs();
        metrics.peak = blockMetrics.peak;

        std::string errorNoticesSummary;
        for (std::size_t i = 0; i < metrics.errorNotices.size(); ++i)
        {
            if (i > 0)
                errorNoticesSummary += "; ";
            errorNoticesSummary += metrics.errorNotices[i];
        }

        CAPTURE(blockMetrics.nonFiniteBlock, blockMetrics.peakExceededBlock);
        INFO("durationSeconds=" << durationSeconds << " wallSeconds=" << metrics.wallSeconds << " songsStarted="
                                << metrics.songsStarted << " transitionsPlayed=" << metrics.transitionsPlayed
                                << " longestSilenceMs=" << metrics.longestSilenceMs << " peak=" << metrics.peak
                                << " errorNoticesCount=" << metrics.errorNotices.size() << " errorNotices=["
                                << errorNoticesSummary << "]");

        REQUIRE_FALSE(blockMetrics.hasNonFinite);
        REQUIRE(blockMetrics.peakExceededBlock < 0);
        REQUIRE(metrics.peak <= kSafePeak);
        REQUIRE(metrics.longestSilenceMs < kMaxAllowedSilenceMs);
        REQUIRE(metrics.errorNotices.empty());

        return metrics;
    }
};
} // namespace

TEST_CASE("Silence detector catches a 20 ms drop, ignores non-finites, and matches inspectBlock", "[soak_short]")
{
    const float amplitude = dbToGain(kToneLevelDb);
    const double phaseInc = kTwoPi * 440.0 / static_cast<double>(kSampleRate);
    const int toneFrames = kSampleRate / 10;

    auto makeTone = [&](int frames) {
        juce::AudioBuffer<float> buffer(2, frames);
        for (int i = 0; i < frames; ++i)
        {
            const float value = amplitude * static_cast<float>(std::sin(phaseInc * static_cast<double>(i)));
            buffer.setSample(0, i, value);
            buffer.setSample(1, i, value);
        }
        return buffer;
    };

    const auto tone = makeTone(toneFrames);
    juce::AudioBuffer<float> gap19(2, (kSampleRate * 19) / 1000);
    gap19.clear();
    juce::AudioBuffer<float> gap21(2, (kSampleRate * 21) / 1000);
    gap21.clear();
    juce::AudioBuffer<float> nanGap(2, (kSampleRate * 21) / 1000);
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < nanGap.getNumSamples(); ++i)
            nanGap.setSample(ch, i, std::numeric_limits<float>::quiet_NaN());

    SECTION("19 ms stays below the 20 ms limit")
    {
        SilenceDetector detector(kSampleRate);
        detector.processBlock(tone);
        detector.processBlock(gap19);
        detector.processBlock(tone);
        CHECK(detector.longestSilenceMs() < kMaxAllowedSilenceMs);
    }

    SECTION("21 ms exceeds the 20 ms limit")
    {
        SilenceDetector detector(kSampleRate);
        detector.processBlock(tone);
        detector.processBlock(gap21);
        detector.processBlock(tone);
        CHECK(detector.longestSilenceMs() >= kMaxAllowedSilenceMs);
    }

    SECTION("non-finite samples are treated identically by processBlock and inspectBlock")
    {
        SilenceDetector fromProcessBlock(kSampleRate);
        SilenceDetector fromInspectBlock(kSampleRate);
        BlockMetrics metrics;
        fromProcessBlock.processBlock(nanGap);
        inspectBlock(nanGap, 7, fromInspectBlock, metrics);
        CHECK(metrics.hasNonFinite);
        CHECK(metrics.nonFiniteBlock == 7);
        CHECK(fromProcessBlock.longestSilenceMs() == fromInspectBlock.longestSilenceMs());
        CHECK(fromProcessBlock.longestSilenceMs() >= kMaxAllowedSilenceMs);
    }
}

TEST_CASE("Silence detector catches a 600 ms drop and ignores a -18 dBFS sine", "[soak_short]")
{
    SilenceDetector detector(kSampleRate);
    const float amplitude = dbToGain(kToneLevelDb);
    const double phaseInc = kTwoPi * 440.0 / static_cast<double>(kSampleRate);

    auto feedTone = [&](int frames, int startSample) {
        juce::AudioBuffer<float> buffer(2, frames);
        for (int i = 0; i < frames; ++i)
        {
            const float value =
                amplitude * static_cast<float>(std::sin(phaseInc * static_cast<double>(startSample + i)));
            buffer.setSample(0, i, value);
            buffer.setSample(1, i, value);
        }
        detector.processBlock(buffer);
    };

    auto feedSilence = [&](int frames) {
        juce::AudioBuffer<float> buffer(2, frames);
        buffer.clear();
        detector.processBlock(buffer);
    };

    feedTone(kSampleRate, 0);
    CHECK(detector.longestSilenceMs() < 1.0);

    // 600 ms gap below -60 dBFS.
    const int gapFrames = (kSampleRate * 600) / 1000;
    feedSilence(gapFrames);
    feedTone(kSampleRate, kSampleRate + gapFrames);

    CHECK(detector.longestSilenceMs() >= 600.0);
    CHECK(detector.longestSilenceMs() < 605.0);
}

TEST_CASE("Sala survives a simulated 10-minute run without silence, clipping, or errors", "[soak_short]")
{
    SoakSession session;
    const auto metrics = session.runSoak(600.0);
    CHECK(metrics.transitionsPlayed >= 2);
    CHECK(metrics.songsStarted >= 3);
    WARN("soak_short(600s): wall=" << metrics.wallSeconds << "s songsStarted=" << metrics.songsStarted
                                   << " transitionsPlayed=" << metrics.transitionsPlayed
                                   << " longestSilenceMs=" << metrics.longestSilenceMs << " peak=" << metrics.peak);
}

TEST_CASE("Sala survives a simulated 2-hour run without silence, clipping, or errors", "[.][soak]")
{
    SoakSession session;
    const auto metrics = session.runSoak(7200.0);
    CHECK(metrics.transitionsPlayed >= 25);
    CHECK(metrics.songsStarted >= 26);
    WARN("soak(7200s): wall=" << metrics.wallSeconds << "s songsStarted=" << metrics.songsStarted
                              << " transitionsPlayed=" << metrics.transitionsPlayed
                              << " longestSilenceMs=" << metrics.longestSilenceMs << " peak=" << metrics.peak);
}
