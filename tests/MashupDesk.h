// A project on the disk with the Sala on top of it, for the tests of the mashups that the AI asks for (RF-21, RF-40,
// #507). The clock, the analyses, the separation of the songs and the sound of the new one are made up. The jobs, the
// Sala and the import that brings the new song into the project are the ones of the app.
#pragma once

#include "ChoiceDesk.h"
#include "JobManager.h"
#include "Room.h"
#include "SongAnalyses.h"
#include "StemCache.h"
#include "TestMusic.h"
#include "WavWriter.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace deejai::mashup
{
using choice::rate;
using mix::test::Beat;
using room::Mashup;
using Known = SongAnalyses::State;
using Names = std::vector<std::string>;

struct Music
{
    double bpm = 120;
    const char *key = "8A";
    Beat beat = Beat::Steady;
    int beats = 96;
    Known analysis = Known::Ready;
    // Two files with the same one are the same music. Without it, the name of the song.
    std::string sound{};
};

struct Desk
{
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / ("deejai-mashup-" + generateId());
    CommandBus bus;
    choice::Clock clock;

    // While one of these is true, that work stays halfway.
    std::atomic<bool> holdReading = false, holdSeparating = false, holdBuilding = false;
    std::atomic<bool> failBuilding = false;
    // Whether it is halfway now.
    std::atomic<bool> isSeparating = false, isBuilding = false;

    struct Analyses final : SongAnalyses
    {
        struct Song
        {
            std::shared_ptr<const media::AudioAnalysis> analysis;
            State state = State::None;
        };
        std::map<Id, Song> songs;

        Status read(const Id &mediaId, const std::optional<Range> &) const override
        {
            Status status;
            if (const auto song = songs.find(mediaId); song != songs.end())
                status.state = song->second.state;
            return status;
        }
        std::shared_ptr<const media::AudioAnalysis> whole(const Id &mediaId) const
        {
            const auto song = songs.find(mediaId);
            return song != songs.end() && song->second.state == State::Ready ? song->second.analysis : nullptr;
        }
    } analyses;
    // By media.
    std::set<Id> separated;
    std::unique_ptr<JobManager> jobs;
    std::unique_ptr<room::Room> room;

    explicit Desk(room::Ordering ordering = {})
    {
        JobManager::Options options;
        options.prepare = [this](const JobRequest &request, const CommandBus &) {
            const auto *file = std::get_if<ImportJob>(&request);
            return file ? read(file->path) : separate(std::get<StemJob>(request).mediaId);
        };
        options.onChange = [this](const JobStatus &status) {
            if (status.kind == JobKind::SeparateStems && status.state == JobState::Done)
                separated.insert(status.subject->mediaId);
            if (room)
                room->jobChanged(status);
        };
        jobs = std::make_unique<JobManager>(bus, std::move(options));
        room = std::make_unique<room::Room>(
            bus, *jobs, clock, analyses, [] {}, [] {},
            room::Rhythm{[this](const Id &media) { return analyses.whole(media); },
                         [](const Id &, double) { return true; }},
            std::move(ordering), std::nullopt,
            room::MashupTools{[this](const StemJob &wanted) { return stemsOf(wanted.mediaId); }, folder,
                              [this](const media::MashupOptions &mashup) { return build(mashup); }});
    }
    ~Desk()
    {
        room.reset();
        jobs.reset();
        std::error_code ignored;
        std::filesystem::remove_all(folder, ignored);
    }
    Desk(const Desk &) = delete;
    Desk &operator=(const Desk &) = delete;

    // Songs that were already read, as in a project that was opened.
    void add(const std::string &name, const Music &music = {})
    {
        add(std::vector{std::pair{name, music}});
    }
    void add(const std::vector<std::pair<std::string, Music>> &songs)
    {
        std::vector<Command> commands;
        for (const auto &[name, music] : songs)
        {
            const auto media = generateId(), entry = generateId();
            const auto analysis = std::make_shared<const media::AudioAnalysis>(mix::test::music(
                music.sound.empty() ? name : music.sound, music.bpm, music.key, music.beat, music.beats));
            analyses.songs[media] = {analysis, music.analysis};
            commands.push_back(
                ImportMediaCommand{media, "media/" + media + ".wav", "hash-" + media, analysis->durationSamples, name});
            commands.push_back(AddToQueueCommand{entry, name + ".wav"});
            commands.push_back(LinkQueueEntryCommand{entry, media});
        }
        REQUIRE(bus.executeGroup("Add", commands).ok);
        turns();
    }
    // A file that the person has just added. With `holdReading`, it stays being read.
    void addFile(const std::string &name)
    {
        room->add({"C:/music/" + name + ".wav"});
        REQUIRE(waitUntil([&] { return jobs->list().back().state != JobState::Queued; }));
    }
    // Another file with the same music.
    void addAgain(const std::string &name)
    {
        const auto media = generateId(), entry = generateId();
        const auto project = bus.snapshot();
        const auto first = *std::ranges::find(project.media, this->media(name), &MediaItem::id);
        analyses.songs[media] = analyses.songs.at(first.id);
        REQUIRE(
            bus.executeGroup("Add", {ImportMediaCommand{media, "media/" + media + ".wav", first.hash,
                                                        first.durationSamples, first.title},
                                     AddToQueueCommand{entry, name + " (2).wav"}, LinkQueueEntryCommand{entry, media}})
                .ok);
        turns();
    }
    // By hand, until it is in the queue.
    void make(const std::string &voice, const std::string &base)
    {
        REQUIRE_FALSE(room->makeMashup(id(voice), id(base)));
        waitEnd();
        finishJobs();
    }
    // As the app made it until 31/12/2026, when the two songs were not in a row: a song like any other, at the end.
    void addOldMashup(const std::string &voice, const std::string &base)
    {
        const auto name = "Voz de " + voice + " com a base de " + base;
        const auto made = generateId(), entry = generateId();
        const auto analysis =
            std::make_shared<const media::AudioAnalysis>(mix::test::music(name, 120, "8A", Beat::Steady, 48));
        analyses.songs[made] = {analysis, Known::Ready};
        const MashupRecipe recipe{{media(voice), 24 * rate, 48 * rate}, {media(base), 0, 24 * rate}};
        REQUIRE_FALSE(recipe.bridge);
        REQUIRE(bus.executeGroup("Add", {ImportMediaCommand{made, "media/" + made + ".wav", "hash-" + made,
                                                            analysis->durationSamples, name, "", recipe},
                                         AddToQueueCommand{entry, name + ".wav"}, LinkQueueEntryCommand{entry, made},
                                         MoveInQueueCommand{entry, bus.queue().back().id, true}})
                    .ok);
        turns();
    }
    // The analysis of a song that the app made ends now. It could go with any other.
    void learnNew(const std::string &name)
    {
        analyses.songs[media(name)].analysis =
            std::make_shared<const media::AudioAnalysis>(mix::test::music(name, 120, "8A"));
        learn(name);
    }
    // The analysis of this song ends now.
    void learn(const std::string &name)
    {
        auto &song = analyses.songs.at(media(name));
        // Another one, as when the app has just made it.
        song = {std::make_shared<const media::AudioAnalysis>(*song.analysis), Known::Ready};
        JobStatus done;
        done.kind = JobKind::AnalyzeMedia;
        done.state = JobState::Done;
        room->jobChanged(done);
        turns();
    }

    void playAt(double seconds)
    {
        clock.now.state = Transport::State::playing;
        clock.now.sample = std::int64_t(seconds * rate);
        turns();
    }

    // The app goes on.
    void turn()
    {
        jobs->pump();
        room->update();
    }
    void turns(int count = 12)
    {
        while (count-- > 0)
            turn();
    }
    template <class Condition> bool waitUntil(Condition condition)
    {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        for (; std::chrono::steady_clock::now() < until; std::this_thread::sleep_for(std::chrono::milliseconds(1)))
        {
            turn();
            if (condition())
                return true;
        }
        return false;
    }
    // Until this step is halfway, where what holds it stops it.
    Mashup waitStep(Mashup::Step step)
    {
        REQUIRE(waitUntil([&] { return (step == Mashup::Step::Building ? isBuilding : isSeparating).load(); }));
        // It told its progress before that.
        turn();
        const auto now = room->state().mashup;
        REQUIRE(now);
        REQUIRE(now->step == step);
        return *now;
    }
    // The notice that tells how it ended.
    room::Notice waitEnd()
    {
        REQUIRE(waitUntil([&] { return !room->state().mashup; }));
        turns();
        const auto notices = room->state().notices;
        REQUIRE_FALSE(notices.empty());
        return notices.back();
    }
    void finishJobs()
    {
        REQUIRE(waitUntil([&] { return std::ranges::all_of(jobs->list(), &JobStatus::finished); }));
        turns();
    }

    // The queue of the project.
    Names names() const
    {
        Names names;
        for (const auto &entry : bus.snapshot().queue)
            names.push_back(entry.fileName.substr(0, entry.fileName.rfind('.')));
        return names;
    }
    QueueEntry entry(const std::string &name) const
    {
        const auto queue = bus.snapshot().queue;
        const auto found = std::ranges::find(queue, name + ".wav", &QueueEntry::fileName);
        INFO("The song " << name);
        REQUIRE(found != queue.end());
        return *found;
    }
    Id id(const std::string &name) const
    {
        return entry(name).id;
    }
    Id media(const std::string &name) const
    {
        return entry(name).mediaId.value();
    }
    bool undo()
    {
        const auto done = bus.undo([this](const auto &now, const auto &then) { return room->review(now, then); }).ok;
        turns();
        return done;
    }
    // What the project has on the disk.
    std::set<std::string> files() const
    {
        std::set<std::string> found;
        std::error_code missing;
        for (const auto &file : std::filesystem::recursive_directory_iterator(folder, missing))
            if (file.is_regular_file())
                found.insert(file.path().lexically_relative(folder).generic_string());
        return found;
    }

  private:
    // Always of the whole song. Nobody measured the voice, so any part of it will do.
    std::shared_ptr<const media::CachedStems> stemsOf(const Id &media) const
    {
        if (!separated.contains(media))
            return nullptr;
        const auto stems = std::make_shared<media::CachedStems>();
        stems->durationSamples = analyses.songs.at(media).analysis->durationSamples;
        return stems;
    }
    JobManager::Preparation read(const std::string &path)
    {
        JobDefinition job{.kind = JobKind::ImportMedia, .editsProject = true};
        job.run = [this, path](JobContext &context) -> JobOutcome {
            waitWhile(holdReading, [&] { return context.cancelRequested(); });
            if (!context.enterFinalStage())
                return JobCancelled{};
            const auto media = generateId();
            return JobSuccess{ImportResult{media},
                              "Import",
                              {ImportMediaCommand{media, "media/" + media + ".wav", "hash-" + media, 48 * rate}}};
        };
        return job;
    }
    JobManager::Preparation separate(const Id &media)
    {
        // As in the app, one that goes on serves whoever asks for the same song.
        for (const auto &job : jobs->list())
            if (job.kind == JobKind::SeparateStems && job.subject->mediaId == media && !job.finished() &&
                job.cancellable)
                return job.id;
        JobDefinition job{.kind = JobKind::SeparateStems, .lengthy = true};
        job.run = [this, media](JobContext &context) -> JobOutcome {
            context.setProgress(0.5);
            isSeparating = true;
            waitWhile(holdSeparating, [&] { return context.cancelRequested(); });
            isSeparating = false;
            if (context.cancelRequested())
                return JobCancelled{};
            return JobSuccess{StemJobResult{media}, {}, {}};
        };
        job.subject = JobSubject{media, {}};
        return job;
    }
    // A short tone in the place of the real mix of the two songs, with the title that the app gives.
    media::MashupResult build(const media::MashupOptions &mashup)
    {
        mashup.onProgress(0.5);
        isBuilding = true;
        waitWhile(holdBuilding, mashup.isCancelled);
        isBuilding = false;
        if (mashup.isCancelled())
            return {media::MashupStatus::Cancelled, {}, {}};
        media::detail::WavWriter file;
        const std::vector<float> sound(std::size_t{2} * rate, 0.1f);
        std::string error;
        bool usedRf64 = false;
        if (failBuilding || !file.open(mashup.outputPath, rate, 2, 0xFFFFFFFF, {}, error))
            return {media::MashupStatus::Error, {}, media::MashupError{media::MashupErrorCode::WriteFailed, error}};
        const auto title = "Voz de " + mashup.voice.songTitle + " com a base de " + mashup.backing.songTitle;
        file.setTitle(title);
        if (!file.writeInterleavedFrames(sound.data(), sound.size() / 2, error) || !file.finalize(usedRf64, error) ||
            file.publishNoOverwrite(mashup.outputPath, error) != media::detail::PublishStatus::Ok)
            return {media::MashupStatus::Error, {}, media::MashupError{media::MashupErrorCode::InternalError, error}};
        return {media::MashupStatus::Ok, media::MashupInfo{rate, 2, rate, title}, {}};
    }
    template <class Stopped> static void waitWhile(const std::atomic<bool> &held, Stopped isStopped)
    {
        while (held && !isStopped())
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
};
} // namespace deejai::mashup
