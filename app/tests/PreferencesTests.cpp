// Acceptance tests for what the app remembers: the volume (#284, RF-05 and RF-30), the choices of the chat with the
// AI (#77, RF-09 and RF-12) and whether the queue waits for the transition editor (#29, RF-39).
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
#include <string>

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

// In words, for a failure to say what came.
std::string said(const chat::Preferences &chosen)
{
    const auto agent = !chosen.agent                          ? "nobody"
                       : *chosen.agent == chat::Agent::Claude ? "claude"
                       : *chosen.agent == chat::Agent::Codex  ? "codex"
                                                              : "openrouter";
    return std::string(agent) + (chosen.askFirst ? ", asks first" : ", applies");
}

TEST_CASE_METHOD(Folder, "A new installation has no agent chosen and applies without asking", "[preferences]")
{
    CHECK(said(Preferences(file).chat()) == said(chat::Preferences{}));
    CHECK_FALSE(root.exists());
}

TEST_CASE_METHOD(Folder, "The app opens again with the agent and the way to apply that the person chose",
                 "[preferences]")
{
    const auto chosen =
        GENERATE(chat::Preferences{chat::Agent::Claude, true}, chat::Preferences{chat::Agent::Codex, false},
                 chat::Preferences{chat::Agent::OpenRouter, true}, chat::Preferences{std::nullopt, true});
    {
        Preferences preferences(file);
        preferences.setVolumeDb(-12.5);
        preferences.setMuted(true);
        // Something else before, which must leave nothing behind.
        preferences.setChat({chat::Agent::Codex, true});
        preferences.setChat(chosen);
        CHECK(said(preferences.chat()) == said(chosen));
    }
    Preferences preferences(file);
    CHECK(said(preferences.chat()) == said(chosen));
    // Each choice keeps the others.
    CHECK(preferences.volumeDb() == -12.5);
    CHECK(preferences.muted());
    preferences.setVolumeDb(-6);
    preferences.setMuted(false);
    CHECK(said(preferences.chat()) == said(chosen));
}

TEST_CASE_METHOD(Folder, "The app opens again with the model and the effort that the person chose for each agent",
                 "[preferences]")
{
    using chat::Effort;
    chat::Preferences chosen{chat::Agent::Claude, true};
    chosen.claude = {chat::ChosenModel{"opus[1m]", "Opus 5.6 “1M” & cia"}, Effort::VeryHigh};
    chosen.codex.effort = Effort::Low;
    chosen.openRouter.model = chat::ChosenModel{"deepseek/deepseek-chat-v3.1:free", "DeepSeek V3.1"};
    {
        Preferences preferences(file);
        CHECK(preferences.chat() == chat::Preferences{});
        preferences.setChat(chosen);
        CHECK(preferences.chat() == chosen);
    }
    {
        Preferences preferences(file);
        CHECK(preferences.chat() == chosen);
        // Back to the default, which must leave nothing behind.
        chosen.claude = {};
        preferences.setChat(chosen);
    }
    CHECK(Preferences(file).chat() == chosen);
}

TEST_CASE_METHOD(Folder, "A damaged choice of the chat is as none, and the rest of the file still counts",
                 "[preferences]")
{
    const auto with = [](const juce::String &agent, const juce::String &askFirst) {
        return "<PROPERTIES><VALUE name=\"volumeDb\" val=\"-12.5\"/><VALUE name=\"chatAgent\" val=\"" + agent +
               "\"/><VALUE name=\"chatAskFirst\" val=\"" + askFirst + "\"/></PROPERTIES>";
    };
    // So that the values below are read from where the app looks for them.
    write(with("codex", "1"));
    REQUIRE(said(Preferences(file).chat()) == said(chat::Preferences{chat::Agent::Codex, true}));

    write(with(GENERATE("", "gemini", "0", "claude codex"), "1"));
    CHECK(said(Preferences(file).chat()) == said(chat::Preferences{std::nullopt, true}));
    CHECK(Preferences(file).volumeDb() == -12.5);

    write(with("claude", GENERATE("", "maybe", "nan")));
    CHECK(said(Preferences(file).chat()) == said(chat::Preferences{chat::Agent::Claude, false}));

    write("<PROPERTIES><VALUE name=\"chatAgent\" val=\"cla");
    {
        Preferences preferences(file);
        CHECK(said(preferences.chat()) == said(chat::Preferences{}));
        preferences.setChat({chat::Agent::Claude, true});
    }
    CHECK(said(Preferences(file).chat()) == said(chat::Preferences{chat::Agent::Claude, true}));
}

