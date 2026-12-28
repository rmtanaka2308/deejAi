#include "CommandBridge.h"
#include "ImportJob.h"
#include "MediaInternal.h"
#include "PlatformFile.h"
#include "Snapshot.h"
#include "TestFixtures.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <fstream>
#include <future>
#include <numbers>
#include <thread>

namespace
{
using namespace deejai;
using namespace deejai::media::test;
using namespace deejai::wire;
namespace fs = std::filesystem;

struct ImportSession
{
    ScopedTempDir project{"import-job"};
    CommandBus bus;
    std::vector<JobStatus> events;

    JobStatus run(const fs::path &source)
    {
        return runIn(project.path(), source);
    }

    JobStatus runIn(const fs::path &projectDirectory, const fs::path &source)
    {
        JobManager::Options options;
        options.prepare = [projectDirectory](const JobRequest &request, const CommandBus &current) {
            return media::prepareImportJob(request, current, projectDirectory);
        };
        options.onChange = [this](const JobStatus &status) { events.push_back(status); };
        JobManager jobs(bus, std::move(options));
        const Object job{{"kind", "import_media"}, {"path", media::detail::pathToUtf8(source)}};
        const auto reply = parse(handleRequest(bus, encode(Object{{"op", "startJob"}, {"job", job}}), &jobs));
        INFO(encode(reply));
        REQUIRE(reply["ok"].boolean());
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        for (;;)
        {
            jobs.pump();
            const auto statuses = jobs.list();
            REQUIRE(statuses.size() == 1);
            const auto &status = statuses.front();
            REQUIRE(status.id == reply["jobId"].str());
            if (status.state != JobState::Queued && status.state != JobState::Running)
            {
                REQUIRE_FALSE(events.empty());
                REQUIRE(events.back().state == status.state);
                for (const auto &event : events)
                    validate(parse(encodeJob(event)), definitions()["Job"]);
                return status;
            }
            REQUIRE(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
};

TEST_CASE("Import adds one project WAV and preserves tags in a single undo step", "[formats][import-job]")
{
    ScopedTempDir input{"import-source"};
    ImportSession session;
    fs::path source;
    SECTION("MP3")
    {
        source = testDataDir() / "sine_440hz_44100_stereo.mp3";
    }
    SECTION("FLAC with tags")
    {
        source = input.path() / "tone.flac";
        encodeAudioWithFfmpeg(source, "flac", 44100, 1, std::vector<float>(44100, 0.125f), true);
    }
    SECTION("MP4 with video and audio")
    {
        source = input.path() / "video.mp4";
        generateMp4VideoFile(source, 1.0, true);
    }
    const auto before = session.bus.snapshot();
    REQUIRE(session.run(source).state == JobState::Done);
    const auto after = session.bus.snapshot();
    REQUIRE(after.media.size() == 1);
    const auto &item = after.media.front();
    REQUIRE(item.hash == "sha256:" + referenceSha256(source));
    const auto wav = session.project.path() / media::detail::utf8ToPath(item.path);
    REQUIRE(fs::equivalent(wav.parent_path(), session.project.path() / "media"));
    const auto audio = readWavWithJuce(wav);
    REQUIRE(audio.ok);
    REQUIRE(audio.sampleRate == before.sampleRate);
    REQUIRE(audio.numFrames > 0);
    REQUIRE(audio.numFrames == item.durationSamples);
    if (source.extension() == ".flac")
    {
        const auto data = snapshot(after);
        const auto &tags = data["media"].array().front();
        REQUIRE(tags["title"].str() == "Morning");
        REQUIRE(tags["artist"].str() == "Test Artist");
    }
    session.bus.undo();
    REQUIRE(session.bus.snapshot() == before);
    REQUIRE(fs::exists(wav));
    session.bus.redo();
    REQUIRE(session.bus.snapshot() == after);
}

TEST_CASE("An import waits for the disk, or a power cut could take the song from the project", "[formats][import-job]")
{
    ImportSession session;
    const DeviceWaits waits;
    REQUIRE(session.run(testDataDir() / "sine_440hz_44100_stereo.mp3").state == JobState::Done);
    CHECK(waits.names() == std::vector<std::string>{session.bus.snapshot().media.front().id + ".wav"});
}

TEST_CASE("An import says the volume that makes each song as loud as the others", "[formats][import-job]")
{
    ScopedTempDir input{"import-loudness"};
    const auto gainFor = [&](double peakDb, int channels) {
        std::vector<float> tone;
        for (int i = 0; i < 2 * 44100; ++i)
            tone.insert(
                tone.end(), static_cast<std::size_t>(channels),
                static_cast<float>(std::pow(10, peakDb / 20) * std::sin(2 * std::numbers::pi * 1000 * i / 44100)));
        const auto source = input.path() / (generateId() + ".flac");
        encodeAudioWithFfmpeg(source, "flac", 44100, channels, tone);
        const auto status = ImportSession{}.run(source);
        REQUIRE(status.result);
        return std::get<ImportResult>(*status.result).gainDb;
    };
    // EBU Tech 3341: the loudness of this tone in two equal channels is its peak. One channel plays as two.
    CHECK(std::abs(gainFor(-24, 2) - 10) < 0.1);
    CHECK(std::abs(gainFor(-4, 1) + 10) < 0.1);
    CHECK(gainFor(-120, 2) == 0); // Silence has no loudness.
}

TEST_CASE("An import says where the sound of each song starts", "[formats][import-job]")
{
    ScopedTempDir input{"import-first-sound"};
    const auto firstSoundOf = [&](double silentSeconds, float peak) {
        std::vector<float> song(2 * 2 * 44100);
        // Only on the right, and with the noise of an old recording before it.
        for (std::size_t i = 0; i < song.size() / 2; ++i)
            song[2 * i + 1] = float(double(i) < silentSeconds * 44100 ? 0.0004 * std::sin(0.3 * double(i))
                                                                      : peak * std::sin(0.1 * double(i)));
        const auto source = input.path() / (generateId() + ".flac");
        encodeAudioWithFfmpeg(source, "flac", 44100, 2, song);
        const auto status = ImportSession{}.run(source);
        REQUIRE(status.result);
        return std::get<ImportResult>(*status.result).firstSoundSample;
    };
    // In samples of the project, up to 1 ms away.
    CHECK(std::abs(firstSoundOf(1.3, 0.25f) - 13 * 4800) < 48);
    CHECK(firstSoundOf(0, 0.25f) < 48);
    CHECK(firstSoundOf(0, 0) == 0);
}

TEST_CASE("Unreadable media reports a warning without editing the project", "[errors][import-job]")
{
    ScopedTempDir input{"invalid-source"};
    const auto source = input.path() / "broken.mp3";
    REQUIRE((std::ofstream(source, std::ios::binary) << "invalid audio").good());
    ImportSession session;
    const auto before = session.bus.snapshot();
    const auto status = session.run(source);
    REQUIRE(status.state == JobState::Failed);
    REQUIRE(status.error.has_value());
    REQUIRE_FALSE(status.error->message.empty());
    REQUIRE(status.error->code != ErrorCode::InternalError);
    REQUIRE(session.bus.snapshot() == before);
    REQUIRE_FALSE(session.bus.canUndo());
}

TEST_CASE("A playable prefix is imported with a warning in the completion event", "[errors][import-job]")
{
    ScopedTempDir input{"truncated-source"};
    const auto source = input.path() / "short.wav";
    writePcmWavFile(source, 48000, 1, generateSine(48000, 1, 48000, 440.0, 0.5));
    fs::resize_file(source, fs::file_size(source) / 2);
    ImportSession session;
    REQUIRE(session.run(source).state == JobState::Done);
    const auto event = parse(encodeJob(session.events.back()));
    REQUIRE(event["kind"].str() == "import_media");
    REQUIRE(event["progress"].number() == 1);
    REQUIRE_FALSE(event["result"]["warning"].str().empty());
    const auto project = session.bus.snapshot();
    REQUIRE(project.media.size() == 1);
    REQUIRE(event["result"]["mediaId"].str() == project.media.front().id);
    REQUIRE(decodeSnapshot(snapshot(project)) == project);
}

TEST_CASE("Cancelling an import before decoding leaves no file or undo step", "[errors][import-job]")
{
    ImportSession session;
    const auto source = testDataDir() / "sine_440hz_44100_stereo.mp3";
    auto prepared =
        media::prepareImportJob(ImportJob{media::detail::pathToUtf8(source)}, session.bus, session.project.path());
    auto job = std::get<JobDefinition>(std::move(prepared));
    // Hold the worker until the message thread requests cancellation, independently of machine speed.
    std::promise<void> started, release;
    job.run = [run = std::move(job.run), &started, &release](JobContext &ctx) -> JobOutcome {
        started.set_value();
        if (release.get_future().wait_for(std::chrono::seconds(5)) != std::future_status::ready)
            return JobError{};
        return run(ctx);
    };
    JobManager jobs(session.bus, {});
    const auto id = std::get<Id>(jobs.start(std::move(job)));
    REQUIRE(started.get_future().wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    const auto request = encode(Object{{"op", "cancelJob"}, {"jobId", id}});
    const auto reply = handleRequest(session.bus, request, &jobs);
    release.set_value();
    REQUIRE(parse(reply)["ok"].boolean());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!jobs.list().front().finished())
    {
        jobs.pump();
        REQUIRE(std::chrono::steady_clock::now() < deadline);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE(jobs.list().front().state == JobState::Cancelled);
    REQUIRE_FALSE(session.bus.canUndo());
    REQUIRE(fs::is_empty(session.project.path()));
}

TEST_CASE("A relative import path is refused before starting a job", "[errors][import-job]")
{
    ImportSession session;
    const auto prepared = media::prepareImportJob(ImportJob{"relative.wav"}, session.bus, session.project.path());
    REQUIRE(std::get<JobError>(prepared).code == ErrorCode::InvalidValue);
    REQUIRE(fs::is_empty(session.project.path()));
}

TEST_CASE("A relative project directory is reported as an app error, not a bad file path", "[errors][import-job]")
{
    ImportSession session;
    const auto source = testDataDir() / "sine_440hz_44100_stereo.mp3";
    const auto prepared = media::prepareImportJob(ImportJob{media::detail::pathToUtf8(source)}, session.bus,
                                                  fs::path("relative-project"));
    const auto error = std::get<JobError>(prepared);
    REQUIRE(error.code == ErrorCode::InternalError);
    REQUIRE(error.path == "$");
    REQUIRE_FALSE(error.message.empty());
    REQUIRE(error.message != "Escolha o caminho completo do arquivo.");
    REQUIRE(fs::is_empty(session.project.path()));
}

TEST_CASE("Internal decoder failures are reported as an app error, not a bad file", "[errors][import-job]")
{
    const auto internal = media::detail::importDecodeError(media::DecodeErrorCode::InternalError);
    REQUIRE(internal.code == ErrorCode::InternalError);
    REQUIRE_FALSE(internal.message.empty());
    REQUIRE(internal.message !=
            "Não foi possível ler o áudio. Confira se o arquivo está acessível e se toca até o fim.");

    const auto corrupted = media::detail::importDecodeError(media::DecodeErrorCode::CorruptedData);
    REQUIRE(corrupted.code == ErrorCode::MediaUnreadable);
    REQUIRE(corrupted.path == "job.path");

    const auto writeFailed = media::detail::importDecodeError(media::DecodeErrorCode::WriteFailed);
    REQUIRE(writeFailed.code == ErrorCode::MediaWriteFailed);
    const auto alreadyExists = media::detail::importDecodeError(media::DecodeErrorCode::OutputAlreadyExists);
    REQUIRE(alreadyExists.code == ErrorCode::MediaWriteFailed);
}

#if defined(_WIN32)
namespace
{
fs::path longProjectPath(const fs::path &root)
{
    auto project = root;
    // MAX_PATH counts UTF-16 units, not UTF-8 bytes.
    while (project.native().size() <= 300)
        project /= "segmento-com-nome-longito-para-ultrapassar-o-limite-de-caminho";
    fs::create_directories(media::detail::toNativeLongPath(project));
    return project;
}
} // namespace

TEST_CASE("Import works with a project path longer than 260 characters", "[formats][import-job]")
{
    ScopedTempDir root{"long-project"};
    const auto project = longProjectPath(root.path());
    ImportSession session;
    const auto source = testDataDir() / "sine_440hz_44100_stereo.mp3";
    REQUIRE(session.runIn(project, source).state == JobState::Done);
    const auto projectState = session.bus.snapshot();
    REQUIRE(projectState.media.size() == 1);
    const auto wav = project / media::detail::utf8ToPath(projectState.media.front().path);
    REQUIRE(fs::exists(media::detail::toNativeLongPath(wav)));
    REQUIRE(fs::file_size(media::detail::toNativeLongPath(wav)) > 44);
}

TEST_CASE("Cancelling an import at the final stage removes the WAV with a long project path", "[errors][import-job]")
{
    ScopedTempDir root{"long-project-cancel"};
    const auto project = longProjectPath(root.path());
    ImportSession session;
    const auto source = testDataDir() / "sine_440hz_44100_stereo.mp3";
    std::promise<void> reachedFinalStage, release;
    auto releaseFuture = release.get_future();
    media::detail::ImportTestHooks hooks;
    hooks.beforeFinalStage = [&] {
        reachedFinalStage.set_value();
        releaseFuture.wait_for(std::chrono::seconds(5));
    };
    auto prepared = media::detail::prepareImportJobForTest(ImportJob{media::detail::pathToUtf8(source)}, session.bus,
                                                           project, std::move(hooks));
    auto job = std::get<JobDefinition>(std::move(prepared));
    JobManager jobs(session.bus, {});
    const auto started = jobs.start(std::move(job));
    REQUIRE(std::holds_alternative<Id>(started));
    const auto id = std::get<Id>(started);
    REQUIRE(reachedFinalStage.get_future().wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    REQUIRE(jobs.cancel(id));
    release.set_value();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!jobs.list().front().finished())
    {
        jobs.pump();
        REQUIRE(std::chrono::steady_clock::now() < deadline);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE(jobs.list().front().state == JobState::Cancelled);
    REQUIRE_FALSE(session.bus.canUndo());
    const auto mediaDir = project / "media";
    REQUIRE(fs::exists(media::detail::toNativeLongPath(mediaDir)));
    REQUIRE(fs::is_empty(media::detail::toNativeLongPath(mediaDir)));
}
#endif
} // namespace
