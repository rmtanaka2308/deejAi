#include "BlockProbe.h"
#include "PacedDevice.h"
#include "ThreadCpu.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <exception>
#include <iostream>
#include <memory>
#include <numbers>
#include <ostream>
#include <stdexcept>
#include <thread>
#include <tracktion_engine/tracktion_engine.h>
#include <tracktion_graph/tracktion_graph.h>
#include <utility>

namespace te = tracktion;
using Clock = std::chrono::steady_clock;

namespace
{
constexpr int rate = 48000;
constexpr int sourceSeconds = 10; // the transport loops over it
constexpr std::uint64_t warmupBlocks = 20;
constexpr std::uint64_t faultAfter = 5; // measured blocks before the fault

double msBetween(Clock::time_point a, Clock::time_point b)
{
    return std::chrono::duration<double, std::milli>(b - a).count();
}

struct Setup
{
    char letter;
    bool engine;
    const char *source;
    bool workers;
    bool audioPriority;
};

Setup setupOf(Variant variant)
{
    switch (variant)
    {
    case Variant::fixedWork:
        return {'A', false, "none", false, true};
    case Variant::memorySource:
        return {'B', true, "memory", true, true};
    case Variant::mappedSource:
        return {'C', true, "mapped", true, true};
    case Variant::noWorkers:
        return {'D', true, "mapped", false, true};
    case Variant::normalPriority:
        return {'E', true, "mapped", true, false};
    }
    throw std::invalid_argument("unknown variant");
}

// Follows the worker threads of Tracktion through nodes added to the graph.
class WorkerObserver
{
  public:
    WorkerObserver(int workers, const Fault &faultToCause) : expected(workers), fault(faultToCause)
    {
        active.store(this, std::memory_order_release);
    }
    ~WorkerObserver()
    {
        active.store(nullptr, std::memory_order_release);
    }

    bool allRegistered() const noexcept
    {
        return registered.load(std::memory_order_acquire) == expected;
    }

    int registeredWorkers() const noexcept
    {
        return registered.load(std::memory_order_acquire);
    }

    // Audio thread, around the engine's part of a block. Counts are kept only while measuring.
    void blockBegan(std::uint64_t block, bool measuring) noexcept
    {
        isAudioThread = true;
        currentBlock.store(block, std::memory_order_relaxed);
        const int count = std::min(registered.load(std::memory_order_acquire), BlockRecord::maxWorkers);
        for (int i = 0; i < count; ++i)
        {
            auto &worker = workers[static_cast<std::size_t>(i)];
            worker.pausedMs.store(0.0, std::memory_order_relaxed);
            worker.ticksBefore = worker.cpu.ticks();
        }
        faultArmed.store(measuring && block >= faultAfter && !faultDone.load(), std::memory_order_release);
        counting.store(measuring, std::memory_order_release);
    }
    void blockEnded(BlockRecord &record) noexcept
    {
        counting.store(false, std::memory_order_release);
        record.workerCount = std::min(registered.load(std::memory_order_acquire), BlockRecord::maxWorkers);
        for (int i = 0; i < record.workerCount; ++i)
        {
            auto &worker = workers[static_cast<std::size_t>(i)];
            record.workers[static_cast<std::size_t>(i)] = {worker.cpu.ticks() - worker.ticksBefore,
                                                           worker.pausedMs.load(std::memory_order_relaxed)};
        }
    }

    // Any thread that runs the graph.
    void nodeProcessed() noexcept
    {
        if (!isAudioThread && slot < 0 && !registerWorker())
            return;
        const auto start = Clock::now();
        const auto ticks = ThreadCpu::currentTicks();
        if (!isAudioThread)
            causeFaultHere(Fault::Place::worker, slot);
        // Until every worker was seen, or the chosen one reached the fault, hold this node so another gets the next.
        const auto pending = [this] {
            return !allRegistered() || (fault.place == Fault::Place::worker && faultArmed.load());
        };
        while (pending() && Clock::now() - start < std::chrono::microseconds(300))
            std::this_thread::yield();
        if (isAudioThread)
            return;
        const double cpuMs = static_cast<double>(ThreadCpu::currentTicks() - ticks) / ticksPerMs;
        auto &paused = workers[static_cast<std::size_t>(slot)].pausedMs;
        paused.store(paused.load(std::memory_order_relaxed) + std::max(0.0, msBetween(start, Clock::now()) - cpuMs),
                     std::memory_order_relaxed);
    }