TEST_CASE_METHOD(Folder, "The queue waits for the open editor until the person says otherwise, also in the next run",
                 "[preferences]")
{
    CHECK(Preferences(file).orderWaits());
    CHECK_FALSE(root.exists());
    {
        Preferences preferences(file);
        preferences.setVolumeDb(-12.5);
        preferences.setOrderWaits(false);
        CHECK_FALSE(preferences.orderWaits());
    }
    {
        Preferences preferences(file);
        CHECK_FALSE(preferences.orderWaits());
        CHECK(preferences.volumeDb() == -12.5);
        preferences.setOrderWaits(true);
    }
    CHECK(Preferences(file).orderWaits());
    CHECK(Preferences(file).volumeDb() == -12.5);
    // A damaged file is as a new installation.
    write("<PROPERTIES><VALUE name=\"volumeDb\" val=\"-1");
    CHECK(Preferences(file).orderWaits());
}

TEST_CASE_METHOD(Folder, "The chat opens again in the place and with the sizes that the person chose", "[preferences]")
{
    CHECK(Preferences(file).chatLayout() == ChatLayout{});
    CHECK_FALSE(root.exists());
    const auto chosen = GENERATE(ChatLayout{true, 250, 480}, ChatLayout{true, std::nullopt, 480},
                                 ChatLayout{false, 250, std::nullopt}, ChatLayout{});
    {
        Preferences preferences(file);
        preferences.setChat({chat::Agent::Claude, true});
        // Something else before, which must leave nothing behind.
        preferences.setChatLayout({true, 600, 700});
        preferences.setChatLayout(chosen);
        CHECK(preferences.chatLayout() == chosen);
    }
    CHECK(Preferences(file).chatLayout() == chosen);
    CHECK(said(Preferences(file).chat()) == said(chat::Preferences{chat::Agent::Claude, true}));
}

