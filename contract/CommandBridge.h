#pragma once
#include "CommandBus.h"
#include "JobManager.h"
#include "Transport.h"
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace deejai
{
// What the session offers besides the bus. A missing service refuses its requests.
struct BridgeServices
{
    JobManager *jobs = nullptr;
    Transport *transport = nullptr;
    // Opens the native file picker and calls back once on the message thread, with the
    // chosen absolute path in UTF-8 or nullopt when cancelled.
    std::function<void(std::function<void(std::optional<std::string>)>)> chooseMediaFile;
};

// These functions run on the message thread, with the caller's existing bus. Without a manager, the
// requests about jobs are refused with JobUnavailable.
std::string handleRequest(CommandBus &bus, std::string_view request, JobManager *jobs = nullptr);
// Replies once, synchronously except while the file picker is open. The bus must outlive the reply.
void handleRequest(CommandBus &bus, std::string_view request, const BridgeServices &services,
                   std::function<void(std::string)> reply);
// A session may cache its immutable project ID to avoid copying every clip on each drag.
std::string encodeChange(const CommandBus &bus, const ChangeEvent &event, std::string_view projectId = {});
std::string encodeJob(const JobStatus &status);
} // namespace deejai
