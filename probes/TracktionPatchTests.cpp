// Deterministic regression tests for the patches of third_party/tracktion/patches, without real-time deadlines.
// 0001 uses a SmartThumbnail spy to observe AudioFileManager::releaseFile() directly.
// 0003 makes a block arrive in the middle of a change of graph.
// 0004 verifies that AudioFileManager creates its thumbnail cache and thread only on demand.
// 0005 has a worker that takes nodes while the block is still being queued, as one paused by the system does.
#include <algorithm>
#include <array>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <numbers>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <tracktion_engine/tracktion_engine.h>
#include <tracktion_graph/tracktion_graph.h>
#include <utility>
#include <vector>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <tlhelp32.h>
#endif

namespace te = tracktion;

namespace
{
constexpr int sampleRate = 48000;
constexpr int timeoutMs = 5000;

struct TestBehaviour final : te::EngineBehaviour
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

struct TestStorage final : te::PropertyStorage
{
    explicit TestStorage(juce::File f) : te::PropertyStorage("deejai_tracktion_patch_tests"), folder(std::move(f))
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

struct SpyThumbnail final : juce::AudioThumbnailBase
{
    int clearCount = 0;

    void clear() override
    {
        ++clearCount;
    }
    bool setSource(juce::InputSource *) override
    {
        return false;
    }
    void setReader(juce::AudioFormatReader *, juce::int64) override
    {
    }
    bool loadFrom(juce::InputStream &) override
    {
        return false;
    }
    void saveTo(juce::OutputStream &) const override
    {
    }
    int getNumChannels() const noexcept override
    {
        return 1;
    }
    double getTotalLength() const noexcept override
    {
        return 0.0;
    }
    bool isFullyLoaded() const noexcept override
    {
        return true;
    }
    juce::int64 getNumSamplesFinished() const noexcept override
    {
        return 0;
    }
    float getApproximatePeak() const override
    {
        return 0.0f;
    }
    void getApproximateMinMax(double, double, int, float &minVal, float &maxVal) const noexcept override
    {
        minVal = 0.0f;
        maxVal = 0.0f;
    }
    juce::int64 getHashCode() const override
    {
        return 0;
    }
    void reset(int, double, juce::int64) override
    {
    }
    void addBlock(juce::int64, const juce::AudioBuffer<float> &, int, int) override
    {
    }
    void drawChannel(juce::Graphics &, const juce::Rectangle<int> &, double, double, int, float) override
    {
    }
    void drawChannels(juce::Graphics &, const juce::Rectangle<int> &, double, double, float) override
    {
    }
};

void writeToneWav(const juce::File &file, int seconds, double frequency)
{
    juce::AudioBuffer<float> buffer(1, sampleRate * seconds);
    for (int i = 0; i < buffer.getNumSamples(); ++i)
        buffer.setSample(0, i,
                         static_cast<float>(0.02 * std::sin(2.0 * std::numbers::pi * frequency * i / sampleRate)));

    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> stream(file.createOutputStream().release());
    auto writer = format.createWriterFor(
        stream, juce::AudioFormatWriterOptions{}.withSampleRate(sampleRate).withNumChannels(1).withBitsPerSample(24));
    if (!writer || !writer->writeFromAudioSampleBuffer(buffer, 0, buffer.getNumSamples()))
        throw std::runtime_error("failed to write test WAV file");
}

template <typename Predicate> bool pumpUntil(Predicate &&predicate, int maxMs = timeoutMs)
{
    const auto start = std::chrono::steady_clock::now();
    while (!predicate())
    {
        const auto elapsed =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        if (elapsed >= maxMs)
            return false;
        juce::MessageManager::getInstance()->runDispatchLoopUntil(10);
    }
    return true;
}

struct PatchFixture
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    juce::File folder;
    juce::File wavFile;
    std::unique_ptr<te::Engine> engine;
    std::unique_ptr<te::Edit> edit;
    te::AudioTrack *track = nullptr;
    juce::Component dummyComponent;