TEST_CASE_METHOD(Folder, "A damaged size of the chat is as none, and its place still counts", "[preferences]")
{
    const juce::String height = GENERATE("", "0", "-300", "10001", "tall");
    write("<PROPERTIES><VALUE name=\"chatPlace\" val=\"side\"/><VALUE name=\"chatHeight\" val=\"" + height +
          "\"/><VALUE name=\"chatWidth\" val=\"480\"/></PROPERTIES>");
    CHECK(Preferences(file).chatLayout() == ChatLayout{true, std::nullopt, 480});
    write("<PROPERTIES><VALUE name=\"chatPlace\" val=\"moon\"/></PROPERTIES>");
    CHECK(Preferences(file).chatLayout() == ChatLayout{});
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

TEST_CASE_METHOD(Folder, "Configured AI accounts persist across runs and fall back safely when damaged or outdated",
                 "[preferences][accounts]")
{
    const std::string workId = "11111111-1111-4111-8111-111111111111";
    const std::string codexWorkId = "22222222-2222-4222-8222-222222222222";
    const std::string workFolder = root.getChildFile("claude-work").getFullPathName().toStdString();
    const std::string codexFolder = root.getChildFile("codex-work").getFullPathName().toStdString();

    // Never touched: empty list (Chat derives the two built-in defaults) and compatible with legacy chatAgent.
    {
        Preferences preferences(file);
        const auto chosen = preferences.chat();
        CHECK(chosen.accounts.empty());
        CHECK_FALSE(chosen.activeAccountId.has_value());
    }

    // Save custom accounts, active account, last-used per program, and per-account model choice.
    chat::Preferences saved;
    saved.agent = chat::Agent::Claude;
    saved.askFirst = true;
    saved.activeAccountId = workId;
    saved.lastClaudeAccountId = workId;
    saved.lastCodexAccountId = codexWorkId;
    saved.accounts = {
        {chat::kDefaultClaudeAccountId, chat::Agent::Claude, "Claude Code", chat::kDefaultClaudeAccountColor, "", true,
         true},
        {chat::kDefaultCodexAccountId, chat::Agent::Codex, "Codex", chat::kDefaultCodexAccountColor, "", true, true},
        {chat::kDefaultOpenRouterAccountId, chat::Agent::OpenRouter, "Meu OpenRouter", "#112233", "", false, true},
        {workId, chat::Agent::Claude, "Trabalho", "#3b82f6", workFolder, true, false},
        {codexWorkId, chat::Agent::Codex, "Codex 2", "#a855f7", codexFolder, false, false},
    };
    saved.accountChoices[workId] = {chat::ChosenModel{"sonnet", "Sonnet"}, chat::Effort::High};

    {
        Preferences preferences(file);
        preferences.setVolumeDb(-6.0);
        preferences.setChat(saved);
    }
    {
        Preferences preferences(file);
        const auto loaded = preferences.chat();
        CHECK(loaded.activeAccountId == workId);
        CHECK(loaded.lastClaudeAccountId == workId);
        CHECK(loaded.lastCodexAccountId == codexWorkId);
        CHECK(loaded.accounts == saved.accounts);
        CHECK(loaded.accountChoices == saved.accountChoices);
        CHECK(preferences.volumeDb() == -6.0);
    }

    // Corrupted JSON or unknown schema version falls back to defaults without crashing or losing other preferences.
    const juce::String badPayload = GENERATE("{not json", R"({"version":2,"accounts":[]})", R"({"accounts":[]})",
                                             R"({"version":1,"accounts":"nope"})");
    CAPTURE(badPayload);
    write("<PROPERTIES><VALUE name=\"volumeDb\" val=\"-9.5\"/><VALUE name=\"chatAgent\" val=\"codex\"/>"
          "<VALUE name=\"chatAskFirst\" val=\"1\"/><VALUE name=\"chatAccounts\" val=\"" +
          juce::String(badPayload).replace("&", "&amp;").replace("\"", "&quot;") + "\"/></PROPERTIES>");
    {
        Preferences preferences(file);
        const auto loaded = preferences.chat();
        CHECK(preferences.volumeDb() == -9.5);
        CHECK(loaded.askFirst);
        CHECK(loaded.agent == chat::Agent::Codex);
        CHECK(loaded.accounts.empty());
        CHECK_FALSE(loaded.activeAccountId.has_value());
    }
}

TEST_CASE_METHOD(Folder, "Audio output and cue preferences persist and fall back safely when damaged",
                 "[preferences][audio]")
{
    {
        Preferences preferences(file);
        CHECK(preferences.mainOutputDevice().empty());
        CHECK(preferences.cueOutputDevice().empty());
        CHECK(preferences.cueIdleMode() == "mirror");
        CHECK(preferences.cueVolume() == 0.8);
    }
    CHECK_FALSE(root.exists());

    {
        Preferences preferences(file);
        preferences.setMainOutputDevice("Alto-falantes (Estéreo)");
        preferences.setCueOutputDevice("Fones USB (DJ)");
        preferences.setCueIdleMode("silent");
        preferences.setCueVolume(0.45);
        CHECK(preferences.mainOutputDevice() == "Alto-falantes (Estéreo)");
        CHECK(preferences.cueOutputDevice() == "Fones USB (DJ)");
        CHECK(preferences.cueIdleMode() == "silent");
        CHECK(preferences.cueVolume() == 0.45);
    }
    {
        Preferences preferences(file);
        CHECK(preferences.mainOutputDevice() == "Alto-falantes (Estéreo)");
        CHECK(preferences.cueOutputDevice() == "Fones USB (DJ)");
        CHECK(preferences.cueIdleMode() == "silent");
        CHECK(preferences.cueVolume() == 0.45);

        preferences.setMainOutputDevice("");
        preferences.setCueOutputDevice("");
        preferences.setCueIdleMode("invalid");
        preferences.setCueVolume(2.5);
        CHECK(preferences.mainOutputDevice().empty());
        CHECK(preferences.cueOutputDevice().empty());
        CHECK(preferences.cueIdleMode() == "mirror");
        CHECK(preferences.cueVolume() == 1.0);
        preferences.setCueVolume(-0.5);
        CHECK(preferences.cueVolume() == 0.0);
    }

    const juce::String badVol = GENERATE("", "loud", "nan", "inf", "-0.1", "1.5");
    CAPTURE(badVol.toStdString());
    write("<PROPERTIES><VALUE name=\"cueIdleMode\" val=\"unknown\"/><VALUE name=\"cueVolume\" val=\"" + badVol +
          "\"/></PROPERTIES>");
    {
        Preferences preferences(file);
        CHECK(preferences.cueIdleMode() == "mirror");
        CHECK(preferences.cueVolume() == 0.8);
    }
}
} // namespace
