// Acceptance tests for a song that already played and goes back to the queue (RF-30, #285): Room::requeueSong(). The
// clock is simulated, and what is heard comes from the real engine, which renders the project.
#include "JobManager.h"
#include "PlaybackEngine.h"
#include "ProjectSession.h"
#include "Room.h"
#include "TestMusic.h"
#include "Timeline.h"
#include <algorithm>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <iterator>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_events/juce_events.h>
#include <map>
#include <memory>
#include <numbers>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace
{
using namespace deejai;
using Sound = std::vector<float>;

constexpr int rate = 48000;
// Nothing is known of the beats, so each change is a crossfade of 3 s (ADR 0009). The songs a, b, c and d start at 0,
// 9, 18 and 27 s, and "b" plays alone from 12 to 18 s.
constexpr int songSeconds = 12;
constexpr double kInB = 14;

constexpr auto kNotOver = "Só dá para colocar de novo na fila uma música que já terminou de tocar.",
               kIsBack = "Esta música já voltou para a fila.", kNotInQueue = "Esta música não está mais na fila.",
               kIsNear = "A troca para esta música já vai começar.",
               kIsFull = "Por enquanto, a fila aceita até 100 músicas.";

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

// Gone with the test.
struct Folder
{
    const std::filesystem::path path = std::filesystem::temp_directory_path() / ("deejai-requeue-" + generateId());

    ~Folder()
    {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

// A project on the disk whose songs were already read, with the Sala on top of it.
struct Sala
{
    const juce::ScopedJuceInitialiser_GUI gui{};
    const Folder folder{};
    // Only with it the app knows the songs by their analyses, and chooses their order. Then they have no sound.
    const bool ordersQueue;
    std::map<Id, std::shared_ptr<const media::AudioAnalysis>> tunes{};
    std::vector<std::function<void()>> calculations{};
    int calculated = 0;

    struct Analyses final : SongAnalyses
    {
        explicit Analyses(const Sala &owner) : sala(owner)
        {
        }
        const Sala &sala;

        Status read(const Id &mediaId, const std::optional<Range> &) const override
        {
            Status status;
            if (sala.tunes.contains(mediaId))
                status.state = State::Ready;
            return status;
        }
    } analyses{*this};
    Clock clock{};
    std::unique_ptr<ProjectSession> project = std::make_unique<ProjectSession>();
    std::unique_ptr<JobManager> jobs{};
    std::unique_ptr<room::Room> room{};

    explicit Sala(const std::string &names, bool automaticOrder = false) : ordersQueue(automaticOrder)
    {
        REQUIRE(project->createProject(folder.path, {generateId(), "Requeue", rate, 120, {4, 4}}).ok);
        openRoom();
        for (const auto name : names)
            add(std::string(1, name));
    }
    ~Sala()
    {
        room.reset();
        jobs.reset();
    }

    CommandBus &bus() const
    {
        return project->bus();
    }
    void openRoom()
    {
        clock.now = {Transport::State::stopped, 0, rate, true};
        JobManager::Options options;
        // Every song is in the project already, and one that goes back is not read again.
        options.prepare = [](const JobRequest &, const CommandBus &) -> JobManager::Preparation {
            FAIL("Nothing should be read");
            return Id{};
        };
        jobs = std::make_unique<JobManager>(bus(), std::move(options));
        room::Rhythm rhythm;
        room::Ordering ordering;
        if (ordersQueue)
        {
            rhythm = {[this](const Id &media) { return tunes.at(media); }, [](const Id &, double) { return true; }};
            ordering.inBackground = [this](std::function<void()> work) { calculations.push_back(std::move(work)); };
        }
        room = std::make_unique<room::Room>(
            bus(), *jobs, clock, analyses, [] {}, std::function<void()>{}, std::move(rhythm), std::move(ordering));
    }
    // Another day.
    void openAgain()
    {
        REQUIRE(project->saveProject().ok);
        room.reset();
        jobs.reset();
        project.reset();
        project = std::make_unique<ProjectSession>();
        const auto opened = project->openProject(folder.path);
        INFO((opened.error ? opened.error->message : ""));
        REQUIRE(opened.ok);
        openRoom();
        turns();
    }

    // Enough for the app to do all that it still wants to do.
    void turns()
    {
        for (int i = 0; i < 12; ++i)
        {
            for (const auto &work : std::exchange(calculations, {}))
            {
                work();
                ++calculated;
            }
            room->update();
        }
    }
    // One step of the person, as each file that they add is.
    void add(const std::string &name, double bpm = 120, const char *key = "8A")
    {
        const auto media = generateId(), entry = generateId();
        const auto file = "media/" + name + ".wav";
        std::int64_t length = songSeconds * rate;
        if (ordersQueue)
        {
            auto tune = std::make_shared<const media::AudioAnalysis>(mix::test::music(name, bpm, key));
            length = tune->durationSamples;
            tunes[media] = std::move(tune);
        }
        else
            write(file, 200 + 60 * (name.front() - 'a'));
        REQUIRE(bus()
                    .executeGroup("Add", {ImportMediaCommand{media, file, {}, length},
                                          AddToQueueCommand{entry, name + ".wav"}, LinkQueueEntryCommand{entry, media}})
                    .ok);
        turns();
    }
    // The pitch rises all the time, so what is heard tells the exact place of the song.
    void write(const std::string &file, double hz) const
    {
        juce::AudioBuffer<float> audio(2, songSeconds * rate);
        for (int n = 0; n < audio.getNumSamples(); ++n)
        {
            const auto at = double(n) / rate;
            const auto value = float(0.3 * std::sin(2 * std::numbers::pi * (hz * at + 10 * at * at)));
            for (int ch = 0; ch < 2; ++ch)
                audio.setSample(ch, n, value);
        }
        const auto path = folder.path / file;
        std::filesystem::create_directories(path.parent_path());
        const auto text = path.u8string();
        const juce::File target(juce::String::fromUTF8(reinterpret_cast<const char *>(text.c_str())));
        std::unique_ptr<juce::OutputStream> stream(target.createOutputStream().release());
        REQUIRE(stream);
        auto writer = juce::WavAudioFormat{}.createWriterFor(
            stream, juce::AudioFormatWriterOptions{}.withSampleRate(rate).withNumChannels(2).withBitsPerSample(16));
        REQUIRE(writer);
        REQUIRE(writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples()));
    }

    // The playback is there, and the app notices.
    void playAt(double seconds)
    {
        clock.now.state = Transport::State::playing;
        clock.now.sample = std::llround(seconds * rate);
        turns();
    }
    // A song that is not in the mix fails the test.
    room::PlacedSong placed(const Id &entry) const
    {
        const auto songs = room::readTimeline(bus().snapshot()).songs;
        const auto found = std::ranges::find(songs, entry, &room::PlacedSong::entryId);
        REQUIRE(found != songs.end());
        return *found;
    }
    // Plays this entry alone, past the change that brings it in.
    void playInside(const Id &entry)
    {
        playAt(double(placed(entry).start) / rate + 4);
    }
    // The whole mix up to there, without moving the playback.
    Sound sound(double seconds) const
    {
        PlaybackEngine engine([this](const std::string &file) { return folder.path / file; });
        engine.apply(bus().snapshot());
        return engine.render(0, int(seconds * rate))[0];
    }

    // What the person sees: the songs that played, the one that plays (two during a change) and the next ones.
    std::string screen() const
    {
        const auto state = room->state();
        std::string text;
        for (const auto &song : state.played)
            text += song.name + " ";
        text += "| " + state.playback.value().song.name;
        if (state.playback->mix)
            text += ">" + state.playback->mix->to.name;
        text += " |";
        for (const auto &song : state.queue)
            text += " " + song.song.name;
        return text;
    }
    std::vector<QueueEntry> queue() const
    {
        return bus().snapshot().queue;
    }
    // All of the project, also what the screen does not show.
    std::string whole() const
    {
        std::string text;
        for (const auto &entry : queue())
            text += entry.fileName.substr(0, entry.fileName.find('.'));
        return text;
    }
    // The first entry with this name, which is the oldest one, and the last one.
    Id first(const std::string &name) const
    {
        const auto all = queue();
        const auto found = std::ranges::find(all, name + ".wav", &QueueEntry::fileName);
        REQUIRE(found != all.end());
        return found->id;
    }
    QueueEntry last(const std::string &name) const
    {
        const auto all = queue();
        const auto found = std::find_if(all.rbegin(), all.rend(),
                                        [&](const QueueEntry &entry) { return entry.fileName == name + ".wav"; });
        REQUIRE(found != all.rend());
        return *found;
    }

    void requeue(const Id &song, const std::optional<Id> &after = {})
    {
        const auto error = room->requeueSong(song, after);
        INFO((error ? error->message : ""));
        REQUIRE_FALSE(error);
    }
    std::string refusal(const Id &song, const std::optional<Id> &after = {})
    {
        const auto before = bus().snapshot();
        const auto edit = bus().lastEdit();
        const auto error = room->requeueSong(song, after);
        CHECK(bus().snapshot() == before);
        CHECK(bus().lastEdit() == edit);
        return error ? error->message : "It was accepted.";
    }
    bool undo()
    {
        return bus().undo([&](const auto &now, const auto &proposed) { return room->review(now, proposed); }).ok;
    }
    bool redo()
    {
        return bus().redo([&](const auto &now, const auto &proposed) { return room->review(now, proposed); }).ok;
    }
};

Sound part(const Sound &all, std::int64_t from, std::int64_t to)
{
    return {all.begin() + from, all.begin() + to};
}
float distance(const Sound &a, const Sound &b)
{
    REQUIRE(a.size() == b.size());
    float worst = 0;
    for (std::size_t i = 0; i < a.size(); ++i)
        worst = std::max(worst, std::abs(a[i] - b[i]));
    return worst;
}
// The weakest 50 ms. In the middle of a change two tones 60 Hz apart may cancel each other, but not for so long.
float weakest(const Sound &heard)
{
    constexpr std::ptrdiff_t window = rate / 20;
    float result = 1;
    for (auto at = heard.begin(); heard.end() - at >= window; at += window)
    {
        float peak = 0;
        for (auto sample = at; sample != at + window; ++sample)
            peak = std::max(peak, std::abs(*sample));
        result = std::min(result, peak);
    }
    return result;
}

void checkSound(bool atEnd)
{
    Sala sala("abcd");
    sala.playAt(kInB);
    REQUIRE(sala.screen() == "a | b | c d");
    const auto old = sala.queue()[0];
    const auto oldSong = sala.placed(old.id);
    const auto before = sala.sound(kInB);

    sala.requeue(old.id, atEnd ? std::nullopt : std::optional(sala.first("c")));
    CHECK(sala.screen() == (atEnd ? "| b | c d a" : "| b | c a d"));
    CHECK(sala.whole() == (atEnd ? "abcda" : "abcad"));
    // A new place in the queue, with a part of the mix of its own. The old ones are as they were.
    const auto added = sala.last("a");
    CHECK(added.id != old.id);
    CHECK(added.mediaId == old.mediaId);
    REQUIRE(added.clipId);
    CHECK(added.clipId != old.clipId);
    // A place that the person chose is theirs, and at the end the app may still order the song.
    CHECK(added.fixed == !atEnd);
    CHECK(sala.queue()[0] == old);
    CHECK(sala.placed(old.id) == oldSong);

    // It plays again, and nothing of it changes on the way.
    sala.playInside(added.id);
    CHECK(sala.screen() == (atEnd ? "b c d | a |" : "b c | a | d"));
    const auto song = sala.placed(added.id);
    const auto heard = sala.sound(double(song.end) / rate);
    // The same samples from the same files, in the same engine.
    CHECK(distance(part(heard, 0, std::ssize(before)), before) == 0);
    CHECK(weakest(heard) > 0.05f);
    // Where it plays alone, it is the song as it was heard the first time. Only the rounding of the engine differs.
    constexpr std::int64_t from = 4 * rate, to = 8 * rate;
    CHECK(distance(part(heard, song.start + from, song.start + to), part(before, from, to)) < 1e-4f);
}

// Apart, because each one renders the whole mix, which takes long in Debug.
TEST_CASE("At the end, a song that played is heard again without a hole, and what was already heard stays the same",
          "[requeueEnd]")
{
    checkSound(true);
}
TEST_CASE("After a chosen song, one that played is heard again without a hole, and what was heard stays the same",
          "[requeueAfter]")
{
    checkSound(false);
}

TEST_CASE("Undo and taking out the new one bring the old one back to the songs that played", "[requeueQueue]")
{
    Sala sala("abcd");
    sala.playAt(kInB);
    const auto before = sala.bus().snapshot();
    const auto c = sala.first("c");
    sala.requeue(sala.first("a"), c);
    REQUIRE(sala.screen() == "| b | c a d");
    const auto added = sala.last("a");
    // The page finds the new one by the old one, and no other song says that it replaces something.
    for (const auto &song : sala.room->state().queue)
        CHECK(song.replaces == (song.song.id == added.id ? std::optional(before.queue[0].id) : std::nullopt));

    // The new entry, its media, its place and its part of the mix are one step.
    REQUIRE(sala.undo());
    CHECK(sala.screen() == "a | b | c d");
    CHECK(sala.bus().snapshot() == before);
    REQUIRE(sala.redo());
    CHECK(sala.screen() == "| b | c a d");
    CHECK(sala.last("a").id == added.id);

    REQUIRE_FALSE(sala.room->remove(added.id));
    CHECK(sala.screen() == "a | b | c d");
    // So it can go back once more.
    sala.requeue(sala.first("a"));
    CHECK(sala.screen() == "| b | c d a");
    REQUIRE(sala.undo());
    CHECK(sala.screen() == "a | b | c d");
    // Right after the one that plays, it is the next one.
    sala.requeue(sala.first("a"), sala.first("b"));
    CHECK(sala.screen() == "| b | a c d");
    CHECK(sala.last("a").fixed);
    REQUIRE(sala.undo());
    CHECK(sala.screen() == "a | b | c d");
    REQUIRE(sala.undo());
    CHECK(sala.screen() == "| b | c a d");
    REQUIRE(sala.undo());
    CHECK(sala.bus().snapshot() == before);
}

TEST_CASE("After it plays again, the song can go back once more", "[requeueQueue]")
{
    Sala sala("ab");
    sala.playAt(kInB);
    sala.requeue(sala.first("a"));
    const auto second = sala.last("a").id;
    sala.playInside(second);
    REQUIRE(sala.screen() == "b | a |");
    // After the one that plays is the next one.
    sala.requeue(sala.first("b"), second);
    REQUIRE(sala.screen() == "| a | b");
    sala.playInside(sala.last("b").id);
    REQUIRE(sala.screen() == "a | b |");
    sala.requeue(second);
    CHECK(sala.screen() == "| b | a");
    CHECK(sala.whole() == "ababa");
    CHECK(sala.refusal(sala.first("a")) == kIsBack);
    CHECK(sala.refusal(second) == kIsBack);
    REQUIRE(sala.undo());
    CHECK(sala.screen() == "a | b |");
}

TEST_CASE("Only a song that is over goes back, and the Sala says why the others do not", "[requeueQueue]")
{
    Sala sala("abcd");
    const auto a = sala.first("a"), b = sala.first("b"), c = sala.first("c");
    // While "b" enters, "a" is still heard.
    sala.playAt(10);
    REQUIRE(sala.screen() == "| a>b | c d");
    CHECK(sala.refusal(a) == kNotOver);
    CHECK(sala.refusal(b) == kNotOver);

    // One second before the change to "c".
    sala.playAt(17);
    REQUIRE(sala.screen() == "a | b | c d");
    CHECK(sala.refusal(b) == kNotOver);
    CHECK(sala.refusal(c) == kNotOver);
    CHECK(sala.refusal(sala.first("d")) == kNotOver);
    CHECK(sala.refusal(generateId()) == kNotInQueue);
    CHECK(sala.refusal(a, generateId()) == kNotInQueue);
    // No other song fits before "c" any more.
    CHECK(sala.refusal(a, b) == kIsNear);
    // With the sound paused it is the same: "b" is still the one that plays.
    REQUIRE_FALSE(sala.room->pause());
    CHECK(sala.refusal(b) == kNotOver);

    sala.requeue(a);
    CHECK(sala.refusal(a) == kIsBack);
}

TEST_CASE("A song that played does not go back to a full queue", "[requeueQueue]")
{
    Sala sala("ab");
    sala.playAt(kInB);
    const auto media = sala.queue()[1].mediaId.value();
    std::vector<Command> songs;
    for (std::size_t i = 0; i < room::Room::maxQueued; ++i)
    {
        const auto entry = generateId();
        songs.push_back(AddToQueueCommand{entry, "b.wav"});
        songs.push_back(LinkQueueEntryCommand{entry, media});
    }
    REQUIRE(sala.bus().executeGroup("Fill", songs).ok);
    sala.turns();
    REQUIRE(sala.room->state().queue.size() == room::Room::maxQueued);
    CHECK(sala.refusal(sala.first("a")) == kIsFull);
    // The person knows it before asking.
    REQUIRE(sala.room->state().played.size() == 1);
    CHECK(sala.room->state().played[0].blocked == std::optional<std::string>(kIsFull));
    REQUIRE_FALSE(sala.room->remove(sala.last("b").id));
    CHECK_FALSE(sala.room->state().played[0].blocked);
    sala.requeue(sala.first("a"));
    CHECK(sala.room->state().queue.size() == room::Room::maxQueued);
}

TEST_CASE("The automatic order only counts the new one, and leaves what played where it was", "[requeueQueue]")
{
    Sala sala("", true);
    sala.add("a", 120, "8A");
    sala.add("b", 121, "8A");
    sala.add("c", 122, "9A");
    // Far from the others in tempo and key, so it is better at the end.
    sala.add("d", 90, "2B");
    const auto all = sala.queue();
    // Whichever the app put second, playing alone.
    const auto playing = sala.placed(all[1].id), next = sala.placed(all[2].id);
    sala.playAt(double(playing.start + next.start) / 2 / rate);
    const auto old = all[0], now = all[1];
    const auto name = old.fileName.substr(0, 1);
    REQUIRE(sala.room->state().played.size() == 1);
    REQUIRE(sala.whole().back() == 'd');
    const auto calculated = sala.calculated;

    sala.requeue(old.id);
    sala.turns();
    CHECK(sala.calculated > calculated);
    const auto state = sala.room->state();
    CHECK(state.played.empty());
    REQUIRE(state.queue.size() == 3);
    const auto isNew = [&](const room::QueuedSong &song) { return song.song.id == sala.last(name).id; };
    CHECK(std::ranges::count_if(state.queue, isNew) == 1);
    CHECK(std::ranges::none_of(state.queue, [&](const auto &song) { return song.song.id == old.id; }));
    // It arrived last, and the app gave it a better place.
    CHECK(sala.whole().back() == 'd');
    CHECK(sala.queue()[0] == old);
    CHECK(sala.queue()[1] == now);
}

TEST_CASE("Previous still goes back to the old one, and what will be heard is on the screen", "[requeueQueue]")
{
    Sala sala("abcd");
    sala.playAt(kInB);
    sala.requeue(sala.first("a"));
    const auto edit = sala.bus().lastEdit();
    // To the start of "b", where "a" still leaves, and from there to "a".
    REQUIRE_FALSE(sala.room->previous());
    CHECK(sala.clock.now.sample == 9 * rate);
    CHECK(sala.screen() == "| a>b | c d a");
    REQUIRE_FALSE(sala.room->previous());
    CHECK(sala.clock.now.sample == 0);
    CHECK(sala.screen() == "| a | b c d a");
    CHECK(sala.whole() == "abcda");
    CHECK(sala.bus().lastEdit() == edit);

    // From there on it all plays as before, and the undo is still the one of the song that went back.
    sala.playAt(kInB);
    CHECK(sala.screen() == "| b | c d a");
    REQUIRE(sala.undo());
    CHECK(sala.screen() == "a | b | c d");
}

TEST_CASE("Back before it, the old one can leave the queue, and the new one stays", "[requeueQueue]")
{
    Sala sala("abcd");
    // "c" plays alone.
    sala.playAt(23);
    REQUIRE(sala.screen() == "a b | c | d");
    const auto old = sala.first("b");
    sala.requeue(old);
    REQUIRE(sala.screen() == "a | c | d b");
    sala.playAt(3);
    REQUIRE(sala.screen() == "| a | b c d b");
    REQUIRE_FALSE(sala.room->remove(old));
    CHECK(sala.screen() == "| a | c d b");
    CHECK_FALSE(sala.last("b").replacesEntryId);
    REQUIRE(sala.undo());
    CHECK(sala.screen() == "| a | b c d b");
    CHECK(sala.last("b").replacesEntryId == old);
    sala.playAt(23);
    CHECK(sala.screen() == "a | c | d b");
}

TEST_CASE("Saving and opening again keeps the old one hidden and the mix as it was", "[requeueSaved]")
{
    Sala sala("abc");
    sala.playAt(kInB);
    sala.requeue(sala.first("a"));
    const auto saved = sala.bus().snapshot();
    const auto end = double(sala.placed(sala.last("a").id).end) / rate;
    const auto heard = sala.sound(end);

    sala.openAgain();
    CHECK(sala.bus().snapshot() == saved);
    sala.playAt(kInB);
    CHECK(sala.screen() == "| b | c a");
    CHECK(sala.refusal(sala.first("a")) == kIsBack);
    CHECK(distance(sala.sound(end), heard) == 0);
    // Nothing remains to undo, so the person takes the new one out.
    REQUIRE_FALSE(sala.room->remove(sala.last("a").id));
    CHECK(sala.screen() == "a | b | c");
}
} // namespace
