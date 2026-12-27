// Acceptance tests for the first Sala that plays: files from the disk go in, and the sound of a simulated device comes
// out. Each song is a constant level, so the level says which song is heard and any gap or cut shows.
#include "AutoOrder.h"
#include "ClipTime.h"
#include "DraftSession.h"
#include "ImportJob.h"
#include "KeyEnergyAnalysis.h"
#include "Loudness.h"
#include "PlatformFile.h"
#include "PlaybackSession.h"
#include "ProjectAnalyses.h"
#include "ProjectStretches.h"
#include "Room.h"
#include "TestDevice.h"
#include "TestMusic.h"
#include "Timeline.h"
#include <array>
#include <atomic>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <juce_audio_formats/juce_audio_formats.h>
#include <map>
#include <random>
#include <set>
#include <span>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace
{
using namespace deejai;

constexpr int rate = 48000, block = 256;
// Without a reliable beat, songs change with a crossfade of 3 s (ADR 0009).
constexpr int crossfade = 3 * rate;
// 16-bit PCM and the fades are far more exact than this.
constexpr float tolerance = 0.01f;

// The real energy of the songs of the project, without the model that the rest of the analysis needs.
struct EnergyOnly final : SongAnalyses
{
    EnergyOnly(const CommandBus &project, std::filesystem::path directory) : bus(project), folder(std::move(directory))
    {
    }
    const CommandBus &bus;
    const std::filesystem::path folder;
    mutable std::map<Id, media::KeyEnergyAnalysis> known;

    Status read(const Id &mediaId, const std::optional<Range> &range) const override
    {
        const auto project = bus.snapshot();
        const auto media = std::ranges::find(project.media, mediaId, &MediaItem::id);
        if (media == project.media.end())
            return {};
        Status status;
        status.state = State::Ready;
        Summary summary;
        summary.sampleRate = project.sampleRate;
        summary.durationSamples = media->durationSamples;
        status.summary = summary;
        if (!range)
            return status;
        if (!known.contains(mediaId))
        {
            const auto path = (folder / media::detail::utf8ToPath(media->path)).u8string();
            const juce::File file(juce::String::fromUTF8(reinterpret_cast<const char *>(path.c_str())));
            std::unique_ptr<juce::AudioFormatReader> reader(
                juce::WavAudioFormat{}.createReaderFor(file.createInputStream().release(), true));
            REQUIRE(reader);
            juce::AudioBuffer<float> audio(2, int(reader->lengthInSamples));
            REQUIRE(reader->read(&audio, 0, audio.getNumSamples(), 0, true, true));
            // Both channels are the same in these files.
            known[mediaId] =
                media::analyzeKeyEnergy({audio.getReadPointer(0), std::size_t(audio.getNumSamples())}, rate);
        }
        status.detail.emplace();
        for (const auto &window : known.at(mediaId).energy)
            if (window.startSample >= range->startSample && window.startSample < range->endSample)
                status.detail->energy.emplace_back(window.startSample, window.rmsDbfs);
        return status;
    }
};

struct Sala
{
    juce::ScopedJuceInitialiser_GUI gui;
    juce::File folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
                            .getChildFile("deejai-room-" + juce::Uuid().toString());
    CommandBus bus;
    std::unique_ptr<JobManager> jobs;
    TestManager *devices = nullptr;
    std::unique_ptr<PlaybackSession> playback;
    std::unique_ptr<media::ProjectAnalyses> analyses;
    std::unique_ptr<EnergyOnly> energy;
    std::unique_ptr<room::Room> room;
    // While true, no file finishes being read.
    std::atomic<bool> hold = false;
    // Nobody hears a constant level, so its loudness says nothing about its volume. This is what the reading finds.
    std::atomic<bool> constantLevels = true;
    std::atomic<double> gainDb = 0;
    // Runs before each file is read, in the thread of the reading.
    std::function<void(JobContext &)> beforeReading;
    // How many files the thread of the reading is done with.
    std::atomic<int> filesRead = 0;
    // How many times the page would get a new state, or only the progress of a reading.
    int changes = 0, steps = 0;
    // The beat of the songs made by beat(), by name. The Sala only hears of it while `knowsBeat`, and of a file at
    // another speed while `filesArrive`. Without the file, the engine plays silence.
    struct Tune
    {
        double bpm;
        mix::test::Beat beat;
        std::shared_ptr<const media::AudioAnalysis> analysis;
    };
    std::map<std::string, Tune> tunes;
    // The file of each media. Only one is read at a time.
    std::map<Id, std::string> files;
    std::string reading;
    std::unique_ptr<media::ProjectStretches> stretches;
    bool knowsBeat = true, filesArrive = true;

    // The app only chooses the order in a Sala that is made for it, because the other tests count on the order in which
    // the songs arrive. There, what is known of each song is its tune, and these are the names of the files whose
    // analysis did not end yet, or failed.
    const bool ordersQueue;
    std::set<std::string> pending, failed;
    struct Tunes final : SongAnalyses
    {
        explicit Tunes(const Sala &owner) : sala(owner)
        {
        }
        const Sala &sala;

        Status read(const Id &mediaId, const std::optional<Range> &) const override
        {
            Status status;
            const auto file = sala.files.find(mediaId);
            if (file == sala.files.end())
                return status;
            const auto &analysis = sala.tunes.at(file->second).analysis;
            status.state = sala.pending.contains(file->second)  ? State::Pending
                           : sala.failed.contains(file->second) ? State::Failed
                                                                : State::Ready;
            if (status.state == State::Ready)
            {
                Summary summary;
                summary.sampleRate = analysis->sampleRate;
                summary.durationSamples = analysis->durationSamples;
                status.summary = std::move(summary);
            }
            return status;
        }
    } known{*this};
    // What the Sala asked to run outside the message thread. While `holdOrder`, none of it does.
    std::vector<std::function<void()>> calculations;
    bool holdOrder = false;
    // Each order that the queue had, as in order().
    std::vector<std::string> orders;

    explicit Sala(bool knowsEnergy = false, bool automaticOrder = false) : ordersQueue(automaticOrder)
    {
        REQUIRE(folder.getChildFile("project").createDirectory());
        const auto project = path("project");
        JobManager::Options options;
        options.prepare = [this, project](const JobRequest &request, const CommandBus &current) {
            if (const auto *analyze = std::get_if<AnalyzeJob>(&request))
                return analyses->prepare(*analyze);
            if (const auto *import = std::get_if<ImportJob>(&request))
                reading = juce::File(juce::String::fromUTF8(import->path.c_str())).getFileName().toStdString();
            auto prepared = media::prepareImportJob(request, current, project);
            if (auto *job = std::get_if<JobDefinition>(&prepared))
                job->run = [this, read = std::move(job->run)](JobContext &context) -> JobOutcome {
                    while (hold && !context.cancelRequested())
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    if (beforeReading)
                        beforeReading(context);
                    auto outcome = read(context);
                    if (auto *done = std::get_if<JobSuccess>(&outcome); done && constantLevels)
                        std::get<ImportResult>(done->result).gainDb = gainDb;
                    ++filesRead;
                    return outcome;
                };
            return prepared;
        };
        options.onChange = [this](const JobStatus &status) {
            if (status.result)
                if (const auto *imported = std::get_if<ImportResult>(&*status.result))
                    files[imported->mediaId] = reading;
            // Closing cancels the analyses that are still open, which is announced too.
            if (analyses)
                analyses->jobChanged(status);
            if (stretches)
                stretches->jobChanged(status);
            if (room)
                room->jobChanged(status);
        };
        jobs = std::make_unique<JobManager>(bus, std::move(options));
        // Without the model, every analysis fails. The songs must play anyway.
        analyses = std::make_unique<media::ProjectAnalyses>(*jobs, bus, project, project / "missing.onnx");
        auto manager = std::make_unique<TestManager>();
        devices = manager.get();
        playback = std::make_unique<PlaybackSession>(
            bus, [project](const std::string &file) { return project / media::detail::utf8ToPath(file); },
            std::move(manager),
            [this](const Id &mediaId, double speed) -> std::optional<StretchedFile> {
                const auto file = stretched(mediaId, speed);
                return file ? std::optional(StretchedFile{file->path, file}) : std::nullopt;
            });
        media::ProjectStretches::Options preparing;
        preparing.projectDirectory = project;
        preparing.onChange = [this] { playback->stretchedChanged(); };
        stretches = std::make_unique<media::ProjectStretches>(*jobs, bus, std::move(preparing));
        energy = std::make_unique<EnergyOnly>(bus, project);
        openRoom(ordersQueue ? known : knowsEnergy ? static_cast<const SongAnalyses &>(*energy) : *analyses);
    }
    // Another one remembers nothing, as when the project is opened again.
    void openRoom(const SongAnalyses &songs)
    {
        room::Ordering ordering;
        if (ordersQueue)
            ordering.inBackground = [this](std::function<void()> work) { calculations.push_back(std::move(work)); };
        ordering.randomSeed = 42;
        room = std::make_unique<room::Room>(
            bus, *jobs, *playback, songs, [this] { ++changes; }, [this] { ++steps; },
            room::Rhythm{[this](const Id &mediaId) -> std::shared_ptr<const media::AudioAnalysis> {
                             const auto file = files.find(mediaId);
                             const auto tune = file == files.end() ? tunes.end() : tunes.find(file->second);
                             const bool isKnown = knowsBeat && tune != tunes.end() && !pending.contains(tune->first) &&
                                                  !failed.contains(tune->first);
                             return isKnown ? tune->second.analysis : nullptr;
                         },
                         [this](const Id &mediaId, double speed) { return stretched(mediaId, speed) != nullptr; }},
            std::move(ordering));
    }
    ~Sala()
    {
        room.reset();
        playback.reset();
        stretches.reset();
        analyses.reset();
        jobs.reset();
        folder.deleteRecursively();
    }

    std::filesystem::path path(const juce::String &name) const
    {
        return media::detail::utf8ToPath(folder.getChildFile(name).getFullPathName().toStdString());
    }
    // Returns the absolute path, as a file picker would.
    std::string song(const juce::String &name, float level, double seconds, double silentSeconds = 0)
    {
        juce::AudioBuffer<float> buffer(2, int((seconds + silentSeconds) * rate));
        buffer.clear();
        for (int ch = 0; ch < 2; ++ch)
            std::fill_n(buffer.getWritePointer(ch), int(seconds * rate), level);
        return write(name, buffer);
    }
    // A constant level that the app takes for music. How a change on the beat sounds is for mix/.
    std::string beat(const std::string &name, float level, double bpm, int beats = 48,
                     mix::test::Beat kind = mix::test::Beat::Steady)
    {
        return song(name, level, know(name, bpm, beats, kind));
    }
    // In seconds. The half keeps the rounding from making a file one sample shorter than its analysis.
    static double lengthOf(const media::AudioAnalysis &analysis)
    {
        return (double(analysis.durationSamples) + 0.5) / rate;
    }
    // Returns how long the music has to be, in seconds.
    double know(const std::string &name, double bpm, int beats, mix::test::Beat kind = mix::test::Beat::Steady)
    {
        const auto analysis =
            std::make_shared<const media::AudioAnalysis>(mix::test::music(name, bpm, "8A", kind, beats));
        tunes[name] = {bpm, kind, analysis};
        return lengthOf(*analysis);
    }
    // Music as mix/QueueOrderTests.cpp describes it: with bpm 0 the beat is not reliable. How it sounds says nothing.
    std::string music(const std::string &name, double bpm, std::string_view key = "8A", double energy = -12,
                      int beats = 32)
    {
        const auto kind = bpm > 0 ? mix::test::Beat::Steady : mix::test::Beat::None;
        auto analysis = mix::test::music(name, bpm > 0 ? bpm : 120, key, kind, beats);
        for (auto &window : analysis.keyEnergy.energy)
            window.rmsDbfs = energy;
        const auto seconds = lengthOf(analysis);
        tunes[name + ".wav"] = {bpm, kind, std::make_shared<const media::AudioAnalysis>(std::move(analysis))};
        return song(name + ".wav", 0.3f, seconds);
    }
    // The analysis of this song ends.
    void learn(const std::string &name, bool works = true)
    {
        REQUIRE(pending.erase(name + ".wav") == 1);
        if (!works)
            failed.insert(name + ".wav");
        JobStatus done;
        done.kind = JobKind::AnalyzeMedia;
        done.state = works ? JobState::Done : JobState::Failed;
        room->jobChanged(done);
    }
    // The queue of the project in one line, with the songs already heard and a star on the ones that the person moved.
    std::string order() const
    {
        std::string line;
        for (const auto &entry : bus.snapshot().queue)
            line += (line.empty() ? "" : " ") + entry.fileName.substr(0, entry.fileName.find('.')) +
                    (entry.fixed ? "*" : "");
        return line;
    }
    // Enough time for the app to do all that it still wants to do with the queue.
    void settle()
    {
        for (int i = 0; i < 40; ++i)
            turn();
    }
    // The order that the app leads to, where it stays.
    std::string settled()
    {
        settle();
        return order();
    }
    double untilChange() const
    {
        return double(room->state().playback->changeSample) / rate - position();
    }
    std::shared_ptr<const media::CachedStretch> stretched(const Id &mediaId, double speed) const
    {
        return filesArrive && stretches ? stretches->find(mediaId, speed) : nullptr;
    }
    std::string tone(const juce::String &name, double peakDb, double seconds, double pitch = 1000)
    {
        juce::AudioBuffer<float> buffer(2, int(seconds * rate));
        for (int n = 0; n < buffer.getNumSamples(); ++n)
            for (int ch = 0; ch < 2; ++ch)
                buffer.setSample(ch, n,
                                 juce::Decibels::decibelsToGain(float(peakDb)) *
                                     float(std::sin(juce::MathConstants<double>::twoPi * pitch * n / rate)));
        return write(name, buffer);
    }
    std::string write(const juce::String &name, const juce::AudioBuffer<float> &buffer) const
    {
        const auto file = folder.getChildFile(name);
        std::unique_ptr<juce::OutputStream> stream(file.createOutputStream().release());
        REQUIRE(stream);
        auto writer = juce::WavAudioFormat{}.createWriterFor(
            stream, juce::AudioFormatWriterOptions{}.withSampleRate(rate).withNumChannels(2).withBitsPerSample(16));
        REQUIRE(writer);
        REQUIRE(writer->writeFromAudioSampleBuffer(buffer, 0, buffer.getNumSamples()));
        return file.getFullPathName().toStdString();
    }

    void turn()
    {
        juce::MessageManager::getInstance()->runDispatchLoopUntil(1);
        jobs->pump();
        stretches->update(playback->status().sample);
        if (!holdOrder)
            for (const auto &work : std::exchange(calculations, {}))
                std::thread(work).join();
        room->update();
        if (auto now = ordersQueue ? order() : ""; !now.empty() && (orders.empty() || orders.back() != now))
            orders.push_back(std::move(now));
    }
    template <class Condition> bool waitUntil(Condition &&condition)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (!condition())
        {
            if (std::chrono::steady_clock::now() >= deadline)
                return false;
            turn();
        }
        return true;
    }
    // Waits for the file that is being read, if any, without a turn of the app and without a sample of sound. Reading
    // takes real time, and the device here plays as fast as the machine renders.
    bool waitForReading() const
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (filesRead < started(JobKind::ImportMedia))
        {
            if (std::chrono::steady_clock::now() >= deadline)
                return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return true;
    }
    // Adds the files and waits until all of them can play.
    void add(const std::vector<std::string> &files, std::size_t expected)
    {
        room->add(files);
        REQUIRE(waitUntil([&] {
            const auto state = room->state();
            return state.playback && state.queue.size() + 1 == expected &&
                   std::ranges::all_of(state.queue, &room::QueuedSong::ready);
        }));
    }
    // What the bar of the song does: straight to the engine, and the Sala only notices afterwards.
    void seek(double seconds)
    {
        REQUIRE_FALSE(playback->seek(std::int64_t(seconds * rate)));
        // The engine leaves one point and enters the other with a short fade.
        for (int i = 0; i < 12; ++i)
            hear();
    }
    double position() const
    {
        return double(playback->status().sample) / rate;
    }
    void play()
    {
        REQUIRE_FALSE(room->play());
        REQUIRE(waitUntil([&] { return devices->device().deliver(block).getMagnitude(0, block) > tolerance; }));
    }
    // One block of sound. The app gets a turn every four blocks, about 20 ms of music.
    juce::AudioBuffer<float> hear()
    {
        if (++blocks % 4 == 0)
            turn();
        return devices->device().deliver(block);
    }
    // Every sample must be the given level, so a gap or a click of any size fails.
    void hearOnly(float level, double seconds)
    {
        for (int i = 0; i < int(seconds * rate / block); ++i)
        {
            const auto heard = hear();
            for (int ch = 0; ch < 2; ++ch)
                for (int n = 0; n < block; ++n)
                    if (std::abs(heard.getSample(ch, n) - level) > tolerance)
                    {
                        INFO("block " << i << ", sample " << n << ": " << heard.getSample(ch, n));
                        FAIL("Expected only the level " << level);
                    }
        }
    }
    // Listens until this level is heard alone and returns the seconds it took. On the way, the sound may only go
    // between the two levels.
    double hearChange(float from, float to, double limitSeconds)
    {
        return hearChange(from, to, limitSeconds, std::max(from, to));
    }
    // After a cut. The first sample of a constant level is a step, and the engine plays it whole, like the start of any
    // loud song. For 4 ms the end of the other one is still under it.
    double hearCut(float from, float to)
    {
        return hearChange(from, to, 6, from + to);
    }
    double hearChange(float from, float to, double limitSeconds, float highest)
    {
        const auto low = std::min(from, to) - tolerance, high = highest + tolerance;
        for (int i = 0; i < int(limitSeconds * rate / block); ++i)
        {
            const auto heard = hear().findMinMax(0, 0, block);
            INFO("block " << i << ": " << heard.getStart() << " to " << heard.getEnd());
            REQUIRE(heard.getStart() > low);
            REQUIRE(heard.getEnd() < high);
            if (std::abs(heard.getStart() - to) < tolerance / 4 && std::abs(heard.getEnd() - to) < tolerance / 4)
                return double(i * block) / rate;
        }
        FAIL("The level " << to << " never came alone");
        return 0;
    }

    CommandResult undo()
    {
        return bus.undo([&](const auto &current, const auto &proposed) { return room->review(current, proposed); });
    }
    CommandResult redo()
    {
        return bus.redo([&](const auto &current, const auto &proposed) { return room->review(current, proposed); });
    }

    std::string now() const
    {
        const auto state = room->state();
        return state.playback ? state.playback->song.name : "";
    }
    std::vector<std::string> next() const
    {
        std::vector<std::string> names;
        for (const auto &queued : room->state().queue)
            names.push_back(queued.song.name);
        return names;
    }
    std::vector<std::string> played() const
    {
        std::vector<std::string> names;
        for (const auto &song : room->state().played)
            names.push_back(song.name);
        return names;
    }
    Id id(const std::string &name) const
    {
        for (const auto &queued : room->state().queue)
            if (queued.song.name == name)
                return queued.song.id;
        FAIL("Not in the queue: " << name);
        return {};
    }
    // The queue of the project, with the songs already heard. A star marks the ones that the person moved.
    std::vector<std::string> kept() const
    {
        std::vector<std::string> names;
        for (const auto &entry : bus.snapshot().queue)
            names.push_back(entry.fileName + (entry.fixed ? "*" : ""));
        return names;
    }
    bool allReady() const
    {
        return std::ranges::all_of(room->state().queue, &room::QueuedSong::ready);
    }
    bool nothingRuns() const
    {
        return std::ranges::all_of(jobs->list(), &JobStatus::finished);
    }
    std::ptrdiff_t started(JobKind kind) const
    {
        const auto all = jobs->list();
        return std::ranges::count(all, kind, &JobStatus::kind);
    }
    std::uint64_t blocks = 0;
};

using Names = std::vector<std::string>;

TEST_CASE("Ten files become one mix, in the order they were chosen, without silence between them", "[room][ten]")
{
    Sala sala;
    constexpr int seconds = 7;
    std::vector<std::string> files;
    std::vector<float> levels;
    for (int i = 0; i < 9; ++i)
    {
        // Neighbours are at least 0.1 apart: 0.2, 0.45, 0.3, 0.55...
        levels.push_back(0.2f + 0.05f * float(i) + (i % 2 ? 0.2f : 0.0f));
        files.push_back(sala.song(juce::String("song ") + juce::String(i + 1) + ".wav", levels.back(), seconds));
    }
    // The same file can be in the queue twice.
    files.push_back(files.front());
    levels.push_back(levels.front());

    sala.add(files, 10);
    REQUIRE(sala.now() == "song 1");
    REQUIRE(sala.next() ==
            Names{"song 2", "song 3", "song 4", "song 5", "song 6", "song 7", "song 8", "song 9", "song 1"});

    sala.play();
    std::int64_t samples = 0;
    std::size_t playing = 0;
    bool silent = false;
    while (!silent)
    {
        const auto heard = sala.hear().findMinMax(0, 0, block);
        samples += block;
        REQUIRE(samples < 60 * rate);
        // The last song ends in silence, and only the last.
        silent = heard.getEnd() < tolerance;
        INFO("song " << playing + 1 << ", " << heard.getStart() << " to " << heard.getEnd());
        if (playing + 1 < levels.size() && std::abs(heard.getStart() - levels[playing + 1]) < tolerance / 4 &&
            std::abs(heard.getEnd() - levels[playing + 1]) < tolerance / 4)
            ++playing;
        if (playing + 1 < levels.size())
        {
            REQUIRE(heard.getStart() > std::min(levels[playing], levels[playing + 1]) - tolerance);
            REQUIRE(heard.getEnd() < std::max(levels[playing], levels[playing + 1]) + tolerance);
        }
    }
    REQUIRE(playing + 1 == levels.size());
    // Each change shares 3 s. Half a second covers what play() already heard.
    REQUIRE(std::abs(double(samples) / rate - (10 * seconds - 9 * 3)) < 0.5);
    REQUIRE(sala.waitUntil([&] { return sala.playback->status().state != Transport::State::playing; }));
    REQUIRE(sala.next().empty());
}

TEST_CASE("Songs recorded at different levels are heard equally loud, from the first one", "[room][volume]")
{
    Sala sala;
    sala.constantLevels = false;
    sala.add({sala.tone("quiet.wav", -24, 8), sala.tone("loud.wav", -4, 8)}, 2);
    sala.play();
    const auto loudnessFor = [&](double seconds) {
        media::LoudnessMeter meter(rate, 2);
        for (int i = 0; i < int(seconds * rate / block); ++i)
        {
            const auto heard = sala.hear();
            for (int n = 0; n < block; ++n)
                meter.add(std::array{heard.getSample(0, n), heard.getSample(1, n)});
        }
        return meter.result().integratedLufs.value_or(-100);
    };
    // One plays alone up to 5 s, and the other from 8 s.
    const auto quiet = loudnessFor(4);
    loudnessFor(4.5);
    const auto loud = loudnessFor(4);
    CAPTURE(quiet, loud);
    CHECK(sala.now() == "loud");
    CHECK(std::abs(quiet - media::kTargetLufs) < 1);
    CHECK(std::abs(loud - media::kTargetLufs) < 1);
}

TEST_CASE("A file that does not open leaves the queue with a warning, and the others play", "[room][broken]")
{
    Sala sala;
    const auto broken = sala.folder.getChildFile("broken.mp3");
    REQUIRE(broken.replaceWithText("not audio"));
    const auto first = sala.song("first.wav", 0.5f, 7), second = sala.song("second.wav", 0.3f, 7);
    sala.room->add({first, broken.getFullPathName().toStdString(), second});
    REQUIRE(sala.waitUntil([&] {
        return !sala.room->state().notices.empty() && sala.next() == Names{"second"} &&
               sala.room->state().queue.front().ready;
    }));
    REQUIRE(sala.now() == "first");

    const auto notices = sala.room->state().notices;
    REQUIRE(notices.size() == 1);
    REQUIRE(notices.front().tone == room::Notice::Tone::Error);
    REQUIRE(notices.front().canRetry);
    REQUIRE(notices.front().text.find("broken.mp3") != std::string::npos);
    // Only the name: the screen never needs the folder.
    REQUIRE(notices.front().text.find(sala.folder.getFileName().toStdString()) == std::string::npos);
    sala.play();
    sala.hearChange(0.5f, 0.3f, 8);

    // After the person replaces the file, trying again puts it at the end.
    REQUIRE(juce::File(juce::String::fromUTF8(first.c_str())).copyFileTo(broken));
    sala.room->retryNotice(notices.front().id);
    REQUIRE(sala.waitUntil([&] { return sala.next() == Names{"broken"} && sala.room->state().queue.front().ready; }));
    REQUIRE(sala.room->state().notices.empty());
}

TEST_CASE("A file whose name is not text stays out with a warning, and the others play", "[room][broken]")
{
    Sala sala;
    const auto good = sala.song("good.wav", 0.5f, 7);
    // Half of an emoji, which Windows accepts. Some programs cut long names there.
    const auto cut = sala.folder.getChildFile("Maré ").getFullPathName().toStdString() + "\xED\xA0\xBC";
    sala.room->add({cut + ".wav", good});
    REQUIRE(sala.waitUntil([&] { return sala.now() == "good"; }));
    REQUIRE(sala.next().empty());
    auto notices = sala.room->state().notices;
    REQUIRE(notices.size() == 1);
    REQUIRE(notices.front().text.starts_with("“Maré …” ficou de fora"));
    // The same name would fail again.
    REQUIRE_FALSE(notices.front().canRetry);

    // One warning is enough for all the songs of a folder with such a name.
    sala.room->add({cut + "/1.wav", cut + "/2.wav", cut + "/3.wav"});
    notices = sala.room->state().notices;
    REQUIRE(notices.size() == 2);
    REQUIRE(notices.back().text.starts_with("“1.wav” e mais 2 ficaram de fora"));
    REQUIRE(notices.back().text.find("pasta") != std::string::npos);
}

TEST_CASE("Changing what comes next never touches the song that plays", "[room][edit]")
{
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 12), sala.song("b.wav", 0.2f, 7), sala.song("c.wav", 0.35f, 7)}, 3);
    sala.play();
    sala.hearOnly(0.5f, 1);

    // Each edit is heard for a while, because the engine finishes it after the call.
    sala.room->add({sala.song("d.wav", 0.25f, 7)});
    sala.hearOnly(0.5f, 1.5);
    // It shows in the queue before it is read.
    REQUIRE(
        sala.waitUntil([&] { return sala.next() == Names{"b", "c", "d"} && sala.room->state().queue.back().ready; }));
    REQUIRE_FALSE(sala.room->move(sala.id("c"), std::nullopt));
    REQUIRE(sala.next() == Names{"c", "b", "d"});
    sala.hearOnly(0.5f, 0.5);
    REQUIRE_FALSE(sala.room->remove(sala.id("b")));
    REQUIRE(sala.next() == Names{"c", "d"});
    sala.hearOnly(0.5f, 0.5);

    // One step for each thing that the person did, and nothing that the app did alone.
    const auto review = [&](const ProjectSnapshot &current, const ProjectSnapshot &proposed) {
        return sala.room->review(current, proposed);
    };
    REQUIRE(sala.bus.undo(review).ok);
    REQUIRE(sala.next() == Names{"c", "b", "d"});
    sala.hearOnly(0.5f, 0.5);
    REQUIRE(sala.bus.undo(review).ok);
    REQUIRE(sala.next() == Names{"b", "c", "d"});
    // Dropping a song where it already is does nothing, so there is still something to redo.
    REQUIRE_FALSE(sala.room->move(sala.id("c"), sala.id("b")));
    REQUIRE(sala.kept() == Names{"a.wav", "b.wav", "c.wav", "d.wav"});
    sala.hearOnly(0.5f, 0.5);
    REQUIRE(sala.bus.redo(review).ok);
    REQUIRE(sala.next() == Names{"c", "b", "d"});
    sala.hearOnly(0.5f, 0.5);

    sala.hearChange(0.5f, 0.35f, 10);
    REQUIRE(sala.now() == "c");
    REQUIRE(sala.next() == Names{"b", "d"});
}

