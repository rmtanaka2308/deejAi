#pragma once
#include "CommandBus.h"
#include "JobManager.h"
#include <string>
#include <string_view>

namespace deejai
{
// These functions run on the message thread, with the caller's existing bus. Without a manager, the
// requests about jobs are refused with JobUnavailable.
std::string handleRequest(CommandBus &bus, std::string_view request, JobManager *jobs = nullptr);
// A session may cache its immutable project ID to avoid copying every clip on each drag.
std::string encodeChange(const CommandBus &bus, const ChangeEvent &event, std::string_view projectId = {});
std::string encodeJob(const JobStatus &status);
} // namespace deejai
