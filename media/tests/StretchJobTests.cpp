// Acceptance tests for F1-17, part 2: the songs that play at another speed are prepared in the background. The stretch
// and its cache are the real ones. Only the engine is played by the test, which asks for the files as it does.
#include "CommandBridge.h"
#include "Json.h"
#include "PlatformFile.h"
#include "ProjectStretches.h"
#include "StretchCacheInternal.h"
#include "TestFixtures.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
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
using namespace deejai::media::test;
using namespace deejai::wire;
namespace fs = std::filesystem;

constexpr int rate = 48000;
// A song and a speed, as the project keeps them.
using Song = std::pair<Id, double>;
using Songs = std::set<Song>;

struct Placed
{
    Id clip, track;
    Song song;
};

std::string readFile(const fs::path &path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

// Name, content and time of every file, half-written ones included. Compare with double parentheses: trying to print
// audio as text stops the Debug build on Windows with a dialog.
using Files = std::map<fs::path, std::pair<std::string, fs::file_time_type>>;
Files filesIn(const fs::path &directory)
{
    Files files;
    if (fs::exists(directory))
        for (const auto &entry : fs::directory_iterator(directory))
            files[entry.path().filename()] = {readFile(entry.path()), entry.last_write_time()};
    return files;
}

std::uint64_t bytesIn(const Files &files)
{
    std::uint64_t total = 0;
    for (const auto &[name, file] : files)
        total += file.first.size();
    return total;
}

bool halfWritten(const fs::path &directory)
{
    std::error_code error;
    for (const auto &entry : fs::directory_iterator(directory, error))
        if (entry.path().extension() == ".tmp")
            return true;
    return false;
}

bool finished(const Json &job)
{
    return job["state"].str() != "queued" && job["state"].str() != "running";
}

Song subjectOf(const Json &job)
{
    REQUIRE(job.has("subject"));
    return {job["subject"]["mediaId"].str(), job["subject"]["speed"].number()};
}

// One open project, as the app will assemble it.
class Session
{
  public:
    explicit Session(fs::path projectFolder, std::uint64_t cacheLimit = media::kStretchCacheLimit,
                     const ProjectSnapshot *saved = {}, std::size_t preparedAtOnce = 2)
        : limit(cacheLimit), folder(std::move(projectFolder))
    {
        bus = saved ? CommandBus::fromSnapshot(*saved).bus : std::make_unique<CommandBus>();
        REQUIRE(bus);
        JobManager::Options options;
        options.urgentWorkers = preparedAtOnce;
        options.prepare = [this](const JobRequest &request, const CommandBus &) {
            return stretches->prepare(std::get<StretchJob>(request));
        };
        options.onChange = [this](const JobStatus &status) {
            follow(parse(encodeJob(status)));
            if (stretches)
                stretches->jobChanged(status);
        };
        jobs = std::make_unique<JobManager>(*bus, std::move(options));
        services.jobs = jobs.get();
        openStretches();
    }
    ~Session()
    {
        closeStretches();
    }

    // Opens an empty project in another folder while the jobs of this one may still be running.
    void replaceProject(fs::path projectFolder)
    {
        closeStretches();
        auto next = std::make_unique<CommandBus>();
        jobs->projectReplaced(*next);
        bus = std::move(next);
        folder = std::move(projectFolder);
        files = folder;
        openStretches();
    }

    Json call(const Object &request)
    {
        std::optional<std::string> reply;
        handleRequest(*bus, encode(request), services, [&](std::string text) { reply = std::move(text); });
        REQUIRE(reply);
        return parse(*reply);
    }
    Json ok(const Object &request)
    {
        auto result = call(request);
        INFO(encode(request) << " -> " << encode(result));
        REQUIRE(result["ok"].boolean());
        return result;
    }
    void execute(const Object &command)
    {
        ok({{"op", "execute"}, {"command", command}});
    }
    static Object stretchRequest(const Song &song)
    {
        return {{"op", "startJob"},
                {"job", Object{{"kind", "stretch_media"}, {"mediaId", song.first}, {"speed", song.second}}}};
    }

    fs::path wav(const Id &media) const
    {
        return folder / "media" / (media + ".wav");
    }
    fs::path cache() const
    {
        return folder / "cache" / "velocidade";
    }

    void writeSong(const Id &media, double hz) const
    {
        fs::create_directories(folder / "media");
        writePcmWavFile(wav(media), rate, 2, generateSine(rate, 2, rate, hz), true);
    }
    // One second of stereo, so that every song has the same size.
    Id addSong(double hz)
    {
        const auto media = generateId();
        writeSong(media, hz);
        execute({{"kind", "import_media"},
                 {"id", media},
                 {"path", "media/" + media + ".wav"},
                 {"hash", "sha256:" + media},
                 {"durationSamples", rate}});
        return media;
    }
    // The whole song, on a track of its own, as a single step to undo.
    Placed place(const Id &media, double seconds, double speed)
    {
        Placed placed{generateId(), generateId(), {}};
        Object clip{{"kind", "create_clip"},    {"id", placed.clip},
                    {"trackId", placed.track},  {"mediaId", media},
                    {"startBeat", seconds * 2}, {"sourceOffsetSamples", 0},
                    {"lengthSamples", rate},    {"fadeInBeats", 0},
                    {"fadeOutBeats", 0},        {"stretch", Object{{"speed", speed}}}};
        ok({{"op", "executeGroup"},
            {"label", "Place"},
            {"commands",
             Array{Object{{"kind", "add_track"}, {"id", placed.track}, {"name", "Song"}}, std::move(clip)}}});
        placed.song = songOf(placed.clip);
        return placed;
    }
    Song setSpeed(const Id &clip, double speed)
    {
        execute({{"kind", "set_clip_speed"}, {"clipId", clip}, {"speed", speed}});
        return songOf(clip);
    }

    // What the app does a few times per second.
    void look(int times = 1)
    {
        for (; times > 0; --times)
        {
            changes = 0;
            stretches->update(position);
            jobs->pump();
        }
    }
    void waitUntil(const std::string &what, const std::function<bool()> &condition, bool looking = true)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (!condition())
        {
            if (std::chrono::steady_clock::now() >= deadline)
                FAIL("Never happened: " << what << ". Preparations: " << encode(Array(preparations)));
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            looking ? look() : jobs->pump();
        }
    }
    void waitHalfWritten()
    {
        waitUntil("a preparation is halfway", [this] { return halfWritten(cache()); });
    }
    // Until the engine has exactly these songs and nothing is left to do.
    void waitReady(const Songs &songs)
    {
        waitUntil("the engine has the files of " + std::to_string(songs.size()) + " songs and no other",
                  [&] { return ready() == songs && std::ranges::all_of(preparations, finished); });
    }
    // The songs that the engine can play now.
    Songs ready() const
    {
        Songs songs;
        for (const auto &[song, file] : engine)
            if (fs::exists(file->path))
                songs.insert(song);
        return songs;
    }
    std::string audio(const Song &song) const
    {
        return readFile(engine.at(song)->path);
    }
    // What the file of a song must have, made without the cache.
    std::string expected(const Song &song) const
    {
        const auto output = folder / "expected.wav";
        fs::remove(output);
        media::StretchOptions options;
        options.sourcePath = wav(song.first);
        options.outputPath = output;
        options.speedRatio = song.second;
        REQUIRE(media::stretchWav(options).ok());
        return readFile(output);
    }

    // Keeps a thread of the background jobs busy until the answer becomes true.
    std::shared_ptr<std::atomic_bool> occupy(bool urgent)
    {
        auto free = std::make_shared<std::atomic_bool>(false);
        auto running = std::make_shared<std::atomic_bool>(false);
        JobDefinition job;
        job.background = job.automatic = true;
        job.urgent = urgent;
        job.run = [free, running](JobContext &context) -> JobOutcome {
            *running = true;
            while (!*free && !context.cancelRequested())
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return JobSuccess{SelfTestResult{1}, {}, {}};
        };
        jobs->start(std::move(job));
        // Without looking at the project, or a slow start of this job would let the preparations go ahead of it.
        const auto *what = urgent ? "an urgent job runs during an analysis" : "a background job runs";
        const auto started = [&] { return running->load(); };
        waitUntil(what, started, false);
        return free;
    }

    // While true, a preparation stops in the middle of its file, unless it is cancelled.
    std::atomic_bool pauseHalfway = false;
    // While true, there is no space for a whole song.
    std::atomic_bool diskFull = false;
    // The song that another program changes in the middle of its preparation. Set it before the song is placed.
    Id changedHalfway;

    const std::uint64_t limit;
    fs::path folder;
    ProjectFolder files{folder};
    std::unique_ptr<CommandBus> bus;
    std::unique_ptr<JobManager> jobs;
    // The latest news of each preparation, in the order they were asked for.
    std::vector<Json> preparations;
    // In the order they began to run.
    std::vector<Song> order;
    std::int64_t position = 0;
    // How many times the engine was told of new files since the app last looked.
    int changes = 0;
    std::map<Song, std::shared_ptr<const media::CachedStretch>> engine;

  private:
    void openStretches()
    {
        media::ProjectStretches::Options options;
        options.projectDirectory = files;
        options.maxCacheBytes = limit;
        options.onChange = [this] {
            // Each file that the engine opens holds the message thread for tens of milliseconds.
            CHECK(++changes == 1);
            apply();
        };
        options.stretch = [this](const media::StretchCacheOptions &request) { return stretch(request); };
        stretches = std::make_unique<media::ProjectStretches>(*jobs, *bus, std::move(options));
        observer = bus->addObserver([this](const ChangeEvent &) { apply(); });
    }
    void closeStretches()
    {
        bus->removeObserver(observer);
        engine.clear();
        stretches.reset();
    }

    // As PlaybackEngine::apply(): asks for every song and speed again, and keeps what it gets while it is in use.
    void apply()
    {
        std::map<Song, std::shared_ptr<const media::CachedStretch>> next;
        for (const auto &track : bus->snapshot().tracks)
            for (const auto &clip : track.clips)
                if (clip.speed != 1.0)
                    if (auto file = stretches->find(clip.mediaId, clip.speed))
                        next[{clip.mediaId, clip.speed}] = std::move(file);
        engine = std::move(next);
    }

    Song songOf(const Id &clipId) const
    {
        for (const auto &track : bus->snapshot().tracks)
            for (const auto &clip : track.clips)
                if (clip.id == clipId)
                    return {clip.mediaId, clip.speed};
        FAIL("Unknown clip");
        return {};
    }

    void follow(const Json &job)
    {
        if (job["kind"].str() != "stretch_media")
            return;
        INFO(encode(job));
        CHECK_NOTHROW(validate(job, definitions()["Job"]));
        const auto known =
            std::ranges::find_if(preparations, [&](const Json &other) { return other["id"].str() == job["id"].str(); });
        if (job["state"].str() == "running" && known != preparations.end() && (*known)["state"].str() == "queued")
            order.push_back(subjectOf(job));
        if (known == preparations.end())
            preparations.push_back(job);
        else
            *known = job;
    }

    // On the thread of the job.
    media::StretchCacheResult stretch(const media::StretchCacheOptions &request)
    {
        auto watched = request;
        bool change = request.sourcePath.stem() == fs::path(changedHalfway);
        watched.isCancelled = [&] {
            if (change && halfWritten(request.cacheDirectory))
            {
                std::fstream song(request.sourcePath, std::ios::binary | std::ios::in | std::ios::out);
                song.seekp(-4, std::ios::end) << "last";
                change = false;
            }
            while (pauseHalfway && halfWritten(request.cacheDirectory) && !request.isCancelled())
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return request.isCancelled();
        };
        media::detail::StretchCacheHooks hooks;
        if (diskFull)
            hooks.failWriteAfterBytes = 4096;
        return media::detail::prepareStretchedWavWithHooks(watched, hooks);
    }

    BridgeServices services;
    ObserverToken observer = 0;
    std::unique_ptr<media::ProjectStretches> stretches;
};
} // namespace

