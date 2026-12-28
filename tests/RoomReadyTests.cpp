// Acceptance tests for #538 (RF-10, RF-30, RF-39): what plays first gets ready first. The Sala, the jobs, the analyses
// and the preparation of the files are the ones of the app. Only the heavy work is of the test, which says which songs
// may end theirs. Nothing here measures time: a deadline only ends a test that already failed.
#include "JobManager.h"
#include "ProjectAnalyses.h"
#include "ProjectStretches.h"
#include "Room.h"
#include "TestMusic.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace
{
using namespace deejai;
namespace fs = std::filesystem;

constexpr int rate = 48000;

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

// Stands for one kind of heavy work, in the threads of the jobs. A song that may not end goes on until someone cancels
// it, as a very long one.
class Work
{
  public:
    // False when it was cancelled.
    bool run(const std::string &song, const std::function<bool()> &isCancelled)
    {
        int start = 0;
        {
            const std::scoped_lock lock(mutex_);
            began_.push_back(song);
            start = steps_;
        }
        while (!isCancelled())
        {
            {
                const std::scoped_lock lock(mutex_);
                if (length_ > 0 ? steps_ - start >= length_ : !allowed_ || allowed_->contains(song))
                {
                    ended_.push_back(song);
                    return true;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    }
    void allowOnly(std::set<std::string> songs)
    {
        const std::scoped_lock lock(mutex_);
        allowed_ = std::move(songs);
    }
    void allowAll()
    {
        const std::scoped_lock lock(mutex_);
        allowed_.reset();
    }
    // From now on every song takes this many steps in a row, whichever it is. All that run take each step together.
    void takeSteps(int length)
    {
        const std::scoped_lock lock(mutex_);
        length_ = length;
    }
    void step()
    {
        const std::scoped_lock lock(mutex_);
        ++steps_;
    }
    bool hasBegun(const std::string &song) const
    {
        const std::scoped_lock lock(mutex_);
        return std::ranges::find(began_, song) != began_.end();
    }
    std::ptrdiff_t timesBegun(const std::string &song) const
    {
        const std::scoped_lock lock(mutex_);
        return std::ranges::count(began_, song);
    }
    std::vector<std::string> ended() const
    {
        const std::scoped_lock lock(mutex_);
        return ended_;
    }

  private:
    mutable std::mutex mutex_;
    std::optional<std::set<std::string>> allowed_;
    std::vector<std::string> began_, ended_;
    int length_ = 0, steps_ = 0;
};

struct Sala
{
    const fs::path folder = fs::temp_directory_path() / ("deejai-ready-" + generateId());
    std::map<std::string, media::AudioAnalysis> tunes;
    Work analyzing, stretching;
    Clock clock;
    CommandBus bus;
    std::unique_ptr<JobManager> jobs;
    std::unique_ptr<media::ProjectAnalyses> analyses;
    std::unique_ptr<media::ProjectStretches> stretches;
    std::unique_ptr<room::Room> room;
    std::vector<std::function<void()>> calculations;
    // Each file that was asked for, by song and speed, and the ones that the mix had before the last move.
    mutable std::mutex filesMutex;
    std::vector<std::string> asked;
    std::set<std::string> heard;

    explicit Sala(bool automaticOrder = false)
    {
        fs::create_directories(folder);
        JobManager::Options options;
        options.prepare = [this](const JobRequest &request, const CommandBus &) { return prepare(request); };
        options.onChange = [this](const JobStatus &status) {
            if (analyses)
                analyses->jobChanged(status);
            if (stretches)
                stretches->jobChanged(status);
            if (room)
                room->jobChanged(status);
        };
        jobs = std::make_unique<JobManager>(bus, std::move(options));
        analyses = std::make_unique<media::ProjectAnalyses>(*jobs, bus, folder, folder / "none.onnx",
                                                            [this](const media::AnalyzeOptions &asked) {
                                                                const auto name = asked.wavPath.stem().string();
                                                                media::AnalyzeResult result;
                                                                result.status = media::AnalyzeStatus::Cancelled;
                                                                if (analyzing.run(name, asked.control.isCancelled))
                                                                {
                                                                    result.status = media::AnalyzeStatus::Ok;
                                                                    result.analysis = tunes.at(name);
                                                                }
                                                                return result;
                                                            });
        media::ProjectStretches::Options preparing;
        preparing.projectDirectory = folder;
        preparing.stretch = [this](const media::StretchCacheOptions &request) {
            const auto name = request.sourcePath.stem().string();
            media::StretchCacheResult result;
            result.status = media::StretchStatus::Cancelled;
            if (stretching.run(name, request.isCancelled))
            {
                const auto file = fileOf(name, request.speedRatio);
                {
                    const std::scoped_lock lock(filesMutex);
                    asked.push_back(file);
                }
                const auto path = folder / (file + ".wav");
                std::ofstream(path) << "ready";
                result.status = media::StretchStatus::Ok;
                result.file = std::make_shared<const media::CachedStretch>(media::CachedStretch{path, 1});
            }
            return result;
        };
        stretches = std::make_unique<media::ProjectStretches>(*jobs, bus, std::move(preparing));
        room::Ordering ordering;
        if (automaticOrder)
            ordering.inBackground = [this](std::function<void()> work) { calculations.push_back(std::move(work)); };
        room = std::make_unique<room::Room>(
            bus, *jobs, clock, *analyses, [] {}, std::function<void()>{},
            room::Rhythm{[this](const Id &media) { return analyses->find(media); },
                         [this](const Id &media, double speed) { return stretches->find(media, speed) != nullptr; }},
            std::move(ordering));
    }
    ~Sala()
    {
        room.reset();
        stretches.reset();
        analyses.reset();
        jobs.reset();
        std::error_code ignored;
        fs::remove_all(folder, ignored);
    }

    // The reading of the files is not what is tested: it ends at once.
    JobManager::Preparation prepare(const JobRequest &request)
    {
        if (const auto *analyze = std::get_if<AnalyzeJob>(&request))
            return analyses->prepare(*analyze);
        if (const auto *stretch = std::get_if<StretchJob>(&request))
            return stretches->prepare(*stretch);
        const auto name = fs::path(std::get<ImportJob>(request).path).stem().string();
        JobDefinition job;
        job.kind = JobKind::ImportMedia;
        job.editsProject = true;
        job.run = [name, length = tunes.at(name).durationSamples](JobContext &) -> JobOutcome {
            const auto media = generateId();
            return JobSuccess{
                ImportResult{media}, "Import", {ImportMediaCommand{media, "media/" + name + ".wav", {}, length, name}}};
        };
        return job;
    }

    void add(const std::vector<std::pair<std::string, double>> &songs)
    {
        std::vector<std::string> paths;
        for (const auto &[name, bpm] : songs)
        {
            tunes[name] = mix::test::music(name, bpm);
            paths.push_back((folder / (name + ".wav")).string());
        }
        room->add(paths);
    }
    // What the app does all the time.
    void turn()
    {
        jobs->pump();
        analyses->update(clock.now.sample);
        stretches->update(clock.now.sample);
        for (const auto &work : std::exchange(calculations, {}))
            work();
        room->update();
    }
    void turns(int count)
    {
        for (int i = 0; i < count; ++i)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            turn();
        }
    }
    // Two updates, which is what it takes to stop a job, with one step of the work in each.
    void stepTwice(Work &work)
    {
        for (int i = 0; i < 2; ++i)
        {
            work.step();
            turns(1);
        }
    }
    void waitFor(const std::string &what, const std::function<bool()> &condition)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (!condition())
        {
            INFO("Queue: " << order());
            if (std::chrono::steady_clock::now() >= deadline)
                FAIL("Never happened: " << what);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            turn();
        }
    }
    void waitIdle()
    {
        // Several turns in a row without any job, because each result may ask for more work.
        int quiet = 0;
        waitFor("nothing is left to do", [&] {
            quiet = std::ranges::all_of(jobs->list(), &JobStatus::finished) && calculations.empty() ? quiet + 1 : 0;
            return quiet > 50;
        });
    }
    void waitRead(std::size_t songs)
    {
        waitFor("all the files were read", [&] {
            const auto project = bus.snapshot();
            return project.queue.size() == songs &&
                   std::ranges::all_of(project.queue, [](const QueueEntry &entry) { return entry.clipId.has_value(); });
        });
    }
    Id mediaOf(const std::string &name) const
    {
        const auto project = bus.snapshot();
        const auto media = std::ranges::find(project.media, "media/" + name + ".wav", &MediaItem::path);
        REQUIRE(media != project.media.end());
        return media->id;
    }
    static std::string fileOf(const std::string &song, double speed)
    {
        return song + "-" + std::to_string(speed);
    }
    std::vector<std::string> files() const
    {
        const std::scoped_lock lock(filesMutex);
        return asked;
    }
    bool wasHeard(const std::string &file) const
    {
        return heard.contains(file);
    }
    std::string order() const
    {
        std::string line;
        for (const auto &entry : bus.snapshot().queue)
            line += (line.empty() ? "" : " ") + fs::path(entry.fileName).stem().string();
        return line;
    }
    void moveToNext(const std::string &name)
    {
        const auto queue = room->state().queue;
        const auto song =
            std::ranges::find(queue, name, [](const room::QueuedSong &queued) { return queued.song.name; });
        REQUIRE(song != queue.end());
        heard.clear();
        for (const auto &track : bus.snapshot().tracks)
            for (const auto &clip : track.clips)
                heard.insert(fileOf(track.name, clip.speed));
        const auto error = room->move(song->song.id, std::nullopt);
        INFO((error ? error->message : ""));
        REQUIRE_FALSE(error);
    }
    // The change into the next song is the one that the app will play, on the beat, and every file that it needs is
    // here.
    bool isNextReady(const std::string &name) const
    {
        const auto state = room->state();
        if (state.queue.empty() || state.queue.front().song.name != name || !state.queue.front().transition)
            return false;
        const auto project = bus.snapshot();
        const auto entry = std::ranges::find(project.queue, state.queue.front().song.id, &QueueEntry::id);
        for (const auto &track : project.tracks)
            for (const auto &clip : track.clips)
                if (clip.id == entry->clipId)
                    return clip.speed != 1 && stretches->find(clip.mediaId, clip.speed) != nullptr;
        return false;
    }
};

// All of them fit in the group of the first one, and none has its speed.
const std::vector<std::pair<std::string, double>> kSongs{{"a", 120}, {"b", 121}, {"c", 122}, {"d", 123},
                                                         {"e", 124}, {"f", 119}, {"g", 118}, {"h", 117}};
} // namespace

TEST_CASE("The next change waits for no analysis of a song that plays later, whatever is already running",
          "[readyAnalysis]")
{
    Sala sala;
    sala.analyzing.allowOnly({"a"});
    sala.add(kSongs);
    sala.waitRead(kSongs.size());
    REQUIRE_FALSE(sala.room->play());
    sala.waitFor("the analysis of b runs", [&] { return sala.analyzing.hasBegun("b"); });

    // Each time, the analysis of the one that was next goes on and never ends.
    std::set<std::string> allowed{"a"};
    for (const std::string next : {"h", "g", "f", "e"})
    {
        INFO("Next: " << next);
        sala.moveToNext(next);
        if (next != "e")
        {
            sala.waitFor("its analysis runs", [&] { return sala.analyzing.hasBegun(next); });
            continue;
        }
        allowed.insert(next);
        sala.analyzing.allowOnly(allowed);
        sala.waitFor("the next song is ready", [&] { return sala.isNextReady(next); });
    }
    CHECK(sala.analyzing.ended() == std::vector<std::string>{"a", "e"});
}

TEST_CASE("The next change waits for no file of a song that plays later, whatever is already running", "[readyFile]")
{
    // Two groups too far apart in speed: what happens in the first one changes nothing in the files of the other.
    Sala sala;
    std::set<std::string> allowed{"b", "c"};
    sala.stretching.allowOnly(allowed);
    sala.add({{"a", 120}, {"b", 121}, {"c", 122}, {"x", 160}, {"y", 161}, {"z", 162}, {"e", 124}, {"f", 119}});
    sala.waitRead(8);
    REQUIRE_FALSE(sala.room->play());
    sala.waitFor("every song was analyzed", [&] { return sala.analyzing.ended().size() == 8; });
    sala.waitFor("the file of y is being made", [&] { return sala.stretching.hasBegun("y"); });

    // The one of f joins the one of y, and neither ends.
    sala.moveToNext("f");
    sala.waitFor("the file of f is being made", [&] { return sala.stretching.hasBegun("f"); });
    sala.moveToNext("e");
    allowed.insert("e");
    sala.stretching.allowOnly(allowed);
    sala.waitFor("the next song is ready", [&] { return sala.isNextReady("e"); });
    const auto made = sala.stretching.ended();
    CHECK(std::ranges::find(made, "y") == made.end());
}

TEST_CASE("The songs are analyzed in the order they play, not in the order they came", "[readyOrder]")
{
    Sala sala;
    sala.analyzing.allowOnly({"a"});
    sala.add(kSongs);
    sala.waitRead(kSongs.size());
    REQUIRE_FALSE(sala.room->play());
    sala.waitFor("the analysis of b runs", [&] { return sala.analyzing.hasBegun("b"); });
    sala.moveToNext("e");
    sala.moveToNext("h");
    REQUIRE(sala.order() == "a h e b c d f g");
    sala.waitFor("the analysis of the next song runs", [&] { return sala.analyzing.hasBegun("h"); });

    // One more at a time, each one only when the one before it ended.
    std::set<std::string> allowed{"a"};
    std::vector<std::string> expected{"a"};
    for (const std::string next : {"h", "e", "b", "c", "d", "f", "g"})
    {
        INFO("Next: " << next);
        allowed.insert(next);
        expected.push_back(next);
        sala.analyzing.allowOnly(allowed);
        sala.waitFor("it was analyzed", [&] { return sala.analyzing.ended().size() == expected.size(); });
        CHECK(sala.analyzing.ended() == expected);
    }
}

TEST_CASE("Changing the queue makes no file again that is still heard at the same speed", "[readyOnce]")
{
    // Long enough for the app to put the changes together again in several updates, which is when a speed may leave the
    // project for a moment and come back.
    const std::vector<double> speeds{120, 123, 118, 126, 98, 101, 121, 124, 103, 128, 117, 96, 122, 140, 125, 119};
    std::vector<std::pair<std::string, double>> songs;
    for (const auto bpm : speeds)
        songs.emplace_back("s" + std::to_string(songs.size() + 1), bpm);
    Sala sala(true);
    sala.add(songs);
    sala.waitRead(songs.size());
    REQUIRE_FALSE(sala.room->play());
    sala.waitIdle();

    for (int i = 0; i < 4; ++i)
    {
        const auto before = sala.files();
        const auto last = sala.room->state().queue.back().song.name;
        INFO("Queue: " << sala.order() << ", and " << last << " goes to the front");
        sala.moveToNext(last);
        sala.waitIdle();
        // The cache on the disk has the same limit as in the app, and may already have deleted what is asked again.
        std::string again;
        const auto after = sala.files();
        for (auto file = after.begin() + std::ptrdiff_t(before.size()); file != after.end(); ++file)
            if (std::ranges::find(before, *file) != before.end() && sala.wasHeard(*file))
                again += *file + " ";
        CHECK(again == "");
    }
}

TEST_CASE("Moving songs around throws away no analysis that the next change still needs", "[readyKeeps]")
{
    Sala sala;
    sala.analyzing.allowOnly({"a"});
    sala.add(kSongs);
    sala.waitRead(kSongs.size());
    REQUIRE_FALSE(sala.room->play());
    sala.waitFor("the analysis of b runs", [&] { return sala.analyzing.hasBegun("b"); });

    for (int i = 0; i < 10; ++i)
    {
        // Another song is next for only a moment, and then the ones after b change places for longer.
        for (const std::string next : {"h", "g", "f"})
        {
            sala.moveToNext(next);
            sala.turn();
        }
        sala.moveToNext(i % 2 == 0 ? "c" : "d");
        sala.moveToNext("b");
        sala.turns(10);
    }
    // Nothing else began, and b goes on from where it was.
    for (const auto &[name, bpm] : kSongs)
    {
        INFO(name);
        CHECK(sala.analyzing.timesBegun(name) == (name == "a" || name == "b" ? 1 : 0));
    }
    // One change that stays stops b once, and b runs again when its turn comes.
    sala.moveToNext("h");
    sala.waitFor("the analysis of h runs", [&] { return sala.analyzing.hasBegun("h"); });
    sala.turns(20);
    CHECK(sala.analyzing.timesBegun("h") == 1);
    sala.analyzing.allowAll();
    sala.waitFor("every song was analyzed", [&] { return sala.analyzing.ended().size() == kSongs.size(); });
    for (const auto &[name, bpm] : kSongs)
    {
        INFO(name);
        CHECK(sala.analyzing.timesBegun(name) == (name == "b" ? 2 : 1));
    }
}

TEST_CASE("Changing the next song without end holds back no analysis without end", "[readyMovingAnalysis]")
{
    Sala sala;
    sala.analyzing.allowOnly({"a"});
    const std::vector<std::pair<std::string, double>> songs(kSongs.begin(), kSongs.begin() + 5);
    sala.add(songs);
    sala.waitRead(songs.size());
    REQUIRE_FALSE(sala.room->play());
    sala.waitFor("the analysis of b runs", [&] { return sala.analyzing.hasBegun("b"); });

    // Each one is next for long enough to stop the other, and for much less than an analysis takes.
    sala.analyzing.takeSteps(8);
    for (int i = 0; i < 200 && sala.analyzing.ended().size() < songs.size(); ++i)
    {
        sala.moveToNext(i % 2 == 0 ? "c" : "b");
        sala.stepTwice(sala.analyzing);
    }
    // The queue never stopped changing.
    CHECK(sala.analyzing.ended().size() == songs.size());
    for (const auto &[name, bpm] : songs)
    {
        INFO(name);
        CHECK(sala.analyzing.timesBegun(name) <= 2);
    }
}

TEST_CASE("Changing the next song without end holds back no file without end", "[readyMovingFile]")
{
    // Without the Sala, because there a song that changes places changes its speed too, and that is another file.
    Work stretching;
    // Much more than the two steps between one change and the next.
    stretching.takeSteps(20);
    const auto folder = fs::temp_directory_path() / ("deejai-ready-" + generateId());
    fs::create_directories(folder);
    CommandBus bus;
    std::unique_ptr<media::ProjectStretches> stretches;
    JobManager::Options options;
    options.onChange = [&](const JobStatus &status) {
        if (stretches)
            stretches->jobChanged(status);
    };
    JobManager jobs(bus, std::move(options));
    media::ProjectStretches::Options preparing;
    preparing.projectDirectory = folder;
    preparing.stretch = [&](const media::StretchCacheOptions &request) {
        media::StretchCacheResult result;
        result.status = media::StretchStatus::Cancelled;
        const auto name = request.sourcePath.stem().string();
        if (stretching.run(name, request.isCancelled))
        {
            // One that is not there is made again.
            const auto path = folder / (name + ".wav");
            std::ofstream(path) << "ready";
            result.status = media::StretchStatus::Ok;
            result.file = std::make_shared<const media::CachedStretch>(media::CachedStretch{path, 1});
        }
        return result;
    };
    stretches = std::make_unique<media::ProjectStretches>(jobs, bus, std::move(preparing));

    // The first one plays at its own speed, and the others come after it, 10 s from each other.
    const auto track = generateId();
    REQUIRE(bus.execute(AddTrackCommand{track, "Songs"}).ok);
    std::vector<Id> clips;
    for (const std::string name : {"a", "b", "c", "d"})
    {
        const auto media = generateId(), clip = generateId();
        REQUIRE(bus.execute(ImportMediaCommand{media, "media/" + name + ".wav", {}, rate}).ok);
        REQUIRE(bus.execute(CreateClipCommand{clip, track, media, 20.0 * double(clips.size()), 0, rate, 0, 0,
                                              name == "a" ? 1.0 : 1.01})
                    .ok);
        clips.push_back(clip);
    }
    const auto turn = [&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        jobs.pump();
        stretches->update(0);
    };
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!stretching.hasBegun("b") || !stretching.hasBegun("c"))
    {
        REQUIRE(std::chrono::steady_clock::now() < deadline);
        turn();
    }

    for (int i = 0; i < 200 && stretching.ended().size() < 3; ++i)
    {
        // The last one is now the next.
        std::rotate(clips.begin() + 1, clips.end() - 1, clips.end());
        std::vector<Command> moves;
        for (std::size_t place = 1; place < clips.size(); ++place)
            moves.push_back(MoveClipCommand{clips[place], track, 20.0 * double(place)});
        REQUIRE(bus.executeGroup("Move", moves).ok);
        for (int step = 0; step < 2; ++step)
        {
            stretching.step();
            turn();
        }
    }
    // The queue never stopped changing.
    auto ended = stretching.ended();
    std::ranges::sort(ended);
    CHECK(ended == std::vector<std::string>{"b", "c", "d"});
    for (const std::string name : {"b", "c", "d"})
    {
        INFO(name);
        CHECK(stretching.timesBegun(name) <= 2);
    }
    stretches.reset();
    std::error_code ignored;
    fs::remove_all(folder, ignored);
}

