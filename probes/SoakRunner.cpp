#include "SoakRunner.h"
#include "CommandBus.h"
#include "ImportJob.h"
#include "JobManager.h"
#include "PacedDevice.h"
#include "PlatformFile.h"
#include "PlaybackSession.h"
#include "Room.h"
#include "SongAnalyses.h"
#include "TestMusic.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <iostream>
#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <limits>
#include <map>
#include <memory>
#include <numbers>
#include <ostream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <psapi.h>
#include <tlhelp32.h>
#else
#include <dirent.h>
#include <fstream>
#include <unistd.h>
#endif

namespace
{
using namespace deejai;
using Clock = std::chrono::steady_clock;

constexpr int kSongCount = 3;
constexpr double kSongBpm = 120.0;
constexpr int kMinSongBeats = 16;
constexpr int kMaxSongBeats = 960;
constexpr std::array<double, kSongCount> kSongFrequencies{220.0, 330.0, 440.0};
constexpr std::array<const char *, kSongCount> kSongNames{"soak-song-1", "soak-song-2", "soak-song-3"};
constexpr float kSongAmplitude = 0.125f; // ~ -18 dBFS, safely above -60 dBFS and below clipping.
constexpr float kSafePeak = 1.05f;

double msBetween(Clock::time_point a, Clock::time_point b) noexcept
{
    return std::chrono::duration<double, std::milli>(b - a).count();
}

ResourceSnapshot captureResources() noexcept
{
    ResourceSnapshot snap;
#ifdef _WIN32
    const HANDLE process = GetCurrentProcess();
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (GetProcessMemoryInfo(process, reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&pmc), sizeof(pmc)))
    {
        snap.memoryBytes = static_cast<std::uint64_t>(pmc.WorkingSetSize);
        snap.privateBytes = static_cast<std::uint64_t>(pmc.PrivateUsage);
    }
    DWORD handleCount = 0;
    if (GetProcessHandleCount(process, &handleCount))
        snap.handles = static_cast<std::uint64_t>(handleCount);
    const DWORD pid = GetCurrentProcessId();
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot != INVALID_HANDLE_VALUE)
    {
        THREADENTRY32 entry{};
        entry.dwSize = sizeof(entry);
        if (Thread32First(snapshot, &entry))
        {
            do
            {
                if (entry.th32OwnerProcessID == pid)
                    ++snap.threads;
            } while (Thread32Next(snapshot, &entry));
        }
        CloseHandle(snapshot);
    }
#else
    if (std::ifstream statm("/proc/self/statm"); statm)
    {
        std::uint64_t totalPages = 0;
        std::uint64_t residentPages = 0;
        statm >> totalPages >> residentPages;
        const long pageSize = sysconf(_SC_PAGESIZE);
        if (pageSize > 0)
            snap.memoryBytes = residentPages * static_cast<std::uint64_t>(pageSize);
    }
    if (DIR *dir = opendir("/proc/self/fd"))
    {
        std::uint64_t count = 0;
        while (readdir(dir) != nullptr)
            ++count;
        closedir(dir);
        snap.handles = count > 2 ? count - 2 : 0;
    }
    if (std::ifstream status("/proc/self/status"); status)
    {
        std::string line;
        while (std::getline(status, line))
        {
            if (line.rfind("Threads:", 0) == 0)
                snap.threads = static_cast<std::uint64_t>(std::strtoull(line.c_str() + 8, nullptr, 10));
            else if (line.rfind("RssAnon:", 0) == 0)
                snap.privateBytes = static_cast<std::uint64_t>(std::strtoull(line.c_str() + 8, nullptr, 10)) * 1024;
        }
    }
#endif
    return snap;
}

// Written in blocks, because a song of a few minutes has tens of megabytes.
bool writeToneWav(const juce::File &file, int sampleRate, std::int64_t frames, double frequencyHz)
{
    // FileOutputStream appends to a file that already exists.
    if (!file.deleteFile())
        return false;
    juce::FileOutputStream wav(file);
    if (!wav.openedOk())
        return false;
    const auto dataBytes = static_cast<std::uint32_t>(frames * 2 * 2); // stereo 16-bit PCM
    bool written = wav.write("RIFF", 4);
    written = written && wav.writeInt(static_cast<int>(36 + dataBytes));
    written = written && wav.write("WAVEfmt ", 8);
    written = written && wav.writeInt(16);
    written = written && wav.writeShort(1); // PCM
    written = written && wav.writeShort(2); // stereo
    written = written && wav.writeInt(sampleRate);
    written = written && wav.writeInt(sampleRate * 4);
    written = written && wav.writeShort(4);
    written = written && wav.writeShort(16);
    written = written && wav.write("data", 4);
    written = written && wav.writeInt(static_cast<int>(dataBytes));

    constexpr std::int64_t blockFrames = 4096;
    std::array<std::uint16_t, blockFrames * 2> block{};
    const double twoPiOverRate = 2.0 * std::numbers::pi * frequencyHz / static_cast<double>(sampleRate);
    for (std::int64_t first = 0; written && first < frames; first += blockFrames)
    {
        const auto count = static_cast<std::size_t>(std::min<std::int64_t>(blockFrames, frames - first));
        for (std::size_t i = 0; i < count; ++i)
        {
            const double phase = twoPiOverRate * static_cast<double>(first + static_cast<std::int64_t>(i));
            const auto sample = static_cast<std::int16_t>(std::lround(32767.0 * kSongAmplitude * std::sin(phase)));
            const auto littleEndian = juce::ByteOrder::swapIfBigEndian(static_cast<std::uint16_t>(sample));
            block[2 * i] = littleEndian;
            block[2 * i + 1] = littleEndian;
        }
        written = wav.write(block.data(), count * 2 * sizeof(std::uint16_t));
    }
    wav.flush();
    return written && wav.getStatus().wasOk();
}

