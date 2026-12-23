#pragma once

#include "JobManager.h"
#include "StretchCache.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>

namespace deejai::media
{
// About 21 stereo songs of 4 minutes, close to 1 h 25 of music. The arithmetic is in media/README.md.
inline constexpr std::uint64_t kStretchCacheLimit = 2'000'000'000;

// Keeps the songs of one open project that play at another speed ready to be heard (RF-17). It reads which songs and
// speeds the clips have, prepares in the background the ones that play first, and holds their files until they were
// heard.
//
// It holds the songs that are playing and the ones after them, in the order they are heard, for as long as they fit in
// the limit. The ones playing and the next two are held even if they do not fit. What was already heard is let go, and
// prepared again if the position goes back.
//
// Message thread only. Create one per project, after the project opens, and destroy it before the project is replaced
// and before the manager: that stops its preparations. The engine that uses find() goes first.
class ProjectStretches final
{
  public:
    struct Options
    {
        std::filesystem::path projectDirectory;
        // Only for these files. Anyone may delete it at any time.
        std::filesystem::path cacheDirectory;
        std::uint64_t maxCacheBytes = kStretchCacheLimit;
        // find() has new answers for the same project: apply it to the engine again. At most once in each update(), for
        // all the songs that became ready or were let go since the last one.
        std::function<void()> onChange;
        // Tests replace it to stop a preparation halfway. Runs on the thread of the job.
        std::function<StretchCacheResult(const StretchCacheOptions &)> stretch = prepareStretchedWav;
    };

    ProjectStretches(JobManager &jobs, const CommandBus &bus, Options options);
    ~ProjectStretches();

    ProjectStretches(const ProjectStretches &) = delete;
    ProjectStretches &operator=(const ProjectStretches &) = delete;

    // Everything is decided here. Call it a few times per second, playing or not, with the next sample to be heard. A
    // speed is only prepared when two calls in a row find it in the project, so dragging it starts nothing.
    void update(std::int64_t sample);

    // For PlaybackEngine::FindStretched. Answers from memory, and nothing while the song is not ready.
    std::shared_ptr<const CachedStretch> find(const Id &mediaId, double speed) const;

    // For JobManager::Options. Someone asking is the only way to try again a song that failed or was cancelled, while
    // it stays in the project.
    JobManager::Preparation prepare(const StretchJob &request);
    void jobChanged(const JobStatus &status);
};
} // namespace deejai::media
