// Rendering acceptance tests for choosing the transition type on immediate song changes (RF-10, RF-30, RF-39, #465).
// The songs go through RoomTools, DraftSession, Room, the stretcher and PlaybackEngine, and the rendered audio is
// checked with the same tone measurements as mix/TransitionSoundTests.cpp.
#include "DraftSession.h"
#include "JobManager.h"
#include "PlaybackEngine.h"
#include "QueueChanges.h"
#include "QueueEdits.h"
#include "Room.h"
#include "RoomTools.h"
#include "StretchCache.h"
#include "TestMusic.h"
#include "Timeline.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_events/juce_events.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <filesystem>
#include <map>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::mix::test;
using Audio = std::vector<float>;
using wire::Object;
using enum TransitionType;

constexpr int rate = 48000;
constexpr double turn = 2 * std::numbers::pi;
constexpr double toneLevel = 0.1, pulseLevel = 0.2;
constexpr double bassPitch[]{60, 100}, voicePitch[]{300, 500};

std::filesystem::path pathOf(const juce::File &file)
{
    const auto *utf8 = file.getFullPathName().toRawUTF8();
    return std::filesystem::path(reinterpret_cast<const char8_t *>(utf8));
}

struct Around
{
    std::int64_t from = 0;
    Audio audio;
};

double loudness(const Around &around, double pitch, double place)
{
    constexpr int reach = rate / 20, step = 4;
    std::complex<double> sum;
    for (int i = -reach; i < reach; i += step)
        sum += static_cast<double>(around.audio.at(std::llround(place) + i - around.from)) *
               std::polar(1 + std::cos(turn * i / (2 * reach)), -turn * pitch * i / rate);
    return std::abs(sum) * step / reach / toneLevel;
}

double largestJump(std::span<const float> audio)
{
    double worst = 0;
    for (std::size_t i = 4; i < audio.size(); ++i)
        worst = std::max(
            worst,
            std::abs(double(audio[i]) - 4 * audio[i - 1] + 6 * audio[i - 2] - 4 * audio[i - 3] + audio[i - 4]) / 3);
    return worst;
}

struct Clock final : Transport
{
    Status now{State::stopped, 0, rate, true};

    std::optional<CommandError> play() override
    {
        now.state = State::playing;
        return {};
    }
    std::optional<CommandError> pause() override
    {
        now.state = State::paused;
        return {};
    }
    std::optional<CommandError> stop() override
    {
        now.state = State::stopped;
        now.sample = 0;
        return {};
    }
    std::optional<CommandError> seek(std::int64_t sample) override
    {
        now.sample = sample;
        return {};
    }
    Status status() const override
    {
        return now;
    }
};

struct Stage
{
    juce::ScopedJuceInitialiser_GUI gui;
    juce::File folder =
        juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("deejai-imm-" + juce::Uuid().toString());
    CommandBus bus;
    Clock clock;
    std::map<Id, std::shared_ptr<const media::AudioAnalysis>> analysesByMedia;
    std::map<Id, std::string> namesByMedia;
    std::map<std::pair<Id, double>, std::shared_ptr<const media::CachedStretch>> stretched;
    std::unique_ptr<JobManager> jobs;
    std::unique_ptr<room::Room> room;

    struct Analyses final : SongAnalyses
    {
        explicit Analyses(const Stage &s) : stage(s)
        {
        }
        const Stage &stage;

        Status read(const Id &mediaId, const std::optional<Range> &) const override
        {
            Status status;
            if (stage.analysesByMedia.contains(mediaId))
                status.state = State::Ready;
            return status;
        }
    } analyses{*this};

    Stage()
    {
        REQUIRE(folder.createDirectory());
        JobManager::Options options;
        options.prepare = [](const JobRequest &, const CommandBus &) -> JobManager::Preparation {
            return JobError{ErrorCode::InvalidTarget, {}, "Unused in Stage."};
        };
        jobs = std::make_unique<JobManager>(bus, std::move(options));
        room = std::make_unique<room::Room>(
            bus, *jobs, clock, analyses, [] {}, std::function<void()>{},
            room::Rhythm{[this](const Id &mediaId) -> std::shared_ptr<const media::AudioAnalysis> {
                             const auto it = analysesByMedia.find(mediaId);
                             return it == analysesByMedia.end() ? nullptr : it->second;
                         },
                         [](const Id &, double) { return true; }});
    }
    ~Stage()
    {
        room.reset();
        jobs.reset();
        stretched.clear();
        folder.deleteRecursively();
    }

