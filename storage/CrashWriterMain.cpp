#include "AtomicFile.h"
#include "CommandBus.h"
#include "PathUtils.h"
#include "ProjectCodec.h"
#include "ProjectSession.h"
#include "SessionFolder.h"
#include "StorageTypes.h"

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>

namespace
{
// Helper mode for #236: writes an unsaved mix with a song, queue entry, and edits, then runs
// unsaved autosaves in a loop using an injected clock until forcefully killed by the test.
int runUnsavedMode(const std::filesystem::path &sessionDir, const std::filesystem::path &readyFile, int maxIterations)
{
    using namespace deejai;
    using namespace deejai::storage;

    SessionFolder folder(sessionDir);

    auto steady = SteadyTimePoint{};
    auto wall = SystemTimePoint{std::chrono::seconds{1798300000}}; // 2026-12-26T15:46:40Z
    ProjectSession::Options opts;
    opts.clock.steadyNow = [&] { return steady; };
    opts.clock.systemNow = [&] { return wall; };

    ProjectSession session(std::move(opts));
    session.setUnsavedFolder(sessionDir, folder.lock());

    std::error_code ec;
    createDirectoriesLong(sessionDir / utf8ToPath(kMediaDirName), ec);
    const auto mediaFile = sessionDir / utf8ToPath(kMediaDirName) / "song.wav";
    {
        std::ofstream out(toNativeLongPath(mediaFile), std::ios::binary);
        out << "RIFFdummy";
    }

    const Id mediaId = "22222222-3333-4444-8555-666666666666";
    const Id trackId = "33333333-4444-4555-8666-777777777777";
    const Id clipId = "44444444-5555-4666-8777-888888888888";
    const Id queueId = "55555555-6666-4777-8888-999999999999";

    auto &bus = session.bus();
    if (!bus.execute(ImportMediaCommand{mediaId, "media/song.wav", "sha256:0000", 480000}).ok)
        return 10;
    if (!bus.execute(AddTrackCommand{trackId, "Unsaved v0"}).ok)
        return 11;
    if (!bus.execute(CreateClipCommand{clipId, trackId, mediaId, 0.0, 0, 96000, 0.25, 0.5}).ok)
        return 12;
    if (!bus.execute(AddToQueueCommand{queueId, "Aurora.wav"}).ok)
        return 13;
    if (!bus.execute(LinkQueueEntryCommand{queueId, mediaId, clipId}).ok)
        return 14;

    AtomicWriteOptions readyOpts;
    bool signaled = false;

    for (int iter = 1; iter <= maxIterations; ++iter)
    {
        bus.execute(RenameTrackCommand{trackId, "Unsaved v" + std::to_string(iter)});
        bus.execute(SetProjectTempoCommand{100.0 + static_cast<double>(iter % 150)});

        // First poll starts the dirty timer; advancing by the autosave interval triggers the write.
        session.pollAutosave();
        steady += kDefaultAutosaveInterval;
        wall += kDefaultAutosaveInterval;
        if (!session.pollAutosave())
            return 15;
        session.waitForPendingOperations();

        if (!signaled)
        {
            atomicWriteFile(readyFile, "ready\n", readyOpts);
            signaled = true;
        }
    }
    return 0;
}
} // namespace

// Helper child process for crash-during-write tests:
//   storage_crash_writer <project_dir> <ready_flag_file> <max_iterations> [--unsaved]
// Repeatedly saves distinct valid versions of projeto.json (or unsaved autosaves with --unsaved)
// in a tight loop until forcefully terminated by the parent test process (or max_iterations).
int main(int argc, char **argv)
{
    if (argc < 4)
    {
        std::cerr << "Usage: storage_crash_writer <project_dir> <ready_flag_file> <max_iterations> [--unsaved]\n";
        return 2;
    }

    using namespace deejai;
    using namespace deejai::storage;

    const auto projectDir = utf8ToPath(argv[1]);
    const auto readyFile = utf8ToPath(argv[2]);
    const int maxIterations = std::atoi(argv[3]);

    if (argc >= 5 && std::string_view(argv[4]) == "--unsaved")
        return runUnsavedMode(projectDir, readyFile, maxIterations);
    const auto projectFile = projectDir / utf8ToPath(kProjectFileName);

    const Id projectId = "11111111-2222-4333-8444-555555555555";
    const Id mediaId = "22222222-3333-4444-8555-666666666666";
    const Id trackId = "33333333-4444-4555-8666-777777777777";
    const Id clipId = "44444444-5555-4666-8777-888888888888";

    auto created = CommandBus::create({projectId, "Crash Test v0", 48000, 120.0, {4, 4}});
    if (!created)
        return 3;
    auto &bus = *created.bus;
    bus.execute(ImportMediaCommand{mediaId, "media/loop.wav", "sha256:0000", 480000});
    bus.execute(AddTrackCommand{trackId, "Version 0"});
    bus.execute(CreateClipCommand{clipId, trackId, mediaId, 0.0, 0, 96000, 0.25, 0.5});

    AtomicWriteOptions opts;
    opts.maxSwapRetries = 5;
    opts.initialRetryDelayMs = 2;

    for (int iter = 1; iter <= maxIterations; ++iter)
    {
        bus.execute(RenameTrackCommand{trackId, "Version " + std::to_string(iter)});
        const double bpm = 100.0 + static_cast<double>(iter % 150);
        bus.execute(SetProjectTempoCommand{bpm});

        auto serialized = serializeProject(bus.snapshot());
        if (!serialized)
            return 4;

        auto written = atomicWriteFile(projectFile, serialized.jsonText, opts);
        if (!written)
            return 5;

        if (iter == 1)
        {
            // Signal the parent test that at least one complete save is on disk
            // and the save loop is running at full speed.
            atomicWriteFile(readyFile, "ready\n", opts);
        }
    }

    return 0;
}
