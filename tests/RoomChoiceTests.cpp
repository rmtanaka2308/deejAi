// Acceptance tests of the transition that the person chose for two songs in a row (ADR 0013): the mix follows it, and
// nothing that the app does by itself makes it go away. The clock is simulated, and the songs are only their analyses.
// Only one test listens to the mix, and it renders it.
#include "AutoOrder.h"
#include "ClipTime.h"
#include "PlaybackEngine.h"
#include "ProjectSession.h"
#include "Room.h"
#include "TestMusic.h"
#include "Timeline.h"
#include "TransitionBuild.h"
#include <algorithm>
#include <atomic>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_events/juce_events.h>
#include <map>
#include <memory>
#include <numbers>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace
{
using namespace deejai;
using mix::test::Beat;
using room::SongChange;
using enum TransitionType;

constexpr int rate = 48000;
// ADR 0009: without the beats, the songs change in 3 s.
constexpr std::int64_t shortCrossfade = 3 * rate;
// ADR 0013: against a crack at the end of the song that is cut.
constexpr std::int64_t cutFade = rate / 200;
// ADR 0009: farther than this, two beats are heard as two.
constexpr double sameBeat = 0.035;

struct Record
{
    TransitionType type = Cut;
    double beats = 0;
    bool operator==(const Record &) const = default;
};
} // namespace

// So that a test that fails says which transition there was.
template <> struct Catch::StringMaker<std::optional<Record>>
{
    static std::string convert(const std::optional<Record> &record)
    {
        if (!record)
            return "none";
        const std::map<deejai::TransitionType, std::string> names{
            {Cut, "cut"}, {Fade, "fade"}, {Crossfade, "crossfade"}, {BassSwap, "bassSwap"}};
        return names.at(record->type) + ", " + std::to_string(record->beats) + " beats";
    }
};