TEST_CASE("Songs at another speed are prepared by themselves in the order they play, without waiting for the analyses",
          "[stretchJobs]")
{
    const ScopedTempDir temp("stretch_jobs");
    // One at a time, so that they end in the order in which they began.
    Session session(temp.path() / "project", media::kStretchCacheLimit, nullptr, 1);
    const auto a = session.addSong(300), b = session.addSong(400), c = session.addSong(500), d = session.addSong(600);
    const auto late = session.place(a, 20, 1.25).song, first = session.place(b, 2, 0.9).song,
               middle = session.place(c, 8, 1.1).song;
    session.place(c, 30, 1.1);                        // One file is enough for both clips.
    const auto last = session.place(c, 40, 0.8).song; // The same song at another speed is another file.
    session.place(d, 5, 1);                           // The original plays.

    // 30 songs were just imported, and the analysis of the first one does not end.
    const auto analysis = session.occupy(false);
    for (int i = 0; i < 30; ++i)
    {
        JobDefinition job;
        job.background = job.automatic = true;
        job.run = [](JobContext &) -> JobOutcome { return JobSuccess{SelfTestResult{1}, {}, {}}; };
        session.jobs->start(std::move(job));
    }
    const auto turn = session.occupy(true);
    session.look(2);
    // The screen sees each one before its turn.
    REQUIRE(session.preparations.size() == 4);
    for (const auto &job : session.preparations)
        CHECK(job["state"].str() == "queued");
    // Someone chooses another song to be the next one. It goes ahead of those that were waiting.
    const auto chosen = session.place(d, 3, 1.05).song;
    const auto revision = session.bus->revision();
    session.look(2);

    *turn = true;
    session.waitReady({first, chosen, middle, late, last});
    CHECK(session.order == std::vector{first, chosen, middle, late, last});
    for (const auto &song : session.order)
        CHECK((session.audio(song) == session.expected(song)));
    REQUIRE(session.preparations.size() == 5);
    for (const auto &job : session.preparations)
    {
        INFO(encode(job));
        CHECK(job["state"].str() == "done");
        CHECK(job["progress"].number() == 1);
        CHECK(Song{job["result"]["mediaId"].str(), job["result"]["speed"].number()} == subjectOf(job));
    }
    // Preparing is not an edit, and the analyses are still waiting.
    CHECK(session.bus->revision() == revision);
    CHECK_FALSE(session.jobs->list().front().finished());
}

