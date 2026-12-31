// Tests for AudioOutput device selection, AudioMirrorTap, and CueOutput (headphone cue).
#include "AudioOutput.h"
#include "CommandBus.h"
#include "CueOutput.h"
#include "Observe.h"
#include "PlaybackFixture.h"
#include "PlaybackSession.h"
#include "TestDevice.h"
#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <juce_audio_formats/juce_audio_formats.h>
#include <memory>
#include <string>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::playback_test;

struct MultiTestDeviceType final : juce::AudioIODeviceType
{
    MultiTestDeviceType() : AudioIODeviceType("MultiTest")
    {
    }

    juce::StringArray names{"Speakers", "Headphones", "B"};
    int defaultIndex = 0;
    int channels = 2;

    void scanForDevices() override
    {
    }
    juce::StringArray getDeviceNames(bool input) const override
    {
        return input ? juce::StringArray{} : names;
    }
    int getDefaultDeviceIndex(bool input) const override
    {
        return input || names.isEmpty() ? -1 : defaultIndex;
    }
    int getIndexOfDevice(juce::AudioIODevice *device, bool input) const override
    {
        return device ? getDeviceNames(input).indexOf(device->getName()) : -1;
    }
    bool hasSeparateInputsAndOutputs() const override
    {
        return true;
    }
    juce::AudioIODevice *createDevice(const juce::String &name, const juce::String &) override
    {
        return names.contains(name) ? new TestDevice(name, channels) : nullptr;
    }
};

struct MultiTestManager final : juce::AudioDeviceManager
{
    MultiTestDeviceType *type = nullptr;
    void createAudioDeviceTypes(juce::OwnedArray<juce::AudioIODeviceType> &types) override
    {
        type = new MultiTestDeviceType;
        types.add(type);
    }
    TestDevice &device()
    {
        auto *d = dynamic_cast<TestDevice *>(getCurrentAudioDevice());
        REQUIRE(d != nullptr);
        return *d;
    }
};

void writeTwoSectionWav(const juce::File &file, int sampleRate, float firstLevel, float secondLevel)
{
    const int total = sampleRate * 2;
    juce::AudioBuffer<float> audio(2, total);
    std::fill_n(audio.getWritePointer(0), sampleRate, firstLevel);
    std::fill_n(audio.getWritePointer(1), sampleRate, firstLevel * 0.5f);
    std::fill_n(audio.getWritePointer(0) + sampleRate, sampleRate, secondLevel);
    std::fill_n(audio.getWritePointer(1) + sampleRate, sampleRate, secondLevel * 0.5f);
    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> stream(file.createOutputStream().release());
    REQUIRE(stream);
    auto writer = format.createWriterFor(
        stream, juce::AudioFormatWriterOptions{}.withSampleRate(sampleRate).withNumChannels(2).withBitsPerSample(24));
    REQUIRE(writer);
    REQUIRE(writer->writeFromAudioSampleBuffer(audio, 0, total));
}

void writeFlatWav(const juce::File &file, float leftVal, float rightVal)
{
    juce::AudioBuffer<float> audio(2, length);
    std::fill_n(audio.getWritePointer(0), length, leftVal);
    std::fill_n(audio.getWritePointer(1), length, rightVal);
    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> stream(file.createOutputStream().release());
    REQUIRE(stream);
    auto writer = format.createWriterFor(
        stream, juce::AudioFormatWriterOptions{}.withSampleRate(rate).withNumChannels(2).withBitsPerSample(24));
    REQUIRE(writer);
    REQUIRE(writer->writeFromAudioSampleBuffer(audio, 0, length));
}