TEST_CASE("Next changes songs in a few seconds, without silence, and only once", "[room][next]")
{
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 30), sala.song("b.wav", 0.2f, 9)}, 2);
    sala.add({sala.song("c.wav", 0.35f, 9)}, 3);
    sala.play();
    sala.hearOnly(0.5f, 1);

    REQUIRE(sala.room->state().playback->endSample == 30 * rate);
    REQUIRE_FALSE(sala.room->next());
    // The song now ends with the change, so the bar has less to offer. See below for the 5 s.
    REQUIRE(sala.room->state().playback->endSample < 7 * rate);
    // It says why the button cannot be used until the change is over.
    const auto reason = sala.room->state().blocked.next;
    REQUIRE(reason);
    const auto again = sala.room->next();
    REQUIRE(again);
    REQUIRE(again->message == *reason);

    // Up to 2 s to prepare the change, and 3 s of crossfade.
    REQUIRE(sala.hearChange(0.5f, 0.2f, 6) > 2.5);
    REQUIRE(sala.now() == "b");
    REQUIRE(sala.next() == Names{"c"});
    REQUIRE_FALSE(sala.room->state().blocked.next);

    // Undo takes back the last thing that the person did, adding "c", and not the change that was already heard.
    REQUIRE(
        sala.bus.undo([&](const auto &current, const auto &proposed) { return sala.room->review(current, proposed); })
            .ok);
    REQUIRE(sala.now() == "b");
    REQUIRE(sala.next().empty());
    sala.hearOnly(0.2f, 1);
}

TEST_CASE("While the music plays, what was heard cannot be undone, and pausing frees it", "[room][heard]")
{
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 10)}, 1);
    sala.play();
    sala.hearOnly(0.5f, 1);
    const auto review = [&](const ProjectSnapshot &current, const ProjectSnapshot &proposed) {
        return sala.room->review(current, proposed);
    };

    const auto reason = sala.room->state().blocked.undo;
    REQUIRE(reason);
    const auto before = sala.bus.snapshot();
    const auto refused = sala.bus.undo(review);
    REQUIRE_FALSE(refused.ok);
    REQUIRE(refused.error->code == ErrorCode::HistoryRefused);
    REQUIRE(refused.error->message == *reason);
    REQUIRE(sala.bus.snapshot() == before);
    sala.hearOnly(0.5f, 1);

    REQUIRE_FALSE(sala.room->pause());
    REQUIRE_FALSE(sala.room->state().blocked.undo);
    REQUIRE(sala.bus.undo(review).ok);
    REQUIRE_FALSE(sala.room->state().playback);
    REQUIRE(sala.next().empty());
}

TEST_CASE("Undoing during a paused change of songs goes on from the same point", "[room][heard]")
{
    Sala sala;
    sala.add({sala.song("first.wav", 0.5f, 7), sala.song("second.wav", 0.3f, 7)}, 2);
    sala.play();
    REQUIRE(sala.waitUntil([&] {
        sala.hear();
        return sala.playback->status().sample > 5 * rate;
    }));
    REQUIRE_FALSE(sala.room->pause());
    const auto paused = sala.playback->status().sample;

    // What a command did to a song that was heard also comes back, and alone.
    const auto before = sala.bus.snapshot();
    REQUIRE(sala.bus.execute(SetClipSpeedCommand{before.tracks.front().clips.front().id, 1.1}).ok);
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.bus.snapshot() == before);

    // The first song still had 2 s to go when the second one covered it.
    REQUIRE(sala.undo().ok);
    sala.turn();
    REQUIRE(sala.now() == "first");
    REQUIRE(sala.playback->status().sample == paused);
}

// What the app adds to the songs of the mix when it puts a transition between them.
std::vector<Command> transitionSound(const ProjectSnapshot &project, const std::string &from, const std::string &to)
{
    const auto trackOf = [&](const std::string &name) {
        return *std::ranges::find(project.tracks, name, &Track::name);
    };
    std::vector<Command> commands;
    for (const auto &track : {trackOf(from), trackOf(to)})
    {
        const auto start = track.clips[0].startBeat;
        const auto eq = generateId();
        commands.push_back(AddEffectCommand{eq, track.id, "eq3", {}});
        commands.push_back(AddAutomationPointsCommand{track.id, eq + ".lowGainDb", {{start, 0}, {start + 9, -6}}});
        commands.push_back(AddAutomationPointsCommand{track.id, "volumeDb", {{start, 0}, {start + 4, -9}}});
    }
    commands.push_back(SetTransitionInfoCommand{generateId(), TransitionType::Crossfade, trackOf(from).clips[0].id,
                                                trackOf(to).clips[0].id, 5});
    return commands;
}

TEST_CASE("What a transition wrote in a song is heard the same after any change of the queue", "[room][keeps]")
{
    Sala sala;
    // All that is heard, and the records.
    const auto mix = [&] {
        auto project = sala.bus.snapshot();
        std::ranges::sort(project.tracks, {}, &Track::name);
        for (auto &track : project.tracks)
            std::ranges::sort(track.automation, {}, &AutomationCurve::param);
        return std::pair(project.tracks, project.transitions);
    };
    // A song of 5 s starts every 2.5 s.
    sala.add({sala.song("a.wav", 0.5f, 5), sala.song("b.wav", 0.4f, 5), sala.song("c.wav", 0.3f, 5)}, 3);
    const auto plain = sala.bus.snapshot();
    REQUIRE(sala.bus.executeAutomaticGroup("Transition", transitionSound(plain, "a", "b")).ok);
    const auto three = mix();

    // When the last song was added, none had been read. The two that stay sound as they did.
    REQUIRE(sala.undo().ok);
    const auto written = sala.bus.snapshot();
    const auto two = mix();
    auto expected = three;
    expected.first.pop_back();
    expected.first.back().clips[0].fadeOutBeats = 0;
    REQUIRE(two == expected);
    REQUIRE(sala.redo().ok);
    REQUIRE(mix() == three);

    // The second song goes 2.5 s later, and no longer follows the first one.
    REQUIRE_FALSE(sala.room->move(sala.id("c"), std::nullopt));
    REQUIRE(sala.next() == Names{"c", "b"});
    REQUIRE(mix().second.empty());
    const auto moved = sala.bus.snapshot();
    REQUIRE(sala.undo().ok);
    REQUIRE(mix() == three);
    REQUIRE_FALSE(sala.room->remove(sala.id("c")));
    REQUIRE(mix() == two);
    REQUIRE(sala.undo().ok);
    REQUIRE(mix() == three);

    REQUIRE(sala.undo().ok);
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.kept() == Names{"a.wav"});
    const auto first = sala.bus.snapshot();

    sala.room.reset();
    sala.playback.reset();
    PlaybackEngine engine(
        [&](const std::string &file) { return sala.path("project") / media::detail::utf8ToPath(file); });
    const auto render = [&](const ProjectSnapshot &project, double from) {
        engine.apply(project);
        return engine.render(std::int64_t(from * rate), 2 * rate)[0];
    };
    // The largest difference between the two.
    const auto distance = [](const std::vector<float> &a, const std::vector<float> &b) {
        double largest = 0;
        for (std::size_t i = 0; i < a.size(); ++i)
            largest = std::max(largest, double(std::abs(a[i] - b.at(i))));
        return largest;
    };
    // While each song is heard alone.
    const auto a = render(written, 0), b = render(written, 5.5);
    REQUIRE(distance(a, render(plain, 0)) > 0.1);
    REQUIRE(distance(b, std::vector<float>(b.size(), 0.4f)) > 0.1);
    REQUIRE(distance(a, render(first, 0)) == 0);
    REQUIRE(distance(b, render(moved, 8)) < 1e-4);
}

TEST_CASE("A file that does not open is nothing to undo, also when the others have a transition", "[room][keeps]")
{
    Sala sala;
    const auto broken = sala.folder.getChildFile("broken.wav");
    REQUIRE(broken.replaceWithText("Not a sound"));
    sala.room->add({sala.song("a.wav", 0.5f, 5), sala.song("b.wav", 0.4f, 5), broken.getFullPathName().toStdString()});
    REQUIRE(sala.waitUntil([&] { return sala.kept() == Names{"a.wav", "b.wav"} && sala.allReady(); }));
    REQUIRE(sala.bus.executeAutomaticGroup("Transition", transitionSound(sala.bus.snapshot(), "a", "b")).ok);
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.kept() == Names{"a.wav"});
}

TEST_CASE("How a song sounds is an edit of its own, also while it plays", "[room][keeps]")
{
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 10), sala.song("b.wav", 0.4f, 10)}, 2);
    sala.play();
    sala.hearOnly(0.5f, 1);
    const auto before = sala.bus.snapshot();
    const auto &track = std::ranges::find(before.tracks, "a", &Track::name)->id;
    REQUIRE(sala.bus.execute(AddAutomationPointsCommand{track, "volumeDb", {{0, 0}, {20, -12}}}).ok);
    const auto after = sala.bus.snapshot();
    sala.turn();
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.bus.snapshot() == before);
    REQUIRE(sala.redo().ok);
    REQUIRE(sala.bus.snapshot() == after);
}

// The songs of the mix, in the order in which they play.
std::vector<room::PlacedSong> placed(const Sala &sala)
{
    return room::readTimeline(sala.bus.snapshot()).songs;
}
double seconds(std::int64_t samples)
{
    return double(samples) / rate;
}
// How far a point of the project is from the nearest beat of a song that is playing there, in seconds.
double offBeat(const Sala &sala, const room::PlacedSong &song, double place)
{
    const auto &tune = sala.tunes.at(song.name + ".wav");
    const auto start = seconds(song.start - heardRange(song.clip).start);
    double nearest = 1e9;
    for (int i = 0; i < 200; ++i)
        nearest = std::min(nearest,
                           std::abs(start + mix::test::beatSecond(i, tune.bpm, tune.beat) / song.clip.speed - place));
    return nearest;
}
// The worst beat of the song that enters, while both sound.
double worstBeat(const Sala &sala, const room::PlacedSong &from, const room::PlacedSong &to)
{
    const auto &tune = sala.tunes.at(to.name + ".wav");
    const auto start = seconds(to.start - heardRange(to.clip).start);
    double worst = 0;
    int heard = 0;
    for (int i = 0; i < 200; ++i)
        if (const auto place = start + mix::test::beatSecond(i, tune.bpm, tune.beat) / to.clip.speed;
            place >= seconds(to.start) && place < seconds(from.end))
        {
            worst = std::max(worst, offBeat(sala, from, place));
            ++heard;
        }
    REQUIRE(heard > 1);
    return worst;
}
// ADR 0009: farther than this, two beats are heard as two.
constexpr double sameBeat = 0.035;

TEST_CASE("At the end of a song the next one enters on its beat, or in 3 s when the beats do not fit", "[room][rhythm]")
{
    Sala sala;
    sala.add({sala.beat("one.wav", 0.5f, 120), sala.beat("two.wav", 0.4f, 124), sala.beat("three.wav", 0.3f, 118),
              sala.beat("far.wav", 0.35f, 90), sala.beat("loose.wav", 0.45f, 120, 48, mix::test::Beat::None)},
             5);
    const auto songs = placed(sala);
    REQUIRE(songs.size() == 5);
    REQUIRE(songs[0].clip.speed == 1);

    // Close speeds: 16 beats together, with the next song at the speed of the one that plays.
    for (std::size_t i = 0; i < 2; ++i)
    {
        INFO("after " << songs[i].name);
        const auto &from = songs[i], &to = songs[i + 1];
        REQUIRE(to.clip.speed != 1);
        REQUIRE(std::abs(to.clip.speed - 1) < 0.06);
        REQUIRE(worstBeat(sala, from, to) < sameBeat);
        const auto beat = 60 / sala.tunes.at(from.name + ".wav").bpm / from.clip.speed;
        REQUIRE(std::abs(seconds(from.end - to.start) - 16 * beat) < 0.05);
        REQUIRE(from.transition);
        REQUIRE(from.transition->type == TransitionType::BassSwap);
        REQUIRE(from.transition->toClipId == to.clip.id);
        REQUIRE(from.transition->lengthBeats == 16);
        // Only one bass at a time.
        REQUIRE(from.bass);
        REQUIRE(to.bass);
        // A song is heard to its end: what is left out is less than a block of 16.
        REQUIRE(seconds(from.fileSamples - from.clip.sourceOffsetSamples - from.clip.lengthSamples) < 16 * beat);
    }

    // Too far apart: the next one rises at its own speed while this one falls, from a beat on.
    REQUIRE(songs[3].clip.speed == 1);
    REQUIRE(songs[2].transition);
    REQUIRE(songs[2].transition->type == TransitionType::Fade);
    REQUIRE(songs[2].transition->lengthBeats == 4);
    REQUIRE(offBeat(sala, songs[2], seconds(songs[3].start)) < sameBeat);
    REQUIRE_FALSE(songs[2].volume.empty());
    REQUIRE_FALSE(songs[3].volume.empty());

    // Without a beat to follow: the 3 s of always.
    REQUIRE(songs[4].clip.speed == 1);
    REQUIRE(songs[3].end - songs[4].start == crossfade);
    REQUIRE(songs[3].transition);
    REQUIRE(songs[3].transition->type == TransitionType::Crossfade);
    REQUIRE_FALSE(songs[4].transition);
}

TEST_CASE("The next song is heard at the speed of the one that plays, without a hole", "[room][ready]")
{
    Sala sala;
    // High enough for the EQ of the change to leave them alone.
    sala.add({sala.tone("a.wav", -12, sala.know("a.wav", 120, 48), 3000),
              sala.tone("b.wav", -12, sala.know("b.wav", 124, 48), 4000)},
             2);
    const auto songs = placed(sala);
    REQUIRE(songs[1].clip.speed != 1);
    REQUIRE(sala.waitUntil([&] { return sala.stretched(songs[1].clip.mediaId, songs[1].clip.speed); }));
    sala.play();
    sala.seek(seconds(songs[1].start) - 3);
    const auto whole = 0.25f / std::sqrt(2.f);
    float quietest = 1;
    while (sala.position() < seconds(songs[0].end) + 0.5)
        quietest = std::min(quietest, sala.hear().getRMSLevel(0, 0, block));
    // Half of each in the middle of the change.
    REQUIRE(quietest > whole / 2);
    // The file arrived in time, so nothing was changed on the way.
    REQUIRE(placed(sala) == songs);
    for (int i = 0; i < 200; ++i)
        REQUIRE(std::abs(sala.hear().getRMSLevel(0, 0, block) - whole) < 0.02f);
}

TEST_CASE("Without the file at the other speed the songs change in 3 s, and never in silence", "[room][unready]")
{
    enum class Late
    {
        Never,
        File,
        Analysis
    };
    struct Case
    {
        double from, to;
        int beats;
        Late late;
    };
    // In the second one the change on the beat is shorter than 3 s, so the 3 s have to start sooner than it.
    const auto [from, to, beats, late] = GENERATE(Case{120, 124, 48, Late::Never}, Case{170, 174, 24, Late::Never},
                                                  Case{120, 124, 48, Late::File}, Case{120, 124, 48, Late::Analysis});
    INFO(from << " to " << to << " BPM, " << int(late));
    Sala sala;
    sala.filesArrive = false;
    sala.knowsBeat = late != Late::Analysis;
    sala.add({sala.beat("a.wav", 0.5f, from, beats), sala.beat("b.wav", 0.4f, to, beats)}, 2);
    const auto planned = placed(sala);
    // While there is time, the project asks for the file.
    REQUIRE((planned[1].clip.speed != 1) == sala.knowsBeat);

    // From here on, one of the two changes would start in less than 2 s, and nothing changes that close.
    const auto onBeat = late == Late::Analysis ? 16.24 : seconds(planned[1].start);
    const auto last = std::min(onBeat, seconds(planned[0].fileSamples) - 3) - 2;
    sala.play();
    sala.seek(last - 0.8);
    sala.hearOnly(0.5f, 1);
    REQUIRE(sala.position() > last);
    REQUIRE(sala.position() < last + 0.4);
    const auto decided = placed(sala);
    REQUIRE(decided[1].clip.speed == 1);
    REQUIRE(decided[0].end - decided[1].start == crossfade);
    REQUIRE(decided[0].end == decided[0].fileSamples);
    for (const auto &song : decided)
    {
        REQUIRE(song.volume.empty());
        REQUIRE_FALSE(song.bass);
    }

    // Too late for this change.
    sala.knowsBeat = true;
    if (late != Late::Never)
    {
        sala.filesArrive = true;
        sala.playback->stretchedChanged();
        JobStatus analyzed;
        analyzed.kind = JobKind::AnalyzeMedia;
        analyzed.state = JobState::Done;
        sala.room->jobChanged(analyzed);
    }
    sala.hearChange(0.5f, 0.4f, 12);
    REQUIRE(sala.now() == "b");
    sala.hearOnly(0.4f, 1);
    REQUIRE(placed(sala)[0] == decided[0]);
    REQUIRE(placed(sala)[1].start == decided[1].start);
    REQUIRE(placed(sala)[1].clip.speed == 1);
}

// Next was pressed on another day, so only the mix that was opened says where the first song gives way (#320).
TEST_CASE("Opened again without the file at the other speed, a song still gives way where it was saved, with sound",
          "[room][reopenedLateSound]")
{
    const bool analyzed = GENERATE(true, false);
    INFO((analyzed ? "already analyzed" : "not analyzed yet"));
    Sala sala;
    sala.add({sala.beat("a.wav", 0.5f, 120), sala.beat("b.wav", 0.4f, 124)}, 2);
    const auto whole = placed(sala)[0].end;
    const auto isReady = [&] {
        const auto clip = placed(sala)[1].clip;
        return clip.speed != 1 && sala.stretched(clip.mediaId, clip.speed);
    };
    REQUIRE(sala.waitUntil(isReady));
    sala.play();
    sala.seek(8);
    REQUIRE_FALSE(sala.room->next(room::SongChange::Transition));
    REQUIRE_FALSE(sala.room->pause());
    const auto saved = placed(sala);
    REQUIRE(saved[0].end < whole - 5 * rate);
    REQUIRE(isReady());

    REQUIRE_FALSE(sala.playback->stop());
    sala.filesArrive = false;
    sala.knowsBeat = analyzed;
    sala.playback->stretchedChanged();
    sala.openRoom(*sala.analyses);
    sala.settle();
    REQUIRE(placed(sala) == saved);

    sala.play();
    sala.seek(seconds(saved[1].start) - 4);
    // 4 s until the change and 3 s of it. Any silence on the way is an error.
    CHECK(sala.hearChange(0.5f, 0.4f, 8) > 6);
    CHECK(sala.now() == "b");
    sala.hearOnly(0.4f, 1);
}

TEST_CASE("Undo does not touch the song that plays, even if the app changed it after that step", "[room][travels]")
{
    Sala sala;
    sala.knowsBeat = false;
    sala.add({sala.beat("a.wav", 0.5f, 120), sala.beat("b.wav", 0.4f, 124), sala.beat("c.wav", 0.3f, 118),
              sala.beat("d.wav", 0.35f, 122)},
             4);
    REQUIRE_FALSE(sala.room->move(sala.id("d"), sala.id("b")));
    REQUIRE(sala.next() == Names{"b", "d", "c"});
    // Only now the app learns the beat, and rebuilds every change by itself.
    sala.knowsBeat = true;
    JobStatus analyzed;
    analyzed.kind = JobKind::AnalyzeMedia;
    analyzed.state = JobState::Done;
    sala.room->jobChanged(analyzed);
    REQUIRE(sala.waitUntil([&] {
        const auto song = placed(sala)[1];
        return song.clip.speed != 1 && sala.stretched(song.clip.mediaId, song.clip.speed);
    }));
    sala.play();
    sala.seek(seconds(placed(sala)[0].end) + 1);
    sala.hearOnly(0.4f, 0.5);
    const auto before = placed(sala);
    // Everything of the song that plays but its end, which follows the next one.
    const auto check = [&](const Names &next) {
        REQUIRE(sala.next() == next);
        const auto after = placed(sala);
        REQUIRE(after[0] == before[0]);
        REQUIRE(after[1].start == before[1].start);
        REQUIRE(after[1].clip.speed == before[1].clip.speed);
        REQUIRE(after[1].clip.sourceOffsetSamples == before[1].clip.sourceOffsetSamples);
        REQUIRE(after[1].clip.fadeInBeats == before[1].clip.fadeInBeats);
        REQUIRE(after[1].bass);
        REQUIRE(after[1].bass->eq == before[1].bass->eq);
        const auto entry = [&](const room::PlacedSong &song) {
            auto points = song.bass->points;
            std::erase_if(points, [&](const AutomationPoint &point) {
                return startSample(point.beat, rate, sala.bus.snapshot().tempo.bpm) > sala.position() * rate;
            });
            return points;
        };
        REQUIRE_FALSE(entry(before[1]).empty());
        REQUIRE(entry(after[1]) == entry(before[1]));
        // What comes next follows the beat too.
        for (std::size_t i = 1; i < 3; ++i)
            REQUIRE(worstBeat(sala, after[i], after[i + 1]) < sameBeat);
        sala.hearOnly(0.4f, 0.5);
    };
    REQUIRE(sala.undo().ok);
    check({"c", "d"});
    REQUIRE(sala.redo().ok);
    check({"d", "c"});
}

TEST_CASE("Back in the song, the change on the beat comes again if there is time for its file", "[room][returns]")
{
    Sala sala;
    sala.filesArrive = false;
    sala.add({sala.beat("a.wav", 0.5f, 120), sala.beat("b.wav", 0.4f, 124)}, 2);
    const auto planned = placed(sala);
    const auto change = seconds(planned[1].start);
    REQUIRE(planned[1].clip.speed != 1);
    sala.play();
    // The change would start in less than 2 s, and its file is not there.
    sala.seek(change - 1.8);
    sala.hearOnly(0.5f, 0.2);
    const auto decided = placed(sala);
    REQUIRE(decided[1].clip.speed == 1);
    REQUIRE(decided[0].end - decided[1].start == crossfade);
    sala.filesArrive = true;

    SECTION("with time")
    {
        sala.seek(change - 6);
        sala.hearOnly(0.5f, 1);
        REQUIRE(placed(sala) == planned);
        REQUIRE(sala.waitUntil([&] { return sala.stretched(planned[1].clip.mediaId, planned[1].clip.speed); }));
        sala.hearOnly(0.5f, 4);
        REQUIRE(placed(sala) == planned);
    }
    SECTION("without time")
    {
        const auto revision = sala.bus.revision();
        sala.seek(change - 2.3);
        sala.hearOnly(0.5f, 6);
        REQUIRE(sala.bus.revision() == revision);
        REQUIRE(sala.hearChange(0.5f, 0.4f, 6) > 0);
    }
    SECTION("and Next does not wait for it")
    {
        sala.seek(change - 6);
        sala.hearOnly(0.5f, 1);
        REQUIRE_FALSE(sala.room->next());
        const auto next = placed(sala)[1];
        REQUIRE(next.clip.speed == 1);
        REQUIRE(next.clip.sourceOffsetSamples == 0);
        REQUIRE_FALSE(next.bass);
        REQUIRE(sala.hearChange(0.5f, 0.4f, 6) > 4);
        REQUIRE(placed(sala)[1] == next);
    }
}

TEST_CASE("Undo after Next brings back the whole change that was there before", "[room][returns]")
{
    Sala sala;
    // The first one still sounds a little after its last beat, and the change on the beat leaves that out.
    sala.add({sala.song("a.wav", 0.5f, sala.know("a.wav", 120, 48) + 0.4), sala.beat("b.wav", 0.4f, 124),
              sala.beat("far.wav", 0.35f, 90)},
             3);
    const auto planned = placed(sala);
    REQUIRE(planned[0].clip.lengthSamples < planned[0].fileSamples - rate / 4);
    REQUIRE_FALSE(sala.room->move(sala.id("far"), std::nullopt));
    // With this one the change starts later, so Next is pressed after the start of the other.
    REQUIRE(placed(sala)[1].start > planned[1].start + 4 * rate);
    sala.play();
    sala.seek(seconds(planned[1].start) + 1);
    REQUIRE_FALSE(sala.room->next());
    // On the next bar, after the 2 s that an edit needs.
    REQUIRE(sala.hearChange(0.5f, 0.35f, 8) > 2);
    REQUIRE_FALSE(sala.room->pause());
    // The playback goes back to where the other song enters, before the point where Next was pressed.
    REQUIRE(sala.undo().ok);
    for (int i = 0; i < 5; ++i)
        sala.turn();
    REQUIRE(placed(sala) == planned);
}

TEST_CASE("The screen knows where each change starts, also when a song falls before the next one enters",
          "[room][leaves]")
{
    Sala sala;
    sala.add({sala.beat("a.wav", 0.5f, 120), sala.beat("b.wav", 0.4f, 124), sala.beat("far.wav", 0.35f, 90)}, 3);
    const auto songs = placed(sala);
    const auto at = [&](std::int64_t sample) {
        sala.seek(seconds(sample));
        return *sala.room->state().playback;
    };
    const auto first = at(rate), second = at(songs[0].end + rate), last = at(songs[1].end + rate);
    REQUIRE(first.changeSample == songs[1].start);
    // One beat of the second song, as it is heard.
    const auto beat = 60 / 124.0 / songs[1].clip.speed;
    REQUIRE(std::abs(seconds(songs[2].start - second.changeSample) - beat) < 0.03);
    REQUIRE(last.changeSample == last.endSample);
    // As long as the songs are heard at their speeds.
    REQUIRE(second.startSample == songs[1].start);
    REQUIRE(second.endSample == songs[1].start + heardRange(songs[1].clip).length());

    REQUIRE_FALSE(at(second.changeSample - rate / 50).mix);
    const auto falling = at(second.changeSample + rate / 50);
    REQUIRE(falling.song.name == "b");
    REQUIRE(falling.mix);
    REQUIRE(falling.mix->to.name == "far");
    REQUIRE(falling.mix->type == TransitionType::Fade);
    REQUIRE(falling.mix->startSample == second.changeSample);
    REQUIRE(falling.mix->endSample == second.endSample);
    REQUIRE(at(songs[1].start + rate).mix.value().type == TransitionType::BassSwap);
}

// All that is heard for a while, on the left.
std::vector<float> record(Sala &sala, double length)
{
    std::vector<float> heard;
    for (int i = 0; i < int(length * rate / block); ++i)
    {
        const auto audio = sala.hear();
        heard.insert(heard.end(), audio.getReadPointer(0), audio.getReadPointer(0) + block);
    }
    return heard;
}
float largestStep(const std::vector<float> &heard, float last)
{
    float largest = 0;
    for (const auto sample : heard)
        largest = std::max(largest, std::abs(sample - std::exchange(last, sample)));
    return largest;
}
using room::SongChange;