TEST_CASE("Dragging a speed prepares only the one that stays, and what nobody wants any more stops and leaves nothing",
          "[stretchJobs]")
{
    const ScopedTempDir temp("stretch_jobs_drag");
    Session session(temp.path() / "project");
    const auto clip = session.place(session.addSong(300), 0, 1).clip;
    session.pauseHalfway = true;
    Song dragged;
    // Slower than the app looks at the project, which is the worst case.
    for (int i = 1; i <= 20; ++i)
    {
        dragged = session.setSpeed(clip, 1 + i * 0.01);
        session.look();
    }
    CHECK(session.preparations.empty());
    session.waitHalfWritten();
    REQUIRE(session.preparations.size() == 1);
    CHECK(subjectOf(session.preparations[0]) == dragged);
    CHECK(session.preparations[0]["state"].str() == "running");

    // Another speed before the first one is ready.
    const auto second = session.setSpeed(clip, 0.9);
    session.look(2);
    session.pauseHalfway = false;
    session.waitReady({second});
    REQUIRE(session.preparations.size() == 2);
    CHECK(session.preparations[0]["state"].str() == "cancelled");
    CHECK(session.preparations[1]["state"].str() == "done");
    const auto files = filesIn(session.cache());
    CHECK(files.size() == 1);

    // Undoing brings back a song that is still in the cache, and nothing is written again.
    const auto third = session.setSpeed(clip, 0.95);
    session.waitReady({third});
    const auto both = filesIn(session.cache());
    CHECK(both.size() == 2);
    session.ok({{"op", "undo"}});
    session.waitReady({second});
    CHECK((filesIn(session.cache()) == both));

    // A song that leaves the project halfway leaves nothing behind.
    session.pauseHalfway = true;
    session.place(session.addSong(400), 5, 1.1);
    session.waitHalfWritten();
    session.ok({{"op", "undo"}});
    session.waitReady({second});
    CHECK(session.preparations.back()["state"].str() == "cancelled");
    CHECK((filesIn(session.cache()) == both));
}