    static void writeWav(const juce::File &file, const Audio &audio)
    {
        std::unique_ptr<juce::OutputStream> stream(file.createOutputStream().release());
        const auto writer = juce::WavAudioFormat{}.createWriterFor(
            stream, juce::AudioFormatWriterOptions{}
                        .withSampleRate(rate)
                        .withNumChannels(1)
                        .withBitsPerSample(32)
                        .withSampleFormat(juce::AudioFormatWriterOptions::SampleFormat::floatingPoint));
        REQUIRE(writer);
        const float *channels[]{audio.data()};
        REQUIRE(writer->writeFromFloatArrays(channels, 1, static_cast<int>(audio.size())));
    }

    // `slot` selects the distinct bass/voice/pulse frequencies (0 for outgoing, 1 for incoming).
    void addSong(const std::string &name, double bpm, int beats, int slot)
    {
        auto analysis = music(name + ".wav", bpm, "8A", Beat::Steady, beats);
        Audio audio(static_cast<std::size_t>(analysis.durationSamples));
        for (std::size_t i = 0; i < audio.size(); ++i)
            for (const double tone : {bassPitch[slot], voicePitch[slot]})
                audio[i] += static_cast<float>(toneLevel * std::sin(turn * tone * static_cast<double>(i) / rate));
        const double pulsePitch = slot == 0 ? 1000.0 : 1600.0;
        for (int number = 0; number < beats; ++number)
            for (int i = -rate / 50; i < rate / 50; ++i)
            {
                const double center = beatSecond(number, bpm, Beat::Steady) * rate;
                const auto sample = std::llround(center) + i;
                const double seconds = (static_cast<double>(sample) - center) / rate;
                if (sample >= 0 && sample < std::ssize(audio))
                    audio[static_cast<std::size_t>(sample)] += static_cast<float>(
                        pulseLevel * std::exp(-seconds * seconds / 1.8e-5) * std::sin(turn * pulsePitch * seconds));
            }
        const auto file = folder.getChildFile(name + ".wav");
        writeWav(file, audio);

        const auto mediaId = generateId(), entryId = generateId();
        analysesByMedia[mediaId] = std::make_shared<const media::AudioAnalysis>(std::move(analysis));
        namesByMedia[mediaId] = name + ".wav";
        REQUIRE(bus.executeGroup("Add",
                                 {ImportMediaCommand{mediaId, name + ".wav", "sha256:" + name,
                                                     static_cast<std::int64_t>(audio.size()), name},
                                  AddToQueueCommand{entryId, name + ".wav"}, LinkQueueEntryCommand{entryId, mediaId}})
                    .ok);
        turns();
    }

    void turns(int count = 8)
    {
        while (count-- > 0)
            room->update();
    }
    void playAt(std::int64_t sample)
    {
        clock.now.state = Transport::State::playing;
        clock.now.sample = sample;
        turns();
    }
    Id entryId(const std::string &name) const
    {
        const auto queue = bus.snapshot().queue;
        const auto it = std::ranges::find(queue, name + ".wav", &QueueEntry::fileName);
        REQUIRE(it != queue.end());
        return it->id;
    }

    void callImmediate(const std::string &toolName, Object args)
    {
        DraftSession drafts(
            bus, [this](const auto &commands, const auto &after) { return room->assemble(commands, after); },
            [this](const auto &commands, const auto &now) { return room::refit(commands, now, room->held()); });
        mcp::RoomTools tools({drafts, *room, analyses});
        const auto request = drafts.open("Pedido").value();
        tools.begin(request);
        std::map<std::string, mcp::Tool> byName;
        for (auto &tool : tools.tools())
            byName.emplace(tool.name, tool);
        const auto result = byName.at(toolName).run(args);
        INFO(toolName << ": " << result.text);
        REQUIRE_FALSE(result.isError);
        DraftSession::Answer answer;
        drafts.apply(request, [&](const auto &given) { answer = given; });
        const auto ending = tools.end(answer.outcome);
        REQUIRE_FALSE(ending.error.has_value());
        turns();
    }

