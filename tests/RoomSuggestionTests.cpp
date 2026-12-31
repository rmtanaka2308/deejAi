// Acceptance tests for the next song that the Sala suggests to whoever arranges the queue by hand (RF-39, #73). With a
// simulated clock and files that are only numbers, because no suggestion touches the sound. mix/QueueOrderTests.cpp
// says why each song is the best one.
#include "AutoOrder.h"
#include "DraftSession.h"
#include "Room.h"
#include "Suggestions.h"
#include "TestMusic.h"
#include "Timeline.h"
#include <algorithm>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace
{
using namespace deejai;
using mix::test::Beat;

constexpr int rate = 48000;
constexpr auto noLongerHolds = "Esta sugestão não vale mais.";
const std::string nothing = "nothing";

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

struct Tune
{
    std::string name;
    double bpm = 120;
    std::string key = "8A";
    int beats = 128;
    Beat beat = Beat::Steady;
};

struct Sala
{
    struct Known final : SongAnalyses
    {
        explicit Known(const Sala &owner) : sala(owner)
        {
        }
        const Sala &sala;

        Status read(const Id &mediaId, const std::optional<Range> &) const override
        {
            Status status;
            status.state = sala.analysisOf(mediaId) ? State::Ready : State::Pending;
            return status;
        }
    } known{*this};
    CommandBus bus;
    Clock clock;
    struct File
    {
        std::string name;
        std::shared_ptr<const media::AudioAnalysis> analysis;
    };
    // By media.
    std::map<Id, File> files;
    // The names of the songs whose analysis did not end yet.
    std::set<std::string> pending;
    std::unique_ptr<JobManager> jobs;
    std::unique_ptr<room::Room> room;
    // What the Sala asked to run outside the message thread. It only waits here while `holdOrder`.
    std::vector<std::function<void()>> calculations;
    bool holdOrder = false;
    // How many times the page would get a new state.
    int changes = 0;

    // The app only chooses the order in a Sala that is made for it, as in RoomTests.cpp. In the others the queue stays
    // as the songs arrive, as if the person had arranged it.
    explicit Sala(const std::vector<Tune> &songs, bool ordersQueue = false, std::set<std::string> unknown = {})
        : pending(std::move(unknown))
    {
        JobManager::Options options;
        options.prepare = [this](const JobRequest &request, const CommandBus &) -> JobManager::Preparation {
            const auto name = std::get<ImportJob>(request).path;
            const auto file = std::ranges::find(files, name, [](const auto &known) { return known.second.name; });
            const auto length = file->second.analysis->durationSamples;
            JobDefinition job;
            job.id = generateId();
            job.kind = JobKind::ImportMedia;
            job.editsProject = true;
            job.run = [id = file->first, length](JobContext &context) -> JobOutcome {
                if (!context.enterFinalStage())
                    return JobCancelled{};
                return JobSuccess{ImportResult{id}, "Import", {ImportMediaCommand{id, id, {}, length}}};
            };
            return job;
        };
        options.onChange = [this](const JobStatus &status) {
            if (room)
                room->jobChanged(status);
        };
        jobs = std::make_unique<JobManager>(bus, std::move(options));
        openRoom(ordersQueue);
        add(songs);
    }
    ~Sala()
    {
        room.reset();
        jobs.reset();
    }
    // Another one remembers nothing, as when the app opens again.
    void openRoom(bool ordersQueue = false)
    {
        room::Ordering ordering;
        if (ordersQueue)
            ordering.inBackground = [this](std::function<void()> work) {
                if (holdOrder)
                    calculations.push_back(std::move(work));
                else
                    work();
            };
        room = std::make_unique<room::Room>(
            bus, *jobs, clock, known, [this] { ++changes; }, std::function<void()>{},
            room::Rhythm{[this](const Id &mediaId) { return analysisOf(mediaId); },
                         [](const Id &, double) { return true; }},
            std::move(ordering));
    }

    std::shared_ptr<const media::AudioAnalysis> analysisOf(const Id &mediaId) const
    {
        const auto file = files.find(mediaId);
        return file == files.end() || pending.contains(file->second.name) ? nullptr : file->second.analysis;
    }
    void add(const std::vector<Tune> &songs)
    {
        std::vector<std::string> paths;
        for (const auto &song : songs)
        {
            files[generateId()] = {song.name, std::make_shared<const media::AudioAnalysis>(mix::test::music(
                                                  song.name, song.bpm, song.key, song.beat, song.beats))};
            paths.push_back(song.name);
        }
        room->add(paths);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (std::ranges::any_of(bus.snapshot().queue, [](const QueueEntry &entry) { return !entry.clipId; }))
        {
            REQUIRE(std::chrono::steady_clock::now() < deadline);
            jobs->pump();
            room->update();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        REQUIRE(this->songs().size() == files.size());
        settle();
    }
    // The same file again. As when the person picks it from the disk, the project gets another media and another entry.
    void addAgain(const std::string &name)
    {
        const auto file = std::ranges::find(files, name, [](const auto &known) { return known.second.name; })->second;
        const auto media = generateId(), entry = generateId();
        files[media] = file;
        REQUIRE(bus.executeGroup("Add", {ImportMediaCommand{media, name, {}, file.analysis->durationSamples},
                                         AddToQueueCommand{entry, name}, LinkQueueEntryCommand{entry, media}})
                    .ok);
        settle();
    }
    // The analysis of this song ends.
    void learn(const std::string &name)
    {
        REQUIRE(pending.erase(name) == 1);
        JobStatus done;
        done.kind = JobKind::AnalyzeMedia;
        done.state = JobState::Done;
        room->jobChanged(done);
        settle();
    }
    // Enough for the app to do all that it still wants to do with the queue.
    void settle()
    {
        for (int i = 0; i < 20; ++i)
            room->update();
    }

    std::vector<room::PlacedSong> songs() const
    {
        return room::readTimeline(bus.snapshot()).songs;
    }
    // The playback goes to this many seconds after the start of a song of the mix.
    void goTo(std::size_t song, double seconds)
    {
        clock.now.sample = songs().at(song).start + std::int64_t(seconds * rate);
    }
    std::int64_t change() const
    {
        return room->state().playback.value().changeSample;
    }

    // The queue of the project in one line, with the songs already heard and a star on the ones that the person moved.
    std::string order() const
    {
        std::string line;
        for (const auto &entry : bus.snapshot().queue)
            line += (line.empty() ? "" : " ") + entry.fileName + (entry.fixed ? "*" : "");
        return line;
    }
    Id id(const std::string &name) const
    {
        for (const auto &entry : bus.snapshot().queue)
            if (entry.fileName == name)
                return entry.id;
        FAIL("Not in the queue: " << name);
        return {};
    }
    // What mix/ says about the queue of now. It does not depend on the Sala, so it proves that each test starts from a
    // queue that really has something to suggest.
    std::string best() const
    {
        const auto queue = bus.snapshot().queue;
        const auto keep = room->held().songs.size();
        const auto next = mix::suggestNext(room::queueToOrder(queue, keep, keep, {}, [this](const Id &mediaId) {
            const auto analysis = analysisOf(mediaId);
            return analysis ? std::optional(mix::describeSong(*analysis)) : std::nullopt;
        }));
        return next ? std::ranges::find(queue, next->id, &QueueEntry::id)->fileName : nothing;
    }
    std::string suggested() const
    {
        const auto suggestion = room->state().suggestion;
        return suggestion ? suggestion->song.name : nothing;
    }
    room::Suggestion suggestion(const std::string &name) const
    {
        CHECK(suggested() == name);
        return room->state().suggestion.value_or(room::Suggestion{});
    }

    CommandResult undo()
    {
        return bus.undo([&](const auto &now, const auto &proposed) { return room->review(now, proposed); });
    }
    CommandResult redo()
    {
        return bus.redo([&](const auto &now, const auto &proposed) { return room->review(now, proposed); });
    }
};

// While "playing" plays, "near" is worth the most, because it plays at the same speed. Without it, it is "alike". Once
// "far" plays, it is "slow".
std::vector<Tune> example()
{
    return {{"playing", 120, "8A", 256}, {"far", 90}, {"near", 120}, {"slow", 90}, {"alike", 120}};
}

void refuse(Sala &sala, const Id &suggestion)
{
    const auto before = sala.bus.snapshot();
    const auto revision = sala.bus.revision();
    const auto error = sala.room->acceptSuggestion(suggestion);
    CHECK((error ? error->message : "accepted") == noLongerHolds);
    CHECK(sala.bus.revision() == revision);
    CHECK(sala.bus.snapshot() == before);
}

TEST_CASE("The same suggestion shows edited song info immediately", "[suggestions]")
{
    Sala sala(example());
    sala.settle();
    const auto before = sala.suggestion("near");
    REQUIRE_FALSE(sala.room->editSongInfo(before.song.id, "Maré", "Nina"));
    const auto after = sala.suggestion("Maré");
    CHECK(after.song.artist == "Nina");
    CHECK(after.id == before.id);
    REQUIRE(sala.undo().ok);
    CHECK(sala.suggestion("near") == before);
}

TEST_CASE("The app suggests the next song that is worth it, and the project does not change", "[suggestions]")
{
    Sala sala(example());
    REQUIRE(sala.best() == "near");
    // Before Play, the first song of the queue is the one that will play.
    const auto state = GENERATE(Transport::State::stopped, Transport::State::playing, Transport::State::paused);
    INFO("state " << int(state));
    if (state != Transport::State::stopped)
        sala.goTo(0, 5);
    sala.clock.now.state = state;
    sala.settle();
    const auto before = sala.bus.snapshot();
    const auto revision = sala.bus.revision();

    CHECK(sala.room->state().suggestionsOn);
    const auto suggestion = sala.suggestion("near");
    CHECK(suggestion.id.size() == generateId().size());
    CHECK(suggestion.id != suggestion.song.id);
    // As the queue shows it.
    CHECK(suggestion.song == sala.room->state().queue.at(1).song);
    // The words of the approved screen, in ui/room/scenes.ts.
    CHECK(suggestion.reason == "Mesma velocidade e tons que combinam.");

    // While it holds it is the same one, and the page is not told again.
    const auto told = sala.changes;
    bool isSame = true;
    for (int i = 0; i < 20; ++i)
    {
        if (state == Transport::State::playing)
            sala.clock.now.sample += rate;
        sala.room->update();
        isSame = isSame && sala.room->state().suggestion == suggestion;
    }
    CHECK(isSame);
    CHECK(sala.changes == told);
    CHECK(sala.bus.revision() == revision);
    CHECK(sala.bus.snapshot() == before);
}

TEST_CASE("Accepting puts the song next, in one step of undo", "[suggestions]")
{
    Sala sala(example());
    sala.clock.play();
    sala.goTo(0, 5);
    sala.settle();
    const auto before = sala.order();
    REQUIRE_FALSE(sala.room->acceptSuggestion(sala.suggestion("near").id));
    // As when the person moves it, its place is fixed. Then there is nothing else to suggest.
    const std::string after = "playing near* far slow alike";
    REQUIRE(sala.order() == after);
    sala.settle();
    CHECK(sala.suggested() == nothing);
    REQUIRE(sala.undo().ok);
    CHECK(sala.order() == before);
    REQUIRE(sala.redo().ok);
    CHECK(sala.order() == after);
}

TEST_CASE("The transition that the suggestion shows is the one that plays after it is accepted", "[suggestions]")
{
    struct Case
    {
        const char *what;
        std::vector<Tune> songs;
        const char *best;
        TransitionType type;
    };
    const auto pair = GENERATE(values<Case>(
        {{"same speed", example(), "near", TransitionType::BassSwap},
         // The best of two songs that are too far apart in speed.
         {"fade", {{"playing", 120, "8A", 256}, {"far", 90}, {"closer", 130}}, "closer", TransitionType::Fade},
         {"no beat",
          {{"playing", 120, "8A", 256, Beat::None}, {"far", 90}, {"near", 120}, {"slow", 90}},
          "near",
          TransitionType::Crossfade}}));
    INFO(pair.what);
    Sala sala(pair.songs);
    sala.clock.play();
    sala.goTo(0, 5);
    sala.settle();
    REQUIRE(sala.best() == pair.best);

    // What the mix does when the person moves the same song by hand.
    REQUIRE_FALSE(sala.room->move(sala.id(pair.best), std::nullopt));
    sala.settle();
    const auto mix = room::readTimeline(sala.bus.snapshot());
    const auto record = mix.songs.at(0).transition;
    REQUIRE(record);
    REQUIRE(record->type == pair.type);
    const auto seconds = double(mix.songs[0].end - room::changeStart(mix, 1)) / rate;
    REQUIRE(sala.undo().ok);
    sala.settle();

    const auto shown = sala.suggestion(pair.best);
    CHECK(shown.transition.type == record->type);
    CHECK(std::abs(shown.transition.beats - record->lengthBeats) < 0.01);
    // It is rounded for reading.
    CHECK(shown.transition.seconds == std::round(shown.transition.seconds));
    CHECK(std::abs(shown.transition.seconds - seconds) <= 0.51);

    REQUIRE_FALSE(sala.room->acceptSuggestion(shown.id));
    sala.settle();
    const auto accepted = sala.songs().at(0).transition;
    REQUIRE(accepted);
    CHECK(accepted->type == record->type);
    CHECK(accepted->lengthBeats == record->lengthBeats);
}

TEST_CASE("Nothing is suggested in place of a next song that the person chose", "[suggestions]")
{
    auto songs = example();
    songs.push_back({"odd", 140});
    Sala sala(songs);
    sala.clock.play();
    sala.goTo(0, 5);
    sala.settle();
    CHECK(sala.suggested() == "near");

    REQUIRE_FALSE(sala.room->move(sala.id("odd"), std::nullopt));
    sala.settle();
    REQUIRE(sala.order() == "playing odd* far near slow alike");
    // The queue would still gain with it.
    REQUIRE(sala.best() == "near");
    CHECK(sala.suggested() == nothing);

    // Without that choice, it is up to the app again.
    REQUIRE(sala.undo().ok);
    sala.settle();
    CHECK(sala.suggested() == "near");
    // Only the next one counts.
    REQUIRE_FALSE(sala.room->move(sala.id("odd"), sala.id("slow")));
    sala.settle();
    REQUIRE(sala.best() == "near");
    CHECK(sala.suggested() == "near");
}

TEST_CASE("With 30 s or less until the change nothing is suggested nor accepted", "[suggestions]")
{
    Sala sala(example());
    sala.clock.play();
    const auto limit = sala.change() - 30 * rate;
    sala.clock.now.sample = limit - 1;
    sala.settle();
    REQUIRE(sala.change() == limit + 30 * rate);
    const auto last = sala.suggestion("near");

    // The page may answer before the next update.
    sala.clock.now.sample = limit;
    refuse(sala, last.id);
    sala.settle();
    REQUIRE(sala.best() == "near");
    CHECK(sala.suggested() == nothing);
    refuse(sala, last.id);

    // The person still can.
    REQUIRE_FALSE(sala.room->move(sala.id("near"), std::nullopt));
    CHECK(sala.order() == "playing near* far slow alike");
}

TEST_CASE("A suggestion that no longer holds is refused and changes nothing", "[suggestions]")
{
    Sala sala(example());
    sala.clock.play();
    sala.goTo(0, 5);
    sala.settle();
    const auto old = sala.suggestion("near");
    // Without an update in between, because the page may answer to what it had on the screen.
    SECTION("the id is of something else")
    {
        refuse(sala, "");
        refuse(sala, generateId());
        // The one of the song is not the one of the suggestion.
        refuse(sala, old.song.id);
        // The right one still holds.
        CHECK_FALSE(sala.room->acceptSuggestion(old.id));
    }
    SECTION("the song left the queue")
    {
        REQUIRE_FALSE(sala.room->remove(sala.id("near")));
        refuse(sala, old.id);
        // Now it is another one, with an id of its own.
        sala.settle();
        CHECK(sala.suggestion("alike").id != old.id);
        refuse(sala, old.id);
    }
    SECTION("the person chose the next song")
    {
        REQUIRE_FALSE(sala.room->move(sala.id("alike"), std::nullopt));
        refuse(sala, old.id);
    }
    SECTION("another song plays")
    {
        sala.goTo(1, 20);
        refuse(sala, old.id);
        sala.settle();
        refuse(sala, old.id);
    }
    SECTION("it was already accepted")
    {
        REQUIRE_FALSE(sala.room->acceptSuggestion(old.id));
        refuse(sala, old.id);
    }
    SECTION("it was dismissed")
    {
        sala.room->dismissSuggestion(old.id);
        refuse(sala, old.id);
    }
    SECTION("the suggestions are off")
    {
        sala.room->setSuggestions(false);
        refuse(sala, old.id);
    }
}

TEST_CASE("After one is dismissed, none comes until the next song starts", "[suggestions]")
{
    Sala sala(example());
    sala.clock.play();
    sala.goTo(0, 5);
    sala.settle();
    const auto before = sala.bus.snapshot();
    const auto first = sala.suggestion("near");
    // The page may answer to an older one.
    sala.room->dismissSuggestion(generateId());
    sala.settle();
    CHECK(sala.suggestion("near") == first);

    sala.room->dismissSuggestion(first.id);
    CHECK(sala.suggested() == nothing);
    sala.settle();
    CHECK(sala.suggested() == nothing);
    // It is not an edit.
    CHECK(sala.bus.snapshot() == before);
    // Not even another one that is worth it.
    REQUIRE_FALSE(sala.room->remove(sala.id("near")));
    sala.settle();
    REQUIRE(sala.best() == "alike");
    CHECK(sala.suggested() == nothing);
    REQUIRE(sala.undo().ok);
    sala.settle();
    CHECK(sala.suggested() == nothing);

    sala.goTo(1, 20);
    sala.settle();
    REQUIRE(sala.room->state().playback.value().song.name == "far");
    REQUIRE(sala.best() == "slow");
    CHECK(sala.suggestion("slow").id != first.id);
}

TEST_CASE("Turned off nothing is suggested, and it only lasts until the app closes", "[suggestions]")
{
    Sala sala(example());
    sala.clock.play();
    sala.goTo(0, 5);
    sala.settle();
    const auto before = sala.bus.snapshot();
    const auto revision = sala.bus.revision();
    CHECK(sala.suggested() == "near");

    sala.room->setSuggestions(false);
    CHECK_FALSE(sala.room->state().suggestionsOn);
    CHECK(sala.suggested() == nothing);
    const auto told = sala.changes;
    sala.settle();
    // The page hears of it, once.
    CHECK(sala.changes == told + 1);
    CHECK(sala.suggested() == nothing);

    sala.room->setSuggestions(true);
    sala.settle();
    CHECK(sala.room->state().suggestionsOn);
    CHECK(sala.suggested() == "near");

    sala.room->setSuggestions(false);
    sala.settle();
    sala.openRoom();
    sala.settle();
    CHECK(sala.room->state().suggestionsOn);
    CHECK(sala.suggested() == "near");
    CHECK(sala.bus.revision() == revision);
    CHECK(sala.bus.snapshot() == before);
}

TEST_CASE("Undoing an accepted suggestion dismisses it", "[suggestions]")
{
    Sala sala(example());
    sala.clock.play();
    sala.goTo(0, 5);
    sala.settle();
    const auto first = sala.suggestion("near");
    REQUIRE_FALSE(sala.room->acceptSuggestion(first.id));
    sala.settle();
    REQUIRE(sala.undo().ok);
    REQUIRE(sala.order() == "playing far near slow alike");
    REQUIRE(sala.best() == "near");
    CHECK(sala.suggested() == nothing);
    refuse(sala, first.id);
    // Not even another one that is worth it.
    REQUIRE_FALSE(sala.room->remove(sala.id("near")));
    sala.settle();
    REQUIRE(sala.best() == "alike");
    CHECK(sala.suggested() == nothing);
    REQUIRE(sala.undo().ok);

    sala.goTo(1, 20);
    sala.settle();
    REQUIRE(sala.best() == "slow");
    CHECK(sala.suggested() == "slow");
}

TEST_CASE("Taking an accepted song out of the queue is not to undo it", "[suggestions]")
{
    Sala sala(example());
    sala.clock.play();
    sala.goTo(0, 5);
    sala.settle();
    REQUIRE_FALSE(sala.room->acceptSuggestion(sala.suggestion("near").id));
    REQUIRE_FALSE(sala.room->remove(sala.id("near")));
    sala.settle();
    REQUIRE(sala.best() == "alike");
    CHECK(sala.suggested() == "alike");
}

TEST_CASE("While the app calculates its order nothing is suggested", "[suggestions]")
{
    auto songs = example();
    Sala sala({songs.front()}, true);
    sala.clock.play();
    sala.goTo(0, 5);
    songs.erase(songs.begin());
    sala.add(songs);
    REQUIRE_FALSE(sala.room->move(sala.id("far"), std::nullopt));
    sala.settle();
    sala.goTo(1, 20);
    sala.settle();
    REQUIRE(sala.order() == "playing far* near alike slow");
    const auto old = sala.suggestion("slow");

    sala.holdOrder = true;
    sala.add({{"new", 120}});
    REQUIRE(sala.calculations.size() == 1);
    REQUIRE(sala.best() == "slow");
    CHECK(sala.suggested() == nothing);
    refuse(sala, old.id);

    sala.holdOrder = false;
    for (const auto &work : std::exchange(sala.calculations, {}))
        work();
    sala.settle();
    CHECK(sala.suggested() == sala.best());
}

TEST_CASE("Turning the suggestions off and on does not bring back a dismissed one", "[suggestions]")
{
    Sala sala(example());
    sala.clock.play();
    sala.goTo(0, 5);
    sala.settle();
    sala.room->dismissSuggestion(sala.suggestion("near").id);
    sala.room->setSuggestions(false);
    sala.settle();
    sala.room->setSuggestions(true);
    sala.settle();
    REQUIRE(sala.best() == "near");
    CHECK(sala.suggested() == nothing);

    sala.goTo(1, 20);
    sala.settle();
    REQUIRE(sala.best() == "slow");
    CHECK(sala.suggested() == "slow");
}

// What was dismissed (#457).

void playFrom(Sala &sala, std::size_t song, double seconds)
{
    sala.clock.play();
    sala.goTo(song, seconds);
    sala.settle();
}

// After "far", which plays second, the person dismisses "slow". Then the first song plays again.
void dismissAnotherAndGoBack(Sala &sala)
{
    playFrom(sala, 1, 20);
    REQUIRE(sala.room->state().playback.value().song.name == "far");
    sala.room->dismissSuggestion(sala.suggestion("slow").id);
    playFrom(sala, 0, 5);
    REQUIRE(sala.room->state().playback.value().song.name == "playing");
}

TEST_CASE("A dismissed next song does not come back after the same song, even after other dismissals", "[suggestions]")
{
    Sala sala(example());
    playFrom(sala, 0, 5);
    const auto before = sala.bus.snapshot();
    const auto revision = sala.bus.revision();
    const auto first = sala.suggestion("near");
    sala.room->dismissSuggestion(first.id);
    dismissAnotherAndGoBack(sala);
    REQUIRE(sala.best() == "near");
    CHECK(sala.suggested() == nothing);
    refuse(sala, first.id);
    // The other one is remembered too.
    playFrom(sala, 1, 20);
    REQUIRE(sala.best() == "slow");
    CHECK(sala.suggested() == nothing);
    // None of it is an edit, so there is nothing to undo nor to save.
    CHECK(sala.bus.revision() == revision);
    CHECK(sala.bus.snapshot() == before);

    // After the first song, another one is another suggestion.
    playFrom(sala, 0, 5);
    REQUIRE_FALSE(sala.room->remove(sala.id("near")));
    sala.settle();
    REQUIRE(sala.best() == "alike");
    CHECK(sala.suggested() == "alike");
}

TEST_CASE("A song dismissed after one song is still suggested after another", "[suggestions]")
{
    Sala sala(example());
    playFrom(sala, 0, 5);
    sala.room->dismissSuggestion(sala.suggestion("near").id);
    REQUIRE_FALSE(sala.room->move(sala.id("alike"), std::nullopt));
    playFrom(sala, 1, 20);
    REQUIRE(sala.order() == "playing alike* far near slow");
    REQUIRE(sala.best() == "near");
    CHECK(sala.suggested() == "near");
}

TEST_CASE("A dismissed song is suggested again with another transition", "[suggestions]")
{
    Sala sala(example());
    playFrom(sala, 0, 5);
    const auto first = sala.suggestion("near");
    REQUIRE(first.transition.type == TransitionType::BassSwap);
    sala.room->dismissSuggestion(first.id);
    dismissAnotherAndGoBack(sala);

    // The person chose a cut between the two while they were together, and then put "far" back in between.
    const auto playing = sala.id("playing"), near = sala.id("near");
    REQUIRE(sala.bus
                .executeGroup("Choose",
                              {MoveInQueueCommand{near, playing, false},
                               SetChosenTransitionCommand{near, ChosenTransition{TransitionType::Cut, 0, playing}},
                               MoveInQueueCommand{sala.id("far"), playing, false}})
                .ok);
    sala.settle();
    REQUIRE(sala.order() == "playing far near slow alike");
    REQUIRE(sala.best() == "near");
    CHECK(sala.suggestion("near").transition.type == TransitionType::Cut);
}

TEST_CASE("A dismissed transition is the same one when the screen shows the same", "[suggestions]")
{
    room::Suggestions suggestions;
    const auto suggests = [&](TransitionType type, double beats, double seconds) {
        suggestions.answer({}, room::Suggestions::Proposal{"entry", {type, beats, seconds}, "", {"a", "b"}});
        return suggestions.proposal().has_value();
    };
    REQUIRE(suggests(TransitionType::Crossfade, 6, 3));
    suggestions.dismiss(suggestions.proposal()->id);
    // The song that plays is now a little faster, so 3 s have more beats.
    CHECK_FALSE(suggests(TransitionType::Crossfade, 6.12, 3));
    CHECK(suggests(TransitionType::Crossfade, 16, 8));
    REQUIRE(suggests(TransitionType::BassSwap, 16, 8));
    suggestions.dismiss(suggestions.proposal()->id);
    // And 16 beats are shorter.
    CHECK_FALSE(suggests(TransitionType::BassSwap, 16, 7));
    CHECK(suggests(TransitionType::BassSwap, 8, 4));
    CHECK(suggests(TransitionType::Crossfade, 16, 8));
}

TEST_CASE("A dismissed song that leaves the queue and is added again is still the same suggestion", "[suggestions]")
{
    // Without "alike", which would be worth as much as "near" and closer to the front.
    Sala sala({{"playing", 120, "8A", 256}, {"far", 90}, {"near", 120}, {"slow", 90}});
    playFrom(sala, 0, 5);
    sala.room->dismissSuggestion(sala.suggestion("near").id);
    dismissAnotherAndGoBack(sala);
    const auto old = sala.id("near");
    REQUIRE_FALSE(sala.room->remove(old));
    sala.addAgain("near");
    REQUIRE(sala.id("near") != old);
    REQUIRE(sala.best() == "near");
    CHECK(sala.suggested() == nothing);
}

TEST_CASE("A dismissed song does not come back when the one before it plays again from another place in the queue",
          "[suggestions]")
{
    Sala sala({{"playing", 120, "8A", 256}, {"far", 90}, {"slow", 90}, {"near", 120}});
    playFrom(sala, 0, 5);
    sala.room->dismissSuggestion(sala.suggestion("near").id);
    sala.addAgain("playing");
    const auto again = sala.bus.snapshot().queue.back().id;
    REQUIRE_FALSE(sala.room->move(again, sala.id("far")));
    sala.settle();
    REQUIRE(sala.order() == "playing far playing* slow near");
    playFrom(sala, 2, 20);
    REQUIRE(sala.room->state().playback.value().song.id == again);
    REQUIRE(sala.best() == "near");
    CHECK(sala.suggested() == nothing);
}

TEST_CASE("Turning the suggestions off and on keeps all that was dismissed", "[suggestions]")
{
    Sala sala(example());
    playFrom(sala, 0, 5);
    sala.room->dismissSuggestion(sala.suggestion("near").id);
    dismissAnotherAndGoBack(sala);
    sala.room->setSuggestions(false);
    sala.settle();
    sala.room->setSuggestions(true);
    sala.settle();
    REQUIRE(sala.best() == "near");
    CHECK(sala.suggested() == nothing);
    playFrom(sala, 1, 20);
    REQUIRE(sala.best() == "slow");
    CHECK(sala.suggested() == nothing);
}

TEST_CASE("An accepted suggestion that was undone does not come back after other dismissals", "[suggestions]")
{
    Sala sala(example());
    playFrom(sala, 0, 5);
    REQUIRE_FALSE(sala.room->acceptSuggestion(sala.suggestion("near").id));
    sala.settle();
    REQUIRE(sala.undo().ok);
    sala.settle();
    dismissAnotherAndGoBack(sala);
    REQUIRE(sala.best() == "near");
    CHECK(sala.suggested() == nothing);
}

TEST_CASE("What was dismissed is forgotten when the project is opened again", "[suggestions]")
{
    Sala sala(example());
    playFrom(sala, 0, 5);
    sala.room->dismissSuggestion(sala.suggestion("near").id);
    REQUIRE(sala.suggested() == nothing);
    sala.openRoom();
    sala.settle();
    CHECK(sala.suggested() == "near");
}

TEST_CASE("Only songs that were analyzed are suggested, and only after one that was", "[suggestions]")
{
    const std::string missing = GENERATE("near", "playing");
    INFO("without the analysis of " << missing);
    Sala sala({{"playing", 120, "8A", 256}, {"far", 90}, {"near", 120}}, false, {missing});
    sala.clock.play();
    sala.goTo(0, 5);
    sala.settle();
    CHECK(sala.suggested() == nothing);
    sala.learn(missing);
    REQUIRE(sala.best() == "near");
    CHECK(sala.suggested() == "near");
}

TEST_CASE("In a queue that the app orders, there is one after the person puts a song out of that order",
          "[suggestions]")
{
    auto songs = example();
    // Before Play the app could put any song first.
    Sala sala({songs.front()}, true);
    sala.clock.play();
    sala.goTo(0, 5);
    songs.erase(songs.begin());
    sala.add(songs);
    REQUIRE(sala.order() == "playing near alike far slow");
    CHECK(sala.suggested() == nothing);
    REQUIRE_FALSE(sala.room->move(sala.id("far"), std::nullopt));
    sala.settle();
    CHECK(sala.suggested() == nothing);

    sala.goTo(1, 20);
    sala.settle();
    REQUIRE(sala.order() == "playing far* near alike slow");
    REQUIRE(sala.best() == "slow");
    REQUIRE_FALSE(sala.room->acceptSuggestion(sala.suggestion("slow").id));
    sala.settle();
    CHECK(sala.order() == "playing far* slow* near alike");
}

TEST_CASE("The suggestion stays during a request to the AI, and can be accepted", "[suggestions]")
{
    Sala sala(example());
    sala.clock.play();
    sala.goTo(0, 5);
    sala.settle();
    DraftSession drafts{sala.bus, [&](const std::vector<Command> &commands, const ProjectSnapshot &after) {
                            return sala.room->assemble(commands, after);
                        }};
    const auto request = drafts.open("Pedido").value();
    REQUIRE(drafts.find(request)->execute(MoveInQueueCommand{sala.id("slow"), sala.id("alike"), true}).ok);
    sala.settle();
    REQUIRE_FALSE(sala.room->acceptSuggestion(sala.suggestion("near").id));
    CHECK(sala.order() == "playing near* far slow alike");
    CHECK(drafts.find(request) != nullptr);
}

TEST_CASE("The reason only says what is true of the two songs", "[suggestions]")
{
    using mix::KeyMatch;
    using mix::Meeting;
    const auto reason = [](Meeting meeting, std::optional<double> speed, KeyMatch key) {
        return room::suggestionReason({mix::Place::Chosen, meeting, speed, key, {}});
    };
    CHECK(reason(Meeting::Together, 1, KeyMatch::Compatible) == "Mesma velocidade e tons que combinam.");
    CHECK(reason(Meeting::Together, 1, KeyMatch::Clashing) == "Mesma velocidade, mas os tons não combinam.");
    CHECK(reason(Meeting::Together, 1, KeyMatch::Unknown) == "Mesma velocidade.");
    // The screen shows 124 and 126 BPM, so they are not the same.
    CHECK(reason(Meeting::Together, 124.0 / 126, KeyMatch::Compatible) == "Velocidade parecida e tons que combinam.");
    CHECK(reason(Meeting::Together, 124.0 / 126, KeyMatch::Clashing) ==
          "Velocidade parecida, mas os tons não combinam.");
    CHECK(reason(Meeting::Together, 124.0 / 126, KeyMatch::Unknown) == "Velocidade parecida.");
    // Here the gain is in the songs after it, and the keys do not count.
    for (const auto meeting : {Meeting::Fade, Meeting::ShortCrossfade})
        CHECK(reason(meeting, {}, KeyMatch::Clashing) == "A fila combina melhor com ela agora.");
}
} // namespace