struct SoakAudioState
{
    SoakOptions options;
    double periodMs = 0.0;
    float silenceThresholdAmp = 0.0f;
    BlockMeter meter;
    Counts counts;
    std::atomic<bool> heardTone{false};
    std::atomic<bool> measuring{false};
    std::atomic<bool> finished{false};
    std::atomic<std::uint64_t> measuredBlocks{0};
    std::atomic<std::uint64_t> silenceAt;
    std::atomic<bool> allocationInjected{false};
    std::atomic<bool> delayInjected{false};
    // Audio worker only, read after join. A gap can span parts of two otherwise audible blocks.
    std::int64_t silentFrames = 0, longestSilentFrames = 0, firstSilentBlock = -1;
    std::uint64_t missedPeriods = 0;
    Clock::time_point silenceStart{}, firstSilence{}, firstNonFinite{}, firstPeak{};
    std::atomic<double> worstBlockMs{0.0};
    std::atomic<std::uint64_t> blocksOverDeadline{0};
    std::int64_t nonFiniteBlock = -1, peakExceededBlock = -1;
    std::atomic<bool> faultInjected{false};

    SoakAudioState(const SoakOptions &opts)
        : options(opts), periodMs(1000.0 * opts.blockSize / opts.sampleRate),
          silenceThresholdAmp(std::pow(10.0f, static_cast<float>(opts.silenceThresholdDb / 20.0))),
          silenceAt(opts.fault.silenceDuringTransition ? std::numeric_limits<std::uint64_t>::max()
                                                       : opts.fault.afterBlocks)
    {
    }
};

class SoakAudioDevice final : public juce::AudioIODevice
{
  public:
    SoakAudioDevice(const juce::String &name, SoakAudioState &shared) : AudioIODevice(name, "Soak"), state(shared)
    {
        activeOutputs.setRange(0, 2, true);
    }

    ~SoakAudioDevice() override
    {
        stop();
    }