TEST_CASE("A song that was heard lets go of its file, and jumping back to it works by itself", "[stretchJobs]")
{
    const ScopedTempDir temp("stretch_jobs_limit");
    constexpr double speed = 1.25; // 0.8 s long.
    constexpr std::uint64_t songBytes = 80 + 38400 * 2 * sizeof(float);
    // Three songs fit. A limit where not even one does changes nothing: the one that plays and the next two are held
    // anyway, and the folder has only them.
    for (const auto limit : {3 * songBytes, songBytes / 2})
    {
        CAPTURE(limit);
        Session session(temp.path() / std::to_string(limit), limit);
        std::vector<Song> songs;
        for (int i = 0; i < 6; ++i)
            songs.push_back(session.place(session.addSong(300 + 50 * i), i, speed).song);
        std::string firstAudio;
        for (std::size_t i = 0; i < songs.size(); ++i)
        {
            CAPTURE(i);
            session.position = static_cast<std::int64_t>((static_cast<double>(i) + 0.4) * rate);
            session.waitReady({songs.begin() + static_cast<std::ptrdiff_t>(i),
                               songs.begin() + static_cast<std::ptrdiff_t>(std::min(i + 3, songs.size()))});
            CHECK(bytesIn(filesIn(session.cache())) <= 3 * songBytes);
            if (i == 0)
                firstAudio = session.audio(songs[0]);
        }
        // Each one was prepared once, when its turn was near.
        CHECK(session.order == songs);

        session.position = 0;
        session.waitReady({songs[0], songs[1], songs[2]});
        CHECK((session.audio(songs[0]) == firstAudio));
        CHECK(bytesIn(filesIn(session.cache())) <= 3 * songBytes);
    }
}

