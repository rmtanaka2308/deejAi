// Acceptance tests for F1-27, part 1: the session plays the project through the contract. Then those for F1-17, part 2:
// the songs that play at another speed are prepared and heard by themselves. At last, those for saving (RF-01, #29),
// for closing without losing the mix (RNF-07, #214) and for changing projects (RF-01, #117), also with a mix on the
// beat (#70). The last ones separate songs (RF-21, #481) and make mashups of them (RF-40, #484), also between two songs
// in a row (#536).
#include "AnalysisCache.h"
#include "CommandBridge.h"
#include "CopySeparator.h"
#include "ImportJob.h"
#include "Json.h"
#include "Mashup.h"
#include "MasterLimiter.h"
#include "PathUtils.h"
#include "PlatformFile.h"
#include "PlaybackSession.h"
#include "ProcessAlive.h"
#include "ProjectAnalyses.h"
#include "ProjectCodec.h"
#include "ProjectSaver.h"
#include "ProjectStems.h"
#include "ProjectStretches.h"
#include "Room.h"
#include "SeparatorProgram.h"
#include "Sha256.h"
#include "TestDevice.h"
#include "TestMusic.h"
#include "Timeline.h"
#include "Transition.h"
#include <algorithm>
#include <atomic>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iterator>
#include <juce_audio_formats/juce_audio_formats.h>
#include <map>
#include <numbers>
#include <numeric>
#include <optional>
#include <set>
#include <thread>
#include <utility>

namespace
{
using namespace deejai;
using namespace deejai::wire;
namespace fs = std::filesystem;

constexpr int rate = 48000, block = 256;
// At the default 120 BPM one beat lasts half a second.
constexpr int beat = rate / 2;
// Song A is a constant 0.5 for 2 s and song B a constant 0.25 for 3 s. B enters at
// beat 2 and both fades last 2 beats, so the crossfade covers samples 48000 to 96000.
constexpr float levelA = 0.5f, levelB = 0.25f;
constexpr int lengthA = 2 * rate, lengthB = 3 * rate, startB = 2 * beat, fade = 2 * beat;

float expected(std::int64_t sample)
{
    float sum = 0;
    if (sample < lengthA)
        sum += levelA * (sample < startB ? 1.0f : 1.0f - float(sample - startB) / fade);
    if (sample >= startB && sample < startB + lengthB)
        sum += levelB * (sample < startB + fade ? float(sample - startB) / fade : 1.0f);
    return sum;
}

void pump(int ms)
{
    juce::MessageManager::getInstance()->runDispatchLoopUntil(ms);
}

template <class Pred> bool waitUntil(Pred &&pred, int timeoutMs = 10000)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (!pred())
    {
        if (std::chrono::steady_clock::now() >= deadline)
            return false;
        pump(10);
    }
    return true;
}

fs::path toPath(const juce::File &file)
{
    return media::detail::utf8ToPath(file.getFullPathName().toStdString());
}

juce::File toFile(const fs::path &path)
{
    return juce::File(juce::String::fromUTF8(media::detail::pathToUtf8(path).c_str()));
}

void writeWav(const juce::File &file, const juce::AudioBuffer<float> &buffer, const std::string &title = {})
{
    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> stream(file.createOutputStream().release());
    REQUIRE(stream);
    auto options = juce::AudioFormatWriterOptions{}.withSampleRate(rate).withNumChannels(2).withBitsPerSample(16);
    if (!title.empty())
        options =
            options.withMetadataValues({{juce::WavAudioFormat::riffInfoTitle, juce::String::fromUTF8(title.c_str())}});
    auto writer = format.createWriterFor(stream, options);
    REQUIRE(writer);
    REQUIRE(writer->writeFromAudioSampleBuffer(buffer, 0, buffer.getNumSamples()));
}

// 16-bit PCM represents both levels exactly.
void writeConstantWav(const juce::File &file, float level, int frames)
{
    juce::AudioBuffer<float> buffer(2, frames);
    for (int ch = 0; ch < 2; ++ch)
        std::fill_n(buffer.getWritePointer(ch), frames, level);
    writeWav(file, buffer);
}

struct Session
{
    juce::ScopedJuceInitialiser_GUI gui;
    // Two of these programs may run at the same time.
    juce::File folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
                            .getChildFile("deejai-session-" + juce::Uuid().toString());
    // While true, a file that was just read does not reach the project.
    std::atomic<bool> holdReading = false;
    // The disk is so slow that a reading only notices later that nobody wants it anymore.
    std::atomic<bool> slowDisk = false;
    // While `holdCopy` is true, a save waits at the next file that it copies, and `copying` says that it got there.
    std::atomic<bool> holdCopy = false, copying = false, diskFull = false;
    // While `failBackup` is true, each automatic copy waits for `holdCopy` like a save and then fails. Saving still
    // works.
    std::atomic<bool> failBackup = false;
    std::atomic<int> failedBackups = 0;
    // The longest path of the temporary files that the storage made, in UTF-16 units.
    std::atomic<std::size_t> longestTemporary = 0;
    // How much the clock of the automatic copies is ahead.
    std::chrono::minutes later{0};
    std::unique_ptr<ProjectSession> project;
    // What the person answers when the app asks which project to open.
    std::optional<fs::path> toOpen;
    // While `holdChoice` is true, the window where the person chooses it stays open, and `choice` answers.
    bool holdChoice = false;
    std::function<void(std::optional<fs::path>)> choice;
    // What the person answers when the app asks where to save, and how many times it asked.
    std::optional<fs::path> chosen;
    int asked = 0;
    std::unique_ptr<ProjectSaver> saver;
    std::unique_ptr<JobManager> jobs;
    TestManager *devices = nullptr;
    std::unique_ptr<PlaybackSession> playback;
    std::unique_ptr<media::ProjectAnalyses> analyses;
    std::unique_ptr<media::ProjectStretches> stretches;
    // Both, as in the app (#538).
    juce::TimedCallback preparationClock{[this] {
        const auto sample = playback->status().sample;
        analyses->update(sample);
        stretches->update(sample);
    }};
    // Missing in the tests that do not separate songs.
    std::shared_ptr<media::StemSeparator> separator;
    std::unique_ptr<media::ProjectStems> stems;
    // While `holdBuilding` is true, the sound of a mashup stops halfway, with files of its own on the disk, and
    // `building` says that it got there. While `failBuilding` is true, there is no space for it.
    std::atomic<bool> holdBuilding = false, building = false, failBuilding = false;
    // Which thread made the last one.
    std::atomic<std::thread::id> builder{};
    std::unique_ptr<room::Room> room;
    // Whether the next Sala changes songs on the beat, like the one of the app.
    bool followsBeat = false;
    // What the analysis finds in each of these files, by name, because the tests have no model. It goes to the cache of
    // the project, where the app looks first, also when the project is opened again.
    std::map<std::string, media::AudioAnalysis> tunes;
    // The volume that the loudness of each of these files asks for, by name, in dB. The others play as they are.
    std::map<std::string, double> volumes;
    // How the next Sala orders the queue by itself. Without this, the songs stay as they arrived.
    room::Ordering ordering;
    // What the page receives without asking.
    std::vector<Json> roomEvents;
    bool roomChanged = false;
    BridgeServices services;
    // The left side of what the sound device received through listen(), and how much of it came before the last change
    // of projects.
    std::vector<float> heard;
    std::size_t heardBefore = 0;

    // Opens the project in `saved`, or starts with an empty one.
    explicit Session(bool withDevice = true, const fs::path &saved = {}) : project(createProject(saved))
    {
        REQUIRE(folder.getChildFile("project").createDirectory());
        REQUIRE(folder.getChildFile("input").createDirectory());
        open(withDevice);
    }
    ~Session()
    {
        holdReading = holdCopy = holdBuilding = false;
        close();
        project.reset();
        // Some tests leave paths here that are too long for juce::File.
        std::error_code ignored;
        storage::removeAllLong(toPath(folder), ignored);
    }

    CommandBus &bus() const
    {
        return project->bus();
    }
    std::unique_ptr<ProjectSession> createProject(const fs::path &saved = {})
    {
        ProjectSession::Options options;
        options.atomicWriteOptions.faultHook = [this](storage::AtomicWriteStage,
                                                      const fs::path &temporary) -> std::optional<StorageError> {
            longestTemporary = std::max(longestTemporary.load(), temporary.u16string().size());
            if (!failBackup || !temporary.filename().u8string().starts_with(u8".autosave-"))
                return std::nullopt;
            for (copying = true; holdCopy;)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            ++failedBackups;
            return StorageError{StorageErrorCode::IoError, media::detail::pathToUtf8(temporary), "No space"};
        };
        options.clock.steadyNow = [this] { return std::chrono::steady_clock::now() + later; };
        options.dispatcher = [](auto done) { juce::MessageManager::callAsync(std::move(done)); };
        options.stemsFolderOf = media::stemsFolderOf;
        options.copyFileHook = [this](const fs::path &from, const fs::path &to) {
            for (copying = true; holdCopy;)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            std::error_code error;
            if (!diskFull && storage::copyFileLong(from, to, error))
                return OperationResult::success();
            return OperationResult::failure({StorageErrorCode::IoError, media::detail::pathToUtf8(to), "No space"});
        };
        auto created = std::make_unique<ProjectSession>(std::move(options));
        created->setUnsavedFolder(toPath(folder.getChildFile("project")));
        if (!saved.empty())
        {
            const auto opened = created->openProject(saved);
            INFO((opened.error ? opened.error->message : ""));
            REQUIRE(opened.ok);
            REQUIRE(opened.missingMedia.empty());
        }
        return created;
    }
    void open(bool withDevice = true)
    {
        saver = std::make_unique<ProjectSaver>(
            *project,
            [this](const std::string &, auto done) {
                ++asked;
                done(chosen);
            },
            [this] { roomChanged = true; },
            ProjectSaver::Change{[this](auto done) {
                                     if (holdChoice)
                                         choice = std::move(done);
                                     else
                                         done(toOpen);
                                 },
                                 [this](auto change, auto then) { replaceProject(change, then); }});
        services.project = saver.get();
        JobManager::Options options;
        options.prepare = [this](const JobRequest &request, const CommandBus &current) {
            if (const auto *analyze = std::get_if<AnalyzeJob>(&request))
                return analyses->prepare(*analyze);
            if (const auto *stretch = std::get_if<StretchJob>(&request))
                return stretches->prepare(*stretch);
            if (const auto *stem = std::get_if<StemJob>(&request))
                return stems->prepare(*stem);
            const auto directory = project->files().directory();
            auto prepared = media::prepareImportJob(request, current, directory);
            std::optional<media::AudioAnalysis> tune;
            double volume = 0;
            if (const auto *import = std::get_if<ImportJob>(&request))
            {
                const auto name = media::detail::pathToUtf8(media::detail::utf8ToPath(import->path).filename());
                if (const auto known = tunes.find(name); known != tunes.end())
                    tune = known->second;
                if (const auto known = volumes.find(name); known != volumes.end())
                    volume = known->second;
            }
            // Nobody hears a constant level, so its loudness says nothing about its volume.
            if (auto *job = std::get_if<JobDefinition>(&prepared))
                job->run = [this, directory, tune, volume, read = std::move(job->run)](JobContext &context) {
                    auto outcome = read(context);
                    if (const auto *done = std::get_if<JobSuccess>(&outcome); done && tune)
                        keepAnalysis(directory, std::get<ImportResult>(done->result).mediaId, *tune);
                    while (holdReading && (slowDisk || !context.cancelRequested()))
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    if (auto *done = std::get_if<JobSuccess>(&outcome))
                        std::get<ImportResult>(done->result).gainDb = volume;
                    return outcome;
                };
            return prepared;
        };
        options.onChange = [this](const JobStatus &status) {
            if (analyses)
                analyses->jobChanged(status);
            if (stretches)
                stretches->jobChanged(status);
            if (stems)
                stems->jobChanged(status);
            if (room)
                room->jobChanged(status);
        };
        jobs = std::make_unique<JobManager>(bus(), std::move(options));
        services.jobs = jobs.get();
        startProject(withDevice);
    }
    // Runs on the thread of the job. If it fails, the analysis fails too, and the test notices.
    static void keepAnalysis(const fs::path &directory, const Id &media, media::AudioAnalysis analysis)
    {
        juce::MemoryBlock wav;
        toFile(directory / "media" / (media + ".wav")).loadFileAsData(wav);
        media::detail::Sha256 hash;
        hash.update(wav.getData(), wav.getSize());
        analysis.audioSha256 = hash.hexDigest();
        // The cache refuses an analysis without a harmony for each bar.
        for (const auto start : analysis.beats.downbeats)
            analysis.harmony.push_back({start, {}, {}});
        media::detail::saveAnalysis(directory / "cache" / "analise", analysis, {});
    }
    // Everything that uses the open project.
    void startProject(bool withDevice = true)
    {
        analyses = std::make_unique<media::ProjectAnalyses>(*jobs, bus(), project->files(),
                                                            toPath(folder.getChildFile("missing.onnx")));
        services.analyses = analyses.get();
        media::ProjectStretches::Options stretching;
        stretching.projectDirectory = project->files();
        stretching.onChange = [this] { playback->stretchedChanged(); };
        stretches = std::make_unique<media::ProjectStretches>(*jobs, bus(), std::move(stretching));
        startStems();
        auto manager = std::make_unique<TestManager>();
        REQUIRE(manager->getAvailableDeviceTypes().size() == 1);
        if (!withDevice)
            manager->type->current = {};
        devices = manager.get();
        playback = std::make_unique<PlaybackSession>(
            bus(), [this](const std::string &path) { return project->files().find(path); }, std::move(manager),
            [this](const Id &media, double speed) -> std::optional<StretchedFile> {
                auto file = stretches->find(media, speed);
                return file ? std::optional(StretchedFile{file->path, file}) : std::nullopt;
            });
        services.transport = playback.get();
        preparationClock.startTimerHz(4);
    }
    void startStems()
    {
        media::ProjectStems::Options options;
        options.projectDirectory = project->files();
        options.separator = separator;
        stems = std::make_unique<media::ProjectStems>(*jobs, bus(), std::move(options));
    }
    // The order matters: the engine closes the files, their owner stops the preparations, and the jobs end.
    void stopProject()
    {
        preparationClock.stopTimer();
        services.reviewHistory = nullptr;
        services.room = nullptr;
        services.transport = nullptr;
        services.analyses = nullptr;
        room.reset();
        playback.reset();
        stretches.reset();
        stems.reset();
        analyses.reset();
    }
    void close()
    {
        stopProject();
        services.project = nullptr;
        services.jobs = nullptr;
        jobs.reset();
        saver.reset();
    }
    // What the app does when the person changes projects. The jobs stay, because waiting for them would freeze it.
    void replaceProject(const std::function<void()> &change, const std::function<void()> &then)
    {
        playback->fadeOut([this, change, then] {
            heardBefore = heard.size();
            stopProject();
            change();
            if (!project->projectDirectory())
                project->setUnsavedFolder(toPath(child("another project")));
            jobs->projectReplaced(bus());
            startProject();
            openRoom();
            projectReplaced(bus(), services);
            then();
        });
    }
    // Another day, without what was never saved.
    void startAgain()
    {
        endDay();
        REQUIRE(child("project").createDirectory());
        project = createProject();
        open();
        openRoom();
    }
    juce::File speedCache() const
    {
        return folder.getChildFile("project/cache/velocidade");
    }

    void tellPage()
    {
        if (!services.room)
            return;
        auto now = parse(encodeRoom(services));
        validate(now, definitions()["RoomStatus"]);
        // Or the page would ignore it.
        REQUIRE((roomEvents.empty() || now["revision"].number() > roomEvents.back()["revision"].number()));
        roomEvents.push_back(std::move(now));
    }
    void openRoom()
    {
        room::Rhythm rhythm;
        if (followsBeat)
            rhythm = {[this](const Id &media) { return analyses->find(media); },
                      [this](const Id &media, double speed) { return stretches->find(media, speed) != nullptr; }};
        room = std::make_unique<room::Room>(
            bus(), *jobs, *playback, *analyses, [this] { roomChanged = true; }, std::function<void()>{},
            std::move(rhythm), ordering, std::nullopt,
            room::MashupTools{[this](const StemJob &wanted) { return stems->find(wanted); }, project->files(),
                              [this](const media::MashupOptions &options) { return build(options); }});
        services.room = room.get();
        services.reviewHistory = [this](const auto &current, const auto &proposed) {
            return room->review(current, proposed);
        };
    }
    // Runs on the thread of the job.
    media::MashupResult build(media::MashupOptions options)
    {
        builder = std::this_thread::get_id();
        if (failBuilding)
            return {
                media::MashupStatus::Error, {}, media::MashupError{media::MashupErrorCode::WriteFailed, "No space"}};
        options.onProgress = [this, tell = options.onProgress, stopped = options.isCancelled](double done) {
            tell(done);
            for (building = done >= 0.5; building && holdBuilding && !stopped();)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
        };
        auto result = media::renderMashup(options);
        building = false;
        return result;
    }
    // What the app does by itself between two requests.
    void turn()
    {
        pump(1);
        jobs->pump();
        room->update();
        saver->update();
        if (std::exchange(roomChanged, false))
            tellPage();
    }

    Json send(const Object &request)
    {
        std::optional<std::string> reply;
        handleRequest(bus(), encode(request), services, [&](std::string text) {
            REQUIRE_FALSE(reply);
            reply = std::move(text);
        });
        REQUIRE(reply);
        INFO(*reply);
        auto result = parse(*reply);
        validate(result, definitions()["Response"]);
        REQUIRE(result["revision"].number() == bus().revision());
        return result;
    }
    Json ok(const Object &request)
    {
        auto result = send(request);
        INFO(encode(result));
        REQUIRE(result["ok"].boolean());
        return result;
    }
    // The answer comes later. Until then the app goes on, and `meanwhile` runs over and over.
    Json save(const char *op, const std::function<void()> &meanwhile = [] {})
    {
        return save(Object{{"op", op}}, meanwhile);
    }
    Json save(const Object &request, const std::function<void()> &meanwhile)
    {
        std::optional<Json> answer;
        copying = false;
        handleRequest(bus(), encode(request), services, [&](const std::string &text) {
            INFO(text);
            REQUIRE_FALSE(answer);
            answer = parse(text);
            validate(*answer, definitions()["Response"]);
            CHECK((*answer)["revision"].number() == bus().revision());
        });
        REQUIRE(waitUntil(
            [&] {
                if (!answer)
                    meanwhile();
                return answer.has_value();
            },
            30000));
        return *answer;
    }
    juce::File child(const char *name) const
    {
        return folder.getChildFile(juce::String::fromUTF8(name));
    }
    // Each song that enters is also measured by itself, which leaves a file in the project. Afterwards nothing writes
    // there without being asked.
    void finishJobs()
    {
        REQUIRE(waitUntil(
            [&] {
                jobs->pump();
                return std::ranges::all_of(jobs->list(), &JobStatus::finished);
            },
            30000));
    }
    // Every file inside, in alphabetical order.
    juce::StringArray filesIn(const char *name) const
    {
        juce::StringArray files;
        for (const auto &file : child(name).findChildFiles(juce::File::findFiles, true))
            files.add(file.getRelativePathFrom(folder));
        files.sort(false);
        return files;
    }
    // A folder that does not exist yet, and whose whole path has this many UTF-16 units. That is how Windows counts: a
    // letter with an accent is one of them, and an emoji is two.
    fs::path folderOf(std::size_t units) const
    {
        const auto shortest = toPath(folder) / fs::path(u8"Verão 🎧🎶");
        const auto used = shortest.u16string().size();
        REQUIRE(used < units);
        return fs::path(shortest.u16string() + std::u16string(units - used, u'x'));
    }
    // The app was closed, and the folder from before the first save is gone.
    void endDay()
    {
        close();
        project.reset();
        REQUIRE(child("project").deleteRecursively());
    }
    void requireOpensAgain(const char *name)
    {
        const auto expected = bus().snapshot();
        endDay();
        ProjectSession another;
        const auto opened = another.openProject(toPath(child(name)));
        INFO((opened.error ? opened.error->message : ""));
        REQUIRE(opened.ok);
        CHECK(opened.missingMedia.empty());
        CHECK(another.bus().snapshot() == expected);
    }
    // Every transport operation answers with the current transport state.
    Json transport(const Object &request)
    {
        auto result = ok(request);
        REQUIRE(result.has("transport"));
        return result["transport"];
    }

    // Returns the finished job as the contract reports it.
    Json runImport(const fs::path &source)
    {
        const auto started =
            send(Object{{"op", "startJob"},
                        {"job", Object{{"kind", "import_media"}, {"path", media::detail::pathToUtf8(source)}}}});
        if (!started["ok"].boolean())
            return Object{{"state", "refused"}, {"error", started["error"]}};
        const auto id = started["jobId"].str();
        Json found;
        std::string last;
        const bool finished = waitUntil(
            [&] {
                jobs->pump();
                const auto list = ok(Object{{"op", "listJobs"}});
                last = encode(list);
                for (auto &job : list["jobs"].array())
                    if (job["id"].str() == id && job["state"].str() != "queued" && job["state"].str() != "running")
                    {
                        found = job;
                        return true;
                    }
                return false;
            },
            30000);
        INFO(last);
        REQUIRE(finished);
        return found;
    }
    std::string import(const juce::String &name, float level, int frames)
    {
        const auto file = folder.getChildFile("input").getChildFile(name);
        writeConstantWav(file, level, frames);
        return import(file);
    }
    std::string import(const juce::File &file)
    {
        const auto job = runImport(toPath(file));
        INFO(encode(job));
        REQUIRE(job["state"].str() == "done");
        return job["result"]["mediaId"].str();
    }
    juce::AudioBuffer<float> deliver(int frames = block)
    {
        return devices->device().deliver(frames);
    }
    void listen()
    {
        const auto audio = deliver();
        heard.insert(heard.end(), audio.getReadPointer(0), audio.getReadPointer(0) + block);
    }
    // Close to twice as fast as real life. Much faster, and the disk could be late by itself.
    void listenUntil(const std::function<bool()> &happened, int timeoutMs = 30000)
    {
        REQUIRE(waitUntil(
            [&] {
                for (int i = 0; i < 4; ++i)
                    listen();
                turn();
                return happened();
            },
            timeoutMs));
    }
};

// From a constant song to a quieter one. The sound goes from one level to the other in 3 s, so anything lower is a gap
// and any jump is a click.
void requireSmooth(const std::vector<float> &heard)
{
    float lowest = 1, jump = 0;
    for (std::size_t i = 1; i < heard.size(); ++i)
    {
        lowest = std::min(lowest, heard[i]);
        jump = std::max(jump, std::abs(heard[i] - heard[i - 1]));
    }
    CHECK(lowest > levelB - 0.01f);
    CHECK(jump < 0.001f);
}

void requireLevels(Session &session, std::int64_t target)
{
    auto status = session.transport(Object{{"op", "seek"}, {"sample", target}});
    REQUIRE(status["sample"].number() == target);
    // The first block after a seek carries the 4 ms transition.
    session.deliver();
    const auto first = static_cast<std::int64_t>(session.transport(Object{{"op", "readTransport"}})["sample"].number());
    const auto audio = session.deliver();
    INFO("first sample " << first);
    // The engine's own cursor must not be the only witness of where the seek landed.
    // It counts from the target what already left the master limiter.
    REQUIRE(first == target + block - MasterLimiter::lookAhead);
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < block; ++i)
            REQUIRE(std::abs(audio.getSample(ch, i) - expected(first + i)) < 0.01f);
}

TEST_CASE("Two imported songs cross-fade with existing commands and the transport plays them", "[session]")
{
    Session session;
    const auto mediaA = session.import("a.wav", levelA, lengthA);
    const auto mediaB = session.import("b.wav", levelB, lengthB);
    const auto trackA = generateId(), trackB = generateId(), clipA = generateId(), clipB = generateId();
    const auto create = [](const Id &id, const Id &track, const Id &media, double startBeat, int length) {
        return Object{{"kind", "create_clip"},   {"id", id},
                      {"trackId", track},        {"mediaId", media},
                      {"startBeat", startBeat},  {"sourceOffsetSamples", 0},
                      {"lengthSamples", length}, {"fadeInBeats", 0.0},
                      {"fadeOutBeats", 0.0}};
    };
    const auto fades = [](const Id &clip, double in, double out) {
        return Object{{"kind", "set_clip_fades"}, {"clipId", clip}, {"fadeInBeats", in}, {"fadeOutBeats", out}};
    };
    const auto mix = session.ok(Object{
        {"op", "executeGroup"},
        {"label", "Crossfade"},
        {"commands", Array{Object{{"kind", "add_track"}, {"id", trackA}, {"name", "A"}},
                           Object{{"kind", "add_track"}, {"id", trackB}, {"name", "B"}},
                           create(clipA, trackA, mediaA, 0.0, lengthA), create(clipB, trackB, mediaB, 2.0, lengthB),
                           fades(clipA, 0.0, 2.0), fades(clipB, 2.0, 0.0)}}});
    const auto revision = mix["revision"].number();

    auto status = session.transport(Object{{"op", "readTransport"}});
    REQUIRE(status["state"].str() == "stopped");
    REQUIRE(status["sample"].number() == 0);
    REQUIRE(status["sampleRate"].number() == rate);
    REQUIRE(status["output"].str() == "ready");

    REQUIRE(session.transport(Object{{"op", "play"}})["state"].str() == "playing");
    REQUIRE(waitUntil([&] { return session.deliver().getMagnitude(0, block) > 0.01f; }));

    SECTION("The position advances with the output")
    {
        const auto before = session.transport(Object{{"op", "readTransport"}})["sample"].number();
        for (int i = 0; i < 4; ++i)
            session.deliver();
        const auto after = session.transport(Object{{"op", "readTransport"}})["sample"].number();
        REQUIRE(after == before + 4 * block);
    }
    SECTION("The clip fades make the crossfade")
    {
        for (std::int64_t target : {beat, startB + fade / 4, startB + fade / 2, startB + 3 * fade / 4, 5 * beat})
            requireLevels(session, target);
    }
    SECTION("Pause, play, stop and seek")
    {
        requireLevels(session, beat);
        status = session.transport(Object{{"op", "pause"}});
        REQUIRE(status["state"].str() == "paused");
        const auto heard = status["sample"].number();
        session.deliver();
        REQUIRE(session.deliver().getMagnitude(0, block) == 0.0f);
        REQUIRE(session.transport(Object{{"op", "readTransport"}})["sample"].number() == heard);

        status = session.transport(Object{{"op", "play"}});
        REQUIRE(status["state"].str() == "playing");
        REQUIRE(status["sample"].number() == heard);

        status = session.transport(Object{{"op", "stop"}});
        REQUIRE(status["state"].str() == "stopped");
        REQUIRE(status["sample"].number() == 0);

        status = session.transport(Object{{"op", "seek"}, {"sample", 4 * beat}});
        REQUIRE(status["state"].str() == "stopped");
        REQUIRE(status["sample"].number() == 4 * beat);
    }
    // The transport never edits the project or its history.
    const auto after = session.ok(Object{{"op", "readTransport"}});
    REQUIRE(after["revision"].number() == revision);
    REQUIRE(after["canUndo"].boolean());
    REQUIRE_FALSE(after["canRedo"].boolean());
}