    std::vector<room::PlacedSong> songs() const
    {
        return room::readTimeline(bus.snapshot()).songs;
    }

    Around render(std::int64_t from, std::int64_t to)
    {
        const auto project = bus.snapshot();
        for (const auto &track : project.tracks)
            for (const auto &clip : track.clips)
                if (clip.speed != 1.0 && !stretched.contains({clip.mediaId, clip.speed}))
                {
                    const auto src = pathOf(folder.getChildFile(namesByMedia.at(clip.mediaId)));
                    const auto result =
                        media::prepareStretchedWav({.sourcePath = src,
                                                    .cacheDirectory = pathOf(folder.getChildFile("cache")),
                                                    .speedRatio = clip.speed,
                                                    .maxCacheBytes = 1 << 30});
                    REQUIRE(result.status == media::StretchStatus::Ok);
                    stretched[{clip.mediaId, clip.speed}] = result.file;
                }
        PlaybackEngine engine([this](const std::string &path) { return pathOf(folder.getChildFile(path)); }, 256,
                              [this](const Id &mediaId, double speed) -> std::optional<StretchedFile> {
                                  const auto it = stretched.find({mediaId, speed});
                                  return it == stretched.end()
                                             ? std::nullopt
                                             : std::optional(StretchedFile{it->second->path, it->second});
                              });
        engine.apply(project);
        return {from, engine.render(from, static_cast<int>(to - from))[0]};
    }
};

