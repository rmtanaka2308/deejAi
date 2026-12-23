// Acceptance tests for F1-27, part 1: the session plays the project through the contract.
#include "CommandBridge.h"
#include "ImportJob.h"
#include "Json.h"
#include "MasterLimiter.h"
#include "PlatformFile.h"
#include "PlaybackSession.h"
#include "ProjectAnalyses.h"
#include "TestDevice.h"
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cmath>
#include <fstream>
#include <juce_audio_formats/juce_audio_formats.h>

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

// 16-bit PCM represents both levels exactly.
void writeConstantWav(const juce::File &file, float level, int frames)
{
    juce::AudioBuffer<float> buffer(2, frames);
    for (int ch = 0; ch < 2; ++ch)
        std::fill_n(buffer.getWritePointer(ch), frames, level);
    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> stream(file.createOutputStream().release());
    REQUIRE(stream);
    auto writer = format.createWriterFor(
        stream, juce::AudioFormatWriterOptions{}.withSampleRate(rate).withNumChannels(2).withBitsPerSample(16));
    REQUIRE(writer);
    REQUIRE(writer->writeFromAudioSampleBuffer(buffer, 0, frames));
}

struct Session
{
    juce::ScopedJuceInitialiser_GUI gui;
    juce::File folder =
        juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("deejai-session", {}, false);
    CommandBus bus;
    std::unique_ptr<JobManager> jobs;
    TestManager *devices = nullptr;
    std::unique_ptr<PlaybackSession> playback;
    std::unique_ptr<media::ProjectAnalyses> analyses;
    BridgeServices services;

    explicit Session(bool withDevice = true)
    {
        REQUIRE(folder.getChildFile("project").createDirectory());
        REQUIRE(folder.getChildFile("input").createDirectory());
        JobManager::Options options;
        options.prepare = [this](const JobRequest &request, const CommandBus &current) {
            if (const auto *analyze = std::get_if<AnalyzeJob>(&request))
                return analyses->prepare(*analyze);
            return media::prepareImportJob(request, current, toPath(folder.getChildFile("project")));
        };
        options.onChange = [this](const JobStatus &status) {
            if (analyses)
                analyses->jobChanged(status);
        };
        jobs = std::make_unique<JobManager>(bus, std::move(options));
        const auto project = toPath(folder.getChildFile("project"));
        analyses = std::make_unique<media::ProjectAnalyses>(*jobs, bus, project, project / "missing.onnx");
        services.analyses = analyses.get();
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
            std::move(manager));
        services.jobs = jobs.get();
        services.transport = playback.get();
    }
    ~Session()
    {
        playback.reset();
        analyses.reset();
        jobs.reset();
        folder.deleteRecursively();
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

TEST_CASE("The screen builds an audible transition and replaces one song in one undo step", "[session]")
{
    Session session;
    const auto a = session.import("a.wav", levelA, lengthA);
    const auto b = session.import("b.wav", levelB, lengthB);
    const auto replace = [&](const char *slot, const Id &media) {
        const auto snapshot = session.folder.getChildFile("snapshot.json");
        const auto project = session.ok(Object{{"op", "readProject"}})["project"];
        REQUIRE(snapshot.replaceWithText(juce::String::fromUTF8(encode(project).c_str())));
        juce::ChildProcess node;
        const auto script = juce::File(__FILE__).getSiblingFile("arrange.mjs");
        REQUIRE(node.start(juce::StringArray{"node", "--experimental-strip-types", script.getFullPathName(),
                                             snapshot.getFullPathName(), slot, media},
                           juce::ChildProcess::wantStdOut));
        const auto commands = parse(node.readAllProcessOutput().toStdString());
        REQUIRE_FALSE(commands.array().empty());
        session.ok(Object{{"op", "executeGroup"}, {"label", "Passagem"}, {"commands", commands}});
    };
    replace("first", a);
    replace("second", b);
    const auto before = session.bus.snapshot();
    REQUIRE(before.tracks.size() == 2);
    for (const auto &track : before.tracks)
        REQUIRE(track.clips.size() == 1);
    session.transport(Object{{"op", "play"}});
    REQUIRE(waitUntil([&] { return session.deliver().getMagnitude(0, block) > 0.01f; }));
    for (int sample : {beat, startB + fade / 2, 5 * beat})
        requireLevels(session, sample);
    session.transport(Object{{"op", "stop"}});
    replace("first", b);
    const auto after = session.bus.snapshot();
    REQUIRE(after.tracks.size() == 2);
    for (const auto &track : after.tracks)
    {
        REQUIRE(track.clips.size() == 1);
        REQUIRE(track.clips.front().mediaId == b);
    }
    REQUIRE(after.tracks[1].clips.front().id == before.tracks[1].clips.front().id);
    REQUIRE(after.tracks[1].clips.front().startBeat == 3.0);
    session.ok(Object{{"op", "undo"}});
    REQUIRE(session.bus.snapshot() == before);
    session.ok(Object{{"op", "redo"}});
    REQUIRE(session.bus.snapshot() == after);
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
} // namespace