    PatchFixture()
    {
        folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
                     .getChildFile("deejai_tracktion_patch_" + juce::Uuid().toDashedString());
        folder.createDirectory();
        wavFile = folder.getChildFile("tone.wav");
        writeToneWav(wavFile, 4, 220.0);

        te::SmartThumbnail::setEnabled(false);
        engine = std::make_unique<te::Engine>(std::make_unique<TestStorage>(folder), nullptr,
                                              std::make_unique<TestBehaviour>());
        auto &hosted = engine->getDeviceManager().getHostedAudioDeviceInterface();
        te::HostedAudioDeviceInterface::Parameters params;
        params.sampleRate = sampleRate;
        params.blockSize = 256;
        params.useMidiDevices = false;
        params.inputChannels = 0;
        params.outputChannels = 2;
        hosted.initialise(params);
        hosted.prepareToPlay(sampleRate, 256);

        edit = te::createEmptyEdit(*engine, folder.getChildFile("patch.tracktionedit"));
        edit->playInStopEnabled = false;
        edit->ensureNumberOfAudioTracks(1);
        track = te::getAudioTracks(*edit)[0];
        track->getOutput().setOutputToDefaultDevice(false);

        if (auto *out = engine->getDeviceManager().getDefaultWaveOutDevice())
            engine->getDeviceManager().setDeviceEnabled(*out, true);
        edit->getTransport().ensureContextAllocated(true);
    }

    ~PatchFixture()
    {
        if (edit)
            edit->getTransport().stop(false, false);
        edit.reset();
        engine.reset();
        folder.deleteRecursively();
    }

    te::AudioFileCache::Reader::Ptr warmReader(const te::AudioFile &audioFile) const
    {
        auto &cache = engine->getAudioFileManager().cache;
        auto reader = cache.createReader(audioFile);
        REQUIRE(reader != nullptr);
        juce::AudioBuffer<float> buf(1, 64);
        const auto ch = te::ChannelConfiguration::mono();
        REQUIRE(reader->readSamples(64, buf, ch, 0, ch, timeoutMs));
        REQUIRE(cache.hasMappedReader(audioFile, 0));
        return reader;
    }

    // AudioClipBase::changed() starts a 600 ms timer; beginRenderingNewProxyIfNeeded()
    // shortens a running timer to 1 ms. AudioClipBase::timerCallback() always calls
    // Selectable::changed() after checkFileForChanges()/releaseFile(), so waiting on
    // a SelectableListener proves the callback actually ran even under heavy CPU load.
    static void flushProxyTimer(te::AudioClipBase &clip, int maxWaitMs = timeoutMs)
    {
        struct Listener final : te::SelectableListener
        {
            te::AudioClipBase &target;
            bool changed = false;

            explicit Listener(te::AudioClipBase &c) : target(c)
            {
                target.addSelectableListener(this);
            }
            ~Listener() override
            {
                target.removeSelectableListener(this);
            }
            void selectableObjectChanged(te::Selectable *) override
            {
                changed = true;
            }
            void selectableObjectAboutToBeDeleted(te::Selectable *) override
            {
            }
        };

        Listener listener(clip);
        clip.cancelAnyPendingUpdates();
        clip.beginRenderingNewProxyIfNeeded();
        REQUIRE(pumpUntil([&] { return listener.changed; }, maxWaitMs));
    }

    // Move once and flush the proxy timer so AudioClipBase::lastProxy equals the current playback file.
    void settleClipProxy(te::WaveAudioClip &clip, double settleStartSeconds, int maxWaitMs = timeoutMs)
    {
        clip.setStart(te::TimePosition::fromSeconds(settleStartSeconds), false, true);
        flushProxyTimer(clip, maxWaitMs);
    }

    // SmartThumbnail starts an initial timer that calls audioFileChanged() -> clear().
    // Wait for that initial tick so subsequent clearCount checks only observe releaseFile() calls.
    std::unique_ptr<te::SmartThumbnail> makeSettledSpy(const te::AudioFile &file, SpyThumbnail *&outSpy)
    {
        auto spyOwned = std::make_unique<SpyThumbnail>();
        outSpy = spyOwned.get();
        auto thumb =
            std::make_unique<te::SmartThumbnail>(*engine, file, dummyComponent, edit.get(), std::move(spyOwned));
        REQUIRE(pumpUntil([&] { return outSpy->clearCount > 0; }));
        outSpy->clearCount = 0;
        return thumb;
    }
};
} // namespace

