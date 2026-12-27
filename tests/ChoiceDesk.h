// A project with the Sala on top of it, for the tests of the transitions that the person chooses (ADR 0013). The clock
// is simulated, and the songs are only their analyses.
#pragma once

#include "JobManager.h"
#include "Room.h"
#include "TestMusic.h"
#include "Timeline.h"
#include <algorithm>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_tostring.hpp>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace deejai::choice
{
using mix::test::Beat;
using enum TransitionType;

constexpr int rate = 48000;

struct Record
{
    TransitionType type = Cut;
    double beats = 0;
    bool operator==(const Record &) const = default;
};
} // namespace deejai::choice

// So that a test that fails says which transition there was.
template <> struct Catch::StringMaker<std::optional<deejai::choice::Record>>
{
    static std::string convert(const std::optional<deejai::choice::Record> &record)
    {
        if (!record)
            return "none";
        using enum deejai::TransitionType;
        const std::map<deejai::TransitionType, std::string> names{
            {Cut, "cut"}, {Fade, "fade"}, {Crossfade, "crossfade"}, {BassSwap, "bassSwap"}};
        return names.at(record->type) + ", " + std::to_string(record->beats) + " beats";
    }
};

namespace deejai::choice
{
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

// What the app learns about a song. By name, which is also the one of its file.
struct Tune
{
    double bpm = 120;
    std::shared_ptr<const media::AudioAnalysis> analysis;
    // The analysis ended.
    bool known = true;
    // It ended without an answer.
    bool failed = false;
    // The volume that reading the file finds.
    double gainDb = 0;
};
inline std::shared_ptr<const media::AudioAnalysis> analysisOf(const std::string &name, double bpm, int beats, Beat beat,
                                                              std::int64_t tail = 2 * rate / 5)
{
    auto analysis = mix::test::music(name, bpm, "8A", beat, beats);
    // It still sounds a little after its last beat, as most songs do.
    analysis.durationSamples += tail;
    return std::make_shared<const media::AudioAnalysis>(std::move(analysis));
}

// A project whose songs were already read, with the Sala on top of it.
struct Desk
{
    std::unique_ptr<CommandBus> own;
    CommandBus &bus;
    Clock clock;
    std::map<std::string, Tune> tunes;
    std::map<Id, std::string> names;
    // Whether the files at another speed are ready. Without one, the song would be silent.
    bool filesArrive = true;

    // While true, no file finishes being read.
    std::atomic<bool> holdFiles = false;

    const bool ordersQueue;
    const std::optional<std::size_t> mixedAhead;
    // The orders that the app is still choosing. While `holdOrder`, none ends.
    std::vector<std::function<void()>> calculations;
    bool holdOrder = false;
    // Of the shuffle, from when a Room opens.
    static constexpr std::uint64_t randomSeed = 42;
    // Each order that the queue had.
    std::vector<std::string> orders;

    struct Analyses final : SongAnalyses
    {
        explicit Analyses(const Desk &owner) : desk(owner)
        {
        }
        const Desk &desk;
        // The songs whose analysis was read whole, which is slow.
        mutable std::vector<Id> readWhole;

        Status read(const Id &mediaId, const std::optional<Range> &range) const override
        {
            if (range)
                readWhole.push_back(mediaId);
            Status status;
            if (const auto name = desk.names.find(mediaId); name != desk.names.end())
            {
                const auto &tune = desk.tunes.at(name->second);
                status.state = tune.failed ? State::Failed : tune.known ? State::Ready : State::Pending;
            }
            return status;
        }
    } analyses{*this};
    std::unique_ptr<JobManager> jobs;
    std::unique_ptr<room::Room> room;

    explicit Desk(bool automaticOrder = false, std::optional<std::size_t> ahead = std::nullopt)
        : own(std::make_unique<CommandBus>()), bus(*own), ordersQueue(automaticOrder), mixedAhead(ahead),
          jobs(std::make_unique<JobManager>(bus, readingFiles()))
    {
        openRoom();
    }
    // On a project that was opened.
    Desk(CommandBus &opened, std::map<std::string, Tune> known, std::optional<std::size_t> ahead = std::nullopt)
        : bus(opened), ordersQueue(false), mixedAhead(ahead), jobs(std::make_unique<JobManager>(bus, readingFiles()))
    {
        tunes = std::move(known);
        for (const auto &media : bus.snapshot().media)
            names[media.id] = media.title;
        openRoom();
    }
    // Another one remembers nothing, as when the project is opened again. The playback waits at the start.
    void openRoom()
    {
        clock.now = {Transport::State::stopped, 0, rate, true};
        calculations.clear();
        room::Ordering ordering;
        if (ordersQueue)
            ordering.inBackground = [this](std::function<void()> work) { calculations.push_back(std::move(work)); };
        ordering.randomSeed = randomSeed;
        room = std::make_unique<room::Room>(
            bus, *jobs, clock, analyses, [] {}, std::function<void()>{},
            room::Rhythm{[this](const Id &media) -> std::shared_ptr<const media::AudioAnalysis> {
                             const auto &tune = tunes.at(names.at(media));
                             return tune.known ? tune.analysis : nullptr;
                         },
                         [this](const Id &, double) { return filesArrive; }},
            std::move(ordering), mixedAhead);
    }

