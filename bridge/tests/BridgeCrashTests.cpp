#include "BridgeProcess.h"
#include "CommandBus.h"
#include "PlaybackEngine.h"

#include <catch2/catch_test_macros.hpp>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_events/juce_events.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace
{
using namespace deejai;

constexpr int kSampleRate = 48000;
constexpr int kBlockSize = 256;
constexpr int kClipSamples = kSampleRate * 4;
constexpr float kExpectedLevel = 0.25f;

void writeConstantWav(const juce::File &file, float level)
{
    juce::AudioBuffer<float> buffer(2, kClipSamples);
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < kClipSamples; ++i)
            buffer.setSample(ch, i, level);

    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> stream(file.createOutputStream().release());
    auto writer = format.createWriterFor(
        stream, juce::AudioFormatWriterOptions{}.withSampleRate(kSampleRate).withNumChannels(2).withBitsPerSample(24));
    REQUIRE(writer != nullptr);
    REQUIRE(writer->writeFromAudioSampleBuffer(buffer, 0, kClipSamples));
}

std::filesystem::path toFsPath(const juce::File &file)
{
    const auto *utf8 = file.getFullPathName().toRawUTF8();
    return std::filesystem::path(reinterpret_cast<const char8_t *>(utf8));
}

bool waitUntil(const std::function<bool()> &predicate, int timeoutMs = 5000)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (!predicate())
    {
        if (std::chrono::steady_clock::now() >= deadline)
            return false;
        juce::MessageManager::getInstance()->runDispatchLoopUntil(10);
    }
    return true;
}

bool waitWithoutMessageManager(const std::function<bool()> &predicate, int timeoutMs = 5000)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (!predicate())
    {
        if (std::chrono::steady_clock::now() >= deadline)
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return true;
}

float maxAbsDiff(const std::vector<float> &samples, float expected)
{
    float diff = 0.0f;
    for (float s : samples)
        diff = std::max(diff, std::abs(s - expected));
    return diff;
}

TEST_CASE("Killing the bridge process does not mutate CommandBus or interrupt PlaybackEngine", "[bridge][crash]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    juce::TemporaryFile wavFile{".wav"};
    writeConstantWav(wavFile.getFile(), kExpectedLevel);

    CommandBus bus;
    const Id mediaId = generateId();
    const Id trackId = generateId();
    const Id clipId = generateId();
    REQUIRE(bus.execute(ImportMediaCommand{mediaId, wavFile.getFile().getFileName().toStdString(), "sha256:bridge",
                                           kClipSamples})
                .ok);
    REQUIRE(bus.execute(AddTrackCommand{trackId, "Faixa A"}).ok);
    REQUIRE(bus.execute(CreateClipCommand{clipId, trackId, mediaId, 0.0, 0, kClipSamples}).ok);

    const auto snapshotBefore = bus.snapshot();
    const auto revisionBefore = bus.revision();
    const bool canUndoBefore = bus.canUndo();

    PlaybackEngine engine([&](const std::string &path) { return toFsPath(wavFile.getFile().getSiblingFile(path)); },
                          kBlockSize);
    engine.apply(snapshotBefore);
    engine.prepare();
    engine.play();

    std::vector<float> left(kBlockSize, 0.0f);
    std::vector<float> right(kBlockSize, 0.0f);
    // Warm up and verify audio is actively playing before starting the bridge.
    for (int block = 0; block < 16; ++block)
        engine.process(left.data(), right.data());
    REQUIRE(maxAbsDiff(left, kExpectedLevel) < 1e-3f);
    REQUIRE(maxAbsDiff(right, kExpectedLevel) < 1e-3f);

    std::atomic<bool> crashReported{false};
    std::string crashMessage;
    BridgeProcess bridge({NODE_EXECUTABLE_PATH, BRIDGE_PROCESS_SCRIPT_PATH});
    bridge.onCrash([&](const std::string &message) {
        crashMessage = message;
        crashReported.store(true);
    });

    REQUIRE(bridge.start());
    REQUIRE(bridge.isRunning());

    // Simulate an abrupt crash of the separate bridge OS process while audio keeps running.
    bridge.killForTest();
    for (int block = 0; block < 16; ++block)
    {
        engine.process(left.data(), right.data());
        REQUIRE(maxAbsDiff(left, kExpectedLevel) < 1e-3f);
        REQUIRE(maxAbsDiff(right, kExpectedLevel) < 1e-3f);
    }

    REQUIRE(waitUntil([&] { return crashReported.load(); }));
    REQUIRE_FALSE(bridge.isRunning());
    REQUIRE_FALSE(crashMessage.empty());

    // CommandBus state and audio output must remain untouched after the bridge dies.
    REQUIRE(bus.revision() == revisionBefore);
    REQUIRE(bus.snapshot() == snapshotBefore);
    REQUIRE(bus.canUndo() == canUndoBefore);

    engine.stop();
}

