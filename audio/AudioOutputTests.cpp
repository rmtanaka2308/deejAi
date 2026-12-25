// Acceptance tests for the volume of the app (#284, RF-05 and RF-30), from the engine to a simulated device.
#include "AudioOutput.h"
#include "CommandBus.h"
#include "Observe.h"
#include "PlaybackFixture.h"
#include "PlaybackSession.h"
#include "TestDevice.h"
#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cmath>
#include <stdexcept>
#include <utility>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::playback_test;

// The song is a flat line on each side, so whatever moves in the sound is the volume. 24-bit PCM holds both exactly.
constexpr float leftLevel = 0.5f, rightLevel = 0.25f;
// -20 dB.
constexpr float quiet = 0.1f;
constexpr float tolerance = 1e-3f;
// The filter that converts to 44.1 kHz ripples around a flat line, less than this part of it, and the ripple repeats
// after this many samples: 48000 / 44100 = 160 / 147.
constexpr float ripple = 0.05f;
constexpr int cycle = 147;

using Channels = std::vector<std::vector<float>>;

void writeSong(const juce::File &file)
{
    juce::AudioBuffer<float> audio(2, length);
    std::fill_n(audio.getWritePointer(0), length, leftLevel);
    std::fill_n(audio.getWritePointer(1), length, rightLevel);
    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> stream(file.createOutputStream().release());
    REQUIRE(stream);
    auto writer = format.createWriterFor(
        stream, juce::AudioFormatWriterOptions{}.withSampleRate(rate).withNumChannels(2).withBitsPerSample(24));
    REQUIRE(writer);
    REQUIRE(writer->writeFromAudioSampleBuffer(audio, 0, length));
}

// At least this many frames, in callbacks of uneven sizes.
Channels listen(TestDevice &device, int frames)
{
    Channels heard(static_cast<std::size_t>(device.active.countNumberOfSetBits()));
    for (int i = 0; static_cast<int>(heard[0].size()) < frames; ++i)
    {
        const auto audio = device.deliver(std::array{17, 441, 128, 512}[i % 4]);
        for (int ch = 0; ch < audio.getNumChannels(); ++ch)
            heard[ch].insert(heard[ch].end(), audio.getReadPointer(ch),
                             audio.getReadPointer(ch) + audio.getNumSamples());
    }
    return heard;
}

float biggestStep(const std::vector<float> &heard, float last)
{
    float step = 0;
    for (const auto sample : heard)
        step = std::max(step, std::abs(sample - std::exchange(last, sample)));
    return step;
}

float loudest(const std::vector<float> &heard)
{
    float peak = 0;
    for (const auto sample : heard)
        peak = std::max(peak, std::abs(sample));
    return peak;
}

// From this frame on, everything is this level.
bool staysAt(const std::vector<float> &heard, int from, float level, float allowed)
{
    REQUIRE(static_cast<int>(heard.size()) > from);
    return std::all_of(heard.begin() + from, heard.end(),
                       [&](float sample) { return std::abs(sample - level) <= allowed; });
}

struct OutputVolume : Fixture
{
    TestManager manager;
    std::unique_ptr<AudioOutput> output;
    // What each channel of the device receives at full volume.
    std::vector<float> levels;
    // 20 ms of the device, and the most that the sound may take to get there.
    int ramp = 0, arrived = 0;

    // Leaves the song playing, with the sound already flat.
    void connect(const char *device = "A", int channels = 2)
    {
        writeSong(file.getFile());
        engine.apply(project);
        REQUIRE(manager.getAvailableDeviceTypes().size() == 1);
        manager.type->current = device;
        manager.type->channels = channels;
        output = std::make_unique<AudioOutput>(engine, manager);
        REQUIRE(output->openDefault());
        ramp = juce::roundToInt(manager.device().hz * 0.02);
        arrived = ramp * 5 / 4;
        levels = channels == 1 ? std::vector{(leftLevel + rightLevel) / 2} : std::vector{leftLevel, rightLevel};
        engine.play();
        REQUIRE(waitUntil([&] { return manager.device().deliver(block).getMagnitude(0, block) > 0.2f; }));
        const auto heard = listen(manager.device(), 2 * ramp);
        for (std::size_t ch = 0; ch < levels.size(); ++ch)
            REQUIRE(staysAt(heard[ch], ramp, levels[ch], ripple * levels[ch]));
    }

    // Moves the volume and gives the gain heard on each sample since then, against the sound from before. No gain may
    // jump more than on a straight line of 20 ms across the whole way, with a quarter to spare.
    Channels change(float from, float to)
    {
        const auto before = listen(manager.device(), ramp);
        output->setGain(to);
        auto gains = listen(manager.device(), 2 * ramp);
        for (std::size_t ch = 0; ch < levels.size(); ++ch)
        {
            CAPTURE(ch, from, to);
            const auto *period = &before[ch][before[ch].size() - cycle];
            for (std::size_t i = 0; i < gains[ch].size(); ++i)
                gains[ch][i] *= from / period[i % cycle];
            CHECK(biggestStep(gains[ch], from) <= 1.25f * std::abs(to - from) / ramp + 1e-4f);
        }
        return gains;
    }
};

