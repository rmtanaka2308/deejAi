#pragma once

#include "JobManager.h"
#include "MediaImporter.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>

namespace deejai::media::detail
{
// Internal hooks used by tests to exercise RF64 (> 4 GiB) header upgrades,
// mid-stream write/disk-full failures, and TOCTOU output creation races
// without writing gigabytes to disk or exposing test knobs in MediaImporter.h.
struct DecodeHooks
{
    std::uint64_t rf64ThresholdBytes = 0xFFFFFFFFULL;
    std::optional<std::uint64_t> failWriteAfterBytes;
    std::function<void()> beforePublish;
};

DecodeResult decodeToWavWithHooks(const DecodeOptions &options, const DecodeHooks &hooks);

// Exposed so tests can cover every decoder error without provoking real decoder failures.
JobError importDecodeError(DecodeErrorCode code);

// Lets tests request cancellation between decoding and the final stage, where the
// job already owns the published WAV and must remove it.
struct ImportTestHooks
{
    std::function<void()> beforeFinalStage;
};

JobManager::Preparation prepareImportJobForTest(const JobRequest &request, const CommandBus &bus,
                                                const std::filesystem::path &projectDirectory, ImportTestHooks hooks);
} // namespace deejai::media::detail