TEST_CASE("Moving a clip sharing a source file does not release the cache", "[tracktion][patch0001]")
{
    PatchFixture fx;
    const auto len = te::TimeDuration::fromSeconds(4.0);
    auto playingClip = fx.track->insertWaveClip("playing", fx.wavFile, {{te::TimePosition(), len}, {}}, false);
    auto otherClip =
        fx.track->insertWaveClip("other", fx.wavFile, {{te::TimePosition::fromSeconds(10.0), len}, {}}, false);
    REQUIRE(playingClip != nullptr);
    REQUIRE(otherClip != nullptr);
    REQUIRE(playingClip->canUseProxy());
    REQUIRE(otherClip->canUseProxy());

    const te::AudioFile sourceFile(*fx.engine, fx.wavFile);
    REQUIRE(playingClip->getPlaybackFile() == sourceFile);
    REQUIRE(otherClip->getPlaybackFile() == sourceFile);

    fx.settleClipProxy(*otherClip, 11.0);
    auto reader = fx.warmReader(sourceFile);

    SpyThumbnail *spy = nullptr;
    auto thumb = fx.makeSettledSpy(sourceFile, spy);

    fx.edit->getTransport().setPosition(te::TimePosition::fromSeconds(0.5));
    fx.edit->getTransport().play(false);

    otherClip->setStart(te::TimePosition::fromSeconds(12.0), false, true);
    PatchFixture::flushProxyTimer(*otherClip);

    CHECK(spy->clearCount == 0);
    CHECK(fx.engine->getAudioFileManager().cache.hasMappedReader(sourceFile, 0));
}

TEST_CASE("Splitting a clip sharing a source file does not release the cache", "[tracktion][patch0001]")
{
    PatchFixture fx;
    const auto len = te::TimeDuration::fromSeconds(4.0);
    auto playingClip = fx.track->insertWaveClip("playing", fx.wavFile, {{te::TimePosition(), len}, {}}, false);
    auto otherClip =
        fx.track->insertWaveClip("other", fx.wavFile, {{te::TimePosition::fromSeconds(10.0), len}, {}}, false);
    REQUIRE(playingClip != nullptr);
    REQUIRE(otherClip != nullptr);

    const te::AudioFile sourceFile(*fx.engine, fx.wavFile);
    fx.settleClipProxy(*otherClip, 11.0);
    auto reader = fx.warmReader(sourceFile);

    SpyThumbnail *spy = nullptr;
    auto thumb = fx.makeSettledSpy(sourceFile, spy);

    fx.edit->getTransport().setPosition(te::TimePosition::fromSeconds(0.5));
    fx.edit->getTransport().play(false);

    auto *tail = fx.track->splitClip(*otherClip, te::TimePosition::fromSeconds(13.0));
    REQUIRE(tail != nullptr);
    PatchFixture::flushProxyTimer(*otherClip);

    CHECK(spy->clearCount == 0);
    CHECK(fx.engine->getAudioFileManager().cache.hasMappedReader(sourceFile, 0));
}

TEST_CASE("Replacing a file on disk still invalidates the cache", "[tracktion][patch0001]")
{
    PatchFixture fx;
    const auto len = te::TimeDuration::fromSeconds(4.0);
    auto clip = fx.track->insertWaveClip("clip", fx.wavFile, {{te::TimePosition(), len}, {}}, false);
    REQUIRE(clip != nullptr);

    const te::AudioFile sourceFile(*fx.engine, fx.wavFile);
    fx.settleClipProxy(*clip, 1.0);
    REQUIRE(sourceFile.getInfo().lengthInSamples == 4 * sampleRate);

    // Release any mapped handle before settling the spy so Windows allows replacing the file
    // in place without arming the spy's own 400 ms timer before we trigger the clip move.
    fx.engine->getAudioFileManager().releaseFile(sourceFile);

    // Create and settle the spy before replacing the file so nothing pumps the message loop
    // between moveFileTo() and moving the clip.
    SpyThumbnail *spy = nullptr;
    auto thumb = fx.makeSettledSpy(sourceFile, spy);

    const auto oldTime = fx.wavFile.getLastModificationTime();
    const auto replacement = fx.folder.getChildFile("replacement.wav");
    writeToneWav(replacement, 2, 440.0);
    REQUIRE(replacement.setLastModificationTime(oldTime + juce::RelativeTime::seconds(5.0)));

    REQUIRE(replacement.moveFileTo(fx.wavFile));
    REQUIRE(sourceFile.getInfo().lengthInSamples == 4 * sampleRate);

    clip->setStart(te::TimePosition::fromSeconds(2.0), false, true);
    PatchFixture::flushProxyTimer(*clip);

    CHECK(spy->clearCount > 0);
    // With patch 0001, checkFileForChanges() updates AudioFileInfo synchronously; without it,
    // SmartThumbnail::releaseFile() triggers checkFileForChanges() on its 400 ms timer.
    CHECK(pumpUntil([&] { return sourceFile.getInfo().lengthInSamples == 2 * sampleRate; }));
}

