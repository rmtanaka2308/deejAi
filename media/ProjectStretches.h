#pragma once

#include "ClipTime.h"
#include "JobManager.h"
#include "ProjectFolder.h"
#include "StretchCache.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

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
        ProjectFolder projectDirectory;
        // Only for these files. Anyone may delete it at any time. When empty, it is the one of the project, wherever
        // the project goes.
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
    // speed is only prepared when two calls in a row find it in the project, so dragging it starts nothing. While songs
    // of the queue are being read or analyzed, their order and their speeds may still change, so only the ones that
    // play soon are prepared. The file of the next change waits for no other: one that is halfway gives way and starts
    // over, once at most.
    void update(std::int64_t sample);

    // For PlaybackEngine::FindStretched. Answers from memory, and nothing while the song is not ready.
    std::shared_ptr<const CachedStretch> find(const Id &mediaId, double speed) const;

    // For JobManager::Options. Someone asking is the only way to try again a song that failed or was cancelled, while
    // it stays in the project. For a song that is already on its way, the answer is the job that prepares it.
    JobManager::Preparation prepare(const StretchJob &request);
    void jobChanged(const JobStatus &status);

  private:
    using Song = std::pair<Id, double>;
    using File = std::shared_ptr<const CachedStretch>;
    // A song at a speed that some clip of the project has.
    struct Entry
    {
        std::filesystem::path wav;
        // At most: a mono song takes half of it.
        std::uint64_t bytes = 0;
        // Where the clips play it, in samples of the project.
        std::vector<HeardRange> places;
        // An update() before this one already found it in the project.
        bool settled = false;
        // The preparation that is not finished. Its job writes to `found` before it ends.
        Id jobId;
        bool running = false;
        // It already stopped once for another song, so it does not stop again until there is a file. Not even in a new
        // job, when it left the cache's turn and came back.
        bool gaveWay = false;
        // Someone cancelled it, and it did not stop yet.
        bool stopping = false;
        std::shared_ptr<File> found;
        // What find() answers.
        File file;
        // The last preparation failed or was cancelled by someone.
        bool gaveUp = false;
        // How many times in a row update() did not find it in the project.
        int absent = 0;

        // Where the first clip that was not heard to its end starts. Nothing when all of them were.
        std::optional<std::int64_t> nextStart(std::int64_t sample) const;
    };

    void readProject();
    void letGoOfAbsent(const std::vector<Song> &hold);
    bool isOrderSettled();
    std::vector<Song> songsToHold(std::int64_t sample) const;
    JobDefinition define(const Song &song, Entry &entry, bool automatic);
    void cancel(Entry &entry);

    JobManager &jobs_;
    const CommandBus &bus_;
    const Options options_;
    // The revision of the project that songs_ was made from.
    std::optional<std::uint64_t> revision_;
    int sampleRate_ = 0;
    bool hasQueue_ = false;
    // How many times in a row update() found no song being read or analyzed.
    int calm_ = 0;
    // The songs of now and the next one, at the last update().
    std::vector<Song> needed_;
    std::map<Song, Entry> songs_;
    // Which file is the next one to be checked on the disk.
    std::size_t checks_ = 0;
    // The engine does not know the latest answers of find() yet.
    bool changed_ = false;
};
} // namespace deejai::media