TEST_CASE("Immediate transitions render the requested audio for each type", "[immediate_render]")
{
    SECTION("cut switches immediately with a short fade and no speed change")
    {
        Stage stage;
        stage.addSong("a", 120, 96, 0);
        stage.addSong("b", 124, 96, 1);
        stage.playAt(5 * rate);

        stage.callImmediate("play_next", {{"type", "cut"}});
        const auto songs = stage.songs();
        REQUIRE(songs.size() == 2);
        const auto cutAt = songs[1].start;
        CHECK(cutAt < 5 * rate + rate / 2);
        CHECK(songs[1].clip.speed == 1.0);

        const auto around = stage.render(cutAt - rate / 4, cutAt + rate / 4);
        CHECK(loudness(around, voicePitch[0], static_cast<double>(cutAt - rate / 8)) > 0.9);
        CHECK(loudness(around, voicePitch[1], static_cast<double>(cutAt - rate / 8)) < 0.05);
        CHECK(loudness(around, voicePitch[1], static_cast<double>(cutAt + rate / 8)) > 0.9);
        CHECK(loudness(around, voicePitch[0], static_cast<double>(cutAt + rate / 8)) < 0.05);
    }

    SECTION("crossfade overlaps both voices and both basses on the next bar")
    {
        Stage stage;
        stage.addSong("a", 120, 96, 0);
        stage.addSong("b", 124, 96, 1);
        stage.playAt(5 * rate);

        stage.callImmediate("play_next", {{"type", "crossfade"}, {"beats", 8}});
        const auto songs = stage.songs();
        REQUIRE(songs.size() == 2);
        REQUIRE(songs[0].transition.has_value());
        CHECK(songs[0].transition->type == Crossfade);
        CHECK(songs[0].transition->lengthBeats == 8);

        const std::int64_t from = songs[1].start;
        const std::int64_t to = songs[0].end;
        const double mid = 0.5 * static_cast<double>(from + to);
        const auto around = stage.render(from - rate / 2, to + rate / 2);
        CHECK(largestJump(around.audio) < 0.002);
        // Both voices and both basses are present together in the middle of a crossfade.
        CHECK(loudness(around, voicePitch[0], mid) > 0.35);
        CHECK(loudness(around, voicePitch[1], mid) > 0.35);
        CHECK(loudness(around, bassPitch[0], mid) > 0.35);
        CHECK(loudness(around, bassPitch[1], mid) > 0.35);
    }

    SECTION("bassSwap keeps only one bass playing at a time")
    {
        Stage stage;
        stage.addSong("a", 120, 96, 0);
        stage.addSong("b", 124, 96, 1);
        stage.playAt(5 * rate);

        stage.callImmediate("play_next", {{"type", "bassSwap"}, {"beats", 16}});
        const auto songs = stage.songs();
        REQUIRE(songs.size() == 2);
        REQUIRE(songs[0].transition.has_value());
        CHECK(songs[0].transition->type == BassSwap);
        CHECK(songs[0].transition->lengthBeats == 16);

        const std::int64_t from = songs[1].start;
        const std::int64_t to = songs[0].end;
        const double early = from + 0.25 * static_cast<double>(to - from);
        const double late = from + 0.75 * static_cast<double>(to - from);
        const auto around = stage.render(from - rate / 2, to + rate / 2);
        CHECK(largestJump(around.audio) < 0.002);
        // Before the midpoint: outgoing bass is up and incoming bass is held down.
        CHECK(loudness(around, bassPitch[0], early) > 0.8);
        CHECK(loudness(around, bassPitch[1], early) < 0.05);
        // After the midpoint: incoming bass is up and outgoing bass is held down.
        CHECK(loudness(around, bassPitch[0], late) < 0.05);
        CHECK(loudness(around, bassPitch[1], late) > 0.8);
    }

    SECTION("fade drops the outgoing song while the incoming rises without bass")
    {
        Stage stage;
        stage.addSong("a", 120, 96, 0);
        stage.addSong("b", 90, 96, 1);
        stage.playAt(5 * rate);

        stage.callImmediate("play_next", {{"type", "fade"}, {"beats", 2}});
        const auto songs = stage.songs();
        REQUIRE(songs.size() == 2);
        REQUIRE(songs[0].transition.has_value());
        CHECK(songs[0].transition->type == Fade);
        CHECK(songs[0].transition->lengthBeats == 2);

        const std::int64_t from = songs[1].start;
        const std::int64_t to = songs[0].end;
        const double during = 0.5 * static_cast<double>(from + to);
        const std::int64_t after = to + rate / 2;
        const auto around = stage.render(from - rate / 2, after + rate / 2);
        CHECK(largestJump(around.audio) < 0.002);
        // During the rise, the incoming voice enters while its bass stays held down.
        CHECK(loudness(around, voicePitch[1], during) > 0.15);
        CHECK(loudness(around, bassPitch[1], during) < 0.05);
        // Once the outgoing song ends, the incoming bass is at full level.
        CHECK(loudness(around, bassPitch[1], static_cast<double>(after)) > 0.8);
    }

    SECTION("play_song with bassSwap jumps to the chosen song and swaps bass midway")
    {
        Stage stage;
        stage.addSong("a", 120, 96, 0);
        stage.addSong("filler", 122, 96, 1);
        stage.addSong("c", 124, 96, 1);
        stage.playAt(5 * rate);

        stage.callImmediate("play_song", {{"songId", stage.entryId("c")}, {"type", "bassSwap"}, {"beats", 16}});
        const auto songs = stage.songs();
        REQUIRE(songs.size() == 3);
        REQUIRE(songs[1].name == "c");
        REQUIRE(songs[0].transition.has_value());
        CHECK(songs[0].transition->type == BassSwap);
        CHECK(songs[0].transition->lengthBeats == 16);

        const std::int64_t from = songs[1].start;
        const std::int64_t to = songs[0].end;
        const double early = from + 0.25 * static_cast<double>(to - from);
        const double late = from + 0.75 * static_cast<double>(to - from);
        const auto around = stage.render(from - rate / 2, to + rate / 2);
        CHECK(largestJump(around.audio) < 0.002);
        CHECK(loudness(around, bassPitch[0], early) > 0.8);
        CHECK(loudness(around, bassPitch[1], early) < 0.05);
        CHECK(loudness(around, bassPitch[0], late) < 0.05);
        CHECK(loudness(around, bassPitch[1], late) > 0.8);
    }
}
} // namespace
