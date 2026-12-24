// Acceptance tests for F1-16, part 3B: the project's songs are analyzed in the background and read by the contract.
// Except for assembling the session, they only use requests and answers in JSON.
#include "AudioAnalysis.h"
#include "CommandBridge.h"
#include "ImportJob.h"
#include "Json.h"
#include "PlatformFile.h"
#include "ProjectAnalyses.h"
#include "TestFixtures.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::media::test;
using namespace deejai::wire;
namespace fs = std::filesystem;

constexpr int rate = 48000;

// 4/4 drums over an A minor chord. The first bar starts at 0.25 s.
std::vector<float> song(double seconds, double bpm)
{
    std::vector<DrumBeat> beats;
    addBeats(beats, 0.25, bpm, static_cast<int>((seconds - 0.35) * bpm / 60) + 1);
    auto mono = drumTrack(rate, seconds, beats);
    addPad(mono, rate);
    return mono;
}

fs::path writeSong(const fs::path &path, const std::vector<float> &mono)
{
    writePcmWavFile(path, rate, 1, mono, true);
    return path;
}

Object analyze(const Id &mediaId)
{
    return {{"kind", "analyze_media"}, {"mediaId", mediaId}};
}

Object readAnalysis(const Id &mediaId)
{
    return {{"op", "readAnalysis"}, {"mediaId", mediaId}};
}

// Whatever starts in [start, end), in samples of the imported WAV.
Object readAnalysis(const Id &mediaId, std::int64_t start, std::int64_t end)
{
    return {
        {"op", "readAnalysis"}, {"mediaId", mediaId}, {"range", Object{{"startSample", start}, {"endSample", end}}}};
}

std::ptrdiff_t cachedFiles(const fs::path &project)
{
    std::error_code ec;
    const fs::directory_iterator files(project / "cache" / "analise", ec);
    return std::distance(begin(files), end(files));
}

bool finished(const Json &job)
{
    return job["state"].str() != "queued" && job["state"].str() != "running";
}

// One open project, as the app assembles it.
class Session
{
  public:
    explicit Session(fs::path projectFolder, fs::path beatModel = beatModelPath(), const ProjectSnapshot *saved = {})
        : folder(std::move(projectFolder)), model(std::move(beatModel))
    {
        fs::create_directories(folder);
        bus = saved ? CommandBus::fromSnapshot(*saved).bus : std::make_unique<CommandBus>();
        REQUIRE(bus);
        JobManager::Options options;
        options.prepare = [this](const JobRequest &request, const CommandBus &current) {
            if (const auto *analyze = std::get_if<AnalyzeJob>(&request))
                return analyses->prepare(*analyze);
            return media::prepareImportJob(request, current, folder);
        };
        options.onChange = [this](const JobStatus &status) {
            validate(parse(encodeJob(status)), definitions()["Job"]);
            if (analyses)
                analyses->jobChanged(status);
        };
        jobs = std::make_unique<JobManager>(*bus, std::move(options));
        services.jobs = jobs.get();
        openAnalyses();
    }

    // Opens an empty project in another folder while the jobs of this one may still be running.
    void replaceProject(fs::path projectFolder)
    {
        folder = std::move(projectFolder);
        fs::create_directories(folder);
        files = folder;
        auto next = std::make_unique<CommandBus>();
        analyses.reset();
        jobs->projectReplaced(*next);
        bus = std::move(next);
        openAnalyses();
    }

    Json call(const Object &request)
    {
        std::optional<std::string> reply;
        handleRequest(*bus, encode(request), services, [&](std::string text) { reply = std::move(text); });
        REQUIRE(reply);
        auto result = parse(*reply);
        validate(result, definitions()["Response"]);
        return result;
    }

    Json ok(const Object &request)
    {
        auto result = call(request);
        INFO(encode(request) << " -> " << encode(result));
        REQUIRE(result["ok"].boolean());
        return result;
    }

    void refused(const Object &request, const std::string &code, const std::string &path)
    {
        const auto result = call(request);
        INFO(encode(request) << " -> " << encode(result));
        REQUIRE_FALSE(result["ok"].boolean());
        CHECK(result["error"]["code"].str() == code);
        CHECK(result["error"]["path"].str() == path);
    }