TEST_CASE("A file that does not open explains why and the session keeps answering", "[session]")
{
    Session session;
    const auto broken = session.folder.getChildFile("input").getChildFile("broken.mp3");
    REQUIRE(broken.replaceWithText("not audio"));
    const auto missing = session.folder.getChildFile("input").getChildFile("missing.wav");
    for (const auto &file : {broken, missing})
    {
        const auto job = session.runImport(toPath(file));
        INFO(encode(job));
        REQUIRE((job["state"].str() == "failed" || job["state"].str() == "refused"));
        REQUIRE(job["error"]["code"].str() != "InternalError");
        REQUIRE_FALSE(job["error"]["message"].str().empty());
    }
    REQUIRE(session.ok(Object{{"op", "readProject"}})["project"]["media"].array().empty());
    REQUIRE_FALSE(session.bus().canUndo());
    REQUIRE(session.transport(Object{{"op", "play"}})["state"].str() == "playing");
    REQUIRE(session.transport(Object{{"op", "stop"}})["state"].str() == "stopped");
}

// This session has no analysis model, like a broken installation.
TEST_CASE("Without the analysis model the songs still play and the contract says what is missing", "[session]")
{
    Session session;
    const auto media = session.import("a.wav", levelA, lengthA);
    const auto track = generateId();
    session.ok(Object{{"op", "executeGroup"},
                      {"label", "Clip"},
                      {"commands", Array{Object{{"kind", "add_track"}, {"id", track}, {"name", "A"}},
                                         Object{{"kind", "create_clip"},
                                                {"id", generateId()},
                                                {"trackId", track},
                                                {"mediaId", media},
                                                {"startBeat", 0.0},
                                                {"sourceOffsetSamples", 0},
                                                {"lengthSamples", lengthA},
                                                {"fadeInBeats", 0.0},
                                                {"fadeOutBeats", 0.0}}}}});
    session.transport(Object{{"op", "play"}});
    REQUIRE(waitUntil([&] { return session.deliver().getMagnitude(0, block) > 0.01f; }));

    Json analysis;
    REQUIRE(waitUntil([&] {
        session.jobs->pump();
        analysis = session.ok(Object{{"op", "readAnalysis"}, {"mediaId", media}})["analysis"];
        return analysis["state"].str() != "pending";
    }));
    INFO(encode(analysis));
    REQUIRE(analysis["state"].str() == "failed");
    REQUIRE(analysis["error"]["code"].str() == "AnalysisUnavailable");
    requireLevels(session, beat);
}

TEST_CASE("Without a sound device the session refuses to play and recovers when one appears", "[session]")
{
    Session session(false);
    auto status = session.transport(Object{{"op", "readTransport"}});
    REQUIRE(status["output"].str() == "unavailable");
    REQUIRE(status["state"].str() == "stopped");

    const auto refused = session.send(Object{{"op", "play"}});
    INFO(encode(refused));
    REQUIRE_FALSE(refused["ok"].boolean());
    REQUIRE(refused["error"]["code"].str() == "AudioUnavailable");
    REQUIRE_FALSE(refused["error"]["message"].str().empty());
    REQUIRE(session.transport(Object{{"op", "readTransport"}})["state"].str() == "stopped");
    REQUIRE(session.transport(Object{{"op", "seek"}, {"sample", rate}})["sample"].number() == rate);
    REQUIRE(session.transport(Object{{"op", "stop"}})["sample"].number() == 0);

    session.devices->type->changeTo("A");
    REQUIRE(waitUntil([&] { return session.transport(Object{{"op", "readTransport"}})["output"].str() == "ready"; }));
    REQUIRE(session.transport(Object{{"op", "play"}})["state"].str() == "playing");
}

TEST_CASE("A project the engine rejects refuses every control until the change is undone", "[session]")
{
    Session session;
    const auto media = session.import("a.wav", levelA, lengthA);
    const auto track = generateId(), clip = generateId();
    session.ok(Object{{"op", "executeGroup"},
                      {"label", "Clip"},
                      {"commands", Array{Object{{"kind", "add_track"}, {"id", track}, {"name", "A"}},
                                         Object{{"kind", "create_clip"},
                                                {"id", clip},
                                                {"trackId", track},
                                                {"mediaId", media},
                                                {"startBeat", 0.0},
                                                {"sourceOffsetSamples", 0},
                                                {"lengthSamples", lengthA},
                                                {"fadeInBeats", 0.0},
                                                {"fadeOutBeats", 0.0}}}}});
    session.transport(Object{{"op", "play"}});
    REQUIRE(waitUntil([&] { return session.deliver().getMagnitude(0, block) > 0.01f; }));

    // 345600 beats at 120 BPM start at 48 hours, where the engine's timeline ends.
    session.ok(
        Object{{"op", "execute"},
               {"command",
                Object{{"kind", "move_clip"}, {"clipId", clip}, {"targetTrackId", track}, {"startBeat", 345600.0}}}});
    REQUIRE(session.transport(Object{{"op", "readTransport"}})["output"].str() == "unavailable");
    for (const auto &request : {Object{{"op", "play"}}, Object{{"op", "pause"}}, Object{{"op", "stop"}},
                                Object{{"op", "seek"}, {"sample", beat}}})
    {
        const auto refused = session.send(request);
        INFO(encode(refused));
        REQUIRE_FALSE(refused["ok"].boolean());
        REQUIRE(refused["error"]["code"].str() == "InternalError");
    }

    session.ok(Object{{"op", "undo"}});
    REQUIRE(session.transport(Object{{"op", "readTransport"}})["output"].str() == "ready");
    session.transport(Object{{"op", "play"}});
    requireLevels(session, beat);
}

TEST_CASE("An edit that only changes the queue of the Sala does not go through the engine", "[session]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    CommandBus bus;
    // The engine asks for the file of a song at another speed every time that it goes through the project.
    int asked = 0;
    PlaybackSession session(
        bus, [](const std::string &) { return fs::path{}; }, std::make_unique<TestManager>(),
        [&](const Id &, double) -> std::optional<StretchedFile> {
            ++asked;
            return std::nullopt;
        });
    const auto media = generateId(), track = generateId(), clip = generateId(), a = generateId(), b = generateId();
    REQUIRE(
        bus.executeGroup("Song", {ImportMediaCommand{media, "media/a.wav", "", 10 * rate}, AddTrackCommand{track, "A"},
                                  CreateClipCommand{clip, track, media, 0, 0, 10 * rate, 0, 0, 1.25}})
            .ok);
    REQUIRE(asked > 0);

    // With 50 songs in the mix, going through it takes several milliseconds, and a folder can bring 100 songs at once.
    const auto before = asked;
    for (const Command &command : {Command{AddToQueueCommand{a, "a.wav"}}, Command{AddToQueueCommand{b, "b.wav"}},
                                   Command{LinkQueueEntryCommand{a, media, clip}}, Command{MoveInQueueCommand{b}},
                                   Command{SetQueueFixedCommand{b, false}}, Command{RemoveFromQueueCommand{b}}})
        REQUIRE(bus.execute(command).ok);
    REQUIRE(bus.undo().ok);
    REQUIRE(asked == before);

    // The answer for the same project is another one now.
    session.stretchedChanged();
    REQUIRE(asked == before + 1);
    // The sound changes together with the queue.
    REQUIRE(bus.executeGroup("Both", {RemoveFromQueueCommand{b}, MoveClipCommand{clip, track, 4}}).ok);
    REQUIRE(asked == before + 2);
}

TEST_CASE("After the engine fails, any edit makes it try again, also one of the queue", "[session]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    CommandBus bus;
    bool failing = false;
    PlaybackSession session(
        bus,
        [&](const std::string &) {
            if (failing)
                throw std::runtime_error("The disk did not answer");
            return fs::path{};
        },
        std::make_unique<TestManager>());
    REQUIRE(session.status().outputReady);
    failing = true;
    REQUIRE(bus.execute(ImportMediaCommand{generateId(), "media/a.wav", "", rate}).ok);
    REQUIRE_FALSE(session.status().outputReady);
    REQUIRE(bus.execute(AddToQueueCommand{generateId(), "a.wav"}).ok);
    REQUIRE_FALSE(session.status().outputReady);
    failing = false;
    REQUIRE(bus.execute(AddToQueueCommand{generateId(), "b.wav"}).ok);
    REQUIRE(session.status().outputReady);
    REQUIRE_FALSE(session.play());
}

TEST_CASE("Playing is refused as soon as the sound device stops by itself", "[session]")
{
    Session session;
    REQUIRE(session.transport(Object{{"op", "readTransport"}})["output"].str() == "ready");
    // Drivers report this on their own thread, before the message thread can reopen the device.
    session.devices->device().callback->audioDeviceStopped();
    REQUIRE(session.transport(Object{{"op", "readTransport"}})["output"].str() == "unavailable");
    const auto refused = session.send(Object{{"op", "play"}});
    REQUIRE_FALSE(refused["ok"].boolean());
    REQUIRE(refused["error"]["code"].str() == "AudioUnavailable");

    REQUIRE(waitUntil([&] { return session.transport(Object{{"op", "readTransport"}})["output"].str() == "ready"; }));
    REQUIRE(session.transport(Object{{"op", "readTransport"}})["state"].str() == "stopped");
    REQUIRE(session.transport(Object{{"op", "play"}})["state"].str() == "playing");
}

TEST_CASE("Leaving a project that plays only calls back when nothing is left to hear", "[session]")
{
    Session session;
    const auto media = session.import("a.wav", levelA, 5 * rate);
    const auto track = generateId();
    REQUIRE(session.bus()
                .executeGroup("Song", {AddTrackCommand{track, "a"},
                                       CreateClipCommand{generateId(), track, media, 0, 0, 5 * rate}})
                .ok);
    session.ok(Object{{"op", "play"}});
    REQUIRE(waitUntil([&] { return session.deliver().getMagnitude(0, block) > levelA - 0.01f; }));
    for (int i = 0; i < 4; ++i)
        session.deliver();
    const auto playedAt = [&] { return session.playback->status().sample; };

    bool left = false;
    SECTION("because the sound went down first")
    {
        const int latency = session.devices->device().getOutputLatencyInSamples();
        std::vector<float> heard;
        session.playback->fadeOut([&] {
            // As the app does, while the device goes on.
            session.stopProject();
            left = true;
        });
        CHECK_FALSE(left);
        const auto refused = session.send(Object{{"op", "play"}});
        CHECK_FALSE(refused["ok"].boolean());
        CHECK(refused["error"]["code"].str() == "SessionChanged");
        REQUIRE(waitUntil([&] {
            if (left)
                return true;
            const auto audio = session.deliver();
            heard.insert(heard.end(), audio.getReadPointer(0), audio.getReadPointer(0) + block);
            return false;
        }));
        // Long enough for any clock of the closed project to fire.
        pump(600);
        REQUIRE(heard.size() > static_cast<std::size_t>(latency));
        CHECK(std::abs(heard.front() - levelA) < 0.01f);
        float step = 0;
        for (std::size_t i = 1; i < heard.size(); ++i)
            step = std::max(step, std::abs(heard[i] - heard[i - 1]));
        CHECK(step < 0.01f);
        // The device still had to play this much when it was closed.
        CHECK(std::all_of(heard.end() - latency, heard.end(), [](float sample) { return sample == 0; }));
    }
    SECTION("or after a second, if the device stopped asking for sound")
    {
        const auto start = std::chrono::steady_clock::now();
        session.playback->fadeOut([&] { left = true; });
        REQUIRE(waitUntil([&] { return left; }));
        CHECK(std::chrono::steady_clock::now() - start > std::chrono::milliseconds(900));
    }
    SECTION("or at once, if there is no device")
    {
        session.devices->device().callback->audioDeviceStopped();
        session.playback->fadeOut([&] { left = true; });
        CHECK(left);
        // One that appears now does not play the old project.
        REQUIRE(waitUntil([&] { return session.playback->status().outputReady; }));
        const auto stopped = playedAt();
        CHECK(session.playback->play());
        CHECK(session.deliver(4 * block).getMagnitude(0, 4 * block) == 0);
        CHECK(playedAt() == stopped);
    }
}

juce::AudioBuffer<float> readWav(const juce::File &file)
{
    juce::WavAudioFormat format;
    const std::unique_ptr<juce::AudioFormatReader> reader(
        format.createReaderFor(file.createInputStream().release(), true));
    REQUIRE(reader);
    juce::AudioBuffer<float> audio(2, static_cast<int>(reader->lengthInSamples));
    REQUIRE(reader->read(&audio, 0, audio.getNumSamples(), 0, true, true));
    return audio;
}

// Two songs at the same time: one at its own speed, only on the left, and a faster one, only on the right. So whatever
// happens to one of them shows by itself.
struct TwoSpeeds : Session
{
    static constexpr double speed = 1.04;
    static constexpr int seconds = 20, start = beat;
    // Float gains and sums stay below this. One sample out of place changes these songs by up to 0.004.
    static constexpr float tolerance = 0.00001f;
    // It takes about a second. A busy machine may need much more.
    static constexpr int preparationMs = 30000;
    const Id current = song("current.wav", 0, 330), faster = song("faster.wav", 1, 440);
    const juce::AudioBuffer<float> left = readWav(folder.getChildFile("project/media/" + current + ".wav"));
    // What must be heard on the right, once the file is ready.
    juce::AudioBuffer<float> right;
    // The first sample of the project where the faster song was heard.
    std::optional<std::int64_t> entry;

    TwoSpeeds()
    {
        place(current, 0, 1, seconds * rate);
        place(faster, start / beat, speed, seconds * rate);
    }
    // Another day, with the same songs. Only what is in the folder `saved` is left.
    TwoSpeeds(TwoSpeeds &before, const fs::path &saved)
        : Session(true, (before.endDay(), saved)), current(before.current), faster(before.faster), left(before.left)
    {
    }

    Id song(const juce::String &name, int channel, double hz, int length = seconds)
    {
        juce::AudioBuffer<float> audio(2, length * rate);
        audio.clear();
        // Two tones without a common period, so that no two places are alike.
        constexpr double turn = 2 * std::numbers::pi / rate;
        for (int i = 0; i < audio.getNumSamples(); ++i)
            audio.setSample(channel, i, float(0.07 * std::sin(turn * hz * i) + 0.03 * std::sin(turn * 47.57 * i)));
        const auto file = folder.getChildFile("input").getChildFile(name);
        writeWav(file, audio);
        return import(file);
    }
    void place(const Id &media, double startBeat, double clipSpeed, int length)
    {
        const auto track = generateId();
        ok(Object{{"op", "executeGroup"},
                  {"label", "Clip"},
                  {"commands", Array{Object{{"kind", "add_track"}, {"id", track}, {"name", "Song"}},
                                     Object{{"kind", "create_clip"},
                                            {"id", generateId()},
                                            {"trackId", track},
                                            {"mediaId", media},
                                            {"startBeat", startBeat},
                                            {"sourceOffsetSamples", 0},
                                            {"lengthSamples", length},
                                            {"fadeInBeats", 0.0},
                                            {"fadeOutBeats", 0.0},
                                            {"stretch", Object{{"speed", clipSpeed}}}}}}});
    }

    bool isHeard(const juce::AudioBuffer<float> &audio, int channel, std::int64_t first, int from,
                 const juce::AudioBuffer<float> &file, std::int64_t fileStart) const
    {
        if (first + block - fileStart > file.getNumSamples())
            FAIL("The song ended before the test did, at sample " << first);
        for (int i = from; i < block; ++i)
            if (std::abs(audio.getSample(channel, i) -
                         file.getSample(channel, static_cast<int>(first + i - fileStart))) > tolerance)
                return false;
        return true;
    }
    // From one second on, where both songs already play.
    void play()
    {
        entry.reset();
        transport(Object{{"op", "seek"}, {"sample", rate}});
        transport(Object{{"op", "play"}});
        // Tracktion opens the files in another thread, and until then they are silent.
        REQUIRE(waitUntil([&] {
            const auto first = playback->status().sample;
            return isHeard(deliver(), 0, first, 0, left, 0);
        }));
    }
    // Compares every sample of a block. The faster song may enter in any of them, but then it stays.
    void listen()
    {
        const auto first = playback->status().sample;
        const auto audio = deliver();
        CAPTURE(first);
        REQUIRE(isHeard(audio, 0, first, 0, left, 0));
        int silent = 0;
        while (!entry && silent < block && std::abs(audio.getSample(1, silent)) <= tolerance)
            ++silent;
        if (silent == block)
            return;
        if (!entry)
        {
            entry = first + silent;
            const auto file = stretches->find(faster, speed);
            REQUIRE(file);
            right = readWav(juce::File(juce::String::fromUTF8(media::detail::pathToUtf8(file->path).c_str())));
        }
        REQUIRE(isHeard(audio, 1, first, silent, right, start));
    }
    // As long as the message loop runs, the app prepares the song without anyone asking.
    void listenUntilItEnters()
    {
        // No news of the jobs yet, so the song cannot be ready.
        for (int i = 0; i < 20; ++i)
        {
            pump(1);
            listen();
        }
        REQUIRE_FALSE(entry);
        // The songs play at half the pace of a sound card, or slower, so they last longer than this wait.
        REQUIRE(waitUntil(
            [&] {
                jobs->pump();
                listen();
                return entry.has_value();
            },
            preparationMs));
        for (int i = 0; i < 50; ++i)
        {
            pump(1);
            listen();
        }
    }
    std::vector<float> hear(std::int64_t from)
    {
        transport(Object{{"op", "seek"}, {"sample", from}});
        // The first block after a seek carries the 4 ms transition.
        deliver();
        std::vector<float> heard;
        for (int i = 0; i < 20; ++i)
        {
            const auto audio = deliver();
            for (int channel = 0; channel < 2; ++channel)
                heard.insert(heard.end(), audio.getReadPointer(channel), audio.getReadPointer(channel) + block);
        }
        return heard;
    }
};

TEST_CASE_METHOD(TwoSpeeds, "A song at another speed is silent until it is ready and enters without touching the other",
                 "[prepared]")
{
    play();
    listenUntilItEnters();
}

TEST_CASE_METHOD(TwoSpeeds, "A project opened without its cache sounds the same as before", "[prepared]")
{
    play();
    listenUntilItEnters();
    const auto before = hear(5 * rate);
    close();
    REQUIRE(speedCache().deleteRecursively());
    open();
    play();
    listenUntilItEnters();
    const auto after = hear(5 * rate);
    REQUIRE(after.size() == before.size());
    for (std::size_t i = 0; i < before.size(); ++i)
        if (std::abs(after[i] - before[i]) > tolerance)
            FAIL("Sample " << i << " was " << before[i] << " and is " << after[i]);
}

TEST_CASE_METHOD(TwoSpeeds, "Closing in the middle of a preparation leaves no file of the project open", "[prepared]")
{
    play();
    listenUntilItEnters();
    place(song("long.wav", 1, 550, 90), 60, 0.97, 90 * rate);
    const auto halfWritten = [&] { return speedCache().getNumberOfChildFiles(juce::File::findFiles, "*.tmp") > 0; };
    // It plays, but no block is asked for meanwhile, so the songs do not end.
    REQUIRE(waitUntil(halfWritten, preparationMs));
    close();
    CHECK_FALSE(halfWritten());
    // Windows refuses to delete an open file.
    CHECK(folder.getChildFile("project").deleteRecursively());
}

Object ask(const char *kind)
{
    return {{"op", "room"}, {"action", Object{{"kind", kind}}}};
}

// The whole way of a song in the app. Only the window that picks the files and the sound device are made up.
TEST_CASE("Songs chosen on the page play one after the other, and the page follows without asking", "[sala]")
{
    Session session;
    session.openRoom();
    std::vector<std::string> files;
    for (const auto &[name, level] : {std::pair{"a.wav", levelA}, std::pair{"b.wav", levelB}})
    {
        const auto file = session.folder.getChildFile("input").getChildFile(name);
        writeConstantWav(file, level, 7 * rate);
        files.push_back(file.getFullPathName().toStdString());
    }
    session.services.chooseSongs = [&](BridgeServices::SongSource, auto done) { done(files); };
    bool playing = false;
    // Waits for an event like this one. The app gets a turn every 85 ms of music, close to the 100 ms of real life.
    const auto event = [&](const std::function<bool(const Json &)> &wanted) -> const Json & {
        const bool came = waitUntil([&] {
            for (int i = 0; playing && i < 16; ++i)
                session.deliver();
            session.turn();
            return !session.roomEvents.empty() && wanted(session.roomEvents.back());
        });
        INFO((session.roomEvents.empty() ? "No event" : encode(session.roomEvents.back())));
        REQUIRE(came);
        return session.roomEvents.back();
    };
    const auto song = [](const Json &now) {
        return now.has("playback") ? now["playback"]["song"]["name"].str() : std::string{};
    };

    REQUIRE(session.ok(Object{{"op", "readRoom"}})["room"]["blocked"].has("play"));
    const auto chosen = session.ok(ask("addSongs"))["room"]["queue"].array();
    REQUIRE(chosen.size() == 2);
    REQUIRE_FALSE(chosen[0]["ready"].boolean());
    event([&](const Json &now) {
        return song(now) == "a" && now["queue"].array().size() == 1 && now["queue"].array()[0]["ready"].boolean();
    });

    playing = true;
    REQUIRE(session.ok(ask("play"))["room"]["playback"]["state"].str() == "playing");
    const auto mix = event([&](const Json &now) { return now.has("playback") && now["playback"].has("mix"); });
    REQUIRE(song(mix) == "a");
    REQUIRE(mix["playback"]["mix"]["to"]["name"].str() == "b");
    const auto second = event([&](const Json &now) { return song(now) == "b"; });
    REQUIRE(second["playback"]["startSample"].number() == 4 * rate);
    const auto heard = session.deliver().findMinMax(0, 0, block);
    REQUIRE(std::abs(heard.getStart() - levelB) < 0.02f);
    REQUIRE(std::abs(heard.getEnd() - levelB) < 0.02f);
    // A page that opens now gets the same state, and finds the position in the song: the change took 3 s.
    REQUIRE(encode(session.ok(Object{{"op", "readRoom"}})["room"]) == encode(second));
    const auto sample = session.transport(Object{{"op", "readTransport"}})["sample"].number();
    REQUIRE(std::abs((sample - 4 * rate) / rate - 3) < 0.2);

    // What was heard stays, and the refusal says the same as the button.
    const auto refused = session.send(Object{{"op", "undo"}});
    REQUIRE_FALSE(refused["ok"].boolean());
    REQUIRE(refused["error"]["code"].str() == "HistoryRefused");
    REQUIRE(refused["error"]["message"].str() == second["blocked"]["undo"].str());
    session.ok(ask("pause"));
    session.ok(Object{{"op", "undo"}});
    REQUIRE(event([&](const Json &now) { return song(now) == "a"; })["queue"].array().empty());
}

TEST_CASE("Without a sound device the Sala says why it does not play, and plays when one appears", "[sala]")
{
    Session session(false);
    session.openRoom();
    const auto file = session.folder.getChildFile("input").getChildFile("a.wav");
    writeConstantWav(file, levelA, lengthA);
    session.room->add({file.getFullPathName().toStdString()});
    REQUIRE(waitUntil([&] {
        session.turn();
        return session.room->state().playback.has_value();
    }));

    const auto refused = session.send(ask("play"));
    REQUIRE(refused["error"]["code"].str() == "AudioUnavailable");
    REQUIRE(refused["error"]["message"].str().starts_with("Nenhuma saída de som"));
    session.devices->type->changeTo("A");
    REQUIRE(waitUntil([&] { return session.transport(Object{{"op", "readTransport"}})["output"].str() == "ready"; }));
    session.ok(ask("play"));
    REQUIRE(waitUntil([&] { return session.deliver().getMagnitude(0, block) > 0.01f; }));
}

// Saving. The person hears and changes the project meanwhile, and nothing that they did is lost.

using Saved = ProjectControl::Saved;
using ProjectState = ProjectControl::State;

