#pragma once

#include "JobManager.h"
#include "StemModelStatus.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace deejai::media
{
struct StemModelSource
{
    std::string url;
    std::uint64_t bytes = 0;
    std::string sha256;
};

// The only one that the app uses (ADR 0015).
StemModelSource officialStemModel();

// Brings the weights of the separator to this computer when the person accepts their terms, once for all projects.
// Until the whole file has the right size and SHA-256, it has another name. Message thread only. Destroy it after the
// JobManager.
class StemModel final
{
  public:
    struct Options
    {
        // Of this computer, never of a project.
        std::filesystem::path folder;
        StemModelSource source = officialStemModel();
        // The Node that goes with the app and the script that downloads, because JUCE has no HTTPS on Linux.
        std::filesystem::path node, script;
        bool accepted = false;
        // Called once, when the person accepts.
        std::function<void()> keepAccepted;
        // Tests use it to run out of disk.
        std::optional<std::uint64_t> failWriteAfterBytes{};
    };

    explicit StemModel(Options options);

    // Where the weights are once they are ready.
    std::filesystem::path file() const;
    StemModelStatus status() const;

    // For JobManager::Options. Asking again during a download answers with the same job.
    JobManager::Preparation prepare(const DownloadStemModelJob &request);
    void jobChanged(const JobStatus &status);

  private:
    Options options_;
    // Of the download that did not end yet.
    Id jobId_;
    // Asking again does not count on a download that is about to stop.
    bool stopping_ = false;
};
} // namespace deejai::media