    void causeFaultHere(Fault::Place place, int worker = -1) noexcept
    {
        if (fault.kind == Fault::Kind::none || fault.place != place || !faultArmed.load(std::memory_order_acquire) ||
            (place == Fault::Place::worker && worker != fault.worker))
            return;
        faultBlock = currentBlock.load(std::memory_order_relaxed);
        faultWorker = worker;
        if (fault.kind == Fault::Kind::pause)
            std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(fault.pauseMs));
        else
            ::operator delete(::operator new(32));
        faultArmed.store(false, std::memory_order_release);
        faultDone.store(true, std::memory_order_release);
    }

    // For a fault before the block begins.
    void armBeforeBlock(std::uint64_t block, bool measuring) noexcept
    {
        currentBlock.store(block, std::memory_order_relaxed);
        faultArmed.store(measuring && block >= faultAfter && !faultDone.load(), std::memory_order_release);
        causeFaultHere(Fault::Place::beforeBlock);
    }

    // Once the audio thread and the engine are gone.
    Counts total() const noexcept
    {
        Counts sum;
        for (const auto &worker : workers)
        {
            const auto &c = worker.counts;
            sum.allocations += c.allocations;
            sum.alignedAllocations += c.alignedAllocations;
            sum.mallocCalls += c.mallocCalls;
            sum.frees += c.frees;
            sum.criticalSections += c.criticalSections;
            sum.srwLocks += c.srwLocks;
            sum.stdMutexes += c.stdMutexes;
            sum.waits += c.waits;
        }
        return sum;
    }

    std::atomic<bool> faultDone{false};
    std::uint64_t faultBlock = 0;
    int faultWorker = -1;

  private:
    struct Worker
    {
        ThreadCpu cpu;
        std::uint64_t ticksBefore = 0;
        std::atomic<double> pausedMs{0.0};
        Counts counts;
    };

    // Kept by thread, but every engine starts its own workers, so one run never sees the numbers of another.
    static thread_local int slot;
    static thread_local bool isAudioThread;
    static std::atomic<WorkerObserver *> active;

    static Counts *resolveCounts() noexcept
    {
        auto *self = active.load(std::memory_order_acquire);
        if (!self || slot < 0 || !self->counting.load(std::memory_order_acquire))
            return nullptr;
        return &self->workers[static_cast<std::size_t>(slot)].counts;
    }

    bool registerWorker() noexcept
    {
        const int taken = claimed.fetch_add(1);
        if (taken >= BlockRecord::maxWorkers)
            return false;
        workers[static_cast<std::size_t>(taken)].cpu = ThreadCpu::ofCurrentThread();
        slot = taken;
        activeCountsResolver = &WorkerObserver::resolveCounts;
        // In order, so the audio thread never reads a slot still being filled.
        int before = taken;
        while (!registered.compare_exchange_weak(before, taken + 1, std::memory_order_acq_rel))
        {
            before = taken;
            std::this_thread::yield();
        }
        return true;
    }

    const int expected;
    const Fault fault;
    const double ticksPerMs = ThreadCpu::ticksPerMs();
    std::array<Worker, BlockRecord::maxWorkers> workers;
    std::atomic<int> claimed{0};
    std::atomic<int> registered{0};
    std::atomic<std::uint64_t> currentBlock{0};
    std::atomic<bool> faultArmed{false};
    std::atomic<bool> counting{false};
};

thread_local int WorkerObserver::slot = -1;
thread_local bool WorkerObserver::isAudioThread = false;
std::atomic<WorkerObserver *> WorkerObserver::active{nullptr};

struct ObserverNode final : tracktion::graph::Node
{
    explicit ObserverNode(WorkerObserver &o) : observer(o)
    {
    }
    tracktion::graph::NodeProperties getNodeProperties() override
    {
        return {true, false, 2, 0, 0};
    }
    bool isReadyToProcess() override
    {
        return true;
    }
    void process(ProcessContext &) override
    {
        observer.nodeProcessed();
    }
    WorkerObserver &observer;
};

struct Behaviour final : te::EngineBehaviour
{
    explicit Behaviour(int workerCount) : workers(workerCount)
    {
    }
    bool autoInitialiseDeviceManager() override
    {
        return false;
    }
    bool addSystemAudioIODeviceTypes() override
    {
        return false;
    }
    int getNumberOfCPUsToUseForAudio() override
    {
        return workers + 1; // the audio thread is one of them
    }
    const int workers;
};