TEST_CASE_METHOD(TwoSpeeds, "Saving with the music playing is not heard, and the project opens again as it was",
                 "[save]")
{
    const auto track = generateId(), entry = generateId();
    REQUIRE(bus()
                .executeGroup("Mix", {AddTrackCommand{track, "Silent"}, SetVolumeCommand{track, -7},
                                      AddAutomationPointsCommand{track, "volumeDb", {{0, -3}, {8, -12}}},
                                      AddToQueueCommand{entry, "current.wav"},
                                      LinkQueueEntryCommand{entry, current, bus().snapshot().tracks[0].clips[0].id}})
                .ok);
    play();
    listenUntilItEnters();
    finishJobs();
    const auto before = filesIn("project");
    chosen = toPath(child("Fim de tarde"));
    holdCopy = true;
    int blocks = 0;
    const auto saved = save("saveProjectAs", [&] {
        listen();
        // A file is being copied, and the page still gets its answers.
        if (!copying || !holdCopy)
            return;
        ok(Object{{"op", "readTransport"}});
        holdCopy = ++blocks < 20;
    });
    INFO(encode(saved));
    REQUIRE(saved["ok"].boolean());
    REQUIRE(blocks == 20);

    // Now the engine looks at every file again. What is read or prepared from here on goes to the new folder.
    const auto added = song("added.wav", 1, 550);
    place(added, 60, 0.97, seconds * rate);
    REQUIRE(waitUntil(
        [&] {
            jobs->pump();
            listen();
            return child("Fim de tarde/cache/velocidade").getNumberOfChildFiles(juce::File::findFiles, "*.wav") > 0;
        },
        preparationMs));
    for (int i = 0; i < 50; ++i)
    {
        pump(1);
        listen();
    }
    CHECK(child(("Fim de tarde/media/" + added + ".wav").c_str()).existsAsFile());
    CHECK(filesIn("project") == before);

    REQUIRE(save("saveProject", [&] { listen(); })["ok"].boolean());
    CHECK(asked == 1);
    requireOpensAgain("Fim de tarde");
}

TEST_CASE("A song that is still being read when the project is saved also ends up in its folder", "[save]")
{
    const bool endsDuringTheCopy = GENERATE(true, false);
    CAPTURE(endsDuringTheCopy);
    Session session;
    session.openRoom();
    const auto add = [&](const char *name, float level) {
        const auto file = session.child("input").getChildFile(name);
        writeConstantWav(file, level, 7 * rate);
        session.room->add({file.getFullPathName().toStdString()});
    };
    const auto songs = [&] { return session.bus().snapshot().tracks.size(); };
    add("a.wav", levelA);
    REQUIRE(waitUntil([&] {
        session.turn();
        return songs() == 1;
    }));
    session.holdReading = true;
    add("b.wav", levelB);
    // Its file is already in the folder of before, and the project does not know it yet.
    REQUIRE(waitUntil([&] {
        session.turn();
        return session.child("project/media").getNumberOfChildFiles(juce::File::findFiles, "*.wav") == 2;
    }));
    session.chosen = toPath(session.child("Fim de tarde"));
    session.holdCopy = endsDuringTheCopy;
    const auto saved = session.save("saveProjectAs", [&] {
        session.turn();
        if (!endsDuringTheCopy || !session.copying)
            return;
        session.holdReading = false;
        if (songs() == 2)
            session.holdCopy = false;
    });
    INFO(encode(saved));
    REQUIRE(saved["ok"].boolean());

    // The song keeps its place in what was saved, by name.
    const auto text = session.child("Fim de tarde/projeto.json").loadFileAsString().toStdString();
    const auto queue = parse(text)["queue"].array();
    REQUIRE(queue.size() == 2);
    CHECK(queue[1]["fileName"].str() == "b.wav");
    CHECK_FALSE(queue[1].has("mediaId"));

    // It enters by itself, and until the next save the person sees that it is not on the disk.
    session.holdReading = false;
    REQUIRE(waitUntil([&] {
        session.turn();
        return songs() == 2;
    }));
    CHECK(session.saver->state() == ProjectState{"Fim de tarde", true, false});
    REQUIRE(session.save("saveProject")["ok"].boolean());
    session.requireOpensAgain("Fim de tarde");
}

TEST_CASE("Closing the app in the middle of a save waits for it, and the project ends whole", "[save]")
{
    Session session;
    session.openRoom();
    session.import("a.wav", levelA, rate);
    session.import("b.wav", levelB, rate);
    session.chosen = toPath(session.child("Fim de tarde"));
    session.holdCopy = true;
    bool answered = false;
    handleRequest(session.bus(), encode(Object{{"op", "saveProjectAs"}}), session.services,
                  [&](const std::string &) { answered = true; });
    REQUIRE(waitUntil([&] { return session.copying.load(); }));
    // The first song only gets to the disk when the app is already closing.
    std::jthread disk([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        session.holdCopy = false;
    });
    session.requireOpensAgain("Fim de tarde");
    disk.join();
    // Nobody is there to hear the answer.
    pump(10);
    CHECK_FALSE(answered);
}

TEST_CASE("The app and the page know the name of the project and whether something is not saved", "[save]")
{
    Session session;
    session.openRoom();
    const auto state = [&] { return session.saver->state(); };
    const auto shown = [&] { return encode(session.ok(Object{{"op", "readRoom"}})["room"]["project"]); };
    // Nobody did anything yet, so there is nothing to lose.
    CHECK(state() == ProjectState{});
    CHECK(shown() == R"({"saving":false,"unsaved":false})");
    session.import("a.wav", levelA, rate);
    CHECK(state() == ProjectState{{}, true, false});

    session.chosen = toPath(session.child("Fim de tarde"));
    session.holdCopy = true;
    const auto saved = session.save("saveProjectAs", [&] {
        if (!session.copying || !session.holdCopy)
            return;
        CHECK(state() == ProjectState{{}, true, true});
        CHECK(shown() == R"({"saving":true,"unsaved":true})");
        // A second click does not start another save.
        CHECK(session.send(Object{{"op", "saveProject"}})["error"]["message"].str() ==
              "O projeto ainda está sendo salvo. Espere terminar.");
        REQUIRE(session.bus().execute(SetVolumeCommand{"master", -3}).ok);
        session.holdCopy = false;
    });
    INFO(encode(saved));
    REQUIRE(saved["ok"].boolean());
    // The change came after the save began.
    CHECK(state() == ProjectState{"Fim de tarde", true, false});
    CHECK(shown() == R"({"name":"Fim de tarde","saving":false,"unsaved":true})");

    // The page follows without asking, and nothing of this can be undone.
    session.turn();
    const auto steps = session.bus().revision();
    REQUIRE(session.save("saveProject")["ok"].boolean());
    session.turn();
    REQUIRE_FALSE(session.roomEvents.empty());
    CHECK(encode(session.roomEvents.back()["project"]) == R"({"name":"Fim de tarde","saving":false,"unsaved":false})");
    CHECK(state() == ProjectState{"Fim de tarde", false, false});
    CHECK(session.asked == 1);
    CHECK(session.bus().revision() == steps);

    // The automatic copy (RNF-07) does not count as saving.
    const auto copies = [&] {
        return session.child("Fim de tarde/backups").getNumberOfChildFiles(juce::File::findFiles, "autosave-*.json");
    };
    REQUIRE(session.bus().execute(SetVolumeCommand{"master", -6}).ok);
    session.turn();
    session.later = std::chrono::minutes(1);
    session.turn();
    pump(100);
    CHECK(copies() == 0);
    session.later = std::chrono::minutes(2);
    CHECK(waitUntil([&] {
        session.turn();
        return copies() == 1;
    }));
    CHECK(state().unsaved);
}

// What the person reads while the automatic copies fail (#217).
const std::string copyProblem =
    "A cópia automática falhou. Confira se há espaço no disco e se a pasta do projeto ainda "
    "está no lugar, ou use Salvar como… para guardar o projeto em outra pasta.";

// The time of the next automatic copy comes, and the app hears how it ended.
void makeBackupIn(Session &session, const char *folder)
{
    const auto copies = [&] {
        return session.failedBackups + session.child(folder).getChildFile("backups").getNumberOfChildFiles(
                                           juce::File::findFiles, "autosave-*.json");
    };
    const auto before = copies();
    session.later += std::chrono::minutes(2);
    REQUIRE(waitUntil([&] {
        session.turn();
        return copies() > before;
    }));
    // The file is there a little before the answer.
    session.project->waitForPendingOperations();
    for (int i = 0; i < 10; ++i)
        session.turn();
}

void makeBackup(Session &session)
{
    makeBackupIn(session, "Fim de tarde");
}

void saveWithOneSong(Session &session)
{
    session.openRoom();
    session.import("a.wav", levelA, rate);
    session.finishJobs();
    session.chosen = toPath(session.child("Fim de tarde"));
    REQUIRE(session.save("saveProjectAs")["ok"].boolean());
    REQUIRE(session.bus().execute(SetVolumeCommand{"master", -3}).ok);
    session.turn();
}

TEST_CASE("The first automatic copy that fails warns, the next ones say nothing new, and one that works ends it",
          "[backup]")
{
    Session session;
    saveWithOneSong(session);
    const auto shown = [&] {
        REQUIRE_FALSE(session.roomEvents.empty());
        const auto &project = session.roomEvents.back()["project"];
        return project.has("copyProblem") ? project["copyProblem"].str() : std::string{};
    };
    REQUIRE(shown().empty());

    session.failBackup = true;
    makeBackup(session);
    REQUIRE(session.failedBackups == 1);
    CHECK(session.saver->state() == ProjectState{"Fim de tarde", true, false, false, copyProblem});
    // Without asking.
    CHECK(shown() == copyProblem);

    const auto told = session.roomEvents.size();
    for (int i = 0; i < 3; ++i)
        makeBackup(session);
    REQUIRE(session.failedBackups == 4);
    CHECK(session.roomEvents.size() == told);
    CHECK(shown() == copyProblem);

    session.failBackup = false;
    makeBackup(session);
    CHECK(session.saver->state() == ProjectState{"Fim de tarde", true, false});
    CHECK(session.roomEvents.size() == told + 1);
    CHECK(shown().empty());

    // It is news again after all went well.
    session.failBackup = true;
    REQUIRE(session.bus().execute(SetVolumeCommand{"master", -6}).ok);
    makeBackup(session);
    CHECK(shown() == copyProblem);
}

TEST_CASE("Saving ends the warning about the automatic copies, because nothing is left to copy", "[backup]")
{
    const std::string op = GENERATE("saveProject", "saveProjectAs");
    CAPTURE(op);
    Session session;
    saveWithOneSong(session);
    session.failBackup = true;
    makeBackup(session);
    CHECK(session.saver->state().copyProblem == copyProblem);
    session.chosen = toPath(session.child("Outro lugar"));
    REQUIRE(session.save(op.c_str())["ok"].boolean());
    session.turn();
    CHECK_FALSE(session.saver->state().unsaved);
    CHECK_FALSE(session.saver->state().copyProblem);
    CHECK_FALSE(session.roomEvents.back()["project"].has("copyProblem"));
    // The next edit still has time until its copy, so the old problem does not come back with it.
    REQUIRE(session.bus().execute(SetVolumeCommand{"master", -6}).ok);
    session.turn();
    CHECK_FALSE(session.saver->state().copyProblem);
}

TEST_CASE_METHOD(TwoSpeeds, "The music and the app go on while an automatic copy hangs and fails", "[backup]")
{
    play();
    listenUntilItEnters();
    finishJobs();
    chosen = toPath(child("Fim de tarde"));
    REQUIRE(save("saveProjectAs", [&] { listen(); })["ok"].boolean());
    // An edit that nobody hears.
    REQUIRE(bus().execute(AddToQueueCommand{generateId(), "later.wav"}).ok);

    copying = false;
    failBackup = holdCopy = true;
    later += std::chrono::minutes(2);
    // Compares every sample. The disk only answers after this loop, so an app that waited for it would never leave.
    const auto goOn = [&] {
        pump(1);
        saver->update();
        listen();
        CHECK(ok(Object{{"op", "readTransport"}})["transport"]["state"].str() == "playing");
    };
    REQUIRE(waitUntil([&] {
        goOn();
        return copying.load();
    }));
    for (int i = 0; i < 20; ++i)
        goOn();
    REQUIRE(failedBackups == 0);
    holdCopy = false;
    REQUIRE(waitUntil([&] {
        goOn();
        return failedBackups == 1;
    }));
    for (int i = 0; i < 50; ++i)
        goOn();
    CHECK(saver->state().copyProblem == copyProblem);
}

TEST_CASE("A save that does not happen says why, and everything stays as it was", "[save]")
{
    Session session;
    session.openRoom();
    session.import("a.wav", levelA, rate);
    session.finishJobs();
    const auto before = session.filesIn("project");
    const auto refused = [&](const char *op, const std::string &message) {
        const auto state = session.saver->state();
        const auto answer = session.save(op);
        INFO(encode(answer));
        REQUIRE_FALSE(answer["ok"].boolean());
        CHECK(answer["error"]["code"].str() == "SaveFailed");
        CHECK(answer["error"]["message"].str() == message);
        CHECK(session.saver->state() == state);
        CHECK(session.filesIn("project") == before);
    };

    // The person gave up. The app can tell it from a failure, also without the page.
    CHECK(session.save("saveProject")["cancelled"].boolean());
    std::optional<Saved> result;
    session.saver->saveAs([&](const Saved &saved) { result = saved; });
    REQUIRE(waitUntil([&] { return result.has_value(); }));
    CHECK(*result == Saved{Saved::Outcome::GaveUp, {}});
    CHECK(session.saver->state() == ProjectState{{}, true, false});

    session.chosen = toPath(session.child("Cheia"));
    REQUIRE(session.child("Cheia/notas.txt").create());
    refused("saveProjectAs", "Esta pasta já tem arquivos. Escolha outro nome ou outro lugar.");
    CHECK(session.filesIn("Cheia").size() == 1);

    ProjectSession another;
    session.chosen = toPath(session.child("Em uso"));
    REQUIRE(another.createProject(*session.chosen, {generateId(), "Em uso", rate, 120, {4, 4}}).ok);
    refused("saveProjectAs", "Este projeto já está aberto em outra janela do deejAi. Feche-a e tente de novo, ou "
                             "escolha outra pasta.");

    session.chosen = toPath(session.child("Fim de tarde"));
    session.diskFull = true;
    refused("saveProjectAs", "Não deu para salvar nesta pasta. Confira se há espaço no disco e se você pode gravar "
                             "nela, ou escolha outro lugar.");
    CHECK_FALSE(session.child("Fim de tarde").exists());
    session.diskFull = false;
    REQUIRE(session.save("saveProjectAs")["ok"].boolean());

    // Another computer changed the file. Neither version is lost.
    const auto file = session.child("Fim de tarde/projeto.json");
    REQUIRE(file.appendText(" "));
    const auto theirs = file.loadFileAsString();
    REQUIRE(session.bus().execute(SetVolumeCommand{"master", -3}).ok);
    refused("saveProject", "O arquivo deste projeto foi mudado por outro programa ou em outro computador. Para não "
                           "apagar essa mudança, nada foi salvo. Use Salvar como… para guardar a sua versão em outra "
                           "pasta.");
    CHECK(file.loadFileAsString() == theirs);
    session.chosen = toPath(session.child("Minha versão"));
    REQUIRE(session.save("saveProjectAs")["ok"].boolean());
    CHECK(session.saver->state() == ProjectState{"Minha versão", false, false});
    CHECK(file.loadFileAsString() == theirs);
    session.requireOpensAgain("Minha versão");
}

// The person closes the window. Counts how many times the app really went away.
struct Closing : Session
{
    int closed = 0;

    Closing()
    {
        openRoom();
    }
    void pressClose()
    {
        saver->leave([this] { ++closed; });
    }
    bool asking() const
    {
        return saver->state().asking;
    }
    Json answer(const char *choice, const std::function<void()> &meanwhile = [] {})
    {
        return save(Object{{"op", "answerSaveQuestion"}, {"answer", choice}}, meanwhile);
    }
    // The song goes into the queue at once, and its file is read later.
    void add(const char *name, int frames = rate)
    {
        const auto file = child("input").getChildFile(name);
        writeConstantWav(file, levelA, frames);
        room->add({file.getFullPathName().toStdString()});
    }
    void waitForSongs(std::size_t count, int timeoutMs = 10000)
    {
        REQUIRE(waitUntil(
            [&] {
                turn();
                return bus().snapshot().tracks.size() == count;
            },
            timeoutMs));
    }
};

// The longest path that the sound engine opens on Windows, in UTF-16 units. The storage goes beyond it, so without a
// check the project is saved and nobody hears it (#218).
constexpr std::size_t longestPath = 259;
// The longest name that a project makes in its folder: a song at another speed. The number at the end is only there
// when that name is taken, and two digits are more than enough.
const std::string longestFile =
    "/cache/velocidade/deejai-stretch-" + std::string(32, '0') + "-" + std::string(32, '0') + "-99.wav";
const std::size_t longestFolder = longestPath - longestFile.size();

#if defined(_WIN32)
// Why the app refuses these folders. When this test fails because the songs play, it no longer has to.
TEST_CASE_METHOD(TwoSpeeds, "A project in a folder that is too long opens, but its songs are silent", "[longPath]")
{
    const auto ready = [&](TwoSpeeds &session) {
        return waitUntil(
            [&] {
                session.jobs->pump();
                return session.stretches->find(faster, speed) != nullptr;
            },
            preparationMs);
    };
    REQUIRE(ready(*this));
    // One unit too many for the song at another speed, which has the longer name, or too many for both.
    const bool onlyFaster = GENERATE(true, false);
    const auto name = std::string("/cache/velocidade/") + stretches->find(faster, speed)->path.filename().string();
    const auto target = folderOf(onlyFaster ? longestPath - name.size() + 1 : 230);
    // Straight to the storage, which takes any folder.
    REQUIRE(project->saveProjectAs(target).ok);
    // Where the project already is, it can always be saved.
    CHECK(save("saveProject")["ok"].boolean());
    const auto expected = bus().snapshot();

    TwoSpeeds another(*this, target);
    CHECK(another.bus().snapshot() == expected);
    REQUIRE(ready(another));
    if (onlyFaster)
    {
        another.play();
        CHECK_FALSE(waitUntil(
            [&] {
                another.listen();
                return another.entry.has_value();
            },
            1500));
        return;
    }
    another.transport(Object{{"op", "seek"}, {"sample", rate}});
    another.transport(Object{{"op", "play"}});
    CHECK_FALSE(waitUntil([&] { return another.deliver().getMagnitude(0, block) > 0; }, 1500));
}

// Saves in a folder that is too long, and checks that nothing happened.
void requireTooLong(Session &session, const char *op, const fs::path &target)
{
    INFO(op << " in a folder of " << target.u16string().size());
    const auto state = session.saver->state();
    const auto files = session.project->files().directory();
    const auto before = session.filesIn("project");
    const bool existed = fs::exists(target);
    session.chosen = target;
    const auto answer = session.save(op);
    INFO(encode(answer));
    REQUIRE_FALSE(answer["ok"].boolean());
    CHECK(answer["error"]["code"].str() == "SaveFailed");
    CHECK(answer["error"]["message"].str() == "O caminho desta pasta é longo demais. Escolha um lugar mais curto.");
    CHECK(session.saver->state() == state);
    CHECK(session.project->files().directory() == files);
    CHECK(session.filesIn("project") == before);
    CHECK(fs::exists(target) == existed);
    CHECK((!existed || fs::is_empty(target)));
}

TEST_CASE("A folder that is too long is refused before anything is made there", "[longPath]")
{
    Session session;
    session.import("a.wav", levelA, rate);
    session.finishJobs();
    requireTooLong(session, "saveProject", session.folderOf(longestFolder + 1));
    requireTooLong(session, "saveProjectAs", session.folderOf(230));
    // The person may have made the folder, and it stays there.
    REQUIRE(fs::create_directory(session.folderOf(longestFolder + 1)));
    requireTooLong(session, "saveProject", session.folderOf(longestFolder + 1));
    CHECK(session.saver->state() == ProjectState{{}, true, false});

    session.chosen = toPath(session.child("Fim de tarde"));
    REQUIRE(session.save("saveProject")["ok"].boolean());
    REQUIRE(session.bus().execute(SetVolumeCommand{"master", -3}).ok);
    requireTooLong(session, "saveProjectAs", session.folderOf(longestFolder + 1));
    CHECK(session.saver->state() == ProjectState{"Fim de tarde", true, false});
    REQUIRE(session.save("saveProject")["ok"].boolean());
}

TEST_CASE("The songs of a project count with the names that they have, but only for another folder", "[longPath]")
{
    Session session;
    session.import("a.wav", levelA, rate);
    session.finishJobs();
    const auto here = session.folderOf(longestFolder);
    session.chosen = here;
    REQUIRE(session.save("saveProject")["ok"].boolean());

    // The app never gives a name like this one, but another program can. The project can still be saved where it is.
    const auto name = "media/" + std::string(130, 'n') + ".wav";
    std::error_code error;
    REQUIRE(storage::copyFileLong(toPath(session.child("input/a.wav")), here / name, error));
    REQUIRE(session.bus().execute(ImportMediaCommand{generateId(), name, "", rate}).ok);
    REQUIRE(session.save("saveProject")["ok"].boolean());

    const auto longest = longestPath - name.size() - 1;
    REQUIRE(longest < longestFolder);
    requireTooLong(session, "saveProjectAs", session.folderOf(longest + 1));
    session.chosen = session.folderOf(longest);
    REQUIRE(session.save("saveProjectAs")["ok"].boolean());
}

TEST_CASE_METHOD(TwoSpeeds, "A folder at the limit takes all that a project makes there, and plays", "[longPath]")
{
    const auto target = folderOf(longestFolder);
    chosen = target;
    REQUIRE(save("saveProject")["ok"].boolean());

    // Whatever comes later has to fit too, no matter what the file of the song was called.
    const auto added =
        song(juce::String::fromUTF8("Canção 🎧 ") + juce::String::repeatedString("n", 130) + ".wav", 1, 550);
    place(added, 60, 0.97, seconds * rate);
    later = std::chrono::minutes(2);
    REQUIRE(waitUntil(
        [&] {
            jobs->pump();
            saver->update();
            return stretches->find(faster, speed) && stretches->find(added, 0.97) && fs::exists(target / "backups");
        },
        preparationMs));
    REQUIRE(save("saveProject")["ok"].boolean());
    CHECK(asked == 1);
    finishJobs();

    std::size_t longest = 0;
    for (const auto &file : fs::recursive_directory_iterator(target))
        longest = std::max(longest, file.path().u16string().size());
    // No name was taken here, so none has the number.
    CHECK(longest + std::string("-99").size() == longestPath);
    CHECK(longestTemporary > target.u16string().size());
    CHECK(longestTemporary <= longestPath);

    TwoSpeeds another(*this, target);
    another.play();
    another.listenUntilItEnters();
}
#else
TEST_CASE_METHOD(TwoSpeeds, "Only Windows refuses a folder that is too long", "[longPath]")
{
    const auto target = folderOf(230);
    REQUIRE(target.u16string().size() > longestFolder);
    chosen = target;
    REQUIRE(save("saveProject")["ok"].boolean());
    TwoSpeeds another(*this, target);
    another.play();
    another.listenUntilItEnters();
}
#endif

TEST_CASE("Closing only asks when something would be lost, and an empty mix is nothing to lose", "[close]")
{
    Closing session;
    const auto asks = [&] {
        const auto before = session.closed;
        session.pressClose();
        const bool asking = session.asking();
        CHECK(session.closed == before + (asking ? 0 : 1));
        if (asking)
            session.answer("cancel");
        CHECK_FALSE(session.asking());
        return asking;
    };
    CHECK_FALSE(asks());

    // Also before the file is read.
    session.add("a.wav");
    CHECK(asks());
    session.waitForSongs(1);
    CHECK(asks());
    REQUIRE(session.ok(Object{{"op", "undo"}})["ok"].boolean());
    session.waitForSongs(0);
    CHECK(session.saver->state() == ProjectState{});
    CHECK_FALSE(asks());

    REQUIRE(session.ok(Object{{"op", "redo"}})["ok"].boolean());
    session.waitForSongs(1);
    CHECK(asks());
    session.chosen = toPath(session.child("Fim de tarde"));
    REQUIRE(session.save("saveProject")["ok"].boolean());
    CHECK_FALSE(asks());
    // The folder still has the song, so taking it out is a change like any other.
    REQUIRE(session.ok(Object{{"op", "undo"}})["ok"].boolean());
    session.waitForSongs(0);
    CHECK(asks());
}

TEST_CASE("The app only closes after the answer, and it stays open when the mix was not saved", "[close]")
{
    Closing session;
    session.add("a.wav");
    session.waitForSongs(1);
    session.finishJobs();
    const auto before = session.filesIn("project");
    const auto staysOpen = [&] {
        session.turn();
        CHECK_FALSE(session.asking());
        CHECK(session.closed == 0);
        CHECK(session.filesIn("project") == before);
        CHECK(session.saver->state() == ProjectState{{}, true, false});
    };
    const auto press = [&] {
        session.pressClose();
        CHECK(session.closed == 0);
        REQUIRE(session.asking());
    };

    // The page hears the question without asking, and later that it is gone. A second click on the X changes nothing.
    press();
    press();
    session.turn();
    const auto told = [&] { return session.roomEvents.back()["project"].has("asking"); };
    CHECK(told());
    CHECK(session.answer("cancel")["cancelled"].boolean());
    staysOpen();
    CHECK_FALSE(told());
    // A late click finds no question.
    CHECK(session.answer("discard")["cancelled"].boolean());
    staysOpen();

    SECTION("Without saving")
    {
        press();
        CHECK(session.answer("discard")["ok"].boolean());
        CHECK(session.closed == 1);
        CHECK(session.asked == 0);
        CHECK(session.filesIn("project") == before);
    }
    SECTION("Saving")
    {
        // The person gave up when the app asked where.
        press();
        CHECK(session.answer("save")["cancelled"].boolean());
        CHECK(session.asked == 1);
        staysOpen();

        session.chosen = toPath(session.child("Fim de tarde"));
        session.diskFull = true;
        press();
        const auto failed = session.answer("save");
        INFO(encode(failed));
        REQUIRE_FALSE(failed["ok"].boolean());
        CHECK(failed["error"]["code"].str() == "SaveFailed");
        CHECK(failed["error"]["message"].str() == "Não deu para salvar nesta pasta. Confira se há espaço no disco e se "
                                                  "você pode gravar nela, ou escolha outro lugar.");
        staysOpen();

        session.diskFull = false;
        session.holdCopy = true;
        press();
        const auto saved = session.answer("save", [&] {
            // The question goes away at once, and the app is still there while it copies the songs.
            CHECK_FALSE(session.asking());
            CHECK(session.closed == 0);
            if (!session.copying || !session.holdCopy)
                return;
            // Saving means keeping everything, also what changes in the meantime.
            REQUIRE(session.bus().execute(SetVolumeCommand{"master", -3}).ok);
            session.holdCopy = false;
        });
        INFO(encode(saved));
        REQUIRE(saved["ok"].boolean());
        CHECK(waitUntil([&] {
            session.turn();
            return session.closed == 1;
        }));
        session.requireOpensAgain("Fim de tarde");
    }
}