TEST_CASE("What someone asked for comes after the next change and before the songs that play later", "[readyAsked]")
{
    Sala sala;
    sala.analyzing.allowOnly({"a"});
    sala.add(kSongs);
    sala.waitRead(kSongs.size());
    REQUIRE_FALSE(sala.room->play());
    sala.waitFor("the analysis of b runs", [&] { return sala.analyzing.hasBegun("b"); });

    // As media::prepareMashupJob() starts a mashup.
    JobDefinition mashup;
    mashup.kind = JobKind::ImportMedia;
    mashup.background = true;
    mashup.run = [&](JobContext &context) -> JobOutcome {
        sala.analyzing.run("mashup", [&] { return context.cancelRequested(); });
        return JobCancelled{};
    };
    REQUIRE(std::holds_alternative<Id>(sala.jobs->start(std::move(mashup))));
    // As media::ProjectStems looks for stems that are ready while another song is being separated.
    JobDefinition stems;
    stems.kind = JobKind::SeparateStems;
    stems.lengthy = true;
    stems.tryFirst = [&](JobContext &context) -> std::optional<JobOutcome> {
        sala.analyzing.run("stems", [&] { return context.cancelRequested(); });
        return JobCancelled{};
    };
    stems.run = [](JobContext &) -> JobOutcome { return JobCancelled{}; };
    REQUIRE(std::holds_alternative<Id>(sala.jobs->start(std::move(stems))));
    REQUIRE(std::holds_alternative<Id>(sala.jobs->start(AnalyzeJob{sala.mediaOf("g")})));

    // The next change still comes first.
    sala.moveToNext("h");
    sala.waitFor("the analysis of h runs", [&] { return sala.analyzing.hasBegun("h"); });
    sala.turns(10);
    std::set<std::string> allowed{"a"};
    std::vector<std::string> expected{"a"};
    for (const std::string next : {"h", "mashup", "stems", "g", "b", "c", "d", "e", "f"})
    {
        INFO("Next: " << next);
        allowed.insert(next);
        expected.push_back(next);
        sala.analyzing.allowOnly(allowed);
        sala.waitFor("it ended", [&] { return sala.analyzing.ended().size() == expected.size(); });
        CHECK(sala.analyzing.ended() == expected);
        sala.turns(3);
    }
}

TEST_CASE("An analysis that someone asked for is never stopped by another song", "[readyManual]")
{
    Sala sala;
    sala.analyzing.allowOnly({"a"});
    sala.add(kSongs);
    sala.waitRead(kSongs.size());
    REQUIRE_FALSE(sala.room->play());
    sala.waitFor("the analysis of b runs", [&] { return sala.analyzing.hasBegun("b"); });
    REQUIRE(std::holds_alternative<Id>(sala.jobs->start(AnalyzeJob{sala.mediaOf("g")})));
    sala.analyzing.allowOnly({"a", "b"});
    sala.waitFor("the analysis of g runs", [&] { return sala.analyzing.hasBegun("g"); });

    sala.moveToNext("h");
    sala.turns(20);
    CHECK_FALSE(sala.analyzing.hasBegun("h"));
    CHECK(sala.analyzing.timesBegun("g") == 1);
    sala.analyzing.allowOnly({"a", "b", "g"});
    sala.waitFor("the analysis of h runs", [&] { return sala.analyzing.hasBegun("h"); });
    CHECK(sala.analyzing.ended() == std::vector<std::string>{"a", "b", "g"});
}