TEST_CASE("Two songs that sound together are both held, each one until its last sample", "[stretchJobs]")
{
    const ScopedTempDir temp("stretch_jobs_overlap");
    // No song fits in this limit.
    Session session(temp.path() / "project", 1);
    std::vector<Song> songs;
    // Each one is 0.8 s long, so the second starts in the middle of the first.
    for (const double seconds : {0.0, 0.5, 2.0, 3.0, 4.0})
        songs.push_back(session.place(session.addSong(300 + 50 * seconds), seconds, 1.25).song);
    const auto between = [&](std::ptrdiff_t from, std::ptrdiff_t to) {
        return Songs(songs.begin() + from, songs.begin() + to);
    };
    session.position = 24000;
    session.waitReady(between(0, 4));
    session.position = 38399;
    session.look(2);
    CHECK(session.ready() == between(0, 4));
    session.position = 38400;
    session.look();
    CHECK(session.ready() == between(1, 4));
    session.position = 62400;
    session.waitReady(between(2, 4));
}

TEST_CASE("A preparation that is halfway goes on when other songs take the place of its own", "[stretchJobs]")
{
    const ScopedTempDir temp("stretch_jobs_change");
    constexpr std::uint64_t songBytes = 80 + 38400 * 2 * sizeof(float);
    Session session(temp.path() / "project", 3 * songBytes);
    session.position = 1;
    session.pauseHalfway = true;
    session.place(session.addSong(300), 10, 1.25);
    session.waitHalfWritten();
    Songs next;
    for (int i = 1; i <= 3; ++i)
        next.insert(session.place(session.addSong(300 + 50 * i), i, 1.25).song);
    session.look(5);
    REQUIRE(session.preparations.size() == 4);
    CHECK(session.preparations[0]["state"].str() == "running");
    CHECK(session.preparations[0]["cancellable"].boolean());
    session.pauseHalfway = false;
    session.waitReady(next);
    CHECK(session.preparations[0]["state"].str() == "done");
    CHECK(bytesIn(filesIn(session.cache())) <= 3 * songBytes);
}