TEST_CASE("Closing during a save waits for it, and only asks if something is still not saved", "[close]")
{
    enum class End
    {
        Whole,
        ChangedMeanwhile,
        Failed,
    };
    const auto end = GENERATE(End::Whole, End::ChangedMeanwhile, End::Failed);
    CAPTURE(end);
    Closing session;
    session.add("a.wav");
    session.waitForSongs(1);
    session.chosen = toPath(session.child("Fim de tarde"));
    session.diskFull = end == End::Failed;
    session.holdCopy = true;
    const auto saved = session.save("saveProject", [&] {
        if (!session.copying || !session.holdCopy)
            return;
        session.pressClose();
        CHECK_FALSE(session.asking());
        CHECK(session.closed == 0);
        if (end == End::ChangedMeanwhile)
            REQUIRE(session.bus().execute(SetVolumeCommand{"master", -3}).ok);
        session.holdCopy = false;
    });
    CHECK(saved["ok"].boolean() == (end != End::Failed));
    session.turn();
    CHECK(session.asking() == (end != End::Whole));
    CHECK(session.closed == (end == End::Whole ? 1 : 0));
    if (end == End::Whole)
        session.requireOpensAgain("Fim de tarde");
}

// Another project takes the place of the open one, in the same app and on the same page.
struct Changing : Closing
{
    // How many times the app asked about what was not saved, during the last change().
    int questions = 0;

    // Asks for another project and answers the question, if it comes. The music goes on meanwhile.
    Json change(const char *op, const char *choice = "cancel")
    {
        questions = 0;
        return save(Object{{"op", op}}, [&] {
            turn();
            listen();
            if (!asking())
                return;
            ++questions;
            answer(choice, [&] { listen(); });
        });
    }
    void turns(int count)
    {
        for (int i = 0; i < count; ++i)
            turn();
    }
    // Plays from a second of the mix on, and leaves in `heard` only what comes afterwards.
    void playFrom(int second)
    {
        transport(Object{{"op", "seek"}, {"sample", second * rate}});
        ok(Object{{"op", "room"}, {"action", Object{{"kind", "play"}}}});
        REQUIRE(waitUntil([&] {
            turn();
            return deliver().getMagnitude(0, block) > 0.01f;
        }));
        for (int i = 0; i < 4; ++i)
            deliver();
        heard.clear();
    }
    // At this level without a gap, until now and a little longer.
    bool heardOnly(float level)
    {
        for (int i = 0; i < 20; ++i)
            listen();
        return std::ranges::all_of(heard, [&](float sample) { return std::abs(sample - level) < 0.01f; });
    }
    // A saved mix with one song, by somebody else.
    void saveAnother(const char *name)
    {
        saveAnother(toPath(child(name)), generateId());
    }
    void saveAnother(const fs::path &target, const std::string &file)
    {
        ProjectSession other;
        REQUIRE(other.createProject(target, {generateId()}).ok);
        const auto media = generateId(), track = generateId(), clip = generateId(), entry = generateId();
        const auto path = "media/" + file + ".wav";
        writeConstantWav(child("input/b.wav"), levelB, 20 * rate);
        std::error_code error;
        REQUIRE(storage::copyFileLong(toPath(child("input/b.wav")), target / path, error));
        REQUIRE(other.bus()
                    .executeGroup("Song",
                                  {ImportMediaCommand{media, path, std::string(64, '0'), 20 * rate},
                                   AddTrackCommand{track, "b"}, CreateClipCommand{clip, track, media, 0, 0, 20 * rate},
                                   AddToQueueCommand{entry, "b.wav"}, LinkQueueEntryCommand{entry, media, clip}})
                    .ok);
        REQUIRE(other.saveProject().ok);
    }

    using Answers = std::shared_ptr<std::vector<Json>>;
    // Does not wait. The answers appear in the list, and there may never be more than one.
    Answers request(const char *op)
    {
        auto answers = std::make_shared<std::vector<Json>>();
        handleRequest(bus(), encode(Object{{"op", op}}), services,
                      [answers](const std::string &text) { answers->push_back(parse(text)); });
        return answers;
    }
    enum class Stage
    {
        Choosing,
        Reading,
        Asking,
        FadingOut
    };
    // Goes this far in opening "Outra" over a mix that was never saved, which plays.
    Answers openUntil(Stage stage)
    {
        saveAnother("Outra");
        add("a.wav", 20 * rate);
        waitForSongs(1);
        finishJobs();
        playFrom(1);
        toOpen = toPath(child("Outra"));
        holdChoice = stage == Stage::Choosing;
        auto answers = request("openProject");
        if (stage == Stage::Asking || stage == Stage::FadingOut)
            REQUIRE(waitUntil([&] {
                turn();
                return asking();
            }));
        if (stage == Stage::FadingOut)
            REQUIRE(answer("discard")["ok"].boolean());
        REQUIRE(answers->empty());
        return answers;
    }

    struct Versions
    {
        ProjectSnapshot saved, copy;
        juce::File savedFile, copyFile;
        juce::String savedText, copyText;
    };
    // A mix by somebody else, saved two hours ago, with a copy from an hour later that sounds at half the volume.
    Versions saveAnotherWithNewerCopy(const char *name)
    {
        saveAnother(name);
        Versions made;
        made.savedFile = child(name).getChildFile("projeto.json");
        made.copyFile = child(name).getChildFile("backups/autosave-20261226-004000-000.json");
        made.savedText = made.savedFile.loadFileAsString();
        {
            ProjectSession other;
            REQUIRE(other.openProject(toPath(child(name))).ok);
            made.saved = other.bus().snapshot();
            REQUIRE(other.bus().execute(SetVolumeCommand{"master", 20 * std::log10(0.5)}).ok);
            made.copy = other.bus().snapshot();
            REQUIRE(other.saveProject().ok);
        }
        made.copyText = made.savedFile.loadFileAsString();
        REQUIRE(made.copyFile.create());
        REQUIRE(made.copyFile.replaceWithText(made.copyText, false, false, "\n"));
        REQUIRE(made.savedFile.replaceWithText(made.savedText, false, false, "\n"));
        const auto now = juce::Time::getCurrentTime();
        REQUIRE(made.savedFile.setLastModificationTime(now - juce::RelativeTime::hours(2)));
        REQUIRE(made.copyFile.setLastModificationTime(now - juce::RelativeTime::hours(1)));
        return made;
    }
    // Asks to open the project in `toOpen`, lets the open mix go without saving, and stops at the choice of a version.
    Answers openUntilOffer()
    {
        auto answers = request("openProject");
        REQUIRE(waitUntil([&] {
            turn();
            listen();
            if (asking())
            {
                // One question at a time, and this one comes first.
                CHECK_FALSE(saver->state().offer);
                REQUIRE(answer("discard")["ok"].boolean());
            }
            return saver->state().offer || !answers->empty();
        }));
        INFO("openProject ended without offering the automatic copy: " << (answers->empty() ? ""
                                                                                            : encode((*answers)[0])));
        REQUIRE(saver->state().offer);
        CHECK(answers->empty());
        return answers;
    }
    Json chooseVersion(const std::string &version)
    {
        return ok(Object{{"op", "answerProjectOffer"}, {"id", saver->state().offer.value().id}, {"answer", version}});
    }
    Json endOf(const Answers &answers)
    {
        REQUIRE(waitUntil([&] {
            turn();
            listen();
            return !answers->empty();
        }));
        REQUIRE(answers->size() == 1);
        return (*answers)[0];
    }

    // For the mix of three songs, where each of them and each change between two are heard.
    void addTones(std::initializer_list<double> tones)
    {
        for (const auto hz : tones)
        {
            juce::AudioBuffer<float> audio(2, 8 * rate);
            for (int i = 0; i < audio.getNumSamples(); ++i)
                for (int ch = 0; ch < 2; ++ch)
                    audio.setSample(ch, i, float(0.1 * std::sin(2 * std::numbers::pi * hz * i / rate)));
            const auto file = child("input").getChildFile(juce::String(hz) + ".wav");
            writeWav(file, audio);
            room->add({file.getFullPathName().toStdString()});
        }
    }
    std::vector<float> hearEverySecond()
    {
        std::vector<float> all;
        for (int second = 0; second < 18; ++second)
        {
            transport(Object{{"op", "seek"}, {"sample", second * rate}});
            // The first block after a seek carries the 4 ms transition.
            deliver();
            const auto audio = deliver();
            all.insert(all.end(), audio.getReadPointer(0), audio.getReadPointer(0) + block);
        }
        // A song at another speed is only kept ready until it plays, and whoever listens again needs it.
        transport(Object{{"op", "seek"}, {"sample", 0}});
        return all;
    }
    // What the bars of the visualizer show for each song.
    std::string spectra()
    {
        Array all;
        for (const auto &song : bus().snapshot().media)
            REQUIRE(waitUntil([&] {
                turn();
                auto spectrum = ok(Object{{"op", "readSpectrum"},
                                          {"mediaId", song.id},
                                          {"range", Object{{"startSample", 0}, {"endSample", 8 * rate}}}})["spectrum"];
                if (spectrum["state"].str() == "pending")
                    return false;
                REQUIRE(spectrum["state"].str() == "ready");
                all.push_back(std::move(spectrum));
                return true;
            }));
        return encode(all);
    }
};

TEST_CASE("A saved mix opens over the one that plays, just as it was, also after its folder moved", "[open]")
{
    Changing session;
    session.addTones({330, 440, 550});
    session.waitForSongs(3);
    // The second song plays faster, so its file has to be prepared.
    const auto media = session.bus().snapshot().queue[1].mediaId.value();
    const auto clip = session.bus().snapshot().queue[1].clipId.value();
    REQUIRE(session.bus().execute(SetClipSpeedCommand{clip, 1.04}).ok);
    REQUIRE(waitUntil(
        [&] {
            session.turn();
            return session.stretches->find(media, 1.04) != nullptr;
        },
        30000));
    session.finishJobs();
    session.turns(5);
    const auto mix = session.room->state();
    REQUIRE(mix.queue.size() == 2);
    session.playFrom(0);
    std::vector<float> sound;
    // Tracktion opens the files in another thread, and until then they are silent.
    REQUIRE(waitUntil([&] {
        auto again = session.hearEverySecond();
        for (auto second = again.begin(); second != again.end(); second += block)
            if (std::all_of(second, second + block, [](float sample) { return std::abs(sample) < 0.01f; }))
                return false;
        return std::exchange(sound, std::move(again)) == sound;
    }));
    const auto bars = session.spectra();
    session.ok(Object{{"op", "stop"}});
    session.chosen = toPath(session.child("Fim de tarde"));
    REQUIRE(session.save("saveProject")["ok"].boolean());
    const auto saved = session.bus().snapshot();

    session.startAgain();
    REQUIRE(session.child("Fim de tarde").moveFileTo(session.child("Praia")));
    // The first song of this one already played, and the second one is playing.
    session.add("a.wav", 20 * rate);
    session.add("b.wav", 20 * rate);
    session.waitForSongs(2);
    session.playFrom(21);
    session.turn();
    REQUIRE(session.room->state().played.size() == 1);

    session.toOpen = toPath(session.child("Praia"));
    const auto opened = session.change("openProject", "discard");
    INFO(encode(opened));
    REQUIRE(opened["ok"].boolean());
    // Each song is analyzed again, and the queue shows how that ended, as it did when `mix` was taken.
    session.finishJobs();
    session.turns(5);
    CHECK(session.bus().snapshot() == saved);
    CHECK(session.saver->state() == ProjectState{"Praia", false, false});
    const auto now = session.room->state();
    CHECK(now.playback == mix.playback);
    CHECK(now.queue == mix.queue);
    CHECK(now.played.empty());
    CHECK(now.notices.empty());
    // What was undone or done in the other mix stays there.
    CHECK_FALSE(session.bus().canUndo());
    CHECK_FALSE(session.bus().canRedo());
    CHECK(now.blocked.undo.has_value());

    CHECK(session.spectra() == bars);
    session.playFrom(0);
    CHECK(waitUntil(
        [&] {
            session.jobs->pump();
            const auto again = session.hearEverySecond();
            return std::ranges::equal(again, sound, [](float a, float b) { return std::abs(a - b) < 0.00001f; });
        },
        30000));

    // The page ignores a revision of the same project that it already passed.
    const auto last = session.bus().revision();
    REQUIRE(session.change("newProject")["ok"].boolean());
    REQUIRE(session.change("openProject")["ok"].boolean());
    CHECK(session.bus().snapshot() == saved);
    CHECK(session.bus().revision() > last);
}

TEST_CASE("The music fades out before the projects change, and the new one waits at its start", "[open]")
{
    const auto *op = GENERATE("newProject", "openProject");
    CAPTURE(op);
    Changing session;
    session.saveAnother("Outra");
    session.toOpen = toPath(session.child("Outra"));
    session.add("a.wav", 20 * rate);
    session.waitForSongs(1);
    session.playFrom(1);
    const auto changed = session.change(op, "discard");
    INFO(encode(changed));
    REQUIRE(changed["ok"].boolean());
    for (int i = 0; i < 20; ++i)
    {
        session.turn();
        session.listen();
    }

    const auto &heard = session.heard;
    REQUIRE(std::abs(heard.front() - levelA) < 0.01f);
    float step = 0;
    for (std::size_t i = 1; i < heard.size(); ++i)
        step = std::max(step, std::abs(heard[i] - heard[i - 1]));
    // The song is a flat line, so a click is the only thing that could jump. The fade of 4 ms goes down 0.003 at a
    // time.
    CHECK(step < 0.01f);
    // The device still has this much to play when it closes, and that is silence already.
    const auto inside = static_cast<std::size_t>(session.devices->device().getOutputLatencyInSamples());
    REQUIRE(session.heardBefore > inside);
    CHECK(std::ranges::all_of(heard.begin() + std::ptrdiff_t(session.heardBefore - inside), heard.end(),
                              [](float sample) { return sample == 0; }));

    const auto status = session.transport(Object{{"op", "readTransport"}});
    CHECK(status["state"].str() == "stopped");
    CHECK(status["sample"].number() == 0);
    CHECK(status["output"].str() == "ready");
    // The page hears of it without asking, and nothing there is from before.
    const auto &told = session.roomEvents.back();
    INFO(encode(told));
    CHECK(told["queue"].array().empty());
    CHECK(told["notices"].array().empty());
    CHECK_FALSE(told.has("played"));
    if (std::string(op) == "newProject")
    {
        CHECK_FALSE(told.has("playback"));
        CHECK_FALSE(told["project"].has("name"));
        CHECK(session.bus().snapshot().media.empty());
        return;
    }
    CHECK(told["playback"]["song"]["name"].str() == "b");
    CHECK(told["playback"]["state"].str() == "stopped");
    CHECK(told["project"]["name"].str() == "Outra");
    session.playFrom(0);
    CHECK(session.heardOnly(levelB));
}

TEST_CASE("A project that does not open says why, and the music goes on as if nobody had asked", "[open]")
{
    Changing session;
    session.saveAnother("Outra");
    const auto text = session.child("Outra/projeto.json").loadFileAsString();
    session.add("a.wav", 60 * rate);
    session.waitForSongs(1);
    session.finishJobs();
    session.chosen = toPath(session.child("Fim de tarde"));
    REQUIRE(session.save("saveProject")["ok"].boolean());
    // Not saved, but there is nothing to ask while no other project can take its place.
    REQUIRE(session.bus().execute(AddTrackCommand{generateId(), "Voz"}).ok);
    session.turn();
    const auto project = session.bus().snapshot();
    const auto screen = session.room->state();
    session.playFrom(1);

    const auto goesOn = [&] {
        CHECK(session.questions == 0);
        CHECK(session.heardOnly(levelA));
        CHECK(session.transport(Object{{"op", "readTransport"}})["state"].str() == "playing");
        CHECK(session.bus().snapshot() == project);
        CHECK(session.bus().canUndo());
        CHECK(session.saver->state() == ProjectState{"Fim de tarde", true, false});
        CHECK(session.room->state().queue == screen.queue);
        CHECK(session.room->state().notices.empty());
        session.heard.clear();
    };
    const auto refused = [&](const char *name, const std::string &message) {
        CAPTURE(name);
        const auto files = session.filesIn(name);
        session.toOpen = toPath(session.child(name));
        const auto answer = session.change("openProject");
        INFO(encode(answer));
        REQUIRE_FALSE(answer["ok"].boolean());
        CHECK(answer["error"]["code"].str() == "OpenFailed");
        CHECK(answer["error"]["message"].str() == message);
        CHECK(session.filesIn(name) == files);
        goesOn();
    };
    const auto folder = [&](const char *name, const juce::String &content) {
        REQUIRE(session.child(name).createDirectory());
        REQUIRE(session.child(name).getChildFile("projeto.json").replaceWithText(content));
        return name;
    };

    // The person gave up.
    const auto gaveUp = session.change("openProject");
    CHECK((gaveUp["ok"].boolean() && gaveUp["cancelled"].boolean()));
    goesOn();

    const std::string noProject = "Esta pasta não tem um projeto do deejAi.";
    REQUIRE(session.child("Fotos/praia.txt").create());
    refused("Fotos", noProject);
    refused("Sumiu", noProject);

    // projeto.json is the last file of a save. Without it, the songs have only ids for names (#603).
    const std::string unfinished = "Esta mixagem não terminou de ser salva: falta o arquivo que guarda os nomes e a "
                                   "ordem das músicas. Abra a mixagem original e salve de novo em outra pasta. Se o "
                                   "deejAi fechou no meio, abra o programa de novo e aceite recuperar a mixagem.";
    REQUIRE(session.child("Pela metade/media").getChildFile(juce::String(generateId()) + ".wav").create());
    refused("Pela metade", unfinished);
    REQUIRE(session.child("Na primeira/media/.deejai-media-0123456789abcdef0123456789abcdef.tmp").create());
    refused("Na primeira", unfinished);
    // Anyone can have a folder with this name.
    REQUIRE(session.child("Outro programa/media/praia.wav").create());
    refused("Outro programa", noProject);

    const std::string damaged = "O arquivo deste projeto está estragado.";
    refused(folder("Vazio", ""), damaged);
    refused(folder("Cortado", text.substring(0, text.length() / 2)), damaged);
    refused(folder("De outro programa", "{\"formatVersion\":1,\"songs\":[]}"), damaged);

    auto newer = parse(text.toStdString()).object();
    newer["formatVersion"] = 99;
    // Nobody can read a file that is a folder, just as when the disk is out of reach.
    REQUIRE(session.child("Sem acesso/projeto.json").createDirectory());
    refused("Sem acesso", "Não deu para ler esta pasta.");

    refused(folder("Do futuro", juce::String::fromUTF8(encode(newer).c_str())),
            "Este projeto é de uma versão mais nova. Atualize o deejAi.");

    ProjectSession another;
    REQUIRE(another.openProject(toPath(session.child("Outra"))).ok);
    refused("Outra", "Este projeto está aberto em outra janela do deejAi.");
    refused("Fim de tarde", "Este projeto já está aberto.");
}

TEST_CASE("What is not saved is asked about before the projects change, and staying changes nothing", "[open]")
{
    const auto *op = GENERATE("newProject", "openProject");
    CAPTURE(op);
    Changing session;
    session.saveAnother("Outra");
    session.toOpen = toPath(session.child("Outra"));
    session.add("a.wav", 60 * rate);
    session.waitForSongs(1);
    session.finishJobs();
    const auto project = session.bus().snapshot();
    const auto files = session.filesIn("project");
    session.playFrom(1);

    // The second time, the person wants to save and then gives up on the place.
    for (const auto *choice : {"cancel", "save"})
    {
        CAPTURE(choice);
        const auto stayed = session.change(op, choice);
        INFO(encode(stayed));
        REQUIRE(stayed["ok"].boolean());
        CHECK(stayed["cancelled"].boolean());
        CHECK(session.questions == 1);
        CHECK(session.heardOnly(levelA));
        CHECK(session.transport(Object{{"op", "readTransport"}})["state"].str() == "playing");
        CHECK(session.bus().snapshot() == project);
        CHECK(session.saver->state() == ProjectState{{}, true, false});
    }

    const bool saves = GENERATE(true, false);
    CAPTURE(saves);
    session.chosen = toPath(session.child("Fim de tarde"));
    const auto changed = session.change(op, saves ? "save" : "discard");
    INFO(encode(changed));
    REQUIRE(changed["ok"].boolean());
    CHECK_FALSE(changed.has("cancelled"));
    CHECK(session.questions == 1);
    CHECK(session.bus().snapshot().id != project.id);
    CHECK_FALSE(session.saver->state().unsaved);
    // Deleting the songs from before the first save is up to SessionFolder, like when the app closes.
    CHECK(session.filesIn("project") == files);
    CHECK(session.child("Fim de tarde").exists() == saves);
    if (saves)
    {
        ProjectSession another;
        const auto opened = another.openProject(toPath(session.child("Fim de tarde")));
        REQUIRE(opened.ok);
        CHECK(opened.missingMedia.empty());
        CHECK(another.bus().snapshot() == project);
    }
    // Now there is nothing to lose.
    REQUIRE(session.change("newProject")["ok"].boolean());
    CHECK(session.questions == 0);
}

TEST_CASE("Nothing that the old project had under way reaches the new one, and nobody waits for it", "[open]")
{
    const auto *op = GENERATE("newProject", "openProject");
    CAPTURE(op);
    Changing session;
    session.saveAnother("Outra");
    session.toOpen = toPath(session.child("Outra"));
    session.add("a.wav");
    session.waitForSongs(1);
    session.chosen = toPath(session.child("Fim de tarde"));
    REQUIRE(session.save("saveProject")["ok"].boolean());
    const auto old = session.bus().snapshot().media[0].id;
    // A song is being read, a folder is being searched, and the automatic copy is on its way.
    session.holdReading = session.slowDisk = true;
    session.add("late.wav");
    std::function<void(std::optional<std::vector<std::string>>)> found;
    session.services.chooseSongs = [&](BridgeServices::SongSource, auto done) { found = std::move(done); };
    std::optional<Json> search;
    handleRequest(session.bus(), encode(ask("addFolder")), session.services,
                  [&](const std::string &text) { search = parse(text); });
    REQUIRE(found);
    session.turn();
    REQUIRE(session.saver->state().unsaved);

    const auto changed = session.change(op, "discard");
    INFO(encode(changed));
    REQUIRE(changed["ok"].boolean());
    // The slow disk did not keep the person waiting.
    CHECK(session.holdReading);
    // The page would wait forever for the songs of the folder.
    REQUIRE(search);
    CHECK((*search)["cancelled"].boolean());

    const auto project = session.bus().snapshot();
    const auto state = session.saver->state();
    const auto copies = session.filesIn("Fim de tarde/backups").size();
    found(std::vector{session.child("input/a.wav").getFullPathName().toStdString()});
    session.later = std::chrono::minutes(10);
    session.holdReading = false;
    session.finishJobs();
    session.turns(20);
    CHECK(session.bus().snapshot() == project);
    CHECK(session.saver->state() == state);
    CHECK_FALSE(session.bus().canUndo());
    CHECK(session.room->state().notices.empty());
    CHECK(session.filesIn("Fim de tarde/backups").size() == copies);
    CHECK(session.filesIn("Outra/backups").isEmpty());
    CHECK(session.send(Object{{"op", "readAnalysis"}, {"mediaId", old}})["error"]["code"].str() == "NotFound");
}

TEST_CASE("The projects change one at a time, and each request gets one answer", "[open]")
{
    using Stage = Changing::Stage;
    const auto stage = GENERATE(Stage::Choosing, Stage::Reading, Stage::Asking, Stage::FadingOut);
    CAPTURE(int(stage));
    Changing session;
    const auto first = session.openUntil(stage);
    const auto project = session.bus().snapshot();
    std::vector<Changing::Answers> others{session.request("newProject"), session.request("openProject")};
    // The old mix is already on its way out, and there is nothing left to save.
    if (stage == Stage::FadingOut)
        others.push_back(session.request("saveProject"));
    for (const auto &other : others)
    {
        REQUIRE(other->size() == 1);
        CHECK((*other)[0]["cancelled"].boolean());
    }
    CHECK(session.asked == 0);
    CHECK(session.bus().snapshot() == project);

    if (stage == Stage::Choosing)
        session.choice(session.toOpen);
    REQUIRE(waitUntil([&] {
        session.turn();
        session.listen();
        if (session.asking())
            session.answer("discard");
        return !first->empty();
    }));
    session.turns(20);
    REQUIRE(first->size() == 1);
    INFO(encode((*first)[0]));
    CHECK((*first)[0]["ok"].boolean());
    CHECK_FALSE((*first)[0].has("cancelled"));
    for (const auto &other : others)
        CHECK(other->size() == 1);
    CHECK(session.saver->state() == ProjectState{"Outra", false, false});
    // The next one is welcome.
    session.holdChoice = false;
    REQUIRE(session.change("newProject")["ok"].boolean());
    CHECK(session.saver->state() == ProjectState{{}, false, false});
}

