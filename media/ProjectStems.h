#pragma once

#include "JobManager.h"
#include "ProjectFolder.h"
#include "StemCache.h"

#include <cstdint>
#include <functional>
#include <memory>

namespace deejai::media
{
// About 110 stereo songs of 4 minutes, at the 45 MB each that ADR 0015 measured.
inline constexpr std::uint64_t kStemCacheLimit = 5'000'000'000;

// Separates the songs of one open project when someone asks (RF-21), one at a time and in the background, and holds
// the files of those that are ready while the project is open.
//
// Message thread only. Create one per project, after the project opens, and destroy it before the project is replaced
// and before the manager: that stops its separations.
class ProjectStems final
{
  public:
    struct Options
    {
        // The stems go in its stems/ folder.
        ProjectFolder projectDirectory;
        std::shared_ptr<StemSeparator> separator;
        std::uint64_t maxCacheBytes = kStemCacheLimit;
        // Tests replace it to run out of disk. Runs on the thread of the job.
        std::function<StemCacheResult(const StemCacheOptions &)> prepareStems = media::prepareStems;
    };

    ProjectStems(JobManager &jobs, const CommandBus &bus, Options options);
    ~ProjectStems();

    ProjectStems(const ProjectStems &) = delete;
    ProjectStems &operator=(const ProjectStems &) = delete;

    // For JobManager::Options. Reads nothing from the disk, so the answer is immediate. For a song that is already on
    // its way, the answer is the job that separates it.
    JobManager::Preparation prepare(const StemJob &request);
    void jobChanged(const JobStatus &status);

    // Answers from memory, and nothing while the song is not ready.
    std::shared_ptr<const CachedStems> find(const Id &mediaId) const;

  private:
    JobManager &jobs_;
    const CommandBus &bus_;
    const Options options_;
};
} // namespace deejai::media
