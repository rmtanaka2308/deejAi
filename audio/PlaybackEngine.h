#pragma once
#include "ProjectModel.h"
#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>

namespace deejai
{
enum class MediaStatus
{
    unknown,
    ready,
    missing,
    unreadable,
    wrongRate,
    // A stretched file with less audio than the whole song has at that speed.
    tooShort
};

// A song already stretched to another speed. The path never gets other audio later: another version of the song is
// another path.
struct StretchedFile
{
    std::filesystem::path path;
    // Says that the file is in use, whatever it points to. The engine keeps a copy until it has closed the file and
    // drops it on the message thread, never on an audio one.
    std::shared_ptr<const void> inUse;
};

class PlaybackEngine
{
  public:
    using ResolvePath = std::function<std::filesystem::path(const std::string &)>;
    // Where a song at a speed other than 1 is. Nothing, or an empty path, while it is not ready. apply() calls it for
    // every song and speed in the clips, so it must answer from memory.
    using FindStretched = std::function<std::optional<StretchedFile>(const Id &mediaId, double speed)>;
    // A song and a speed other than 1 that some clip uses. Only `ready` is heard.
    struct Stretched
    {
        Id mediaId;
        double speed;
        MediaStatus status;
    };
    using StereoBuffer = std::array<std::vector<float>, 2>;
    enum class State
    {
        stopped,
        playing,
        paused
    };
    struct Position
    {
        // Always in project samples, even when the output device changes rate.
        std::int64_t sample;
        State state;
    };

    // Files already missing at open normally wait for a replacement notification, so dragging a clip
    // does not repeatedly probe the disk. A session with a missing-file notice can opt in to retries.
    enum class MissingFiles
    {
        waitForNotification,
        retryOnEdit
    };
    explicit PlaybackEngine(ResolvePath, int blockSize = 256, FindStretched = {},
                            MissingFiles = MissingFiles::waitForNotification);
    ~PlaybackEngine();

    // Message thread only. Stop audio callbacks before prepare(), ~PlaybackEngine(),
    // switching project or sample rate, or recovering after apply() throws.
    // Call it again with the same project when a stretched file becomes ready.
    void apply(const ProjectSnapshot &, const std::vector<Id> &replacedMedia = {});
    MediaStatus mediaStatus(const Id &) const;
    // Ids of media items whose source file is currently missing or unreadable.
    std::vector<Id> missingMedia() const;
    // As of the last apply(), once for each song and speed.
    std::vector<Stretched> stretched() const;
    StereoBuffer render(std::int64_t startSample, int frames);
    void prepare();
    void play();
    void pause();
    void stop();
    void seek(std::int64_t sample);

    // Any thread. Next sample to be heard, with the limiter delay already discounted.
    Position position() const noexcept;
    int sampleRate() const noexcept;

    // Audio thread only. The two-argument form uses the prepared size and zero latency.
    void process(float *left, float *right) noexcept;
    // Pass the cached output latency in samples. Never query the device here.
    void process(float *left, float *right, int frames, int outputLatency) noexcept;

  private:
    friend struct PlaybackTestAccess;
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace deejai