struct Storage final : te::PropertyStorage
{
    explicit Storage(juce::File f) : te::PropertyStorage("deejai_block_probe"), folder(std::move(f))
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

struct TemporaryFolder
{
    TemporaryFolder()
    {
        if (!folder.createDirectory())
            throw std::runtime_error("could not create the temporary folder");
    }
    ~TemporaryFolder()
    {
        folder.deleteRecursively();
    }
    const juce::File folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                  .getChildFile("deejai_blocks_" + juce::Uuid().toDashedString());
};

void pump(int ms)
{
    juce::MessageManager::getInstance()->runDispatchLoopUntil(ms);
}

template <typename Condition> bool pumpUntil(double limitMs, Condition condition)
{
    const auto start = Clock::now();
    while (!condition())
    {
        if (msBetween(start, Clock::now()) > limitMs)
            return false;
        pump(5);
    }
    return true;
}

// Every track plays its own tone from its own source, so no track finds its audio already read by another.
class EngineRig
{
  public:
    EngineRig(const ProbeOptions &options, int workers, WorkerObserver &observer)
        : engine(std::make_unique<Storage>(temporary.folder), nullptr, std::make_unique<Behaviour>(workers))
    {
        auto &devices = engine.getDeviceManager();
        te::HostedAudioDeviceInterface::Parameters params;
        params.sampleRate = rate;
        params.blockSize = options.blockSize;
        params.useMidiDevices = false;
        params.inputChannels = 0;
        params.outputChannels = 2;
        device().initialise(params);
        device().prepareToPlay(rate, options.blockSize);

        edit = te::createEmptyEdit(engine, temporary.folder.getChildFile("blocks.tracktionedit"));
        edit->playInStopEnabled = false;
        edit->ensureNumberOfAudioTracks(options.tracks);
        const auto tracks = te::getAudioTracks(*edit);
        const auto length = te::TimeDuration::fromSeconds(sourceSeconds);
        const bool inMemory = options.variant == Variant::memorySource;
        memory.reserve(static_cast<std::size_t>(options.tracks));
        for (int i = 0; i < options.tracks; ++i)
        {
            const auto file = temporary.folder.getChildFile("tone" + juce::String(i) + ".wav");
            const auto tone = makeTone(100 + 5 * i);
            if (inMemory)
                registerMemory(file, tone);
            else
                writeWave(file, tone);
            auto clip = tracks[i]->insertWaveClip("tone", file, {{te::TimePosition(), length}, {}}, false);
            if (!clip)
                throw std::runtime_error("could not add the clip");
            clip->setUsesProxy(false);
            tracks[i]->getOutput().setOutputToDefaultDevice(false);
        }

        // The list of outputs is rebuilt later on this thread, so it is brought up to date before and after.
        devices.dispatchPendingUpdates();
        auto *output = devices.getDefaultWaveOutDevice();
        if (!output)
            throw std::runtime_error("the engine has no output");
        devices.setDeviceEnabled(*output, true);
        devices.dispatchPendingUpdates();
        auto &transport = edit->getTransport();
        transport.ensureContextAllocated(true);
        auto *context = edit->getCurrentPlaybackContext();
        if (!context)
            throw std::runtime_error("the engine has no playback context");
        context->setInsertOptionalLastStageNodeForDeviceCallback(
            [&observer, workers](te::OutputDevice &, const te::CreateNodeParams &,
                                 std::unique_ptr<tracktion::graph::Node> input) {
                std::vector<std::unique_ptr<tracktion::graph::Node>> nodes;
                nodes.push_back(std::move(input));
                for (int i = 0; i < workers + 2; ++i)
                    nodes.push_back(std::make_unique<ObserverNode>(observer));
                return tracktion::graph::makeNode<tracktion::graph::SummingNode>(std::move(nodes));
            });
        edit->restartPlayback();
        if (!pumpUntil(10000, [&] { return context->isPlaybackGraphAllocated(); }))
            throw std::runtime_error("the engine did not build the graph");
        transport.setLoopRange({te::TimePosition(), length});
        transport.looping = true;
        transport.setPosition(te::TimePosition());
        transport.play(false);
    }
    ~EngineRig()
    {
        edit->getTransport().stop(false, false);
        if (auto *context = edit->getCurrentPlaybackContext())
            context->setInsertOptionalLastStageNodeForDeviceCallback({});
        edit->getTransport().freePlaybackContext();
        edit.reset();
        for (const auto &source : memory)
            engine.getAudioFileManager().unregisterMemoryBuffer(source.name);
    }

