#pragma once

#include "JobManager.h"
#include "ProjectFolder.h"
#include "SongAnalyses.h"
#include "Spectrum.h"

#include <deque>
#include <filesystem>
#include <map>
#include <memory>

namespace deejai::media
{
// Measures how strong the songs of one open project are in each bar of the Sala, one song at a time, and remembers it
// while the project is open. Starts by itself with each imported song. Those that the project already had wait until
// someone reads them, because opening a project must not read gigabytes of music.
//
// Message thread only. Destroy it, or call stop(), before the project is replaced and before the manager.
class ProjectSpectra final
{
  public:
    ProjectSpectra(JobManager &jobs, const CommandBus &bus, const ProjectFolder &files);
    ~ProjectSpectra();

    ProjectSpectra(const ProjectSpectra &) = delete;
    ProjectSpectra &operator=(const ProjectSpectra &) = delete;

    void jobChanged(const JobStatus &status);

    // A song without levels goes ahead of the others that wait, so asking again until they come is enough.
    SongAnalyses::Spectrum read(const Id &mediaId, const SongAnalyses::Range &range);

    // Nothing else starts after this.
    void stop();

  private:
    struct Running
    {
        Id jobId;
        Id mediaId;
        // Where the project was when the job got its paths.
        std::filesystem::path folder;
        // The job writes to it before it ends.
        std::shared_ptr<SpectrumLevels> found;
    };

    void startNext();
    JobDefinition define(const MediaItem &media);

    JobManager &jobs_;
    const CommandBus &bus_;
    const ProjectFolder files_;
    // One at a time, so that there is always a thread free for the next import.
    Running running_;
    std::deque<Id> waiting_;
    // Without levels when the song could not be measured, which is not tried again until the project opens again.
    std::map<Id, std::shared_ptr<const SpectrumLevels>> songs_;
};
} // namespace deejai::media
