#pragma once

#include "JobManager.h"
#include "MediaImporter.h"
#include <filesystem>
#include <functional>

namespace deejai::media
{
JobManager::Preparation prepareImportJob(const JobRequest &request, const CommandBus &bus,
                                         const std::filesystem::path &projectDirectory);

namespace detail
{
// Exposed so tests can cover every decoder error without provoking real decoder failures.
JobError importDecodeError(DecodeErrorCode code);

// Internal hook used by tests to request cancellation between decoding and the final
// stage, where the job already owns the published WAV and must remove it.
struct ImportTestHooks
{
    std::function<void()> beforeFinalStage;
};

JobManager::Preparation prepareImportJobForTest(const JobRequest &request, const CommandBus &bus,
                                                const std::filesystem::path &projectDirectory,
                                                ImportTestHooks hooks);
} // namespace detail
} // namespace deejai::media
