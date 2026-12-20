#include "AtomicFile.h"
#include "CommandBus.h"
#include "PathUtils.h"
#include "ProjectCodec.h"
#include "StorageTypes.h"

#include <cstdlib>
#include <iostream>
#include <string>

// Helper child process for crash-during-write tests:
//   storage_crash_writer <project_dir> <ready_flag_file> <max_iterations>
// Repeatedly saves distinct valid versions of projeto.json in a tight loop
// until forcefully terminated by the parent test process (or max_iterations).
int main(int argc, char **argv)
{
    if (argc < 4)
    {
        std::cerr << "Usage: storage_crash_writer <project_dir> <ready_flag_file> <max_iterations>\n";
        return 2;
    }

    using namespace deejai;
    using namespace deejai::storage;

    const auto projectDir = utf8ToPath(argv[1]);
    const auto readyFile = utf8ToPath(argv[2]);
    const int maxIterations = std::atoi(argv[3]);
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