// A jump to where the next song already plays, before its file at the other speed is ready (#416). "b" needs one after
// "a", and "c" after "b".
struct LateJump
{
    // When the file comes, in seconds after the jump. Negative when it is already there, which has to sound right too.
    static constexpr double ready = -1, never = 1000;
    // Where the bar leads to, in seconds. In the first half of the change "a" still has the bass, and a constant level
    // is only bass. In the second half only "b" has it.
    enum class Place
    {
        FirstHalf,
        SecondHalf,
        Next
    };
    // Less than a turn of the app, so the next song has to be there from the start of the jump.
    static constexpr double longestGap = 0.015;
    // The fades of the engine, of 5 ms, are far below this. A cut from one of these levels to silence is far above.
    static constexpr float highestStep = 0.02f;
    static constexpr float quiet = 0.05f;

    Sala sala;
    std::vector<room::PlacedSong> planned;
    float last = 0;

    LateJump(bool reopened, double fileComes)
    {
        sala.add({sala.beat("a.wav", 0.5f, 120), sala.beat("b.wav", 0.4f, 124, 96), sala.beat("c.wav", 0.3f, 118)}, 3);
        const auto isPrepared = [&] {
            const auto songs = placed(sala);
            return songs[1].clip.speed != 1 && std::ranges::all_of(songs, [&](const room::PlacedSong &song) {
                       return song.clip.speed == 1 || sala.stretched(song.clip.mediaId, song.clip.speed);
                   });
        };
        // It is there, and `filesArrive` says when the app hears of it.
        REQUIRE(sala.waitUntil(isPrepared));
        planned = placed(sala);
        REQUIRE(planned[0].transition->type == TransitionType::BassSwap);
        setFile(fileComes < 0);
        if (reopened)
            sala.openRoom(*sala.analyses);
        sala.settle();
        REQUIRE(placed(sala) == planned);
    }
    void setFile(bool isThere)
    {
        if (std::exchange(sala.filesArrive, isThere) != isThere)
            sala.playback->stretchedChanged();
    }
    double placeOf(Place place) const
    {
        const auto start = seconds(planned[1].start), end = seconds(planned[0].end);
        return place == Place::FirstHalf    ? start + (end - start) / 4
               : place == Place::SecondHalf ? start + (end - start) * 3 / 4
                                            : end + 3;
    }
    // What the bar of the song does today: straight to the engine, and the Sala only notices at its next turn. If the
    // bar starts to ask the Sala, this is the only line that changes.
    void jump(double place) const
    {
        REQUIRE_FALSE(sala.playback->seek(std::int64_t(place * rate)));
    }
    // No silence and no crack in what is heard from here on.
    void listen(double length)
    {
        std::vector<float> heard;
        while (double(heard.size()) < length * rate)
        {
            const auto sound = sala.hear();
            heard.insert(heard.end(), sound.getReadPointer(0), sound.getReadPointer(0) + block);
        }
        int gap = 0, longest = 0;
        std::size_t place = 0;
        for (std::size_t i = 0; i < heard.size(); ++i)
        {
            gap = std::abs(heard[i]) < quiet ? gap + 1 : 0;
            if (gap > longest)
            {
                longest = gap;
                place = i;
            }
        }
        INFO("Until " << sala.position() << " s, " << seconds(longest) << " s of silence that end "
                      << seconds(std::int64_t(heard.size() - place)) << " s before that");
        CHECK(seconds(longest) <= longestGap);
        CHECK(largestStep(heard, last) <= highestStep);
        last = heard.back();
    }
    // Where the song "b" of this mix is at this point of the project, in seconds of its file.
    static double inFile(const room::PlacedSong &song, double place)
    {
        return seconds(song.clip.sourceOffsetSamples) + (place - seconds(song.start)) * song.clip.speed;
    }
    // Plays the start of "a".
    void start()
    {
        sala.play();
        last = sala.hear().getSample(0, block - 1);
        listen(0.3);
    }
};

void jumpWithoutFile(bool reopened, LateJump::Place place)
{
    // The change takes 8 s, so the last one comes after it.
    const auto fileComes = GENERATE(LateJump::ready, LateJump::never, 0.5, 6.5);
    INFO((place == LateJump::Place::FirstHalf    ? "first half of the change"
          : place == LateJump::Place::SecondHalf ? "second half of the change"
                                                 : "next song")
         << ", the file comes " << fileComes << " s after the jump");
    LateJump test(reopened, fileComes);
    test.start();
    const auto target = test.placeOf(place);
    test.jump(target);
    test.listen(0.4);
    const auto decided = placed(test.sala);
    INFO("speed " << decided[1].clip.speed << ", from " << LateJump::inFile(decided[1], target) << " s of the file");
    CHECK(decided[1].clip.speed == (fileComes < 0 ? test.planned[1].clip.speed : 1));
    // The person asked for this point of the song.
    CHECK(std::abs(LateJump::inFile(decided[1], target) - LateJump::inFile(test.planned[1], target)) < 0.05);

    if (fileComes > 0 && fileComes < LateJump::never)
    {
        test.listen(fileComes - 0.4);
        test.setFile(true);
    }
    // Until "b" plays alone, whatever the place.
    test.listen(1);
    while (test.sala.position() < seconds(decided[0].end) + 0.5)
        test.listen(1);
    // The file changed nothing in the two songs that are heard. How "b" ends is still to come.
    const auto now = placed(test.sala);
    CHECK(now[0] == decided[0]);
    CHECK(now[1].clip.speed == decided[1].clip.speed);
    CHECK(now[1].start == decided[1].start);
    CHECK(now[1].clip.sourceOffsetSamples == decided[1].clip.sourceOffsetSamples);
    CHECK(test.sala.now() == "b");
    test.sala.hearOnly(0.4f, 0.3);
}

// One test for each place and mix, because they take long in Debug.
TEST_CASE("A jump into the first half of a change is heard without the file of the next song", "[room][lateJumpFirst]")
{
    jumpWithoutFile(false, LateJump::Place::FirstHalf);
}
TEST_CASE("A jump into the second half of a change is heard without the file of the next song",
          "[room][lateJumpSecond]")
{
    jumpWithoutFile(false, LateJump::Place::SecondHalf);
}
TEST_CASE("A jump into the next song is heard without its file", "[room][lateJumpNext]")
{
    jumpWithoutFile(false, LateJump::Place::Next);
}
TEST_CASE("In a mix that was opened again, a jump into the first half of a change is heard without the file",
          "[room][lateJumpFirstReopened]")
{
    jumpWithoutFile(true, LateJump::Place::FirstHalf);
}
TEST_CASE("In a mix that was opened again, a jump into the second half of a change is heard without the file",
          "[room][lateJumpSecondReopened]")
{
    jumpWithoutFile(true, LateJump::Place::SecondHalf);
}
TEST_CASE("In a mix that was opened again, a jump into the next song is heard without its file",
          "[room][lateJumpNextReopened]")
{
    jumpWithoutFile(true, LateJump::Place::Next);
}

TEST_CASE("Going back after a jump without the file, and jumping or playing there again, is never silent",
          "[room][lateJumpAgain]")
{
    const bool reopened = GENERATE(false, true);
    const auto place = GENERATE(LateJump::Place::SecondHalf, LateJump::Place::Next);
    INFO((reopened ? "opened again, " : "new, ")
         << (place == LateJump::Place::Next ? "next song" : "second half of the change"));
    LateJump test(reopened, LateJump::never);
    test.start();
    const auto change = seconds(test.planned[1].start);
    for (int i = 0; i < 2; ++i)
    {
        INFO("round " << i);
        test.jump(test.placeOf(place));
        test.listen(0.5);
        test.jump(change - 4);
        test.listen(0.5);
        CHECK(test.sala.now() == "a");
        CHECK(test.sala.next() == Names{"b", "c"});
    }
    // Now the music gets to the change by itself.
    while (test.sala.now() != "b" && test.sala.position() < seconds(test.planned[0].fileSamples) + 1)
        test.listen(0.5);
    CHECK(test.sala.now() == "b");
    test.listen(3.5);
}

TEST_CASE("After a jump into the next song without its file, the one after it still comes, without silence",
          "[room][lateJumpAfter]")
{
    const bool reopened = GENERATE(false, true);
    INFO((reopened ? "opened again" : "new"));
    LateJump test(reopened, LateJump::never);
    test.start();
    test.jump(test.placeOf(LateJump::Place::Next));
    test.listen(0.5);
    const auto songs = placed(test.sala);
    REQUIRE(songs.size() == 3);
    CHECK(songs[2].name == "c");
    CHECK(songs[2].start <= songs[1].end);
    // Close to the end of "b", and before anything of the change into "c".
    test.jump(seconds(songs[2].start) - 4);
    while (test.sala.now() != "c" && test.sala.position() < seconds(songs[1].end) + 6)
        test.listen(0.5);
    CHECK(test.sala.now() == "c");
    test.listen(3.5);
    test.sala.hearOnly(0.3f, 0.3);
    CHECK(test.sala.played() == Names{"a", "b"});
}

TEST_CASE("With the sound paused, a jump to where the next song plays is heard without its file as soon as it plays",
          "[room][lateJumpPaused]")
{
    const bool reopened = GENERATE(false, true);
    const auto place = GENERATE(LateJump::Place::SecondHalf, LateJump::Place::Next);
    INFO((reopened ? "opened again, " : "new, ")
         << (place == LateJump::Place::Next ? "next song" : "second half of the change"));
    LateJump test(reopened, LateJump::never);
    test.start();
    REQUIRE_FALSE(test.sala.room->pause());
    for (int i = 0; i < 12; ++i)
        test.sala.hear();
    test.jump(test.placeOf(place));
    for (int i = 0; i < 12; ++i)
        test.sala.hear();
    REQUIRE_FALSE(test.sala.room->play());
    // The engine takes some blocks to start.
    float first = 0;
    for (int i = 0; i < 12 && first < LateJump::quiet; ++i)
        first = test.last = test.sala.hear().getSample(0, block - 1);
    CHECK(first >= LateJump::quiet);
    test.listen(3);
    CHECK(test.sala.now() == "b");
}

TEST_CASE("One click cuts to the next song at once, from its first sound, without a crack", "[room][cut]")
{
    const auto [paused, byName] = GENERATE(std::pair{false, false}, std::pair{true, false}, std::pair{false, true});
    INFO((paused ? "paused" : "playing") << (byName ? ", in the queue" : ", with Next"));
    Sala sala;
    // The first song is a constant level, so a cut without a fade would be a step of 0.5, wherever it falls. The next
    // one is a sine after 1.3 s of nothing, so any sample that is lost or late shows.
    constexpr float level = 0.5f, peak = 0.2f;
    constexpr double turn = juce::MathConstants<double>::twoPi * 100 / rate;
    constexpr int intro = 13 * rate / 10;
    juce::AudioBuffer<float> audio(2, int(sala.know("b.wav", 124, 48) * rate));
    const auto wave = [](std::int64_t n) { return n < intro ? 0.f : float(peak * std::sin(turn * double(n - intro))); };
    for (int n = 0; n < audio.getNumSamples(); ++n)
        for (int ch = 0; ch < 2; ++ch)
            audio.setSample(ch, n, wave(n));
    sala.add({sala.beat("a.wav", level, 120), sala.write("b.wav", audio), sala.beat("c.wav", 0.35f, 124)}, 3);
    // Until now the project asked for it at the speed of the first one. The engine closes its own file, which nobody
    // plays, about 2 s after it was read.
    const auto planned = placed(sala)[1].clip;
    REQUIRE(planned.speed != 1);
    REQUIRE(sala.waitUntil([&] { return sala.stretched(planned.mediaId, planned.speed); }));
    REQUIRE(sala.waitUntil([closed = std::chrono::steady_clock::now() + std::chrono::seconds(4)] {
        return std::chrono::steady_clock::now() > closed;
    }));
    sala.play();
    sala.hearOnly(level, 1);
    if (paused)
    {
        REQUIRE_FALSE(sala.room->pause());
        sala.hear();
        sala.hearOnly(0, 0.2);
    }
    const auto pressed = sala.position();

    REQUIRE_FALSE((byName ? sala.room->playSong(sala.id("b"), SongChange::Cut) : sala.room->next(SongChange::Cut)));
    // The sound card does not wait for the app: it asks for a few blocks before the next turn.
    sala.blocks = 0;
    const auto heard = record(sala, 0.4);
    REQUIRE(sala.now() == "b");
    REQUIRE(sala.played() == Names{"a"});
    REQUIRE(sala.next() == Names{"c"});
    const auto songs = placed(sala);
    const auto &next = songs[1];
    REQUIRE(next.clip.speed == 1);
    // At most 10 ms of nothing before the first sound, and nothing that is heard is left out.
    const auto offset = next.clip.sourceOffsetSamples;
    REQUIRE(offset >= intro - rate / 100);
    REQUIRE(offset <= intro + rate / 1000);

    // The position is the next sample to be heard, so it tells where in the recording the song started.
    const auto entry = std::int64_t(heard.size()) - (sala.playback->status().sample - next.start);
    CAPTURE(entry);
    REQUIRE(entry >= 0);
    REQUIRE(entry < rate / 10);
    // The engine leaves one sound and enters the other in 4 ms.
    constexpr int fade = rate / 250;
    for (std::int64_t i = 0; i < std::int64_t(heard.size()); ++i)
        if (i < entry || i >= entry + fade)
            if (const auto wanted = i < entry ? paused ? 0 : level : wave(offset + i - entry);
                std::abs(heard[std::size_t(i)] - wanted) > 0.001f)
                FAIL("Sample " << i << " is " << heard[std::size_t(i)] << " and not " << wanted);
    // In the fade, each sample moves by as much as the level that falls, the sine that rises and the sine itself. With
    // a fifth more for the rounding of the file and of the block, it is still 60 times less than the step of a cut.
    const auto smooth = 1.2f * (level / fade + peak / fade + float(peak * turn));
    REQUIRE(largestStep(heard, paused ? 0 : level) < smooth);

    // The project plays the same another day. It may keep a little of the first song that was not heard, because an
    // edit needs time to get to the sound.
    REQUIRE(songs[0].end == next.start);
    REQUIRE(seconds(next.start) - pressed < 0.5);
    PlaybackEngine again([&](const std::string &file) { return sala.path("project") / file; });
    again.apply(sala.bus.snapshot());
    const auto saved = again.render(next.start - rate / 10, rate / 5)[0];
    REQUIRE(std::abs(saved.front() - level) < tolerance);
    REQUIRE(largestStep(saved, level) < smooth);

    // The change after it is on the beat again. And since "b" was the next one anyway, the person did nothing to the
    // queue: it stays as it was, and undo takes back the last song that came in.
    REQUIRE(songs[1].transition.value().type == TransitionType::BassSwap);
    REQUIRE(sala.kept() == Names{"a.wav", "b.wav", "c.wav"});
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.now() == "b");
    REQUIRE(sala.next().empty());
}

TEST_CASE("A song played from the middle of the queue goes to the front, in one step of undo", "[room][pick]")
{
    const auto change = GENERATE(SongChange::Cut, SongChange::Transition);
    INFO((change == SongChange::Cut ? "one click" : "two clicks"));
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 30), sala.song("b.wav", 0.2f, 9), sala.song("c.wav", 0.35f, 9),
              sala.song("d.wav", 0.25f, 9)},
             4);
    sala.play();
    sala.hearOnly(0.5f, 1);

    REQUIRE_FALSE(sala.room->playSong(sala.id("c"), change));
    const auto took = change == SongChange::Cut ? sala.hearCut(0.5f, 0.35f) : sala.hearChange(0.5f, 0.35f, 6);
    REQUIRE((took < 0.1) == (change == SongChange::Cut));
    REQUIRE(sala.now() == "c");
    REQUIRE(sala.played() == Names{"a"});
    REQUIRE(sala.next() == Names{"b", "d"});
    REQUIRE(sala.kept() == Names{"a.wav", "c.wav*", "b.wav", "d.wav"});

    // It is playing, so it cannot leave until the person pauses.
    const auto before = sala.bus.snapshot();
    const auto reason = sala.room->state().blocked.undo;
    REQUIRE(reason);
    REQUIRE(sala.undo().error->message == *reason);
    REQUIRE(sala.bus.snapshot() == before);
    sala.hearOnly(0.35f, 1);
    REQUIRE_FALSE(sala.room->pause());
    REQUIRE(sala.undo().ok);
    sala.turn();
    REQUIRE(sala.now() == "a");
    REQUIRE(sala.played().empty());
    REQUIRE(sala.next() == Names{"b", "c", "d"});
    REQUIRE(sala.kept() == Names{"a.wav", "b.wav", "c.wav", "d.wav"});
    REQUIRE(sala.redo().ok);
    REQUIRE(sala.next() == Names{"c", "b", "d"});
    REQUIRE(sala.undo().ok);
    // The step before is the last song that came in, and what was heard goes on from there.
    REQUIRE(sala.undo().ok);
    sala.turn();
    REQUIRE(sala.next() == Names{"b", "c"});
    sala.play();
    sala.hearOnly(0.5f, 1);
}

TEST_CASE("Before anything was heard, the chosen song plays first and the others keep their order", "[room][pick]")
{
    // Nothing plays yet, so there is nothing to change from.
    const auto change = GENERATE(SongChange::Cut, SongChange::Transition);
    INFO((change == SongChange::Cut ? "one click" : "two clicks"));
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 9), sala.song("b.wav", 0.2f, 9), sala.song("c.wav", 0.35f, 9)}, 3);
    REQUIRE_FALSE(sala.room->playSong(sala.id("c"), change));
    REQUIRE(sala.hearChange(0, 0.35f, 1) < 0.1);
    REQUIRE(sala.now() == "c");
    REQUIRE(sala.played().empty());
    REQUIRE(sala.next() == Names{"a", "b"});
    sala.hearOnly(0.35f, 1);
}

TEST_CASE("Two clicks change songs once, on the next bar, with the beats together", "[room][bar]")
{
    enum class From
    {
        Next,
        First,
        Queue,
        Paused
    };
    const auto from = GENERATE(From::Next, From::First, From::Queue, From::Paused);
    INFO("case " << int(from));
    Sala sala;
    // High enough for the EQ of the change to leave them alone.
    sala.add({sala.tone("a.wav", -12, sala.know("a.wav", 120, 96), 3000),
              sala.tone("b.wav", -12, sala.know("b.wav", 124, 48), 4000),
              sala.tone("c.wav", -12, sala.know("c.wav", 120, 48), 5000)},
             3);
    const auto planned = placed(sala)[1].clip;
    REQUIRE(sala.waitUntil([&] { return sala.stretched(planned.mediaId, planned.speed); }));
    sala.play();
    // In the middle of a bar.
    sala.seek(11);
    if (from == From::Paused)
        REQUIRE_FALSE(sala.room->pause());
    const auto pressed = sala.position();
    const auto ask = [&] {
        return from == From::Queue   ? sala.room->playSong(sala.id("c"), SongChange::Transition)
               : from == From::First ? sala.room->playSong(sala.id("b"), SongChange::Transition)
                                     : sala.room->next(SongChange::Transition);
    };
    REQUIRE_FALSE(ask());

    const auto songs = placed(sala);
    const auto &leaves = songs[0], &enters = songs[1];
    REQUIRE(enters.name == (from == From::Queue ? "c" : "b"));
    REQUIRE(leaves.transition);
    REQUIRE(leaves.transition->type == TransitionType::BassSwap);
    REQUIRE(leaves.transition->lengthBeats == 8);
    REQUIRE(worstBeat(sala, leaves, enters) < sameBeat);
    // A bar of the first song has 2 s, and the first one is at 0.24 s. The next one after the 2 s that an edit needs.
    const auto bar = (seconds(enters.start) - mix::test::beatSecond(0, 120)) / 2;
    REQUIRE(std::abs(bar - std::round(bar)) * 2 < sameBeat);
    REQUIRE(seconds(enters.start) - pressed > 2 - sameBeat);
    REQUIRE(seconds(enters.start) - pressed < 4 + sameBeat);

    // No other click changes what is already on its way.
    for (const auto change : {SongChange::Cut, SongChange::Transition})
    {
        REQUIRE(sala.room->next(change));
        REQUIRE(sala.room->playSong(sala.room->state().queue.back().song.id, change));
    }
    REQUIRE(sala.waitUntil([&] { return sala.hear().getMagnitude(0, block) > 0.2f; }));
    const auto whole = 0.25f / std::sqrt(2.f);
    float quietest = 1;
    while (sala.position() < seconds(leaves.end) + 0.5)
        quietest = std::min(quietest, sala.hear().getRMSLevel(0, 0, block));
    // Half of each in the middle of the change.
    REQUIRE(quietest > whole / 2);
    REQUIRE(sala.now() == enters.name);
    REQUIRE(sala.next() == (from == From::Queue ? Names{"b"} : Names{"c"}));
    REQUIRE(placed(sala)[0] == leaves);
    REQUIRE(placed(sala)[1].start == enters.start);
    // Only a song from further back changes the queue, and only then there is something to undo.
    REQUIRE(sala.kept() ==
            (from == From::Queue ? Names{"a.wav", "c.wav*", "b.wav"} : Names{"a.wav", "b.wav", "c.wav"}));
    REQUIRE(sala.undo().ok == (from != From::Queue));
}

TEST_CASE("When the song leaves the queue before its bar, only Next takes the one after it instead", "[room][bar]")
{
    const bool byName = GENERATE(true, false);
    INFO((byName ? "chosen" : "Next"));
    Sala sala;
    sala.add({sala.beat("a.wav", 0.5f, 120, 96), sala.beat("b.wav", 0.2f, 120), sala.beat("c.wav", 0.35f, 120)}, 3);
    sala.play();
    sala.seek(11);
    const auto end = placed(sala)[0].end;
    REQUIRE_FALSE((byName ? sala.room->playSong(sala.id("c"), SongChange::Transition) : sala.room->next()));
    REQUIRE(placed(sala)[0].end < end);
    REQUIRE_FALSE(sala.room->remove(sala.id(byName ? "c" : "b")));
    REQUIRE(sala.next() == Names{byName ? "b" : "c"});
    // Nobody asked for the other one, so the song that plays goes on to its own end.
    REQUIRE((placed(sala)[0].end == end) == byName);
}

TEST_CASE("Without a beat, or without the file at the other speed, two clicks change songs in 3 s", "[room][bar]")
{
    const bool knowsBeat = GENERATE(false, true);
    INFO((knowsBeat ? "without the file" : "without the beat"));
    Sala sala;
    sala.knowsBeat = knowsBeat;
    sala.filesArrive = false;
    sala.add({sala.beat("a.wav", 0.5f, 120), sala.beat("b.wav", 0.2f, 120), sala.beat("c.wav", 0.35f, 124)}, 3);
    sala.play();
    sala.hearOnly(0.5f, 1);
    const auto pressed = sala.position();
    REQUIRE_FALSE(sala.room->playSong(sala.id("c"), SongChange::Transition));
    const auto songs = placed(sala);
    REQUIRE(songs[1].name == "c");
    REQUIRE(songs[1].clip.speed == 1);
    REQUIRE(songs[0].end - songs[1].start == crossfade);
    REQUIRE(seconds(songs[1].start) - pressed < 2.1);
    REQUIRE(sala.hearChange(0.5f, 0.35f, 6) > 4);
    REQUIRE(sala.now() == "c");
}

TEST_CASE("While a song cannot play at once, it says why, and asking changes nothing", "[room][held]")
{
    Sala sala;
    const auto first = sala.song("a.wav", 0.5f, 10);
    sala.add({first, sala.song("b.wav", 0.2f, 10), sala.song("c.wav", 0.35f, 10)}, 3);
    const auto a = sala.room->state().playback->song.id;
    sala.hold = true;
    sala.room->add({sala.song("d.wav", 0.25f, 10)});
    const auto why = [&](const std::string &name) {
        const auto queue = sala.room->state().queue;
        return std::ranges::find(queue, name, [](const auto &queued) { return queued.song.name; })->playBlocked;
    };
    const auto refusedWith = [&](const Id &song, const std::string &reason) {
        const auto before = sala.bus.snapshot();
        for (const auto change : {SongChange::Cut, SongChange::Transition})
        {
            const auto error = sala.room->playSong(song, change);
            REQUIRE(error);
            REQUIRE(error->message == reason);
        }
        REQUIRE(sala.bus.snapshot() == before);
    };
    sala.play();
    sala.hearOnly(0.5f, 1);
    REQUIRE_FALSE(why("b"));
    REQUIRE_FALSE(why("c"));
    REQUIRE(why("d") == "Esta música ainda está sendo lida.");
    refusedWith(sala.id("d"), *why("d"));
    refusedWith(a, "Esta música já começou a tocar.");

    // The change to "b" starts at 7 s, and ends at 10 s.
    sala.seek(5.5);
    REQUIRE(why("c") == "A troca começa em instantes.");
    refusedWith(sala.id("c"), *why("c"));
    sala.seek(8);
    REQUIRE(why("c") == "A troca já começou.");
    refusedWith(sala.id("c"), *why("c"));
    REQUIRE(sala.room->next(SongChange::Cut)->message == *why("c"));
    sala.seek(10.5);
    REQUIRE_FALSE(why("c"));
    REQUIRE_FALSE(sala.room->playSong(sala.id("c"), SongChange::Cut));
    REQUIRE(sala.hearCut(0.2f, 0.35f) < 0.1);
}

TEST_CASE("A song shorter than the change between songs is heard, without silence or a cut", "[room][short]")
{
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 8), sala.song("b.wav", 0.2f, 2), sala.song("c.wav", 0.35f, 8)}, 3);
    sala.play();
    float last = 0.5f, lowest = 1, highest = 0, steepest = 0;
    int samples = 0;
    for (bool over = false; !over;)
    {
        const auto heard = sala.hear();
        const bool ending = std::abs(last - 0.35f) < tolerance && sala.next().empty();
        for (int n = 0; n < block && !over; ++n, ++samples)
        {
            const auto level = heard.getSample(0, n);
            // The end of the last song.
            over = ending && level < tolerance;
            if (over)
                break;
            steepest = std::max(steepest, std::abs(level - last));
            lowest = std::min(lowest, level);
            highest = std::max(highest, level);
            last = level;
        }
        INFO("sample " << samples << ": " << last);
        REQUIRE(lowest > 0.2f - tolerance);
        REQUIRE(highest < 0.5f + tolerance);
        // The steepest crossfade moves far less than this in one sample.
        REQUIRE(steepest < tolerance / 10);
        REQUIRE(samples < 20 * rate);
    }
    REQUIRE(lowest < 0.22f);
}