    // Each file is only its name, and what is in it is already in `tunes`.
    JobManager::Options readingFiles()
    {
        JobManager::Options options;
        options.prepare = [this](const JobRequest &request, const CommandBus &) -> JobManager::Preparation {
            const auto name = std::get<ImportJob>(request).path;
            const auto media = generateId();
            names[media] = name;
            JobDefinition job;
            job.kind = JobKind::ImportMedia;
            job.editsProject = true;
            job.run = [this, name, media, found = ImportResult{media, {}, tunes.at(name).gainDb},
                       length = tunes.at(name).analysis->durationSamples](JobContext &context) -> JobOutcome {
                while (holdFiles && !context.cancelRequested())
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                if (!context.enterFinalStage())
                    return JobCancelled{};
                return JobSuccess{
                    found, "Import", {ImportMediaCommand{media, "media/" + name + ".wav", {}, length, name}}};
            };
            return job;
        };
        options.onChange = [this](const JobStatus &status) {
            if (room)
                room->jobChanged(status);
        };
        return options;
    }
    // One step of the person, as each file that they add is.
    void add(const std::string &name, double bpm, int beats = 96, Beat beat = Beat::Steady, bool known = true,
             std::int64_t tail = 2 * rate / 5, const std::string &artist = {})
    {
        tunes[name] = {bpm, analysisOf(name, bpm, beats, beat, tail), known};
        const auto media = generateId(), entry = generateId();
        names[media] = name;
        REQUIRE(bus.executeGroup(
                       "Add",
                       {ImportMediaCommand{
                            media, "media/" + name + ".wav", {}, tunes[name].analysis->durationSamples, name, artist},
                        AddToQueueCommand{entry, name + ".wav"}, LinkQueueEntryCommand{entry, media}})
                    .ok);
        turns();
    }
    // The analyses of these songs end.
    void learn(const std::vector<std::string> &songs = {})
    {
        for (const auto &name : songs)
            tunes.at(name).known = true;
        JobStatus done;
        done.kind = JobKind::AnalyzeMedia;
        done.state = JobState::Done;
        room->jobChanged(done);
        turns();
    }
    // Enough for the app to do all that it still wants to do.
    void turns(int count = 12)
    {
        while (count-- > 0)
        {
            if (!holdOrder)
                for (const auto &work : std::exchange(calculations, {}))
                    work();
            room->update();
            if (auto now = order(); orders.empty() || orders.back() != now)
                orders.push_back(std::move(now));
        }
    }
    // The playback is at this sample, and the app notices.
    void playAt(std::int64_t sample)
    {
        clock.now.state = Transport::State::playing;
        clock.now.sample = sample;
        turns();
    }

    std::vector<QueueEntry> queue() const
    {
        return bus.snapshot().queue;
    }
    std::string order() const
    {
        std::string line;
        for (const auto &entry : queue())
            line += (line.empty() ? "" : " ") + entry.fileName.substr(0, entry.fileName.find('.'));
        return line;
    }
    QueueEntry entry(const std::string &name) const
    {
        const auto all = queue();
        const auto found = std::ranges::find(
            all, name, [](const QueueEntry &entry) { return entry.fileName.substr(0, entry.fileName.find('.')); });
        REQUIRE(found != all.end());
        return *found;
    }
    // A step of the person, for this song and the one right before it. The app has not looked at it yet.
    void choose(const std::string &name, TransitionType type, double beats)
    {
        const auto all = queue();
        const auto place = std::ranges::find(all, name + ".wav", &QueueEntry::fileName);
        REQUIRE(place != all.end());
        REQUIRE(place != all.begin());
        REQUIRE(
            bus.execute(SetChosenTransitionCommand{place->id, ChosenTransition{type, beats, std::prev(place)->id}}).ok);
    }
    bool undo()
    {
        return bus.undo([&](const auto &now, const auto &proposed) { return room->review(now, proposed); }).ok;
    }
    bool redo()
    {
        return bus.redo([&](const auto &now, const auto &proposed) { return room->review(now, proposed); }).ok;
    }

    std::vector<room::PlacedSong> songs() const
    {
        return room::readTimeline(bus.snapshot()).songs;
    }
    std::string mix() const
    {
        std::string text;
        for (const auto &song : songs())
        {
            text += song.name + ": " + std::to_string(song.start) + " to " + std::to_string(song.end) + ", from " +
                    std::to_string(song.clip.sourceOffsetSamples) + ", speed " + std::to_string(song.clip.speed) +
                    ", fades " + std::to_string(song.clip.fadeInBeats) + " and " +
                    std::to_string(song.clip.fadeOutBeats) + ", curves " + std::to_string(song.volume.size()) +
                    " and " + std::to_string(song.bass ? song.bass->points.size() : 0);
            if (song.transition)
                text += ", change " + std::to_string(int(song.transition->type)) + " in " +
                        std::to_string(song.transition->lengthBeats);
            text += "\n";
        }
        return text;
    }
};

// What the record says of the change into this song.
inline std::optional<Record> changeInto(const Desk &desk, const std::string &name)
{
    const auto songs = desk.songs();
    for (std::size_t i = 1; i < songs.size(); ++i)
        if (songs[i].name == name && songs[i - 1].transition && songs[i - 1].transition->toClipId == songs[i].clip.id)
            return Record{songs[i - 1].transition->type, songs[i - 1].transition->lengthBeats};
    return {};
}
inline const std::optional<Record> automatic = Record{BassSwap, 16}, automaticFar = Record{Fade, 4};
} // namespace deejai::choice
