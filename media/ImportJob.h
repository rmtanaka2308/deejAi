#pragma once

#include "JobManager.h"
#include <filesystem>
#include <functional>

namespace deejai::media
{
JobManager::Preparation prepareImportJob(const JobRequest &request, const CommandBus &bus,
                                         const std::filesystem::path &projectDirectory);

namespace detail
{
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