TEST_CASE("Moving a time-stretched clip does not release its proxy cache", "[tracktion][patch0001]")
{
    PatchFixture fx;
    const auto len = te::TimeDuration::fromSeconds(2.0);
    auto clip = fx.track->insertWaveClip("stretched", fx.wavFile, {{te::TimePosition(), len}, {}}, false);
    REQUIRE(clip != nullptr);
    clip->setTimeStretchMode(te::TimeStretcher::soundtouchBetter);
    clip->setSpeedRatio(1.25);

    const te::AudioFile sourceFile(*fx.engine, fx.wavFile);
    const te::AudioFile proxyFile = clip->getPlaybackFile();
    REQUIRE(proxyFile != sourceFile);

    fx.settleClipProxy(*clip, 1.0, 10000);
    const bool proxyReady = pumpUntil(
        [&] {
            return proxyFile.getFile().existsAsFile() && proxyFile.isValid() &&
                   !fx.engine->getAudioFileManager().proxyGenerator.isProxyBeingGenerated(proxyFile);
        },
        10000);
    REQUIRE(proxyReady);
    // Drain any async checkFileForChangesAsync posted by ProxyGeneratorJob before resetting the spy.
    fx.engine->getAudioFileManager().checkFileForChanges(proxyFile);
    juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
    auto reader = fx.warmReader(proxyFile);

    SpyThumbnail *spy = nullptr;
    auto thumb = fx.makeSettledSpy(proxyFile, spy);

    fx.edit->getTransport().setPosition(te::TimePosition::fromSeconds(1.2));
    fx.edit->getTransport().play(false);

    clip->setStart(te::TimePosition::fromSeconds(2.0), false, true);
    PatchFixture::flushProxyTimer(*clip);

    CHECK(spy->clearCount == 0);
    CHECK(fx.engine->getAudioFileManager().cache.hasMappedReader(proxyFile, 0));
}

namespace
{
using Player = tracktion::graph::LockFreeMultiThreadedNodePlayer;

// Calls back while the player holds its lock. It starts no threads, so the caller of process() does all the work.
struct WatchedPool final : Player::ThreadPool
{
    const std::function<void()> &locked;
    WatchedPool(Player &p, const std::function<void()> &callback) : ThreadPool(p), locked(callback)
    {
    }
    void createThreads(size_t, juce::AudioWorkgroup) override
    {
        resetExitSignal();
        locked();
    }
    void clearThreads() override
    {
        signalShouldExit();
    }
    void signalOne() override
    {
    }
    void signal(int) override
    {
    }
    void signalAll() override
    {
    }
    void waitForFinalNode() override
    {
    }
};

// The same value in every sample, so that a lost block shows up as silence.
struct LevelNode final : tracktion::graph::Node
{
    const float level;
    const std::function<void()> &preparing;
    LevelNode(float value, const std::function<void()> &callback) : level(value), preparing(callback)
    {
    }
    tracktion::graph::NodeProperties getNodeProperties() override
    {
        tracktion::graph::NodeProperties properties;
        properties.hasAudio = true;
        properties.numberOfChannels = 1;
        return properties;
    }
    void prepareToPlay(const tracktion::graph::PlaybackInitialisationInfo &) override
    {
        preparing();
    }
    bool isReadyToProcess() override
    {
        return true;
    }
    void process(ProcessContext &context) override
    {
        choc::buffer::setAllSamples(context.buffers.audio, [this] { return level; });
    }
};
} // namespace

