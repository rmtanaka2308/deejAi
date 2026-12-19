// Load test for the engine decision: 32 tracks x 4 effects, editing while playing (RNF-03).
// Uses Tracktion's hosted device with a paced thread, so it never opens a sound card.
#include "Observe.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <numbers>
#include <stdexcept>
#include <thread>
#include <tracktion_engine/tracktion_engine.h>
#include <utility>
#include <vector>
#if JUCE_WINDOWS
#define NOMINMAX
#include <windows.h>
#endif

namespace te = tracktion;
using Clock = std::chrono::steady_clock;

namespace
{
constexpr int rate = 48000;
constexpr int sourceSeconds = 30;
// Structural edits happen here, far from the playhead, so they must not change what is heard.
constexpr double farStart = 200.0;
// The tones are smooth (baseline second difference ~0.00023); well above that is a break in the signal.
constexpr double jumpThreshold = 0.001;

double msBetween(Clock::time_point a, Clock::time_point b)
{
    return std::chrono::duration<double, std::milli>(b - a).count();
}

struct Behaviour final : te::EngineBehaviour
{
    bool autoInitialiseDeviceManager() override
    {
        return false;
    }
    bool addSystemAudioIODeviceTypes() override
    {
        return false;
    }
};

struct Storage final : te::PropertyStorage
{
    explicit Storage(juce::File f) : te::PropertyStorage("deejai_load_probe"), folder(std::move(f))
    {
    }
    void flushSettingsToDisk() override
    {
    }
    juce::File getAppPrefsFolder() override
    {
        return folder;
    }
    juce::File folder;
};

void writeTone(const juce::File &file, double frequency)
{
    juce::AudioBuffer<float> buffer(1, rate * sourceSeconds);
    for (int i = 0; i < buffer.getNumSamples(); ++i)
        buffer.setSample(0, i, static_cast<float>(0.02 * std::sin(2.0 * std::numbers::pi * frequency * i / rate)));
    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> stream(file.createOutputStream().release());
    auto writer = format.createWriterFor(
        stream, juce::AudioFormatWriterOptions{}.withSampleRate(rate).withNumChannels(1).withBitsPerSample(24));
    if (!writer || !writer->writeFromAudioSampleBuffer(buffer, 0, buffer.getNumSamples()))
        throw std::runtime_error("could not write the test tone");
}

struct PhaseStats
{
    std::vector<double> computeMs;
    int silentBlocks = 0;
    int lateStarts = 0;
    int jumpBlocks = 0;
    int missedPeriods = 0;
    double maxCurvature = 0.0;
    Counts counts;

    PhaseStats()
    {
        computeMs.reserve(40000); // the longest run the arguments allow: 25 s of 32-sample blocks
    }
};

// Plays the part of the sound card: one processBlock per period, on its own high priority thread.
struct PacedDevice
{
    te::HostedAudioDeviceInterface &audio;
    const int block;
    std::atomic<PhaseStats *> target{nullptr};
    std::atomic<bool> busy{false};
    std::atomic<bool> stop{false};
    std::thread thread;

    PacedDevice(te::HostedAudioDeviceInterface &a, int blockSize)
        : audio(a), block(blockSize), thread([this] { run(); })
    {
    }
    ~PacedDevice()
    {
        stop = true;
        thread.join();
    }
    void record(PhaseStats *stats)
    {
        target = stats;
        while (busy)
            std::this_thread::yield();
    }

    void run()
    {
#if JUCE_WINDOWS
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        HANDLE timer =
            CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
#endif
        const auto period = std::chrono::nanoseconds(static_cast<std::int64_t>(1e9 * block / rate));
        juce::AudioBuffer<float> buffer(2, block);
        juce::MidiBuffer midi;
        auto next = Clock::now() + period;
        std::array<std::array<double, 2>, 2> previous{};
        int history = 0;
        while (!stop)
        {
            const auto wait = next - Clock::now() - std::chrono::microseconds(700);
            if (wait.count() > 0)
            {
#if JUCE_WINDOWS
                LARGE_INTEGER due;
                due.QuadPart = -std::chrono::duration_cast<std::chrono::nanoseconds>(wait).count() / 100;
                SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
                WaitForSingleObject(timer, INFINITE);
#else
                std::this_thread::sleep_for(wait);
#endif
            }
            while (Clock::now() < next)
                std::this_thread::yield();

            busy = true;
            auto *stats = target.load();
            buffer.clear();
            midi.clear();
            const auto start = Clock::now();
            activeCounts = stats ? &stats->counts : nullptr;
            audio.processBlock(buffer, midi);
            activeCounts = nullptr;
            const auto end = Clock::now();
            if (stats)
            {
                float peak = 0.0f;
                bool jumped = false;
                for (int i = 0; i < block; ++i)
                {
                    ++history;
                    for (int ch = 0; ch < 2; ++ch)
                    {
                        const double x = buffer.getSample(ch, i);
                        auto &last = previous[static_cast<std::size_t>(ch)];
                        if (history > 2)
                        {
                            const double curvature = std::abs(x - 2.0 * last[0] + last[1]);
                            stats->maxCurvature = std::max(stats->maxCurvature, curvature);
                            jumped = jumped || curvature > jumpThreshold;
                        }
                        last = {x, last[0]};
                        peak = std::max(peak, static_cast<float>(std::abs(x)));
                    }
                }
                stats->silentBlocks += peak < 1e-6f;
                stats->jumpBlocks += jumped;
                stats->lateStarts += msBetween(next, start) > 1.0;
                if (stats->computeMs.size() < stats->computeMs.capacity())
                    stats->computeMs.push_back(msBetween(start, end));
            }
            else
            {
                history = 0;
            }
            next += period;
            while (Clock::now() > next + period)
            {
                next += period;
                if (stats)
                    ++stats->missedPeriods;
            }
            busy = false;
        }
#if JUCE_WINDOWS
        CloseHandle(timer);
#endif
    }
};

double pump(int ms)
{
    const auto start = Clock::now();
    juce::MessageManager::getInstance()->runDispatchLoopUntil(ms);
    return msBetween(start, Clock::now());
}
} // namespace

