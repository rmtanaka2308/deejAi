// Acceptance tests for F1-16, part 3B, and for the bars of the Sala (RF-30): the project's songs are analyzed in the
// background and read by the contract.
// Except for assembling the session, they only use requests and answers in JSON.
#include "AnalysisCache.h"
#include "AudioAnalysis.h"
#include "CommandBridge.h"
#include "ImportJob.h"
#include "Json.h"
#include "PlatformFile.h"
#include "ProjectAnalyses.h"
#include "TestFixtures.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <juce_core/juce_core.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <numbers>
#include <optional>
#include <random>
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

// The strength of the sound, in steps with one level for each bar of the screen.
Object readSpectrum(const Id &mediaId, std::int64_t start = 0, std::int64_t end = 3600 * std::int64_t{rate})
{
    return {
        {"op", "readSpectrum"}, {"mediaId", mediaId}, {"range", Object{{"startSample", start}, {"endSample", end}}}};
}

struct Spectrum
{
    double stepsPerSecond = 0;
    // Step n is the sound around n / stepsPerSecond seconds of the file.
    std::int64_t firstStep = 0;
    // Bar b goes from edge b to edge b + 1, from the lowest sounds to the highest.
    std::vector<double> edgesHz;
    // In dB above silence.
    std::vector<std::vector<double>> steps;

    std::size_t bars() const
    {
        return edgesHz.size() - 1;
    }

    // The loudest of the bars that are whole between two frequencies.
    double loudest(std::size_t step, double fromHz, double toHz) const
    {
        double result = 0;
        for (std::size_t bar = 0; bar < bars(); ++bar)
            if (edgesHz[bar] >= fromHz && edgesHz[bar + 1] <= toHz)
                result = std::max(result, steps.at(step)[bar]);
        return result;
    }
};

Spectrum decodeSpectrum(const Json &answer)
{
    REQUIRE(answer["state"].str() == "ready");
    Spectrum result{answer["stepsPerSecond"].number(), static_cast<std::int64_t>(answer["firstStep"].number()), {}, {}};
    for (const auto &edge : answer["edgesHz"].array())
        result.edgesHz.push_back(edge.number());
    REQUIRE(result.edgesHz.size() > 2);
    juce::MemoryOutputStream bytes;
    REQUIRE(juce::Base64::convertFromBase64(bytes, answer["levels"].str()));
    REQUIRE(bytes.getDataSize() % result.bars() == 0);
    const auto *level = static_cast<const std::uint8_t *>(bytes.getData());
    for (std::size_t step = 0; step < bytes.getDataSize() / result.bars(); ++step)
        for (std::size_t bar = 0; bar < result.bars(); ++bar)
            (bar ? result.steps.back() : result.steps.emplace_back()).push_back(*level++ * answer["unitDb"].number());
    return result;
}

