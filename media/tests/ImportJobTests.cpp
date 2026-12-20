#include "CommandBridge.h"
#include "ImportJob.h"
#include "PlatformFile.h"
#include "Snapshot.h"
#include "TestFixtures.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <fstream>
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

    JobStatus run(const fs::path &source)
    {
        JobManager::Options options;
        options.prepare = [this](const JobRequest &request, const CommandBus &current) {
            return media::prepareImportJob(request, current, project.path());
        };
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
                return status;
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
        encodeAudioWithFfmpeg(source, "flac", 44100, 1, std::vector<float>(44100, 0.125f));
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
    session.bus.redo();
    REQUIRE(session.bus.snapshot() == after);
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
} // namespace
