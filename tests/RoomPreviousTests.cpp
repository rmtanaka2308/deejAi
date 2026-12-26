// Acceptance tests for going back to the song before (#211): Room::previous() with the real engine and the sound of a
// simulated device. The pitch of each song rises all the time, so what is heard tells the exact place of the mix.
#include "ImportJob.h"
#include "PlatformFile.h"
#include "PlaybackSession.h"
#include "Room.h"
#include "TestDevice.h"
#include "Timeline.h"
#include <algorithm>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cmath>
#include <functional>
#include <juce_audio_formats/juce_audio_formats.h>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace
{
using namespace deejai;
using room::SongChange;
using State = Transport::State;
using Names = std::vector<std::string>;

constexpr int rate = 48000, block = 256;
// Each song lasts 12 s. Nothing is known of their beats, so each change is a crossfade of 3 s (ADR 0009).
constexpr int songSeconds = 12;
// Both sides come from the same engine and the same files, so only the rounding of the fades differs. The files have 16
// bits, which is far more exact than this, and another place of the mix, or another song, is off by more than 0.1.
constexpr float tolerance = 0.01f;
// The highest pitch is 570 Hz, at a peak of 0.3. The largest step between two of its samples is 0.3 * 2 * pi * 570 /
// 48000 = 0.022, and a crossfade adds a little less than another one. A crack is a step of the size of the sound.
constexpr float largestStep = 0.045f;

struct Sala
{
    juce::ScopedJuceInitialiser_GUI gui;
    juce::File folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
                            .getChildFile("deejai-previous-" + juce::Uuid().toString());
    CommandBus bus;
    struct Unknown final : SongAnalyses
    {
        Status read(const Id &, const std::optional<Range> &) const override
        {
            return {};
        }
    } analyses;
    std::unique_ptr<JobManager> jobs;
    TestManager *devices = nullptr;
    std::unique_ptr<PlaybackSession> playback;
    std::unique_ptr<room::Room> room;
    std::uint64_t blocks = 0;

    // The songs a, b and c.
    Sala()
    {
        const auto project = path("project");
        REQUIRE(folder.getChildFile("project").createDirectory());
        JobManager::Options options;
        options.prepare = [project](const JobRequest &request, const CommandBus &current) {
            return media::prepareImportJob(request, current, project);
        };
        options.onChange = [this](const JobStatus &status) {
            if (room)
                room->jobChanged(status);
        };
        jobs = std::make_unique<JobManager>(bus, std::move(options));
        auto manager = std::make_unique<TestManager>();
        devices = manager.get();
        playback = std::make_unique<PlaybackSession>(
            bus, [project](const std::string &file) { return project / media::detail::utf8ToPath(file); },
            std::move(manager));
        room = std::make_unique<room::Room>(bus, *jobs, *playback, analyses, [] {});
        add({song("a", 200), song("b", 260), song("c", 330)}, 3);
    }
    ~Sala()
    {
        room.reset();
        playback.reset();
        jobs.reset();
        folder.deleteRecursively();
    }

    std::filesystem::path path(const juce::String &name) const
    {
        return media::detail::utf8ToPath(folder.getChildFile(name).getFullPathName().toStdString());
    }
    std::string song(const juce::String &name, double hz)
    {
        juce::AudioBuffer<float> audio(2, songSeconds * rate);
        for (int n = 0; n < audio.getNumSamples(); ++n)
        {
            // Never silent at first: a cut starts the song at its first sound, and it would skip a sample.
            const auto at = double(n + 1) / rate;
            const auto value = 0.3 * std::sin(juce::MathConstants<double>::twoPi * (hz * at + 10 * at * at));
            for (int ch = 0; ch < 2; ++ch)
                audio.setSample(ch, n, float(value));
        }
        const auto file = folder.getChildFile(name + ".wav");
        std::unique_ptr<juce::OutputStream> stream(file.createOutputStream().release());
        REQUIRE(stream);
        auto writer = juce::WavAudioFormat{}.createWriterFor(
            stream, juce::AudioFormatWriterOptions{}.withSampleRate(rate).withNumChannels(2).withBitsPerSample(16));
        REQUIRE(writer);
        REQUIRE(writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples()));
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
    void add(const Names &files, std::size_t expected)
    {
        room->add(files);
        REQUIRE(waitUntil([&] {
            const auto state = room->state();
            return state.playback && state.queue.size() + 1 == expected &&
                   std::ranges::all_of(state.queue, &room::QueuedSong::ready);
        }));
    }

    // The app gets a turn every four blocks, about 20 ms of music.
    std::vector<float> hear(double seconds)
    {
        std::vector<float> heard;
        for (int i = 0; i < int(seconds * rate / block); ++i)
        {
            if (++blocks % 4 == 0)
                turn();
            const auto audio = devices->device().deliver(block);
            heard.insert(heard.end(), audio.getReadPointer(0), audio.getReadPointer(0) + block);
        }
        return heard;
    }
    void play()
    {
        REQUIRE_FALSE(room->play());
        REQUIRE(waitUntil([&] { return devices->device().deliver(block).getMagnitude(0, block) > tolerance; }));
    }
    void pause()
    {
        REQUIRE_FALSE(room->pause());
        hear(0.1);
    }
    void seek(std::int64_t sample)
    {
        REQUIRE_FALSE(playback->seek(sample));
        // The engine leaves one point and enters the other with a short fade.
        hear(0.1);
    }

    // The songs of the mix, with where each one starts and ends.
    std::vector<room::PlacedSong> placed() const
    {
        return room::readTimeline(bus.snapshot()).songs;
    }
    // The same, for a failure to say what is different.
    Names mix() const
    {
        Names lines;
        for (const auto &song : placed())
            lines.push_back(song.name + " from " + std::to_string(song.start) + " to " + std::to_string(song.end) +
                            ", in the file from " + std::to_string(song.clip.sourceOffsetSamples) + ", fades of " +
                            std::to_string(song.clip.fadeInBeats) + " and " + std::to_string(song.clip.fadeOutBeats));
        return lines;
    }
    std::int64_t position() const
    {
        return playback->status().sample;
    }
    State state() const
    {
        return playback->status().state;
    }
    std::string now() const
    {
        return room->state().playback.value().song.name;
    }
    Names queue() const
    {
        Names names;
        for (const auto &entry : bus.snapshot().queue)
            names.push_back(entry.fileName);
        return names;
    }
    CommandResult undo()
    {
        return bus.undo([&](const auto &current, const auto &proposed) { return room->review(current, proposed); });
    }
    CommandResult redo()
    {
        return bus.redo([&](const auto &current, const auto &proposed) { return room->review(current, proposed); });
    }
};

// The whole mix of the three songs, as somebody hears it who never touches anything: they start at 0, 9 and 18 s.
const std::vector<float> &wholeMix()
{
    static const auto mix = [] {
        Sala sala;
        const auto songs = sala.placed();
        REQUIRE(songs[1].start == 9 * rate);
        REQUIRE(songs[2].start == 18 * rate);
        REQUIRE_FALSE(sala.room->play());
        std::vector<float> heard;
        const auto isSound = [](float sample) { return std::abs(sample) > 0.0001f; };
        REQUIRE(sala.waitUntil([&] {
            const auto audio = sala.devices->device().deliver(block);
            heard.assign(audio.getReadPointer(0), audio.getReadPointer(0) + block);
            return std::ranges::any_of(heard, isSound);
        }));
        // The engine may take a little to start.
        heard.erase(heard.begin(), std::ranges::find_if(heard, isSound));
        const auto rest = sala.hear(20);
        heard.insert(heard.end(), rest.begin(), rest.end());
        return heard;
    }();
    return mix;
}

// Where the whole of `heard` is in the mix, looking from `from` on for half a second. Nothing when it is not there.
std::optional<std::int64_t> placeOf(const std::vector<float> &heard, std::int64_t from)
{
    const auto &mix = wholeMix();
    for (auto place = from; place < from + rate / 2 && place + std::ssize(heard) <= std::ssize(mix); ++place)
        if (std::equal(heard.begin(), heard.end(), mix.begin() + place,
                       [](float a, float b) { return std::abs(a - b) <= tolerance; }))
            return place;
    return {};
}
float worstStep(const std::vector<float> &heard)
{
    float worst = 0;
    for (std::size_t i = 1; i < heard.size(); ++i)
        worst = std::max(worst, std::abs(heard[i] - heard[i - 1]));
    return worst;
}
// The engine enters a point with a short fade, so what comes right after a jump is not the mix yet.
std::vector<float> afterFade(const std::vector<float> &heard)
{
    return {heard.begin() + rate / 10, heard.end()};
}

TEST_CASE("Paused, Previous goes to the start of the song that the rule says, and waits there", "[previousPaused]")
{
    struct Case
    {
        std::string what;
        // The song that plays was asked for with a click of Next, at 5 s of the first one, so nothing covers its start.
        bool cut;
        // Which song it is at, how many samples after its start, and which one it goes to.
        std::size_t at;
        std::int64_t after;
        std::size_t to;
    };
    const auto [what, cut, at, after, to] = GENERATE(values<Case>({
        {"at the start of the first song", false, 0, rate, 0},
        {"further on in the first song", false, 0, 5 * rate, 0},
        {"exactly 3 s after the start", true, 1, 3 * rate, 0},
        {"more than 3 s after the start", true, 1, 3 * rate + 1, 1},
        {"in the middle of a change", false, 2, rate, 1},
        {"after a change, in the last song", false, 2, 7 * rate / 2, 2},
    }));
    INFO(what);
    wholeMix();
    Sala sala;
    const auto plannedMix = sala.mix();
    sala.play();
    if (cut)
    {
        sala.seek(5 * rate);
        REQUIRE_FALSE(sala.room->next(SongChange::Cut));
        sala.hear(0.5);
        REQUIRE(sala.now() == "b");
    }
    sala.pause();
    const auto before = sala.placed();
    const auto beforeMix = sala.mix();
    REQUIRE((beforeMix == plannedMix) != cut);
    sala.seek(before[at].start + after);
    REQUIRE(sala.position() == before[at].start + after);

    REQUIRE_FALSE(sala.room->previous());
    const auto target = before[to].start;
    CHECK(sala.position() == target);
    CHECK(sala.state() == State::paused);
    // Nothing is heard, and the app does not take it anywhere else.
    CHECK(std::ranges::max(sala.hear(0.5)) < tolerance);
    CHECK(sala.position() == target);
    CHECK(sala.queue() == Names{"a.wav", "b.wav", "c.wav"});
    // Back in the song that was cut, it goes to its own end again. Anywhere else the mix is as it was.
    const bool isWhole = to == 0 || !cut;
    REQUIRE(sala.mix() == (isWhole ? plannedMix : beforeMix));

    sala.play();
    const auto heard = afterFade(sala.hear(1));
    if (isWhole)
        CHECK(placeOf(heard, target));
}

TEST_CASE("A second click goes back to a song that was cut, and it is heard whole, without a crack", "[previous]")
{
    wholeMix();
    Sala sala;
    const auto planned = sala.placed();
    const auto plannedMix = sala.mix();
    // Something to undo and something to redo.
    REQUIRE_FALSE(sala.room->remove(planned[2].entryId));
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.mix() == plannedMix);
    const auto edit = sala.bus.lastEdit();
    sala.play();
    // It leaves so soon that, once the sound is back at its start, there is no time left to give it its end again.
    sala.seek(rate);
    REQUIRE_FALSE(sala.room->next(SongChange::Cut));
    auto heard = sala.hear(1);
    REQUIRE(sala.now() == "b");
    REQUIRE(sala.placed()[0].end < 2 * rate);

    REQUIRE_FALSE(sala.room->previous());
    REQUIRE(sala.state() == State::playing);
    // All of the first song and its change to the second one, until that one plays alone.
    const auto after = sala.hear(12.3);
    CHECK(placeOf(afterFade(after), 0));
    // The jump, from the last sound of before it.
    heard.erase(heard.begin(), heard.end() - block);
    heard.insert(heard.end(), after.begin(), after.end());
    CHECK(worstStep(heard) < largestStep);
    CHECK(sala.mix() == plannedMix);

    // It is not an edit.
    CHECK(sala.queue() == Names{"a.wav", "b.wav", "c.wav"});
    CHECK(sala.bus.lastEdit() == edit);
    REQUIRE(sala.redo().ok);
    CHECK(sala.queue() == Names{"a.wav", "b.wav"});
}