TEST_CASE_METHOD(OutputVolume, "Moving the volume while the song plays never clicks", "[outputVolume]")
{
    SECTION("at 48 kHz")
    {
        connect();
        REQUIRE(manager.device().hz == 48000);
    }
    SECTION("at 44.1 kHz")
    {
        connect("B");
        REQUIRE(manager.device().hz == 44100);
    }
    SECTION("in mono")
    {
        connect("A", 1);
    }
    for (const auto &[from, to] : {std::pair{1.0f, quiet}, std::pair{quiet, 1.0f}})
    {
        const auto gains = change(from, to);
        for (std::size_t ch = 0; ch < levels.size(); ++ch)
        {
            CAPTURE(ch, from, to);
            CHECK(staysAt(gains[ch], arrived, to, tolerance));
        }
    }
}

TEST_CASE_METHOD(OutputVolume, "Changing one's mind in the middle of the way goes on from there", "[outputVolume]")
{
    connect();
    output->setGain(quiet);
    const auto halfway = listen(manager.device(), ramp / 2);
    output->setGain(1);
    const auto back = listen(manager.device(), 2 * ramp);
    for (std::size_t ch = 0; ch < levels.size(); ++ch)
    {
        CAPTURE(ch);
        const float turned = halfway[ch].back();
        CHECK(turned < 0.8f * levels[ch]);
        CHECK(turned > quiet * levels[ch]);
        CHECK(biggestStep(back[ch], turned) <= 1.25f * (1 - quiet) * levels[ch] / ramp);
        CHECK(staysAt(back[ch], arrived, levels[ch], 0));
    }
}

TEST_CASE_METHOD(OutputVolume, "At 100% the sound is the one of the project, sample by sample", "[outputVolume]")
{
    connect();
    // Without a tolerance: a gain that is only almost 1 changes these samples.
    const auto same = [&] {
        const auto heard = listen(manager.device(), 2 * ramp);
        return staysAt(heard[0], arrived, leftLevel, 0) && staysAt(heard[1], arrived, rightLevel, 0);
    };
    CHECK(same());
    output->setGain(1);
    CHECK(same());
    // It never goes past the limiter of the project.
    output->setGain(2);
    CHECK(same());
}

TEST_CASE_METHOD(OutputVolume, "Mute gets to exact silence without holding back who waits for it", "[outputVolume]")
{
    connect();
    output->setGain(0);
    output->listenForSilence();
    constexpr int step = 32;
    int frames = 0;
    while (!output->isSilent() && frames < rate)
    {
        manager.device().deliver(step);
        frames += step;
    }
    // The way down and then what the device still had to play.
    CHECK(frames <= arrived + manager.device().getOutputLatencyInSamples() + step);
    const auto muted = listen(manager.device(), ramp);
    CHECK(loudest(muted[0]) == 0);
    CHECK(loudest(muted[1]) == 0);
    REQUIRE(engine.position().state == PlaybackEngine::State::playing);

    output->setGain(1);
    const auto back = listen(manager.device(), 2 * ramp);
    CHECK(staysAt(back[0], arrived, leftLevel, 0));
    CHECK(staysAt(back[1], arrived, rightLevel, 0));
}

TEST_CASE_METHOD(OutputVolume, "What the project renders does not follow the volume", "[outputVolume]")
{
    connect();
    const auto before = engine.render(rate, 4096);
    output->setGain(quiet);
    const auto heard = listen(manager.device(), 2 * ramp);
    REQUIRE(staysAt(heard[0], arrived, leftLevel * quiet, tolerance));
    CHECK(engine.render(rate, 4096) == before);
}

TEST_CASE_METHOD(OutputVolume, "The audio thread allocates and frees nothing to move the volume", "[outputVolume]")
{
    initObserver();
    connect();
    juce::AudioBuffer<float> audio(2, block);
    auto *callback = manager.device().callback;
    Counts counts;
    for (const float gain : {quiet, 0.0f, 1.0f})
    {
        output->setGain(gain);
        for (int done = 0; done < 2 * ramp; done += block)
        {
            activeCounts = &counts;
            callback->audioDeviceIOCallbackWithContext(nullptr, 0, audio.getArrayOfWritePointers(), 2, block, {});
            activeCounts = nullptr;
        }
        REQUIRE(std::abs(audio.getSample(0, block - 1) - leftLevel * gain) <= tolerance);
    }
    CHECK(counts.totalAllocations() == 0);
    CHECK(counts.alignedAllocations == 0);
    CHECK(counts.frees == 0);
}

struct SessionVolume
{
    juce::ScopedJuceInitialiser_GUI gui;
    juce::TemporaryFile file{".wav"};
    CommandBus bus;
    bool failing = false;
    TestManager *devices = nullptr;
    std::unique_ptr<PlaybackSession> session;