TEST_CASE("A change of songs that is about to start stays as it is", "[room][soon]")
{
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 10), sala.song("b.wav", 0.2f, 8), sala.song("c.wav", 0.35f, 8)}, 3);
    const auto entering = sala.id("b"), after = sala.id("c");
    sala.play();
    // The change starts at 7 s.
    sala.hearOnly(0.5f, 4.5);
    REQUIRE_FALSE(sala.room->state().queue.front().blocked);
    int waited = 0;
    for (; !sala.room->state().queue.front().blocked; ++waited)
    {
        REQUIRE(waited < 40);
        sala.hearOnly(0.5f, 0.025);
    }

    const auto reason = *sala.room->state().queue.front().blocked;
    REQUIRE_FALSE(sala.room->state().queue.back().blocked);
    const auto refuses = [&] {
        const auto before = sala.bus.snapshot();
        // Nothing goes before it either.
        for (const auto &error :
             {sala.room->move(entering, after), sala.room->remove(entering), sala.room->move(after, std::nullopt)})
        {
            REQUIRE(error);
            REQUIRE(error->message == reason);
        }
        REQUIRE(sala.bus.snapshot() == before);
    };
    refuses();
    // What is left of the 2 s, heard whole.
    sala.hearOnly(0.5f, 1.8 - 0.025);
    while (!sala.room->state().playback->mix)
        sala.hear();
    REQUIRE(sala.room->state().playback->mix->to.id == entering);
    const auto before = sala.bus.snapshot();
    for (const auto &error : {sala.room->move(entering, after), sala.room->remove(entering)})
    {
        REQUIRE(error);
        REQUIRE(error->message == reason);
    }
    REQUIRE(sala.bus.snapshot() == before);
    const auto seconds = sala.hearChange(0.5f, 0.2f, 4);
    REQUIRE(seconds > 2.5);
    REQUIRE(sala.now() == "b");
    REQUIRE(sala.next() == Names{"c"});
}

TEST_CASE("The change happens before the silence at the end of a file", "[room][tail]")
{
    Sala sala(true);
    sala.add({sala.song("a.wav", 0.5f, 7, 4), sala.song("b.wav", 0.3f, 8)}, 2);
    REQUIRE(sala.waitUntil([&] { return std::ranges::all_of(sala.jobs->list(), &JobStatus::finished); }));
    // The file has 11 s, and the bar must not offer the ones that nobody hears.
    REQUIRE(sala.room->state().playback->song.seconds == 11);
    REQUIRE(sala.room->state().playback->startSample == 0);
    REQUIRE(sala.room->state().playback->endSample == 7 * rate);
    sala.play();
    // The level never falls below the one of the next song, and the next song is alone when the silence would start.
    const auto seconds = sala.hearChange(0.5f, 0.3f, 8);
    REQUIRE(seconds > 6);
    REQUIRE(seconds < 7.1);
}

// What the page needs to draw the bars of a song, while the screen shows it.
std::optional<room::SongSound> soundOf(const Sala &sala, const std::string &name)
{
    const auto playback = sala.room->state().playback;
    if (playback && playback->song.name == name)
        return playback->sound;
    if (playback && playback->mix && playback->mix->to.name == name)
        return playback->mix->sound;
    return {};
}
double valueAt(const std::vector<room::SongSound::Point> &points, double sample)
{
    REQUIRE_FALSE(points.empty());
    const auto next = std::ranges::find_if(points, [&](const auto &point) { return double(point.sample) > sample; });
    if (next == points.begin())
        return points.front().db;
    const auto &from = next[-1];
    return next == points.end()
               ? from.db
               : from.db + (next->db - from.db) * (sample - double(from.sample)) / double(next->sample - from.sample);
}

TEST_CASE("The page finds the sound that is heard in the file, after a jump, a cut and at another speed",
          "[room][bars]")
{
    Sala sala;
    // Each half second of a file has its own tone, which says how far into it the sound is. The EQ of a change does not
    // reach any of them.
    constexpr std::array pitches{500, 1000, 700, 2000, 1400, 4000, 2800};
    const auto pitchAt = [&](double second) { return pitches[std::size_t(second * 2) % pitches.size()]; };
    const auto song = [&](const std::string &name, double bpm) {
        juce::AudioBuffer<float> buffer(2, int(sala.know(name, bpm, 48) * rate));
        double turns = 0;
        for (int n = 0; n < buffer.getNumSamples(); ++n)
        {
            for (int ch = 0; ch < 2; ++ch)
                buffer.setSample(ch, n, 0.25f * float(std::sin(juce::MathConstants<double>::twoPi * turns)));
            turns += pitchAt(seconds(n)) / double(rate);
        }
        return sala.write(name, buffer);
    };
    sala.add({song("a.wav", 120), song("b.wav", 124), song("c.wav", 122)}, 3);
    const auto songs = placed(sala);
    // The second one starts after the beginning of its file, and faster or slower than it was recorded.
    REQUIRE(songs[1].clip.speed != 1);
    REQUIRE(songs[1].clip.sourceOffsetSamples > 0);
    REQUIRE(sala.waitUntil([&] { return sala.stretched(songs[1].clip.mediaId, songs[1].clip.speed); }));

    // What comes out of the device is in the file at the point that the state tells, and the bar of that tone is the
    // highest one there.
    const auto compare = [&](const std::string &name) {
        for (int tries = 0; tries < 200; ++tries)
        {
            constexpr int window = 8 * block;
            const auto sound = soundOf(sala, name);
            REQUIRE(sound);
            REQUIRE(sound->mediaId == std::ranges::find(songs, name, &room::PlacedSong::name)->clip.mediaId);
            const auto middle = sala.playback->status().sample + window / 2;
            const auto place =
                std::int64_t(double(sound->sourceOffsetSamples) + double(middle - sound->startSample) * sound->speed);
            int crossings = 0;
            float last = 0;
            for (int i = 0; i < window / block; ++i)
            {
                const auto heard = sala.hear();
                for (int n = 0; n < block; ++n)
                {
                    crossings += last < 0 && heard.getSample(0, n) >= 0;
                    last = heard.getSample(0, n);
                }
            }
            // Away from where one tone gives way to the next one, which also is less exact at another speed.
            if (const auto part = std::fmod(seconds(place), 0.5); part < 0.15 || part > 0.35)
                continue;
            const auto pitch = pitchAt(seconds(place));
            INFO(name << " at " << seconds(place) << " s of the file, " << pitch << " Hz");
            // One turn more or less.
            REQUIRE(std::abs(double(crossings) * rate / window - pitch) < 1.5 * rate / window);

            SongAnalyses::Spectrum bars;
            REQUIRE(sala.waitUntil([&] {
                bars = sala.analyses->readSpectrum(sound->mediaId, {place, place + rate / 10});
                return bars.state != SongAnalyses::State::Pending;
            }));
            REQUIRE(bars.state == SongAnalyses::State::Ready);
            const auto step = std::span(bars.levels).first(bars.edgesHz.size() - 1);
            const auto highest = std::ranges::max_element(step) - step.begin();
            REQUIRE(bars.edgesHz.at(std::size_t(highest)) <= pitch);
            REQUIRE(bars.edgesHz.at(std::size_t(highest) + 1) > pitch);
            return;
        }
        FAIL("The sound never got to the middle of a tone");
    };

    sala.play();
    for (int i = 0; i < 3; ++i)
        compare("a");
    sala.seek(7.6);
    for (int i = 0; i < 3; ++i)
        compare("a");
    sala.seek(seconds(songs[0].end) + 0.5);
    for (int i = 0; i < 4; ++i)
        compare("b");
    sala.seek(2.3);
    compare("a");

    // Cut short by Next, and then the song after it.
    REQUIRE_FALSE(sala.room->next());
    REQUIRE(sala.waitUntil([&] {
        const auto next = placed(sala)[1].clip;
        return next.speed == 1 || sala.stretched(next.mediaId, next.speed);
    }));
    for (int i = 0; i < 12 * rate / block && (sala.now() != "b" || sala.room->state().playback->mix); ++i)
        sala.hear();
    REQUIRE(sala.now() == "b");
    for (int i = 0; i < 4; ++i)
        compare("b");
}

TEST_CASE("After a cut, the page knows which sample of the new file is heard, and how strong", "[room][bars]")
{
    Sala sala;
    sala.gainDb = -6;
    // The cut leaves out the silence at the start. After it comes a tone that keeps going up, so no other part of the
    // file sounds the same.
    constexpr int intro = 13 * rate / 10;
    juce::AudioBuffer<float> file(2, int(sala.know("b.wav", 124, 48) * rate));
    file.clear();
    double turns = 0;
    for (int n = intro; n < file.getNumSamples(); ++n)
    {
        for (int ch = 0; ch < 2; ++ch)
            file.setSample(ch, n, 0.4f * float(std::sin(juce::MathConstants<double>::twoPi * turns)));
        turns += (200 + 100 * seconds(n - intro)) / double(rate);
    }
    sala.add({sala.beat("a.wav", 0.5f, 120), sala.write("b.wav", file)}, 2);
    sala.play();
    for (int i = 0; i < rate / block; ++i)
        sala.hear();

    REQUIRE_FALSE(sala.room->next(SongChange::Cut));
    // [cut] already looks at how one sound gives way to the other, which takes less than this.
    for (int i = 0; i < rate / 10 / block; ++i)
        sala.hear();
    const auto sound = soundOf(sala, "b");
    REQUIRE(sound);
    REQUIRE_FALSE(sala.room->state().playback->mix);
    REQUIRE(sound->mediaId == placed(sala)[1].clip.mediaId);
    REQUIRE(std::abs(sound->sourceOffsetSamples - intro) <= rate / 100);
    REQUIRE(sound->speed == 1);
    REQUIRE_FALSE(sound->bass);
    for (int i = 0; i < rate / block; ++i)
    {
        const auto first = sala.playback->status().sample;
        const auto heard = sala.hear();
        for (int n = 0; n < block; ++n)
        {
            const auto place = sound->sourceOffsetSamples + first + n - sound->startSample;
            const auto wanted =
                file.getSample(0, int(place)) * std::pow(10, valueAt(sound->volume, double(first + n)) / 20);
            // The file has 16 bits, and the state rounds the volume.
            if (std::abs(heard.getSample(0, n) - wanted) > 0.001)
                FAIL("Sample " << place << " of the file is heard as " << heard.getSample(0, n) << " and not "
                               << wanted);
        }
    }
}

TEST_CASE("During a change, the page knows how strong each song is heard, in the bass and in the rest", "[room][bars]")
{
    struct Case
    {
        TransitionType type;
        double bpm;
        mix::test::Beat beat;
    };
    const auto change = GENERATE(Case{TransitionType::BassSwap, 124, mix::test::Beat::Steady},
                                 Case{TransitionType::Fade, 90, mix::test::Beat::Steady},
                                 Case{TransitionType::Crossfade, 120, mix::test::Beat::None});
    INFO("change of type " << int(change.type));
    Sala sala;
    // Of the track, which the state tells together with the rest.
    sala.gainDb = -6;
    // Each song has a low tone, one where the EQ of a change starts to hold and a high one. All have whole turns in
    // what is measured at once, so they do not mix.
    constexpr int window = 4096;
    constexpr double tones[2][3]{{5.0 * rate / window, 15.0 * rate / window, 1500},
                                 {9.0 * rate / window, 17.0 * rate / window, 3000}};
    constexpr double level = 0.2;
    const auto song = [&](const std::string &name, double bpm, mix::test::Beat beat, int which) {
        juce::AudioBuffer<float> buffer(2, int(sala.know(name, bpm, 48, beat) * rate));
        for (int n = 0; n < buffer.getNumSamples(); ++n)
            for (int ch = 0; ch < 2; ++ch)
            {
                double sum = 0;
                for (const auto hz : tones[which])
                    sum += std::sin(juce::MathConstants<double>::twoPi * n / rate * hz);
                buffer.setSample(ch, n, float(level * sum));
            }
        return sala.write(name, buffer);
    };
    sala.add({song("a.wav", 120, mix::test::Beat::Steady, 0), song("b.wav", change.bpm, change.beat, 1)}, 2);
    const auto songs = placed(sala);
    REQUIRE(songs[0].transition);
    REQUIRE(songs[0].transition->type == change.type);
    REQUIRE(sala.waitUntil(
        [&] { return songs[1].clip.speed == 1 || sala.stretched(songs[1].clip.mediaId, songs[1].clip.speed); }));

    // As the page does it, with the response of the EQ that audio/README.md tells.
    const auto gainAt = [&](const std::optional<room::SongSound> &sound, double sample, double hz) {
        if (!sound || sample < double(sound->startSample))
            return 0.0;
        auto gain = std::pow(10, valueAt(sound->volume, sample) / 20);
        if (sound->bass)
        {
            const auto held = std::pow(10, valueAt(sound->bass->points, sample) / 10);
            const auto slope = std::pow(hz / sound->bass->belowHz, 16);
            gain *= std::sqrt((held + slope) / (1 + slope));
        }
        return gain;
    };

    sala.play();
    sala.seek(seconds(sala.room->state().playback->changeSample) - 0.5);
    double strongest = 0;
    while (sala.position() < seconds(songs[0].end) + 0.5)
    {
        const auto first = double(sala.playback->status().sample);
        std::array told{soundOf(sala, "a"), soundOf(sala, "b")};
        std::array<double, window> heard{};
        for (int i = 0; i < window / block; ++i)
        {
            const auto part = sala.hear();
            for (int n = 0; n < block; ++n)
                heard[std::size_t(i * block + n)] = part.getSample(0, n);
        }
        // The change may have started in the meantime.
        if (!told[1])
            told[1] = soundOf(sala, "b");
        // In a Fade the change starts before this song does.
        if (told[1])
            REQUIRE(told[1]->startSample == songs[1].start);
        for (std::size_t which = 0; which < 2; ++which)
            for (const auto hz : tones[which])
            {
                double real = 0, imaginary = 0, expected = 0, sum = 0;
                for (int n = 0; n < window; ++n)
                {
                    const auto turn = juce::MathConstants<double>::twoPi * n / window;
                    const auto weight = 1 - std::cos(turn);
                    const auto sample = heard[std::size_t(n)] * weight;
                    real += sample * std::cos(turn * hz * window / rate);
                    imaginary += sample * std::sin(turn * hz * window / rate);
                    sum += weight;
                    expected += weight * gainAt(told[which], first + n, hz);
                }
                const auto inDb = [](double gain) { return 20 * std::log10(gain + 1e-6); };
                const auto got = inDb(2 * std::hypot(real, imaginary) / sum / level), wanted = inDb(expected / sum);
                INFO(songs[which].name << ", " << hz << " Hz, at " << seconds(std::int64_t(first)) << " s: " << got
                                       << " dB heard, and " << wanted << " dB told");
                strongest = std::max(strongest, expected / sum);
                // A few points of a fade are up to 0.5 dB away from it, and a song at another speed is less exact. The
                // bars are 38 dB tall, so this is less than a twentieth of them.
                if (wanted > -36)
                    REQUIRE(std::abs(got - wanted) < 1.5);
                else
                    REQUIRE(got < -30);
            }
    }
    // The songs were heard, and at the volume of their track.
    REQUIRE(std::abs(20 * std::log10(strongest) + 6) < 0.5);
}

TEST_CASE("Each undo takes out the last song that came in, read or not", "[room][order]")
{
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 14)}, 1);
    sala.hold = true;
    sala.room->add({sala.song("b.wav", 0.2f, 8), sala.song("c.wav", 0.35f, 5)});
    REQUIRE(sala.next() == Names{"b", "c"});
    // "b" is being read, and "c" waits for its turn.
    REQUIRE_FALSE(sala.room->state().blocked.undo);
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.next() == Names{"b"});
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.next().empty());
    REQUIRE(sala.now() == "a");
    // Nobody wants the file any more, so the app stops reading it.
    REQUIRE(sala.waitUntil([&] { return sala.nothingRuns(); }));
    REQUIRE(std::ranges::count(sala.jobs->list(), JobState::Cancelled, &JobStatus::state) == 1);
    REQUIRE(sala.redo().ok);
    REQUIRE(sala.next() == Names{"b"});
    REQUIRE(sala.redo().ok);
    REQUIRE(sala.next() == Names{"b", "c"});
    REQUIRE_FALSE(sala.allReady());
    sala.hold = false;
    REQUIRE(sala.waitUntil([&] { return sala.allReady(); }));

    // The same with all of them read.
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.next() == Names{"b"});
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.now() == "a");
    REQUIRE(sala.next().empty());
    REQUIRE(sala.undo().ok);
    REQUIRE_FALSE(sala.room->state().playback);
    REQUIRE(sala.redo().ok);
    REQUIRE(sala.now() == "a");
    REQUIRE(sala.redo().ok);
    REQUIRE(sala.next() == Names{"b"});
    REQUIRE(sala.redo().ok);
    REQUIRE(sala.next() == Names{"b", "c"});
    REQUIRE(sala.room->state().blocked.redo);

    // The same while the first one plays. Its sound does not change.
    sala.play();
    sala.hearOnly(0.5f, 1);
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.next() == Names{"b"});
    sala.hearOnly(0.5f, 0.5);
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.next().empty());
    sala.hearOnly(0.5f, 0.5);
    REQUIRE_FALSE(sala.undo().ok);
    REQUIRE(sala.now() == "a");
    REQUIRE(sala.redo().ok);
    sala.hearOnly(0.5f, 0.5);
    REQUIRE(sala.redo().ok);
    REQUIRE(sala.next() == Names{"b", "c"});
    sala.hearOnly(0.5f, 0.5);
    sala.hearChange(0.5f, 0.2f, 13);
}

TEST_CASE("The screen follows how much of a file was read, without a new state at each step", "[room][reading]")
{
    Sala sala;
    // How much of the file was read. Negative while the file does not tell its length.
    std::atomic<double> part = -1;
    sala.beforeReading = [&](JobContext &context) {
        for (double now = part; now < 1 && !context.cancelRequested(); now = part)
        {
            if (now >= 0)
                context.setProgress(now);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        part = -1;
    };
    const auto first = [&] { return sala.room->state().queue.front(); };
    const auto readUpTo = [&](double now) {
        part = now;
        REQUIRE(sala.waitUntil([&] { return sala.room->readingProgress() == now; }));
        REQUIRE(first().reading);
    };
    sala.room->add(std::vector<std::string>(100, sala.song("a.wav", 0.5f, 8)));
    sala.turn();
    const auto state = sala.room->state();
    REQUIRE(state.queue.size() == 100);
    REQUIRE(state.queue.front().reading);
    REQUIRE(std::ranges::count(state.queue, true, &room::QueuedSong::reading) == 1);
    REQUIRE_FALSE(sala.room->readingProgress());

    const auto changes = sala.changes;
    REQUIRE(sala.steps == 0);
    for (const auto now : {0.0, 0.25, 0.5, 0.75})
        readUpTo(now);
    REQUIRE(sala.steps == 4);
    REQUIRE(sala.changes == changes);
    REQUIRE(sala.room->state() == state);

    // The same progress is not told again, and the one of another job says nothing about this file.
    const auto other = sala.jobs->start({.run = [](JobContext &context) -> JobOutcome {
        context.setProgress(0.1);
        while (!context.cancelRequested())
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return JobCancelled{};
    }});
    REQUIRE(sala.waitUntil([&] { return sala.jobs->list().back().progress == 0.1; }));
    REQUIRE(sala.room->readingProgress() == 0.75);
    REQUIRE(sala.steps == 4);
    REQUIRE(sala.jobs->cancel(std::get<Id>(other)));

    // A new state already has the progress, so it does not go apart too.
    part = 0.8;
    REQUIRE(sala.waitUntil([&] {
        if (sala.room->readingProgress() == 0.8)
            return true;
        REQUIRE_FALSE(sala.room->move(sala.room->state().queue.back().song.id, first().song.id));
        return false;
    }));
    REQUIRE(sala.steps == 4);

    // It never goes back, and it goes away with the song, which can play now.
    part = 1;
    double last = 0.8;
    REQUIRE(sala.waitUntil([&] {
        if (sala.room->state().playback)
            return true;
        const auto now = sala.room->readingProgress();
        REQUIRE(now);
        REQUIRE(*now >= last);
        last = *now;
        return false;
    }));
    // The next one starts from nothing.
    REQUIRE(first().reading);
    REQUIRE_FALSE(sala.room->readingProgress());

    // So does the one after a song that the person takes out in the middle of the reading.
    readUpTo(0.5);
    const auto taken = first().song.id;
    REQUIRE_FALSE(sala.room->remove(taken));
    REQUIRE_FALSE(sala.room->readingProgress());
    REQUIRE(sala.waitUntil([&] { return first().reading; }));
    REQUIRE_FALSE(sala.room->readingProgress());
}

TEST_CASE("A song that is no longer heard joins the ones that played, and going back brings it back", "[room][played]")
{
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 8), sala.song("b.wav", 0.2f, 8), sala.song("c.wav", 0.35f, 8)}, 3);
    const auto a = sala.room->state().playback->song.id;
    const auto shows = [&](const Names &played, const std::string &now, const Names &next) {
        CAPTURE(sala.played(), sala.now(), sala.next());
        REQUIRE(sala.played() == played);
        REQUIRE(sala.now() == now);
        REQUIRE(sala.next() == next);
    };
    const auto playToTheEnd = [&] {
        while (sala.playback->status().state == Transport::State::playing)
            sala.hear();
    };
    shows({}, "a", {"b", "c"});
    sala.play();
    shows({}, "a", {"b", "c"});
    while (!sala.room->state().playback->mix)
        sala.hear();
    // It is still heard.
    shows({}, "a", {"c"});
    REQUIRE(sala.room->state().playback->endSample == 8 * rate);
    sala.hearChange(0.5f, 0.2f, 4);
    shows({"a"}, "b", {"c"});
    // It cannot change any more, for the same reason as before.
    for (const auto &error : {sala.room->move(a, std::nullopt), sala.room->remove(a)})
    {
        REQUIRE(error);
        REQUIRE(error->message == "Esta música já começou a tocar.");
    }

    sala.seek(1);
    shows({}, "a", {"b", "c"});
    // The songs start at 0, 5 and 10 s.
    sala.seek(14);
    shows({"a", "b"}, "c", {});
    playToTheEnd();
    shows({"a", "b"}, "c", {});
    // From the start again.
    sala.play();
    shows({}, "a", {"b", "c"});

    // In the middle of the second one, each undo takes out the last song.
    sala.seek(8.5);
    REQUIRE_FALSE(sala.room->pause());
    REQUIRE(sala.undo().ok);
    shows({"a"}, "b", {});
    REQUIRE(sala.redo().ok);
    shows({"a"}, "b", {"c"});
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.undo().ok);
    sala.turn();
    shows({}, "a", {});
}

TEST_CASE("A jump inside the song keeps the sound, the order and the whole change", "[room][jump]")
{
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 30), sala.song("b.wav", 0.2f, 10), sala.song("c.wav", 0.35f, 10)}, 3);
    sala.play();
    sala.hearOnly(0.5f, 1);
    // Forward, back, to the start, and to 1 s before the change, which leaves less than the 2 s that an edit needs.
    for (const auto target : {20.0, 3.0, 0.0, 26.0})
    {
        CAPTURE(target);
        sala.seek(target);
        sala.hearOnly(0.5f, 0.5);
        REQUIRE(sala.now() == "a");
        REQUIRE(sala.next() == Names{"b", "c"});
        REQUIRE(std::abs(sala.position() - target - 0.5) < 0.2);
    }
    REQUIRE(sala.hearChange(0.5f, 0.2f, 6) > 2.5);
    REQUIRE(sala.now() == "b");
    REQUIRE(sala.next() == Names{"c"});

    // Back to the start of the song that just came in: the change that brought it is heard again.
    sala.seek(27);
    REQUIRE(sala.room->state().playback->mix);
    REQUIRE(sala.hearChange(0.5f, 0.2f, 4) > 2);
    REQUIRE(sala.next() == Names{"c"});
}

TEST_CASE("A jump with the sound paused or before Play waits there", "[room][jump]")
{
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 30), sala.song("b.wav", 0.2f, 10)}, 2);
    auto state = Transport::State::stopped;
    SECTION("before the first Play")
    {
    }
    SECTION("paused")
    {
        sala.play();
        sala.hearOnly(0.5f, 1);
        REQUIRE_FALSE(sala.room->pause());
        state = Transport::State::paused;
        sala.seek(20);
    }
    sala.seek(12);
    for (int i = 0; i < 100; ++i)
        REQUIRE(sala.hear().getMagnitude(0, block) < tolerance);
    REQUIRE(sala.playback->status().state == state);
    REQUIRE(sala.position() == 12);
    REQUIRE(sala.now() == "a");
    REQUIRE(sala.next() == Names{"b"});
    sala.play();
    sala.hearOnly(0.5f, 1);
    REQUIRE(std::abs(sala.position() - 13) < 0.3);
}

TEST_CASE("A jump near the end of the last song never leaves the Sala stuck", "[room][jump]")
{
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 10)}, 1);
    SECTION("the person goes back while the next one is still being read")
    {
        sala.hold = true;
        sala.room->add({sala.song("b.wav", 0.2f, 8)});
        sala.play();
        sala.seek(9.5);
        REQUIRE(sala.waitUntil([&] { return sala.hear().getMagnitude(0, block) < tolerance; }));
        REQUIRE(sala.waitUntil([&] { return !sala.room->state().notices.empty(); }));
        sala.seek(2);
        REQUIRE(sala.waitUntil([&] { return sala.hear().getMagnitude(0, block) > 0.5f - tolerance; }));
        sala.hearOnly(0.5f, 1);
        REQUIRE(sala.room->state().notices.empty());
        sala.hold = false;
        REQUIRE(sala.waitUntil([&] { return sala.room->state().queue.front().ready; }));
        sala.hearChange(0.5f, 0.2f, 10);
    }
    SECTION("nothing comes after it")
    {
        sala.play();
        sala.seek(10);
        REQUIRE(sala.waitUntil([&] { return sala.playback->status().state != Transport::State::playing; }));
        REQUIRE(sala.now() == "a");
        // Back from the end, Play goes on from the chosen point and not from the first song.
        sala.seek(4);
        sala.play();
        sala.hearOnly(0.5f, 1);
        REQUIRE(sala.position() > 4.5);
    }
}

TEST_CASE("Going back to before Next was pressed gives the song its end again", "[room][jump]")
{
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 30), sala.song("b.wav", 0.2f, 10), sala.song("c.wav", 0.35f, 10)}, 3);
    sala.play();
    sala.hearOnly(0.5f, 1);
    const auto pressed = sala.position();
    REQUIRE_FALSE(sala.room->next());
    const auto end = [&] { return double(sala.room->state().playback->endSample) / rate; };
    const auto cut = end();
    REQUIRE(cut < pressed + 6);
    SECTION("with the sound playing")
    {
        sala.seek(0);
    }
    SECTION("with the sound paused")
    {
        REQUIRE_FALSE(sala.room->pause());
        // Up to there, the next song is still wanted.
        for (const auto later : {1.5, 0.1})
        {
            sala.seek(pressed + later);
            REQUIRE(end() == cut);
        }
        sala.seek(pressed - 0.1);
        REQUIRE(end() == 30);
        sala.play();
    }
    REQUIRE(end() == 30);
    REQUIRE(sala.now() == "a");
    REQUIRE(sala.next() == Names{"b", "c"});
    // Past the point where the change would be.
    sala.hearOnly(0.5f, 8);

    // The button works again, and so does the way back. Undo is about the queue, so it knows nothing of this.
    REQUIRE_FALSE(sala.room->next());
    REQUIRE(end() < sala.position() + 6);
    sala.seek(3);
    REQUIRE(end() == 30);
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.next() == Names{"b"});
    REQUIRE(end() == 30);
    sala.seek(26);
    REQUIRE(sala.hearChange(0.5f, 0.2f, 6) > 2.5);
}