TEST_CASE("AudioMirrorTap handles lock-free SPSC write, read, mono, wrap-around, and discard", "[cueTap]")
{
    AudioMirrorTap tap;
    std::vector<float> inL(64, 0.4f), inR(64, -0.2f);
    std::vector<float> outL(64, 0.0f), outR(64, 0.0f);

    // Disabled by default: writes are ignored.
    tap.write(inL.data(), inR.data(), 64);
    CHECK(tap.available() == 0);

    tap.setEnabled(true);
    tap.write(inL.data(), inR.data(), 64);
    CHECK(tap.available() == 64);
    CHECK(tap.read(outL.data(), outR.data(), 64) == 64);
    CHECK(tap.available() == 0);
    CHECK(outL.front() == 0.4f);
    CHECK(outR.back() == -0.2f);

    // Mono write duplicates left into right.
    tap.write(inL.data(), nullptr, 16);
    CHECK(tap.read(outL.data(), outR.data(), 16) == 16);
    CHECK(outL[0] == 0.4f);
    CHECK(outR[0] == 0.4f);

    // Wrap-around past kCapacity (8192).
    const int chunk = 2048;
    std::vector<float> rampL(chunk), rampR(chunk), readL(chunk), readR(chunk);
    for (int iter = 0; iter < 6; ++iter)
    {
        for (int i = 0; i < chunk; ++i)
        {
            rampL[i] = static_cast<float>(iter * chunk + i);
            rampR[i] = -rampL[i];
        }
        tap.write(rampL.data(), rampR.data(), chunk);
        REQUIRE(tap.read(readL.data(), readR.data(), chunk) == chunk);
        CHECK(readL[0] == rampL[0]);
        CHECK(readL[chunk - 1] == rampL[chunk - 1]);
        CHECK(readR[chunk - 1] == rampR[chunk - 1]);
    }

    // Backpressure when full + discard.
    std::vector<float> big(AudioMirrorTap::kCapacity, 0.75f);
    tap.write(big.data(), big.data(), static_cast<int>(AudioMirrorTap::kCapacity));
    CHECK(tap.available() == AudioMirrorTap::kCapacity);
    tap.write(inL.data(), inR.data(), 64);
    CHECK(tap.available() == AudioMirrorTap::kCapacity);
    tap.discard(1000);
    CHECK(tap.available() == AudioMirrorTap::kCapacity - 1000);
}

TEST_CASE_METHOD(Fixture, "AudioOutput lists devices, selects named devices, and returns to default", "[cueDevices]")
{
    writeFlatWav(file.getFile(), 0.5f, 0.25f);
    engine.apply(project);
    MultiTestManager manager;
    AudioOutput output(engine, manager);
    REQUIRE(output.openDefault());
    CHECK(output.currentDevice().empty());
    CHECK(manager.device().getName() == "Speakers");

    const auto devices = output.outputDevices();
    REQUIRE(devices.size() == 3);
    CHECK(devices[0] == "Speakers");
    CHECK(devices[1] == "Headphones");
    CHECK(devices[2] == "B");

    CHECK(output.setDevice("Headphones"));
    CHECK(output.currentDevice() == "Headphones");
    CHECK(manager.device().getName() == "Headphones");
    CHECK(manager.device().hz == 48000.0);

    // "B" only supports 44.1 kHz, verifying native rate fallback on named device.
    CHECK(output.setDevice("B"));
    CHECK(output.currentDevice() == "B");
    CHECK(manager.device().getName() == "B");
    CHECK(manager.device().hz == 44100.0);

    // Unknown device fails without losing the active configured device.
    CHECK_FALSE(output.setDevice("Nonexistent USB"));
    CHECK(output.currentDevice() == "B");

    // Empty string returns to system default.
    CHECK(output.setDevice(""));
    CHECK(output.currentDevice().empty());
    CHECK(manager.device().getName() == "Speakers");
}