TEST_CASE("A project whose cache was deleted makes everything again, the same as before", "[stretchJobs]")
{
    const ScopedTempDir temp("stretch_jobs_deleted");
    const auto folder = temp.path() / "project";
    Songs songs;
    std::map<Song, std::string> audio;
    ProjectSnapshot saved;
    fs::path cache;
    Files files;
    const auto check = [&](Session &session) {
        session.waitReady(songs);
        for (const auto &song : songs)
            CHECK((session.audio(song) == audio.at(song)));
    };
    {
        Session session(folder);
        for (int i = 0; i < 3; ++i)
            songs.insert(session.place(session.addSong(300 + 50 * i), i, 0.9 + 0.1 * i + 0.01).song);
        session.waitReady(songs);
        for (const auto &song : songs)
            audio[song] = session.expected(song);
        check(session);
        saved = session.bus->snapshot();
        cache = session.cache();
        files = filesIn(cache);
    }
    {
        // With the cache in place, nothing is written.
        Session session(folder, media::kStretchCacheLimit, &saved);
        session.look(2);
        session.waitUntil(
            "every preparation ends", [&] { return std::ranges::all_of(session.preparations, finished); }, false);
        // The engine hears of all of them at once, when the app looks again.
        CHECK(session.engine.empty());
        session.look();
        CHECK(session.changes == 1);
        check(session);
        CHECK((filesIn(cache) == files));
    }
    fs::remove_all(cache);
    Session session(folder, media::kStretchCacheLimit, &saved);
    check(session);

    // With the project open, and without any edit.
    fs::remove_all(cache);
    REQUIRE(session.ready().empty());
    check(session);
}

TEST_CASE("After the project moves, what was ready stays, and the next songs are prepared in the new folder",
          "[stretchJobs]")
{
    const ScopedTempDir temp("stretch_jobs_moved");
    Session session(temp.path() / "project");
    const auto first = session.place(session.addSong(300), 0, 0.9).song;
    session.waitReady({first});
    const auto before = filesIn(session.cache());
    session.files.moveTo(temp.path() / "saved");
    // This one was being read when the project moved, so its file is in the folder of before.
    const auto second = session.place(session.addSong(400), 1, 1.1).song;
    session.waitReady({first, second});
    CHECK(session.engine.at(first)->path.parent_path() == session.cache());
    CHECK(session.engine.at(second)->path.parent_path() == temp.path() / "saved" / "cache" / "velocidade");
    CHECK((filesIn(session.cache()) == before));
}

TEST_CASE("A song that cannot be prepared says why once, and the others go on", "[stretchJobs]")
{
    const ScopedTempDir temp("stretch_jobs_failure");
    Session session(temp.path() / "project");
    const auto addSong = [&](int i) { return session.addSong(300 + 50 * i); };
    const auto cut = session.place(addSong(0), 0, 1.1).song, gone = session.place(addSong(1), 1, 1.1).song;
    fs::resize_file(session.wav(cut.first), 100000);
    fs::remove(session.wav(gone.first));
    session.changedHalfway = addSong(2);
    const auto changed = session.place(session.changedHalfway, 2, 1.1).song;
    const auto good = session.place(addSong(3), 3, 1.1).song;

    session.waitReady({good});
    // Neither time nor other edits bring a failed song back to the queue.
    session.execute({{"kind", "set_volume"}, {"targetId", "master"}, {"volumeDb", -3}});
    session.look(20);
    REQUIRE(session.preparations.size() == 4);
    const auto failedWith = [&](const Json &job, const std::string &code, const std::string &path) {
        INFO(encode(job));
        REQUIRE(job["state"].str() == "failed");
        CHECK(job["error"]["code"].str() == code);
        CHECK(job["error"]["path"].str() == path);
        // The answer may reach the screen and the AI, and folders are private.
        CHECK_FALSE(job["error"]["message"].str().empty());
        CHECK(job["error"]["message"].str().find("stretch_jobs_failure") == std::string::npos);
    };
    // Cut short, missing and changed while it was read are the same for the person: the song has to be fixed.
    for (std::size_t i = 0; i < 3; ++i)
    {
        CHECK(subjectOf(session.preparations[i]) == std::vector{cut, gone, changed}[i]);
        failedWith(session.preparations[i], "MediaUnreadable", "job.mediaId");
    }

    session.diskFull = true;
    const auto unsaved = session.place(addSong(4), 4, 1.1).song;
    session.waitUntil("the preparation without disk space ends",
                      [&] { return session.preparations.size() == 5 && finished(session.preparations[4]); });
    failedWith(session.preparations[4], "MediaWriteFailed", "job");
    session.look(20);
    CHECK(session.preparations.size() == 5);
    CHECK(session.ready() == Songs{good});
    CHECK(filesIn(session.cache()).size() == 1);

    // Asking again works after the cause is gone.
    session.diskFull = false;
    session.writeSong(cut.first, 300);
    for (const auto &song : {cut, unsaved})
        session.ok(Session::stretchRequest(song));
    session.waitReady({good, cut, unsaved});

    // What someone cancels stays cancelled.
    session.pauseHalfway = true;
    session.place(addSong(5), 5, 1.1);
    session.waitHalfWritten();
    session.ok({{"op", "cancelJob"}, {"jobId", session.preparations.back()["id"].str()}});
    session.pauseHalfway = false;
    session.waitReady({good, cut, unsaved});
    session.look(20);
    CHECK(session.preparations.size() == 8);
    CHECK(session.preparations.back()["state"].str() == "cancelled");
    CHECK(filesIn(session.cache()).size() == 3);

    // Only what some clip plays can be asked for.
    for (const auto &[song, path] :
         {std::pair{Song{generateId(), 1.1}, "job.mediaId"}, std::pair{Song{good.first, 1.2}, "job.speed"}})
    {
        const auto refused = session.call(Session::stretchRequest(song));
        INFO(encode(refused));
        REQUIRE_FALSE(refused["ok"].boolean());
        CHECK(refused["error"]["code"].str() == "NotFound");
        CHECK(refused["error"]["path"].str() == path);
    }
}