std::string readFile(const fs::path &path)
{
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

void writeFile(const fs::path &path, const std::string &bytes)
{
    std::ofstream(path, std::ios::binary) << bytes;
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

    bool measuring()
    {
        const auto list = ok({{"op", "listJobs"}});
        return std::ranges::any_of(list["jobs"].array(), [](const Json &job) {
            return job["kind"].str() == "measure_media" && !finished(job);
        });
    }

    // Keeps one thread busy until the job is cancelled or the session ends. The analyses have only one.
    Id hold(bool background)
    {
        JobDefinition job;
        job.background = background;
        job.run = [](JobContext &context) -> JobOutcome {
            while (!context.cancelRequested())
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return JobCancelled{};
        };
        return std::get<Id>(jobs->start(std::move(job)));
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

    // The answer about the levels once they are not on their way.
    Json settledSpectrum(const Id &mediaId, std::int64_t start = 0, std::int64_t end = 3600 * std::int64_t{rate})
    {
        const auto read = [&] { return ok(readSpectrum(mediaId, start, end))["spectrum"]; };
        waitUntil([&] { return read()["state"].str() != "pending"; });
        return read();
    }

    Spectrum spectrum(const Id &mediaId, std::int64_t start = 0, std::int64_t end = 3600 * std::int64_t{rate})
    {
        return decodeSpectrum(settledSpectrum(mediaId, start, end));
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
    // These are the right beats. How close the marks are to them is up to the test media.beatPosition.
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

TEST_CASE("Analyzing a song again stops the analysis that it already had", "[analysisJobs]")
{
    const ScopedTempDir temp("analysis_job_again");
    Session session(temp.path() / "project");
    const auto media = session.import(writeSong(temp.path() / "song.wav", song(30, 120)));
    const auto first = session.analysis(media)["jobId"].str();
    session.waitUntil([&] { return session.job(first)["state"].str() == "running"; });
    const auto second = session.start(analyze(media));
    const auto third = session.start(analyze(media));
    // Neither the one that runs nor the one that waits keeps the only thread from the last one.
    REQUIRE(session.finish(first)["state"].str() == "cancelled");
    REQUIRE(session.finish(second)["state"].str() == "cancelled");
    CHECK(session.analysis(media)["jobId"].str() == third);
    CHECK(session.analysis(media)["state"].str() == "pending");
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
    SECTION("The current format is ready to use")
    {
    }
    SECTION("The previous format only needs the new harmony pass")
    {
        const auto cache = folder / "cache" / "analise";
        const auto entry = fs::directory_iterator(cache)->path();
        const auto analysis = media::detail::loadAnalysis(cache, entry.stem().string(), rate, 12 * rate);
        REQUIRE(analysis);
        REQUIRE_FALSE(analysis->harmony.empty());
        std::ofstream(entry, std::ios::binary)
            << media::detail::encodeAnalysis(*analysis, media::detail::preHarmonyVersion());
        CHECK_FALSE(media::detail::loadAnalysis(cache, entry.stem().string(), rate, 12 * rate));
        Session upgraded(folder, missingModel, &saved);
        CHECK(encode(upgraded.settled(media, "ready")["summary"]) == summary);
        CHECK(media::detail::loadAnalysis(cache, entry.stem().string(), rate, 12 * rate) == analysis);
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

TEST_CASE("A tone lights its own bar, and silence lights none", "[spectrum]")
{
    // One second of each, with one second of silence before and after. The two channels of the second one are opposite,
    // so they would cancel each other in a mono mix.
    const std::vector<double> tones{60, 440, 1000, 8000};
    std::vector<float> stereo(static_cast<std::size_t>(2 * rate) * (2 * tones.size() + 1));
    for (std::size_t i = 0; i < tones.size(); ++i)
        for (std::size_t n = 0; n < rate; ++n)
        {
            const double sample = 0.5 * std::sin(2 * std::numbers::pi * tones[i] * static_cast<double>(n) / rate);
            const auto frame = (2 * i + 1) * rate + n;
            stereo[2 * frame] = static_cast<float>(sample);
            stereo[2 * frame + 1] = static_cast<float>(i == 1 ? -sample : sample);
        }
    const ScopedTempDir temp("spectrum_tones");
    Session session(temp.path() / "project");
    writePcmWavFile(temp.path() / "tones.wav", rate, 2, stereo, true);
    const auto spectrum = session.spectrum(session.import(temp.path() / "tones.wav"));
    REQUIRE(spectrum.steps.size() == static_cast<std::size_t>(9 * spectrum.stepsPerSecond));

    // Away from the edges, where a tone that starts at once has every frequency.
    const auto middle = [&](std::size_t second) {
        const auto at = [&](double seconds) { return static_cast<std::size_t>(seconds * spectrum.stepsPerSecond); };
        return std::vector(spectrum.steps.begin() + at(second + 0.2), spectrum.steps.begin() + at(second + 0.8));
    };
    for (std::size_t second = 0; second <= 2 * tones.size(); second += 2)
        for (const auto &step : middle(second))
            CHECK(std::ranges::max(step) == 0);
    for (std::size_t i = 0; i < tones.size(); ++i)
        for (const auto &step : middle(2 * i + 1))
            for (std::size_t bar = 0; bar < spectrum.bars(); ++bar)
            {
                const auto own = std::ranges::upper_bound(spectrum.edgesHz, tones[i]) - spectrum.edgesHz.begin() - 1;
                const auto distance = std::abs(static_cast<std::ptrdiff_t>(bar) - own);
                INFO(tones[i] << " Hz, bar " << bar << " of " << own);
                if (distance > 0)
                    CHECK(step[bar] < step[static_cast<std::size_t>(own)]);
                // The lowest bars are so narrow that a tone also reaches the ones beside its own. A correct measure
                // leaves 43 dB to the rest.
                if (distance > 1)
                    CHECK(step[bar] <= step[static_cast<std::size_t>(own)] - 40);
            }
}

TEST_CASE("A kick lights the lowest bars when it is heard, and only them", "[spectrum]")
{
    // None of them is on a step.
    const std::vector<double> kicks{0.513, 1.262, 1.98, 2.741, 3.499};
    std::vector<float> mono(static_cast<std::size_t>(rate) * 9 / 2);
    for (const double kick : kicks)
        for (std::size_t n = 0; n < rate * 3 / 10; ++n)
        {
            const double t = static_cast<double>(n) / rate;
            mono[static_cast<std::size_t>(kick * rate) + n] =
                static_cast<float>(0.7 * std::sin(2 * std::numbers::pi * 55 * t) * std::exp(-14 * t));
        }
    const ScopedTempDir temp("spectrum_kicks");
    Session session(temp.path() / "project");
    const auto spectrum = session.spectrum(session.import(writeSong(temp.path() / "kicks.wav", mono)));
    for (const double kick : kicks)
    {
        const double exact = kick * spectrum.stepsPerSecond;
        const auto from = static_cast<std::size_t>(exact) - 5, to = from + 10;
        double peak = 0, highest = 0;
        for (auto step = from; step <= to; ++step)
        {
            peak = std::max(peak, spectrum.loudest(step, 0, 120));
            highest = std::max(highest, spectrum.loudest(step, 2000, 20000));
        }
        auto heard = from;
        while (spectrum.loudest(heard, 0, 120) < peak - 6) // Half as loud as it gets.
            ++heard;
        INFO("Kick at step " << exact << ", bars at step " << heard << ", up to " << peak << " dB");
        CHECK(std::abs(static_cast<double>(heard) - exact) <= 1);
        CHECK(highest <= peak - 40);
    }
}

TEST_CASE("Pink noise is flat on the bars, and twice as loud raises all of them the same", "[spectrum]")
{
    // The usual filter by Paul Kellet, within 0.1 dB of -3 dB per octave.
    constexpr double poles[][2]{{0.99886, 0.0555179}, {0.99332, 0.0750759}, {0.969, 0.153852},
                                {0.8665, 0.3104856},  {0.55, 0.5329522},    {-0.7616, -0.016898}};
    std::minstd_rand random(1);
    std::vector<float> mono;
    double memory[6]{}, last = 0;
    for (int n = 0; n < 10 * rate; ++n)
    {
        const double white = 2.0 * random() / std::minstd_rand::max() - 1;
        double sum = last + 0.5362 * white;
        for (int i = 0; i < 6; ++i)
            sum += memory[i] = poles[i][0] * memory[i] + poles[i][1] * white;
        last = 0.115926 * white;
        mono.push_back(static_cast<float>(0.02 * sum));
    }
    std::ranges::transform(std::vector(mono), std::back_inserter(mono), [](float sample) { return 2 * sample; });
    const ScopedTempDir temp("spectrum_noise");
    Session session(temp.path() / "project");
    const auto spectrum = session.spectrum(session.import(writeSong(temp.path() / "noise.wav", mono)));

    const auto second = static_cast<std::size_t>(spectrum.stepsPerSecond);
    std::vector<double> power(spectrum.bars());
    for (auto step = second; step < 9 * second; ++step)
        for (std::size_t bar = 0; bar < spectrum.bars(); ++bar)
        {
            const double level = spectrum.steps.at(step)[bar];
            power[bar] += std::pow(10, level / 10);
            // The same noise ten seconds later. A level is rounded to its unit.
            CHECK(std::abs(spectrum.steps.at(step + 10 * second)[bar] - level - 20 * std::log10(2)) < 0.5);
        }
    const auto [quietest, loudest] = std::ranges::minmax(power);
    CHECK(10 * std::log10(loudest / quietest) < 3);
}

TEST_CASE("The levels of a song do not wait for its analysis, and come in pieces", "[spectrum]")
{
    const ScopedTempDir temp("spectrum_import");
    Session session(temp.path() / "project");
    session.hold(true); // No analysis starts until the end of the test.
    const auto media = session.import(writeSong(temp.path() / "song.wav", song(20, 120)));
    const auto project = session.bus->snapshot();
    const auto revision = session.bus->revision();
    const auto whole = session.spectrum(media, 0, 20 * rate);
    CHECK(session.analysis(media)["state"].str() == "pending");

    CHECK(whole.firstStep == 0);
    CHECK(whole.steps.size() == static_cast<std::size_t>(20 * whole.stepsPerSecond));
    // Whatever starts inside the range, as in the analysis, so that pieces side by side miss and repeat nothing.
    constexpr auto cut = static_cast<std::int64_t>(7.31 * rate);
    auto joined = session.spectrum(media, 0, cut);
    const auto rest = session.spectrum(media, cut, 20 * rate);
    CHECK(rest.firstStep == static_cast<std::int64_t>(std::ceil(7.31 * whole.stepsPerSecond)));
    CHECK(static_cast<std::int64_t>(joined.steps.size()) == rest.firstStep);
    joined.steps.insert(joined.steps.end(), rest.steps.begin(), rest.steps.end());
    CHECK(joined.steps == whole.steps);
    CHECK(session.spectrum(media, 21 * rate, 22 * rate).steps.empty());

    // They are not a part of the project.
    CHECK(session.bus->snapshot() == project);
    CHECK(session.bus->revision() == revision);
    session.refused(readSpectrum(media, rate, rate), "InvalidValue", "range");
    session.ok({{"op", "undo"}});
    session.refused(readSpectrum(media), "NotFound", "mediaId");
    session.ok({{"op", "redo"}});
    CHECK(session.spectrum(media).steps == whole.steps);
}

TEST_CASE("Opening a project measures nothing until someone reads, and the last song read goes first", "[spectrum]")
{
    const ScopedTempDir temp("spectrum_open");
    const auto folder = temp.path() / "project", cache = folder / "cache" / "espectro";
    const auto noModel = temp.path() / "missing.onnx";
    std::vector<Id> songs;
    ProjectSnapshot saved;
    {
        Session session(folder, noModel);
        for (const float level : {0.1f, 0.2f, 0.3f})
        {
            const auto file = temp.path() / (std::to_string(level) + ".wav");
            songs.push_back(session.import(writeSong(file, std::vector<float>(rate, level))));
            session.spectrum(songs.back());
        }
        saved = session.bus->snapshot();
    }
    fs::remove_all(cache);
    // A project may come from another program, and must not choose where files are written.
    saved.media[1].hash = "sha256:../../../outside";
    Session session(folder, noModel, &saved);
    const auto measured = [&] {
        std::vector<Id> result;
        const auto jobs = session.ok({{"op", "listJobs"}})["jobs"];
        for (const auto &job : jobs.array())
            if (job["kind"].str() == "measure_media")
                result.push_back(job["subject"]["mediaId"].str());
        return result;
    };
    // By now, all that opening started is over.
    for (const auto &song : songs)
        session.settled(song, "failed");
    CHECK(measured().empty());
    CHECK_FALSE(fs::exists(cache));

    // The first one starts at once, and the others wait for it.
    for (const auto &song : songs)
        CHECK(session.ok(readSpectrum(song))["spectrum"]["state"].str() == "pending");
    for (const auto &song : songs)
        CHECK(session.spectrum(song).steps.size() == 30);
    CHECK(measured() == std::vector{songs[0], songs[2], songs[1]});
    CHECK(std::distance(fs::directory_iterator(cache), {}) == 2);
    CHECK_FALSE(fs::exists(temp.path() / "outside-48000.bin"));
}

TEST_CASE("Levels being measured when the project moves are kept in the new folder", "[spectrum]")
{
    const ScopedTempDir temp("spectrum_moved");
    const auto after = temp.path() / "saved";
    Session session(temp.path() / "project");
    session.hold(true); // No analysis reads the songs.
    // Its measure began when the import ended, and the session only hears of the end in the next waitUntil().
    const auto media = session.import(writeSong(temp.path() / "song.wav", std::vector<float>(rate, 0.25f)));
    session.files.moveTo(after);
    CHECK(session.spectrum(media).steps.size() == 30);
    session.waitUntil([&] { return !session.measuring(); });
    CHECK(session.spectrum(media).steps.size() == 30);
    const auto cache = after / "cache" / "espectro";
    REQUIRE(fs::exists(cache));
    CHECK(std::distance(fs::directory_iterator(cache), {}) == 1);
}

TEST_CASE("Levels that wait when the project moves come from the new folder, even without the old one", "[spectrum]")
{
    const ScopedTempDir temp("spectrum_moved_queue");
    const auto before = temp.path() / "project", after = temp.path() / "saved";
    const auto noModel = temp.path() / "missing.onnx";
    std::vector<Id> songs;
    ProjectSnapshot saved;
    {
        Session session(before, noModel);
        for (const float level : {0.1f, 0.2f})
        {
            songs.push_back(session.import(writeSong(temp.path() / "song.wav", std::vector<float>(rate, level))));
            session.spectrum(songs.back());
        }
        saved = session.bus->snapshot();
    }
    fs::remove_all(before / "cache");
    Session session(before, noModel, &saved);
    for (const auto &song : songs)
        session.settled(song, "failed");
    const std::vector<Id> imports{session.hold(false), session.hold(false)};
    session.waitUntil([&] {
        return std::ranges::all_of(imports, [&](const Id &id) { return session.job(id)["state"].str() == "running"; });
    });
    // The first one is already a job, and the second one waits for it.
    for (const auto &song : songs)
        CHECK(session.ok(readSpectrum(song))["spectrum"]["state"].str() == "pending");
    fs::copy(before, after, fs::copy_options::recursive);
    session.files.moveTo(after);
    fs::remove_all(before);
    session.cancel(imports[0]);
    for (const auto &song : songs)
        CHECK(session.spectrum(song).steps.size() == 30);
    session.waitUntil([&] { return !session.measuring(); });
    CHECK(std::distance(fs::directory_iterator(after / "cache" / "espectro"), {}) == 2);
    CHECK_FALSE(fs::exists(before));
}

TEST_CASE("Levels that someone reads do not wait for the imports in the queue", "[spectrum]")
{
    const ScopedTempDir temp("spectrum_queue");
    const auto folder = temp.path() / "project";
    Id media;
    ProjectSnapshot saved;
    {
        Session session(folder);
        media = session.import(writeSong(temp.path() / "tone.wav", std::vector<float>(rate, 0.25f)));
        saved = session.bus->snapshot();
    }
    Session session(folder, beatModelPath(), &saved);
    // They stand for imports that take forever: one in each thread and two that wait.
    std::vector<Id> imports;
    for (int i = 0; i < 4; ++i)
        imports.push_back(session.hold(false));
    session.waitUntil([&] {
        return session.job(imports[0])["state"].str() == "running" &&
               session.job(imports[1])["state"].str() == "running";
    });
    CHECK(session.ok(readSpectrum(media))["spectrum"]["state"].str() == "pending");
    session.cancel(imports[0]);
    CHECK(session.spectrum(media).steps.size() == 30);
    CHECK_FALSE(finished(session.job(imports[3])));
}

TEST_CASE("A project without the levels, or with damaged ones, gets them again by itself", "[spectrum]")
{
    const ScopedTempDir temp("spectrum_cache");
    const auto folder = temp.path() / "project", cache = folder / "cache" / "espectro";
    Id media;
    std::string levels;
    ProjectSnapshot saved;
    {
        Session session(folder);
        media = session.import(writeSong(temp.path() / "song.wav", song(12, 120)));
        session.settled(media, "ready");
        levels = encode(session.settledSpectrum(media));
        saved = session.bus->snapshot();
    }
    REQUIRE(std::distance(fs::directory_iterator(cache), {}) == 1);
    const auto file = fs::directory_iterator(cache)->path();
    const auto entry = readFile(file);
    // 350 KB for four minutes.
    CHECK(entry.size() <= 350'000 * 12 / 240);
    // Without a model, only the cache can answer about the beats.
    const auto reopened = [&] {
        Session session(folder, temp.path() / "missing.onnx", &saved);
        const auto answer = encode(session.settledSpectrum(media));
        session.settled(media, "ready");
        const auto jobs = session.ok({{"op", "listJobs"}})["jobs"];
        for (const auto &job : jobs.array())
            CHECK(job["state"].str() == "done");
        return answer;
    };

    const auto written = fs::last_write_time(file);
    CHECK(reopened() == levels);
    CHECK(fs::last_write_time(file) == written); // From the cache, and not measured again.

    fs::remove_all(cache); // As an older version of the app leaves it.
    CHECK(reopened() == levels);
    CHECK(readFile(file) == entry);

    auto changed = entry;
    changed[changed.size() / 2] ^= 1;
    for (const auto &damaged :
         {changed, entry.substr(0, entry.size() / 2), std::string(entry.size(), '\0'), entry + "x", std::string{}})
    {
        writeFile(file, damaged);
        CHECK(reopened() == levels);
        CHECK(readFile(file) == entry);
    }

    // With nothing to measure, the answer says so instead of inventing.
    fs::remove_all(cache);
    fs::remove(folder / "media" / (media + ".wav"));
    Session session(folder, temp.path() / "missing.onnx", &saved);
    CHECK(session.settledSpectrum(media)["state"].str() == "none");
}
