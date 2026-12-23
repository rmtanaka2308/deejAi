// Acceptance tests for the first Sala that plays: files from the disk go in, and the sound of a simulated device comes
// out. Each song is a constant level, so the level says which song is heard and any gap or cut shows.
#include "ImportJob.h"
#include "PlatformFile.h"
#include "PlaybackSession.h"
#include "ProjectAnalyses.h"
#include "Room.h"
#include "TestDevice.h"
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cmath>
#include <juce_audio_formats/juce_audio_formats.h>

namespace
{
using namespace deejai;

constexpr int rate = 48000, block = 256;
// Without a reliable beat, songs change with a crossfade of 3 s (ADR 0009).
constexpr int crossfade = 3 * rate;
// 16-bit PCM and the fades are far more exact than this.
constexpr float tolerance = 0.01f;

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
    std::unique_ptr<room::Room> room;

    Sala()
    {
        REQUIRE(folder.getChildFile("project").createDirectory());
        const auto project = path("project");
        JobManager::Options options;
        options.prepare = [this, project](const JobRequest &request, const CommandBus &current) {
            if (const auto *analyze = std::get_if<AnalyzeJob>(&request))
                return analyses->prepare(*analyze);
            return media::prepareImportJob(request, current, project);
        };
        options.onChange = [this](const JobStatus &status) {
            analyses->jobChanged(status);
            room->jobChanged(status);
        };
        jobs = std::make_unique<JobManager>(bus, std::move(options));
        // Without the model, every analysis fails. The songs must play anyway.
        analyses = std::make_unique<media::ProjectAnalyses>(*jobs, bus, project, project / "missing.onnx");
        auto manager = std::make_unique<TestManager>();
        devices = manager.get();
        playback = std::make_unique<PlaybackSession>(
            bus, [project](const std::string &file) { return project / media::detail::utf8ToPath(file); },
            std::move(manager));
        room = std::make_unique<room::Room>(bus, *jobs, *playback, *analyses, [] {});
    }
    ~Sala()
    {
        room.reset();
        playback.reset();
        analyses.reset();
        jobs.reset();
        folder.deleteRecursively();
    }

    std::filesystem::path path(const juce::String &name) const
    {
        return media::detail::utf8ToPath(folder.getChildFile(name).getFullPathName().toStdString());
    }
    // Returns the absolute path, as a file picker would.
    std::string song(const juce::String &name, float level, double seconds)
    {
        const auto file = folder.getChildFile(name);
        const int frames = int(seconds * rate);
        juce::AudioBuffer<float> buffer(2, frames);
        for (int ch = 0; ch < 2; ++ch)
            std::fill_n(buffer.getWritePointer(ch), frames, level);
        std::unique_ptr<juce::OutputStream> stream(file.createOutputStream().release());
        REQUIRE(stream);
        auto writer = juce::WavAudioFormat{}.createWriterFor(
            stream, juce::AudioFormatWriterOptions{}.withSampleRate(rate).withNumChannels(2).withBitsPerSample(16));
        REQUIRE(writer);
        REQUIRE(writer->writeFromAudioSampleBuffer(buffer, 0, frames));
        return file.getFullPathName().toStdString();
    }

    void turn()
    {
        juce::MessageManager::getInstance()->runDispatchLoopUntil(1);
        jobs->pump();
        room->update();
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
        const auto low = std::min(from, to) - tolerance, high = std::max(from, to) + tolerance;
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
    Id id(const std::string &name) const
    {
        for (const auto &queued : room->state().queue)
            if (queued.song.name == name)
                return queued.song.id;
        FAIL("Not in the queue: " << name);
        return {};
    }
    std::uint64_t blocks = 0;
};

using Names = std::vector<std::string>;

TEST_CASE("Ten files become one mix, in the order they were chosen, without silence between them", "[room]")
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

TEST_CASE("A file that does not open leaves the queue with a warning, and the others play", "[room]")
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

TEST_CASE("Changing what comes next never touches the song that plays", "[room]")
{
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 12), sala.song("b.wav", 0.2f, 7), sala.song("c.wav", 0.35f, 7)}, 3);
    sala.play();
    sala.hearOnly(0.5f, 1);

    // Each edit is heard for a while, because the engine finishes it after the call.
    sala.room->add({sala.song("d.wav", 0.25f, 7)});
    sala.hearOnly(0.5f, 1.5);
    REQUIRE(sala.waitUntil([&] { return sala.next() == Names{"b", "c", "d"}; }));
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
    sala.hearOnly(0.5f, 0.5);
    REQUIRE(sala.bus.redo(review).ok);
    REQUIRE(sala.next() == Names{"c", "b", "d"});
    sala.hearOnly(0.5f, 0.5);

    sala.hearChange(0.5f, 0.35f, 10);
    REQUIRE(sala.now() == "c");
    REQUIRE(sala.next() == Names{"b", "d"});
}

TEST_CASE("Next changes songs in a few seconds, without silence, and only once", "[room]")
{
    Sala sala;
    sala.add({sala.song("a.wav", 0.5f, 30), sala.song("b.wav", 0.2f, 9)}, 2);
    sala.add({sala.song("c.wav", 0.35f, 9)}, 3);
    sala.play();
    sala.hearOnly(0.5f, 1);

    REQUIRE_FALSE(sala.room->next());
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

TEST_CASE("While the music plays, what was heard cannot be undone, and pausing frees it", "[room]")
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
} // namespace