    SessionVolume()
    {
        writeSong(file.getFile());
        const auto media = generateId(), track = generateId();
        REQUIRE(
            bus.executeGroup("Song", {ImportMediaCommand{media, "media/a.wav", "", length}, AddTrackCommand{track, "A"},
                                      CreateClipCommand{generateId(), track, media, 0, 0, length}})
                .ok);
        auto manager = std::make_unique<TestManager>();
        devices = manager.get();
        session = std::make_unique<PlaybackSession>(
            bus,
            [this](const std::string &) {
                if (failing)
                    throw std::runtime_error("The disk did not answer");
                return toPath(file.getFile());
            },
            std::move(manager));
        REQUIRE(session->status().outputReady);
    }

    std::vector<float> hear(int frames = rate / 20)
    {
        return listen(devices->device(), frames)[0];
    }

    // Plays from the start and gives all that was heard, from the first sample on.
    std::vector<float> play()
    {
        REQUIRE_FALSE(session->seek(0));
        REQUIRE_FALSE(session->play());
        std::vector<float> all;
        // The engine starts to give sound a little later, so the time of the song is what says that it plays.
        REQUIRE(waitUntil([&] {
            const auto heard = hear(block);
            all.insert(all.end(), heard.begin(), heard.end());
            return session->status().sample > rate / 2;
        }));
        return all;
    }
};

TEST_CASE_METHOD(SessionVolume, "Unmuting gives back the volume from before", "[sessionVolume]")
{
    play();
    REQUIRE(std::abs(hear().back() - leftLevel) <= tolerance);
    session->setVolume(-20, false);
    CHECK(std::abs(hear().back() - leftLevel * quiet) <= tolerance);
    session->setVolume(-20, true);
    CHECK(hear().back() == 0);
    CHECK(loudest(hear()) == 0);
    session->setVolume(-20, false);
    const auto back = hear();
    CHECK(loudest(back) <= leftLevel * quiet + tolerance);
    CHECK(std::abs(back.back() - leftLevel * quiet) <= tolerance);
    // As in the volumes of the project, the lowest one is silence.
    session->setVolume(kMinVolumeDb, false);
    CHECK(hear().back() == 0);
    session->setVolume(0, false);
    CHECK(hear().back() == leftLevel);
}

TEST_CASE_METHOD(SessionVolume, "The volume stays when the output comes back, from its first sample", "[sessionVolume]")
{
    const bool muted = GENERATE(false, true);
    CAPTURE(muted);
    const float level = muted ? 0 : leftLevel * quiet;
    const auto ready = [&] { return session->status().outputReady; };
    SECTION("after the engine failed")
    {
        session->setVolume(-20, muted);
        failing = true;
        REQUIRE(bus.execute(ImportMediaCommand{generateId(), "media/b.wav", "", rate}).ok);
        REQUIRE_FALSE(ready());
        failing = false;
        REQUIRE(bus.undo().ok);
        REQUIRE(ready());
    }
    SECTION("after the engine failed, moved meanwhile")
    {
        failing = true;
        REQUIRE(bus.execute(ImportMediaCommand{generateId(), "media/b.wav", "", rate}).ok);
        REQUIRE_FALSE(ready());
        session->setVolume(-20, muted);
        failing = false;
        REQUIRE(bus.undo().ok);
        REQUIRE(ready());
    }
    SECTION("on another device")
    {
        session->setVolume(-20, muted);
        devices->type->changeTo({});
        REQUIRE(waitUntil([&] { return !ready(); }));
        devices->type->changeTo("B");
        REQUIRE(waitUntil(ready));
    }
    SECTION("on another device, moved meanwhile")
    {
        devices->type->changeTo({});
        REQUIRE(waitUntil([&] { return !ready(); }));
        session->setVolume(-20, muted);
        devices->type->changeTo("B");
        REQUIRE(waitUntil(ready));
    }
    const auto heard = play();
    CHECK(loudest(heard) <= level * (1 + ripple));
    CHECK(std::abs(heard.back() - level) <= level * ripple);
}

TEST_CASE_METHOD(SessionVolume, "The volume leaves the project and its undo alone", "[sessionVolume]")
{
    REQUIRE(bus.execute(AddTrackCommand{generateId(), "B"}).ok);
    REQUIRE(bus.undo().ok);
    int changes = 0;
    const auto observer = bus.addObserver([&](const ChangeEvent &) { ++changes; });
    const auto revision = bus.revision();
    play();
    session->setVolume(-20, false);
    CHECK(std::abs(hear().back() - leftLevel * quiet) <= tolerance);
    session->setVolume(-20, true);
    CHECK(hear().back() == 0);
    CHECK(bus.revision() == revision);
    CHECK(changes == 0);
    CHECK(bus.canUndo());
    CHECK(bus.canRedo());
    CHECK(bus.snapshot().master.volumeDb == 0);
    bus.removeObserver(observer);
}
} // namespace
