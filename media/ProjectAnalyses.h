#pragma once

#include "AudioAnalysis.h"
#include "JobManager.h"
#include "ProjectFolder.h"
#include "ProjectSpectra.h"
#include "SongAnalyses.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <vector>

namespace deejai::media
{
// Analyzes the songs of one open project in the background and remembers the results while it is open. Starts by itself
// with the songs that the project already has and with each one imported afterwards. Results already in the project's
// cache come back without running the model.
//
// Message thread only. Create one per project, after the project opens, and destroy it before the project is replaced
// and before the manager: that stops its analyses.
class ProjectAnalyses final : public SongAnalyses
{
  public:
    using Analyze = std::function<AnalyzeResult(const AnalyzeOptions &)>;

    // Tests replace `analyze` to choose when each analysis ends. Runs on the thread of the job.
    ProjectAnalyses(JobManager &jobs, const CommandBus &bus, const ProjectFolder &files,
                    std::filesystem::path modelPath, Analyze analyze = analyzeAudio);
    ~ProjectAnalyses() override;

    ProjectAnalyses(const ProjectAnalyses &) = delete;
    ProjectAnalyses &operator=(const ProjectAnalyses &) = delete;

    // For JobManager::Options. An analysis that someone asks for goes ahead of the automatic ones, and always checks
    // the file again.
    JobManager::Preparation prepare(const AnalyzeJob &request);
    void jobChanged(const JobStatus &status);
    // What plays first is analyzed first (RF-30). Call it a few times per second, playing or not, with the next sample
    // to be heard. The analysis of a song that plays later gives way to the one of the next change of songs, once two
    // calls in a row find the same next song, so moving songs around quickly throws no work away.
    void update(std::int64_t sample);

    Status read(const Id &mediaId, const std::optional<Range> &range) const override;
    Spectrum readSpectrum(const Id &mediaId, const Range &range) override;
    // All of it, for whoever builds the changes between songs. Nothing until it is ready.
    std::shared_ptr<const AudioAnalysis> find(const Id &mediaId) const;

  private:
    struct Song
    {
        // The latest analysis asked for, while it is not finished. Its job writes to `found` before it ends.
        Id jobId;
        std::shared_ptr<AudioAnalysis> found;
        // How the last finished one ended.
        std::shared_ptr<const AudioAnalysis> analysis;
        std::optional<JobError> error;
        // Someone asked for it, and it is not finished.
        bool asked = false;
    };
    // A song of the queue. One that is not in the mix yet comes after all that is.
    struct Place
    {
        Id mediaId;
        std::int64_t start = std::numeric_limits<std::int64_t>::max(), end = start;
    };

    void readQueue();

    JobDefinition define(const MediaItem &media, bool automatic);

    JobManager &jobs_;
    const CommandBus &bus_;
    const ProjectFolder files_;
    const std::filesystem::path modelPath_;
    const Analyze analyze_;
    std::map<Id, Song> songs_;
    // The queue of the project, and the revision that it was made from.
    std::vector<Place> queue_;
    std::optional<std::uint64_t> revision_;
    // The songs of now and the next one, at the last update().
    std::vector<Id> needed_;
    ProjectSpectra spectra_;
};

namespace detail
{
SongAnalyses::Summary summarize(const AudioAnalysis &analysis);
}
} // namespace deejai::media
