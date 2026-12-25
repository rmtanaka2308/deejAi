// Acceptance tests for the volume that the app remembers (#284, RF-05 and RF-30).
#include "CommandBus.h"
#include "PlaybackSession.h"
#include "Preferences.h"
#include "TestDevice.h"
#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cmath>
#include <juce_audio_formats/juce_audio_formats.h>
#include <memory>

namespace
{
using namespace deejai;

constexpr int rate = 48000, length = rate * 8;
constexpr float level = 0.5f;
// The sound of -20 dB.
constexpr float quiet = 0.05f, tolerance = 1e-3f;

template <class Pred> bool waitUntil(Pred &&pred)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!pred())
    {
        if (std::chrono::steady_clock::now() >= deadline)
            return false;
        juce::MessageManager::getInstance()->runDispatchLoopUntil(10);
    }
    return true;
}

struct Folder
{
    juce::ScopedJuceInitialiser_GUI gui;
    // It does not exist yet, as on a new computer. The accent is there on purpose.
    const juce::File root = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                .getChildFile(juce::String::fromUTF8("deejAi-preferências-") + juce::Uuid().toString());
    const juce::File file = root.getChildFile("preferences.xml");
    ~Folder()
    {
        root.deleteRecursively();
    }

    void write(const juce::String &text) const
    {
        REQUIRE(file.create().wasOk());
        REQUIRE(file.replaceWithText(text));
    }
};

// An open project with a song that is a flat line, on a simulated device.
struct OpenProject
{
    juce::TemporaryFile song{".wav"};
    CommandBus bus;
    TestManager *devices = nullptr;
    std::unique_ptr<PlaybackSession> session;

    OpenProject()
    {
        writeSong();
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
                const auto path = song.getFile().getFullPathName();
                return std::filesystem::path(reinterpret_cast<const char8_t *>(path.toRawUTF8()));
            },
            std::move(manager));
        REQUIRE(session->status().outputReady);
    }

    void writeSong() const
    {
        juce::AudioBuffer<float> audio(2, length);
        for (int ch = 0; ch < 2; ++ch)
            std::fill_n(audio.getWritePointer(ch), length, level);
        juce::WavAudioFormat format;
        std::unique_ptr<juce::OutputStream> stream(song.getFile().createOutputStream().release());
        REQUIRE(stream);
        auto writer = format.createWriterFor(
            stream, juce::AudioFormatWriterOptions{}.withSampleRate(rate).withNumChannels(2).withBitsPerSample(24));
        REQUIRE(writer);
        REQUIRE(writer->writeFromAudioSampleBuffer(audio, 0, length));
    }

    // Plays from the start and gives the loudest sample, from the first one on.
    float loudest()
    {
        REQUIRE_FALSE(session->seek(0));
        REQUIRE_FALSE(session->play());
        float peak = 0;
        REQUIRE(waitUntil([&] {
            peak = std::max(peak, devices->device().deliver(1024).getMagnitude(0, 1024));
            return session->status().sample > rate / 2;
        }));
        return peak;
    }

    // Once the volume got where it was going.
    float now()
    {
        devices->device().deliver(rate / 20);
        return devices->device().deliver(256).getMagnitude(0, 256);
    }

    void follow(Preferences &preferences)
    {
        preferences.applyVolumeTo([this](double volumeDb, bool muted) { session->setVolume(volumeDb, muted); });
    }
};

TEST_CASE_METHOD(Folder, "A new installation starts at 100% and writes nothing by itself", "[preferences]")
{
    {
        Preferences preferences(file);
        CHECK(preferences.volumeDb() == 0);
        CHECK_FALSE(preferences.muted());
    }
    CHECK_FALSE(root.exists());
}

TEST_CASE_METHOD(Folder, "The app opens again with the volume that it had, muted or not", "[preferences]")
{
    {
        Preferences preferences(file);
        preferences.setVolumeDb(-12.5);
        preferences.setMuted(true);
        CHECK(preferences.volumeDb() == -12.5);
        CHECK(preferences.muted());
        // Closing does not wait for the time of saving.
    }
    {
        Preferences preferences(file);
        CHECK(preferences.volumeDb() == -12.5);
        CHECK(preferences.muted());
        preferences.setMuted(false);
        CHECK(preferences.volumeDb() == -12.5);
    }
    const Preferences preferences(file);
    CHECK(preferences.volumeDb() == -12.5);
    CHECK_FALSE(preferences.muted());
}

TEST_CASE_METHOD(Folder, "Dragging the volume only reaches the disk after it stops", "[preferences]")
{
    Preferences preferences(file);
    for (int step = 1; step <= 50; ++step)
    {
        preferences.setVolumeDb(-0.5 * step);
        REQUIRE_FALSE(file.exists());
    }
    // The app is still open, so an app that crashes later does not lose it.
    REQUIRE(waitUntil([&] { return file.exists(); }));
    CHECK(Preferences(file).volumeDb() == -25);
}

TEST_CASE_METHOD(Folder, "A damaged file gives 100%, and the next choice is saved over it", "[preferences]")
{
    const auto value = [](const char *text) {
        return "<PROPERTIES><VALUE name=\"volumeDb\" val=\"" + juce::String(text) + "\"/></PROPERTIES>";
    };
    // So that the values below are read from where the app looks for them.
    write(value("-12.5"));
    REQUIRE(Preferences(file).volumeDb() == -12.5);

    const auto damaged = GENERATE_COPY(juce::String(), juce::String("not a file of the app"),
                                       juce::String("<PROPERTIES><VALUE name=\"volumeDb\" val=\"-12"), value("loud"),
                                       value("nan"), value("inf"), value("40"));
    CAPTURE(damaged.toStdString());
    write(damaged);
    {
        Preferences preferences(file);
        CHECK(preferences.volumeDb() == 0);
        CHECK_FALSE(preferences.muted());
        preferences.setVolumeDb(-6);
    }
    CHECK(Preferences(file).volumeDb() == -6);
}

TEST_CASE_METHOD(Folder, "Each project that opens plays at the volume of the app from its first sample",
                 "[preferences]")
{
    auto preferences = std::make_unique<Preferences>(file);
    {
        OpenProject first;
        first.follow(*preferences);
        CHECK(std::abs(first.loudest() - level) <= tolerance);
        preferences->setVolumeDb(-20);
        CHECK(std::abs(first.now() - quiet) <= tolerance);
        preferences->setMuted(true);
        CHECK(first.now() == 0);
        preferences->setMuted(false);
        CHECK(std::abs(first.now() - quiet) <= tolerance);
        preferences->applyVolumeTo({});
    }
    SECTION("in the same run")
    {
    }
    SECTION("in the next run")
    {
        preferences.reset();
        preferences = std::make_unique<Preferences>(file);
    }
    OpenProject second;
    second.follow(*preferences);
    CHECK(std::abs(second.loudest() - quiet) <= tolerance);
    preferences->setMuted(true);
    CHECK(second.now() == 0);
    preferences->applyVolumeTo({});
}
} // namespace