TEST_CASE("Asking for a song that is already on its way answers with the same preparation", "[stretchJobs]")
{
    const ScopedTempDir temp("stretch_jobs_again");
    // One at a time, so that the second one has to wait.
    Session session(temp.path() / "project", media::kStretchCacheLimit, nullptr, 1);
    session.pauseHalfway = true;
    const std::vector songs{session.place(session.addSong(300), 0, 1.1).song,
                            session.place(session.addSong(400), 2, 1.1).song};
    session.waitHalfWritten();
    REQUIRE(session.preparations.size() == 2);
    const auto first = session.preparations[0]["id"].str(), second = session.preparations[1]["id"].str();
    const auto ask = [&](const Song &song) { return session.ok(Session::stretchRequest(song))["jobId"].str(); };
    // The first one is running and the second one waits for it.
    CHECK(ask(songs[0]) == first);
    CHECK(ask(songs[1]) == second);
    session.look(5);
    REQUIRE(session.preparations.size() == 2);
    CHECK(session.preparations[0]["state"].str() == "running");
    CHECK(session.preparations[0]["cancellable"].boolean());
    CHECK(session.preparations[1]["state"].str() == "queued");

    // One that was told to stop does not count, even before it stops.
    session.ok({{"op", "cancelJob"}, {"jobId", first}});
    CHECK(session.preparations[0]["state"].str() == "running");
    const auto again = ask(songs[0]);
    CHECK(again != first);
    CHECK(ask(songs[0]) == again);
    session.pauseHalfway = false;
    session.waitReady({songs[0], songs[1]});
    REQUIRE(session.preparations.size() == 3);
    CHECK(session.preparations[0]["state"].str() == "cancelled");
}

TEST_CASE("Replacing or closing the project stops its preparations and mixes nothing up", "[stretchJobs]")
{
    const ScopedTempDir temp("stretch_jobs_close");
    fs::path firstCache, secondCache;
    Files firstFiles, secondFiles;
    {
        Session session(temp.path() / "first");
        const auto stopHalfway = [&] {
            session.waitReady({session.place(session.addSong(300), 0, 1.1).song});
            auto files = filesIn(session.cache());
            CHECK(files.size() == 1);
            session.pauseHalfway = true;
            session.place(session.addSong(400), 2, 1.1);
            session.place(session.addSong(500), 4, 1.1);
            session.waitHalfWritten();
            return files;
        };
        firstCache = session.cache();
        firstFiles = stopHalfway();
        session.replaceProject(temp.path() / "second");
        session.pauseHalfway = false;
        // The old project does not keep the new one waiting.
        session.waitUntil("the old preparations end",
                          [&] { return std::ranges::all_of(session.preparations, finished); });
        REQUIRE(session.preparations.size() == 3);
        for (std::size_t i = 1; i < 3; ++i)
            CHECK(session.preparations[i]["state"].str() == "cancelled");
        CHECK((filesIn(firstCache) == firstFiles));
        CHECK(session.engine.empty());

        secondCache = session.cache();
        secondFiles = stopHalfway();
    }
    CHECK((filesIn(firstCache) == firstFiles));
    CHECK((filesIn(secondCache) == secondFiles));
}