TEST_CASE("The queue has a limit, and a warning says that the other songs were left out", "[room][limit]")
{
    Sala sala;
    sala.hold = true;
    sala.room->add(std::vector<std::string>(103, sala.song("a.wav", 0.5f, 1)));
    const auto state = sala.room->state();
    REQUIRE(state.queue.size() == 100);
    REQUIRE(state.notices.size() == 1);
    REQUIRE(state.notices.front().tone == room::Notice::Tone::Warning);
    REQUIRE_FALSE(state.notices.front().canRetry);
    // Without how many: the search in a folder stops at the limit, so the app does not know.
    REQUIRE(state.notices.front().text == "Por enquanto, a fila aceita até 100 músicas. As outras ficaram de fora.");
    // A song that is still waiting can leave.
    REQUIRE_FALSE(sala.room->remove(state.queue.back().song.id));
    REQUIRE_FALSE(sala.room->remove(state.queue.front().song.id));
    REQUIRE(sala.room->state().queue.size() == 98);
}

TEST_CASE("After the last song the app stops, Play starts over and a new song goes on from there", "[room][end]")
{
    Sala sala;
    const auto end = [&](float level) {
        while (sala.playback->status().state == Transport::State::playing)
        {
            const auto heard = sala.hear().findMinMax(0, 0, block);
            REQUIRE(heard.getEnd() < level + tolerance);
        }
    };
    sala.add({sala.song("a.wav", 0.5f, 3)}, 1);
    sala.play();
    end(0.5f);
    REQUIRE(sala.now() == "a");
    REQUIRE(sala.next().empty());

    sala.play();
    sala.hearOnly(0.5f, 2);
    end(0.5f);
    const auto b = sala.song("b.wav", 0.2f, 3);
    sala.room->add({b});
    REQUIRE(sala.waitUntil([&] { return sala.now() == "b"; }));
    // It waits for the person.
    REQUIRE(sala.playback->status().state != Transport::State::playing);
    sala.play();
    sala.hearOnly(0.2f, 2);
    end(0.2f);

    // A song that can play now goes ahead of the one that is still being read.
    sala.hold = true;
    sala.room->add({sala.song("c.wav", 0.35f, 3)});
    const auto again = generateId();
    const auto media = *sala.bus.snapshot().queue.front().mediaId;
    REQUIRE(
        sala.bus.executeGroup("Repeat", {AddToQueueCommand{again, "a.wav"}, LinkQueueEntryCommand{again, media}}).ok);
    sala.turn();
    REQUIRE(sala.kept() == Names{"a.wav", "b.wav", "a.wav", "c.wav"});
    REQUIRE(sala.now() == "a");
}

TEST_CASE("When the sound stops because the next file is still being read, it comes back by itself", "[room][wait]")
{
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 3)}, 1);
    sala.hold = true;
    sala.room->add({sala.song("b.wav", 0.2f, 8)});
    sala.play();
    while (sala.playback->status().state == Transport::State::playing)
        sala.hear();
    REQUIRE(sala.next() == Names{"b"});
    REQUIRE(sala.room->state().notices.size() == 1);
    REQUIRE(sala.room->state().notices.front().tone == room::Notice::Tone::Info);
    // The person still sees a Pause button, and pausing gives up the wait.
    REQUIRE(sala.room->state().playback->state == Transport::State::playing);
    REQUIRE_FALSE(sala.room->pause());
    REQUIRE(sala.room->state().playback->state != Transport::State::playing);
    REQUIRE(sala.room->state().notices.empty());
    REQUIRE_FALSE(sala.room->play());
    REQUIRE(sala.room->state().playback->state == Transport::State::playing);

    sala.hold = false;
    REQUIRE(sala.waitUntil([&] { return sala.now() == "b"; }));
    REQUIRE(sala.waitUntil([&] { return sala.hear().getMagnitude(0, block) > 0.2f - tolerance; }));
    sala.hearOnly(0.2f, 1);
    REQUIRE(sala.room->state().notices.empty());
}

TEST_CASE("The app stops waiting for a file when an undo takes out all the other songs", "[room][wait]")
{
    Sala sala;
    sala.hold = true;
    sala.room->add({sala.song("b.wav", 0.2f, 8), sala.song("a.wav", 0.5f, 3)});
    REQUIRE_FALSE(sala.room->remove(sala.id("b")));
    sala.hold = false;
    REQUIRE(sala.waitUntil([&] { return sala.now() == "a"; }));
    sala.hold = true;
    REQUIRE(sala.undo().ok);
    sala.play();
    while (sala.playback->status().state == Transport::State::playing)
        sala.hear();
    REQUIRE(sala.room->state().playback->state == Transport::State::playing);
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.next() == Names{"b"});
    sala.hold = false;
    REQUIRE(sala.waitUntil([&] { return sala.now() == "b"; }));
    sala.turn();
    // The screen had no Pause button any more, so nothing starts by itself.
    REQUIRE(sala.room->state().playback->state != Transport::State::playing);
    REQUIRE(sala.room->state().notices.empty());
}

// The next song is not ready in time (RF-31, #71): another one that is ready plays instead of it, and only when there
// is none may the sound stop, after the song that plays falls for 3 s.
TEST_CASE("A song that is ready plays instead of one that is not read until the end, without silence", "[room][unread]")
{
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 8), sala.song("ready.wav", 0.2f, 9)}, 2);
    // The end of an analysis would also make the app look at the queue.
    REQUIRE(sala.waitUntil([&] { return sala.nothingRuns(); }));
    sala.hold = true;
    sala.room->add({sala.song("late.wav", 0.35f, 8)});
    REQUIRE_FALSE(sala.room->move(sala.id("late"), std::nullopt));
    REQUIRE(sala.next() == Names{"late", "ready"});

    sala.play();
    // The usual change of 3 s, which ends with the first song.
    const auto change = sala.hearChange(0.5f, 0.2f, 9);
    REQUIRE(change > 7);
    REQUIRE(change < 8.1);
    REQUIRE(sala.now() == "ready");
    REQUIRE(sala.next() == Names{"late"});
    // Nothing went wrong for the person.
    REQUIRE(sala.room->state().notices.empty());

    // The late one plays right after it.
    sala.hold = false;
    REQUIRE(sala.waitUntil([&] { return sala.allReady(); }));
    sala.hearChange(0.2f, 0.35f, 9);
    REQUIRE(sala.now() == "late");
}

// The project owner decided it in #71: what plays is what the screen promised.
TEST_CASE("Without the file at the other speed the next song still plays, and not one that is ready", "[room][unready]")
{
    Sala sala;
    sala.filesArrive = false;
    // The last one has the speed of the first, so it needs no other file.
    sala.add({sala.beat("a.wav", 0.5f, 120), sala.beat("b.wav", 0.4f, 124), sala.beat("ready.wav", 0.2f, 120)}, 3);
    const auto planned = placed(sala);
    REQUIRE(planned[1].name == "b");
    REQUIRE(planned[1].clip.speed != 1);
    sala.play();
    sala.seek(seconds(planned[1].start) - 3);
    sala.hearChange(0.5f, 0.4f, 12);
    REQUIRE(sala.now() == "b");
    REQUIRE(sala.next() == Names{"ready"});
    REQUIRE(sala.kept() == Names{"a.wav", "b.wav", "ready.wav"});
    const auto songs = placed(sala);
    REQUIRE(songs[1].clip.speed == 1);
    REQUIRE(songs[0].end - songs[1].start == crossfade);
    sala.hearOnly(0.4f, 1);
}

TEST_CASE("With no other song ready, the one that plays falls for 3 s, and the sound comes back by itself",
          "[room][wait]")
{
    Sala sala;
    constexpr int end = 8 * rate, fall = end - crossfade;
    sala.add({sala.song("a.wav", 0.5f, 8)}, 1);
    sala.hold = true;
    sala.room->add({sala.song("b.wav", 0.2f, 8)});
    sala.play();

    float last = 0.5f, steepest = 0, halfway = 0;
    while (sala.playback->status().state == Transport::State::playing)
    {
        // The position is the next sample to be heard.
        const auto first = sala.playback->status().sample;
        REQUIRE(first < end + rate / 10);
        const auto heard = sala.hear();
        for (int n = 0; n < block; ++n)
        {
            const auto place = first + n;
            const auto level = heard.getSample(0, n);
            INFO(seconds(place) << " s: " << level << " after " << last);
            if (place < fall && std::abs(level - 0.5f) > tolerance)
                FAIL("The song falls too soon");
            if (level > last + tolerance / 10)
                FAIL("The song rises again");
            steepest = std::max(steepest, last - level);
            if (place == fall + crossfade / 2)
                halfway = level;
            last = level;
        }
    }
    INFO("halfway " << halfway << ", steepest " << steepest);
    // No matter the shape of the curve, it uses the 3 s and has no step.
    CHECK(halfway > 0.1f);
    CHECK(halfway < 0.4f);
    CHECK(steepest < tolerance / 10);

    // The app says why, and still waits.
    REQUIRE(sala.room->state().notices.size() == 1);
    REQUIRE(sala.room->state().notices.front().tone == room::Notice::Tone::Info);
    REQUIRE(sala.room->state().playback->state == Transport::State::playing);
    REQUIRE(sala.next() == Names{"b"});
    sala.hearOnly(0, 0.5);

    sala.hold = false;
    REQUIRE(sala.waitUntil([&] { return sala.hear().getMagnitude(0, block) > 0.2f - tolerance; }));
    REQUIRE(sala.now() == "b");
    REQUIRE(sala.room->state().notices.empty());
    sala.hearOnly(0.2f, 1);
}

TEST_CASE("The reason is on the screen from when the song starts to fall, and a jump back ends the fall",
          "[room][wait]")
{
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 8)}, 1);
    sala.hold = true;
    sala.room->add({sala.song("b.wav", 0.2f, 8)});
    sala.play();
    sala.hearOnly(0.5f, 4.9 - sala.position());
    REQUIRE(sala.room->state().notices.empty());
    const auto hearUntil = [&](double place) {
        while (sala.position() < place)
            sala.hear();
    };
    hearUntil(5.2);
    REQUIRE(sala.room->state().notices.size() == 1);
    REQUIRE(sala.room->state().notices.front().tone == room::Notice::Tone::Info);

    sala.seek(3);
    REQUIRE(sala.room->state().notices.empty());
    sala.hearOnly(0.5f, 1);
    // It comes again with the fall. Once the person closes it, it stays closed.
    hearUntil(5.2);
    REQUIRE(sala.room->state().notices.size() == 1);
    sala.room->dismissNotice(sala.room->state().notices.front().id);
    hearUntil(6);
    REQUIRE(sala.room->state().notices.empty());

    // Even from the very end, where nothing could change any more, the song falls again.
    hearUntil(7.9);
    sala.seek(3);
    sala.hearOnly(0.5f, 1);
    hearUntil(6.5);
    const auto heard = sala.hear();
    REQUIRE(heard.getMagnitude(0, block) < 0.3f);
    REQUIRE(heard.getMagnitude(0, block) > 0.2f);
}

TEST_CASE("The last song is heard whole when no other one is coming", "[room][wait]")
{
    enum class Other
    {
        None,
        Removed,
        Broken
    };
    const auto other = GENERATE(Other::None, Other::Removed, Other::Broken);
    INFO("case " << int(other));
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 8)}, 1);
    const auto broken = sala.folder.getChildFile("b.wav");
    REQUIRE(broken.replaceWithText("not audio"));
    sala.hold = true;
    if (other != Other::None)
        sala.room->add({broken.getFullPathName().toStdString()});
    sala.play();
    sala.hearOnly(0.5f, 1);
    if (other == Other::Removed)
        REQUIRE_FALSE(sala.room->remove(sala.id("b")));
    sala.hold = false;
    REQUIRE(sala.waitUntil([&] { return sala.next().empty(); }));
    sala.hearOnly(0.5f, 7.95 - sala.position());
}

TEST_CASE("When the file arrives while the song falls, the next one enters without a crack", "[room][wait]")
{
    // In seconds after the fall starts. The first one arrives in time for the usual change, the second one when the
    // fall can no longer be changed, and the last one too late to share any of it.
    const auto arrival = GENERATE(-3.0, -1.0, 0.5, 1.2, 2.2);
    INFO("arrives at " << arrival << " s of the fall");
    Sala sala;
    // The average of a few whole turns of the second song is zero, so what is left is the level of the first one.
    constexpr float level = 0.5f, peak = 0.2f;
    constexpr int turn = rate / 500, window = 10 * turn;
    juce::AudioBuffer<float> audio(2, 8 * rate);
    for (int n = 0; n < audio.getNumSamples(); ++n)
        for (int ch = 0; ch < 2; ++ch)
            audio.setSample(ch, n, peak * float(std::sin(juce::MathConstants<double>::twoPi * (n % turn) / turn)));
    sala.add({sala.song("a.wav", level, 8)}, 1);
    sala.hold = true;
    sala.room->add({sala.write("b.wav", audio)});
    sala.play();

    std::vector<float> heard;
    const auto hearUntil = [&](double place) {
        while (sala.position() < place)
        {
            REQUIRE(sala.playback->status().state == Transport::State::playing);
            const auto part = record(sala, double(block) / rate);
            heard.insert(heard.end(), part.begin(), part.end());
        }
    };
    hearUntil(5 + arrival);
    sala.hold = false;
    REQUIRE(sala.waitUntil([&] { return placed(sala).size() == 2; }));
    hearUntil(10);

    // Neither a step nor a hole. Nothing here is steeper than the sine and the fall together.
    CHECK(largestStep(heard, level) < 1.2f * peak * juce::MathConstants<float>::twoPi / float(turn));
    // Once the first song starts to fall it never comes back up, and it never drops at once either. An even fall loses
    // 0.0033 in each window. A window with only a part of a turn is up to 0.0064 off.
    float lowest = level;
    int quiet = 0, longestQuiet = 0;
    for (std::size_t from = 0; from + window <= heard.size(); from += window)
    {
        const std::span part(heard.data() + from, window);
        float sum = 0, loudest = 0;
        for (const auto sample : part)
        {
            sum += sample;
            loudest = std::max(loudest, std::abs(sample));
        }
        const auto now = sum / window;
        INFO(double(from) / rate << " s of the recording: " << now << " after " << lowest);
        REQUIRE(now < lowest + tolerance);
        REQUIRE(now > lowest - 1.5f * tolerance);
        lowest = std::min(lowest, now);
        quiet = loudest < tolerance ? quiet + window : 0;
        longestQuiet = std::max(longestQuiet, quiet);
    }
    CHECK(longestQuiet < rate / 10);
    REQUIRE(sala.now() == "b");
    REQUIRE(sala.next().empty());
    REQUIRE(sala.room->state().notices.empty());
    const auto alone = std::span(heard).last(rate);
    REQUIRE(std::abs(*std::ranges::max_element(alone) - peak) < tolerance);
}

TEST_CASE("With ten songs that take any time to be read, silence only comes when no other one is ready",
          "[room][randomLate]")
{
    // In each of these there are silences and songs that pass others.
    const auto seed = GENERATE(2u, 8u);
    INFO("seed " << seed);
    std::mt19937 random(seed);
    // How many files may be read, and how many the app started to read. They have to outlive the Sala.
    std::atomic<int> allowed = 0, opened = 0;
    Sala sala;
    sala.beforeReading = [&](JobContext &context) {
        const int mine = opened++;
        while (allowed <= mine && !context.cancelRequested())
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    };
    // In seconds of the simulated sound card, so the speed of the computer does not matter. Always the same ones, in
    // any order, because std::shuffle is not the same everywhere.
    std::vector<double> delays{0.5, 0.5, 0.5, 1, 1, 7, 9, 11, 13};
    for (auto i = delays.size(); i > 1; --i)
        std::swap(delays[i - 1], delays[random() % i]);
    std::vector<std::string> files;
    for (int i = 0; i < 10; ++i)
        files.push_back(sala.song("song " + juce::String(i) + ".wav", 0.2f + 0.03f * float(i), 6 + int(random() % 2)));
    sala.room->add(files);

    const auto allowNext = [&] {
        const auto wanted = ++allowed;
        REQUIRE(sala.waitUntil([&] {
            const auto queue = sala.bus.snapshot().queue;
            return std::ranges::count_if(queue, [](const QueueEntry &entry) { return entry.clipId.has_value(); }) ==
                   wanted;
        }));
    };
    allowNext();
    sala.play();

    auto queue = sala.kept();
    float last = 0;
    double sinceRead = 0, sinceReady = 0;
    int silences = 0, passed = 0;
    bool silent = false;
    for (double heardSeconds = 0;; heardSeconds += seconds(block))
    {
        REQUIRE(heardSeconds < 150);
        if (allowed < 10 && sinceRead >= delays[std::size_t(allowed - 1)])
        {
            allowNext();
            sinceRead = 0;
            // The person wants the one that is read now to be the next, sometimes with others already waiting.
            const auto state = sala.room->state();
            const auto reading = std::ranges::find_if(state.queue, &room::QueuedSong::reading);
            if (reading != state.queue.end() && random() % 2)
                // Too close to a change it is refused, and that is fine.
                (void)sala.room->move(reading->song.id, std::nullopt);
            queue = sala.kept();
        }
        const auto audio = sala.hear();
        sinceRead += seconds(block);
        const auto state = sala.room->state();
        const bool isReady = std::ranges::any_of(state.queue, &room::QueuedSong::ready);
        sinceReady = isReady ? sinceReady + seconds(block) : 0;
        // Only the app does this alone, when a song goes ahead of one that was not read.
        if (sala.kept() != queue)
        {
            ++passed;
            queue = sala.kept();
        }

        const bool isOver = allowed == 10 && state.queue.empty();
        const bool wasSilent = std::exchange(silent, audio.getMagnitude(0, block) < tolerance);
        if (isOver && silent && state.playback->state != Transport::State::playing)
            break;
        INFO(heardSeconds << " s, " << state.playback->song.name << ", " << allowed << " read, one of them ready for "
                          << sinceReady << " s");
        if (silent)
        {
            silences += !wasSilent && !isOver;
            // A file that arrives after the fall, or at its end, needs a moment to get to the sound.
            REQUIRE(sinceReady < 1);
        }
        for (int n = 0; n < block; ++n)
        {
            const auto level = audio.getSample(0, n);
            // A song may start at once after silence, and the last one of all ends as it was recorded.
            if (last > tolerance && !isOver && std::abs(level - last) > tolerance / 10)
                FAIL("A step from " << last << " to " << level);
            last = level;
        }
    }
    INFO(silences << " silences, " << passed << " songs passed");
    // All of them were heard, and both things happened.
    REQUIRE(sala.played().size() == 9);
    CHECK(silences > 0);
    CHECK(passed > 0);
}

TEST_CASE("With ten songs read, undo takes out one, and nothing is read or analyzed again", "[room][again]")
{
    Sala sala;
    // Only the reading knows this volume, so the songs that come back must remember it.
    sala.gainDb = -6;
    const auto half = juce::Decibels::decibelsToGain(-6.0f);
    std::vector files{sala.song("a.wav", 0.5f, 10), sala.song("b.wav", 0.2f, 8)};
    const auto other = sala.song("other.wav", 0.35f, 3);
    files.resize(10, other);
    sala.add(files, 10);
    REQUIRE(sala.waitUntil([&] { return sala.nothingRuns(); }));
    const auto nothingNew = [&] {
        sala.turn();
        return sala.started(JobKind::ImportMedia) == 10 && sala.started(JobKind::AnalyzeMedia) == 10;
    };
    REQUIRE(nothingNew());
    sala.play();
    sala.hearOnly(0.5f * half, 1);
    const auto level = sala.hear().getSample(0, 0);
    // Not one sample may change, not even a little.
    const auto hearTheSame = [&] {
        for (int i = 0; i < rate / block; ++i)
        {
            const auto heard = sala.hear().findMinMax(0, 0, block);
            INFO("block " << i << ": " << heard.getStart() << " to " << heard.getEnd());
            REQUIRE(heard.getStart() == level);
            REQUIRE(heard.getEnd() == level);
        }
    };

    const auto ten = sala.bus.snapshot();
    REQUIRE(ten.queue.size() == 10);
    REQUIRE(sala.undo().ok);
    // Already in the undo, and not a moment later.
    const auto nine = sala.bus.snapshot();
    REQUIRE(nine.queue == std::vector(ten.queue.begin(), ten.queue.end() - 1));
    REQUIRE(nine.tracks.size() == 9);
    // The ninth one only loses the change to the tenth.
    REQUIRE(std::equal(nine.tracks.begin(), nine.tracks.end() - 1, ten.tracks.begin()));
    REQUIRE(nine.tracks.back().mixer == ten.tracks[8].mixer);
    hearTheSame();
    REQUIRE(sala.redo().ok);
    REQUIRE(sala.bus.snapshot() == ten);
    hearTheSame();
    REQUIRE(sala.undo().ok);
    sala.hearChange(0.5f * half, 0.2f * half, 9);
    REQUIRE(nothingNew());

    // One song for each step, all the way back and forth.
    REQUIRE_FALSE(sala.room->pause());
    const auto readySongs = [&] {
        sala.turn();
        const auto state = sala.room->state();
        REQUIRE(sala.allReady());
        return state.queue.size() + (state.playback ? 1 : 0);
    };
    REQUIRE(sala.redo().ok);
    for (std::size_t left = 10; left > 0; --left)
    {
        REQUIRE(sala.bus.snapshot().queue.size() == left);
        REQUIRE(sala.bus.snapshot().tracks.size() == left);
        REQUIRE(sala.undo().ok);
    }
    REQUIRE(readySongs() == 0);
    REQUIRE(sala.room->state().blocked.undo);
    for (std::size_t songs = 1; songs <= 10; ++songs)
    {
        REQUIRE(sala.redo().ok);
        REQUIRE(readySongs() == songs);
        REQUIRE(sala.bus.snapshot().queue.size() == songs);
        for (const auto &track : sala.bus.snapshot().tracks)
            REQUIRE(track.mixer.volumeDb == -6);
    }
    REQUIRE(sala.room->state().blocked.redo);
    REQUIRE(nothingNew());
}

TEST_CASE("Moving and taking out a song before it is read can be undone", "[room][unread]")
{
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 14)}, 1);
    sala.play();
    sala.hold = true;
    sala.room->add({sala.song("b.wav", 0.2f, 5), sala.song("c.wav", 0.35f, 5), sala.song("d.wav", 0.25f, 5)});
    REQUIRE_FALSE(sala.room->move(sala.id("d"), std::nullopt));
    REQUIRE_FALSE(sala.room->remove(sala.id("b")));
    REQUIRE(sala.next() == Names{"d", "c"});
    sala.hearOnly(0.5f, 0.5);
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.next() == Names{"d", "b", "c"});
    // The place that the person chose is theirs, for when the app orders the queue by itself.
    REQUIRE(sala.kept() == Names{"a.wav", "d.wav*", "b.wav", "c.wav"});
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.next() == Names{"b", "c", "d"});
    REQUIRE(sala.kept() == Names{"a.wav", "b.wav", "c.wav", "d.wav"});
    sala.hearOnly(0.5f, 0.5);
    REQUIRE(sala.redo().ok);
    REQUIRE(sala.kept() == Names{"a.wav", "d.wav*", "b.wav", "c.wav"});

    sala.hold = false;
    REQUIRE(sala.waitUntil([&] { return sala.allReady(); }));
    REQUIRE(sala.next() == Names{"d", "b", "c"});
    // The move is still the last thing that the person did, although the app read the songs after it.
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.next() == Names{"b", "c", "d"});
    REQUIRE(sala.allReady());
    REQUIRE(sala.redo().ok);
    REQUIRE(sala.next() == Names{"d", "b", "c"});
    REQUIRE(sala.kept() == Names{"a.wav", "d.wav*", "b.wav", "c.wav"});
    sala.hearChange(0.5f, 0.25f, 15);
}

TEST_CASE("A song that is not read in time stays behind the next one, until the person moves them", "[room][unread]")
{
    // It is in the queue all the time, or comes back when the next one already plays.
    const auto [comesBack, isPlayed] =
        GENERATE(std::pair{false, false}, std::pair{true, false}, std::pair{false, true});
    INFO((comesBack ? "comes back" : "in the queue") << (isPlayed ? ", played" : ", moved"));
    const std::string late = comesBack ? "late.wav" : "late.wav*";
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 6), sala.song("next.wav", 0.35f, 20)}, 2);
    // The end of an analysis would also make the app look at the queue.
    REQUIRE(sala.waitUntil([&] { return sala.nothingRuns(); }));
    sala.hold = true;
    sala.room->add({sala.song("late.wav", 0.2f, 5)});
    const auto first = sala.bus.snapshot().queue.front().id;
    REQUIRE(sala.bus.execute(MoveInQueueCommand{sala.id("late"), first, !comesBack}).ok);
    sala.room->add({sala.song("b.wav", 0.25f, 5)});
    if (comesBack)
        REQUIRE_FALSE(sala.room->remove(sala.id("late")));
    sala.play();
    sala.hearChange(0.5f, 0.35f, 7);
    if (comesBack)
        REQUIRE(sala.undo().ok);
    REQUIRE(sala.kept() == Names{"a.wav", "next.wav", late, "b.wav"});
    sala.hold = false;
    REQUIRE(sala.waitUntil([&] { return sala.allReady(); }));

    // The app did that by itself before the undo, and what is heard stays.
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.kept() == Names{"a.wav", "next.wav", late});
    sala.hearOnly(0.35f, 0.5);

    // Back in the first song, the last word is of the person.
    REQUIRE_FALSE(sala.room->pause());
    REQUIRE_FALSE(sala.playback->seek(rate));
    sala.turn();
    if (isPlayed)
        REQUIRE_FALSE(sala.room->playSong(sala.id("late"), SongChange::Transition));
    else if (comesBack)
        REQUIRE_FALSE(sala.room->move(sala.id("next"), sala.id("late")));
    else
        REQUIRE_FALSE(sala.room->move(sala.id("late"), std::nullopt));
    sala.room->add({sala.song("c.wav", 0.25f, 5)});
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.next() == Names{"late", "next"});
}

// Puts the queue in this order in an automatic step, as the app will do when it orders the songs by itself. A song that
// the person moved must already be in its place, because the app never moves it.
void orderByItself(Sala &sala, const Names &wanted)
{
    auto queue = sala.bus.snapshot().queue;
    REQUIRE(queue.size() == wanted.size());
    std::vector<Command> moves;
    for (std::size_t i = 0; i < wanted.size(); ++i)
    {
        const auto place = queue.begin() + std::ptrdiff_t(i);
        const auto song = std::ranges::find(place, queue.end(), wanted[i] + ".wav", &QueueEntry::fileName);
        REQUIRE(song != queue.end());
        if (song == place)
            continue;
        const auto after = i == 0 ? std::nullopt : std::optional(queue[i - 1].id);
        moves.push_back(MoveInQueueCommand{song->id, after, song->fixed});
        std::rotate(place, song, song + 1);
    }
    REQUIRE(sala.bus.executeAutomaticGroup("Order", moves).ok);
    // The mix follows the queue.
    sala.turn();
    REQUIRE(sala.bus.snapshot().queue == queue);
}