TEST_CASE("A block that arrives while the graph changes is not lost", "[tracktion][patch0003]")
{
    const size_t threads = GENERATE(0, 2);
    CAPTURE(threads);
    std::function<void()> arrival = [] {};
    Player player([&](Player &p) { return std::make_unique<WatchedPool>(p, arrival); });
    player.setNumThreads(threads);

    std::int64_t played = 0;
    const auto nextBlock = [&] {
        constexpr int frames = 64;
        std::array<float, frames> samples{};
        float *channels[]{samples.data()};
        te::MidiMessageArray midi;
        player.process({frames,
                        juce::Range<std::int64_t>::withStartAndLength(played, frames),
                        {choc::buffer::createChannelArrayView(channels, 1, frames), midi}});
        played += frames;
        return samples;
    };
    const auto allEqual = [](const auto &samples, float level) {
        return std::ranges::all_of(samples, [&](float sample) { return sample == level; });
    };

    player.setNode(std::make_unique<LevelNode>(1.0f, arrival), sampleRate, 256);
    REQUIRE(allEqual(nextBlock(), 1.0f));
    for (int change = 1; change < 4; ++change)
    {
        // The old graph plays until the new one is ready.
        int arrived = 0, lost = 0;
        arrival = [&] {
            ++arrived;
            lost += !allEqual(nextBlock(), float(change));
        };
        player.setNode(std::make_unique<LevelNode>(float(change + 1), arrival), sampleRate, 256);
        arrival = [] {};
        CHECK(arrived > 0);
        CHECK(lost == 0);
        CHECK(allEqual(nextBlock(), float(change + 1)));
    }
    player.clearNode();
}

namespace
{
// A worker looks at the number of queued nodes and then takes one. If the system pauses it in between, it takes one of
// a later block, maybe while that block is still being queued. This does only the second half, so it is always late.
void takeOneLate(Player &, Player::ThreadPool &);

// The player keeps all this private, but an explicit instantiation may name private members.
template <auto queuedCount, auto processNode, auto currentGraph> struct LateWorker
{
    friend void takeOneLate(Player &player, Player::ThreadPool &pool)
    {
        auto *graph = (pool.*currentGraph).load();
        tracktion::graph::Node *node = nullptr;
        if (graph == nullptr || !graph->nodesReadyToBeProcessed->try_dequeue(node))
            return;
        --(player.*queuedCount);
        (player.*processNode)(*graph, *node);
    }
};
template struct LateWorker<&Player::numNodesQueued, &Player::processNode, &Player::ThreadPool::currentPreparedNode>;

struct LatePool final : Player::ThreadPool
{
    std::thread thread;
    using ThreadPool::ThreadPool;
    void createThreads(size_t, juce::AudioWorkgroup) override
    {
        resetExitSignal();
        thread = std::thread([this] {
            while (!shouldExit())
                takeOneLate(player, *this);
        });
    }
    void clearThreads() override
    {
        signalShouldExit();
        if (thread.joinable())
            thread.join();
    }
    void signalOne() override
    {
    }
    void signal(int) override
    {
    }
    void signalAll() override
    {
    }
    void waitForFinalNode() override
    {
        std::this_thread::yield();
    }
};

// Counts how many times it was processed.
struct CountingNode final : tracktion::graph::Node
{
    const std::vector<tracktion::graph::Node *> inputs;
    std::atomic<int> &count;
    CountingNode(std::vector<tracktion::graph::Node *> nodes, std::atomic<int> &counter)
        : inputs(std::move(nodes)), count(counter)
    {
    }
    tracktion::graph::NodeProperties getNodeProperties() override
    {
        tracktion::graph::NodeProperties properties;
        properties.hasAudio = true;
        properties.numberOfChannels = 1;
        return properties;
    }
    std::vector<tracktion::graph::Node *> getDirectInputNodes() override
    {
        return inputs;
    }
    bool isReadyToProcess() override
    {
        return std::ranges::all_of(inputs, [](auto *node) { return node->hasProcessed(); });
    }
    void process(ProcessContext &) override
    {
        ++count;
    }
};
} // namespace

TEST_CASE("A worker that is late from the previous block does not make a node be processed twice",
          "[tracktion][patch0005]")
{
    constexpr int tracks = 32, blocks = 5000;
    // Each track is a source and an effect, like a clip with a plugin. They have to outlive the player.
    std::array<std::atomic<int>, 2 * tracks + 1> counts{};
    std::vector<std::unique_ptr<CountingNode>> nodes;
    std::vector<tracktion::graph::Node *> effects;
    for (std::size_t track = 0; track < tracks; ++track)
    {
        nodes.push_back(std::make_unique<CountingNode>(std::vector<tracktion::graph::Node *>{}, counts[2 * track]));
        nodes.push_back(std::make_unique<CountingNode>(std::vector<tracktion::graph::Node *>{nodes.back().get()},
                                                       counts[2 * track + 1]));
        effects.push_back(nodes.back().get());
    }
    Player player([](Player &p) { return std::make_unique<LatePool>(p); });
    player.setNumThreads(1);
    player.setNode(std::make_unique<CountingNode>(effects, counts.back()), sampleRate, 64);

    int played = 0;
    bool once = true;
    while (once && played < blocks)
    {
        std::array<float, 64> samples{};
        float *channels[]{samples.data()};
        te::MidiMessageArray midi;
        player.process({64,
                        juce::Range<std::int64_t>::withStartAndLength(std::int64_t(played) * 64, 64),
                        {choc::buffer::createChannelArrayView(channels, 1, 64), midi}});
        ++played;
        once = std::ranges::all_of(counts, [&](const auto &count) { return count == played; });
    }
    player.clearNode();
    CAPTURE(played);
    CHECK(once);
}