TEST_CASE("Closing the app takes the place of a change of projects, and still asks about the mix", "[open]")
{
    using Stage = Changing::Stage;
    const auto stage = GENERATE(Stage::Choosing, Stage::Reading, Stage::Asking, Stage::FadingOut);
    CAPTURE(int(stage));
    Changing session;
    const auto first = session.openUntil(stage);
    const auto project = session.bus().snapshot();
    session.pressClose();
    // The window for choosing is still open, and has to be closed first.
    if (stage == Stage::Choosing)
        session.choice(session.toOpen);
    if (stage == Stage::FadingOut)
    {
        // The person already let the old mix go, and the other one has nothing to lose.
        REQUIRE(waitUntil([&] {
            session.turn();
            session.listen();
            CHECK_FALSE(session.asking());
            return session.closed > 0;
        }));
        CHECK(session.closed == 1);
        REQUIRE(first->size() == 1);
        CHECK((*first)[0]["ok"].boolean());
        CHECK_FALSE((*first)[0].has("cancelled"));
        return;
    }
    REQUIRE(waitUntil([&] {
        session.turn();
        return session.asking() && !first->empty();
    }));
    // What was still being read arrives, and nobody wants it anymore.
    session.turns(20);
    REQUIRE(first->size() == 1);
    CHECK((*first)[0]["cancelled"].boolean());
    CHECK(session.closed == 0);
    CHECK(session.asking());
    CHECK(session.bus().snapshot() == project);
    session.chosen = toPath(session.child("Fim de tarde"));
    REQUIRE(session.answer("save")["ok"].boolean());
    CHECK(session.closed == 1);
    session.requireOpensAgain("Fim de tarde");
}

TEST_CASE("The app can end in the middle of a change of projects, and the other project stays whole", "[open]")
{
    using Stage = Changing::Stage;
    const auto stage = GENERATE(Stage::Choosing, Stage::Reading, Stage::Asking, Stage::FadingOut);
    CAPTURE(int(stage));
    Changing session;
    const auto first = session.openUntil(stage);
    const auto files = session.filesIn("Outra");
    session.close();
    // The window for choosing may only answer now.
    if (session.choice)
        session.choice(session.toOpen);
    session.project.reset();
    pump(50);
    CHECK(first->empty());
    CHECK(session.filesIn("Outra") == files);
    ProjectSession another;
    CHECK(another.openProject(*session.toOpen).ok);
}

TEST_CASE("Opening a project keeps the automatic copy that is newer than what was saved", "[open]")
{
    Changing session;
    session.saveAnother("Outra");
    // What is left when the app crashes before the person saves.
    const auto copy = session.child("Outra/backups/autosave-20200101-000000-000.json");
    const auto text = session.child("Outra/projeto.json").loadFileAsString().replace("\"b\"", "\"Mais nova\"");
    REQUIRE(text.contains("Mais nova"));
    REQUIRE(copy.create());
    REQUIRE(copy.replaceWithText(text, false, false, "\n"));
    REQUIRE(copy.setLastModificationTime(juce::Time::getCurrentTime() + juce::RelativeTime::hours(1)));
    session.toOpen = toPath(session.child("Outra"));
    const auto opened = session.openUntilOffer();
    session.chooseVersion("saved");
    REQUIRE(session.endOf(opened)["ok"].boolean());
    CHECK(session.bus().snapshot().tracks[0].name == "b");
    REQUIRE(session.project->newerBackup());
    CHECK(session.project->newerBackup()->path == toPath(copy));
    CHECK(session.filesIn("Outra/backups").size() == 1);

    // Going on with the project does not touch it either.
    REQUIRE(session.bus().execute(SetVolumeCommand{"master", -3}).ok);
    session.turn();
    session.later = std::chrono::minutes(10);
    REQUIRE(waitUntil([&] {
        session.turn();
        return session.filesIn("Outra/backups").size() == 2;
    }));
    REQUIRE(session.save("saveProject")["ok"].boolean());
    CHECK(copy.loadFileAsString() == text);
}

TEST_CASE("The person opens the automatic copy or the saved version, and loses neither", "[open][version]")
{
    const std::string chosen = GENERATE("copy", "saved");
    CAPTURE(chosen);
    Changing session;
    const auto versions = session.saveAnotherWithNewerCopy("Outra");
    const auto files = session.filesIn("Outra");
    session.add("a.wav", 60 * rate);
    session.waitForSongs(1);
    session.finishJobs();
    session.playFrom(1);
    const auto mix = session.bus().snapshot();
    session.toOpen = toPath(session.child("Outra"));

    const auto opening = session.openUntilOffer();
    // The page hears of it without asking, and the mix goes on as if nobody had asked.
    session.turn();
    CHECK(session.roomEvents.back()["project"].has("offer"));
    CHECK(session.heardOnly(levelA));
    CHECK(session.bus().snapshot() == mix);
    const auto offering = session.saver->state();
    CHECK_FALSE(offering.name.has_value());
    CHECK(offering.unsaved);
    CHECK_FALSE(offering.asking);
    CHECK(offering.offer->name == "Outra");
    const auto isTimeOf = [](const std::string &text, const juce::File &file) {
        INFO(text);
        CHECK(juce::String(text).endsWith("Z"));
        const auto apart = juce::Time::fromISO8601(juce::String(text)) - file.getLastModificationTime();
        // The text has no milliseconds.
        CHECK(std::abs(apart.inSeconds()) <= 1);
    };
    isTimeOf(offering.offer->copiedAt, versions.copyFile);
    isTimeOf(offering.offer->savedAt, versions.savedFile);
    CHECK(session.filesIn("Outra") == files);

    session.chooseVersion(chosen);
    // The second click of a double click.
    CHECK(session.ok(Object{{"op", "answerProjectOffer"}, {"id", offering.offer->id}, {"answer", "cancel"}})
              .has("cancelled"));
    const auto opened = session.endOf(opening);
    INFO(encode(opened));
    REQUIRE(opened["ok"].boolean());
    CHECK_FALSE(opened.has("cancelled"));
    session.turns(5);
    const bool isCopy = chosen == "copy";
    CHECK(session.bus().snapshot() == (isCopy ? versions.copy : versions.saved));
    // The copy is not saved yet, and the saved version is.
    CHECK(session.saver->state() == ProjectState{"Outra", isCopy, false});
    // Both are still on the disk.
    CHECK(versions.savedFile.loadFileAsString() == versions.savedText);
    CHECK(versions.copyFile.loadFileAsString() == versions.copyText);
    // The first mix faded out without a click, as in any other change of projects.
    float step = 0;
    for (std::size_t i = 1; i < session.heard.size(); ++i)
        step = std::max(step, std::abs(session.heard[i] - session.heard[i - 1]));
    CHECK(step < 0.01f);
    session.playFrom(0);
    CHECK(session.heardOnly(isCopy ? levelB / 2 : levelB));
    session.ok(Object{{"op", "stop"}});

    if (!isCopy)
    {
        // Until the person saves, the copy is still newer, so the app asks again.
        REQUIRE(session.change("newProject")["ok"].boolean());
        const auto again = session.openUntilOffer();
        CHECK(session.saver->state().offer->id != offering.offer->id);
        session.chooseVersion("saved");
        REQUIRE(session.endOf(again)["ok"].boolean());
        REQUIRE(session.bus().execute(AddTrackCommand{generateId(), "Voz"}).ok);
    }
    REQUIRE(session.save("saveProject")["ok"].boolean());
    const auto kept = session.bus().snapshot();
    REQUIRE(session.change("newProject")["ok"].boolean());
    const auto reopened = session.request("openProject");
    REQUIRE(session.endOf(reopened)["ok"].boolean());
    CHECK(session.bus().snapshot() == kept);
    CHECK(session.saver->state() == ProjectState{"Outra", false, false});
}

TEST_CASE("Without a good copy that is newer, the saved version opens and nobody asks", "[open][version]")
{
    const bool isDamaged = GENERATE(true, false);
    CAPTURE(isDamaged);
    Changing session;
    const auto versions = session.saveAnotherWithNewerCopy("Outra");
    if (isDamaged)
    {
        const auto when = versions.copyFile.getLastModificationTime();
        REQUIRE(versions.copyFile.replaceWithText(versions.copyText.substring(0, 200), false, false, "\n"));
        REQUIRE(versions.copyFile.setLastModificationTime(when));
    }
    else
        REQUIRE(versions.copyFile.setLastModificationTime(versions.savedFile.getLastModificationTime() -
                                                          juce::RelativeTime::hours(1)));
    const auto files = session.filesIn("Outra");
    const auto text = versions.copyFile.loadFileAsString();
    session.toOpen = toPath(session.child("Outra"));
    const auto opened = session.endOf(session.request("openProject"));
    INFO(encode(opened));
    REQUIRE(opened["ok"].boolean());
    CHECK(session.bus().snapshot() == versions.saved);
    CHECK(session.saver->state() == ProjectState{"Outra", false, false});
    CHECK(session.filesIn("Outra") == files);
    CHECK(versions.copyFile.loadFileAsString() == text);
}

TEST_CASE("The copy that was offered opens even if its file is lost before the click", "[open][version]")
{
    const bool isDeleted = GENERATE(true, false);
    CAPTURE(isDeleted);
    Changing session;
    const auto versions = session.saveAnotherWithNewerCopy("Outra");
    session.add("a.wav", 60 * rate);
    session.waitForSongs(1);
    session.finishJobs();
    session.playFrom(1);
    const auto mix = session.bus().snapshot();
    session.toOpen = toPath(session.child("Outra"));
    const auto opening = session.openUntilOffer();
    REQUIRE((isDeleted ? versions.copyFile.deleteFile() : versions.copyFile.replaceWithText("{")));
    const auto files = session.filesIn("Outra");
    CHECK(session.heardOnly(levelA));
    CHECK(session.bus().snapshot() == mix);

    // The app already read and checked it, so the person gets what they chose instead of a refusal.
    session.chooseVersion("copy");
    REQUIRE(session.endOf(opening)["ok"].boolean());
    CHECK(session.bus().snapshot() == versions.copy);
    CHECK(session.saver->state() == ProjectState{"Outra", true, false});
    CHECK(session.filesIn("Outra") == files);
    CHECK(versions.savedFile.loadFileAsString() == versions.savedText);
    REQUIRE(session.save("saveProject")["ok"].boolean());
    session.requireOpensAgain("Outra");
}

TEST_CASE("What changes while the person chooses a version is asked about before the projects change",
          "[open][version]")
{
    Changing session;
    const auto versions = session.saveAnotherWithNewerCopy("Outra");
    session.add("a.wav");
    session.waitForSongs(1);
    session.finishJobs();
    session.toOpen = toPath(session.child("Outra"));
    const auto opening = session.openUntilOffer();
    REQUIRE(session.bus().execute(AddTrackCommand{generateId(), "Voz"}).ok);
    session.chooseVersion("copy");
    CHECK(opening->empty());
    REQUIRE(session.asking());
    REQUIRE(session.answer("discard")["ok"].boolean());
    REQUIRE(session.endOf(opening)["ok"].boolean());
    CHECK(session.bus().snapshot() == versions.copy);
}

TEST_CASE("Giving up on the choice of a version keeps the open mix, also what the person said not to save",
          "[open][version]")
{
    Changing session;
    session.saveAnotherWithNewerCopy("Outra");
    session.add("a.wav", 60 * rate);
    session.waitForSongs(1);
    session.finishJobs();
    session.chosen = toPath(session.child("Fim de tarde"));
    REQUIRE(session.save("saveProject")["ok"].boolean());
    REQUIRE(session.bus().execute(AddTrackCommand{generateId(), "Voz"}).ok);
    makeBackup(session);
    const auto mix = session.bus().snapshot();
    const auto mine = session.filesIn("Fim de tarde"), others = session.filesIn("Outra");
    session.playFrom(1);
    session.toOpen = toPath(session.child("Outra"));

    const auto goesOn = [&] {
        CHECK_FALSE(session.saver->state().offer);
        CHECK(session.heardOnly(levelA));
        CHECK(session.transport(Object{{"op", "readTransport"}})["state"].str() == "playing");
        CHECK(session.bus().snapshot() == mix);
        CHECK(session.bus().canUndo());
        // The mix did not go away. If the app crashed now, its copy would have to be offered.
        CHECK(session.saver->state().unsaved);
        CHECK(session.filesIn("Fim de tarde") == mine);
        CHECK(session.filesIn("Outra") == others);
    };
    const auto opening = session.openUntilOffer();
    session.chooseVersion("cancel");
    CHECK(session.endOf(opening).has("cancelled"));
    goesOn();
    // The other folder is free again.
    CHECK(ProjectSession().openProject(*session.toOpen).ok);

    // Closing the app takes the place of the choice, which does not count as an answer, and asks about the mix again.
    const auto closing = session.openUntilOffer();
    session.pressClose();
    CHECK(session.endOf(closing).has("cancelled"));
    CHECK(session.asking());
    CHECK(session.closed == 0);
    CHECK(session.answer("cancel")["cancelled"].boolean());
    goesOn();
}

TEST_CASE("The copy of a mix is offered after a crash, but not after the person said not to save it", "[open][version]")
{
    enum class End
    {
        Crash,
        Closed,
        Changed
    };
    const auto end = GENERATE(End::Crash, End::Closed, End::Changed);
    CAPTURE(int(end));
    Changing session;
    session.add("a.wav");
    session.waitForSongs(1);
    session.finishJobs();
    session.toOpen = session.chosen = toPath(session.child("Fim de tarde"));
    REQUIRE(session.save("saveProject")["ok"].boolean());
    const auto saved = session.bus().snapshot();
    REQUIRE(session.bus().execute(AddTrackCommand{generateId(), "Voz"}).ok);
    makeBackup(session);
    const auto copied = session.bus().snapshot();
    if (end == End::Closed)
    {
        session.pressClose();
        REQUIRE(session.answer("discard")["ok"].boolean());
        REQUIRE(session.closed == 1);
    }
    if (end == End::Changed)
        REQUIRE(session.change("newProject", "discard")["ok"].boolean());
    else
        session.startAgain();

    if (end == End::Crash)
    {
        const auto opening = session.openUntilOffer();
        session.chooseVersion("copy");
        REQUIRE(session.endOf(opening)["ok"].boolean());
        CHECK(session.bus().snapshot() == copied);
        CHECK(session.saver->state().unsaved);
        return;
    }
    const auto opening = session.request("openProject");
    REQUIRE(session.endOf(opening)["ok"].boolean());
    CHECK(session.bus().snapshot() == saved);
    CHECK(session.saver->state() == ProjectState{"Fim de tarde", false, false});
    CHECK(session.child("Fim de tarde/backups").getNumberOfChildFiles(juce::File::findFiles, "autosave-*.json") == 1);
}

TEST_CASE("Discarding a session only declines copies written in that session and keeps earlier ones", "[open][version]")
{
    const bool failSecondCopy = GENERATE(false, true);
    CAPTURE(failSecondCopy);
    Changing session;
    const auto versions = session.saveAnotherWithNewerCopy("Outra");
    session.toOpen = toPath(session.child("Outra"));

    const auto opening = session.openUntilOffer();
    session.chooseVersion("saved");
    REQUIRE(session.endOf(opening)["ok"].boolean());
    REQUIRE(session.bus().snapshot() == versions.saved);

    REQUIRE(session.bus().execute(AddTrackCommand{generateId(), "Nova"}).ok);
    if (failSecondCopy)
    {
        session.failBackup = true;
        makeBackupIn(session, "Outra");
        REQUIRE(session.failedBackups == 1);
        session.failBackup = false;
    }
    else
    {
        makeBackupIn(session, "Outra");
    }

    const auto copyCountBeforeLeave =
        session.child("Outra/backups").getNumberOfChildFiles(juce::File::findFiles, "autosave-*.json");
    CHECK(copyCountBeforeLeave == (failSecondCopy ? 1 : 2));

    REQUIRE(session.change("newProject", "discard")["ok"].boolean());
    session.project->waitForPendingOperations();

    // C1 from the previous session must still be offered; C2 (if written) must not.
    const auto reopened = session.openUntilOffer();
    REQUIRE(session.saver->state().offer);
    CHECK(session.saver->state().offer->name == "Outra");
    const auto offeredCopyTime = juce::Time::fromISO8601(juce::String(session.saver->state().offer->copiedAt));
    CHECK(std::abs((offeredCopyTime - versions.copyFile.getLastModificationTime()).inSeconds()) <= 1);
    session.chooseVersion("copy");
    REQUIRE(session.endOf(reopened)["ok"].boolean());
    CHECK(session.bus().snapshot() == versions.copy);
}

TEST_CASE("Discarding an opened copy also declines older copies on disk", "[open][version]")
{
    Changing session;
    const auto versions = session.saveAnotherWithNewerCopy("Outra");
    const auto backupsDir = session.child("Outra/backups");
    const auto savedTime = versions.savedFile.getLastModificationTime();

    const auto c1File = backupsDir.getChildFile("autosave-20261220-100000-000.json");
    const auto c2File = backupsDir.getChildFile("autosave-20261220-100100-000.json");
    const auto c3File = backupsDir.getChildFile("autosave-20261220-100200-000.json");
    REQUIRE(versions.copyFile.deleteFile());
    REQUIRE(c1File.create());
    REQUIRE(c2File.create());
    REQUIRE(c3File.create());
    REQUIRE(c1File.replaceWithText(versions.copyText, false, false, "\n"));
    REQUIRE(c2File.replaceWithText(versions.copyText, false, false, "\n"));
    REQUIRE(c3File.replaceWithText(versions.copyText, false, false, "\n"));
    REQUIRE(c1File.setLastModificationTime(savedTime + juce::RelativeTime::minutes(1)));
    REQUIRE(c2File.setLastModificationTime(savedTime + juce::RelativeTime::minutes(2)));
    REQUIRE(c3File.setLastModificationTime(savedTime + juce::RelativeTime::minutes(3)));

    session.toOpen = toPath(session.child("Outra"));

    // Open C3 and discard without saving.
    const auto opening = session.openUntilOffer();
    session.chooseVersion("copy");
    REQUIRE(session.endOf(opening)["ok"].boolean());
    REQUIRE(session.change("newProject", "discard")["ok"].boolean());
    session.project->waitForPendingOperations();

    // Next open must not offer C2 or C1; it opens the saved version directly.
    const auto reopened = session.request("openProject");
    REQUIRE(session.endOf(reopened)["ok"].boolean());
    CHECK_FALSE(session.saver->state().offer.has_value());
    CHECK(session.bus().snapshot() == versions.saved);
    CHECK(session.saver->state() == ProjectState{"Outra", false, false});
}

TEST_CASE("Declining copies does not touch another project placed at the same path", "[open][version]")
{
    Changing session;
    session.add("a.wav");
    session.waitForSongs(1);
    session.finishJobs();
    const auto projectDir = session.child("Fim de tarde");
    const auto movedDir = session.child("Fim de tarde antigo");
    session.toOpen = session.chosen = toPath(projectDir);
    REQUIRE(session.save("saveProject")["ok"].boolean());
    REQUIRE(session.bus().execute(AddTrackCommand{generateId(), "Voz"}).ok);
    makeBackup(session);

    // Move the open project folder aside and put a different project at the original path.
    REQUIRE(projectDir.moveFileTo(movedDir));
    {
        ProjectSession other;
        REQUIRE(other.createProject(toPath(projectDir), {generateId(), "Outro", 48000, 120.0, {4, 4}}).ok);
    }
    const auto foreignDeclined = projectDir.getChildFile("backups/declined.txt");
    CHECK_FALSE(foreignDeclined.existsAsFile());

    session.project->declineCopies();
    session.project->waitForPendingOperations();

    CHECK_FALSE(foreignDeclined.existsAsFile());
}

TEST_CASE("Saving or saving as clears tracked session copies", "[open][version]")
{
    const bool useSaveAs = GENERATE(false, true);
    CAPTURE(useSaveAs);
    Changing session;
    session.add("a.wav");
    session.waitForSongs(1);
    session.finishJobs();
    const auto originalDir = session.child("Fim de tarde");
    session.chosen = toPath(originalDir);
    REQUIRE(session.save("saveProject")["ok"].boolean());

    REQUIRE(session.bus().execute(AddTrackCommand{generateId(), "Voz"}).ok);
    makeBackup(session);

    const auto activeDir = useSaveAs ? session.child("Copia salva") : originalDir;
    if (useSaveAs)
    {
        session.chosen = toPath(activeDir);
        REQUIRE(session.save("saveProjectAs")["ok"].boolean());
    }
    else
    {
        REQUIRE(session.save("saveProject")["ok"].boolean());
    }

    // Make another unsaved edit with no new autosave, then discard and check declined.txt was not written.
    REQUIRE(session.bus().execute(AddTrackCommand{generateId(), "Depois"}).ok);
    session.project->declineCopies();
    session.project->waitForPendingOperations();

    CHECK_FALSE(activeDir.getChildFile("backups/declined.txt").existsAsFile());
    CHECK_FALSE(originalDir.getChildFile("backups/declined.txt").existsAsFile());
}

TEST_CASE("A project in a folder that is too long does not open on Windows, where nobody would hear it", "[longPath]")
{
#if defined(_WIN32)
    constexpr bool refuses = true;
#else
    constexpr bool refuses = false;
#endif
    Changing session;
    // The same count as when saving: with the names that the app gives, and with a longer one from another program.
    const auto name = GENERATE(generateId(), std::string(130, 'n'));
    const auto limit = std::min(longestFolder, longestPath - ("/media/" + name + ".wav").size());
    const auto tooLong = session.folderOf(limit + 1), fits = session.folderOf(limit);
    session.saveAnother(tooLong, name);
    session.saveAnother(fits, name);
    session.add("a.wav");
    session.waitForSongs(1);
    session.finishJobs();
    const auto project = session.bus().snapshot();

    session.toOpen = tooLong;
    const auto answer = session.change("openProject", "discard");
    INFO(encode(answer));
    REQUIRE(answer["ok"].boolean() != refuses);
    if (refuses)
    {
        CHECK(answer["error"]["code"].str() == "OpenFailed");
        CHECK(answer["error"]["message"].str() ==
              "O caminho desta pasta é longo demais. Mova a pasta para um lugar mais curto.");
        CHECK(session.questions == 0);
        CHECK(session.bus().snapshot() == project);
        CHECK(session.saver->state() == ProjectState{{}, true, false});
        // Nobody keeps it open.
        CHECK(ProjectSession{}.openProject(tooLong).ok);
    }

    session.toOpen = fits;
    REQUIRE(session.change("openProject", "discard")["ok"].boolean());
    CHECK(session.project->projectDirectory() == fits);
    session.playFrom(0);
    CHECK(session.heardOnly(levelB));
}

// A Sala that changes songs on the beat, as in the app (#70).
struct OnBeat : Changing
{
    using Sound = PlaybackEngine::StereoBuffer;

    OnBeat()
    {
        followsBeat = true;
        openRoom();
    }
    // Two tones without a common period, so that no two places are alike. The low one shows the bass of each change.
    void addMusic(const std::string &name, double bpm, int beats, double hz)
    {
        const auto &tune = tunes[name + ".wav"] = mix::test::music(name, bpm, "8A", mix::test::Beat::Steady, beats);
        juce::AudioBuffer<float> audio(2, int(tune.durationSamples));
        constexpr double turn = 2 * std::numbers::pi / rate;
        for (int i = 0; i < audio.getNumSamples(); ++i)
            for (int ch = 0; ch < 2; ++ch)
                audio.setSample(ch, i, float(0.07 * std::sin(turn * hz * i) + 0.03 * std::sin(turn * 47.57 * i)));
        const auto file = child("input").getChildFile(name + ".wav");
        writeWav(file, audio);
        room->add({file.getFullPathName().toStdString()});
    }
    std::vector<room::PlacedSong> songs() const
    {
        return room::readTimeline(bus().snapshot()).songs;
    }
    // Until every analysis ended, every file at another speed is ready and the app has nothing else to do by itself.
    void settle(std::size_t count)
    {
        REQUIRE(waitUntil(
            [&] {
                turn();
                const auto all = songs();
                return all.size() == count && std::ranges::all_of(all, [&](const room::PlacedSong &song) {
                           return analyses->find(song.clip.mediaId) &&
                                  (song.clip.speed == 1 || stretches->find(song.clip.mediaId, song.clip.speed));
                       });
            },
            60000));
        finishJobs();
        turns(20);
    }
    // One line for each song, to read when a test fails.
    std::string mix() const
    {
        std::string text;
        for (const auto &song : songs())
        {
            text += song.name + ": " + std::to_string(double(song.start) / rate) + " s to " +
                    std::to_string(double(song.end) / rate) + " s, speed " + std::to_string(song.clip.speed);
            if (song.transition)
                text += ", change " + std::to_string(int(song.transition->type)) + " in " +
                        std::to_string(song.transition->lengthBeats) + " beats";
            text += "\n";
        }
        return text;
    }
    // The whole mix, without moving the playback: going back to before a Next takes it back.
    Sound sound() const
    {
        return sound(0, songs().back().end);
    }
    // From one sample of the mix to another.
    Sound sound(std::int64_t from, std::int64_t to) const
    {
        PlaybackEngine engine([this](const std::string &path) { return project->files().find(path); }, block,
                              [this](const Id &media, double speed) -> std::optional<StretchedFile> {
                                  auto file = stretches->find(media, speed);
                                  return file ? std::optional(StretchedFile{file->path, file}) : std::nullopt;
                              });
        engine.apply(bus().snapshot());
        for (const auto &file : engine.stretched())
            REQUIRE(file.status == MediaStatus::ready);
        return engine.render(from, int(to - from));
    }
    // Another day, without the files at another speed. `recover` is what the person answers about a newer copy.
    void openAgain(const char *name, bool recover = false)
    {
        endDay();
        const auto cache = child(name).getChildFile("cache/velocidade");
        cache.deleteRecursively();
        REQUIRE_FALSE(cache.exists());
        REQUIRE(child("project").createDirectory());
        project = createProject(toPath(child(name)));
        REQUIRE(project->newerBackup().has_value() == recover);
        if (recover)
        {
            const auto opened = project->openBackup(fs::path(project->newerBackup()->path));
            INFO((opened.error ? opened.error->message : ""));
            REQUIRE(opened.ok);
            REQUIRE(opened.missingMedia.empty());
        }
        open();
        openRoom();
        for (const auto &song : songs())
        {
            REQUIRE_FALSE(analyses->find(song.clip.mediaId));
            REQUIRE_FALSE(stretches->find(song.clip.mediaId, song.clip.speed));
        }
    }
};