TEST_CASE("After the app orders ten songs, undo takes out only the tenth", "[room][history]")
{
    const bool playing = GENERATE(false, true);
    INFO((playing ? "playing" : "before Play"));
    Sala sala;
    std::vector files{sala.song("a.wav", 0.5f, 20), sala.song("b.wav", 0.35f, 4)};
    for (const auto *name : {"c", "d", "e", "f", "g"})
        files.push_back(sala.song(juce::String(name) + ".wav", 0.35f, 4));
    files.push_back(sala.song("h.wav", 0.2f, 7));
    files.push_back(sala.song("i.wav", 0.35f, 4));
    files.push_back(sala.song("j.wav", 0.35f, 4));
    sala.add(files, 10);
    if (playing)
    {
        sala.play();
        sala.hearOnly(0.5f, 0.5);
    }
    orderByItself(sala, {"a", "h", "c", "j", "e", "b", "i", "d", "g", "f"});
    const auto ordered = sala.bus.snapshot().queue;

    REQUIRE(sala.undo().ok);
    REQUIRE(sala.now() == "a");
    REQUIRE(sala.next() == Names{"h", "c", "e", "b", "i", "d", "g", "f"});
    REQUIRE(sala.allReady());
    REQUIRE(sala.redo().ok);
    REQUIRE(sala.bus.snapshot().queue == ordered);

    // One song for each step, also when the app ordered them after the step.
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.next() == Names{"h", "c", "e", "b", "d", "g", "f"});
    if (!playing)
        return;
    // The song that plays does not notice, and the next one is the one on the screen.
    sala.hearOnly(0.5f, 0.5);
    sala.seek(15);
    sala.hearChange(0.5f, 0.2f, 6);
    REQUIRE(sala.now() == "h");
}

TEST_CASE("Undoing a move puts the song back where it was, for the app to order again", "[room][history]")
{
    const bool playing = GENERATE(false, true);
    INFO((playing ? "playing" : "before Play"));
    Sala sala;
    std::vector files{sala.song("a.wav", 0.5f, 20)};
    for (const auto *name : {"b", "c", "d", "e", "f"})
        files.push_back(sala.song(juce::String(name) + ".wav", 0.35f, 7));
    sala.add(files, 6);
    orderByItself(sala, {"a", "e", "c", "d", "b", "f"});
    if (playing)
    {
        sala.play();
        sala.hearOnly(0.5f, 0.5);
    }
    REQUIRE_FALSE(sala.room->move(sala.id("d"), std::nullopt));
    REQUIRE(sala.kept() == Names{"a.wav", "d.wav*", "e.wav", "c.wav", "b.wav", "f.wav"});

    // Without anything from the app in between.
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.kept() == Names{"a.wav", "e.wav", "c.wav", "d.wav", "b.wav", "f.wav"});
    REQUIRE(sala.redo().ok);
    REQUIRE(sala.kept() == Names{"a.wav", "d.wav*", "e.wav", "c.wav", "b.wav", "f.wav"});

    orderByItself(sala, {"a", "d", "f", "b", "c", "e"});
    const auto ordered = sala.bus.snapshot().queue;
    REQUIRE(sala.undo().ok);
    // Its place is how many songs come before it. The others stay as the screen shows them.
    REQUIRE(sala.kept() == Names{"a.wav", "f.wav", "b.wav", "d.wav", "c.wav", "e.wav"});
    REQUIRE(sala.redo().ok);
    REQUIRE(sala.bus.snapshot().queue == ordered);
    if (playing)
        sala.hearOnly(0.5f, 0.5);
}

TEST_CASE("Undoing a removal puts the song back where it was", "[room][history]")
{
    const bool playing = GENERATE(false, true);
    INFO((playing ? "playing" : "before Play"));
    Sala sala;
    std::vector files{sala.song("a.wav", 0.5f, 20)};
    for (const auto *name : {"b", "c", "d", "e", "f"})
        files.push_back(sala.song(juce::String(name) + ".wav", 0.35f, 7));
    sala.add(files, 6);
    Names removed, ordered, back;
    std::string song;
    SECTION("a loose one")
    {
        song = "c";
        removed = {"a.wav", "b.wav", "d.wav", "e.wav", "f.wav"};
        ordered = {"a", "f", "e", "b", "d"};
        back = {"a.wav", "f.wav", "c.wav", "e.wav", "b.wav", "d.wav"};
    }
    SECTION("one that the person had put there")
    {
        REQUIRE(sala.bus.execute(SetQueueFixedCommand{sala.id("c"), true}).ok);
        song = "c";
        removed = {"a.wav", "b.wav", "d.wav", "e.wav", "f.wav"};
        ordered = {"a", "f", "e", "b", "d"};
        back = {"a.wav", "f.wav", "c.wav*", "e.wav", "b.wav", "d.wav"};
    }
    SECTION("one before a song that the person had put in its place")
    {
        // "d" goes up with the removal, and down again with the undo.
        REQUIRE(sala.bus.execute(SetQueueFixedCommand{sala.id("d"), true}).ok);
        song = "b";
        removed = {"a.wav", "c.wav", "d.wav*", "e.wav", "f.wav"};
        ordered = {"a", "f", "d", "e", "c"};
        back = {"a.wav", "b.wav", "f.wav", "d.wav*", "e.wav", "c.wav"};
    }
    if (playing)
    {
        sala.play();
        sala.hearOnly(0.5f, 0.5);
    }
    REQUIRE_FALSE(sala.room->remove(sala.id(song)));
    REQUIRE(sala.kept() == removed);
    orderByItself(sala, ordered);
    const auto without = sala.bus.snapshot().queue;
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.kept() == back);
    REQUIRE(sala.allReady());
    REQUIRE(sala.redo().ok);
    REQUIRE(sala.bus.snapshot().queue == without);
    if (playing)
        sala.hearOnly(0.5f, 0.5);
}

// "late" is still being read and comes right after the song that plays. The ones after it are ready, except for "z",
// the last one that the person added.
void addWithLate(Sala &sala, const std::vector<std::string> &ready)
{
    sala.add(ready, ready.size());
    // The end of an analysis would also make the app look at the queue.
    REQUIRE(sala.waitUntil([&] { return sala.nothingRuns(); }));
    sala.hold = true;
    sala.room->add({sala.song("late.wav", 0.3f, 7)});
    REQUIRE(sala.bus.execute(MoveInQueueCommand{sala.id("late"), sala.bus.snapshot().queue.front().id, false}).ok);
    sala.room->add({sala.song("z.wav", 0.3f, 7)});
}
void hearUntilKept(Sala &sala, const Names &wanted, double limitSeconds)
{
    for (int i = 0; sala.kept() != wanted; ++i)
    {
        REQUIRE(i < int(limitSeconds * rate / block));
        sala.hear();
    }
}

// Sequence 2715 of issue #257.
TEST_CASE("After a song passes one that was not read, undo takes back only the last move", "[room][history]")
{
    const bool paused = GENERATE(false, true);
    INFO((paused ? "paused in the next song" : "just before the next song"));
    Sala sala;
    addWithLate(sala, {sala.song("a.wav", 0.5f, 8), sala.song("d.wav", 0.35f, 7), sala.song("c.wav", 0.2f, 12)});
    REQUIRE_FALSE(sala.room->move(sala.id("d"), sala.id("c")));
    REQUIRE(sala.kept() == Names{"a.wav", "late.wav", "c.wav", "d.wav*", "z.wav"});
    sala.play();
    const Names passed{"a.wav", "c.wav", "late.wav", "d.wav*", "z.wav"};
    hearUntilKept(sala, passed, 6);
    if (paused)
    {
        sala.hearChange(0.5f, 0.2f, 6);
        REQUIRE(sala.now() == "c");
        REQUIRE_FALSE(sala.room->pause());
    }

    REQUIRE(sala.undo().ok);
    // Two songs come before "d" again, "c" stays where it is heard, and "z" stays in the queue.
    REQUIRE(sala.kept() == Names{"a.wav", "c.wav", "d.wav", "late.wav", "z.wav"});
    REQUIRE(sala.redo().ok);
    REQUIRE(sala.kept() == passed);
    if (!paused)
        sala.hearChange(0.5f, 0.2f, 6);
    REQUIRE(sala.now() == "c");
}

// Sequence 2560 of issue #257. The song passes at once, which is right, and the undo is still of one step.
TEST_CASE("A move that makes the next song enter at once can be undone alone", "[room][history]")
{
    Sala sala;
    // The change to a song of 4 s has 2 s, and the one to "c" has 3 s, so it starts 1 s earlier.
    addWithLate(sala, {sala.song("a.wav", 0.5f, 10), sala.song("short.wav", 0.35f, 4), sala.song("c.wav", 0.2f, 12)});
    sala.play();
    REQUIRE(sala.waitUntil([&] {
        sala.hear();
        return sala.position() > 5.5;
    }));
    REQUIRE(sala.position() < 5.9);
    REQUIRE(sala.kept() == Names{"a.wav", "late.wav", "short.wav", "c.wav", "z.wav"});
    REQUIRE_FALSE(sala.room->move(sala.id("short"), sala.id("c")));
    const Names passed{"a.wav", "c.wav", "late.wav", "short.wav*", "z.wav"};
    REQUIRE(sala.kept() == passed);

    REQUIRE(sala.undo().ok);
    REQUIRE(sala.kept() == Names{"a.wav", "c.wav", "short.wav", "late.wav", "z.wav"});
    REQUIRE(sala.redo().ok);
    REQUIRE(sala.kept() == passed);
    sala.hearChange(0.5f, 0.2f, 6);
    REQUIRE(sala.now() == "c");
}

// Sequence 1366 of issue #257: the same with redo, when all the files are read and the sound is paused.
TEST_CASE("After a song passed one that was not read, redo brings back only the next step", "[room][history]")
{
    Sala sala;
    addWithLate(sala, {sala.song("a.wav", 0.5f, 8), sala.song("c.wav", 0.2f, 12), sala.song("d.wav", 0.35f, 7)});
    REQUIRE_FALSE(sala.room->move(sala.id("d"), sala.id("late")));
    REQUIRE_FALSE(sala.room->remove(sala.id("z")));
    REQUIRE(sala.kept() == Names{"a.wav", "late.wav", "d.wav*", "c.wav"});
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.kept() == Names{"a.wav", "late.wav", "c.wav", "d.wav", "z.wav"});
    sala.play();
    const Names passed{"a.wav", "c.wav", "late.wav", "d.wav", "z.wav"};
    hearUntilKept(sala, passed, 6);
    REQUIRE_FALSE(sala.room->pause());
    REQUIRE_FALSE(sala.playback->seek(rate));
    sala.hold = false;
    REQUIRE(sala.waitUntil([&] { return sala.allReady() && sala.nothingRuns(); }));
    REQUIRE(sala.kept() == passed);

    REQUIRE(sala.redo().ok);
    REQUIRE(sala.kept() == Names{"a.wav", "c.wav", "d.wav*", "late.wav", "z.wav"});
    REQUIRE(sala.redo().ok);
    REQUIRE(sala.kept() == Names{"a.wav", "c.wav", "d.wav*", "late.wav"});
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.kept() == passed);
}

// Seed 24 of issue #375: a song that the person placed was not read in time and another one passed it. Undoing a later
// addition must only remove that addition, leaving the passed song in its place.
TEST_CASE("After a song passes a fixed one that was not read, undo takes back only a later addition", "[room][history]")
{
    const bool paused = GENERATE(false, true);
    INFO((paused ? "paused after both played" : "playing the passed song"));
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 6), sala.song("b.wav", 0.35f, 6), sala.song("c.wav", 0.2f, 10)}, 3);
    REQUIRE(sala.waitUntil([&] { return sala.nothingRuns(); }));
    sala.hold = true;
    sala.room->add({sala.song("late.wav", 0.3f, 6)});
    REQUIRE_FALSE(sala.room->move(sala.id("late"), std::nullopt));
    sala.room->add({sala.song("z.wav", 0.15f, 6)});
    REQUIRE(sala.kept() == Names{"a.wav", "late.wav*", "b.wav", "c.wav", "z.wav"});
    sala.play();
    const Names passed{"a.wav", "b.wav", "late.wav*", "c.wav", "z.wav"};
    hearUntilKept(sala, passed, 5);
    sala.hold = false;
    REQUIRE(sala.waitUntil([&] { return sala.allReady() && sala.nothingRuns(); }));
    REQUIRE(sala.kept() == passed);

    REQUIRE_FALSE(sala.playback->seek((paused ? 13 : 10) * rate));
    if (paused)
        REQUIRE_FALSE(sala.room->pause());
    sala.turn();
    REQUIRE(sala.now() == (paused ? "c" : "late"));

    REQUIRE_FALSE(sala.room->state().blocked.undo);
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.kept() == Names{"a.wav", "b.wav", "late.wav*", "c.wav"});
    REQUIRE(sala.redo().ok);
    REQUIRE(sala.kept() == passed);
}

// Seed 52 of issue #375: a song that was removed comes back by undo after a fixed song already played, so it stays
// after that song. Undoing an earlier addition must not move the fixed song behind it.
TEST_CASE("After a removed song returns behind a fixed one, undo takes back only the previous addition",
          "[room][history]")
{
    const bool paused = GENERATE(false, true);
    INFO((paused ? "paused after both played" : "playing after both played"));
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 6), sala.song("b.wav", 0.35f, 6), sala.song("c.wav", 0.2f, 6),
              sala.song("d.wav", 0.15f, 10)},
             4);
    // Make "c" fixed right after "b" (move after "d", then back after "b").
    REQUIRE_FALSE(sala.room->move(sala.id("c"), sala.id("d")));
    REQUIRE_FALSE(sala.room->move(sala.id("c"), sala.id("b")));
    REQUIRE(sala.kept() == Names{"a.wav", "b.wav", "c.wav*", "d.wav"});
    sala.add({sala.song("z.wav", 0.1f, 6)}, 5);
    REQUIRE_FALSE(sala.room->remove(sala.id("b")));
    REQUIRE(sala.kept() == Names{"a.wav", "c.wav*", "d.wav", "z.wav"});

    sala.play();
    // Advance until "c" and "d" have started, so "b" returns after them.
    REQUIRE_FALSE(sala.playback->seek(10 * rate));
    sala.turn();
    REQUIRE(sala.now() == "d");
    REQUIRE(sala.undo().ok);
    const Names returned{"a.wav", "c.wav*", "d.wav", "b.wav", "z.wav"};
    REQUIRE(sala.kept() == returned);

    if (paused)
        REQUIRE_FALSE(sala.room->pause());
    sala.turn();
    REQUIRE_FALSE(sala.room->state().blocked.undo);
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.kept() == Names{"a.wav", "c.wav*", "d.wav", "b.wav"});
    REQUIRE(sala.redo().ok);
    REQUIRE(sala.kept() == returned);
}

// Seed 85 of the random sequences.
TEST_CASE("A redo that would only skip the silence before a song is nothing to redo", "[room][history]")
{
    Sala sala;
    juce::AudioBuffer<float> audio(2, 8 * rate);
    audio.clear();
    for (int ch = 0; ch < 2; ++ch)
        std::fill_n(audio.getWritePointer(ch, rate), 7 * rate, 0.2f);
    sala.add({sala.song("a.wav", 0.5f, 12), sala.write("b.wav", audio)}, 2);
    REQUIRE_FALSE(sala.room->playSong(sala.id("b"), SongChange::Cut));
    REQUIRE_FALSE(sala.room->pause());
    REQUIRE(sala.kept() == Names{"b.wav*", "a.wav"});
    const auto chosen = sala.bus.snapshot().queue;
    REQUIRE(sala.undo().ok);
    sala.turn();
    REQUIRE(sala.kept() == Names{"a.wav", "b.wav"});
    // Nobody heard "a" yet, so "b" may still go before it.
    REQUIRE(sala.position() == 0);
    REQUIRE(sala.redo().ok);
    REQUIRE(sala.bus.snapshot().queue == chosen);
    REQUIRE(sala.undo().ok);
    sala.turn();

    sala.play();
    sala.hearOnly(0.5f, 1);
    // Now "b" can only come after it, where it already is.
    const auto before = sala.bus.snapshot();
    REQUIRE(sala.room->state().blocked.redo);
    REQUIRE_FALSE(sala.redo().ok);
    REQUIRE(sala.bus.snapshot() == before);
    REQUIRE_FALSE(sala.room->pause());
    REQUIRE(sala.room->state().blocked.redo);
    REQUIRE_FALSE(sala.redo().ok);
}

TEST_CASE("A song that comes back too late for its place plays right after the one that is heard", "[room][history]")
{
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 6), sala.song("b.wav", 0.35f, 7), sala.song("c.wav", 0.2f, 15),
              sala.song("d.wav", 0.3f, 7)},
             4);
    const bool moved = GENERATE(false, true);
    INFO((moved ? "moved" : "removed"));
    REQUIRE_FALSE((moved ? sala.room->move(sala.id("b"), sala.id("d")) : sala.room->remove(sala.id("b"))));
    sala.play();
    sala.hearChange(0.5f, 0.2f, 7);
    const auto without = sala.kept();
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.kept() == Names{"a.wav", "c.wav", "b.wav", "d.wav"});
    sala.hearOnly(0.2f, 0.5);
    REQUIRE(sala.redo().ok);
    REQUIRE(sala.kept() == without);
    sala.hearOnly(0.2f, 0.5);
}

TEST_CASE("A file that did not open leaves no undo that does nothing", "[room][broken]")
{
    Sala sala;
    const auto broken = sala.folder.getChildFile("broken.mp3");
    REQUIRE(broken.replaceWithText("not audio"));
    const auto first = sala.song("first.wav", 0.5f, 7);
    sala.add({first}, 1);
    sala.hold = true;
    sala.room->add({broken.getFullPathName().toStdString(), sala.song("second.wav", 0.3f, 7)});
    REQUIRE_FALSE(sala.room->move(sala.id("broken"), sala.id("second")));
    REQUIRE(sala.next() == Names{"second", "broken"});
    sala.hold = false;
    REQUIRE(sala.waitUntil([&] { return sala.next() == Names{"second"} && sala.allReady(); }));

    // Four things were done, and two of them were only about the file that left.
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.kept() == Names{"first.wav"});
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.kept().empty());
    REQUIRE(sala.room->state().blocked.undo);
    REQUIRE_FALSE(sala.undo().ok);
    REQUIRE(sala.redo().ok);
    REQUIRE(sala.kept() == Names{"first.wav"});
    REQUIRE(sala.redo().ok);
    REQUIRE(sala.kept() == Names{"first.wav", "second.wav"});
    REQUIRE(sala.room->state().blocked.redo);
    REQUIRE_FALSE(sala.redo().ok);

    // Trying again is a new thing to do, and to undo.
    REQUIRE(sala.room->state().notices.size() == 1);
    REQUIRE(juce::File(juce::String::fromUTF8(first.c_str())).copyFileTo(broken));
    sala.room->retryNotice(sala.room->state().notices.front().id);
    REQUIRE(sala.waitUntil([&] { return sala.next() == Names{"second", "broken"} && sala.allReady(); }));
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.kept() == Names{"first.wav", "second.wav"});
}

TEST_CASE("The project keeps the whole queue, and the screen shows what comes next", "[room][project]")
{
    Sala sala;
    sala.hold = true;
    sala.room->add({sala.song("a.wav", 0.5f, 7), sala.song("b.wav", 0.2f, 12), sala.song("c.wav", 0.35f, 5)});
    // There before any file is read, and never with the folder.
    REQUIRE(sala.kept() == Names{"a.wav", "b.wav", "c.wav"});
    sala.hold = false;
    REQUIRE(sala.waitUntil([&] { return sala.now() == "a" && sala.next().size() == 2 && sala.allReady(); }));

    sala.play();
    sala.hearChange(0.5f, 0.2f, 8);
    REQUIRE(sala.now() == "b");
    REQUIRE(sala.next() == Names{"c"});
    REQUIRE(sala.kept() == Names{"a.wav", "b.wav", "c.wav"});
    // Whatever comes next goes after what was already heard.
    sala.room->add({sala.song("d.wav", 0.25f, 5)});
    REQUIRE_FALSE(sala.room->move(sala.id("d"), std::nullopt));
    REQUIRE(sala.kept() == Names{"a.wav", "b.wav", "d.wav*", "c.wav"});
    REQUIRE(sala.waitUntil([&] { return sala.allReady(); }));

    // A song that enters the queue by itself, with a file that the project already has, only has to be put in the mix.
    const auto song = sala.bus.snapshot().queue[1];
    REQUIRE(song.mediaId);
    const auto again = generateId();
    REQUIRE(sala.bus
                .executeGroup("Repeat",
                              {AddToQueueCommand{again, song.fileName}, LinkQueueEntryCommand{again, *song.mediaId}})
                .ok);
    REQUIRE(sala.waitUntil([&] { return sala.next() == Names{"d", "c", "b"} && sala.allReady(); }));
    REQUIRE(sala.started(JobKind::ImportMedia) == 4);
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.next() == Names{"d", "c"});
    sala.hearOnly(0.2f, 1);
}

TEST_CASE("A file imported by a command is a step of its own and stays out of the queue", "[room][project]")
{
    Sala sala;
    const auto job = sala.jobs->start(ImportJob{sala.song("a.wav", 0.5f, 1)});
    REQUIRE(std::holds_alternative<Id>(job));
    REQUIRE(sala.waitUntil([&] { return sala.nothingRuns(); }));
    REQUIRE(sala.bus.snapshot().media.size() == 1);
    REQUIRE(sala.kept().empty());
    REQUIRE(sala.next().empty());
    REQUIRE_FALSE(sala.room->state().blocked.undo);
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.bus.snapshot().media.empty());
}

TEST_CASE("A song whose file nobody knows leaves the queue with a warning", "[room][project]")
{
    Sala sala;
    const auto first = generateId();
    REQUIRE(sala.bus.execute(AddToQueueCommand{first, "lost.mp3"}).ok);
    sala.add({sala.song("a.wav", 0.5f, 1)}, 1);
    REQUIRE(sala.kept() == Names{"a.wav"});
    const auto notices = sala.room->state().notices;
    REQUIRE(notices.size() == 1);
    REQUIRE(notices.front().text ==
            "Retiramos lost.mp3 da fila porque não sabemos onde está o arquivo. Adicione de novo.");
    // It would fail again.
    REQUIRE_FALSE(notices.front().canRetry);
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.kept().empty());
    REQUIRE(sala.room->state().blocked.undo);
    REQUIRE(sala.redo().ok);
    REQUIRE(sala.kept() == Names{"a.wav"});
    REQUIRE(sala.room->state().notices == notices);
}

// A request to the AI, the way its tools will edit the queue: on a draft, by the rules of the Sala.
struct Request
{
    Sala &sala;
    // Without it, only assemble() protects what plays.
    DraftSession::Fit fit{};
    DraftSession drafts{sala.bus,
                        [this](const std::vector<Command> &commands, const ProjectSnapshot &after) {
                            return sala.room->assemble(commands, after);
                        },
                        fit};
    Id id = drafts.open("Pedido").value();

    Draft &draft()
    {
        return *drafts.find(id);
    }
    // The first one with this name.
    Id song(const std::string &name)
    {
        for (const auto &entry : draft().snapshot().queue)
            if (entry.fileName == name + ".wav")
                return entry.id;
        FAIL("Not in the draft: " << name);
        return {};
    }
    std::optional<CommandError> edit(room::QueueEdit edited)
    {
        if (auto *error = std::get_if<CommandError>(&edited))
            return std::move(*error);
        if (const auto &commands = std::get<std::vector<Command>>(edited); !commands.empty())
            REQUIRE(draft().executeGroup("A tool", commands).ok);
        return {};
    }
    // Without `after`, it becomes the next one.
    std::optional<CommandError> move(const std::string &name, const std::optional<Id> &after = {})
    {
        return edit(room::moveSong(draft().snapshot().queue, sala.room->held(), song(name), after));
    }
    std::optional<CommandError> remove(const std::string &name)
    {
        return edit(room::removeSong(draft().snapshot().queue, sala.room->held(), song(name)));
    }
    // Once more, from the file that the project has.
    std::optional<CommandError> put(const std::string &name, const std::optional<Id> &after = {})
    {
        const auto project = draft().snapshot();
        const auto entry = std::ranges::find(project.queue, song(name), &QueueEntry::id);
        return edit(room::putSong(project, sala.room->held(), entry->mediaId.value(), after));
    }
    DraftSession::Answer apply()
    {
        DraftSession::Answer answer;
        drafts.apply(id, [&](const auto &given) { answer = given; });
        return answer;
    }
};
using Outcome = DraftSession::Outcome;

TEST_CASE("What the AI did to the queue enters in one step, and the song that plays does not notice", "[room][request]")
{
    const bool paused = GENERATE(false, true);
    INFO((paused ? "paused" : "playing"));
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 30), sala.song("b.wav", 0.2f, 7), sala.song("c.wav", 0.35f, 7),
              sala.song("d.wav", 0.25f, 7), sala.song("e.wav", 0.3f, 7)},
             5);
    sala.play();
    sala.hearOnly(0.5f, 1);
    if (paused)
        REQUIRE_FALSE(sala.room->pause());
    const auto goesOn = [&] {
        if (!paused)
            sala.hearOnly(0.5f, 0.5);
    };
    const Names before{"a.wav", "b.wav", "c.wav", "d.wav", "e.wav"};
    // As when the person moves a song, its place is fixed.
    const Names after{"a.wav", "d.wav*", "c.wav*", "c.wav", "e.wav", "a.wav"};

    Request request{sala};
    REQUIRE_FALSE(request.move("d"));
    REQUIRE_FALSE(request.remove("b"));
    REQUIRE_FALSE(request.put("c", request.song("d")));
    REQUIRE_FALSE(request.put("a"));
    goesOn();
    REQUIRE(sala.kept() == before);

    REQUIRE(request.apply().outcome == Outcome::Applied);
    REQUIRE(sala.kept() == after);
    REQUIRE(sala.next() == Names{"d", "c", "c", "e", "a"});
    REQUIRE(sala.allReady());
    goesOn();
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.kept() == before);
    REQUIRE(sala.next() == Names{"b", "c", "d", "e"});
    REQUIRE(sala.allReady());
    goesOn();
    REQUIRE(sala.redo().ok);
    REQUIRE(sala.kept() == after);
    goesOn();

    if (paused)
        sala.play();
    sala.seek(25);
    sala.hearChange(0.5f, 0.25f, 8);
    REQUIRE(sala.now() == "d");
}

TEST_CASE("The AI and the person lead to the same mix with the same edits", "[room][request]")
{
    Sala sala;
    sala.add({sala.beat("a.wav", 0.5f, 120), sala.beat("b.wav", 0.2f, 124), sala.beat("c.wav", 0.35f, 118),
              sala.beat("d.wav", 0.25f, 122), sala.beat("e.wav", 0.3f, 126)},
             5);
    // The app goes on with the changes on the beat after each edit.
    const auto settled = [&] {
        int quiet = 0;
        REQUIRE(sala.waitUntil([&, last = sala.bus.revision()]() mutable {
            quiet = sala.nothingRuns() && sala.bus.revision() == last ? quiet + 1 : 0;
            last = sala.bus.revision();
            return quiet > 20;
        }));
        return sala.bus.snapshot();
    };
    const auto before = settled();

    Request request{sala};
    REQUIRE_FALSE(request.move("e"));
    REQUIRE_FALSE(request.move("b", request.song("c")));
    REQUIRE_FALSE(request.remove("d"));
    REQUIRE(request.apply().outcome == Outcome::Applied);
    const auto byAi = settled();
    REQUIRE(sala.undo().ok);
    REQUIRE(settled() == before);

    REQUIRE_FALSE(sala.room->move(sala.id("e"), std::nullopt));
    REQUIRE_FALSE(sala.room->move(sala.id("b"), sala.id("c")));
    REQUIRE_FALSE(sala.room->remove(sala.id("d")));
    REQUIRE(settled() == byAi);
    REQUIRE(sala.next() == Names{"e", "c", "b"});
}