    juce::StringArray getOutputChannelNames() override
    {
        return {"L", "R"};
    }
    juce::StringArray getInputChannelNames() override
    {
        return {};
    }
    juce::Array<double> getAvailableSampleRates() override
    {
        return {static_cast<double>(state.options.sampleRate)};
    }
    juce::Array<int> getAvailableBufferSizes() override
    {
        return {state.options.blockSize};
    }
    int getDefaultBufferSize() override
    {
        return state.options.blockSize;
    }
    juce::String open(const juce::BigInteger &, const juce::BigInteger &, double frequency, int frames) override
    {
        if (static_cast<int>(frequency) != state.options.sampleRate || frames != state.options.blockSize)
            return "Unsupported soak audio format";
        opened = true;
        return {};
    }
    void close() override
    {
        stop();
        opened = false;
    }
    bool isOpen() override
    {
        return opened;
    }
    void start(juce::AudioIODeviceCallback *next) override
    {
        stop();
        if (next == nullptr)
            return;
        callback = next;
        callback->audioDeviceAboutToStart(this);

        PacedDeviceOptions paced;
        paced.sampleRate = state.options.sampleRate;
        paced.blockSize = state.options.blockSize;
        paced.audioPriority = state.options.withAudioPriority;
        paced.beforeStart = [this] {
            if (state.options.fault.kind != SoakFault::Kind::blockDelay)
                return;
            if (!state.measuring.load(std::memory_order_relaxed) || state.finished.load(std::memory_order_relaxed))
                return;
            if (state.measuredBlocks.load(std::memory_order_relaxed) >= state.options.fault.afterBlocks &&
                !state.delayInjected.exchange(true, std::memory_order_relaxed))
            {
                const auto delay = std::chrono::duration<double, std::milli>(state.options.fault.delayMs);
                std::this_thread::sleep_for(delay);
            }
        };

        device = std::make_unique<PacedDevice>(paced, [this](juce::AudioBuffer<float> &audio, juce::MidiBuffer &,
                                                             const BlockTiming &timing) {
            const bool recording =
                state.measuring.load(std::memory_order_relaxed) && !state.finished.load(std::memory_order_relaxed);
            const std::uint64_t blockIndex = state.measuredBlocks.load(std::memory_order_relaxed);

            activeCounts = recording ? &state.counts : nullptr;
            if (recording && state.options.fault.kind == SoakFault::Kind::allocation &&
                blockIndex >= state.options.fault.afterBlocks &&
                !state.allocationInjected.exchange(true, std::memory_order_relaxed))
            {
                volatile int *probeAlloc = new int(42);
                delete probeAlloc;
            }

            float *channels[2]{audio.getWritePointer(0), audio.getWritePointer(1)};
            const int frames = audio.getNumSamples();
            callback->audioDeviceIOCallbackWithContext(nullptr, 0, channels, 2, frames, {});
            const auto end = Clock::now();
            activeCounts = nullptr;

            const auto silenceAt = state.silenceAt.load(std::memory_order_relaxed);
            if (recording && state.options.fault.kind == SoakFault::Kind::silence && blockIndex >= silenceAt &&
                blockIndex - silenceAt < state.options.fault.durationBlocks)
            {
                audio.clear();
            }
            else if (recording && state.options.fault.kind == SoakFault::Kind::nonFinite &&
                     blockIndex >= state.options.fault.afterBlocks &&
                     !state.faultInjected.exchange(true, std::memory_order_relaxed))
            {
                audio.setSample(0, 0, std::numeric_limits<float>::quiet_NaN());
            }
            else if (recording && state.options.fault.kind == SoakFault::Kind::peakExceeded &&
                     blockIndex >= state.options.fault.afterBlocks &&
                     !state.faultInjected.exchange(true, std::memory_order_relaxed))
            {
                audio.setSample(0, 0, kSafePeak + 0.1f);
            }

            float peak = 0.0f;
            bool hasNonFinite = false;
            for (int i = 0; i < frames; ++i)
            {
                float framePeak = 0;
                for (int ch = 0; ch < 2; ++ch)
                {
                    const float raw = channels[ch][i];
                    if (!std::isfinite(raw))
                    {
                        hasNonFinite = true;
                        continue;
                    }
                    framePeak = std::max(framePeak, std::abs(raw));
                }
                peak = std::max(peak, framePeak);
                if (recording)
                {
                    state.silentFrames = framePeak < state.silenceThresholdAmp ? state.silentFrames + 1 : 0;
                    if (state.silentFrames == 1)
                        state.silenceStart = timing.start;
                    state.longestSilentFrames = std::max(state.longestSilentFrames, state.silentFrames);
                    if (state.firstSilentBlock < 0 &&
                        state.silentFrames * 1000.0 >= state.options.maxContinuousSilenceMs * state.options.sampleRate)
                    {
                        const auto endFrame = static_cast<std::int64_t>(blockIndex) * frames + i + 1;
                        state.firstSilentBlock = (endFrame - state.silentFrames) / frames;
                        state.firstSilence = state.silenceStart;
                    }
                }
            }
            const bool silent = peak < state.silenceThresholdAmp;
            if (!silent)
                state.heardTone.store(true, std::memory_order_release);

            if (recording)
            {
                // The first callback may follow a gap in the warm-up, before measurement began.
                if (blockIndex > 0)
                    state.missedPeriods += timing.missedPeriods;
                if (hasNonFinite && state.nonFiniteBlock < 0)
                {
                    state.nonFiniteBlock = static_cast<std::int64_t>(blockIndex);
                    state.firstNonFinite = timing.start;
                }
                if (peak > kSafePeak && state.peakExceededBlock < 0)
                {
                    state.peakExceededBlock = static_cast<std::int64_t>(blockIndex);
                    state.firstPeak = timing.start;
                }
                const double lateMs = msBetween(timing.due, timing.start);
                const double durationMs = msBetween(timing.start, end);
                const double totalMs = lateMs + durationMs;

                BlockRecord record;
                record.index = blockIndex;
                record.lateMs = lateMs;
                record.durationMs = durationMs;
                record.silent = silent;
                state.meter.record(record);

                if (totalMs > state.periodMs)
                    state.blocksOverDeadline.fetch_add(1, std::memory_order_relaxed);
                double prevWorst = state.worstBlockMs.load(std::memory_order_relaxed);
                while (totalMs > prevWorst &&
                       !state.worstBlockMs.compare_exchange_weak(prevWorst, totalMs, std::memory_order_relaxed))
                {
                }

                state.measuredBlocks.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    void stop() override
    {
        device.reset();
        if (auto *old = std::exchange(callback, nullptr))
            old->audioDeviceStopped();
    }
    bool isPlaying() override
    {
        return device != nullptr;
    }
    juce::String getLastError() override
    {
        return {};
    }
    int getCurrentBufferSizeSamples() override
    {
        return state.options.blockSize;
    }
    double getCurrentSampleRate() override
    {
        return static_cast<double>(state.options.sampleRate);
    }
    int getCurrentBitDepth() override
    {
        return 32;
    }
    juce::BigInteger getActiveOutputChannels() const override
    {
        return activeOutputs;
    }
    juce::BigInteger getActiveInputChannels() const override
    {
        return {};
    }
    int getOutputLatencyInSamples() override
    {
        return 0;
    }
    int getInputLatencyInSamples() override
    {
        return 0;
    }

  private:
    SoakAudioState &state;
    bool opened = false;
    juce::BigInteger activeOutputs;
    juce::AudioIODeviceCallback *callback = nullptr;
    std::unique_ptr<PacedDevice> device;
};

class SoakDeviceType final : public juce::AudioIODeviceType
{
  public:
    explicit SoakDeviceType(SoakAudioState &shared) : AudioIODeviceType("Soak"), state(shared)
    {
    }
    void scanForDevices() override
    {
    }
    juce::StringArray getDeviceNames(bool input) const override
    {
        return input ? juce::StringArray{} : juce::StringArray{"SoakOut"};
    }
    int getDefaultDeviceIndex(bool input) const override
    {
        return input ? -1 : 0;
    }
    int getIndexOfDevice(juce::AudioIODevice *device, bool input) const override
    {
        return !input && device != nullptr && device->getName() == "SoakOut" ? 0 : -1;
    }
    bool hasSeparateInputsAndOutputs() const override
    {
        return true;
    }
    juce::AudioIODevice *createDevice(const juce::String &name, const juce::String &) override
    {
        return name == "SoakOut" ? new SoakAudioDevice(name, state) : nullptr;
    }

  private:
    SoakAudioState &state;
};

class SoakDeviceManager final : public juce::AudioDeviceManager
{
  public:
    explicit SoakDeviceManager(SoakAudioState &shared) : state(shared)
    {
    }
    void createAudioDeviceTypes(juce::OwnedArray<juce::AudioIODeviceType> &types) override
    {
        types.add(new SoakDeviceType(state));
    }

  private:
    SoakAudioState &state;
};

class SoakAnalyses final : public SongAnalyses
{
  public:
    std::map<Id, std::shared_ptr<const media::AudioAnalysis>> byMedia;

    Status read(const Id &mediaId, const std::optional<Range> &) const override
    {
        const auto found = byMedia.find(mediaId);
        if (found == byMedia.end() || !found->second)
            return {};
        Status status;
        status.state = State::Ready;
        Summary summary;
        summary.sampleRate = found->second->sampleRate;
        summary.durationSamples = found->second->durationSamples;
        status.summary = std::move(summary);
        return status;
    }
};

struct TempFolderGuard
{
    juce::File folder;
    ~TempFolderGuard()
    {
        folder.deleteRecursively();
    }
};

void pumpMessages(int ms)
{
    juce::MessageManager::getInstance()->runDispatchLoopUntil(ms);
}

template <typename Predicate> bool pumpUntil(double timeoutMs, Predicate &&done)
{
    const auto limit = Clock::now() + std::chrono::duration<double, std::milli>(timeoutMs);
    while (!done())
    {
        if (Clock::now() >= limit)
            return false;
        pumpMessages(10);
    }
    return true;
}

bool parseDouble(const std::string &text, double low, double high, double &value) noexcept
{
    const char *begin = text.data();
    const char *end = begin + text.size();
    double parsed = 0.0;
    const auto [ptr, ec] = std::from_chars(begin, end, parsed);
    if (ec != std::errc{} || ptr != end || parsed < low || parsed > high || !std::isfinite(parsed))
        return false;
    value = parsed;
    return true;
}

bool parseInt(const std::string &text, int low, int high, int &value) noexcept
{
    const char *begin = text.data();
    const char *end = begin + text.size();
    int parsed = 0;
    const auto [ptr, ec] = std::from_chars(begin, end, parsed);
    if (ec != std::errc{} || ptr != end || parsed < low || parsed > high)
        return false;
    value = parsed;
    return true;
}
} // namespace

void checkSoakMemory(SoakResult &result)
{
    // Judge private memory: resident memory includes the audio files Tracktion maps, so it grows with
    // the music played even without a leak.
    // Skip the first ten minutes of reader warm-up. Compare medians to tolerate temporary cache spikes.
    // Require sustained growth across both intervals, well above the initial 9 MiB fluctuation.
    constexpr double warmup = 600;
    if (result.durationSeconds < warmup + 3 * 300)
        return;
    std::array<std::vector<std::uint64_t>, 3> windows;
    const double width = (result.durationSeconds - warmup) / 3;
    for (const auto &sample : result.resourceSamples)
        if (sample.elapsedSeconds >= warmup && sample.snapshot.privateBytes > 0)
        {
            const auto index = std::min<std::size_t>(2, std::size_t((sample.elapsedSeconds - warmup) / width));
            windows[index].push_back(sample.snapshot.privateBytes);
        }
    std::array<std::uint64_t, 3> medians{};
    for (std::size_t i = 0; i < windows.size(); ++i)
    {
        auto &window = windows[i];
        if (window.size() < 3)
        {
            result.passed = false;
            return;
        }
        std::ranges::sort(window);
        medians[i] = window[window.size() / 2];
    }
    constexpr auto margin = 8ULL * 1024 * 1024;
    result.memoryChecked = true;
    result.memoryGrowing = medians[1] > medians[0] + margin && medians[2] > medians[1] + margin;
    if (result.memoryGrowing)
        result.passed = false;
}

SoakResult runSoak(const SoakOptions &options)
{
    initObserver();
    SoakResult result;
    const auto cancelled = [&] { return options.cancelled && options.cancelled(); };
    result.periodMs = 1000.0 * options.blockSize / options.sampleRate;
    if (options.songBeats < kMinSongBeats || options.songBeats > kMaxSongBeats)
        return result;

    const juce::File tempRoot = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                    .getChildFile("deejai-soak-" + juce::Uuid().toString());
    TempFolderGuard guard{tempRoot};
    const juce::File projectDir = tempRoot.getChildFile("project");
    if (!projectDir.createDirectory())
        return result;
    const std::filesystem::path projectPath = media::detail::utf8ToPath(projectDir.getFullPathName().toStdString());

    std::array<std::shared_ptr<const media::AudioAnalysis>, kSongCount> songAnalyses;
    std::array<std::string, kSongCount> songPaths;
    std::map<std::string, std::size_t> fileNameToSong;
    for (std::size_t i = 0; i < kSongCount; ++i)
    {
        if (cancelled())
        {
            result.interrupted = true;
            return result;
        }
        auto analysis = std::make_shared<media::AudioAnalysis>(
            mix::test::music(kSongNames[i], kSongBpm, "8A", mix::test::Beat::Steady, options.songBeats));
        songAnalyses[i] = analysis;
        const juce::File wavFile = tempRoot.getChildFile(juce::String(kSongNames[i]) + ".wav");
        if (!writeToneWav(wavFile, options.sampleRate, analysis->durationSamples, kSongFrequencies[i]))
            return result;
        songPaths[i] = wavFile.getFullPathName().toStdString();
        fileNameToSong[wavFile.getFileName().toStdString()] = i;
    }

    std::string brokenSongPath;
    if (options.fault.kind == SoakFault::Kind::errorNotice)
    {
        const juce::File brokenFile = tempRoot.getChildFile("soak-broken.mp3");
        if (!brokenFile.replaceWithText("not audio"))
            return result;
        brokenSongPath = brokenFile.getFullPathName().toStdString();
    }

    SoakAudioState audioState(options);
    CommandBus bus;
    SoakAnalyses analyses;
    std::map<Id, std::size_t> mediaToSong;
    std::string activeImportFile;

    // The Sala uses the playback, so it is declared later to be destroyed first.
    std::unique_ptr<PlaybackSession> playback;
    std::unique_ptr<room::Room> sala;
    JobManager::Options jobOptions;
    jobOptions.prepare = [&](const JobRequest &request, const CommandBus &current) {
        if (const auto *import = std::get_if<ImportJob>(&request))
            activeImportFile = juce::File(juce::String::fromUTF8(import->path.c_str())).getFileName().toStdString();
        return media::prepareImportJob(request, current, projectPath);
    };
    jobOptions.onChange = [&](const JobStatus &status) {
        if (status.result)
        {
            if (const auto *imported = std::get_if<ImportResult>(&*status.result))
            {
                const auto found = fileNameToSong.find(activeImportFile);
                if (found != fileNameToSong.end())
                {
                    mediaToSong[imported->mediaId] = found->second;
                    analyses.byMedia[imported->mediaId] = songAnalyses[found->second];
                }
            }
        }
        if (sala)
            sala->jobChanged(status);
    };
    JobManager jobs(bus, std::move(jobOptions));

    auto manager = std::make_unique<SoakDeviceManager>(audioState);
    playback = std::make_unique<PlaybackSession>(
        bus, [projectPath](const std::string &file) { return projectPath / media::detail::utf8ToPath(file); },
        std::move(manager));

    room::Rhythm rhythm;
    rhythm.analysis = [&](const Id &mediaId) -> std::shared_ptr<const media::AudioAnalysis> {
        const auto found = analyses.byMedia.find(mediaId);
        return found == analyses.byMedia.end() ? nullptr : found->second;
    };
    rhythm.canPlay = [](const Id &, double speed) { return std::abs(speed - 1.0) < 1e-6; };

    sala = std::make_unique<room::Room>(bus, jobs, *playback, analyses, [] {}, [] {}, std::move(rhythm));

    // Seed the queue with all three synthetic songs and wait until the Sala has imported them.
    std::size_t nextSongIndex = 0;
    for (int i = 0; i < kSongCount; ++i)
    {
        sala->add({songPaths[nextSongIndex]});
        nextSongIndex = (nextSongIndex + 1) % kSongCount;
    }

    const bool importedAll = pumpUntil(15000.0, [&] {
        jobs.pump();
        sala->update();
        const auto state = sala->state();
        if (state.playback && state.queue.size() >= 2)
        {
            bool allReady = true;
            for (const auto &queued : state.queue)
                allReady = allReady && queued.ready;
            if (allReady)
                return true;
        }
        return false;
    });
    if (!importedAll)
    {
        std::cerr << "deejai_soak: timed out waiting for initial songs to import\n";
        const auto state = sala->state();
        std::cerr << "  hasPlayback=" << state.playback.has_value() << " queue=" << state.queue.size()
                  << " notices=" << state.notices.size() << '\n';
        for (const auto &notice : state.notices)
            std::cerr << "  notice: " << notice.text << '\n';
        sala.reset();
        return result;
    }

    if (const auto error = sala->play())
    {
        std::cerr << "deejai_soak: play failed: " << error->message << '\n';
        sala.reset();
        return result;
    }

    const bool warmedUp = pumpUntil(15000.0, [&] {
        jobs.pump();
        sala->update();
        return audioState.heardTone.load(std::memory_order_acquire);
    });
    if (!warmedUp)
    {
        std::cerr << "deejai_soak: timed out waiting for non-silent audio\n";
        sala.reset();
        return result;
    }

    // Taken with the Sala and the engine already running, so the final one compares like with like.
    result.initialResources = captureResources();

    const auto start = Clock::now();
    const auto targetEnd = start + std::chrono::duration<double>(options.durationSeconds);
    audioState.measuring.store(true, std::memory_order_release);

    Id currentSongId;
    Id currentMixToId;
    bool requestedTransition = false;
    std::uint64_t songsStarted = 0;
    std::uint64_t transitionsPlayed = 0;
    // The message thread observes song changes and labels the recorded blocks after the audio worker stops.
    std::vector<SoakLocation> locations;

    auto trackRoomState = [&] {
        const auto state = sala->state();
        for (const auto &notice : state.notices)
        {
            if (notice.tone == room::Notice::Tone::Error &&
                std::find(result.errorNotices.begin(), result.errorNotices.end(), notice.text) ==
                    result.errorNotices.end())
            {
                result.errorNotices.push_back(notice.text);
            }
        }
        if (state.playback)
        {
            const auto &playing = *state.playback;
            const auto to = playing.mix ? playing.mix->to.name : std::string{};
            if (locations.empty() || playing.song.id != currentSongId || locations.back().transitionTo != to)
            {
                const auto block = audioState.measuredBlocks.load(std::memory_order_relaxed);
                if (playing.mix && result.firstTransitionBlock < 0)
                {
                    result.firstTransitionBlock = static_cast<std::int64_t>(block);
                    if (options.fault.silenceDuringTransition)
                        audioState.silenceAt.store(block + options.fault.afterBlocks, std::memory_order_relaxed);
                }
                locations.push_back({locations.empty() ? 0 : static_cast<std::int64_t>(block), playing.song.name, to});
                if (options.progress && playing.mix)
                    *options.progress << block * result.periodMs / 1000.0 << " s, " << playing.song.name << " -> " << to
                                      << '\n';
            }
            if (state.playback->song.id != currentSongId)
            {
                currentSongId = state.playback->song.id;
                ++songsStarted;
            }
            if (state.playback->mix)
            {
                if (state.playback->mix->to.id != currentMixToId)
                {
                    currentMixToId = state.playback->mix->to.id;
                    ++transitionsPlayed;
                }
            }
        }
        if (state.queue.size() < 2)
        {
            sala->add({songPaths[nextSongIndex]});
            nextSongIndex = (nextSongIndex + 1) % kSongCount;
        }
    };

    const auto resourceSampleInterval =
        options.resourceSampleIntervalSeconds > 0.0 && std::isfinite(options.resourceSampleIntervalSeconds)
            ? std::chrono::duration_cast<Clock::duration>(
                  std::chrono::duration<double>(options.resourceSampleIntervalSeconds))
            : Clock::duration::zero();
    auto nextResourceSample = start + resourceSampleInterval;
    if (options.progress)
        *options.progress << "Medição iniciada por " << options.durationSeconds << " s. Ctrl+C para interromper.\n";
    trackRoomState();
    if (!brokenSongPath.empty())
        sala->add({brokenSongPath});
    while (Clock::now() < targetEnd)
    {
        if (cancelled())
        {
            result.interrupted = true;
            break;
        }
        pumpMessages(20);
        jobs.pump();
        sala->update();
        trackRoomState();
        const auto now = Clock::now();
        if (resourceSampleInterval > Clock::duration::zero() && now >= nextResourceSample)
        {
            result.resourceSamples.push_back({msBetween(start, now) / 1000.0, captureResources()});
            if (options.progress)
                *options.progress << result.resourceSamples.back().elapsedSeconds / 60.0 << " min, " << songsStarted
                                  << " músicas, " << transitionsPlayed << " trocas.\n";
            // Advance along the fixed grid from start so loop stalls do not accumulate drift over 2 hours
            // or record duplicate samples at the same instant.
            const auto steps = (now - nextResourceSample) / resourceSampleInterval + 1;
            nextResourceSample += resourceSampleInterval * steps;
        }
        // Ensure even short runs exercise a real transition through Room.
        if (!requestedTransition && transitionsPlayed == 0 && songsStarted >= 1 && msBetween(start, now) >= 250.0)
        {
            const auto state = sala->state();
            if (!state.blocked.next && !state.queue.empty())
            {
                (void)sala->next(room::SongChange::Transition);
                requestedTransition = true;
            }
        }
    }

    audioState.finished.store(true, std::memory_order_release);
    const auto finish = Clock::now();
    result.finalResources = captureResources();
    result.durationSeconds = msBetween(start, finish) / 1000.0;
    result.songsStarted = songsStarted;
    result.transitionsPlayed = transitionsPlayed;

    // Stops and joins the audio thread, which writes everything read below.
    sala.reset();
    playback.reset();

    result.summary = audioState.meter.summary();
    result.worstBlockMs = audioState.worstBlockMs.load(std::memory_order_relaxed);
    result.blocksOverDeadline = audioState.blocksOverDeadline.load(std::memory_order_relaxed);
    result.missedPeriods = audioState.missedPeriods;
    result.silenceDetected = audioState.firstSilentBlock >= 0;
    result.longestSilenceMs = audioState.longestSilentFrames * 1000.0 / options.sampleRate;
    result.nonFiniteBlock = audioState.nonFiniteBlock;
    result.peakExceededBlock = audioState.peakExceededBlock;
    result.audioCounts = audioState.counts;
    const auto locate = [&](std::int64_t block, Clock::time_point time) {
        for (auto it = locations.rbegin(); it != locations.rend(); ++it)
            if (it->block <= block)
                return SoakLocation{block, it->song, it->transitionTo, msBetween(start, time) / 1000.0};
        return SoakLocation{};
    };
    result.firstSilence = locate(audioState.firstSilentBlock, audioState.firstSilence);
    result.firstNonFinite = locate(result.nonFiniteBlock, audioState.firstNonFinite);
    result.firstPeak = locate(result.peakExceededBlock, audioState.firstPeak);
    result.interrupted = result.interrupted || cancelled();
    result.completed = !result.interrupted && result.summary.blocks > 0;

    const bool silenceFailure = result.silenceDetected && !options.endOfQueue;
    const bool deadlineFailure = options.failOnDeadline && (result.blocksOverDeadline > 0 || result.missedPeriods > 0);
    const bool nonFiniteFailure = result.nonFiniteBlock >= 0;
    const bool peakFailure = result.peakExceededBlock >= 0;
    const bool errorNoticeFailure = !result.errorNotices.empty();
    // Tracktion's own internal locks are the documented exception in AGENTS.md rule 1 (ADR 0003);
    // allocations and frees on the audio thread remain strictly forbidden (RNF-02).
    const bool audioThreadFailure = result.audioCounts.totalAllocations() > 0 || result.audioCounts.frees > 0;
    result.passed = result.completed && !silenceFailure && !deadlineFailure && !audioThreadFailure &&
                    !nonFiniteFailure && !peakFailure && !errorNoticeFailure;
    if (options.durationSeconds >= 7200 && result.transitionsPlayed == 0)
        result.passed = false;
    checkSoakMemory(result);
    return result;
}

void writeSoakJson(std::ostream &out, const SoakOptions &options, const SoakResult &result)
{
    auto *root = new juce::DynamicObject();
    root->setProperty("completed", result.completed);
    root->setProperty("interrupted", result.interrupted);
    const auto describe = [&](const char *name, const SoakLocation &where) {
        if (where.block < 0)
            return;
        auto *point = new juce::DynamicObject();
        point->setProperty("block", static_cast<juce::int64>(where.block));
        const double seconds = where.block * result.periodMs / 1000.0;
        point->setProperty("seconds", seconds);
        point->setProperty("minutes", seconds / 60.0);
        point->setProperty("elapsed_seconds", where.elapsedSeconds);
        point->setProperty("song", juce::String::fromUTF8(where.song.c_str()));
        if (!where.transitionTo.empty())
            point->setProperty("transition_to", juce::String::fromUTF8(where.transitionTo.c_str()));
        root->setProperty(name, juce::var(point));
    };
    describe("first_silence", result.firstSilence);
    describe("first_non_finite", result.firstNonFinite);
    describe("first_peak", result.firstPeak);
    root->setProperty("passed", result.passed);
    root->setProperty("duration_seconds", result.durationSeconds);
    root->setProperty("period_ms", result.periodMs);
    root->setProperty("blocks", static_cast<juce::int64>(result.summary.blocks));
    root->setProperty("worst_block_ms", result.worstBlockMs);
    root->setProperty("blocks_over_deadline", static_cast<juce::int64>(result.blocksOverDeadline));
    root->setProperty("missed_periods", static_cast<juce::int64>(result.missedPeriods));
    root->setProperty("fail_on_deadline", options.failOnDeadline);
    root->setProperty("silence_detected", result.silenceDetected);
    root->setProperty("longest_silence_ms", result.longestSilenceMs);
    root->setProperty("silence_threshold_db", options.silenceThresholdDb);
    root->setProperty("max_continuous_silence_ms", options.maxContinuousSilenceMs);
    root->setProperty("end_of_queue", options.endOfQueue);
    root->setProperty("non_finite_block", static_cast<juce::int64>(result.nonFiniteBlock));
    root->setProperty("peak_exceeded_block", static_cast<juce::int64>(result.peakExceededBlock));
    root->setProperty("songs_started", static_cast<juce::int64>(result.songsStarted));
    root->setProperty("transitions_played", static_cast<juce::int64>(result.transitionsPlayed));

    juce::Array<juce::var> noticesArray;
    for (const auto &text : result.errorNotices)
        noticesArray.add(juce::String::fromUTF8(text.c_str()));
    root->setProperty("error_notices", juce::var(noticesArray));

    auto *audio = new juce::DynamicObject();
    audio->setProperty("allocations", static_cast<juce::int64>(result.audioCounts.totalAllocations()));
    audio->setProperty("frees", static_cast<juce::int64>(result.audioCounts.frees));
    audio->setProperty("locks", static_cast<juce::int64>(result.audioCounts.totalLocks()));
    root->setProperty("audio_thread", juce::var(audio));

    auto makeSnapshot = [](const ResourceSnapshot &snap) {
        auto *obj = new juce::DynamicObject();
        obj->setProperty("memory_bytes", static_cast<juce::int64>(snap.memoryBytes));
        obj->setProperty("private_bytes", static_cast<juce::int64>(snap.privateBytes));
        obj->setProperty("handles", static_cast<juce::int64>(snap.handles));
        obj->setProperty("threads", static_cast<juce::int64>(snap.threads));
        return juce::var(obj);
    };
    auto *resources = new juce::DynamicObject();
    resources->setProperty("checked", result.memoryChecked);
    resources->setProperty("growing", result.memoryGrowing);
    resources->setProperty("initial", makeSnapshot(result.initialResources));
    resources->setProperty("final", makeSnapshot(result.finalResources));
    juce::Array<juce::var> samplesArray;
    for (const auto &sample : result.resourceSamples)
    {
        auto *obj = new juce::DynamicObject();
        obj->setProperty("elapsed_seconds", sample.elapsedSeconds);
        obj->setProperty("memory_bytes", static_cast<juce::int64>(sample.snapshot.memoryBytes));
        obj->setProperty("private_bytes", static_cast<juce::int64>(sample.snapshot.privateBytes));
        obj->setProperty("handles", static_cast<juce::int64>(sample.snapshot.handles));
        obj->setProperty("threads", static_cast<juce::int64>(sample.snapshot.threads));
        samplesArray.add(juce::var(obj));
    }
    resources->setProperty("samples", juce::var(samplesArray));
    root->setProperty("resources", juce::var(resources));

    out << juce::JSON::toString(juce::var(root), false).toStdString() << '\n';
}

int runSoakCommand(const std::vector<std::string> &arguments, std::ostream &out, bool (*cancelled)())
{
    SoakOptions options;
    options.cancelled = cancelled;
    options.progress = &std::cerr;
    bool valid = true;
    for (std::size_t i = 0; valid && i < arguments.size(); ++i)
    {
        const auto &arg = arguments[i];
        if (arg == "--end-of-queue")
            options.endOfQueue = true;
        else if (arg == "--ignore-deadline")
            options.failOnDeadline = false;
        else if (i + 1 >= arguments.size())
            valid = false;
        else if (arg == "--seconds")
            valid = parseDouble(arguments[++i], 0.1, 86400.0, options.durationSeconds);
        else if (arg == "--block-size")
            valid = parseInt(arguments[++i], 32, 4096, options.blockSize);
        else if (arg == "--sample-rate")
            valid = parseInt(arguments[++i], 8000, 192000, options.sampleRate);
        else if (arg == "--song-beats")
            valid = parseInt(arguments[++i], kMinSongBeats, kMaxSongBeats, options.songBeats);
        else if (arg == "--silence-db")
            valid = parseDouble(arguments[++i], -120.0, 0.0, options.silenceThresholdDb);
        else if (arg == "--max-silence-ms")
            valid = parseDouble(arguments[++i], 10.0, 60000.0, options.maxContinuousSilenceMs);
        else if (arg == "--inject-silence")
        {
            double ms = 0.0;
            valid = parseDouble(arguments[++i], 1.0, 60000.0, ms);
            if (valid)
            {
                const double periodMs = 1000.0 * options.blockSize / options.sampleRate;
                options.fault.kind = SoakFault::Kind::silence;
                options.fault.durationBlocks = static_cast<std::uint64_t>(std::ceil(ms / periodMs));
            }
        }
        else if (arg == "--inject-delay")
        {
            double ms = 0.0;
            valid = parseDouble(arguments[++i], 1.0, 10000.0, ms);
            if (valid)
            {
                options.fault.kind = SoakFault::Kind::blockDelay;
                options.fault.delayMs = ms;
            }
        }
        else
            valid = false;
    }

    if (!valid)
    {
        out << "{\"error\":\"invalid_arguments\"}\n";
        return 2;
    }

    try
    {
        const auto result = runSoak(options);
        writeSoakJson(out, options, result);
        if (!result.completed)
            return 3;
        return result.passed ? 0 : 1;
    }
    catch (const std::exception &)
    {
        out << "{\"error\":\"exception\"}\n";
        return 3;
    }
}