    te::HostedAudioDeviceInterface &device()
    {
        return engine.getDeviceManager().getHostedAudioDeviceInterface();
    }
    bool cacheMissed() noexcept
    {
        return engine.getAudioFileManager().cache.hasCacheMissed(true);
    }

  private:
    struct MemorySource
    {
        std::string name;
        choc::buffer::InterleavedBuffer<float> samples;
    };

    static juce::AudioBuffer<float> makeTone(int frequency)
    {
        juce::AudioBuffer<float> buffer(1, rate * sourceSeconds);
        auto *samples = buffer.getWritePointer(0);
        for (int i = 0; i < buffer.getNumSamples(); ++i)
            samples[i] = static_cast<float>(0.02 * std::sin(2.0 * std::numbers::pi * frequency * i / rate));
        return buffer;
    }
    static void writeWave(const juce::File &file, const juce::AudioBuffer<float> &tone)
    {
        juce::WavAudioFormat format;
        std::unique_ptr<juce::OutputStream> stream(file.createOutputStream().release());
        auto writer = format.createWriterFor(
            stream, juce::AudioFormatWriterOptions{}.withSampleRate(rate).withNumChannels(1).withBitsPerSample(24));
        if (!writer || !writer->writeFromAudioSampleBuffer(tone, 0, tone.getNumSamples()))
            throw std::runtime_error("could not write the test tone");
    }
    void registerMemory(const juce::File &file, const juce::AudioBuffer<float> &tone)
    {
        const auto frames = static_cast<choc::buffer::FrameCount>(tone.getNumSamples());
        auto &source = memory.emplace_back(
            MemorySource{file.getFullPathName().toStdString(), choc::buffer::InterleavedBuffer<float>(1, frames)});
        for (choc::buffer::FrameCount i = 0; i < frames; ++i)
            source.samples.getSample(0, i) = tone.getSample(0, static_cast<int>(i));
        engine.getAudioFileManager().registerMemoryBuffer(source.name, source.samples.getView(), rate);
    }