int main(int argc, char **argv)
{
    const int block = argc > 1 ? std::atoi(argv[1]) : 256;
    const int trackCount = argc > 2 ? std::atoi(argv[2]) : 32;
    const double seconds = argc > 3 ? std::atof(argv[3]) : 6.0;
    // "separate" gives the far clips their own files, to tell a shared-file effect from a graph rebuild.
    const juce::String mode = argc > 4 ? argv[4] : "shared";
    const bool separateFiles = mode == "separate";
    // "noproxy" stops Tracktion from closing the source file 600 ms after a clip changes.
    const bool useProxies = mode != "noproxy" && mode != "noeffects";
    // "noeffects" is the control that shows how much of the measured time the effects take.
    const int effectsPerTrack = mode == "noeffects" ? 0 : 4;
    if (mode != "shared" && mode != "separate" && mode != "noproxy" && mode != "noeffects")
        return 2;
    if (block < 32 || block > 4096 || trackCount < 1 || trackCount > 256 || seconds <= 0.0 || seconds > 25.0)
        return 2;

    initObserver();
    const auto controls = runControls();
    juce::ScopedJuceInitialiser_GUI init;
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
                            .getChildFile("deejai_load_" + juce::Uuid().toDashedString());
    folder.createDirectory();
    bool ok = controls.allRequiredPassed(); // the run itself was valid
    bool passed = true;                     // no dropout and no late block
    {
        te::Engine engine(std::make_unique<Storage>(folder), nullptr, std::make_unique<Behaviour>());
        auto &hosted = engine.getDeviceManager().getHostedAudioDeviceInterface();
        te::HostedAudioDeviceInterface::Parameters params;
        params.sampleRate = rate;
        params.blockSize = block;
        params.useMidiDevices = false;
        params.inputChannels = 0;
        params.outputChannels = 2;
        hosted.initialise(params);
        hosted.prepareToPlay(rate, block);

        auto edit = te::createEmptyEdit(engine, folder.getChildFile("load.tracktionedit"));
        edit->playInStopEnabled = false;
        edit->ensureNumberOfAudioTracks(trackCount);
        const auto tracks = te::getAudioTracks(*edit);
        std::vector<te::WaveAudioClip *> farClips;
        for (int i = 0; i < trackCount; ++i)
        {
            const auto file = folder.getChildFile("tone" + juce::String(i) + ".wav");
            writeTone(file, 100.0 + 5.0 * i);
            const auto length = te::TimeDuration::fromSeconds(sourceSeconds);
            auto *track = tracks[i];
            auto nearClip = track->insertWaveClip("near", file, {{te::TimePosition(), length}, {}}, false);
            nearClip->setUsesProxy(useProxies);
            const auto farFile = separateFiles ? folder.getChildFile("far" + juce::String(i) + ".wav") : file;
            if (separateFiles)
                writeTone(farFile, 100.0 + 5.0 * i);
            farClips.push_back(
                track->insertWaveClip("far", farFile, {{te::TimePosition::fromSeconds(farStart), length}, {}}, false)
                    .get());
            farClips.back()->setUsesProxy(useProxies);
            int index = 0;
            for (auto *type : {te::EqualiserPlugin::xmlTypeName, te::CompressorPlugin::xmlTypeName,
                               te::DelayPlugin::xmlTypeName, te::ReverbPlugin::xmlTypeName})
            {
                if (index >= effectsPerTrack)
                    break;
                auto plugin = edit->getPluginCache().createNewPlugin(type, {});
                if (auto *eq = dynamic_cast<te::EqualiserPlugin *>(plugin.get()))
                    eq->setLowGain(3.0f);
                track->pluginList.insertPlugin(plugin, index++, nullptr);
            }
            ok = ok && index == effectsPerTrack && track->pluginList.size() >= effectsPerTrack;
            track->getOutput().setOutputToDefaultDevice(false);
        }
        auto &dm = engine.getDeviceManager();
        pump(300);
        if (auto *out = dm.getDefaultWaveOutDevice())
            dm.setDeviceEnabled(*out, true);
        auto &transport = edit->getTransport();
        transport.ensureContextAllocated(true);
        pump(500);

        int step = 0;
        struct Phase
        {
            const char *name;
            std::function<void()> edit;
        };
        te::Plugin::Ptr added;
        const std::vector<Phase> phases = {
            {"baseline", nullptr},
            {"volume", [&] { tracks[step % trackCount]->getVolumePlugin()->setVolumeDb(step % 2 ? 0.0f : -0.2f); }},
            {"move_far_clip",
             [&] {
                 edit->getUndoManager().beginNewTransaction();
                 farClips[static_cast<std::size_t>(step % trackCount)]->setStart(
                     te::TimePosition::fromSeconds(farStart + step % 7), false, true);
             }},
            {"split_far_clip_undo",
             [&] {
                 if (step % 2 == 0)
                 {
                     edit->getUndoManager().beginNewTransaction();
                     auto *clip = farClips[static_cast<std::size_t>(step / 2 % trackCount)];
                     auto *tail = dynamic_cast<te::WaveAudioClip *>(
                         tracks[step / 2 % trackCount]->splitClip(*clip, te::TimePosition::fromSeconds(farStart + 12)));
                     ok = tail && ok;
                     if (tail)
                         tail->setUsesProxy(useProxies);
                 }
                 else
                     ok = edit->getUndoManager().undo() && ok;
             }},
            {"add_remove_flat_eq",
             [&] {
                 if (!added)
                 {
                     added = edit->getPluginCache().createNewPlugin(te::EqualiserPlugin::xmlTypeName, {});
                     tracks[step / 2 % trackCount]->pluginList.insertPlugin(added, effectsPerTrack, nullptr);
                 }
                 else
                 {
                     added->deleteFromParent();
                     added = nullptr;
                 }
             }},
        };

        const double periodMs = 1000.0 * block / rate;
        std::cout << "{\"block\":" << block << ",\"period_ms\":" << periodMs << ",\"tracks\":" << trackCount
                  << ",\"mode\":\"" << mode << "\"" << ",\"effects_per_track\":" << effectsPerTrack
                  << ",\"threads\":" << std::thread::hardware_concurrency() << ",\"phases\":[";
        {
            PacedDevice device(hosted, block);
            bool first = true;
            for (const auto &phase : phases)
            {
                transport.setPosition(te::TimePosition::fromSeconds(1.0));
                transport.play(false);
                pump(1500);
                PhaseStats stats;
                double worstEdit = 0.0, worstPump = 0.0;
                int edits = 0;
                step = 0;
                device.record(&stats);
                const auto begin = Clock::now();
                while (msBetween(begin, Clock::now()) < seconds * 1000.0)
                {
                    if (phase.edit)
                    {
                        const auto editStart = Clock::now();
                        phase.edit();
                        worstEdit = std::max(worstEdit, msBetween(editStart, Clock::now()));
                        ++step;
                        ++edits;
                    }
                    for (int i = 0; i < 15; ++i)
                        worstPump = std::max(worstPump, pump(10) - 10.0);
                }
                device.record(nullptr);
                const bool playing = transport.isPlaying();
                transport.stop(false, false);
                pump(100);
                auto sorted = stats.computeMs;
                std::sort(sorted.begin(), sorted.end());
                const auto at = [&](double q) {
                    return sorted.empty() ? -1.0 : sorted[static_cast<std::size_t>(q * (sorted.size() - 1))];
                };
                const auto over = std::count_if(sorted.begin(), sorted.end(), [&](double v) { return v > periodMs; });
                ok = ok && playing && sorted.size() > 100;
                passed =
                    passed && over == 0 && stats.silentBlocks == 0 && stats.jumpBlocks == 0 && stats.missedPeriods == 0;
                std::cout << (first ? "" : ",") << "\n{\"name\":\"" << phase.name << "\",\"edits\":" << edits
                          << ",\"blocks\":" << sorted.size() << ",\"median_ms\":" << at(0.5)
                          << ",\"p99_ms\":" << at(0.99) << ",\"max_ms\":" << at(1.0) << ",\"over_deadline\":" << over
                          << ",\"silent_blocks\":" << stats.silentBlocks << ",\"late_starts\":" << stats.lateStarts
                          << ",\"missed_periods\":" << stats.missedPeriods << ",\"jump_blocks\":" << stats.jumpBlocks
                          << ",\"max_curvature\":" << stats.maxCurvature << ",\"worst_edit_ms\":" << worstEdit
                          << ",\"worst_ui_stall_ms\":" << worstPump << ",\"audio_thread\":";
                writeCountsJson(std::cout, stats.counts);
                std::cout << "}";
                first = false;
            }
        }
        std::cout << "],\"ok\":" << (ok ? "true" : "false") << ",\"passed\":" << (ok && passed ? "true" : "false")
                  << "}\n";
        added = nullptr;
        farClips.clear();
        edit.reset();
    }
    folder.deleteRecursively();
    // 1: dropouts or late blocks. 3: the run was not valid, so it says nothing about the engine.
    return !ok ? 3 : passed ? 0 : 1;
}