    Id start(const Object &job)
    {
        return ok({{"op", "startJob"}, {"job", job}})["jobId"].str();
    }

    void cancel(const Id &jobId)
    {
        ok({{"op", "cancelJob"}, {"jobId", jobId}});
    }

    Json job(const Id &id)
    {
        const auto list = ok({{"op", "listJobs"}});
        for (const auto &job : list["jobs"].array())
            if (job["id"].str() == id)
                return job;
        FAIL("Unknown job " << id);
        return {};
    }

    // Answers the message loop until the condition holds.
    void waitUntil(const std::function<bool()> &condition)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        while (!condition())
        {
            REQUIRE(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            jobs->pump();
            const auto list = ok({{"op", "listJobs"}});
            const auto running = std::ranges::count_if(list["jobs"].array(), [](const Json &job) {
                return job["kind"].str() == "analyze_media" && job["state"].str() == "running";
            });
            mostAnalysesAtOnce = std::max(mostAnalysesAtOnce, running);
        }
    }

    Json finish(const Id &jobId)
    {
        waitUntil([&] { return finished(job(jobId)); });
        return job(jobId);
    }

    Id import(const fs::path &source)
    {
        const auto done = finish(start({{"kind", "import_media"}, {"path", media::detail::pathToUtf8(source)}}));
        INFO(encode(done));
        REQUIRE(done["state"].str() == "done");
        return done["result"]["mediaId"].str();
    }

    Json analysis(const Id &mediaId)
    {
        auto analysis = ok(readAnalysis(mediaId))["analysis"];
        CHECK(analysis["mediaId"].str() == mediaId);
        return analysis;
    }

    // The analysis once nothing is pending.
    Json settled(const Id &mediaId, const std::string &state)
    {
        waitUntil([&] { return analysis(mediaId)["state"].str() != "pending"; });
        auto result = analysis(mediaId);
        INFO(encode(result));
        REQUIRE(result["state"].str() == state);
        return result;
    }

    fs::path wav(const Id &mediaId) const
    {
        return folder / "media" / (mediaId + ".wav");
    }

    fs::path folder;
    ProjectFolder files{folder};
    fs::path model;
    std::unique_ptr<CommandBus> bus;
    std::ptrdiff_t mostAnalysesAtOnce = 0;

  private:
    void openAnalyses()
    {
        analyses = std::make_unique<media::ProjectAnalyses>(*jobs, *bus, files, model);
        services.analyses = analyses.get();
    }

    BridgeServices services;
    std::unique_ptr<JobManager> jobs;
    std::unique_ptr<media::ProjectAnalyses> analyses;
};

Array numbers(const std::vector<std::int64_t> &values)
{
    return {values.begin(), values.end()};
}

Array pairs(const std::vector<media::BeatBlock> &blocks)
{
    Array result;
    for (const auto &block : blocks)
        result.push_back(Array{block.startSample, block.endSample});
    return result;
}
} // namespace