    // The engine goes first, then what it reads from.
    TemporaryFolder temporary;
    std::vector<MemorySource> memory;
    te::Engine engine;
    std::unique_ptr<te::Edit> edit;
};

// The work of variant A: always the same sums, and a tone so the block is not silent.
void playFixedWork(juce::AudioBuffer<float> &audio, std::uint64_t firstSample) noexcept
{
    for (int i = 0; i < audio.getNumSamples(); ++i)
    {
        const double seconds = static_cast<double>((firstSample + static_cast<std::uint64_t>(i)) % rate) / rate;
        double sum = 0.0;
        for (int partial = 1; partial <= 32; ++partial)
            sum += std::sin(2.0 * std::numbers::pi * 100.0 * partial * seconds);
        for (int channel = 0; channel < audio.getNumChannels(); ++channel)
            audio.setSample(channel, i, static_cast<float>(0.001 * sum));
    }
}

const char *nameOf(Blame::Who who)
{
    switch (who)
    {
    case Blame::Who::nobody:
        return "nobody";
    case Blame::Who::audioThread:
        return "audio_thread";
    case Blame::Who::worker:
        return "worker";
    case Blame::Who::unexplained:
        return "unexplained";
    }
    return "";
}

const char *text(bool value)
{
    return value ? "true" : "false";
}

template <typename Values, typename Write> void writeList(std::ostream &out, const Values &values, Write write)
{
    out << '[';
    bool first = true;
    for (const auto &value : values)
    {
        if (!std::exchange(first, false))
            out << ',';
        write(value);
    }
    out << ']';
}

void writeUse(std::ostream &out, const ThreadUse &use)
{
    out << "{\"cpu_ticks\":" << use.cpuTicks << ",\"paused_ms\":" << use.pausedMs << '}';
}

void writeResult(std::ostream &out, const ProbeOptions &options, const ProbeResult &result)
{
    const auto setup = setupOf(options.variant);
    const auto number = [&](auto value) { out << value; };
    out << "{\"variant\":\"" << setup.letter << "\",\"completed\":" << text(result.completed)
        << ",\"engine\":" << text(setup.engine) << ",\"source\":\"" << setup.source
        << "\",\"tracks\":" << (setup.engine ? options.tracks : 0) << ",\"workers\":" << result.workers
        << ",\"audio_priority\":{\"requested\":" << text(result.audioPriorityRequested)
        << ",\"active\":" << text(result.audioPriorityActive) << "},\"block_size\":" << options.blockSize
        << ",\"period_ms\":" << result.periodMs << ",\"cpu_unit\":\"" << ThreadCpu::unit()
        << "\",\"cpu_ticks_per_ms\":" << ThreadCpu::ticksPerMs() << ",\"blocks\":" << result.summary.blocks
        << ",\"silent_blocks\":" << result.summary.silentBlocks
        << ",\"cache_miss_blocks\":" << result.summary.cacheMissBlocks << ",\"missed_periods\":" << result.missedPeriods
        << ",\"histogram_edges_ms\":";
    writeList(out, BlockSummary::edgesMs, number);
    out << ",\"late_histogram\":";
    writeList(out, result.summary.late, number);
    out << ",\"duration_histogram\":";
    writeList(out, result.summary.duration, number);
    out << ",\"audio_thread\":";
    writeCountsJson(out, result.audioCounts);
    out << ",\"audio_thread_frees\":" << result.audioCounts.frees << ",\"worker_threads\":";
    writeCountsJson(out, result.workerCounts);
    out << ",\"worker_threads_frees\":" << result.workerCounts.frees << ",\"worst\":";
    writeList(out, result.summary.worst, [&](const BlockRecord &record) {
        const auto blame = blameFor(record, result.periodMs);
        out << "\n{\"block\":" << record.index << ",\"late_ms\":" << record.lateMs
            << ",\"duration_ms\":" << record.durationMs << ",\"cache_missed\":" << text(record.cacheMissed)
            << ",\"silent\":" << text(record.silent) << ",\"blame\":{\"who\":\"" << nameOf(blame.who)
            << "\",\"worker\":" << blame.worker << "},\"audio\":";
        writeUse(out, record.audio);
        out << ",\"workers\":[";
        for (int i = 0; i < record.workerCount; ++i)
        {
            if (i > 0)
                out << ',';
            writeUse(out, record.workers[static_cast<std::size_t>(i)]);
        }
        out << "]}";
    });
    out << "}\n";
}

bool parseNumber(const std::string &value, int low, int high, int &out)
{
    int parsed = 0;
    const auto *end = value.data() + value.size();
    const auto [stop, error] = std::from_chars(value.data(), end, parsed);
    if (error != std::errc() || stop != end || parsed < low || parsed > high)
        return false;
    out = parsed;
    return true;
}
} // namespace

std::optional<Variant> parseVariant(std::string_view letter) noexcept
{
    if (letter == "A")
        return Variant::fixedWork;
    if (letter == "B")
        return Variant::memorySource;
    if (letter == "C")
        return Variant::mappedSource;
    if (letter == "D")
        return Variant::noWorkers;
    if (letter == "E")
        return Variant::normalPriority;
    return std::nullopt;
}