// Every sample. The curves and speeds are saved exactly and the same input is stretched to the same samples, so only
// the float sums of the engine may differ, by much less than this. One sample out of place changes these songs by up to
// 0.004.
void requireSame(const OnBeat::Sound &now, const OnBeat::Sound &before)
{
    for (std::size_t ch = 0; ch < 2; ++ch)
    {
        REQUIRE(now[ch].size() == before[ch].size());
        for (std::size_t i = 0; i < now[ch].size(); ++i)
            if (std::abs(now[ch][i] - before[ch][i]) > 0.00001f)
                FAIL("Sample " << i << " of channel " << ch << " was " << before[ch][i] << " and is " << now[ch][i]);
    }
}

TEST_CASE("A mix at two speeds is the same after it is saved, opened without its cache and recovered from a copy",
          "[rhythm]")
{
    OnBeat session;
    session.addMusic("one", 120, 32, 330);
    session.addMusic("two", 124, 32, 440);
    session.addMusic("far", 90, 16, 550);
    session.settle(3);
    const auto songs = session.songs();
    INFO(session.mix());
    REQUIRE(songs[0].transition);
    REQUIRE(songs[0].transition->type == TransitionType::BassSwap);
    REQUIRE(songs[1].clip.speed != 1);
    REQUIRE(songs[1].transition);
    REQUIRE(songs[1].transition->type == TransitionType::Fade);
    REQUIRE(songs[2].clip.speed == 1);

    session.chosen = toPath(session.child("Fim de tarde"));
    REQUIRE(session.save("saveProject")["ok"].boolean());
    const auto saved = session.bus().snapshot();
    const auto savedSound = session.sound();
    session.openAgain("Fim de tarde");
    session.settle(3);
    CHECK(session.bus().snapshot() == saved);
    CHECK_FALSE(session.project->hasUnsavedChanges());
    requireSame(session.sound(), savedSound);

    // The app ends before the person saves this, and only the automatic copy has it.
    REQUIRE(session.bus().execute(SetVolumeCommand{songs[1].trackId, -6}).ok);
    makeBackup(session);
    const auto copied = session.bus().snapshot();
    const auto copiedSound = session.sound();
    session.openAgain("Fim de tarde", true);
    session.settle(3);
    CHECK(session.bus().snapshot() == copied);
    CHECK(session.bus().snapshot() != saved);
    requireSame(session.sound(), copiedSound);
}

// ADR 0009, part 4: a saved mix does not change by itself.
TEST_CASE("A song that gave way sooner still does when the saved mix is opened again", "[gaveWay]")
{
    enum class Asked
    {
        Next,
        NextAtOnce,
        SongAtOnce
    };
    const auto asked = GENERATE(Asked::Next, Asked::NextAtOnce, Asked::SongAtOnce);
    INFO((asked == Asked::Next         ? "Next, on the bar"
          : asked == Asked::NextAtOnce ? "Next, with a cut"
                                       : "A song of the queue, with a cut"));
    OnBeat session;
    session.addMusic("one", 120, 48, 330);
    session.addMusic("two", 124, 32, 440);
    session.addMusic("three", 118, 32, 550);
    session.settle(3);
    const auto whole = session.songs()[0].end;
    session.playFrom(5);
    const auto third = session.songs()[2].entryId;
    REQUIRE_FALSE((asked == Asked::SongAtOnce ? session.room->playSong(third, room::SongChange::Cut)
                                              : session.room->next(asked == Asked::Next ? room::SongChange::Transition
                                                                                        : room::SongChange::Cut)));
    // Until the other song plays alone.
    const std::string entered = asked == Asked::SongAtOnce ? "three" : "two";
    REQUIRE(waitUntil(
        [&] {
            for (int i = 0; i < 4; ++i)
                session.deliver();
            session.turn();
            const auto playing = session.room->state().playback;
            return playing && playing->song.name == entered && !playing->mix;
        },
        30000));
    REQUIRE_FALSE(session.room->pause());
    session.settle(3);
    REQUIRE(session.songs()[0].end < 14 * rate);
    REQUIRE(whole > 20 * rate);

    session.chosen = toPath(session.child("Fim de tarde"));
    REQUIRE(session.save("saveProject")["ok"].boolean());
    const auto saved = session.bus().snapshot();
    const auto mix = session.mix();
    const auto sound = session.sound();
    session.openAgain("Fim de tarde");
    // Before any analysis ends.
    session.room->update();
    CHECK(session.mix() == mix);
    CHECK(session.bus().snapshot() == saved);
    session.settle(3);
    CHECK(session.mix() == mix);
    CHECK(session.bus().snapshot() == saved);
    CHECK_FALSE(session.project->hasUnsavedChanges());
    requireSame(session.sound(), sound);
}

TEST_CASE("In a mix that was opened again, only what the person changes is put together again", "[reopened]")
{
    OnBeat session;
    session.addMusic("one", 120, 48, 330);
    session.addMusic("two", 124, 32, 440);
    session.addMusic("three", 118, 32, 550);
    session.settle(3);
    const auto whole = session.songs()[0].end;
    session.playFrom(5);
    REQUIRE_FALSE(session.room->next(room::SongChange::Cut));
    REQUIRE_FALSE(session.room->pause());
    session.settle(3);
    const auto cut = session.songs();
    REQUIRE(cut[0].end < 7 * rate);
    REQUIRE(whole > 20 * rate);
    session.chosen = toPath(session.child("Fim de tarde"));
    REQUIRE(session.save("saveProject")["ok"].boolean());
    session.openAgain("Fim de tarde");

    SECTION("A song that comes in, and its undo, leave the others as they were")
    {
        session.addMusic("four", 120, 32, 660);
        session.settle(4);
        const auto more = session.songs();
        CHECK(more[0] == cut[0]);
        CHECK(more[1] == cut[1]);
        CHECK(more[2].clip.speed == cut[2].clip.speed);
        CHECK(more[2].start == cut[2].start);
        CHECK(room::isOnBeat(more[2].transition));
        REQUIRE(session.room->state().blocked.undo == std::nullopt);
        REQUIRE(session.bus()
                    .undo([&](const auto &now, const auto &proposed) { return session.room->review(now, proposed); })
                    .ok);
        session.settle(3);
        CHECK(session.songs()[0] == cut[0]);
        CHECK(session.songs()[1] == cut[1]);
    }
    SECTION("Taking out the song after the cut gives the one before it its end again")
    {
        session.settle(3);
        REQUIRE_FALSE(session.room->remove(cut[1].entryId));
        session.settle(2);
        CHECK(session.songs()[0].end == whole);
        CHECK(room::isOnBeat(session.songs()[0].transition));
    }
    SECTION("Going back to before a new Next takes back only that one")
    {
        session.settle(3);
        session.playFrom(int(cut[1].start / rate) + 2);
        REQUIRE_FALSE(session.room->next(room::SongChange::Transition));
        session.turns(5);
        REQUIRE(session.songs()[1].end < cut[1].end);
        REQUIRE_FALSE(session.room->pause());
        session.playFrom(0);
        REQUIRE_FALSE(session.room->pause());
        session.settle(3);
        CHECK(session.songs()[0] == cut[0]);
        CHECK(session.songs()[1].end == cut[1].end);
    }
}
} // namespace

// Separating a song in voice and instruments (RF-21, #481). Only the separator is made up.
namespace
{
struct Separating : Session
{
    const std::shared_ptr<media::test::CopySeparator> separator = std::make_shared<media::test::CopySeparator>();

    Separating()
    {
        useSeparator(separator);
    }
    void useSeparator(std::shared_ptr<media::StemSeparator> chosen)
    {
        Session::separator = std::move(chosen);
        startStems();
    }
    static Object request(const Id &media)
    {
        return {{"op", "startJob"}, {"job", Object{{"kind", "separate_stems"}, {"mediaId", media}}}};
    }
    Id separate(const Id &media)
    {
        return ok(request(media))["jobId"].str();
    }
    // As the page reads it, checked against the contract.
    Json job(const Id &id)
    {
        jobs->pump();
        const auto list = ok(Object{{"op", "listJobs"}});
        for (const auto &job : list["jobs"].array())
            if (job["id"].str() == id)
                return job;
        FAIL("The page cannot find the job");
        return {};
    }
    void waitHalfway(const Id &id)
    {
        REQUIRE(waitUntil([&] {
            const auto now = job(id);
            return separator->running && now.has("progress") && now["progress"].number() > 0;
        }));
        CHECK(job(id)["state"].str() == "running");
    }
    Json waitEnd(const Id &id)
    {
        REQUIRE(waitUntil([&] {
            const auto state = job(id)["state"].str();
            return state != "queued" && state != "running";
        }));
        return job(id);
    }
};
} // namespace

TEST_CASE("The page separates a song and follows it, and asking again never separates it twice", "[stems]")
{
    Separating session;
    const auto media = session.import("a.wav", levelA, rate), other = session.import("b.wav", levelB, rate);
    session.finishJobs();
    session.chosen = toPath(session.child("Fim de tarde"));
    REQUIRE(session.save("saveProject")["ok"].boolean());
    const auto project = session.bus().snapshot();
    const auto revision = session.bus().revision();

    session.separator->hold = true;
    const auto before = std::chrono::steady_clock::now();
    const auto id = session.separate(media);
    // RNF-05. The answer comes before the work, which takes minutes.
    CHECK(std::chrono::steady_clock::now() - before < std::chrono::milliseconds(100));
    session.waitHalfway(id);
    CHECK(session.job(id)["kind"].str() == "separate_stems");
    CHECK(session.job(id)["subject"]["mediaId"].str() == media);
    CHECK(session.job(id)["cancellable"].boolean());
    CHECK(session.separate(media) == id);

    session.separator->hold = false;
    const auto done = session.waitEnd(id);
    INFO(encode(done));
    REQUIRE(done["state"].str() == "done");
    CHECK(done["progress"].number() == 1);
    CHECK(done["result"]["kind"].str() == "separate_stems");
    CHECK(done["result"]["mediaId"].str() == media);

    // What is ready does not wait for the minutes of another song.
    session.separator->hold = true;
    const auto busy = session.separate(other);
    session.waitHalfway(busy);
    CHECK(session.waitEnd(session.separate(media))["state"].str() == "done");
    CHECK(session.job(busy)["state"].str() == "running");
    CHECK(session.separator->runs == 2);

    CHECK(session.bus().snapshot() == project);
    CHECK(session.bus().revision() == revision);
    CHECK_FALSE(session.saver->state().unsaved);
}

TEST_CASE("A separation that is cancelled or fails changes nothing, and can be asked for again", "[stems]")
{
    Separating session;
    const auto media = session.import("a.wav", levelA, rate);
    session.finishJobs();
    const auto project = session.bus().snapshot();
    const auto revision = session.bus().revision();
    const auto files = session.filesIn("project");

    session.separator->hold = true;
    const auto cancelled = session.separate(media);
    session.waitHalfway(cancelled);
    session.ok(Object{{"op", "cancelJob"}, {"jobId", cancelled}});
    CHECK(session.waitEnd(cancelled)["state"].str() == "cancelled");
    session.separator->hold = false;

    session.separator->fail = true;
    const auto failed = session.waitEnd(session.separate(media));
    CHECK(failed["state"].str() == "failed");
    CHECK(failed["error"]["message"].str() ==
          "Algo deu errado ao separar a voz e os instrumentos desta música. Tente de novo.");
    session.separator->fail = false;

    CHECK(session.filesIn("project") == files);
    CHECK(session.bus().snapshot() == project);
    CHECK(session.bus().revision() == revision);
    CHECK(session.waitEnd(session.separate(media))["state"].str() == "done");
}

TEST_CASE("Without a separator the page hears at once that a song cannot be separated yet", "[stems]")
{
    Session session;
    const auto media = session.import("a.wav", levelA, rate);
    session.finishJobs();
    const auto jobs = session.jobs->list().size();
    const auto refused = session.send(Separating::request(media));
    INFO(encode(refused));
    REQUIRE_FALSE(refused["ok"].boolean());
    CHECK(refused["error"]["code"].str() == "JobUnavailable");
    CHECK(refused["error"]["message"].str() ==
          "A separação de voz e instrumentos ainda não está disponível neste computador.");
    CHECK(session.jobs->list().size() == jobs);
    CHECK_FALSE(session.child("project/stems").exists());
}

TEST_CASE("The program that separates ends at once when the project changes or the app closes", "[stems]")
{
    Separating session;
    const auto model = toPath(session.child("model"));
    fs::create_directories(model);
    std::ofstream(model / "weights.th") << "weights";
    // The false one of media/tests, in a process of its own like the real one.
    session.useSeparator(std::make_shared<media::SeparatorProgram>(media::detail::utf8ToPath(DEEJAI_FALSE_SEPARATOR),
                                                                   model / "weights.th"));
    const auto ready = session.import("a.wav", levelA, rate), other = session.import("b.wav", levelB, rate);
    session.finishJobs();
    REQUIRE(session.waitEnd(session.separate(ready))["state"].str() == "done");

    // From here on it hears nobody, and would take a minute.
    std::ofstream(model / "behaviour.txt") << "stubborn";
    const auto separateOther = [&] {
        fs::remove(model / "pid.txt");
        session.separate(other);
        long pid = 0;
        REQUIRE(waitUntil([&] {
            session.jobs->pump();
            return static_cast<bool>(std::ifstream(model / "pid.txt") >> pid);
        }));
        REQUIRE(media::test::isAlive(pid));
        return pid;
    };
    const auto endsAtOnce = [](long pid, const std::function<void()> &action) {
        const auto before = std::chrono::steady_clock::now();
        action();
        // The limit has room for a busy computer.
        CHECK(std::chrono::steady_clock::now() - before < std::chrono::seconds(5));
        CHECK_FALSE(media::test::isAlive(pid));
    };
    // The next project does not know that a separation of the one before is still ending, so even a song that is ready
    // waits for it.
    endsAtOnce(separateOther(), [&] {
        session.startStems();
        CHECK(session.waitEnd(session.separate(ready))["state"].str() == "done");
    });
    endsAtOnce(separateOther(), [&] { session.close(); });
}

TEST_CASE("The Sala plays on, without a gap or a click, while a song is separated", "[stems]")
{
    Separating session;
    session.openRoom();
    std::vector<std::string> files;
    for (const auto &[name, level] : {std::pair{"a.wav", levelA}, std::pair{"b.wav", levelB}})
    {
        const auto file = session.child("input").getChildFile(name);
        writeConstantWav(file, level, (level == levelA ? 7 : 30) * rate);
        files.push_back(file.getFullPathName().toStdString());
    }
    session.room->add(files);
    REQUIRE(waitUntil([&] {
        session.turn();
        const auto state = session.room->state();
        return state.playback && state.queue.size() == 1 && state.queue[0].ready;
    }));
    const auto media = session.bus().snapshot().media;

    session.separator->hold = true;
    session.ok(ask("play"));
    session.listenUntil([&] { return session.heard.back() > levelA - 0.01f; });
    session.heard.clear();
    const auto id = session.separate(media[0].id);
    session.waitHalfway(id);
    // Through the whole change of songs, and then until the stems are in the project.
    session.listenUntil([&] { return session.heard.back() < levelB + 0.01f; });
    REQUIRE(session.job(id)["state"].str() == "running");
    session.separator->hold = false;
    session.listenUntil([&] { return session.job(id)["state"].str() == "done"; });
    session.listenUntil([&, until = session.heard.size() + rate] { return session.heard.size() >= until; });
    requireSmooth(session.heard);
}

// Making a mashup (RF-21, RF-40, ADR 0016, #484). Only the separator and the analyses are made up. In every song here
// the voice is equal on both sides and the base is opposite on each side, so each can be heard alone.
namespace
{
struct Mashing : OnBeat
{
    struct Music
    {
        double bpm = 120;
        // In Hz. Without it, that part of the song is silent.
        double voice = 0, base = 0;
        const char *key = "8A";
        mix::test::Beat beat = mix::test::Beat::Steady;
        int beats = 56;
        // Without it, the song has the name of its file.
        std::string title{};
    };
    struct Parts
    {
        std::vector<float> voice, base;

        void hear(float left, float right)
        {
            voice.push_back((left + right) / 2);
            base.push_back((left - right) / 2);
        }
    };

    const std::shared_ptr<media::test::CopySeparator> separator = std::make_shared<media::test::CopySeparator>();

    Mashing()
    {
        separator->centerIsVoice = true;
        Session::separator = separator;
        startStems();
    }
    // Two songs with the same tones and length are the same song.
    void addSong(const std::string &name, const Music &music)
    {
        const auto &tune = tunes[name + ".wav"] = mix::test::music(name, music.bpm, music.key, music.beat, music.beats);
        Parts parts;
        for (std::int64_t i = 0; i < tune.durationSamples; ++i)
        {
            const double turn = 2 * std::numbers::pi * double(i) / rate;
            parts.voice.push_back(float(0.1 * std::sin(turn * music.voice)));
            parts.base.push_back(float(0.1 * std::sin(turn * music.base)));
        }
        addParts(name, parts, music.title);
    }
    void addParts(const std::string &name, const Parts &parts, const std::string &title = {})
    {
        juce::AudioBuffer<float> audio(2, int(parts.voice.size()));
        for (int i = 0; i < audio.getNumSamples(); ++i)
        {
            const auto voice = parts.voice[std::size_t(i)], base = parts.base[std::size_t(i)];
            audio.setSample(0, i, voice + base);
            audio.setSample(1, i, voice - base);
        }
        const auto file = child(("input/" + name + ".wav").c_str());
        writeWav(file, audio, title);
        room->add({file.getFullPathName().toStdString()});
    }
    // Two songs that fit, with the one of the voice first, so none of them moves. With the same beat no file at another
    // speed is made, which is slow.
    void addPair()
    {
        addSong("Maré", {.voice = 330, .base = 1500});
        addSong("Lume", {.voice = 2100, .base = 660});
    }
    Id place(const std::string &name) const
    {
        const auto queue = bus().queue();
        const auto entry = std::ranges::find(queue, name + ".wav", &QueueEntry::fileName);
        REQUIRE(entry != queue.end());
        return entry->id;
    }
    // The files of the queue, in order.
    std::vector<std::string> names() const
    {
        std::vector<std::string> found;
        for (const auto &entry : bus().queue())
            found.push_back(entry.fileName);
        return found;
    }
    // As the page asks for it. `limits` are the other fields of the request.
    Json make(const std::string &voice, const std::string &base, Object limits = {})
    {
        limits.insert({{"kind", "makeMashup"}, {"voiceId", place(voice)}, {"baseId", place(base)}});
        return send(Object{{"op", "room"}, {"action", std::move(limits)}});
    }
    Json act(const char *kind, const char *field, Json value)
    {
        turns(1);
        auto answer = ok(Object{{"op", "room"}, {"action", Object{{"kind", kind}, {field, std::move(value)}}}});
        turns(5);
        return answer;
    }
    // What the page shows now.
    Json page()
    {
        return ok(Object{{"op", "readRoom"}})["room"];
    }
    Json actions()
    {
        const auto notices = page()["notices"].array();
        return notices.empty() ? Json(Array{}) : notices.back()["actions"];
    }
    // Until this step is halfway, where what holds it stops it.
    void waitStep(const std::string &step)
    {
        REQUIRE(waitUntil(
            [&] {
                turn();
                const auto now = page();
                return (step == "building" ? building : separator->running) && now.has("mashup") &&
                       now["mashup"]["kind"].str() == "making" && now["mashup"]["step"].str() == step;
            },
            120000));
    }
    // Until the mix has this many songs, with their files, and the app has nothing else to do by itself. A mashup is
    // never analyzed here, because these tests have no model.
    void ready(std::size_t count)
    {
        REQUIRE(waitUntil(
            [&] {
                turn();
                const auto all = songs();
                return all.size() == count && std::ranges::all_of(all, [&](const room::PlacedSong &song) {
                           return song.clip.speed == 1 || stretches->find(song.clip.mediaId, song.clip.speed);
                       });
            },
            60000));
        finishJobs();
        turns(20);
    }
    // Until the work ends, with the notice that tells it.
    Json waitEnd()
    {
        REQUIRE(waitUntil(
            [&] {
                turn();
                return !page().has("mashup");
            },
            120000));
        const auto notices = page()["notices"].array();
        REQUIRE(notices.size() == 1);
        return notices[0];
    }
    // What the project has on the disk. The stems are kept for the next time, and songs at another speed come and go.
    std::set<juce::String> files(const char *name) const
    {
        const auto project = child(name);
        std::set<juce::String> found;
        for (const auto &file : project.findChildFiles(juce::File::findFiles, true))
            if (!file.isAChildOf(project.getChildFile("stems")) &&
                !file.isAChildOf(project.getChildFile("cache/velocidade")))
                found.insert(file.getRelativePathFrom(project));
        return found;
    }
    // One second from the middle of a song, as the sound device receives it.
    Parts hear(const room::PlacedSong &song)
    {
        transport(Object{{"op", "seek"}, {"sample", (song.start + song.end) / 2}});
        ok(ask("play"));
        REQUIRE(waitUntil([&] {
            turn();
            return deliver().getMagnitude(0, block) > 0.01f;
        }));
        for (int i = 0; i < 4; ++i)
            deliver();
        Parts heard;
        while (heard.voice.size() < rate)
        {
            const auto audio = deliver();
            for (int i = 0; i < block; ++i)
                heard.hear(audio.getSample(0, i), audio.getSample(1, i));
        }
        return heard;
    }
};

// How much of a tone there is in the first second of a sound.
double level(const std::vector<float> &sound, double hz)
{
    double sine = 0, cosine = 0;
    for (int i = 0; i < rate; ++i)
    {
        const double turn = 2 * std::numbers::pi * hz * i / rate;
        sine += sound[std::size_t(i)] * std::sin(turn);
        cosine += sound[std::size_t(i)] * std::cos(turn);
    }
    return 2 * std::hypot(sine, cosine) / rate;
}

// What stays on the disk if the app dies now. A file that is being written is cut short.
void copyAsItIs(const fs::path &from, const fs::path &to)
{
    // On Linux the first item may be a file.
    REQUIRE(fs::create_directories(to));
    for (const auto &item : fs::recursive_directory_iterator(from))
    {
        const auto target = to / fs::relative(item.path(), from);
        std::error_code error;
        if (item.is_directory())
            REQUIRE(fs::create_directories(target));
        else if (!fs::copy_file(item.path(), target, error))
            REQUIRE(toFile(target).create());
    }
}
} // namespace

