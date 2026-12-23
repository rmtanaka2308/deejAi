#pragma once
#include "CommandBus.h"
#include "JobManager.h"
#include "SongAnalyses.h"
#include "Transport.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace deejai
{
// What the session offers besides the bus. A missing service refuses its requests.
// One per session, on the message thread, destroyed before the bus.
struct BridgeServices
{
    JobManager *jobs = nullptr;
    Transport *transport = nullptr;
    SongAnalyses *analyses = nullptr;
    // Opens the native file picker and calls back once on the message thread, with the
    // chosen absolute path in UTF-8 or nullopt when cancelled.
    std::function<void(std::function<void(std::optional<std::string>)>)> chooseMediaFile;
    // Decides about each undo and redo that comes from outside. Without one, they always happen.
    HistoryReview reviewHistory;

    // Kept by the bridge. A late answer from the picker sees that the services are gone.
    struct PickerState
    {
        bool open = false;
        std::uint64_t generation = 0;
    };
    std::shared_ptr<PickerState> picker = std::make_shared<PickerState>();

    BridgeServices() = default;
    BridgeServices(const BridgeServices &) = delete;
    BridgeServices &operator=(const BridgeServices &) = delete;
};

// These functions run on the message thread, with the caller's existing bus. Without a manager, the
// requests about jobs are refused with JobUnavailable. Transport and picker requests are refused too.
std::string handleRequest(CommandBus &bus, std::string_view request, JobManager *jobs = nullptr);
// Replies once, synchronously except while the file picker is open. If the services are destroyed
// first, the picker's answer is dropped without touching the bus.
void handleRequest(CommandBus &bus, std::string_view request, BridgeServices &services,
                   std::function<void(std::string)> reply);
// A session may cache its immutable project ID to avoid copying every clip on each drag.
std::string encodeChange(const CommandBus &bus, const ChangeEvent &event, std::string_view projectId = {});
std::string encodeJob(const JobStatus &status);
} // namespace deejai