TEST_CASE("An imported song is analyzed by itself and the contract tells its beat and key", "[analysisJobs]")
{
    const ScopedTempDir temp("analysis_job");
    Session session(temp.path() / "project");
    const auto media = session.import(writeSong(temp.path() / "song.wav", song(20, 120)));
    const auto project = session.bus->snapshot();
    const auto revision = session.bus->revision();

    const auto pending = session.analysis(media);
    REQUIRE(pending["state"].str() == "pending");
    CHECK_FALSE(pending.has("summary"));
    const auto job = session.job(pending["jobId"].str());
    CHECK(job["kind"].str() == "analyze_media");
    CHECK(job["cancellable"].boolean());

    const auto ready = session.settled(media, "ready");
    const auto done = session.job(pending["jobId"].str());
    CHECK(done["state"].str() == "done");
    CHECK(done["progress"].number() == 1);
    CHECK(done["result"]["mediaId"].str() == media);

    const auto &summary = ready["summary"];
    CHECK(summary["sampleRate"].number() == rate);
    CHECK(summary["durationSamples"].number() == 20 * rate);
    CHECK(std::abs(summary["bpm"].number() - 120) < 1);
    CHECK(summary["beatsPerBar"].number() == 4);
    CHECK(summary["beatPattern"].str() == "steady");
    CHECK(summary["steadyShare"].number() >= 0.9);
    const auto &key = summary["key"];
    CHECK(key["tonic"].str() == "A");
    CHECK(key["mode"].str() == "minor");
    CHECK(key["camelot"].str() == "8A");
    // Every key that fits this one (RF-18), so nobody else needs the rule.
    CHECK(encode(key["matches"]) == R"(["7A","8A","8B","9A"])");
    CHECK(key["agreement"].number() > 0.5);
    // Positions only come when asked for.
    CHECK_FALSE(ready.has("detail"));

    const auto part = session.ok(readAnalysis(media, 4 * rate, 8 * rate))["analysis"]["detail"];
    REQUIRE(part["beats"].array().size() == 8);
    // The analysis marks beats in steps of 20 ms.
    for (int i = 0; i < 8; ++i)
        CHECK(std::abs(part["beats"].array()[i].number() / rate - (4.25 + i * 0.5)) < 0.03);
    REQUIRE(part["downbeats"].array().size() == 2);
    CHECK(encode(part["downbeats"].array()[0]) == encode(part["beats"].array()[0]));

    // Reading the whole song gives exactly what is in the cache, which needs no model.
    const auto saved = media::analyzeAudio({session.wav(media), session.folder / "cache" / "analise", "none", {}});
    REQUIRE(saved.analysis);
    CHECK(summary["bpm"].number() == saved.analysis->beats.bpm);
    CHECK(summary["steadyShare"].number() == saved.analysis->grid.confidence.steadyShare);
    const auto all = session.ok(readAnalysis(media, 0, 20 * rate))["analysis"]["detail"];
    CHECK(encode(all["beats"]) == encode(numbers(saved.analysis->beats.beats)));
    CHECK(encode(all["downbeats"]) == encode(numbers(saved.analysis->beats.downbeats)));
    CHECK(encode(all["blocks8"]) == encode(pairs(saved.analysis->grid.blocks8)));
    CHECK(encode(all["blocks16"]) == encode(pairs(saved.analysis->grid.blocks16)));
    CHECK(encode(all["blocks32"]) == encode(pairs(saved.analysis->grid.blocks32)));
    CHECK_FALSE(all["blocks32"].array().empty());
    Array energy;
    for (const auto &point : saved.analysis->keyEnergy.energy)
        energy.push_back(Array{point.startSample, point.rmsDbfs});
    CHECK(encode(all["energy"]) == encode(energy));
    session.refused(readAnalysis(media, rate, rate), "InvalidValue", "range");

    // The analysis is not an edit: the import is still the only step.
    CHECK(session.bus->snapshot() == project);
    CHECK(session.bus->revision() == revision);
    session.ok({{"op", "undo"}});
    CHECK_FALSE(session.bus->canUndo());
    session.refused(readAnalysis(media), "NotFound", "mediaId");
    session.ok({{"op", "redo"}});
    CHECK(session.analysis(media)["state"].str() == "ready");
}

TEST_CASE("Importing goes on during an analysis, which can be cancelled and asked for again", "[analysisJobs]")
{
    const ScopedTempDir temp("analysis_job_queue");
    const auto longFile = writeSong(temp.path() / "long.wav", song(120, 120));
    const auto shortFile = writeSong(temp.path() / "short.wav", song(12, 128));
    const auto toneFile = writeSong(temp.path() / "tone.wav", std::vector<float>(rate, 0.25f));
    Session session(temp.path() / "project");
    const auto longSong = session.import(longFile);
    const auto shortSong = session.import(shortFile);
    const auto tone = session.import(toneFile);
    // Three imports finished, and not even the first analysis did.
    const auto longJob = session.analysis(longSong)["jobId"].str();
    const auto shortJob = session.analysis(shortSong)["jobId"].str();
    session.waitUntil([&] { return session.job(longJob)["state"].str() == "running"; });
    CHECK(session.job(shortJob)["state"].str() == "queued");
    CHECK(session.analysis(tone)["state"].str() == "pending");

    session.cancel(shortJob);
    CHECK(session.analysis(shortSong)["state"].str() == "none");
    session.cancel(longJob);
    CHECK(session.finish(longJob)["state"].str() == "cancelled");
    const auto cancelled = session.analysis(longSong);
    CHECK(cancelled["state"].str() == "none");
    CHECK_FALSE(cancelled.has("jobId"));
    CHECK(session.bus->snapshot().media.size() == 3);

    // Too short to have a beat or a key, which is an answer and not a failure.
    const auto summary = session.settled(tone, "ready")["summary"];
    CHECK(summary["beatPattern"].str() == "no_clear_beat");
    for (const auto *absent : {"bpm", "beatsPerBar", "key"})
        CHECK_FALSE(summary.has(absent));

    const auto again = session.start(analyze(shortSong));
    CHECK(session.analysis(shortSong)["jobId"].str() == again);
    CHECK(std::abs(session.settled(shortSong, "ready")["summary"]["bpm"].number() - 128) < 1);
    CHECK(session.mostAnalysesAtOnce == 1);
}