TEST_CASE("A mashup takes its base to right after the song of the voice, goes between the two, and stays there",
          "[mashup]")
{
    const bool shuffled = GENERATE(false, true);
    CAPTURE(shuffled);
    Mashing session;
    // Before the first Play the draw also moves the first song. This one leaves another song between the two of the
    // mashup.
    session.ordering.randomSeed = 1;
    session.openRoom();
    session.addSong("Lume", {.voice = 2100, .base = 660, .beats = 80});
    session.addSong("Farol", {.bpm = 90, .voice = 550, .base = 770, .beats = 40});
    session.addSong("Maré", {.bpm = 124, .voice = 330, .base = 1500, .beats = 80});
    session.settle(3);
    session.act("setShuffle", "on", shuffled);
    session.settle(3);
    const auto before = session.bus().snapshot();
    using Names = std::vector<std::string>;
    REQUIRE(session.names() ==
            (shuffled ? Names{"Maré.wav", "Farol.wav", "Lume.wav"} : Names{"Lume.wav", "Farol.wav", "Maré.wav"}));
    const std::string title = "Voz de Maré com a base de Lume";
    // The three of them, from the voice on.
    const auto together = [&] {
        const auto names = session.names();
        const auto voice = std::ranges::find(names, "Maré.wav");
        return names.end() - voice >= 3 && *(voice + 1) == title + ".wav" && *(voice + 2) == "Lume.wav";
    };

    // The app proposes the two that fit, each way. The other one is too slow for both.
    session.ok(ask("chooseMashup"));
    const auto choice = session.page();
    REQUIRE(choice.has("mashup"));
    REQUIRE(choice["mashup"]["kind"].str() == "choosing");
    CHECK(choice["mashup"]["pairs"].array().size() == 2);
    for (const auto &pair : choice["mashup"]["pairs"].array())
    {
        CHECK(std::set{pair["voiceId"].str(), pair["baseId"].str()} ==
              std::set{session.place("Maré"), session.place("Lume")});
        CHECK(pair["reason"].str() == "Ritmos parecidos e tons que combinam.");
    }

    session.roomEvents.clear();
    session.separator->hold = session.holdBuilding = true;
    REQUIRE(session.make("Maré", "Lume")["ok"].boolean());
    // Before the mashup is ready, so that the person sees where it will play.
    const auto inARow =
        shuffled ? Names{"Maré.wav", "Lume.wav", "Farol.wav"} : Names{"Farol.wav", "Maré.wav", "Lume.wav"};
    CHECK(session.names() == inARow);
    session.waitStep("separating");
    session.separator->hold = false;
    session.waitStep("building");
    session.holdBuilding = false;
    const auto notice = session.waitEnd();
    CHECK(notice["text"].str() == "Mashup adicionado entre “Maré” e “Lume”.");
    CHECK(notice["tone"].str() == "success");
    double progress = 0;
    bool isBuilding = false;
    for (const auto &event : session.roomEvents)
    {
        if (!event.has("mashup"))
            continue;
        const auto &now = event["mashup"];
        REQUIRE(now["kind"].str() == "making");
        CHECK(now["voice"].str() == "Maré");
        CHECK(now["base"].str() == "Lume");
        CHECK((now["step"].str() == "building" || !isBuilding));
        CHECK(now["progress"].number() >= progress);
        isBuilding = now["step"].str() == "building";
        progress = now["progress"].number();
    }
    CHECK(isBuilding);

    session.ready(4);
    const auto after = session.bus().snapshot();
    auto expected = inARow;
    expected.insert(std::ranges::find(expected, "Lume.wav"), title + ".wav");
    REQUIRE(session.names() == expected);
    const auto mashup = *std::ranges::find(after.queue, title + ".wav", &QueueEntry::fileName);
    CHECK(mashup.fixed);
    CHECK(encode(session.actions()) == R"(["undo","dismiss"])");

    // Its media keeps what it was made from.
    const auto mediaOf = [&](const char *name) {
        return std::ranges::find(before.queue, name, &QueueEntry::fileName)->mediaId;
    };
    const auto recipe = std::ranges::find(after.media, mashup.mediaId, &MediaItem::id)->mashup;
    REQUIRE(recipe);
    CHECK(recipe->voice.mediaId == mediaOf("Maré.wav"));
    CHECK(recipe->base.mediaId == mediaOf("Lume.wav"));
    CHECK(recipe->base.endSample - recipe->base.startSample == 24 * rate);
    CHECK(recipe->voiceSpeed == quantizeDouble(120.0 / 124));
    CHECK(recipe->voiceSemitones == 0);
    // Each part goes on as loud as its song plays.
    CHECK(recipe->voiceVolumeDb == 0);
    CHECK(recipe->baseVolumeDb == 0);
    CHECK(recipe->bridge);
    const auto media = std::ranges::find(after.media, mashup.mediaId, &MediaItem::id);
    CHECK(media->title == title);

    // Drawing the others, or putting them back in order, leaves the three together. An undo would now take that back.
    session.act("setShuffle", "on", !shuffled);
    CHECK(together());
    CHECK(encode(session.actions()) == R"(["dismiss"])");
    const auto step = [&](const char *op) {
        session.ok(Object{{"op", op}});
        session.turns(20);
    };
    step("undo");
    CHECK(encode(session.actions()) == R"(["undo","dismiss"])");
    CHECK(session.bus().snapshot() == after);
    // First only the mashup, and then the place of its base.
    step("undo");
    CHECK(session.names() == inARow);
    CHECK(session.page()["notices"].array().empty());
    step("undo");
    CHECK(session.bus().snapshot() == before);
    step("redo");
    step("redo");
    CHECK(session.bus().snapshot() == after);

    // Another day, with nothing left of what it was made from.
    session.chosen = toPath(session.child("Fim de tarde"));
    REQUIRE(session.save("saveProject")["ok"].boolean());
    REQUIRE(session.child("Fim de tarde/stems").deleteRecursively());
    session.openAgain("Fim de tarde");
    CHECK(session.bus().queue() == after.queue);
    CHECK(session.bus().snapshot().media == after.media);
    session.ready(4);
    const auto songs = session.songs();
    const auto song = *std::ranges::find(songs, mashup.id, &room::PlacedSong::entryId);
    // 48 beats of the base, which plays at its own speed in this file.
    CHECK(song.fileSamples == 24 * rate);
    const auto [voice, base] = session.hear(song);
    for (const double other : {550, 770, 1500, 660, 2100})
        CHECK(level(voice, 330) > 20 * level(voice, other));
    for (const double other : {550, 770, 1500, 330, 2100})
        CHECK(level(base, 660) > 20 * level(base, other));
}

// #537. Separating takes nearly all of the time, and that depends on how much of each song is separated.
TEST_CASE("A mashup separates only what it plays of each song, and keeps it for the next time", "[mashup]")
{
    Mashing session;
    // Much longer than the mashup. No beat has a whole number of turns of these tones, so a part taken from another
    // beat sounds different.
    session.addSong("Maré", {.voice = 330.7, .base = 1500.3, .beats = 160});
    session.addSong("Lume", {.voice = 2100.3, .base = 660.7, .beats = 120});
    session.settle(2);
    const auto separator = session.separator;
    // Makes it and takes it back, so that the same one can be made again.
    const auto make = [&] {
        REQUIRE(session.make("Maré", "Lume")["ok"].boolean());
        REQUIRE(session.waitEnd()["text"].str() == "Mashup adicionado entre “Maré” e “Lume”.");
        const auto path = session.bus().snapshot().media.back().path;
        auto sound = readWav(toFile(session.project->files().find(path)));
        session.finishJobs();
        session.ok(Object{{"op", "undo"}});
        session.turns(20);
        return sound;
    };
    const auto difference = [](const juce::AudioBuffer<float> &one, const juce::AudioBuffer<float> &other) {
        REQUIRE(one.getNumSamples() == other.getNumSamples());
        float worst = 0;
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < one.getNumSamples(); ++i)
                worst = std::max(worst, std::abs(one.getSample(ch, i) - other.getSample(ch, i)));
        return worst;
    };

    const auto first = make();
    CHECK(separator->runs == 2);
    // The base that is heard, and the last 48 s of the other song, where the app looks for the best place of the voice.
    // At most half a second more on each side, for what comes before and after a part.
    CHECK(separator->askedFrames <= first.getNumSamples() + 48 * rate + 2 * rate);

    // Another day, after the first save.
    session.chosen = toPath(session.child("Fim de tarde"));
    REQUIRE(session.save("saveProject")["ok"].boolean());
    session.openAgain("Fim de tarde");
    session.settle(2);
    const auto again = make();
    CHECK(separator->runs == 2);
    CHECK(difference(first, again) == 0);

    // Whoever needs a whole song still gets it, and then it serves the mashup too.
    for (const auto &song : session.bus().snapshot().media)
        session.ok(Separating::request(song.id));
    session.finishJobs();
    CHECK(separator->runs == 4);
    const auto fromWhole = make();
    CHECK(separator->runs == 4);
    // The rounding to 16 bits of the stems.
    CHECK(difference(first, fromWhole) <= 1.0f / 32768);
}

// #489. Separating again would take minutes.
TEST_CASE("What was separated before the first save is ready when the project opens again", "[mashup]")
{
    Mashing session;
    session.addPair();
    session.addSong("Farol", {.bpm = 90, .voice = 550, .base = 770, .beats = 40});
    session.settle(3);
    const auto media = session.bus().snapshot().media;
    REQUIRE(media.size() == 3);
    for (const auto &song : media)
        session.ok(Separating::request(song.id));
    session.finishJobs();
    REQUIRE(session.separator->runs == 3);
    session.act("removeSong", "songId", session.place("Farol"));

    session.chosen = toPath(session.child("Fim de tarde"));
    REQUIRE(session.save("saveProject")["ok"].boolean());
    session.openAgain("Fim de tarde");
    CHECK(session.child("Fim de tarde/stems").getNumberOfChildFiles(juce::File::findDirectories) == 2);
    session.settle(2);
    REQUIRE(session.make("Maré", "Lume")["ok"].boolean());
    CHECK(session.waitEnd()["text"].str() == "Mashup adicionado entre “Maré” e “Lume”.");
    CHECK(session.separator->runs == 3);
}

TEST_CASE("A mashup that is cancelled or fails leaves the project as it was, and can be tried again",
          "[mashup][mashupStops]")
{
    enum class End
    {
        CancelledFirst,
        CancelledSecond,
        CancelledBuilding,
        SeparationFailed,
        BuildingFailed,
        NobodySings
    };
    const auto [end, told] = GENERATE(table<End, std::string>(
        {{End::CancelledFirst, "Separação cancelada"},
         {End::CancelledSecond, "Separação cancelada"},
         {End::CancelledBuilding, "Mashup cancelado"},
         {End::SeparationFailed, "Não foi possível separar as músicas."},
         {End::BuildingFailed, "Não foi possível guardar o mashup. Libere espaço no disco e tente de novo."},
         {End::NobodySings, "Ninguém canta no trecho escolhido de “Maré”. Escolha outra música para a voz."}}));
    CAPTURE(told, end == End::CancelledSecond);
    Mashing session;
    session.addSong("Maré", {.voice = end == End::NobodySings ? 0.0 : 330, .base = 1500});
    session.addSong("Lume", {.voice = 2100, .base = 660});
    session.settle(2);
    if (end == End::CancelledSecond)
    {
        // With the first song ready, the one that stops is the second.
        const auto media = session.bus().queue().front().mediaId.value();
        session.ok(Separating::request(media));
        session.finishJobs();
        REQUIRE(session.stems->find(media));
    }
    const auto before = session.bus().snapshot();
    const auto revision = session.bus().revision();
    const auto files = session.files("project");
    const int runs = session.separator->runs;

    session.separator->hold = end == End::CancelledFirst || end == End::CancelledSecond;
    session.holdBuilding = end == End::CancelledBuilding;
    session.separator->fail = end == End::SeparationFailed;
    session.failBuilding = end == End::BuildingFailed;
    REQUIRE(session.make("Maré", "Lume")["ok"].boolean());
    if (session.separator->hold || session.holdBuilding)
    {
        session.waitStep(session.holdBuilding ? "building" : "separating");
        session.ok(ask("cancelMashup"));
    }
    const auto notice = session.waitEnd();
    CHECK(notice["text"].str() == told);
    // Red is only for what went wrong.
    CHECK(notice["tone"].str() == (told.ends_with("cancelada") || told.ends_with("cancelado") ? "info" : "error"));
    session.finishJobs();
    session.turns(20);
    CHECK(session.bus().snapshot() == before);
    CHECK(session.bus().revision() == revision);
    CHECK(session.files("project") == files);
    // The song that waited for its turn is not separated either.
    if (session.separator->hold)
        CHECK(session.separator->runs == runs + 1);
    // Trying the same pair again would end the same way.
    if (end == End::NobodySings)
    {
        CHECK(encode(notice["actions"]) == R"(["dismiss"])");
        return;
    }

    CHECK(encode(notice["actions"]) == R"(["retry","dismiss"])");
    session.separator->hold = session.separator->fail = session.holdBuilding = session.failBuilding = false;
    session.act("retryNotice", "noticeId", notice["id"].str());
    CHECK(session.waitEnd()["text"].str() == "Mashup adicionado entre “Maré” e “Lume”.");
    CHECK(session.names() == std::vector<std::string>{"Maré.wav", "Voz de Maré com a base de Lume.wav", "Lume.wav"});
}

TEST_CASE("Two songs that do not fit are refused before any of them is separated, in words for the person", "[mashup]")
{
    std::atomic<bool> busy = true;
    Mashing session;
    session.addSong("Maré", {.voice = 330, .base = 1500});
    session.addSong("Maré de novo", {.voice = 330, .base = 1500});
    session.addSong("Lento", {.bpm = 90, .voice = 550, .base = 770});
    session.addSong("Outro tom", {.voice = 550, .base = 880, .key = "5B"});
    session.addSong("Solto", {.voice = 550, .base = 990, .beat = mix::test::Beat::None});
    session.addSong("Curto", {.voice = 550, .base = 1100, .beats = 32});
    // Without a tune, its analysis fails.
    session.add("Muda.wav");
    session.waitForSongs(7, 60000);
    session.finishJobs();
    session.ok(ask("chooseMashup"));
    session.turns(20);
    const auto before = session.bus().snapshot();
    const auto refuses = [&](const std::string &voice, const std::string &base, const std::string &reason) {
        INFO(voice << " over " << base);
        const auto answer = session.make(voice, base);
        REQUIRE_FALSE(answer["ok"].boolean());
        CHECK(answer["error"]["message"].str() == reason);
    };
    refuses("Maré", "Maré", "Escolha duas músicas diferentes.");
    refuses("Maré", "Maré de novo", "Escolha duas músicas diferentes.");
    refuses("Maré", "Lento", "As velocidades são distantes, e as batidas brigariam.");
    refuses("Maré", "Outro tom", "Os tons não combinam, e a voz soaria desafinada.");
    refuses("Solto", "Maré", "Não dá para confiar nas batidas de “Solto”.");
    refuses("Maré", "Curto", "“Curto” não tem 20 segundos seguidos com batida firme.");
    refuses("Muda", "Maré", "Não conseguimos analisar “Muda”, então ela não pode entrar em um mashup.");
    CHECK(session.bus().snapshot() == before);

    // Nothing else runs in the background meanwhile, so the analysis of the new song waits.
    session.jobs->start(JobDefinition{.run = [&](JobContext &context) -> JobOutcome {
                                          while (busy && !context.cancelRequested())
                                              std::this_thread::sleep_for(std::chrono::milliseconds(1));
                                          return JobCancelled{};
                                      },
                                      .background = true});
    session.holdReading = true;
    session.addSong("Nova", {.voice = 440, .base = 990});
    session.turns(5);
    refuses("Nova", "Maré", "“Nova” ainda está sendo lida. Tente de novo daqui a pouco.");
    session.holdReading = false;
    session.waitForSongs(8, 60000);
    refuses("Maré", "Nova", "“Nova” ainda está sendo analisada. Tente de novo daqui a pouco.");
    CHECK(session.separator->runs == 0);

    // The choice stays open, and brings the first pair that fits as soon as the app finds it.
    const auto pairs = [&] {
        const auto now = session.page();
        return now.has("mashup") ? int(now["mashup"]["pairs"].array().size()) : -1;
    };
    CHECK(pairs() == 0);
    busy = false;
    CHECK(waitUntil([&] {
        session.turn();
        return pairs() > 0;
    }));
    // Nor does it start on a computer that cannot separate songs.
    session.Session::separator = nullptr;
    session.startStems();
    refuses("Maré", "Nova", "A separação de voz e instrumentos ainda não está disponível neste computador.");
    CHECK(pairs() > 0);
    session.ok(ask("cancelMashup"));
    CHECK_FALSE(session.page().has("mashup"));
}

TEST_CASE("A mashup goes on while the project is saved for the first time, and an undo takes back only it", "[mashup]")
{
    Mashing session;
    session.addSong("Farol", {.bpm = 90, .voice = 550, .base = 770, .beats = 40});
    // The title of a song may have what the name of a file cannot.
    session.addSong("Maré", {.voice = 330, .base = 1500, .title = "Maré / Ao vivo"});
    session.addSong("Lume", {.voice = 2100, .base = 660});
    session.settle(3);
    session.separator->hold = true;
    REQUIRE(session.make("Maré", "Lume")["ok"].boolean());
    session.waitStep("separating");
    // One at a time.
    const auto second = session.make("Lume", "Maré");
    REQUIRE_FALSE(second["ok"].boolean());
    CHECK(second["error"]["message"].str() == "Espere a separação terminar ou cancele para escolher outro par.");

    const auto without = session.bus().queue();
    // For the first time, so everything goes to another folder.
    session.chosen = toPath(session.child("Fim de tarde"));
    REQUIRE(session.save("saveProject")["ok"].boolean());
    session.separator->hold = false;
    CHECK(session.waitEnd()["text"].str() == "Mashup adicionado entre “Maré / Ao vivo” e “Lume”.");
    CHECK(session.saver->state().unsaved);
    const auto with = session.bus().queue();
    REQUIRE(with.size() == 4);
    session.ok(Object{{"op", "undo"}});
    CHECK(session.bus().queue() == without);
    session.ok(Object{{"op", "redo"}});
    CHECK(session.bus().queue() == with);

    // Its file goes along in the next save.
    REQUIRE(session.save("saveProject")["ok"].boolean());
    session.openAgain("Fim de tarde");
    CHECK(session.bus().queue() == with);
    const auto media = session.bus().snapshot().media;
    CHECK(std::ranges::find(media, with[2].mediaId, &MediaItem::id)->title ==
          "Voz de Maré / Ao vivo com a base de Lume");
}

// Until 31/12/2026 a mashup of two songs that were not in a row went to the end of the queue (ADR 0016).
TEST_CASE("A mashup that an older version saved at the end of the queue still plays there, as a song like any other",
          "[mashup]")
{
    const std::string title = "Voz de Maré com a base de Lume";
    Mashing session;
    session.addSong("Maré", {.voice = 330, .base = 1500});
    session.addSong("Farol", {.voice = 550, .base = 770});
    session.addSong("Lume", {.voice = 2100, .base = 660});
    session.addSong(title, {.voice = 330, .base = 660, .beats = 48});
    session.settle(4);
    session.chosen = toPath(session.child("Fim de tarde"));
    REQUIRE(session.save("saveProject")["ok"].boolean());

    // What that version wrote about it.
    const auto file = session.child("Fim de tarde/projeto.json");
    auto saved = storage::deserializeProject(file.loadFileAsString().toStdString());
    REQUIRE(saved.ok);
    const auto queue = saved.snapshot.queue;
    REQUIRE(queue.size() == 4);
    const auto media = std::ranges::find(saved.snapshot.media, queue.back().mediaId, &MediaItem::id);
    media->mashup =
        MashupRecipe{{queue[0].mediaId.value(), 4 * rate, 28 * rate}, {queue[2].mediaId.value(), 0, 24 * rate}};
    REQUIRE_FALSE(media->mashup->bridge);
    const auto written = storage::serializeProject(saved.snapshot);
    REQUIRE(written.ok);
    REQUIRE((std::ofstream(toPath(file), std::ios::binary) << written.jsonText).good());

    session.openAgain("Fim de tarde");
    session.settle(4);
    CHECK((session.bus().snapshot() == saved.snapshot));
    // The app makes no other one of the same two while this one is there.
    const auto again = session.make("Maré", "Lume");
    REQUIRE_FALSE(again["ok"].boolean());
    CHECK(again["error"]["message"].str().starts_with("Já existe um mashup com a voz de “Maré” e a base de “Lume”"));
    CHECK((session.bus().snapshot() == saved.snapshot));

    const auto songs = session.songs();
    const auto &last = songs[2], &mashup = songs[3];
    CHECK(mashup.name == title);
    // It enters with a common change of songs, and then plays to its end.
    CHECK_FALSE(mashup.bridge);
    CHECK(last.transition);
    CHECK(mashup.start < last.end);
    CHECK(mashup.end - mashup.start > 20 * rate);
    const auto [voice, base] = session.hear(mashup);
    CHECK(level(voice, 330) > 0.05);
    CHECK(level(base, 660) > 0.05);
}

TEST_CASE("Leaving the project in the middle of a mashup leaves nothing of it on the disk", "[mashup][mashupStops]")
{
    enum class Leaving
    {
        Closed,
        OpenedAnother,
        Died
    };
    const auto [how, step] = GENERATE(table<Leaving, std::string>({{Leaving::Closed, "separating"},
                                                                   {Leaving::Closed, "building"},
                                                                   {Leaving::OpenedAnother, "separating"},
                                                                   {Leaving::OpenedAnother, "building"},
                                                                   {Leaving::Died, "building"}}));
    CAPTURE(int(how), step);
    Mashing session;
    session.addPair();
    session.settle(2);
    session.chosen = toPath(session.child("Fim de tarde"));
    REQUIRE(session.save("saveProject")["ok"].boolean());
    session.finishJobs();
    const auto before = session.bus().snapshot();
    const auto files = session.files("Fim de tarde");

    session.separator->hold = step == "separating";
    session.holdBuilding = step == "building";
    REQUIRE(session.make("Maré", "Lume")["ok"].boolean());
    session.waitStep(step);
    const char *left = "Fim de tarde";
    if (how == Leaving::Died)
    {
        left = "Depois da queda";
        copyAsItIs(*session.chosen, toPath(session.child(left)));
        // Or there would be nothing to clean.
        REQUIRE(session.files(left).size() > files.size());
    }
    if (how == Leaving::OpenedAnother)
    {
        REQUIRE(session.change("newProject")["ok"].boolean());
        CHECK(session.questions == 0);
        const auto fresh = session.bus().snapshot();
        session.separator->hold = session.holdBuilding = false;
        session.finishJobs();
        session.turns(20);
        CHECK(session.bus().snapshot() == fresh);
        CHECK_FALSE(session.page().has("mashup"));
        CHECK(session.page()["notices"].array().empty());
    }
    if (how == Leaving::Closed)
        session.close();
    if (how != Leaving::Died)
        CHECK(session.files(left) == files);

    session.openAgain(left);
    session.finishJobs();
    session.turns(20);
    CHECK(session.files(left) == files);
    CHECK(session.bus().snapshot() == before);
    CHECK_FALSE(session.page().has("mashup"));
}

// Its place is before the last song, so there is nothing for the end of the queue to wait for (ADR 0010).
TEST_CASE("The end of the queue does not wait for a mashup, which comes in only if the queue starts over in time",
          "[mashup][mashupWait]")
{
    const bool startsOver = GENERATE(false, true);
    CAPTURE(startsOver);
    Mashing session;
    session.addPair();
    session.settle(2);
    const auto queue = session.bus().queue();
    session.holdBuilding = true;
    REQUIRE(session.make("Maré", "Lume")["ok"].boolean());
    session.waitStep("building");
    // Only the simulated device advances the song.
    session.transport(Object{{"op", "seek"}, {"sample", session.songs().back().end - rate}});
    session.ok(ask("play"));
    session.listenUntil([&] { return session.playback->status().state != Transport::State::playing; });
    const auto ended = session.page();
    CHECK(ended.has("mashup"));
    CHECK(ended["playback"]["state"].str() != "playing");
    CHECK(ended["notices"].array().empty());

    if (startsOver)
    {
        session.ok(ask("play"));
        CHECK(session.playback->status().state == Transport::State::playing);
        CHECK(session.playback->status().sample == 0);
    }
    session.holdBuilding = false;
    const auto notice = session.waitEnd();
    if (!startsOver)
    {
        CHECK(notice["text"].str() == "“Maré” já passou do ponto em que o mashup entraria.");
        CHECK(session.bus().queue() == queue);
        CHECK(session.page()["playback"]["state"].str() != "playing");
        return;
    }
    CHECK(notice["text"].str() == "Mashup adicionado entre “Maré” e “Lume”.");
    CHECK(session.songs().size() == 3);
    CHECK(session.playback->status().state == Transport::State::playing);
}

TEST_CASE("The Sala plays on, without a gap or a click, while a mashup is made", "[mashup]")
{
    Mashing session;
    session.add("a.wav", 7 * rate);
    // Much longer than the work, also on a slow machine.
    writeConstantWav(session.child("input/b.wav"), levelB, 180 * rate);
    session.room->add({session.child("input/b.wav").getFullPathName().toStdString()});
    // The base comes first, so the queue also changes its order while it plays.
    session.addSong("Lume", {.voice = 2100, .base = 660});
    session.addSong("Maré", {.voice = 330, .base = 1500});
    session.waitForSongs(4, 60000);
    session.finishJobs();
    session.turns(20);

    const auto second = [&] {
        session.listenUntil([&, until = session.heard.size() + rate] { return session.heard.size() >= until; });
    };
    session.separator->hold = session.holdBuilding = true;
    session.ok(ask("play"));
    session.listenUntil([&] { return session.heard.back() > levelA - 0.01f; });
    session.heard.clear();
    REQUIRE(session.make("Maré", "Lume")["ok"].boolean());
    CHECK(session.names() == std::vector<std::string>{"a.wav", "b.wav", "Maré.wav", "Lume.wav"});
    // Through the whole change of songs while they are separated.
    session.listenUntil([&] { return session.heard.back() < levelB + 0.01f; });
    REQUIRE(session.separator->running);
    session.separator->hold = false;
    session.listenUntil([&] { return session.building.load(); }, 90000);
    second();
    REQUIRE(session.page()["mashup"]["step"].str() == "building");
    session.holdBuilding = false;
    session.listenUntil([&] { return session.songs().size() == 5; }, 90000);
    second();
    CHECK(session.builder.load() != std::this_thread::get_id());
    requireSmooth(session.heard);
}

// A mashup between two songs in a row (RF-40, RF-21, RF-39, #536): the voice of the first goes on over the base of the
// second, which then goes on from where that base stopped. Around each beat of these songs there is a tone of its own,
// so what is heard says which beat of the file it is.
namespace
{
constexpr double firstTone = 300, toneStep = 25;
const std::string bridgeName = "Voz de Maré com a base de Lume";
// Left out on both sides of the mashup, where in 5 ms one of its two parts comes in or goes out.
constexpr int bridgeEdge = rate / 50;

struct Steps
{
    double bpm = 120;
    int beats = 80;
    // Before this beat nobody sings, and that is the loudest part of the song.
    int singsFrom = 0;
    double volumeDb = 0;
    // Of each part, in the file of the song.
    double voiceLevel = 0.1, baseLevel = 0.1;
};
struct Bridging : Mashing
{
    // As they are in the files.
    std::map<std::string, Parts> sounds;

    // For the app, two songs with the same beats are the same song.
    void addSteps(const std::string &name, const Steps &steps = {})
    {
        auto &tune = tunes[name + ".wav"] =
            mix::test::music(name, steps.bpm, "8A", mix::test::Beat::Steady, steps.beats);
        volumes[name + ".wav"] = steps.volumeDb;
        // The tone changes halfway between two beats, far from where the songs meet.
        const auto beatOf = [&](std::int64_t sample) {
            return int(std::lround((double(sample) / rate - mix::test::beatSecond(0, steps.bpm)) * steps.bpm / 60));
        };
        for (auto &window : tune.keyEnergy.energy)
            if (beatOf(window.startSample) < steps.singsFrom)
                window.rmsDbfs = -6;
        auto &parts = sounds[name] = {};
        double turn = 0;
        for (std::int64_t i = 0; i < tune.durationSamples; ++i)
        {
            const int number = beatOf(i);
            turn += 2 * std::numbers::pi * (firstTone + toneStep * number) / rate;
            parts.voice.push_back(number < steps.singsFrom ? 0 : float(steps.voiceLevel * std::sin(turn)));
            parts.base.push_back(float(steps.baseLevel * std::sin(turn)));
        }
        addParts(name, parts);
    }