TEST_CASE("When a song of the request starts first, nothing enters and the person knows why", "[room][refusal]")
{
    constexpr auto isNear = "A troca para esta música já vai começar.", hasStarted = "Esta música já começou a tocar.";
    struct Case
    {
        const char *what;
        // Where the music is when the request ends. The change from "a" to "b" goes from 7 s to 10 s.
        double seconds;
        // The request takes "b" out, or puts "d" before it.
        bool removes;
        const char *why;
    };
    const auto [what, seconds, removes, why] =
        GENERATE(Case{"about to leave", 5.5, true, isNear}, Case{"about to lose its turn", 5.5, false, isNear},
                 Case{"coming in", 8, true, isNear}, Case{"already plays", 10.5, true, hasStarted},
                 Case{"already plays, and another one would come before it", 10.5, false, hasStarted});
    INFO(what);
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 10), sala.song("b.wav", 0.2f, 12), sala.song("c.wav", 0.35f, 8),
              sala.song("d.wav", 0.25f, 8)},
             4);
    const auto a = sala.room->state().playback->song.id, b = sala.id("b");
    sala.play();
    sala.hearOnly(0.5f, 1);
    Request request{sala};
    const auto refused = removes ? request.remove("b") : request.move("d");
    REQUIRE_FALSE(refused);
    // This one could still enter.
    REQUIRE_FALSE(request.remove("c"));
    sala.seek(seconds);

    const auto before = sala.bus.snapshot();
    const auto revision = sala.bus.revision();
    const auto answer = request.apply();
    REQUIRE(answer.outcome == Outcome::Refused);
    REQUIRE(answer.error->message == std::string("O pedido não entrou por causa de “b”. ") + why);
    REQUIRE(sala.bus.snapshot() == before);
    REQUIRE(sala.bus.revision() == revision);
    REQUIRE(request.drafts.discard(request.id));

    // From now on the AI hears the same as the person who clicks.
    Request later{sala};
    for (const auto &song : {a, b})
    {
        const auto queue = later.draft().snapshot().queue;
        const auto removed = later.edit(room::removeSong(queue, sala.room->held(), song));
        const auto moved = later.edit(room::moveSong(queue, sala.room->held(), song, later.song("c")));
        REQUIRE(removed);
        REQUIRE(moved);
        REQUIRE(removed->message == sala.room->remove(song)->message);
        REQUIRE(moved->message == sala.room->move(song, sala.id("c"))->message);
    }
    if (seconds > 10)
        sala.hearOnly(0.2f, 1);
    else
        sala.hearChange(0.5f, 0.2f, 6);
    REQUIRE(sala.now() == "b");
    REQUIRE(sala.next() == Names{"c", "d"});
}

TEST_CASE("A clip that the app moved during the request does not keep the AI from taking the song out",
          "[room][request]")
{
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 20), sala.song("b.wav", 0.2f, 7)}, 2);
    sala.hold = true;
    sala.room->add({sala.song("late.wav", 0.35f, 7)});
    REQUIRE_FALSE(sala.room->move(sala.id("late"), std::nullopt));
    sala.play();
    const auto startOf = [&](const std::string &name) -> std::optional<double> {
        const auto tracks = sala.bus.snapshot().tracks;
        const auto track = std::ranges::find(tracks, name, &Track::name);
        return track == tracks.end() ? std::nullopt : std::optional(track->clips.front().startBeat);
    };
    const auto before = startOf("b");

    Request request{sala};
    REQUIRE_FALSE(request.remove("b"));
    // The track stays in the draft, or the clip that the app moves would be in dispute.
    const auto commands = request.draft().commands();
    REQUIRE(commands.size() == 1);
    REQUIRE(std::holds_alternative<RemoveFromQueueCommand>(commands.front()));
    // Now it enters the mix before "b".
    sala.hold = false;
    REQUIRE(sala.waitUntil([&] { return sala.allReady(); }));
    const auto moved = startOf("b");
    REQUIRE(moved > before);

    const auto answer = request.apply();
    REQUIRE(answer.outcome == Outcome::Applied);
    REQUIRE(sala.next() == Names{"late"});
    REQUIRE_FALSE(startOf("b"));
    sala.hearOnly(0.5f, 0.5);
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.next() == Names{"late", "b"});
    REQUIRE(startOf("b") == moved);
    sala.hearOnly(0.5f, 0.5);
}

TEST_CASE("A song that the AI takes out further on leaves no hole in the mix", "[room][request]")
{
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 10), sala.song("b.wav", 0.2f, 10), sala.song("c.wav", 0.35f, 10),
              sala.song("d.wav", 0.25f, 10)},
             4);
    sala.play();
    Request request{sala};
    REQUIRE_FALSE(request.remove("c"));
    REQUIRE(request.apply().outcome == Outcome::Applied);
    // Before the app gets a turn to fix anything.
    const auto songs = room::readTimeline(sala.bus.snapshot()).songs;
    REQUIRE(songs.size() == 3);
    REQUIRE(songs.back().name == "d");
    REQUIRE(songs.back().start == songs[1].end - crossfade);
    sala.seek(15);
    sala.hearChange(0.2f, 0.25f, 4);
}

TEST_CASE("The place that the AI chose stays, also for a song that once was not read in time", "[room][request]")
{
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 6), sala.song("next.wav", 0.35f, 20)}, 2);
    REQUIRE(sala.waitUntil([&] { return sala.nothingRuns(); }));
    sala.hold = true;
    sala.room->add({sala.song("late.wav", 0.2f, 5)});
    REQUIRE_FALSE(sala.room->move(sala.id("late"), std::nullopt));
    sala.play();
    sala.hearChange(0.5f, 0.35f, 7);
    REQUIRE(sala.kept() == Names{"a.wav", "next.wav", "late.wav*"});
    sala.hold = false;
    REQUIRE(sala.waitUntil([&] { return sala.allReady(); }));
    // Back in the first song, "late" has time again.
    REQUIRE_FALSE(sala.room->pause());
    REQUIRE_FALSE(sala.playback->seek(rate));
    sala.turn();

    Request request{sala};
    REQUIRE_FALSE(request.move("late"));
    REQUIRE(request.apply().outcome == Outcome::Applied);
    REQUIRE(sala.next() == Names{"late", "next"});
    // An undo looks again at which songs passed ahead.
    sala.room->add({sala.song("c.wav", 0.25f, 5)});
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.next() == Names{"late", "next"});
}

TEST_CASE("In a project that was opened again, a song that the AI puts once more is as loud as before",
          "[room][request]")
{
    Sala sala;
    sala.gainDb = -6;
    sala.add({sala.song("a.wav", 0.5f, 7)}, 1);
    // Another one, which did not read any file.
    sala.room = std::make_unique<room::Room>(sala.bus, *sala.jobs, *sala.playback, *sala.analyses, [] {});
    Request request{sala};
    REQUIRE_FALSE(request.put("a"));
    REQUIRE(request.apply().outcome == Outcome::Applied);
    REQUIRE(sala.next() == Names{"a"});
    const auto tracks = sala.bus.snapshot().tracks;
    REQUIRE(tracks.size() == 2);
    for (const auto &track : tracks)
        REQUIRE(track.mixer.volumeDb == -6);
}

TEST_CASE("The limit of the queue also holds for the AI", "[room][request]")
{
    Sala sala;
    const auto file = sala.song("a.wav", 0.5f, 7);
    sala.add({file}, 1);
    sala.hold = true;
    sala.room->add(std::vector(room::Room::maxQueued - 1, file));
    Request request{sala};
    REQUIRE_FALSE(request.put("a"));
    const auto full = request.put("a");
    REQUIRE(full);
    REQUIRE(full->message == "Por enquanto, a fila aceita até 100 músicas.");

    // The person took the last place.
    sala.room->add({file});
    const auto before = sala.bus.snapshot();
    const auto answer = request.apply();
    REQUIRE(answer.outcome == Outcome::Refused);
    REQUIRE(answer.error->message == "O pedido não entrou porque, por enquanto, a fila aceita até 100 músicas.");
    REQUIRE(sala.bus.snapshot() == before);
}

// From here on the requests are adjusted to what the Sala did meanwhile (ADR 0012, decisions 3 to 5).
DraftSession::Fit fitOf(Sala &sala)
{
    return [&sala](const std::vector<Command> &commands, const ProjectSnapshot &current) {
        return room::refit(commands, current, sala.room->held());
    };
}

// The commands of QueueEdits in one line, with the names of the songs.
std::string said(const std::vector<Command> &commands, const std::map<Id, std::string> &names)
{
    std::string line;
    for (const auto &command : commands)
    {
        line += line.empty() ? "" : ", ";
        if (const auto *move = std::get_if<MoveInQueueCommand>(&command))
            line += names.at(move->entryId) + " after " + (move->afterId ? names.at(*move->afterId) : "nothing");
        else if (const auto *removal = std::get_if<RemoveFromQueueCommand>(&command))
            line += "no " + names.at(removal->entryId);
        else
            line += commandName(command);
    }
    return line;
}

TEST_CASE("A request to the queue is adjusted to the songs that can no longer change", "[room][request]")
{
    const Id a = generateId(), b = generateId(), c = generateId(), d = generateId(), e = generateId();
    // Already left the queue, and only exists in the request.
    const Id gone = generateId(), added = generateId();
    const std::map<Id, std::string> names{{a, "a"}, {b, "b"},       {c, "c"},        {d, "d"},
                                          {e, "e"}, {gone, "gone"}, {added, "added"}};
    ProjectSnapshot current;
    for (const auto &id : {a, b, c, d, e})
        current.queue.push_back({id, names.at(id) + ".wav"});
    using Move = MoveInQueueCommand;
    using Remove = RemoveFromQueueCommand;
    struct Case
    {
        const char *what;
        // How many songs, from the first, are held.
        std::size_t held;
        std::vector<Command> asked;
        std::string left;
        std::vector<Id> started;
    };
    const std::vector<Case> cases{
        {"nothing played", 0, {Move{d, std::nullopt}, Remove{b}}, "d after nothing, no b", {}},
        {"the song before it still plays", 1, {Move{d, a}}, "d after a", {}},
        {"the next song started", 2, {Move{d, a}}, "d after b", {}},
        {"it was asked before Play", 2, {Move{d, std::nullopt}}, "d after b", {}},
        {"another song is about to start", 3, {Move{d, a}, Move{e, b}}, "d after c, e after d", {}},
        {"the later place was asked first", 2, {Move{e, b}, Move{d, a}}, "e after b, d after b", {}},
        {"both were asked after the same song", 2, {Move{d, a}, Move{e, a}}, "d after b, e after b", {}},
        {"another one follows the first",
         2,
         {Move{d, a}, Move{c, d}, Move{e, b}},
         "d after b, c after d, e after c",
         {}},
        {"it took the first one back out", 2, {Move{d, a}, Remove{d}, Move{e, b}}, "d after b, no d, e after b", {}},
        {"the place is further on", 2, {Move{e, c}}, "e after c", {}},
        {"both took out the same song", 1, {Remove{gone}, Move{d, a}}, "d after a", {}},
        {"it moved the song that left, and then took it out", 1, {Move{gone, a}, Remove{gone}}, "", {}},
        {"no other song goes after the one that left",
         2,
         {Move{gone, std::nullopt}, Move{d, a}, Remove{gone}},
         "d after b",
         {}},
        // These have to conflict, so they stay.
        {"it moved a song that left", 1, {Move{gone, a}}, "gone after a", {}},
        {"it used a song that left", 1, {Move{d, gone}}, "d after gone", {}},
        {"it used a song that left, and then took it out",
         1,
         {Move{gone, a}, Move{d, gone}, Remove{gone}},
         "d after gone",
         {}},
        // Without the last command, the song would stay in the queue.
        {"it took back its own song",
         1,
         {AddToQueueCommand{added, "added.wav"}, Remove{added}},
         "add_to_queue, no added",
         {}},
        {"it moved its own song and took it back",
         1,
         {AddToQueueCommand{added, "added.wav"}, Move{added, a}, Remove{added}},
         "add_to_queue, added after a, no added",
         {}},
        {"it takes out a song that started", 2, {Remove{b}, Move{d, a}, Remove{c}}, "d after b, no c", {b}},
        {"all its songs started", 2, {Move{b, c}, Remove{a}, Remove{b}}, "", {a, b}},
    };
    for (const auto &[what, count, asked, left, started] : cases)
    {
        INFO(what);
        room::Held held;
        for (std::size_t i = 0; i < count; ++i)
            held.songs.push_back({current.queue[i].id, room::kAlreadyPlayed});
        // The last one is only about to start.
        held.started = count == 3 ? 2 : count;
        const auto fit = room::refit(asked, current, held);
        CHECK(said(fit.commands, names) == left);
        CHECK(fit.started == started);
        std::vector<Id> kept;
        for (const auto &song : held.songs)
            kept.push_back(song.id);
        CHECK(fit.held == kept);
    }
}

TEST_CASE("The AI moves or takes out a song whose file is read meanwhile", "[room][request]")
{
    const bool removes = GENERATE(false, true);
    INFO((removes ? "takes out" : "moves"));
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 20), sala.song("b.wav", 0.2f, 7)}, 2);
    sala.hold = true;
    sala.room->add({sala.song("late.wav", 0.35f, 7)});
    sala.play();
    Request request{sala, fitOf(sala)};
    REQUIRE_FALSE((removes ? request.remove("late") : request.move("late")));
    sala.hold = false;
    REQUIRE(sala.waitUntil([&] { return sala.allReady(); }));

    REQUIRE(request.apply().outcome == Outcome::Applied);
    // It is still read, so it can play.
    REQUIRE(sala.allReady());
    REQUIRE(sala.kept() == (removes ? Names{"a.wav", "b.wav"} : Names{"a.wav", "late.wav*", "b.wav"}));
    sala.hearOnly(0.5f, 0.5);
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.kept() == Names{"a.wav", "b.wav", "late.wav"});
    REQUIRE(sala.allReady());
    sala.hearOnly(0.5f, 0.5);
}

TEST_CASE("A song passes one that was not read during a request, and the request still enters", "[room][unread]")
{
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 6), sala.song("next.wav", 0.35f, 20), sala.song("d.wav", 0.25f, 7)}, 3);
    sala.hold = true;
    sala.room->add({sala.song("late.wav", 0.2f, 5)});
    REQUIRE_FALSE(sala.room->move(sala.id("late"), std::nullopt));
    sala.play();
    Request request{sala, fitOf(sala)};
    REQUIRE_FALSE(request.move("d", request.song("late")));
    sala.hearChange(0.5f, 0.35f, 7);
    REQUIRE(sala.kept() == Names{"a.wav", "next.wav", "late.wav*", "d.wav"});

    REQUIRE(request.apply().outcome == Outcome::Applied);
    REQUIRE(sala.kept() == Names{"a.wav", "next.wav", "late.wav*", "d.wav*"});
    REQUIRE(sala.now() == "next");
    sala.hearOnly(0.35f, 0.5);
}

TEST_CASE("A song asked to be the next one is the next one of when the request enters", "[room][soon]")
{
    // The change from "a" to "b" goes from 7 s to 10 s: about to start, and already alone.
    const auto seconds = GENERATE(5.5, 10.5);
    CAPTURE(seconds);
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 10), sala.song("b.wav", 0.2f, 12), sala.song("c.wav", 0.35f, 8),
              sala.song("d.wav", 0.25f, 8)},
             4);
    sala.play();
    sala.hearOnly(0.5f, 1);
    Request request{sala, fitOf(sala)};
    REQUIRE_FALSE(request.move("d"));
    sala.seek(seconds);

    REQUIRE(request.apply().outcome == Outcome::Applied);
    REQUIRE(sala.kept() == Names{"a.wav", "b.wav", "d.wav*", "c.wav"});
    if (seconds > 10)
        sala.hearOnly(0.2f, 1);
    else
        sala.hearChange(0.5f, 0.2f, 6);
    REQUIRE(sala.now() == "b");
}

TEST_CASE("Songs asked after two songs that already started keep the order that the AI gave them", "[room][soon]")
{
    const bool adds = GENERATE(false, true);
    INFO((adds ? "new in the queue" : "already in the queue"));
    Sala sala;
    std::vector<std::string> files{sala.song("a.wav", 0.5f, 10), sala.song("b.wav", 0.2f, 12),
                                   sala.song("c.wav", 0.35f, 8)};
    if (!adds)
        for (const auto &file : {sala.song("x.wav", 0.25f, 8), sala.song("y.wav", 0.3f, 8)})
            files.push_back(file);
    sala.add(files, files.size());
    sala.play();
    Request request{sala, fitOf(sala)};
    const auto a = request.song("a"), b = request.song("b");
    if (adds)
    {
        // Once more, from the files that the project has.
        REQUIRE_FALSE(request.put("a", a));
        REQUIRE_FALSE(request.put("c", b));
    }
    else
    {
        REQUIRE_FALSE(request.move("x", a));
        REQUIRE_FALSE(request.move("y", b));
    }
    // "b" already plays alone.
    sala.seek(10.5);

    REQUIRE(request.apply().outcome == Outcome::Applied);
    REQUIRE(sala.kept() == (adds ? Names{"a.wav", "b.wav", "a.wav*", "c.wav*", "c.wav"}
                                 : Names{"a.wav", "b.wav", "x.wav*", "y.wav*", "c.wav"}));
    REQUIRE(sala.now() == "b");
    sala.hearOnly(0.2f, 0.5);
}

TEST_CASE("When the person moved the same song as the AI, it stays where the person put it", "[room][refusal]")
{
    const bool aiIsNext = GENERATE(false, true);
    INFO("the AI wants it " << (aiIsNext ? "before" : "after") << " the place that the person chose");
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 20), sala.song("b.wav", 0.2f, 7), sala.song("c.wav", 0.35f, 7),
              sala.song("d.wav", 0.25f, 7)},
             4);
    sala.play();
    Request request{sala, fitOf(sala)};
    const auto afterB = sala.id("b");
    REQUIRE_FALSE(request.move("d", aiIsNext ? std::nullopt : std::optional(afterB)));
    REQUIRE_FALSE(sala.room->move(sala.id("d"), aiIsNext ? std::optional(afterB) : std::nullopt));
    const auto before = sala.bus.snapshot();

    const auto answer = request.apply();
    REQUIRE(answer.outcome == Outcome::Conflict);
    REQUIRE_FALSE(answer.conflicts.empty());
    REQUIRE(answer.started.empty());
    REQUIRE(sala.bus.snapshot() == before);
    sala.hearOnly(0.5f, 0.5);
}

TEST_CASE("A file that does not open leaves the queue during a request that names it", "[room][refusal]")
{
    Sala sala;
    const auto broken = sala.folder.getChildFile("broken.wav");
    REQUIRE(broken.replaceWithText("not audio"));
    sala.add({sala.song("a.wav", 0.5f, 20), sala.song("b.wav", 0.2f, 7), sala.song("c.wav", 0.35f, 7)}, 3);
    sala.hold = true;
    sala.room->add({broken.getFullPathName().toStdString()});
    sala.play();
    Request request{sala, fitOf(sala)};
    const auto id = request.song("broken");
    const auto fails = [&] {
        sala.hold = false;
        REQUIRE(sala.waitUntil([&] { return sala.next() == Names{"b", "c"}; }));
    };
    SECTION("the AI only took it out too")
    {
        REQUIRE_FALSE(request.remove("broken"));
        fails();
        const auto revision = sala.bus.revision();
        REQUIRE(request.apply().outcome == Outcome::NothingChanged);
        REQUIRE(sala.bus.revision() == revision);
    }
    SECTION("the AI took it out and did something else")
    {
        REQUIRE_FALSE(request.remove("broken"));
        REQUIRE_FALSE(request.move("c"));
        fails();
        REQUIRE(request.apply().outcome == Outcome::Applied);
        REQUIRE(sala.next() == Names{"c", "b"});
    }
    SECTION("the AI moved it and then took it out")
    {
        REQUIRE_FALSE(request.move("broken"));
        REQUIRE_FALSE(request.remove("broken"));
        REQUIRE(request.draft().commands().size() == 2);
        fails();
        const auto revision = sala.bus.revision();
        REQUIRE(request.apply().outcome == Outcome::NothingChanged);
        REQUIRE(sala.bus.revision() == revision);
    }
    SECTION("the AI moved it, did something else and then took it out")
    {
        REQUIRE_FALSE(request.move("broken"));
        REQUIRE_FALSE(request.move("c"));
        REQUIRE_FALSE(request.remove("broken"));
        REQUIRE(request.draft().commands().size() == 3);
        fails();
        REQUIRE(request.apply().outcome == Outcome::Applied);
        REQUIRE(sala.next() == Names{"c", "b"});
    }
    SECTION("the AI put another one after it and then took it out")
    {
        REQUIRE_FALSE(request.move("broken"));
        REQUIRE_FALSE(request.move("c", id));
        REQUIRE_FALSE(request.remove("broken"));
        REQUIRE(request.draft().commands().size() == 3);
        fails();
        const auto before = sala.bus.snapshot();
        const auto answer = request.apply();
        REQUIRE(answer.outcome == Outcome::Conflict);
        REQUIRE(answer.conflicts.size() == 1);
        REQUIRE(answer.conflicts.front().id == id);
        REQUIRE(sala.bus.snapshot() == before);
    }
    SECTION("the AI needs it")
    {
        const bool moves = GENERATE(false, true);
        INFO((moves ? "moved it" : "put another one after it"));
        REQUIRE_FALSE((moves ? request.move("broken") : request.move("b", id)));
        fails();
        const auto before = sala.bus.snapshot();
        const auto answer = request.apply();
        REQUIRE(answer.outcome == Outcome::Conflict);
        REQUIRE(answer.conflicts.size() == 1);
        // What is in the way is the file that left, not the song that the AI wanted after it.
        REQUIRE(answer.conflicts.front().id == id);
        REQUIRE(sala.bus.snapshot() == before);
    }
}

TEST_CASE("A transition chosen for a file that does not open leaves with it, and is no conflict", "[room][refusal]")
{
    Sala sala;
    const auto broken = sala.folder.getChildFile("broken.wav");
    REQUIRE(broken.replaceWithText("not audio"));
    sala.add({sala.song("a.wav", 0.5f, 20), sala.song("b.wav", 0.2f, 7), sala.song("c.wav", 0.35f, 7)}, 3);
    sala.hold = true;
    sala.room->add({broken.getFullPathName().toStdString()});
    REQUIRE_FALSE(sala.room->move(sala.id("broken"), std::nullopt));
    REQUIRE(sala.bus
                .execute(SetChosenTransitionCommand{sala.id("b"),
                                                    ChosenTransition{TransitionType::Fade, 4, sala.id("broken")}})
                .ok);
    sala.play();
    Request request{sala, fitOf(sala)};
    REQUIRE_FALSE(request.remove("broken"));
    REQUIRE_FALSE(request.move("b", request.song("c")));
    sala.hold = false;
    REQUIRE(sala.waitUntil([&] { return sala.next() == Names{"b", "c"}; }));
    REQUIRE_FALSE(sala.bus.snapshot().queue.at(1).chosenTransition);

    const auto answer = request.apply();
    CHECK(answer.conflicts.empty());
    REQUIRE(answer.outcome == Outcome::Applied);
    REQUIRE(sala.next() == Names{"c", "b"});
}

TEST_CASE("When one song of a request already started, the person may still have the rest", "[room][refusal]")
{
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 10), sala.song("b.wav", 0.2f, 12), sala.song("c.wav", 0.35f, 8),
              sala.song("d.wav", 0.25f, 8), sala.song("e.wav", 0.3f, 8)},
             5);
    const auto b = sala.id("b");
    sala.play();
    sala.hearOnly(0.5f, 1);
    Request request{sala, fitOf(sala)};
    REQUIRE_FALSE(request.remove("b"));
    REQUIRE_FALSE(request.move("d"));
    REQUIRE_FALSE(request.remove("c"));
    sala.seek(10.5);

    const auto before = sala.bus.snapshot();
    const auto answer = request.apply();
    REQUIRE(answer.outcome == Outcome::Conflict);
    REQUIRE(answer.started == std::vector{b});
    REQUIRE(answer.conflicts.empty());
    REQUIRE(sala.bus.snapshot() == before);
    REQUIRE(request.drafts.discard(request.id));
    sala.hearOnly(0.2f, 0.5);
    REQUIRE(sala.bus.snapshot().queue == before.queue);

    // The person asked for the rest.
    Request rest{sala, fitOf(sala)};
    REQUIRE(rest.draft().executeGroup("The rest", answer.rest).ok);
    REQUIRE(rest.apply().outcome == Outcome::Applied);
    REQUIRE(sala.kept() == Names{"a.wav", "b.wav", "d.wav*", "e.wav"});
    sala.hearOnly(0.2f, 0.5);
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.bus.snapshot().queue == before.queue);
}

// From here on the app chooses the order (F1-19, RF-31). mix/QueueOrderTests.cpp says why each order is the best one.
const std::string exampleArrival = "A B C D E F G H I J", exampleOrder = "B D G I J F A C H E";
std::vector<std::string> exampleSongs(Sala &sala)
{
    return {sala.music("A", 124, "8A", -12), sala.music("B", 92, "5A", -17), sala.music("C", 126, "9A", -10),
            sala.music("D", 95, "4A", -15),  sala.music("E", 148, "3B", -9), sala.music("F", 122, "8B", -13),
            sala.music("G", 90, "12B", -16), sala.music("H", 128, "2A", -9), sala.music("I", 0, "8A", -20),
            sala.music("J", 62, "7A", -14)};
}
// Long enough for the change after it to be far away.
constexpr int longSong = 128;

TEST_CASE("The queue of the project becomes the question that mix/ answers", "[room][arrange]")
{
    const auto entry = [](const std::string &id, bool fixed = false) {
        return QueueEntry{id, id + ".mp3", fixed, "media of " + id, {}};
    };
    auto unread = entry("unread");
    unread.mediaId.reset();
    const std::vector queue{entry("heard", true), entry("playing"), entry("a"),
                            entry("moved", true), unread,           entry("b")};
    const auto traitsOf = [](const Id &mediaId) -> std::optional<mix::SongTraits> {
        if (mediaId == "media of b")
            return {};
        return mix::SongTraits{mediaId, 120, {}, -12};
    };

    const auto during = room::queueToOrder(queue, 2, 4, 118, traitsOf);
    REQUIRE(during.playing);
    REQUIRE(during.playing->traits);
    CHECK(during.playing->traits->audioSha256 == "media of playing");
    CHECK(during.playing->groupBpm == 118);
    REQUIRE(during.songs.size() == 4);
    CHECK(during.seen == 2);
    const std::vector<std::tuple<std::string, bool, bool>> expected{
        {"a", true, false}, {"moved", true, true}, {"unread", false, false}, {"b", false, false}};
    for (std::size_t i = 0; i < expected.size(); ++i)
    {
        const auto &song = during.songs[i];
        CHECK(std::tuple(song.id, song.traits.has_value(), song.pinned) == expected[i]);
    }

    // Before Play every song may change, also the first one.
    const auto before = room::queueToOrder(queue, 0, 0, {}, traitsOf);
    CHECK_FALSE(before.playing);
    CHECK(before.songs.size() == 6);
    CHECK(before.seen == 0);
    // Nobody saw more songs in order than the ones that can no longer change.
    CHECK(room::queueToOrder(queue, 3, 1, {}, traitsOf).seen == 0);
}