TEST_CASE_METHOD(Fixture, "CueOutput mirrors main output, switches to silent, applies gain, and resamples",
                 "[cueMirror]")
{
    initObserver();
    writeFlatWav(file.getFile(), 0.6f, 0.3f);
    engine.apply(project);

    MultiTestManager mainManager;
    AudioOutput mainOut(engine, mainManager);
    REQUIRE(mainOut.openDefault());
    engine.play();
    REQUIRE(waitUntil([&] { return mainManager.device().deliver(block).getMagnitude(0, block) > 0.3f; }));
    // Stabilize main output past any fade-in.
    for (int i = 0; i < 8; ++i)
        mainManager.device().deliver(block);

    auto cueMgr = std::make_unique<MultiTestManager>();
    auto *cueMgrPtr = cueMgr.get();
    CueOutput cue(std::move(cueMgr), &mainOut.mirrorTap());
    CHECK_FALSE(cue.isOpen());
    CHECK(cue.currentDevice().empty());

    REQUIRE(cue.setDevice("Headphones"));
    CHECK(cue.isOpen());
    CHECK(cue.currentDevice() == "Headphones");
    CHECK(cue.idleMode() == CueIdleMode::Mirror);
    CHECK(mainOut.mirrorTap().isEnabled());

    // Push main output into mirror tap, then pull from cue output (48 kHz -> 48 kHz).
    mainManager.device().deliver(block);
    const auto mirrored = cueMgrPtr->device().deliver(block);
    CHECK(std::abs(mirrored.getSample(0, block - 1) - 0.6f) < 1e-2f);
    CHECK(std::abs(mirrored.getSample(1, block - 1) - 0.3f) < 1e-2f);

    // Gain scaling on cue output (smoothed over 20 ms = 960 samples).
    cue.setGain(0.5f);
    juce::AudioBuffer<float> scaled;
    for (int i = 0; i < 8; ++i)
    {
        mainManager.device().deliver(block);
        scaled = cueMgrPtr->device().deliver(block);
    }
    CHECK(std::abs(scaled.getSample(0, block - 1) - 0.3f) < 1e-2f);
    CHECK(std::abs(scaled.getSample(1, block - 1) - 0.15f) < 1e-2f);

    // Switching idle mode to Silent yields exact zeros without touching main output.
    cue.setIdleMode(CueIdleMode::Silent);
    CHECK(cue.idleMode() == CueIdleMode::Silent);
    CHECK_FALSE(mainOut.mirrorTap().isEnabled());
    const auto mainStillPlaying = mainManager.device().deliver(block);
    CHECK(std::abs(mainStillPlaying.getSample(0, block - 1) - 0.6f) < 1e-2f);
    const auto silent = cueMgrPtr->device().deliver(block);
    CHECK(silent.getMagnitude(0, block) == 0.0f);

    // Zero allocations / zero frees in CueOutput's audio callback across Mirror and Silent modes.
    cue.setIdleMode(CueIdleMode::Mirror);
    mainManager.device().deliver(block);
    juce::AudioBuffer<float> scratch(2, block);
    auto *cb = cueMgrPtr->device().callback;
    REQUIRE(cb != nullptr);
    Counts counts;
    activeCounts = &counts;
    cb->audioDeviceIOCallbackWithContext(nullptr, 0, scratch.getArrayOfWritePointers(), 2, block, {});
    activeCounts = nullptr;
    CHECK(counts.totalAllocations() == 0);
    CHECK(counts.alignedAllocations == 0);
    CHECK(counts.frees == 0);

    // Cross-rate mirroring: switch cue to 44.1 kHz device "B" while main stays at 48 kHz.
    cue.setGain(1.0f);
    REQUIRE(cue.setDevice("B"));
    REQUIRE(cueMgrPtr->device().hz == 44100.0);
    mainManager.device().deliver(512);
    mainManager.device().deliver(512);
    const auto resampled = cueMgrPtr->device().deliver(256);
    CHECK(std::abs(resampled.getSample(0, 200) - 0.6f) < 2e-2f);
    CHECK(std::abs(resampled.getSample(1, 200) - 0.3f) < 2e-2f);

    // Closing cue device with "".
    CHECK(cue.setDevice(""));
    CHECK_FALSE(cue.isOpen());
    CHECK_FALSE(mainOut.mirrorTap().isEnabled());
}

