#pragma once

#include "JobManager.h"
#include <filesystem>

namespace deejai::media
{
JobManager::Preparation prepareImportJob(const JobRequest &request, const CommandBus &bus,
                                         const std::filesystem::path &projectDirectory);
} // namespace deejai::media
