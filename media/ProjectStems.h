#pragma once

#include "JobManager.h"
#include "ProjectFolder.h"
#include "StemCache.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>

namespace deejai::media
{
// About 110 stereo songs of 4 minutes, at the 45 MB each that ADR 0015 measured. ProjectStems holds what it prepared
// while the project is open, and what is held never leaves. So the folder can pass the limit by what was asked for
// since the project opened, and only goes back to it with the first separation after the project opens again.
inline constexpr std::uint64_t kStemCacheLimit = 5'000'000'000;

// What the job says when the computer has too little memory. No ErrorCode stands for that, so it is an InternalError,
// and the message is what tells it from the errors that the person can do nothing about.
inline constexpr auto kNoMemoryToSeparate =
    "Faltou memória para separar a voz e os instrumentos. Feche outros programas e tente de novo.";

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
        // Without one, every song is refused.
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
    // its way, the answer is the job that separates it. A song that is ready does not wait for the others. Each part of
    // a song has a job of its own, and so does the whole song.
    JobManager::Preparation prepare(const StemJob &request);
    void jobChanged(const JobStatus &status);

    // The whole song. Answers from memory, and nothing while the song is not ready.
    std::shared_ptr<const CachedStems> find(const Id &mediaId) const;
    // What serves this request, which may have more of the song than the part that it asks for.
    std::shared_ptr<const CachedStems> find(const StemJob &request) const;

  private:
    using Stems = std::shared_ptr<const CachedStems>;
    struct Song
    {
        // The separation that is not finished. Its job writes to `found` before it ends.
        Id jobId;
        // Someone cancelled it, and it did not stop yet, or it is about to end.
        bool stopping = false;
        std::shared_ptr<Stems> found;
        // What find() answers.
        Stems stems;
    };

    // The WAVs of the songs whose separation is not finished. The job that runs reads it from its thread.
    struct Waiting
    {
        std::mutex mutex;
        std::map<StemJob, std::filesystem::path> songs;
    };

    JobManager &jobs_;
    const CommandBus &bus_;
    const Options options_;
    // By what was asked for, with the part as partOfSong() answers.
    std::map<StemJob, Song> songs_;
    const std::shared_ptr<Waiting> waiting_ = std::make_shared<Waiting>();
};
} // namespace deejai::media