TEST_CASE("An analysis that someone asks for goes ahead of the automatic ones", "[analysisJobs]")
{
    const ScopedTempDir temp("analysis_job_order");
    const auto longFile = writeSong(temp.path() / "long.wav", song(120, 120));
    const auto shortFile = writeSong(temp.path() / "short.wav", song(5, 120));
    const auto toneFile = writeSong(temp.path() / "tone.wav", std::vector<float>(rate, 0.25f));
    Session session(temp.path() / "project");
    const auto longSong = session.import(longFile);
    const auto shortSong = session.import(shortFile);
    const auto tone = session.import(toneFile);
    session.start(analyze(tone));
    session.cancel(session.analysis(longSong)["jobId"].str());
    session.settled(tone, "ready");
    CHECK(session.analysis(shortSong)["state"].str() == "pending");
}

TEST_CASE("An analysis that fails says why and leaves the song in the project", "[analysisJobs]")
{
    const ScopedTempDir temp("analysis_job_failure");
    Session session(temp.path() / "project", temp.path() / "missing.onnx");
    const auto media = session.import(writeSong(temp.path() / "song.wav", song(5, 120)));

    const auto failedWith = [&](const std::string &code) {
        const auto jobId = session.analysis(media)["jobId"].str();
        const auto failed = session.settled(media, "failed");
        CHECK(failed["error"]["code"].str() == code);
        // The answer may reach the screen and the AI, and folders are private.
        CHECK(failed["error"]["message"].str().find("analysis_job_failure") == std::string::npos);
        CHECK_FALSE(failed["error"]["message"].str().empty());
        CHECK_FALSE(failed.has("summary"));
        const auto job = session.job(jobId);
        CHECK(job["state"].str() == "failed");
        CHECK(job["error"]["code"].str() == code);
    };
    failedWith("AnalysisUnavailable");
    CHECK(cachedFiles(session.folder) == 0);
    fs::remove(session.wav(media));
    session.start(analyze(media));
    failedWith("MediaUnreadable");

    CHECK(session.bus->snapshot().media.size() == 1);
    session.refused({{"op", "startJob"}, {"job", analyze(generateId())}}, "NotFound", "job.mediaId");
    session.refused(readAnalysis(generateId()), "NotFound", "mediaId");
}

TEST_CASE("Opening a project finds its analyses in the cache, and a changed file is analyzed again", "[analysisJobs]")
{
    const ScopedTempDir temp("analysis_job_reopen");
    const auto folder = temp.path() / "project";
    const auto missingModel = temp.path() / "missing.onnx";
    Id media;
    std::string summary;
    ProjectSnapshot saved;
    {
        Session session(folder);
        media = session.import(writeSong(temp.path() / "song.wav", song(12, 120)));
        summary = encode(session.settled(media, "ready")["summary"]);
        saved = session.bus->snapshot();
    }
    // Without a model, only the cache can answer.
    Session session(folder, missingModel, &saved);
    CHECK(encode(session.settled(media, "ready")["summary"]) == summary);

    writeSong(session.wav(media), song(12, 140));
    session.start(analyze(media));
    session.settled(media, "failed");

    Session reopened(folder, beatModelPath(), &saved);
    CHECK(std::abs(reopened.settled(media, "ready")["summary"]["bpm"].number() - 140) < 1);
    CHECK(cachedFiles(folder) == 2);
}

