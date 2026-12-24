// Acceptance tests for F1-27, part 1: the session plays the project through the contract. Then those for F1-17, part 2:
// the songs that play at another speed are prepared and heard by themselves.
#include "CommandBridge.h"
#include "ImportJob.h"
#include "Json.h"
#include "MasterLimiter.h"
#include "PlatformFile.h"
#include "PlaybackSession.h"
#include "ProjectAnalyses.h"
#include "ProjectStretches.h"
#include "Room.h"
#include "TestDevice.h"
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cmath>
#include <juce_audio_formats/juce_audio_formats.h>
#include <numbers>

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

void writeWav(const juce::File &file, const juce::AudioBuffer<float> &buffer)
{
    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> stream(file.createOutputStream().release());
    REQUIRE(stream);
    auto writer = format.createWriterFor(
        stream, juce::AudioFormatWriterOptions{}.withSampleRate(rate).withNumChannels(2).withBitsPerSample(16));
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
    CommandBus bus;
    std::unique_ptr<JobManager> jobs;
    TestManager *devices = nullptr;
    std::unique_ptr<PlaybackSession> playback;
    std::unique_ptr<media::ProjectAnalyses> analyses;
    std::unique_ptr<media::ProjectStretches> stretches;
    juce::TimedCallback stretchClock{[this] { stretches->update(playback->status().sample); }};
    std::unique_ptr<room::Room> room;
    // What the page receives without asking.
    std::vector<Json> roomEvents;
    BridgeServices services;

    explicit Session(bool withDevice = true)
    {
        REQUIRE(folder.getChildFile("project").createDirectory());
        REQUIRE(folder.getChildFile("input").createDirectory());
        open(withDevice);
    }
    ~Session()
    {
        close();
        folder.deleteRecursively();
    }

    void open(bool withDevice = true)
    {
        JobManager::Options options;
        options.prepare = [this](const JobRequest &request, const CommandBus &current) {
            if (const auto *analyze = std::get_if<AnalyzeJob>(&request))
                return analyses->prepare(*analyze);
            if (const auto *stretch = std::get_if<StretchJob>(&request))
                return stretches->prepare(*stretch);
            auto prepared = media::prepareImportJob(request, current, toPath(folder.getChildFile("project")));
            // Nobody hears a constant level, so its loudness says nothing about its volume.
            if (auto *job = std::get_if<JobDefinition>(&prepared))
                job->run = [read = std::move(job->run)](JobContext &context) {
                    auto outcome = read(context);
                    if (auto *done = std::get_if<JobSuccess>(&outcome))
                        std::get<ImportResult>(done->result).gainDb = 0;
                    return outcome;
                };
            return prepared;
        };
        options.onChange = [this](const JobStatus &status) {
            if (analyses)
                analyses->jobChanged(status);
            if (stretches)
                stretches->jobChanged(status);
            if (room)
                room->jobChanged(status);
        };
        jobs = std::make_unique<JobManager>(bus, std::move(options));
        const auto project = toPath(folder.getChildFile("project"));
        analyses = std::make_unique<media::ProjectAnalyses>(*jobs, bus, project, project / "missing.onnx");
        services.analyses = analyses.get();
        media::ProjectStretches::Options stretching;
        stretching.projectDirectory = project;
        stretching.cacheDirectory = toPath(speedCache());
        stretching.onChange = [this] { playback->stretchedChanged(); };
        stretches = std::make_unique<media::ProjectStretches>(*jobs, bus, std::move(stretching));
        auto manager = std::make_unique<TestManager>();
        REQUIRE(manager->getAvailableDeviceTypes().size() == 1);
        if (!withDevice)
            manager->type->current = {};
        devices = manager.get();
        playback = std::make_unique<PlaybackSession>(
            bus,
            [this](const std::string &path) {
                return toPath(folder.getChildFile("project")) / media::detail::utf8ToPath(path);
            },
            std::move(manager),
            [this](const Id &media, double speed) -> std::optional<StretchedFile> {
                auto file = stretches->find(media, speed);
                return file ? std::optional(StretchedFile{file->path, file}) : std::nullopt;
            });
        services.jobs = jobs.get();
        services.transport = playback.get();
        stretchClock.startTimerHz(4);
    }
    // The order matters: the engine closes the files, their owner stops the preparations, and the jobs end.
    void close()
    {
        stretchClock.stopTimer();
        services.reviewHistory = nullptr;
        services.room = nullptr;
        services.transport = nullptr;
        services.analyses = nullptr;
        services.jobs = nullptr;
        room.reset();
        playback.reset();
        stretches.reset();
        analyses.reset();
        jobs.reset();
    }
    juce::File speedCache() const
    {
        return folder.getChildFile("project/cache/velocidade");
    }

    void openRoom()
    {
        room = std::make_unique<room::Room>(bus, *jobs, *playback, *analyses, [this] {
            auto now = parse(encodeRoom(services));
            validate(now, definitions()["RoomStatus"]);
            // Or the page would ignore it.
            REQUIRE((roomEvents.empty() || now["revision"].number() > roomEvents.back()["revision"].number()));
            roomEvents.push_back(std::move(now));
        });
        services.room = room.get();
        services.reviewHistory = [this](const auto &current, const auto &proposed) {
            return room->review(current, proposed);
        };
    }
    // What the app does by itself between two requests.
    void turn()
    {
        pump(1);
        jobs->pump();
        room->update();
    }

    Json send(const Object &request)
    {
        std::optional<std::string> reply;
        handleRequest(bus, encode(request), services, [&](std::string text) {
            REQUIRE_FALSE(reply);
            reply = std::move(text);
        });
        REQUIRE(reply);
        INFO(*reply);
        auto result = parse(*reply);
        validate(result, definitions()["Response"]);
        REQUIRE(result["revision"].number() == bus.revision());
        return result;
    }
    Json ok(const Object &request)
    {
        auto result = send(request);
        INFO(encode(result));
        REQUIRE(result["ok"].boolean());
        return result;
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
};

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
    REQUIRE_FALSE(session.bus.canUndo());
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
} // namespace