TEST_CASE("CueOutput plays file slices, reports status, stops cleanly, and supports temporary default device",
          "[cueSlice]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    juce::TemporaryFile wav{".wav"};
    writeTwoSectionWav(wav.getFile(), 48000, 0.25f, 0.75f);

    auto cueMgr = std::make_unique<MultiTestManager>();
    auto *cueMgrPtr = cueMgr.get();
    AudioMirrorTap tap;
    tap.setSampleRate(48000.0);
    CueOutput cue(std::move(cueMgr), &tap);

    SECTION("dedicated cue device plays slice [1.0, 1.25] and returns to idle at end")
    {
        REQUIRE(cue.setDevice("Headphones"));
        cue.setIdleMode(CueIdleMode::Silent);

        REQUIRE(cue.playFileSlice(toPath(wav.getFile()), 1.0, 1.25, "song-1", "voice", "Refrão"));
        const auto initialStatus = cue.status();
        CHECK(initialStatus.playing);
        CHECK(initialStatus.songId == "song-1");
        CHECK(initialStatus.kind == "voice");
        CHECK(initialStatus.label == "Refrão");
        CHECK(std::abs(initialStatus.startSeconds - 1.0) < 1e-3);
        CHECK(std::abs(initialStatus.endSeconds - 1.25) < 1e-3);

        // Wait for background decode to publish and hear the 0.75f section.
        float heardLeft = 0.0f;
        REQUIRE(waitUntil([&] {
            const auto buf = cueMgrPtr->device().deliver(256);
            heardLeft = buf.getMagnitude(0, 0, 256);
            return heardLeft > 0.6f;
        }));
        CHECK(std::abs(heardLeft - 0.75f) < 1e-2f);
        CHECK(cue.status().positionSeconds > 1.0);

        // Advance past the 0.25 s slice (12000 samples) until it ends automatically.
        REQUIRE(waitUntil([&] {
            cueMgrPtr->device().deliver(512);
            return !cue.status().playing;
        }));
        // Back in Silent idle mode -> exact zeros.
        CHECK(cueMgrPtr->device().deliver(256).getMagnitude(0, 256) == 0.0f);
    }

    SECTION("stop() fades out slice and returns to Mirror idle")
    {
        REQUIRE(cue.setDevice("Headphones"));
        cue.setIdleMode(CueIdleMode::Mirror);

        REQUIRE(cue.playFileSlice(toPath(wav.getFile()), 1.0, 2.0, "song-2", "song", "Teste"));
        REQUIRE(waitUntil([&] { return cueMgrPtr->device().deliver(256).getMagnitude(0, 0, 256) > 0.6f; }));

        cue.stop();
        CHECK_FALSE(cue.status().playing);
        CHECK(tap.isEnabled());

        // Drain the ~10 ms fade-out (480 samples) then verify mirrored audio flows through.
        for (int i = 0; i < 4; ++i)
            cueMgrPtr->device().deliver(256);
        std::vector<float> mirrorL(256, 0.35f), mirrorR(256, 0.15f);
        tap.write(mirrorL.data(), mirrorR.data(), 256);
        const auto afterStop = cueMgrPtr->device().deliver(256);
        CHECK(std::abs(afterStop.getSample(0, 200) - 0.35f) < 1e-2f);
        CHECK(std::abs(afterStop.getSample(1, 200) - 0.15f) < 1e-2f);
    }

    SECTION("empty cue device opens temporary default for preview and closes on stop")
    {
        CHECK(cue.currentDevice().empty());
        CHECK_FALSE(cue.isOpen());

        REQUIRE(cue.playFileSlice(toPath(wav.getFile()), 0.0, 0.5, "song-3", "song", "Default preview"));
        CHECK(cue.isOpen());
        CHECK(cueMgrPtr->device().getName() == "Speakers");

        REQUIRE(waitUntil([&] { return cueMgrPtr->device().deliver(256).getMagnitude(0, 0, 256) > 0.2f; }));

        cue.stop();
        CHECK_FALSE(cue.status().playing);
        CHECK_FALSE(cue.isOpen());
    }
}

TEST_CASE("PlaybackSession exposes device selection and cue output", "[cueSession]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    juce::TemporaryFile wav{".wav"};
    writeFlatWav(wav.getFile(), 0.5f, 0.25f);
    CommandBus bus;
    const auto media = generateId(), track = generateId();
    REQUIRE(bus.executeGroup("Song", {ImportMediaCommand{media, "media/a.wav", "", length}, AddTrackCommand{track, "A"},
                                      CreateClipCommand{generateId(), track, media, 0, 0, length}})
                .ok);

    auto mgr = std::make_unique<MultiTestManager>();
    auto *mgrPtr = mgr.get();
    PlaybackSession session(bus, [&](const std::string &) { return toPath(wav.getFile()); }, std::move(mgr));

    const auto devices = session.outputDevices();
    REQUIRE(devices.size() == 3);
    CHECK(session.mainOutputDevice().empty());
    CHECK(session.setMainOutputDevice("Headphones"));
    CHECK(session.mainOutputDevice() == "Headphones");
    CHECK(mgrPtr->device().getName() == "Headphones");
    CHECK(session.cue().currentDevice().empty());
    CHECK(session.cue().idleMode() == CueIdleMode::Mirror);
}
} // namespace