TEST_CASE("After the project moves, a song that stayed behind is analyzed, and the result goes along", "[analysisJobs]")
{
    const ScopedTempDir temp("analysis_job_moved");
    const auto moved = temp.path() / "saved";
    Session session(temp.path() / "project");
    session.files.moveTo(moved);
    const auto media = session.import(writeSong(temp.path() / "song.wav", song(12, 120)));
    session.settled(media, "ready");
    CHECK(cachedFiles(moved) == 1);
    CHECK(cachedFiles(session.folder) == 0);
}

TEST_CASE("Every song keeps its own analysis, even with more songs than the list of jobs remembers", "[analysisJobs]")
{
    const ScopedTempDir temp("analysis_job_many");
    const auto folder = temp.path() / "project";
    const auto file = writeSong(temp.path() / "tone.wav", std::vector<float>(rate / 10, 0.25f));
    std::vector<Id> songs;
    ProjectSnapshot saved;
    {
        Session session(folder);
        for (int i = 0; i < 60; ++i)
            songs.push_back(session.import(file));
        for (const auto &song : songs)
            session.settled(song, "ready");
        saved = session.bus->snapshot();
    }
    // The copies have the same sound, so they share one entry. Without a model, only the cache can answer.
    CHECK(cachedFiles(folder) == 1);
    Session session(folder, temp.path() / "missing.onnx", &saved);
    for (const auto &song : songs)
        session.settled(song, "ready");
    CHECK(session.ok({{"op", "listJobs"}})["jobs"].array().size() == 50);
    for (const auto &song : songs)
        CHECK(session.analysis(song)["summary"]["durationSamples"].number() == rate / 10);
}

TEST_CASE("Every key and beat pattern has a name in the contract", "[analysisJobs]")
{
    for (int tonic = 0; tonic < 12; ++tonic)
        for (const auto mode : {media::Mode::Major, media::Mode::Minor})
            for (int pattern = 0; pattern <= static_cast<int>(media::BeatPattern::NoClearBeat); ++pattern)
            {
                media::AudioAnalysis analysis;
                analysis.keyEnergy.key = media::MusicalKey{static_cast<media::PitchClass>(tonic), mode};
                analysis.grid.confidence.pattern = static_cast<media::BeatPattern>(pattern);
                const auto summary = media::detail::summarize(analysis);
                const auto &names = definitions()["AnalysisSummary"]["properties"];
                CHECK_NOTHROW(validate(summary.beatPattern, names["beatPattern"]));
                const auto &key = summary.key.value();
                CHECK_NOTHROW(validate(key.tonic, definitions()["SongKey"]["properties"]["tonic"]));
                CHECK_NOTHROW(validate(key.mode, definitions()["SongKey"]["properties"]["mode"]));
                CHECK(key.matches.size() == 4);
                CHECK(std::ranges::count(key.matches, key.camelot) == 1);
            }
}

TEST_CASE("Replacing or closing the project stops its analysis and mixes nothing up", "[analysisJobs]")
{
    const ScopedTempDir temp("analysis_job_close");
    const auto longFile = writeSong(temp.path() / "long.wav", song(120, 120));
    const auto shortFile = writeSong(temp.path() / "short.wav", song(12, 140));
    const auto first = temp.path() / "first", second = temp.path() / "second";
    {
        Session session(first);
        const auto startLong = [&] {
            const auto media = session.import(longFile);
            const auto jobId = session.analysis(media)["jobId"].str();
            session.waitUntil([&] {
                const auto job = session.job(jobId);
                return job.has("progress") && job["progress"].number() > 0.1;
            });
            return std::pair{media, jobId};
        };
        const auto [oldMedia, oldJob] = startLong();
        session.replaceProject(second);
        session.refused(readAnalysis(oldMedia), "NotFound", "mediaId");
        const auto media = session.import(shortFile);
        CHECK(std::abs(session.settled(media, "ready")["summary"]["bpm"].number() - 140) < 1);
        // It was stopped before the end, and it did not keep the new project waiting.
        CHECK(finished(session.job(oldJob)));
        CHECK(session.job(oldJob)["state"].str() != "done");
        CHECK(cachedFiles(second) == 1);
        startLong();
    }
    // Closing waited for the analysis to stop, and no half-written file is left in either project.
    CHECK(cachedFiles(first) == 0);
    CHECK(cachedFiles(second) == 1);
}