    // Asks for the mashup of these two, and the app starts to make it.
    void start(const std::string &voice = "Maré", const std::string &base = "Lume")
    {
        const auto answer = make(voice, base);
        INFO(encode(answer));
        REQUIRE(answer["ok"].boolean());
    }
    // Until it is in the queue and in the mix.
    Json bridge(const std::string &voice = "Maré", const std::string &base = "Lume")
    {
        const auto count = songs().size();
        start(voice, base);
        auto notice = waitEnd();
        INFO(notice["text"].str());
        REQUIRE(notice["tone"].str() == "success");
        ready(count + 1);
        return notice;
    }
    void step(const char *op, std::size_t count)
    {
        ok(Object{{"op", op}});
        ready(count);
    }

    room::PlacedSong song(const std::string &name) const
    {
        const auto all = songs();
        const auto found = std::ranges::find(all, name, &room::PlacedSong::name);
        REQUIRE(found != all.end());
        return *found;
    }
    // Without the ids that the app gives again to the changes when it opens a project.
    std::vector<room::PlacedSong> places() const
    {
        auto all = songs();
        for (auto &song : all)
        {
            if (song.transition)
                song.transition->id = {};
            if (song.bass)
                song.bass->eq.id = {};
        }
        return all;
    }
    // The mix has these songs, in the order of the queue and without a hole.
    void requireMix(const std::vector<std::string> &names) const
    {
        const auto all = songs();
        INFO(mix());
        std::vector<std::string> played;
        std::ranges::transform(all, std::back_inserter(played), &room::PlacedSong::name);
        REQUIRE(played == names);
        REQUIRE(std::ranges::equal(bus().queue(), all, {}, &QueueEntry::id, &room::PlacedSong::entryId));
        for (std::size_t i = 1; i < all.size(); ++i)
            REQUIRE(all[i].start <= all[i - 1].end);
    }
    Parts partsBetween(std::int64_t from, std::int64_t to) const
    {
        const auto both = sound(from, to);
        Parts parts;
        for (std::size_t i = 0; i < both[0].size(); ++i)
            parts.hear(both[0][i], both[1][i]);
        return parts;
    }
    // Between these samples of the mix, a part is the one in the file of the song, as if the song played from before
    // its start until after its end. For songs at their own speed. The tolerance is 5% of the level, or 0.4 dB. One
    // sample out of place changes the lowest tone by 4% and most of the others by more than 10%. Rounding to 16 bits
    // and crossing two equal sounds in 5 ms change it by less than 1%.
    void checkGoesOn(std::vector<float> Parts::*part, const std::string &name, std::int64_t from, std::int64_t to) const
    {
        const auto placed = song(name);
        const auto &file = sounds.at(name).*part;
        const auto heard = partsBetween(from, to).*part;
        const double volume = std::pow(10, placed.volumeDb / 20);
        for (std::size_t i = 0; i < heard.size(); ++i)
        {
            const auto at = placed.clip.sourceOffsetSamples + from + std::int64_t(i) - placed.start;
            const double expected = at < 0 || at >= std::ssize(file) ? 0 : double(file[std::size_t(at)]) * volume;
            if (std::abs(heard[i] - expected) > 0.05 * 0.1 * volume)
            {
                FAIL_CHECK("“" << name << "” does not go on at " << double(from + std::int64_t(i)) / rate
                               << " s of the mix, " << double(at) / rate << " s of its file: " << heard[i]
                               << " instead of " << expected << "\n"
                               << mix());
                return;
            }
        }
    }
    void checkVoiceGoesOn() const
    {
        const auto start = song(bridgeName).start;
        checkGoesOn(&Parts::voice, "Maré", start - 2 * rate, start + 2 * rate);
    }
    void checkBaseGoesOn() const
    {
        const auto start = song("Lume").start;
        checkGoesOn(&Parts::base, "Lume", start - 2 * rate, start + 2 * rate);
    }
    // What the sound device receives from now on, close to twice as fast as real life.
    void hearFor(int seconds, Parts &heard)
    {
        const auto until = heard.voice.size() + std::size_t(seconds) * rate;
        REQUIRE(waitUntil(
            [&] {
                for (int i = 0; i < 4; ++i)
                {
                    const auto audio = deliver();
                    for (int j = 0; j < block; ++j)
                        heard.hear(audio.getSample(0, j), audio.getSample(1, j));
                }
                turn();
                return heard.voice.size() >= until;
            },
            60000));
    }
};

struct Beats
{
    // In the order in which they are heard, each one once while it lasts. -1 is silence.
    std::vector<int> numbers;
    // Where each one starts, in seconds of the sound.
    std::vector<double> starts;
    // The level of the tones, in windows of 20 ms.
    double quietest = 1, loudest = 0;
};

// Reads the beats of the songs of Bridging. In a tone, the mean of the samples 8 before and 8 after each one is always
// the same part of it, and this part says which tone it is. Less than 100 ms is the way from one tone to the next.
Beats beatsIn(const std::vector<float> &sound)
{
    constexpr std::size_t window = rate / 50, step = window / 2, lag = 8, steps = 10;
    Beats beats;
    int last = -2;
    std::size_t count = 0;
    for (auto at = lag; at + window + lag <= sound.size(); at += step)
    {
        double power = 0, around = 0;
        for (auto i = at; i < at + window; ++i)
        {
            power += double(sound[i]) * sound[i];
            around += sound[i] * (double(sound[i - lag]) + sound[i + lag]) / 2;
        }
        const double level = std::sqrt(2 * power / window);
        beats.quietest = std::min(beats.quietest, level);
        beats.loudest = std::max(beats.loudest, level);
        const double turn = level < 0.005 ? 0 : std::acos(std::clamp(around / power, -1.0, 1.0)) / lag;
        const int number =
            level < 0.005 ? -1 : int(std::lround((turn * rate / (2 * std::numbers::pi) - firstTone) / toneStep));
        count = number == last ? count + 1 : 1;
        last = number;
        if (count == steps && (beats.numbers.empty() || beats.numbers.back() != number))
        {
            beats.numbers.push_back(number);
            beats.starts.push_back(double(at - (steps - 1) * step) / rate);
        }
    }
    return beats;
}

// At least this many beats, one after the other: none is heard again, missing or silent.
void checkInARow(const Beats &heard, std::size_t atLeast)
{
    REQUIRE_FALSE(heard.numbers.empty());
    std::vector<int> row(std::max(heard.numbers.size(), atLeast));
    std::iota(row.begin(), row.end(), heard.numbers.front());
    CHECK(heard.numbers == row);
}
} // namespace

TEST_CASE("The voice of a song goes on over the base of the next one, which goes on from where that base stopped",
          "[bridge]")
{
    // The songs of a group follow the beat of the first one. The second time, it is another song, and it makes these
    // two play at other speeds.
    const bool otherSpeeds = GENERATE(false, true);
    CAPTURE(otherSpeeds);
    Bridging session;
    if (otherSpeeds)
        session.addSteps("Farol", {.bpm = 122, .beats = 48});
    session.addSteps("Maré", {.volumeDb = -3});
    session.addSteps("Lume", {.bpm = otherSpeeds ? 124.0 : 120.0, .beats = 88, .volumeDb = -6});
    session.settle(otherSpeeds ? 3 : 2);

    CHECK(session.bridge()["text"].str() == "Mashup adicionado entre “Maré” e “Lume”.");
    std::vector<std::string> names{"Maré", bridgeName, "Lume"};
    if (otherSpeeds)
        names.insert(names.begin(), "Farol");
    session.requireMix(names);
    INFO(session.mix());
    const auto leaves = session.song("Maré"), mashup = session.song(bridgeName), enters = session.song("Lume");
    CHECK(mashup.end - mashup.start > 20 * rate);
    CHECK(mashup.end - mashup.start < 30 * rate);
    // Both are also heard alone.
    REQUIRE(leaves.end - leaves.start > 6 * rate);
    REQUIRE(enters.end - enters.start > 6 * rate);

    const auto from = mashup.start - 4 * rate, to = enters.start + 4 * rate;
    const auto played = mashup.start + bridgeEdge, silent = mashup.end - bridgeEdge;
    if (!otherSpeeds)
    {
        session.checkGoesOn(&Mashing::Parts::voice, "Maré", from, silent);
        session.checkGoesOn(&Mashing::Parts::base, "Lume", played, to);
        return;
    }
    const auto heard = session.partsBetween(from, to);
    const auto voice = beatsIn({heard.voice.begin(), heard.voice.begin() + (silent - from)});
    const auto base = beatsIn({heard.base.begin() + (played - from), heard.base.end()});
    checkInARow(voice, 50);
    checkInARow(base, 50);
    // Both on the beat of the group, as close as the app asks of two songs that play together.
    const auto isOnBeat = [&](const Beats &beats, std::int64_t start) {
        for (std::size_t i = 1; i < beats.starts.size(); ++i)
        {
            const double second = beats.starts[i] + double(start - from) / rate;
            CAPTURE(i, second);
            CHECK(std::abs(std::remainder(second - voice.starts[1], 60 / 122.0)) * 1000 < mix::kMaxBeatErrorMs);
        }
    };
    isOnBeat(voice, from);
    isOnBeat(base, played);
    // As loud as each song alone.
    for (const auto &[beats, song] : {std::pair{voice, leaves}, std::pair{base, enters}})
    {
        const double level = 0.1 * std::pow(10, song.volumeDb / 20);
        CHECK(beats.quietest > 0.9 * level);
        CHECK(beats.loudest < 1.1 * level);
    }
}

// The person reads the time of the verse in the synchronized lyrics (RF-40).
TEST_CASE("The voice ends at the verse that the person chose, and from there on the second song plays alone",
          "[bridge]")
{
    const bool isShort = GENERATE(false, true);
    CAPTURE(isShort);
    Bridging session;
    session.addSteps("Maré", {.beats = 120});
    // The base comes from further ahead in the queue.
    session.addSteps("Farol", {.beats = 72});
    session.addSteps("Lume", {.beats = 88});
    session.settle(3);
    // In the middle of a bar.
    constexpr double chosen = 41.5;
    Object limits{{"voiceEndSeconds", chosen}};
    if (isShort)
        limits.emplace("short", true);
    const auto answer = session.make("Maré", "Lume", limits);
    INFO(encode(answer));
    REQUIRE(answer["ok"].boolean());
    CHECK(session.waitEnd()["text"].str() == "Mashup adicionado entre “Maré” e “Lume”.");
    session.ready(4);
    session.requireMix({"Maré", bridgeName, "Lume", "Farol"});

    INFO(session.mix());
    const auto sung = session.song("Maré"), mashup = session.song(bridgeName);
    const auto end = mashup.end - sung.start + sung.clip.sourceOffsetSamples;
    CHECK(end <= chosen * rate + bridgeEdge);
    // The bars last 2 s.
    CHECK(end > (chosen - 2) * rate);
    CHECK(mashup.end - mashup.start > (isShort ? 20 : 24) * rate - bridgeEdge);
    CHECK(mashup.end - mashup.start < (isShort ? 20 : 24) * rate + bridgeEdge);
    session.checkGoesOn(&Mashing::Parts::voice, "Maré", mashup.start - 4 * rate, mashup.end - bridgeEdge);
    session.checkGoesOn(&Mashing::Parts::base, "Lume", mashup.start + bridgeEdge,
                        session.song("Lume").start + 4 * rate);
    // The app looks for the voice in the 30 s before that point, and separates nothing after it. At most half a second
    // more on each side of a part.
    CHECK(session.separator->askedFrames <= (30 + 24 + 2) * rate);
}

TEST_CASE("A mashup asked for while its first song plays goes in ahead of it, and Next goes on from where it is",
          "[bridge]")
{
    Bridging session;
    session.addSteps("Maré", {.beats = 120});
    session.addSteps("Lume");
    session.settle(2);
    session.playFrom(1);
    session.start();
    // Slower than real life, so that a busy machine still has time.
    REQUIRE(waitUntil(
        [&] {
            session.listen();
            session.turn();
            return session.songs().size() == 3;
        },
        60000));
    session.requireMix({"Maré", bridgeName, "Lume"});

    // From close to the change, through it and into the mashup.
    session.playFrom(int(session.song(bridgeName).start / rate) - 3);
    Mashing::Parts heard;
    session.hearFor(8, heard);
    checkInARow(beatsIn(heard.voice), 14);
    session.act("next", "change", "cut");
    session.hearFor(4, heard);
    CHECK(session.page()["playback"]["song"]["name"].str() == "Lume");
    // The base of the mashup, and then the one of the song.
    checkInARow(beatsIn({heard.base.begin() + 5 * rate, heard.base.end()}), 12);
}

TEST_CASE("Whatever changes in the queue around a mashup, nothing is missing or heard twice, also after opening it",
          "[bridge]")
{
    Bridging session;
    // The first song of a queue cannot leave it, even when it does not play yet.
    session.addSteps("Farol", {.beats = 72});
    session.addSteps("Maré");
    session.addSteps("Lume", {.beats = 88});
    session.settle(3);
    const auto voice = session.place("Maré"), base = session.place("Lume");
    // Chosen by the person, half as long as the one of the app. It waits while something else is between the two
    // (ADR 0013).
    const ChosenTransition chosen{TransitionType::BassSwap, 8, voice};
    REQUIRE(session.bus().execute(SetChosenTransitionCommand{base, chosen}).ok);
    session.settle(3);
    const auto without = session.places();
    REQUIRE(without[1].transition->type == chosen.type);
    REQUIRE(without[1].transition->lengthBeats == chosen.beats);

    session.bridge();
    session.requireMix({"Farol", "Maré", bridgeName, "Lume"});
    const auto again = session.make("Maré", "Lume");
    REQUIRE_FALSE(again["ok"].boolean());
    CHECK(again["error"]["message"].str() == "“Maré” e “Lume” já têm um mashup entre elas.");
    const auto whole = session.bus().snapshot();
    session.step("undo", 3);
    CHECK((session.places() == without));
    session.step("redo", 4);
    CHECK((session.bus().snapshot() == whole));

    session.chosen = toPath(session.child("Fim de tarde"));
    REQUIRE(session.save("saveProject")["ok"].boolean());
    session.openAgain("Fim de tarde");
    session.ready(4);
    CHECK((session.bus().snapshot() == whole));
    session.checkVoiceGoesOn();
    session.checkBaseGoesOn();

    // Songs joined by a ready bridge behave as a single block (#611):
    // neither endpoint can be removed directly, nothing can be inserted between them,
    // and moving either song moves the whole block together (with undo/redo).
    const auto mashup = session.song(bridgeName).entryId;
    const auto undo = [&] {
        session.step("undo", 4);
        CHECK((session.bus().snapshot() == whole));
    };

    // Removing either endpoint directly is refused; the block stays intact.
    const auto removeVoice = session.room->remove(voice);
    REQUIRE(removeVoice.has_value());
    CHECK(removeVoice->message == room::kInMashup);
    const auto removeBase = session.room->remove(base);
    REQUIRE(removeBase.has_value());
    CHECK(removeBase->message == room::kInMashup);
    CHECK((session.bus().snapshot() == whole));

    // Playing the second song directly is refused so the block is not split.
    const auto playBase = session.room->playSong(base, room::SongChange::Cut);
    REQUIRE(playBase.has_value());
    CHECK(playBase->message == room::kPlayInMashup);

    // Only removing the bridge itself (e.g. clicking ×) unlinks the two songs, restoring the original transition.
    session.act("removeSong", "songId", mashup);
    session.ready(3);
    CHECK((session.places() == without));
    undo();

    // Add another upcoming song to test split refusal and moving the whole block around it.
    session.addSteps("Brisa", {.beats = 72});
    session.ready(5);
    const auto brisa = session.place("Brisa");
    const auto withBrisa = session.bus().snapshot();

    // Inserting another song in the middle of the mashup block is refused.
    const auto splitAfterVoice = session.room->move(brisa, voice);
    REQUIRE(splitAfterVoice.has_value());
    CHECK(splitAfterVoice->message == room::kSplitsMashup);
    const auto splitAfterBridge = session.room->move(brisa, mashup);
    REQUIRE(splitAfterBridge.has_value());
    CHECK(splitAfterBridge->message == room::kSplitsMashup);
    CHECK((session.bus().snapshot() == withBrisa));

    // Moving either endpoint moves the whole [Maré, bridge, Lume] block together, and undo/redo preserves it.
    REQUIRE_FALSE(session.room->move(voice, brisa));
    session.ready(5);
    session.requireMix({"Farol", "Brisa", "Maré", bridgeName, "Lume"});
    session.checkVoiceGoesOn();
    session.checkBaseGoesOn();
    session.step("undo", 5);
    CHECK((session.bus().snapshot() == withBrisa));
    session.step("redo", 5);
    session.requireMix({"Farol", "Brisa", "Maré", bridgeName, "Lume"});
    session.step("undo", 5);
    // Moving by the second endpoint moves the same block as a unit.
    REQUIRE_FALSE(session.room->move(base, brisa));
    session.ready(5);
    session.requireMix({"Farol", "Brisa", "Maré", bridgeName, "Lume"});
    session.checkVoiceGoesOn();
    session.checkBaseGoesOn();
    session.step("undo", 5);
    CHECK((session.bus().snapshot() == withBrisa));
}

// What the person did when they heard the same passage twice (#595).
TEST_CASE("Separating a pending bridge leaves the three original songs in playback order", "[bridge]")
{
    Bridging session;
    session.addSteps("Maré", {.volumeDb = -3});
    session.addSteps("Lume", {.beats = 88, .volumeDb = -6});
    session.addSteps("Farol", {.beats = 72});
    session.settle(3);
    const auto voice = session.place("Maré"), base = session.place("Lume"), other = session.place("Farol");
    session.separator->hold = true;
    session.start();
    session.waitStep("separating");
    REQUIRE_FALSE(session.room->move(other, voice));
    session.separator->hold = false;
    CHECK(session.waitEnd()["text"].str().find("não estão mais em seguida") != std::string::npos);
    session.ready(3);
    session.requireMix({"Maré", "Farol", "Lume"});

    // A fresh request after restoring the pair must still play each passage once.
    REQUIRE_FALSE(session.room->move(other, base));
    session.ready(3);
    session.bridge();
    session.ready(4);
    session.requireMix({"Maré", bridgeName, "Lume", "Farol"});
    session.checkVoiceGoesOn();
    session.checkBaseGoesOn();
}

TEST_CASE("Somebody sings in the whole mashup, even when the loudest part of the song has no voice", "[bridge]")
{
    const bool sings = GENERATE(true, false);
    CAPTURE(sings);
    Bridging session;
    session.addSteps("Maré", {.beats = 96, .singsFrom = sings ? 40 : 97});
    session.addSteps("Lume");
    session.settle(2);
    if (!sings)
    {
        const auto queue = session.bus().queue();
        session.start();
        CHECK(session.waitEnd()["text"].str() ==
              "Ninguém canta no trecho escolhido de “Maré”. Escolha outra música para a voz.");
        CHECK((session.bus().queue() == queue));
        return;
    }
    session.bridge();
    session.requireMix({"Maré", bridgeName, "Lume"});
    const auto mashup = session.song(bridgeName);
    checkInARow(beatsIn(session.partsBetween(mashup.start + bridgeEdge, mashup.end - bridgeEdge).voice), 38);
}

TEST_CASE("A mashup that is late for the song that plays stays out of the queue, and the app says why", "[bridge]")
{
    Bridging session;
    session.addSteps("Maré");
    session.addSteps("Lume", {.beats = 88});
    session.settle(2);
    const auto queue = session.bus().queue();
    session.playFrom(1);
    session.separator->hold = true;
    session.start();
    session.waitStep("separating");
    // Less than the 20 s of a mashup are left of this song of 40 s.
    session.playFrom(27);
    session.separator->hold = false;

    const std::string late = "“Maré” já passou do ponto em que o mashup entraria.";
    const auto notice = session.waitEnd();
    CHECK(notice["text"].str() == late);
    CHECK(notice["tone"].str() != "success");
    session.finishJobs();
    session.turns(20);
    CHECK(session.bus().snapshot().media.size() == 2);
    CHECK((session.bus().queue() == queue));
    // From then on, before separating anything.
    const auto again = session.make("Maré", "Lume");
    REQUIRE_FALSE(again["ok"].boolean());
    CHECK(again["error"]["message"].str() == late);
}

TEST_CASE("When a mashup comes back after its place went by, the voice goes on in it from where it is", "[bridge]")
{
    Bridging session;
    session.addSteps("Maré", {.beats = 96});
    session.addSteps("Lume", {.beats = 88});
    session.settle(2);
    session.bridge();
    const auto place = session.song(bridgeName).start;
    session.step("undo", 2);
    session.playFrom(int(place / rate) + 2);
    session.step("redo", 3);

    session.requireMix({"Maré", bridgeName, "Lume"});
    INFO(session.mix());
    const auto late = session.song(bridgeName);
    CHECK(late.start > place + 2 * rate);
    checkInARow(beatsIn(session.partsBetween(place - 4 * rate, late.end - bridgeEdge).voice), 54);
    session.checkBaseGoesOn();
}

TEST_CASE("Two quiet recordings make a mashup that plays, and the queue goes on changing around it", "[bridge]")
{
    Bridging session;
    // A track cannot get more than this, and the app gives that much to a recording that is quiet most of the time. The
    // loudest instants of the voice of one and of the base of the other do not fit together below full scale.
    session.addSteps("Maré", {.volumeDb = kMaxVolumeDb, .voiceLevel = 0.7});
    session.addSteps("Lume", {.beats = 88, .volumeDb = kMaxVolumeDb, .baseLevel = 0.7});
    session.settle(2);
    session.bridge();
    session.requireMix({"Maré", bridgeName, "Lume"});

    session.addSteps("Farol", {.beats = 72});
    session.addSteps("Brisa", {.beats = 72});
    session.ready(5);
    session.requireMix({"Maré", bridgeName, "Lume", "Farol", "Brisa"});
    CHECK(session.room->move(session.place("Farol"), session.place("Maré")).has_value());
    REQUIRE_FALSE(session.room->move(session.place("Brisa"), session.place("Lume")));
    session.ready(5);
    session.requireMix({"Maré", bridgeName, "Lume", "Brisa", "Farol"});
    session.act("removeSong", "songId", session.place("Brisa"));
    session.act("removeSong", "songId", session.place("Farol"));
    session.ready(3);
    session.requireMix({"Maré", bridgeName, "Lume"});
}

TEST_CASE("Neither shuffle nor the automatic order parts a mashup from the two songs around it", "[bridge]")
{
    const bool shuffles = GENERATE(true, false);
    CAPTURE(shuffles);
    Bridging session;
    if (!shuffles)
        session.ordering.inBackground = [](const std::function<void()> &work) { work(); };
    session.openRoom();
    session.addSteps("Maré");
    session.addSteps("Lume", {.bpm = 124});
    session.settle(2);
    // Whichever the app puts first.
    const auto before = session.songs();
    session.bridge(before[0].name, before[1].name);
    // The first of the two and what comes right after it.
    const auto together = [&] {
        std::vector<std::string> names;
        const auto all = session.songs();
        for (auto song = std::ranges::find(all, before[0].entryId, &room::PlacedSong::entryId);
             song != all.end() && names.size() < 3; ++song)
            names.push_back(song->name);
        return names;
    };
    const std::vector<std::string> expected{
        before[0].name, "Voz de " + before[0].name + " com a base de " + before[1].name, before[1].name};
    REQUIRE(together() == expected);

    // They are closer to the first song than the second one is, so the app would put them between the two.
    for (const int beats : {64, 68, 72, 76})
        session.addSteps("Farol " + std::to_string(beats), {.beats = beats});
    session.ready(7);
    CHECK(together() == expected);
    for (int i = 0; shuffles && i < 3; ++i)
        for (const bool on : {true, false})
        {
            CAPTURE(i, on);
            session.act("setShuffle", "on", on);
            session.ready(7);
            CHECK(together() == expected);
        }
}

TEST_CASE("The first mashups that the app proposes are between songs in a row", "[bridge]")
{
    Bridging session;
    session.addSteps("Maré");
    // Long enough for a mashup on each side of it.
    session.addSteps("Lume", {.bpm = 124, .beats = 128});
    session.addSteps("Farol", {.beats = 88});
    session.settle(3);
    const auto pairs = [&] {
        session.ok(ask("chooseMashup"));
        const auto page = session.page();
        const auto nameOf = [&](const Json &id) {
            const auto all = session.songs();
            const auto song = std::ranges::find(all, id.str(), &room::PlacedSong::entryId);
            return song == all.end() ? "nothing" : song->name;
        };
        std::vector<std::string> found;
        for (const auto &pair : page["mashup"]["pairs"].array())
            found.push_back(nameOf(pair["voiceId"]) + " over " + nameOf(pair["baseId"]));
        session.ok(ask("cancelMashup"));
        return found;
    };
    const auto all = pairs();
    CAPTURE(all);
    REQUIRE(all.size() > 2);
    CHECK(std::set(all.begin(), all.begin() + 2) == std::set<std::string>{"Maré over Lume", "Lume over Farol"});

    // One that is already there is not proposed again.
    session.bridge();
    const auto left = pairs();
    CAPTURE(left);
    REQUIRE_FALSE(left.empty());
    CHECK(left.front() == "Lume over Farol");
    CHECK(std::ranges::count(left, "Maré over Lume") == 0);
}