TEST_CASE("While shuffle is on, the app does not choose the order of the songs that arrive", "[room][arrange]")
{
    Sala sala(false, true);
    // As a command of the AI does it, without the Sala.
    REQUIRE(sala.bus.execute(SetQueueShuffleCommand{true}).ok);
    sala.add(exampleSongs(sala), 10);
    const auto drawn = sala.order();
    CHECK(drawn != exampleArrival);
    CHECK(drawn != exampleOrder);
    CHECK(sala.settled() == drawn);
    CHECK(sala.calculations.empty());
    CHECK_FALSE(sala.room->state().automaticOrder);
}

TEST_CASE("With shuffle on, a file that does not open leaves nothing behind in the queue nor in the undo",
          "[room][shuffledBroken]")
{
    Sala sala(false, true);
    sala.add({sala.music("a", 120, "8A", -12, longSong)}, 1);
    sala.play();
    sala.add(
        {sala.music("b", 121), sala.music("c", 122), sala.music("d", 123), sala.music("e", 124), sala.music("f", 125)},
        6);
    // The free songs around it change places with it when a new one comes in.
    REQUIRE_FALSE(sala.room->move(sala.bus.snapshot().queue[1].id, sala.bus.snapshot().queue[4].id));
    const auto before = sala.settled();
    REQUIRE_FALSE(sala.room->setShuffle(true));
    const auto drawn = sala.settled();
    REQUIRE(drawn != before);

    const auto broken = sala.folder.getChildFile("broken.mp3");
    REQUIRE(broken.replaceWithText("not audio"));
    // Several, because a place at the end would prove nothing.
    for (std::size_t i = 1; i <= 4; ++i)
    {
        sala.room->add({broken.getFullPathName().toStdString()});
        REQUIRE(sala.waitUntil([&] { return sala.room->state().notices.size() == i; }));
        CHECK(sala.settled() == drawn);
    }
    CHECK(sala.room->state().notices.front().text.starts_with(
        "Retiramos broken.mp3 da fila porque o arquivo não abriu."));

    // The first undo is already the one of the shuffle.
    REQUIRE(sala.undo().ok);
    CHECK(sala.settled() == before);
    CHECK_FALSE(sala.bus.snapshot().queueShuffle);
}

TEST_CASE("Undoing a song that came right after a file that did not open brings back the drawn order at once",
          "[room][shuffledBroken]")
{
    Sala sala(false, true);
    sala.add({sala.music("a", 120, "8A", -12, longSong)}, 1);
    sala.play();
    sala.add(
        {sala.music("b", 121), sala.music("c", 122), sala.music("d", 123), sala.music("e", 124), sala.music("f", 125)},
        6);
    REQUIRE_FALSE(sala.room->move(sala.bus.snapshot().queue[1].id, sala.bus.snapshot().queue[4].id));
    sala.settle();
    REQUIRE_FALSE(sala.room->setShuffle(true));
    const auto drawn = sala.settled();
    const auto broken = sala.folder.getChildFile("broken.mp3");
    REQUIRE(broken.replaceWithText("not audio"));
    const auto good = sala.music("good", 122);
    // Several, because the file only pushes the others when its place is before the fixed song.
    for (std::size_t i = 1; i <= 4; ++i)
    {
        INFO("time " << i);
        // The good one goes to its place while the other is still in the queue.
        sala.hold = true;
        sala.room->add({broken.getFullPathName().toStdString(), good});
        REQUIRE(sala.bus.snapshot().queue.size() == 8);
        sala.hold = false;
        REQUIRE(sala.waitUntil([&] {
            return sala.room->state().notices.size() == i && sala.bus.snapshot().queue.size() == 7 && sala.allReady();
        }));
        sala.settle();
        REQUIRE(sala.undo().ok);
        CHECK(sala.order() == drawn);
        CHECK(sala.settled() == drawn);
    }
}

TEST_CASE("Shuffle on and off never touches a sample of the song that plays, and the drawn song enters on the beat",
          "[room][shuffledSound]")
{
    Sala sala(false, true);
    // High enough for the EQ of the change to leave them alone.
    constexpr double turn = juce::MathConstants<double>::twoPi * 3000 / rate;
    const auto whole = 0.25f / std::sqrt(2.f), peak = juce::Decibels::decibelsToGain(-12.f);
    const auto tone = [&](const std::string &name, double bpm, int beats, double pitch) {
        return sala.tone(name + ".wav", -12, sala.know(name + ".wav", bpm, beats), pitch);
    };
    sala.add({tone("a", 120, longSong, 3000)}, 1);
    sala.play();
    sala.seek(5);
    sala.add({tone("b", 121, 48, 4000), tone("c", 122, 48, 4500), tone("d", 123, 48, 5000), tone("e", 124, 48, 5500)},
             5);
    const auto before = sala.settled();

    const auto from = sala.playback->status().sample;
    std::vector<float> heard;
    const auto listen = [&](double length) {
        const auto more = record(sala, length);
        heard.insert(heard.end(), more.begin(), more.end());
    };
    listen(0.5);
    REQUIRE_FALSE(sala.room->setShuffle(true));
    const auto drawn = sala.order();
    CHECK(drawn != before);
    listen(1);
    REQUIRE(sala.undo().ok);
    CHECK(sala.order() == before);
    listen(1);
    REQUIRE(sala.redo().ok);
    CHECK(sala.order() == drawn);
    // The engine finishes the edit after the call.
    listen(2);
    REQUIRE(sala.untilChange() > 30);
    for (std::size_t i = 0; i < heard.size(); ++i)
        if (const auto wanted = peak * float(std::sin(turn * double(from + std::int64_t(i))));
            std::abs(heard[i] - wanted) > 0.001f)
            FAIL("Sample " << i << " is " << heard[i] << " and not " << wanted);

    // The mix follows the drawn order, and the change into the first of them is a whole one.
    const auto songs = placed(sala);
    std::string mixed;
    for (const auto &song : songs)
        mixed += (mixed.empty() ? "" : " ") + song.name;
    REQUIRE(mixed == drawn);
    REQUIRE(songs[0].transition.value().type == TransitionType::BassSwap);
    REQUIRE(worstBeat(sala, songs[0], songs[1]) < sameBeat);
    REQUIRE(sala.waitUntil([&] { return sala.stretched(songs[1].clip.mediaId, songs[1].clip.speed); }));
    sala.seek(seconds(songs[1].start) - 3);
    float quietest = 1;
    while (sala.position() < seconds(songs[0].end) + 0.5)
        quietest = std::min(quietest, sala.hear().getRMSLevel(0, 0, block));
    CHECK(quietest > whole / 2);
    CHECK(sala.now() == songs[1].name);
    CHECK(sala.order() == drawn);
}

TEST_CASE("Before Play the songs get their order once, when the last analysis ends", "[room][arrange]")
{
    const bool slowly = GENERATE(false, true);
    INFO((slowly ? "one analysis at a time" : "each analysis right after its file"));
    Sala sala(false, true);
    const auto files = exampleSongs(sala);
    if (slowly)
        for (const auto *name : {"B", "C", "D", "E", "F", "G", "H", "I", "J"})
            sala.pending.insert(std::string(name) + ".wav");
    CHECK(sala.room->state().automaticOrder);
    sala.add(files, 10);
    if (slowly)
        for (const auto *name : {"D", "B", "J", "C", "I", "E", "H", "F", "G"})
        {
            REQUIRE(sala.settled() == exampleArrival);
            sala.learn(name);
        }
    REQUIRE(sala.settled() == exampleOrder);
    REQUIRE(sala.orders == Names{exampleArrival, exampleOrder});
    REQUIRE(sala.now() == "B");
    REQUIRE(sala.allReady());

    // The order is not a step of the person, so undo takes out the last song that came in.
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.settled() == "B D G I F A C H E");
}

TEST_CASE("The order is chosen outside the message thread, and dropped if the queue changed meanwhile",
          "[room][arrange]")
{
    Sala sala(false, true);
    sala.holdOrder = true;
    sala.add(exampleSongs(sala), 10);
    REQUIRE(sala.settled() == exampleArrival);
    REQUIRE(sala.calculations.size() == 1);
    REQUIRE_FALSE(sala.room->move(sala.id("E"), std::nullopt));
    const std::string moved = "A E* B C D F G H I J";
    REQUIRE(sala.settled() == moved);
    sala.holdOrder = false;
    const auto order = sala.settled();
    // The songs that arrived still get their order, now around the one that the person moved.
    REQUIRE(order != moved);
    REQUIRE(order.substr(1, 4) == " E* ");
    REQUIRE(sala.orders == Names{exampleArrival, moved, order});

    // It may end after the Sala.
    sala.holdOrder = true;
    sala.room->add({sala.music("new", 125, "8A", -11)});
    REQUIRE(sala.waitUntil([&] { return !sala.calculations.empty(); }));
    sala.room.reset();
    for (const auto &work : std::exchange(sala.calculations, {}))
        std::thread(work).join();
}

TEST_CASE("While a request to the AI holds the order, no analysis changes it, and after it the songs get it once",
          "[room][arrangeHold]")
{
    // The order was already being chosen when the request came, or the last analysis ends during it.
    const bool alreadyAsked = GENERATE(false, true);
    INFO((alreadyAsked ? "already asked" : "learned meanwhile"));
    Sala sala(false, true);
    const auto files = exampleSongs(sala);
    if (alreadyAsked)
        sala.holdOrder = true;
    else
        sala.pending.insert("J.wav");
    sala.add(files, 10);
    REQUIRE(sala.settled() == exampleArrival);
    REQUIRE(sala.calculations.size() == (alreadyAsked ? 1 : 0));
    {
        const auto hold = sala.room->holdOrder();
        sala.settle();
        if (alreadyAsked)
            sala.holdOrder = false;
        else
            sala.learn("J");
        REQUIRE(sala.settled() == exampleArrival);
    }
    REQUIRE(sala.settled() == exampleOrder);
    REQUIRE(sala.orders == Names{exampleArrival, exampleOrder});
}

TEST_CASE("The order waits for the last one that holds it", "[room][arrangeHold]")
{
    Sala sala(false, true);
    const auto files = exampleSongs(sala);
    sala.pending.insert("J.wav");
    sala.add(files, 10);
    std::optional first = sala.room->holdOrder(), second = sala.room->holdOrder();
    sala.learn("J");
    REQUIRE(sala.settled() == exampleArrival);
    const bool firstGoesFirst = GENERATE(true, false);
    (firstGoesFirst ? first : second).reset();
    REQUIRE(sala.settled() == exampleArrival);
    // Handing it over is not letting go.
    auto &left = firstGoesFirst ? second : first;
    std::optional moved = std::move(*left);
    left.reset();
    REQUIRE(sala.settled() == exampleArrival);
    moved.reset();
    REQUIRE(sala.settled() == exampleOrder);
    REQUIRE(sala.orders == Names{exampleArrival, exampleOrder});

    // It may outlive the Sala.
    const auto last = sala.room->holdOrder();
    sala.room.reset();
}

TEST_CASE("The person moves songs while the order is held, and they stay there after it", "[room][arrangeHold]")
{
    Sala sala(false, true);
    const auto files = exampleSongs(sala);
    sala.pending.insert("J.wav");
    sala.add(files, 10);
    std::optional hold = sala.room->holdOrder();
    REQUIRE_FALSE(sala.room->move(sala.id("E"), std::nullopt));
    const std::string moved = "A E* B C D F G H I J";
    REQUIRE(sala.order() == moved);
    sala.learn("J");
    REQUIRE(sala.settled() == moved);
    hold.reset();
    const auto order = sala.settled();
    REQUIRE(order != moved);
    REQUIRE(order.substr(1, 4) == " E* ");
    REQUIRE(sala.orders == Names{exampleArrival, moved, order});
}

TEST_CASE("An order that was being chosen before the hold never comes after it, not even during a drag",
          "[room][arrangeHold]")
{
    Sala sala(false, true);
    sala.add({sala.music("a", 120, "8A", -12, longSong)}, 1);
    sala.play();
    sala.pending.insert("late.wav");
    sala.add({sala.music("far", 90), sala.music("near", 122), sala.music("late", 121)}, 4);
    sala.seek(sala.position() + sala.untilChange() - 33);
    // Near the change, the order is asked for without the analysis that is missing.
    sala.holdOrder = true;
    for (int i = 0; i < 4 * rate / block && sala.calculations.empty(); ++i)
        sala.hear();
    REQUIRE(sala.calculations.size() == 1);
    REQUIRE(sala.untilChange() > 28);
    REQUIRE(sala.bus.beginTransaction("Arrastar").ok);
    {
        const auto hold = sala.room->holdOrder();
        sala.learn("late");
        sala.settle();
    }
    sala.holdOrder = false;
    sala.settle();
    REQUIRE(sala.bus.commitTransaction().ok);
    REQUIRE(sala.settled() == "a near late far");
    REQUIRE(sala.orders == Names{"a", "a far near late", "a near late far"});
}

TEST_CASE("While the order is held, a song that is ready still passes one that was not read", "[room][arrangeHold]")
{
    Sala sala(false, true);
    sala.add({sala.music("a", 120, "8A", -12, 16), sala.music("next", 120)}, 2);
    REQUIRE(sala.settled() == "a next");
    const auto hold = sala.room->holdOrder();
    sala.hold = true;
    sala.room->add({sala.music("late", 120)});
    REQUIRE_FALSE(sala.room->move(sala.id("late"), std::nullopt));
    REQUIRE(sala.settled() == "a late* next");
    sala.play();
    for (int i = 0; i < 12 * rate / block && sala.now() != "next"; ++i)
        sala.hear();
    REQUIRE(sala.now() == "next");
    REQUIRE(sala.order() == "a next late*");
}

TEST_CASE("A song that the person moved keeps how many songs come before it", "[room][arrangeEdit]")
{
    Sala sala(false, true);
    sala.add({sala.music("a", 100, "8A", -12, longSong)}, 1);
    sala.play();
    sala.add({sala.music("b", 126), sala.music("c", 100), sala.music("d", 126), sala.music("pin", 90)}, 5);
    REQUIRE(sala.settled() == "a c pin b d");
    REQUIRE_FALSE(sala.room->move(sala.id("pin"), sala.id("d")));
    REQUIRE(sala.settled() == "a c b d pin*");

    // Songs that arrive, and the order after it, do not change its place.
    sala.add({sala.music("e", 100), sala.music("f", 101)}, 7);
    REQUIRE(sala.settled() == "a c e f pin* b d");
    // One less when a song before it leaves, and one more when the person puts another before it.
    REQUIRE_FALSE(sala.room->remove(sala.id("c")));
    REQUIRE(sala.settled() == "a e f pin* b d");
    REQUIRE_FALSE(sala.room->move(sala.id("d"), std::nullopt));
    REQUIRE(sala.settled() == "a d* e f pin* b");
    sala.add({sala.music("g", 126)}, 7);
    // The new one brings "b" to the songs of the same speed, and both that were moved stay where they are.
    REQUIRE(sala.settled() == "a d* b g pin* e f");
}

TEST_CASE("The order changes without touching a sample of the song that plays, and the next one enters on the beat",
          "[room][arrangeSound]")
{
    Sala sala(false, true);
    // High enough for the EQ of the change to leave them alone.
    constexpr double turn = juce::MathConstants<double>::twoPi * 3000 / rate;
    const auto whole = 0.25f / std::sqrt(2.f), peak = juce::Decibels::decibelsToGain(-12.f);
    sala.add({sala.tone("a.wav", -12, sala.know("a.wav", 120, longSong), 3000)}, 1);
    sala.play();
    sala.seek(5);
    const std::vector files{sala.tone("far.wav", -12, sala.know("far.wav", 90, 48), 5000),
                            sala.tone("near.wav", -12, sala.know("near.wav", 124, 48), 4000)};
    const auto from = sala.playback->status().sample;
    sala.room->add(files);
    std::vector<float> heard;
    const auto listen = [&](double seconds) {
        const auto more = record(sala, seconds);
        heard.insert(heard.end(), more.begin(), more.end());
    };
    // The files are read and the order changes while the song plays, but a slow reading does not use up the song.
    for (int i = 0; i < 100 && sala.order() != "a near far"; ++i)
    {
        listen(0.1);
        REQUIRE(sala.waitForReading());
    }
    REQUIRE(sala.order() == "a near far");
    // The engine finishes the edit after the call.
    listen(2);
    REQUIRE(sala.untilChange() > 30);
    for (std::size_t i = 0; i < heard.size(); ++i)
        if (const auto wanted = peak * float(std::sin(turn * double(from + std::int64_t(i))));
            std::abs(heard[i] - wanted) > 0.001f)
            FAIL("Sample " << i << " is " << heard[i] << " and not " << wanted);

    const auto songs = placed(sala);
    REQUIRE(songs[1].name == "near");
    REQUIRE(songs[1].clip.speed != 1);
    REQUIRE(songs[0].transition.value().type == TransitionType::BassSwap);
    REQUIRE(worstBeat(sala, songs[0], songs[1]) < sameBeat);
    REQUIRE(sala.waitUntil([&] { return sala.stretched(songs[1].clip.mediaId, songs[1].clip.speed); }));
    sala.seek(seconds(songs[1].start) - 3);
    float quietest = 1;
    while (sala.position() < seconds(songs[0].end) + 0.5)
        quietest = std::min(quietest, sala.hear().getRMSLevel(0, 0, block));
    REQUIRE(quietest > whole / 2);
    REQUIRE(sala.now() == "near");
    REQUIRE(sala.order() == "a near far");
}

TEST_CASE("With less than 30 s until the change, only the songs after the next one change", "[room][arrange]")
{
    Sala sala(false, true);
    sala.add({sala.music("a", 120, "8A", -12, longSong), sala.music("b", 90)}, 2);
    REQUIRE(sala.settled() == "a b");
    sala.play();
    sala.seek(sala.position() + sala.untilChange() - 20);
    // With time, the one of the same speed as "a" would play right after it.
    sala.add({sala.music("same", 120), sala.music("near", 91)}, 4);
    REQUIRE(sala.untilChange() < 30);
    REQUIRE(sala.settled() == "a b near same");
    REQUIRE(sala.orders.size() == 3);
    // The person still can.
    REQUIRE_FALSE(sala.room->move(sala.id("same"), std::nullopt));
    REQUIRE(sala.settled() == "a same* b near");
}

TEST_CASE("30 s before the change the songs get the order that is known, although an analysis is missing",
          "[room][arrange]")
{
    Sala sala(false, true);
    sala.add({sala.music("a", 120, "8A", -12, longSong)}, 1);
    sala.play();
    sala.pending.insert("late.wav");
    sala.add({sala.music("far", 90), sala.music("near", 122), sala.music("late", 121)}, 4);
    sala.seek(sala.position() + sala.untilChange() - 33);
    REQUIRE(sala.settled() == "a far near late");
    // The change into another song may start a few seconds sooner or later, so the time is counted until this one.
    const auto change = sala.position() + sala.untilChange();
    while (sala.position() < change - 28)
        sala.hear();
    REQUIRE(sala.settled() == "a near far late");

    // The analysis comes in the end, and the next song stays.
    sala.learn("late");
    REQUIRE(sala.settled() == "a near late far");
    REQUIRE(sala.orders == Names{"a", "a far near late", "a near far late", "a near late far"});
}

TEST_CASE("A song that cannot be analyzed does not hold the order of the others", "[room][arrange]")
{
    enum class Lost
    {
        Last,
        First,
        Unreadable
    };
    const auto lost = GENERATE(Lost::Last, Lost::First, Lost::Unreadable);
    INFO("case " << int(lost));
    Sala sala(false, true);
    const auto loud = sala.music("loud", 120, "8A", -12), soft = sala.music("soft", 120, "8A", -18);
    if (lost == Lost::Unreadable)
    {
        const auto broken = sala.folder.getChildFile("lost.mp3");
        REQUIRE(broken.replaceWithText("not audio"));
        sala.room->add({loud, soft, broken.getFullPathName().toStdString()});
        REQUIRE(sala.waitUntil([&] { return !sala.room->state().notices.empty(); }));
        REQUIRE(sala.settled() == "soft loud");
        return;
    }
    sala.pending = {"lost.wav", "soft.wav"};
    sala.add({sala.music("lost", 120), loud, soft}, 3);
    const bool isLast = lost == Lost::Last;
    sala.learn(isLast ? "soft" : "lost", isLast);
    REQUIRE(sala.settled() == "lost loud soft");
    sala.learn(isLast ? "lost" : "soft", !isLast);
    REQUIRE(sala.settled() == "soft loud lost");
}

TEST_CASE("What the person does with a song does not move the others", "[room][arrangeEdit]")
{
    Sala sala(false, true);
    sala.add({sala.music("a", 120, "8A", -12, longSong)}, 1);
    sala.play();
    sala.add({sala.music("d", 90), sala.music("b", 121), sala.music("e", 91), sala.music("c", 122)}, 5);
    REQUIRE(sala.settled() == "a b c e d");

    // Here "e" would fit better right after "d", but nobody asked for that.
    REQUIRE_FALSE(sala.room->move(sala.id("d"), std::nullopt));
    REQUIRE(sala.settled() == "a d* b c e");
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.settled() == "a b c e d");
    REQUIRE(sala.redo().ok);
    REQUIRE(sala.settled() == "a d* b c e");
    REQUIRE_FALSE(sala.room->remove(sala.id("b")));
    REQUIRE(sala.settled() == "a d* c e");
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.settled() == "a d* b c e");
    REQUIRE(sala.redo().ok);
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.settled() == "a d* b c e");

    // Neither does changing songs, in any way.
    REQUIRE_FALSE(sala.room->next(SongChange::Cut));
    REQUIRE(sala.settled() == "a d* b c e");
    REQUIRE(sala.now() == "d");
    REQUIRE_FALSE(sala.room->playSong(sala.id("c"), SongChange::Cut));
    REQUIRE(sala.settled() == "a d* c* b e");
    REQUIRE_FALSE(sala.room->next(SongChange::Transition));
    REQUIRE(sala.settled() == "a d* c* b e");
}

TEST_CASE("Only a new song makes the app order the queue again after the person moved one", "[room][arrangeEdit]")
{
    Sala sala(false, true);
    sala.add({sala.music("a", 120, "8A", -12, longSong)}, 1);
    sala.play();
    sala.add({sala.music("d", 90), sala.music("b", 121), sala.music("e", 91), sala.music("c", 122)}, 5);
    REQUIRE(sala.settled() == "a b c e d");
    REQUIRE_FALSE(sala.room->move(sala.id("d"), std::nullopt));
    REQUIRE(sala.settled() == "a d* b c e");
    sala.add({sala.music("f", 123)}, 6);
    REQUIRE(sala.settled() == "a d* e b c f");
}

TEST_CASE("Opening a saved mix keeps its order and does not make it look changed", "[room][arrangeEdit]")
{
    const bool slowly = GENERATE(false, true);
    INFO((slowly ? "analyzed again" : "already analyzed"));
    Sala sala(false, true);
    sala.add({sala.music("d", 90), sala.music("b", 121), sala.music("e", 91), sala.music("c", 122)}, 4);
    REQUIRE(sala.settled() == "e d b c");
    // Around "c" the app would now put "b" right after it.
    REQUIRE_FALSE(sala.room->move(sala.id("c"), std::nullopt));
    REQUIRE(sala.settled() == "e c* d b");
    const auto saved = sala.bus.snapshot();
    const auto revision = sala.bus.revision();

    if (slowly)
        sala.pending = {"b.wav", "c.wav", "d.wav", "e.wav"};
    sala.openRoom(sala.known);
    sala.settle();
    if (slowly)
        for (const auto *name : {"c", "e", "b", "d"})
        {
            sala.learn(name);
            sala.settle();
        }
    REQUIRE(sala.bus.snapshot() == saved);
    REQUIRE(sala.bus.revision() == revision);
    CHECK(sala.room->state().automaticOrder);

    // Only the new songs find their places, after the ones that were saved (#320).
    sala.add({sala.music("f", 90), sala.music("g", 121)}, 6);
    REQUIRE(sala.settled() == "e c* d b g f");
}

// By hand and in Release, because the numbers depend on the machine: room_tests "[time]"
TEST_CASE("Adding 100 songs while 50 are in the mix never holds the window for long", "[.][time]")
{
    using Clock = std::chrono::steady_clock;
    Sala sala;
    std::vector files(49, sala.song("short.wav", 0.2f, 2));
    files.push_back(sala.song("long.wav", 0.5f, 60));
    sala.add(files, 50);
    REQUIRE(sala.waitUntil([&] { return sala.nothingRuns(); }));
    // All of them were heard but the last one, so the queue has room for 100.
    REQUIRE_FALSE(sala.playback->seek(55 * rate));
    sala.play();
    REQUIRE(sala.now() == "long");
    const auto held = [](auto &&action) {
        const auto from = Clock::now();
        action();
        return std::chrono::duration<double, std::milli>(Clock::now() - from).count();
    };

    const auto adding = held([&] { sala.room->add(std::vector(100, files.front())); });
    REQUIRE(sala.next().size() == 100);
    double receiving = 0, updating = 0;
    const auto deadline = Clock::now() + std::chrono::minutes(5);
    while (!sala.allReady() || !sala.nothingRuns())
    {
        REQUIRE(Clock::now() < deadline);
        juce::MessageManager::getInstance()->runDispatchLoopUntil(1);
        receiving = std::max(receiving, held([&] { sala.jobs->pump(); }));
        updating = std::max(updating, held([&] { sala.room->update(); }));
    }
    const auto undoing = held([&] { REQUIRE(sala.undo().ok); });
    REQUIRE(sala.next().size() == 99);
    WARN("Adding: " << adding << " ms. Longest while reading: " << receiving << " ms to receive a song and " << updating
                    << " ms to update. Undo: " << undoing << " ms.");
    CHECK(adding < 200);
    CHECK(receiving < 200);
    CHECK(updating < 200);
}

TEST_CASE("An undo that skips 50 files that did not open takes little time", "[.][time]")
{
    using Clock = std::chrono::steady_clock;
    Sala sala;
    sala.add(std::vector(50, sala.song("a.wav", 0.5f, 5)), 50);
    const auto broken = sala.folder.getChildFile("broken.mp3");
    REQUIRE(broken.replaceWithText("not audio"));
    sala.room->add(std::vector(50, broken.getFullPathName().toStdString()));
    REQUIRE(sala.waitUntil([&] { return sala.room->state().notices.size() == 50 && sala.nothingRuns(); }));
    sala.play();
    REQUIRE(sala.kept().size() == 50);
    const auto from = Clock::now();
    REQUIRE(sala.undo().ok);
    const auto undone = Clock::now();
    // Looks at the history again, for the reasons in the state.
    sala.room->update();
    const std::chrono::duration<double, std::milli> undoing = undone - from, updating = Clock::now() - undone;
    REQUIRE(sala.kept().size() == 49);
    WARN("Undo: " << undoing.count() << " ms. The update after it: " << updating.count() << " ms.");
}
} // namespace