namespace
{
#if defined(_WIN32)
std::set<std::uintptr_t> currentProcessThreadIds()
{
    std::set<std::uintptr_t> ids;
    const DWORD self = ::GetCurrentProcessId();
    const HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return ids;
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    if (::Thread32First(snapshot, &entry))
    {
        do
        {
            if (entry.th32OwnerProcessID == self)
                ids.insert(static_cast<std::uintptr_t>(entry.th32ThreadID));
        } while (::Thread32Next(snapshot, &entry));
    }
    ::CloseHandle(snapshot);
    return ids;
}
#else
std::set<std::string> currentProcessThreadNames()
{
    std::set<std::string> names;
    std::error_code ec;
    for (const auto &entry : std::filesystem::directory_iterator("/proc/self/task", ec))
    {
        std::ifstream file(entry.path() / "comm");
        std::string name;
        if (std::getline(file, name))
            names.insert(std::move(name));
    }
    return names;
}
#endif
} // namespace

TEST_CASE("Creating the engine does not start the thumbnail cache thread until requested", "[tracktion][patch0004]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
                            .getChildFile("deejai_tracktion_patch0004_" + juce::Uuid().toDashedString());
    REQUIRE(folder.createDirectory());
    const auto wavFile = folder.getChildFile("tone.wav");
    writeToneWav(wavFile, 1, 220.0);

    {
        te::Engine engine(std::make_unique<TestStorage>(folder), nullptr, std::make_unique<TestBehaviour>());
        auto &manager = engine.getAudioFileManager();
        const te::AudioFile source(engine, wavFile);
        manager.forceFileUpdate(source);
        manager.checkFileForChanges(source);

#if defined(_WIN32)
        const auto before = currentProcessThreadIds();
#else
        // Give any thread started during Engine construction time to publish its OS name.
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        const auto before = currentProcessThreadNames();
#endif

        juce::AudioThumbnailCache *fromWorker = nullptr;
        juce::AudioThumbnailCache *fromMessage = nullptr;
        std::thread worker([&] { fromWorker = &manager.getAudioThumbnailCache(); });
        fromMessage = &manager.getAudioThumbnailCache();
        worker.join();

        REQUIRE(fromMessage != nullptr);
        REQUIRE(fromWorker == fromMessage);
        auto &thumbThread = fromMessage->getTimeSliceThread();
        REQUIRE(thumbThread.isThreadRunning());
#if defined(_WIN32)
        const auto thumbTid = reinterpret_cast<std::uintptr_t>(thumbThread.getThreadId());
        REQUIRE(thumbTid != 0);
        CHECK_FALSE(before.contains(thumbTid));
#else
        const auto thumbName = thumbThread.getThreadName().substring(0, 15).toStdString();
        CHECK_FALSE(before.contains(thumbName));
#endif
    }

    folder.deleteRecursively();
}

TEST_CASE("Creating and destroying the engine repeatedly never kills a thread by force", "[tracktion][patch0004]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    struct KillLogger final : juce::Logger
    {
        std::mutex mutex;
        int forcedKills = 0;
        void logMessage(const juce::String &message) override
        {
            if (message.containsIgnoreCase("killing thread by force"))
            {
                const std::scoped_lock lock(mutex);
                ++forcedKills;
            }
        }
    } logger;

    juce::Logger::setCurrentLogger(&logger);
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
                            .getChildFile("deejai_tracktion_patch0004_loop_" + juce::Uuid().toDashedString());
    REQUIRE(folder.createDirectory());

    for (int i = 0; i < 5; ++i)
    {
        te::Engine engine(std::make_unique<TestStorage>(folder), nullptr, std::make_unique<TestBehaviour>());
        juce::MessageManager::getInstance()->runDispatchLoopUntil(1);
    }

    juce::Logger::setCurrentLogger(nullptr);
    folder.deleteRecursively();
    CHECK(logger.forcedKills == 0);
}