namespace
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
};
std::shared_ptr<const media::AudioAnalysis> analysisOf(const std::string &name, double bpm, int beats, Beat beat,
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
    // The orders that the app is still choosing. While `holdOrder`, none ends.
    std::vector<std::function<void()>> calculations;
    bool holdOrder = false;
    // Each order that the queue had.
    std::vector<std::string> orders;

    struct Analyses final : SongAnalyses
    {
        explicit Analyses(const Desk &owner) : desk(owner)
        {
        }
        const Desk &desk;

        Status read(const Id &mediaId, const std::optional<Range> &) const override
        {
            Status status;
            if (const auto name = desk.names.find(mediaId); name != desk.names.end())
                status.state = desk.tunes.at(name->second).known ? State::Ready : State::Pending;
            return status;
        }
    } analyses{*this};
    std::unique_ptr<JobManager> jobs;
    std::unique_ptr<room::Room> room;

    explicit Desk(bool automaticOrder = false)
        : own(std::make_unique<CommandBus>()), bus(*own), ordersQueue(automaticOrder),
          jobs(std::make_unique<JobManager>(bus, readingFiles()))
    {
        openRoom();
    }
    // On a project that was opened.
    Desk(CommandBus &opened, std::map<std::string, Tune> known)
        : bus(opened), ordersQueue(false), jobs(std::make_unique<JobManager>(bus, readingFiles()))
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
        room = std::make_unique<room::Room>(
            bus, *jobs, clock, analyses, [] {}, std::function<void()>{},
            room::Rhythm{[this](const Id &media) -> std::shared_ptr<const media::AudioAnalysis> {
                             const auto &tune = tunes.at(names.at(media));
                             return tune.known ? tune.analysis : nullptr;
                         },
                         [this](const Id &, double) { return filesArrive; }},
            std::move(ordering));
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
            job.run = [this, name, media,
                       length = tunes.at(name).analysis->durationSamples](JobContext &context) -> JobOutcome {
                while (holdFiles && !context.cancelRequested())
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                if (!context.enterFinalStage())
                    return JobCancelled{};
                return JobSuccess{ImportResult{media},
                                  "Import",
                                  {ImportMediaCommand{media, "media/" + name + ".wav", {}, length, name}}};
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
             std::int64_t tail = 2 * rate / 5)
    {
        tunes[name] = {bpm, analysisOf(name, bpm, beats, beat, tail), known};
        const auto media = generateId(), entry = generateId();
        names[media] = name;
        REQUIRE(bus.executeGroup("Add",
                                 {ImportMediaCommand{
                                      media, "media/" + name + ".wav", {}, tunes[name].analysis->durationSamples, name},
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
        const auto found = std::ranges::find(all, name + ".wav", &QueueEntry::fileName);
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
std::optional<Record> changeInto(const Desk &desk, const std::string &name)
{
    const auto songs = desk.songs();
    for (std::size_t i = 1; i < songs.size(); ++i)
        if (songs[i].name == name && songs[i - 1].transition && songs[i - 1].transition->toClipId == songs[i].clip.id)
            return Record{songs[i - 1].transition->type, songs[i - 1].transition->lengthBeats};
    return {};
}
const std::optional<Record> automatic = Record{BassSwap, 16}, automaticFar = Record{Fade, 4};

// The worst beat of the song that enters, in seconds from the nearest one of the other, while both sound.
double worstBeat(const Desk &desk, const room::PlacedSong &from, const room::PlacedSong &to)
{
    const auto beatsOf = [&](const room::PlacedSong &song) {
        std::vector<double> places;
        const auto start = double(song.start - heardRange(song.clip).start) / rate;
        for (int i = 0; i < 200; ++i)
            places.push_back(start + mix::test::beatSecond(i, desk.tunes.at(song.name).bpm) / song.clip.speed);
        return places;
    };
    double worst = 0;
    int heard = 0;
    for (const auto place : beatsOf(to))
    {
        if (place < double(to.start) / rate || place >= double(from.end) / rate)
            continue;
        double nearest = 1e9;
        for (const auto other : beatsOf(from))
            nearest = std::min(nearest, std::abs(other - place));
        worst = std::max(worst, nearest);
        ++heard;
    }
    REQUIRE(heard > 1);
    return worst;
}

TEST_CASE("The mix has the transition that the person chose, for as many beats as they asked", "[room][choice]")
{
    struct Case
    {
        double to;
        Beat beat;
        TransitionType type;
        double beats;
    };
    // None of them is what the app would use: 16 beats of BassSwap for close speeds, 4 of Fade for distant ones and 3 s
    // without a beat.
    const auto [to, beat, type, beats] = GENERATE(
        Case{124, Beat::Steady, Cut, 0}, Case{124, Beat::Steady, Crossfade, 8}, Case{124, Beat::Steady, Crossfade, 32},
        Case{124, Beat::Steady, BassSwap, 8}, Case{124, Beat::Steady, BassSwap, 32}, Case{90, Beat::Steady, Fade, 2},
        Case{90, Beat::Steady, Fade, 8}, Case{90, Beat::Steady, Cut, 0}, Case{120, Beat::None, Cut, 0});
    INFO("type " << int(type) << ", " << beats << " beats, into " << to << " BPM");
    Desk desk;
    desk.add("a", 120);
    desk.add("b", to, 96, beat);
    const auto before = desk.songs();
    // The same question straight to mix/, so that a case that does not fit would fail here.
    const auto alone = [&](const room::PlacedSong &song) {
        return mix::MixSong{{song.clip.id, song.clip.mediaId, 0, song.fileSamples}, {}};
    };
    const auto answer =
        mix::buildTransition({*desk.tunes.at("a").analysis, alone(before[0])},
                             {*desk.tunes.at("b").analysis, alone(before[1])}, 120, mix::TransitionWish{type, beats});
    REQUIRE(std::holds_alternative<mix::BuiltTransition>(answer));
    const auto &wanted = std::get<mix::BuiltTransition>(answer);

    desk.choose("b", type, beats);
    desk.turns();
    INFO(desk.mix());
    const auto songs = desk.songs();
    REQUIRE(songs.size() == 2);
    const auto &from = songs[0], &into = songs[1];
    REQUIRE(changeInto(desk, "b") == std::optional(Record{type, beats}));
    CHECK(from.clip.lengthSamples == wanted.outgoing.clip.lengthSamples);
    CHECK(into.clip.sourceOffsetSamples == wanted.incoming.clip.sourceOffsetSamples);
    CHECK(into.clip.speed == wanted.incoming.clip.speed);
    CHECK(into.clip.fadeInBeats == wanted.incoming.clip.fadeInBeats);
    // The beat goes to the project and back, which may move it by a sample.
    CHECK(std::abs(double(into.start) - startSample(wanted.incoming.clip.startBeat, rate, 120)) <= 1);
    CHECK(desk.room->state().queue.size() == 1);

    if (type == Cut)
    {
        // One song right after the other, but for the rounding of the place in beats.
        CHECK(std::abs(into.start - from.end) <= 1);
        CHECK(into.clip.fadeInBeats == 0);
        CHECK(std::abs(from.clip.fadeOutBeats - samplesToBeats(cutFade, rate, 120).value()) < 1e-6);
        CHECK(from.volume.empty());
        CHECK(into.volume.empty());
        CHECK_FALSE(from.bass);
        CHECK_FALSE(into.bass);
        return;
    }
    // A beat of "a" has half a second. The last one may be cut by the end of the file.
    CHECK(std::abs(double(from.end - into.start) / rate - beats / 2) < 0.05);
    CHECK(from.clip.fadeOutBeats == wanted.outgoing.clip.fadeOutBeats);
    CHECK(from.volume.empty() == (type != Fade));
    CHECK(into.volume.empty() == (type != Fade));
    CHECK(from.bass.has_value() == (type == BassSwap));
    CHECK(into.bass.has_value() == (type != Crossfade));
    if (type != Fade)
        CHECK(worstBeat(desk, from, into) < sameBeat);
}

TEST_CASE("The chosen transition is there again after the app learns something or another song comes in",
          "[room][choice]")
{
    Desk desk;
    const std::optional<Record> chosen = Record{Crossfade, 8};
    const auto check = [&] {
        INFO(desk.mix());
        CHECK(changeInto(desk, "b") == chosen);
        CHECK(desk.entry("b").chosenTransition == ChosenTransition{Crossfade, 8, desk.entry("a").id});
    };

    SECTION("The analyses only end after the choice")
    {
        desk.add("a", 120, 96, Beat::Steady, false);
        desk.add("b", 124, 96, Beat::Steady, false);
        desk.choose("b", Crossfade, 8);
        desk.turns();
        REQUIRE(desk.songs()[0].end - desk.songs()[1].start == shortCrossfade);
        desk.learn({"a"});
        desk.learn({"b"});
        check();
    }
    SECTION("The mix is already there")
    {
        desk.add("a", 120);
        desk.add("b", 124);
        desk.add("c", 118, 96, Beat::Steady, false);
        desk.choose("b", Crossfade, 8);
        desk.turns();
        check();
        // Of the song after them.
        desk.learn({"c"});
        check();
        CHECK(changeInto(desk, "c") == automatic);
        // Of one of them, once more.
        desk.tunes.at("a").analysis = std::make_shared<media::AudioAnalysis>(*desk.tunes.at("a").analysis);
        desk.learn();
        check();
        desk.add("d", 122);
        check();
        CHECK(changeInto(desk, "d") == automatic);
    }
    SECTION("For a while it does not fit")
    {
        desk.add("a", 120);
        desk.add("b", 124);
        desk.choose("b", Crossfade, 8);
        desk.turns();
        check();
        const auto close = std::exchange(desk.tunes.at("b"), {90, analysisOf("b", 90, 72, Beat::Steady)});
        desk.learn();
        CHECK(changeInto(desk, "b") == automaticFar);
        desk.tunes.at("b") = close;
        desk.learn();
        check();
    }
}

TEST_CASE("A choice that does not fit gives way to the transition of the app, and stays in the project",
          "[room][choice]")
{
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.add("c", 118);
    const auto mix = desk.songs();
    // These two play together, so nothing falls and rises.
    desk.choose("b", Fade, 4);
    const auto choice = desk.entry("b").chosenTransition;
    desk.turns();
    CHECK(desk.songs() == mix);
    CHECK(changeInto(desk, "b") == automatic);
    REQUIRE(choice);
    CHECK(desk.entry("b").chosenTransition == choice);
}

// A long queue is built a few changes at a time.
TEST_CASE("In a long queue the chosen transition is in the mix at the next look of the app", "[room][choice]")
{
    const auto place = GENERATE(1, 6, 11);
    INFO("song " << place);
    Desk desk;
    for (int i = 0; i < 12; ++i)
        desk.add("s" + std::to_string(i), 120 + i % 3);
    const auto name = "s" + std::to_string(place);
    desk.choose(name, Crossfade, 8);
    desk.room->update();
    INFO(desk.mix());
    CHECK(changeInto(desk, name) == std::optional(Record{Crossfade, 8}));
    // And the others are all on the beat soon after.
    desk.turns(6);
    for (int i = 1; i < 12; ++i)
        CHECK(changeInto(desk, "s" + std::to_string(i)) ==
              (i == place ? std::optional(Record{Crossfade, 8}) : automatic));
}

TEST_CASE("A song between the two gets the transition of the app, and the choice is back when it leaves",
          "[room][choice]")
{
    const bool removed = GENERATE(true, false);
    INFO((removed ? "taken out" : "moved away"));
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.add("x", 122);
    desk.choose("b", Crossfade, 8);
    desk.turns();
    const auto together = desk.songs();
    CHECK(changeInto(desk, "b") == std::optional(Record{Crossfade, 8}));
    const auto choice = desk.entry("b").chosenTransition;

    REQUIRE_FALSE(desk.room->move(desk.entry("x").id, desk.entry("a").id));
    desk.turns();
    REQUIRE(desk.order() == "a x b");
    CHECK(changeInto(desk, "x") == automatic);
    CHECK(changeInto(desk, "b") == automatic);
    CHECK(desk.entry("b").chosenTransition == choice);

    REQUIRE_FALSE(
        (removed ? desk.room->remove(desk.entry("x").id) : desk.room->move(desk.entry("x").id, desk.entry("b").id)));
    desk.turns();
    REQUIRE(desk.order() == (removed ? "a b" : "a b x"));
    INFO(desk.mix());
    CHECK(changeInto(desk, "b") == std::optional(Record{Crossfade, 8}));
    CHECK(desk.entry("b").chosenTransition == choice);
    CHECK(desk.songs()[0] == together[0]);
    CHECK(desk.songs()[1].start == together[1].start);
    if (!removed)
        CHECK(changeInto(desk, "x") == automatic);
}

TEST_CASE("A song that was not read yet does not come between the two, and the choice counts until it does",
          "[room][choice]")
{
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.choose("b", Crossfade, 8);
    desk.turns();
    const auto choice = desk.entry("b").chosenTransition;
    desk.holdFiles = true;
    desk.tunes["x"] = {122, analysisOf("x", 122, 96, Beat::Steady)};
    desk.room->add({"x"});
    REQUIRE_FALSE(desk.room->move(desk.queue().back().id, desk.entry("a").id));
    desk.turns();
    REQUIRE(desk.order() == "a x b");
    REQUIRE(desk.songs().size() == 2);
    // What is heard now is still "b" right after "a".
    CHECK(changeInto(desk, "b") == std::optional(Record{Crossfade, 8}));
    CHECK(desk.entry("b").chosenTransition == choice);

    desk.holdFiles = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (desk.songs().size() < 3 && std::chrono::steady_clock::now() < deadline)
    {
        desk.jobs->pump();
        desk.turns(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    desk.turns();
    INFO(desk.mix());
    REQUIRE(desk.order() == "a x b");
    CHECK(changeInto(desk, "x") == automatic);
    CHECK(changeInto(desk, "b") == automatic);
    CHECK(desk.entry("b").chosenTransition == choice);
}

TEST_CASE("A cut leaves no silence when the music stops before its last beat is over", "[room][choice]")
{
    Desk desk;
    // 5 ms before.
    desk.add("a", 120, 96, Beat::Steady, true, -rate / 200);
    desk.add("b", 124);
    desk.choose("b", Cut, 0);
    desk.turns();
    const auto songs = desk.songs();
    INFO(desk.mix());
    REQUIRE(changeInto(desk, "b") == std::optional(Record{Cut, 0}));
    CHECK(songs[0].end == songs[0].fileSamples);
    CHECK(std::abs(songs[1].start - songs[0].end) <= 1);
}

TEST_CASE("Without the file at the other speed a chosen crossfade takes 3 s, and stays chosen", "[room][choice]")
{
    Desk desk;
    desk.filesArrive = false;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.choose("b", Crossfade, 8);
    desk.turns();
    const auto planned = desk.songs();
    const auto choice = desk.entry("b").chosenTransition;
    REQUIRE(changeInto(desk, "b") == std::optional(Record{Crossfade, 8}));
    // While there is time, the project asks for the file.
    REQUIRE(planned[1].clip.speed != 1);

    // Less than 2.5 s before, it is time to decide. Nothing changes in the last 2 s.
    desk.playAt(planned[1].start - 23 * rate / 10);
    const auto decided = desk.songs();
    INFO(desk.mix());
    CHECK(decided[1].clip.speed == 1);
    CHECK(decided[0].end - decided[1].start == shortCrossfade);
    REQUIRE(decided[0].transition);
    CHECK(decided[0].transition->type == Crossfade);
    // 3 s of "a", which has two beats in each. The two crossfades are not the same one.
    CHECK(std::abs(decided[0].transition->lengthBeats - 6) < 0.01);
    CHECK(desk.entry("b").chosenTransition == choice);

    // Less than 2 s before, it is too late for this change, so nothing else moves when the file arrives.
    desk.playAt(planned[1].start - 3 * rate / 2);
    CHECK(desk.songs() == decided);
    desk.filesArrive = true;
    const auto revision = desk.bus.revision();
    desk.learn();
    CHECK(desk.bus.revision() == revision);
    // Back where there is time.
    desk.playAt(planned[1].start - 10 * rate);
    CHECK(desk.songs() == planned);
    CHECK(desk.entry("b").chosenTransition == choice);
}

// Of this test alone, and gone with it.
struct Folder
{
    const std::filesystem::path path = std::filesystem::temp_directory_path() / ("deejai-choice-" + generateId());

    ~Folder()
    {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};
juce::File fileAt(const std::filesystem::path &path)
{
    const auto text = path.u8string();
    return juce::File(juce::String::fromUTF8(reinterpret_cast<const char *>(text.c_str())));
}

float largestStep(const std::vector<float> &heard, float last)
{
    float largest = 0;
    for (const auto sample : heard)
        largest = std::max(largest, std::abs(sample - std::exchange(last, sample)));
    return largest;
}

TEST_CASE("Without the file at the other speed a cut is still a cut, without silence or a crack", "[room][choice]")
{
    Desk desk;
    desk.filesArrive = false;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.choose("b", Cut, 0);
    desk.turns();
    const auto planned = desk.songs();
    REQUIRE(changeInto(desk, "b") == std::optional(Record{Cut, 0}));
    REQUIRE(planned[1].clip.speed != 1);
    desk.playAt(planned[1].start - 23 * rate / 10);
    const auto songs = desk.songs();
    INFO(desk.mix());
    // The same cut, on the same beat of both, with "b" at its own speed.
    CHECK(changeInto(desk, "b") == std::optional(Record{Cut, 0}));
    CHECK(songs[0] == planned[0]);
    CHECK(std::abs(songs[1].start - planned[1].start) <= 1);
    CHECK(songs[1].clip.sourceOffsetSamples == planned[1].clip.sourceOffsetSamples);
    REQUIRE(songs[1].clip.speed == 1);
    REQUIRE(std::abs(songs[1].start - songs[0].end) <= 1);

    // "a" is a constant level, so without its fade the cut would be a step of 0.5, wherever it falls. "b" is a sine
    // that is at zero on its first sample that is heard, because the start of a song has no fade: that first sound is
    // of the music. Then any other step, and any sample that is lost, is of the mix.
    constexpr float level = 0.5f, peak = 0.4f;
    constexpr double turn = 2 * std::numbers::pi * 100 / rate;
    const auto wave = [&](std::int64_t n) {
        return float(peak * std::sin(turn * double(n - songs[1].clip.sourceOffsetSamples)));
    };
    const juce::ScopedJuceInitialiser_GUI gui;
    const Folder folder;
    REQUIRE(std::filesystem::create_directories(folder.path / "media"));
    const auto write = [&](const std::string &name, const std::function<float(std::int64_t)> &sampleAt) {
        juce::AudioBuffer<float> audio(2, int(desk.tunes.at(name).analysis->durationSamples));
        for (int ch = 0; ch < 2; ++ch)
            for (int n = 0; n < audio.getNumSamples(); ++n)
                audio.setSample(ch, n, sampleAt(n));
        std::unique_ptr<juce::OutputStream> stream(
            fileAt(folder.path / "media" / (name + ".wav")).createOutputStream().release());
        REQUIRE(stream);
        auto writer = juce::WavAudioFormat{}.createWriterFor(
            stream, juce::AudioFormatWriterOptions{}.withSampleRate(rate).withNumChannels(2).withBitsPerSample(16));
        REQUIRE(writer);
        REQUIRE(writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples()));
    };
    write("a", [](std::int64_t) { return level; });
    write("b", wave);

    constexpr int around = rate / 10;
    const auto cut = songs[1].start;
    std::vector<float> heard;
    {
        PlaybackEngine engine([&](const std::string &file) { return folder.path / file; });
        engine.apply(desk.bus.snapshot());
        heard = engine.render(cut - around, 2 * around)[0];
    }
    // Outside the 5 ms of the fade, with one more on each side for the rounding, every sample is the one of its song.
    // 16 bits and the sums of the engine are 20 times more exact than this, and it is 250 times less than the level
    // that falls.
    constexpr float tolerance = 0.002f;
    for (int i = 0; i < 2 * around; ++i)
        if (i < around - cutFade - 1 || i > around)
            if (const auto wanted = i < around ? level : wave(songs[1].clip.sourceOffsetSamples + i - around);
                std::abs(heard[std::size_t(i)] - wanted) > tolerance)
                FAIL("Sample " << i << " is " << heard[std::size_t(i)] << " and not " << wanted);
    // From one sample to the next the sound moves by as much as the level that falls and the sine. With a fifth more
    // for the rounding, it is still 50 times less than the step of a cut without the fade.
    CHECK(largestStep(heard, level) < 1.2f * (level / float(cutFade) + float(peak * turn)));
}

TEST_CASE("In the last 5 ms before a chosen cut, the app leaves the mix as it is", "[room][choice]")
{
    const bool playing = GENERATE(true, false);
    const std::int64_t left = GENERATE(cutFade - 1, cutFade / 2, 1);
    INFO((playing ? "playing" : "paused") << ", " << left << " samples before the cut");
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.add("c", 118);
    desk.choose("b", Cut, 0);
    desk.turns();
    const auto songs = desk.songs();
    REQUIRE(changeInto(desk, "b") == std::optional(Record{Cut, 0}));
    const auto cut = songs[1].start;
    for (const auto before : {10 * rate, rate, rate / 10})
        desk.playAt(cut - before);
    const auto project = desk.bus.snapshot();
    if (!playing)
        REQUIRE_FALSE(desk.clock.pause());
    desk.clock.now.sample = cut - left;
    desk.turns();
    // Nothing is new in it, but the app looks at the whole mix again.
    desk.learn();
    INFO(desk.mix());
    CHECK(desk.bus.snapshot() == project);
    desk.playAt(cut + rate);
    CHECK(desk.bus.snapshot() == project);
    CHECK(desk.songs() == songs);
}

TEST_CASE("Next does not wait for the chosen transition, which is back before the point where it was pressed",
          "[room][choice]")
{
    const auto how = GENERATE(SongChange::Cut, SongChange::Transition);
    INFO((how == SongChange::Cut ? "one click" : "two clicks"));
    // One with the choice, and one where nobody chose anything.
    Desk chosen, plain;
    for (auto *desk : {&chosen, &plain})
    {
        desk->add("a", 120);
        desk->add("b", 124);
        desk->add("c", 118);
    }
    chosen.choose("b", Crossfade, 16);
    chosen.turns();
    const auto planned = chosen.songs(), usual = plain.songs();
    const auto choice = chosen.entry("b").chosenTransition;
    CHECK(changeInto(chosen, "b") == std::optional(Record{Crossfade, 16}));
    for (auto *desk : {&chosen, &plain})
    {
        desk->playAt(11 * rate);
        REQUIRE_FALSE(desk->room->next(how));
        desk->turns();
    }
    CHECK(chosen.mix() == plain.mix());
    CHECK(chosen.songs()[0].end < 20 * rate);
    if (how == SongChange::Transition)
        CHECK(changeInto(chosen, "b") == std::optional(Record{BassSwap, 8}));
    CHECK(chosen.entry("b").chosenTransition == choice);

    for (auto *desk : {&chosen, &plain})
        desk->playAt(5 * rate);
    INFO(chosen.mix());
    CHECK(chosen.songs() == planned);
    CHECK(plain.songs() == usual);
    CHECK(chosen.entry("b").chosenTransition == choice);
}

TEST_CASE("Previous after a cut brings back the chosen transition with the end of the song", "[room][choice]")
{
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.add("c", 118);
    desk.choose("b", Crossfade, 8);
    desk.turns();
    const auto planned = desk.songs();
    const auto choice = desk.entry("b").chosenTransition;
    REQUIRE(choice);
    REQUIRE(changeInto(desk, "b") == std::optional(Record{Crossfade, 8}));
    desk.playAt(5 * rate);
    REQUIRE_FALSE(desk.room->next(SongChange::Cut));
    REQUIRE(desk.songs()[0].end < 6 * rate);
    desk.playAt(desk.songs()[1].start + rate);
    CHECK(desk.entry("b").chosenTransition == choice);

    REQUIRE_FALSE(desk.room->previous());
    INFO(desk.mix());
    CHECK(desk.clock.now.sample == 0);
    CHECK(desk.clock.now.state == Transport::State::playing);
    // Before the app looks at it again.
    CHECK(desk.songs() == planned);
    desk.turns();
    CHECK(desk.songs() == planned);
    CHECK(desk.entry("b").chosenTransition == choice);
}

TEST_CASE("One undo takes back the choice and the mix with it, and redo brings both again", "[room][choice]")
{
    // What was chosen before, if anything, and what the person does now.
    using Choice = std::optional<Record>;
    const auto [first, second] =
        GENERATE(std::pair{Choice{}, Choice{Record{Crossfade, 8}}}, std::pair{Choice{}, Choice{Record{Cut, 0}}},
                 std::pair{Choice{Record{Crossfade, 8}}, Choice{Record{BassSwap, 32}}},
                 std::pair{Choice{Record{Crossfade, 8}}, Choice{}});
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.add("c", 118);
    const auto choose = [&](const Choice &choice) {
        if (choice)
            desk.choose("b", choice->type, choice->beats);
        else
            REQUIRE(desk.bus.execute(SetChosenTransitionCommand{desk.entry("b").id}).ok);
        desk.turns();
    };
    if (first)
        choose(first);
    const auto before = desk.bus.snapshot();
    const auto mixBefore = desk.songs();
    CHECK(changeInto(desk, "b") == (first ? first : automatic));
    choose(second);
    const auto after = desk.bus.snapshot();
    const auto mixAfter = desk.songs();
    CHECK(changeInto(desk, "b") == (second ? second : automatic));

    for (int i = 0; i < 2; ++i)
    {
        INFO("round " << i);
        REQUIRE_FALSE(desk.room->state().blocked.undo);
        REQUIRE(desk.undo());
        desk.turns();
        CHECK(desk.queue() == before.queue);
        CHECK(desk.songs() == mixBefore);
        REQUIRE_FALSE(desk.room->state().blocked.redo);
        REQUIRE(desk.redo());
        desk.turns();
        CHECK(desk.queue() == after.queue);
        CHECK(desk.songs() == mixAfter);
    }
}

TEST_CASE("Opening a mix with a chosen transition changes nothing in it", "[room][choice][reopened]")
{
    // The second one does not fit between these songs, so the mix has the one of the app.
    const auto [type, beats] = GENERATE(Record{Crossfade, 8}, Record{Fade, 4});
    INFO("type " << int(type));
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.add("c", 118);
    desk.choose("b", type, beats);
    desk.turns();
    REQUIRE(changeInto(desk, "b") == (type == Fade ? automatic : std::optional(Record{type, beats})));
    const auto saved = desk.bus.snapshot();
    const auto revision = desk.bus.revision();

    // Another day the analyses and the files at another speed come again, after the project.
    for (auto &[name, tune] : desk.tunes)
        tune.known = false;
    desk.filesArrive = false;
    desk.openRoom();
    desk.turns();
    for (const auto *name : {"b", "a", "c"})
        desk.learn({name});
    desk.filesArrive = true;
    desk.learn();
    CHECK(desk.bus.revision() == revision);
    CHECK(desk.bus.snapshot() == saved);
}

// A song that gave way at once, by Next with one click, in a mix that was opened again. Only the mix knows it.
void openAfterCut(Desk &desk)
{
    desk.add("a", 120);
    desk.add("b", 124);
    desk.add("c", 118);
    desk.add("d", 122);
    desk.playAt(11 * rate);
    REQUIRE_FALSE(desk.room->next(SongChange::Cut));
    REQUIRE_FALSE(desk.clock.pause());
    desk.turns();
    REQUIRE(desk.songs()[0].end < 12 * rate);
    desk.openRoom();
    desk.turns();
}

TEST_CASE("In a mix that was opened again, a choice only changes its two songs and what comes after",
          "[room][choice][reopened]")
{
    Desk desk;
    openAfterCut(desk);
    const auto saved = desk.songs();
    desk.choose("c", Crossfade, 8);
    desk.turns();
    INFO(desk.mix());
    const auto songs = desk.songs();
    CHECK(changeInto(desk, "c") == std::optional(Record{Crossfade, 8}));
    CHECK(changeInto(desk, "d") == automatic);
    // The cut stays, although no choice asks for it.
    CHECK(songs[0] == saved[0]);
    CHECK(songs[1].start == saved[1].start);
    CHECK(songs[1].clip.sourceOffsetSamples == saved[1].clip.sourceOffsetSamples);
    CHECK(songs[1].clip.speed == saved[1].clip.speed);
}

TEST_CASE("In a mix that was opened again, undoing a choice brings back the cut that was there",
          "[room][choice][reopened]")
{
    Desk desk;
    openAfterCut(desk);
    const auto saved = desk.bus.snapshot();
    const auto cut = desk.songs();
    desk.choose("b", Crossfade, 8);
    desk.turns();
    CHECK(changeInto(desk, "b") == std::optional(Record{Crossfade, 8}));
    CHECK(desk.songs()[0].end > 40 * rate);
    REQUIRE(desk.undo());
    desk.turns();
    INFO(desk.mix());
    CHECK(desk.queue() == saved.queue);
    CHECK(desk.songs()[0].end == cut[0].end);
    CHECK(desk.songs()[1].start == cut[1].start);
}

TEST_CASE("The question about the order keeps the two songs of a choice in their places", "[room][choice]")
{
    const auto song = [](const std::string &id, const std::string &after = {}) {
        QueueEntry entry{id, id + ".mp3", false, "media of " + id, {}};
        if (!after.empty())
            entry.chosenTransition = ChosenTransition{Crossfade, 8, after};
        return entry;
    };
    const auto traitsOf = [](const Id &mediaId) { return std::optional(mix::SongTraits{mediaId, 120, {}, -12}); };
    // The songs that stay, in one line.
    const auto pinned = [&](const std::vector<QueueEntry> &queue, std::size_t keep) {
        std::string line;
        for (const auto &each : room::queueToOrder(queue, keep, keep, {}, traitsOf).songs)
            line += each.pinned ? each.id : "";
        return line;
    };
    const std::vector queue{song("a"), song("b", "a"), song("c"), song("d"), song("e", "d")};
    CHECK(pinned(queue, 0) == "abde");
    // The first song of the pair is the one that plays, or both were already heard.
    CHECK(pinned(queue, 1) == "bde");
    CHECK(pinned(queue, 2) == "de");
    CHECK(pinned({song("a"), song("b", "a"), song("c", "b")}, 0) == "abc");
    // Apart, or in the other order, the choice only waits.
    CHECK(pinned({song("a"), song("x"), song("b", "a")}, 0).empty());
    CHECK(pinned({song("b", "a"), song("a")}, 0).empty());
}

TEST_CASE("The app orders the queue without coming between two songs with a chosen transition", "[room][choice]")
{
    const bool playing = GENERATE(false, true);
    INFO((playing ? "the first one plays" : "before Play"));
    // Whether the person chose something, and what the order of the app is then.
    const auto arranged = [&](bool chosen) {
        Desk desk(true);
        // Long enough for the change to be far away.
        desk.add("a", 120, 160);
        desk.add("far", 90);
        REQUIRE(desk.order() == "a far");
        if (playing)
            desk.playAt(5 * rate);
        if (chosen)
            desk.choose("far", Fade, 2);
        desk.turns();
        desk.orders.clear();
        // It has the speed of the first one, so its place is right after it.
        desk.add("near", 121);
        for (const auto &order : desk.orders)
            CHECK((!chosen || order.find("a far") != std::string::npos));
        if (chosen)
        {
            CHECK(changeInto(desk, "far") == std::optional(Record{Fade, 2}));
            // The person did not move any of them.
            for (const auto &entry : desk.queue())
                CHECK_FALSE(entry.fixed);
        }
        return desk.order();
    };
    // Without a choice the app does separate them.
    REQUIRE(arranged(false) == "a near far");
    CHECK(arranged(true) == "a far near");
}

TEST_CASE("No song is suggested between two songs with a chosen transition", "[room][choice]")
{
    Desk desk;
    desk.add("a", 120, 160);
    desk.add("far", 90);
    desk.add("near", 121);
    desk.playAt(5 * rate);
    const auto suggested = [&] {
        const auto suggestion = desk.room->state().suggestion;
        return suggestion ? suggestion->song.name : "nothing";
    };
    REQUIRE(suggested() == "near");
    desk.choose("far", Fade, 2);
    desk.turns();
    CHECK(suggested() == "nothing");
    REQUIRE(desk.bus.execute(SetChosenTransitionCommand{desk.entry("far").id}).ok);
    desk.turns();
    CHECK(suggested() == "near");
}

TEST_CASE("An order that was being chosen when the choice changed is dropped", "[room][choice]")
{
    Desk desk(true);
    desk.add("a", 120, 160);
    desk.add("far", 90);
    SECTION("The person chose something meanwhile")
    {
        desk.holdOrder = true;
        desk.add("near", 121);
        REQUIRE(desk.calculations.size() == 1);
        desk.choose("far", Fade, 2);
        desk.orders.clear();
        desk.holdOrder = false;
        desk.turns();
        CHECK(desk.orders == std::vector<std::string>{"a far near"});
    }
    SECTION("The person took the choice back meanwhile")
    {
        desk.choose("far", Fade, 2);
        desk.turns();
        desk.holdOrder = true;
        desk.add("near", 121);
        REQUIRE(desk.calculations.size() == 1);
        REQUIRE(desk.bus.execute(SetChosenTransitionCommand{desk.entry("far").id}).ok);
        desk.holdOrder = false;
        desk.turns();
        CHECK(desk.order() == "a near far");
    }
}

TEST_CASE("A project whose file is missing opens with the choice and the mix as they were saved", "[room][choice]")
{
    // The one that enters, or the one that leaves.
    const std::string missing = GENERATE("b", "a");
    INFO("without " << missing);
    const Folder folder;
    std::map<std::string, Tune> tunes;
    ProjectSnapshot saved;
    {
        ProjectSession session;
        REQUIRE(session.createProject(folder.path, {generateId(), "Choice", rate, 120.0, {4, 4}}).ok);
        Desk desk(session.bus(), {});
        std::filesystem::create_directories(folder.path / "media");
        for (const auto &[name, bpm] : {std::pair{"a", 120.0}, std::pair{"b", 124.0}, std::pair{"c", 118.0}})
        {
            // Opening only asks whether it can be read.
            std::ofstream(folder.path / "media" / (std::string(name) + ".wav")) << "audio";
            desk.add(name, bpm);
        }
        desk.choose("b", Crossfade, 8);
        desk.turns();
        REQUIRE(changeInto(desk, "b") == std::optional(Record{Crossfade, 8}));
        tunes = desk.tunes;
        saved = desk.bus.snapshot();
        REQUIRE(session.saveProject().ok);
    }
    REQUIRE(std::filesystem::remove(folder.path / "media" / (missing + ".wav")));

    ProjectSession session;
    const auto opened = session.openProject(folder.path);
    REQUIRE(opened.ok);
    REQUIRE(opened.missingMedia.size() == 1);
    for (auto &[name, tune] : tunes)
        tune.known = false;
    Desk desk(session.bus(), tunes);
    // Nobody can prepare it at another speed.
    desk.filesArrive = false;
    desk.turns();
    // Its analysis never comes.
    for (const auto *name : {"c", "b", "a"})
        if (name != missing)
            desk.learn({name});
    REQUIRE_FALSE(desk.room->play());
    desk.playAt(3 * rate);
    CHECK_FALSE(session.hasUnsavedChanges());
    CHECK(desk.bus.snapshot() == saved);
    CHECK(desk.entry("b").chosenTransition == ChosenTransition{Crossfade, 8, desk.entry("a").id});
}
} // namespace