TEST_CASE("In the middle of a change, Previous plays the song that leaves from its start, with the mix after it",
          "[previousChange]")
{
    wholeMix();
    Sala sala;
    const auto planned = sala.placed();
    const auto plannedMix = sala.mix();
    sala.play();
    sala.seek(planned[2].start + rate);
    REQUIRE(sala.room->state().playback->mix);
    auto heard = sala.hear(0.1);

    REQUIRE_FALSE(sala.room->previous());
    // It starts under the end of the first song, and 9 s later the third one enters.
    const auto after = sala.hear(10);
    CHECK(placeOf(afterFade(after), planned[1].start));
    heard.insert(heard.end(), after.begin(), after.end());
    CHECK(worstStep(heard) < largestStep);
    CHECK(sala.mix() == plannedMix);
}

TEST_CASE("Previous gives up the change that Next asked for and that did not start yet", "[previousChange]")
{
    wholeMix();
    Sala sala;
    const auto planned = sala.placed();
    const auto plannedMix = sala.mix();
    // With the sound paused at the very start, there is nothing before the point where Next is pressed.
    const bool atStart = GENERATE(false, true);
    INFO("at the start: " << atStart);
    sala.play();
    if (atStart)
        sala.pause();
    sala.seek(atStart ? 0 : rate);
    REQUIRE_FALSE(sala.room->next(SongChange::Transition));
    REQUIRE(sala.placed()[0].end < planned[0].end);

    REQUIRE_FALSE(sala.room->previous());
    CHECK(placeOf(afterFade(sala.hear(10)), 0));
    CHECK(sala.mix() == plannedMix);
}

TEST_CASE("During a drag Previous still jumps, and the mix is put together again after it", "[previousChange]")
{
    Sala sala;
    const auto plannedMix = sala.mix();
    sala.play();
    sala.seek(5 * rate);
    REQUIRE_FALSE(sala.room->next(SongChange::Cut));
    sala.hear(1);
    const auto cut = sala.mix();
    REQUIRE(cut != plannedMix);
    {
        const ScopedTransaction drag(sala.bus, "Arrastar");
        REQUIRE(drag);
        REQUIRE_FALSE(sala.room->previous());
        sala.hear(0.5);
        CHECK(sala.now() == "a");
        CHECK(sala.position() < rate);
        CHECK(sala.mix() == cut);
    }
    sala.hear(0.1);
    CHECK(sala.mix() == plannedMix);
    CHECK(sala.state() == State::playing);
}
} // namespace