TEST_CASE("BridgeProcess reports bridge_crashed event and can restart cleanly", "[bridge][restart]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    BridgeProcess bridge({NODE_EXECUTABLE_PATH, BRIDGE_PROCESS_SCRIPT_PATH});

    std::atomic<bool> sawCrashEvent{false};
    std::atomic<bool> sawPong{false};
    bridge.onEvent([&](const std::string &jsonLine) {
        const auto parsed = juce::JSON::parse(juce::String::fromUTF8(jsonLine.c_str()));
        if (parsed["type"].toString() == "error" && parsed["error"]["code"].toString() == "bridge_crashed")
            sawCrashEvent.store(true);
        if (parsed["id"].toString() == "ping-after-restart" && static_cast<bool>(parsed["pong"]))
            sawPong.store(true);
    });

    REQUIRE(bridge.start());
    REQUIRE(bridge.isRunning());

    bridge.killForTest();
    REQUIRE(waitUntil([&] { return sawCrashEvent.load(); }));
    REQUIRE_FALSE(bridge.isRunning());
    const auto crash = bridge.lastCrash();
    REQUIRE(crash.has_value());
    REQUIRE(crash->code == "bridge_crashed");
    REQUIRE_FALSE(crash->message.empty());

    // Restart after crash and confirm the fresh worker process answers requests.
    REQUIRE(bridge.restart());
    REQUIRE(bridge.isRunning());
    REQUIRE_FALSE(bridge.lastCrash().has_value());
    REQUIRE(bridge.sendLine("{\"id\":\"ping-after-restart\",\"op\":\"ping\"}"));
    REQUIRE(waitUntil([&] { return sawPong.load(); }));

    bridge.stop();
    REQUIRE_FALSE(bridge.isRunning());
}

TEST_CASE("BridgeProcess start and restart from crash callback without MessageManager fail fast", "[bridge][crash]")
{
    REQUIRE(juce::MessageManager::getInstanceWithoutCreating() == nullptr);
    auto bridge =
        std::make_unique<BridgeProcess>(BridgeProcessConfig{NODE_EXECUTABLE_PATH, BRIDGE_PROCESS_SCRIPT_PATH});

    std::atomic<bool> callbackDone{false};
    std::atomic<bool> startResult{true};
    std::atomic<bool> restartResult{true};
    std::atomic<long long> elapsedMs{-1};
    std::atomic<bool> crashKept{false};

    bridge->onCrash([&](const std::string &) {
        const auto begin = std::chrono::steady_clock::now();
        startResult.store(bridge->start());
        restartResult.store(bridge->restart());
        elapsedMs.store(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin).count());
        crashKept.store(bridge->lastCrash().has_value());
        callbackDone.store(true);
    });

    REQUIRE(bridge->start());
    REQUIRE(bridge->isRunning());
    bridge->killForTest();

    const bool returned = waitWithoutMessageManager([&] { return callbackDone.load(); });
    if (!returned)
    {
        // Destroying the bridge after the monitor thread was killed by stopThread would deadlock on its lock.
        bridge.release();
        FAIL("start() and restart() did not return from the crash callback");
    }
    REQUIRE_FALSE(startResult.load());
    REQUIRE_FALSE(restartResult.load());
    REQUIRE(elapsedMs.load() >= 0);
    REQUIRE(elapsedMs.load() < 500);
    REQUIRE(crashKept.load());
    REQUIRE_FALSE(bridge->isRunning());

    REQUIRE(bridge->restart());
    REQUIRE(bridge->isRunning());
    REQUIRE_FALSE(bridge->lastCrash().has_value());

    bridge->stop();
    REQUIRE_FALSE(bridge->isRunning());
    bridge.reset();
}

TEST_CASE("BridgeProcess stop from crash callback without MessageManager returns promptly", "[bridge][crash]")
{
    REQUIRE(juce::MessageManager::getInstanceWithoutCreating() == nullptr);
    auto bridge =
        std::make_unique<BridgeProcess>(BridgeProcessConfig{NODE_EXECUTABLE_PATH, BRIDGE_PROCESS_SCRIPT_PATH});

    std::atomic<bool> callbackDone{false};
    std::atomic<long long> elapsedMs{-1};

    bridge->onCrash([&](const std::string &) {
        const auto begin = std::chrono::steady_clock::now();
        bridge->stop();
        elapsedMs.store(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin).count());
        callbackDone.store(true);
    });

    REQUIRE(bridge->start());
    REQUIRE(bridge->isRunning());
    bridge->killForTest();

    const bool returned = waitWithoutMessageManager([&] { return callbackDone.load(); });
    if (!returned)
    {
        // Destroying the bridge after the monitor thread was killed by stopThread would deadlock on its lock.
        bridge.release();
        FAIL("stop() did not return from the crash callback");
    }
    REQUIRE(elapsedMs.load() >= 0);
    REQUIRE(elapsedMs.load() < 500);
    REQUIRE_FALSE(bridge->isRunning());

    REQUIRE(bridge->restart());
    REQUIRE(bridge->isRunning());
    REQUIRE_FALSE(bridge->lastCrash().has_value());

    bridge->stop();
    REQUIRE_FALSE(bridge->isRunning());
    bridge.reset();
}
} // namespace