ProbeResult runProbe(const ProbeOptions &options)
{
    initObserver();
    const auto setup = setupOf(options.variant);
    ProbeResult result;
    result.periodMs = 1000.0 * options.blockSize / rate;
    result.workers = setup.workers ? options.workers : 0;
    result.audioPriorityRequested = setup.audioPriority;

    const double ticksPerMs = ThreadCpu::ticksPerMs();
    const auto observer = std::make_unique<WorkerObserver>(result.workers, options.fault);
    BlockMeter meter;
    std::atomic<bool> measuring{false}, warm{false}, finished{false}, heardTone{false};
    {
        std::unique_ptr<EngineRig> rig;
        if (setup.engine)
            rig = std::make_unique<EngineRig>(options, result.workers, *observer);

        // Only the audio thread touches these while the device exists.
        std::uint64_t warmed = 0, measured = 0, samples = 0;
        BlockRecord record;

        PacedDeviceOptions paced;
        paced.sampleRate = rate;
        paced.blockSize = options.blockSize;
        paced.audioPriority = setup.audioPriority;
        paced.beforeStart = [&] {
            if (options.fault.place == Fault::Place::beforeBlock)
                observer->armBeforeBlock(measured, measuring && !finished);
        };
        PacedDevice device(
            paced, [&](juce::AudioBuffer<float> &audio, juce::MidiBuffer &midi, const BlockTiming &timing) {
                const bool recording = measuring && !finished;
                activeCounts = recording ? &result.audioCounts : nullptr;
                const auto ticks = ThreadCpu::currentTicks();
                observer->blockBegan(measured, recording);
                observer->causeFaultHere(Fault::Place::audioThread);
                if (rig)
                    rig->device().processBlock(audio, midi);
                else
                    playFixedWork(audio, samples);
                const auto end = Clock::now();
                const auto used = ThreadCpu::currentTicks() - ticks;
                observer->blockEnded(record);

                samples += static_cast<std::uint64_t>(options.blockSize);
                record.index = measured;
                record.lateMs = msBetween(timing.due, timing.start);
                record.durationMs = msBetween(timing.start, end);
                record.audio = {used, std::max(0.0, record.durationMs - static_cast<double>(used) / ticksPerMs)};
                record.silent = audio.getMagnitude(0, audio.getNumSamples()) < 1e-6f;
                record.cacheMissed = rig && rig->cacheMissed();
                if (recording)
                {
                    meter.record(record);
                    result.missedPeriods += static_cast<std::uint64_t>(timing.missedPeriods);
                    ++measured;
                }
                activeCounts = nullptr;

                if (recording)
                    finished = measured >= static_cast<std::uint64_t>(options.blocks) &&
                               (options.fault.kind == Fault::Kind::none || observer->faultDone);
                else
                {
                    if (!record.silent)
                        heardTone = true;
                    warm = ++warmed >= warmupBlocks && heardTone && observer->allRegistered();
                }
            });

        constexpr double patienceMs = 20000.0;
        if (pumpUntil(patienceMs, [&] { return warm.load(); }))
        {
            measuring = true;
            // On a busy machine many periods are lost, so the wait is longer than the audio.
            result.completed =
                pumpUntil(patienceMs + 4.0 * result.periodMs * options.blocks, [&] { return finished.load(); });
        }
        else
            std::cerr << "warmup not finished: " << (heardTone ? "" : "no sound, ") << observer->registeredWorkers()
                      << " of " << result.workers << " workers seen\n";
        result.audioPriorityActive = device.audioPriorityActive();
    }
    result.summary = meter.summary();
    result.workerCounts = observer->total();
    // A worker started after the warmup would have been left out of the first blocks.
    result.completed = result.completed && observer->allRegistered();
    if (observer->faultDone)
    {
        result.faultBlock = observer->faultBlock;
        result.faultWorker = observer->faultWorker;
    }
    return result;
}

int runProbeCommand(const std::vector<std::string> &arguments, std::ostream &out)
{
    ProbeOptions options;
    // As many as the app uses, unless told otherwise.
    options.workers = std::clamp(juce::SystemStats::getNumCpus() - 1, 1, BlockRecord::maxWorkers);
    std::optional<Variant> variant;
    bool valid = arguments.size() % 2 == 0;
    for (std::size_t i = 0; valid && i < arguments.size(); i += 2)
    {
        const auto &name = arguments[i];
        const auto &value = arguments[i + 1];
        if (name == "--variant")
            valid = (variant = parseVariant(value)).has_value();
        else if (name == "--blocks")
            valid = parseNumber(value, 1, 10'000'000, options.blocks);
        else if (name == "--tracks")
            valid = parseNumber(value, 1, 256, options.tracks);
        else if (name == "--workers")
            valid = parseNumber(value, 1, BlockRecord::maxWorkers, options.workers);
        else if (name == "--block-size")
            valid = parseNumber(value, 32, 4096, options.blockSize);
        else
            valid = false;
    }
    if (!valid || !variant)
    {
        std::cerr << "usage: --variant A..E [--blocks n] [--tracks n] [--workers n] [--block-size n]\n";
        return 2;
    }
    options.variant = *variant;
    try
    {
        const auto result = runProbe(options);
        writeResult(out, options, result);
        return result.completed ? 0 : 3;
    }
    catch (const std::exception &error)
    {
        std::cerr << error.what() << '\n';
        return 3;
    }
}
