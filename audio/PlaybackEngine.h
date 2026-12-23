#pragma once
#include "ProjectModel.h"
#include <array>
#include <filesystem>
#include <functional>
#include <memory>

namespace deejai
{
enum class MediaStatus
{
    unknown,
    ready,
    missing,
    unreadable,
    wrongRate
};

class PlaybackEngine
{
  public:
    using ResolvePath = std::function<std::filesystem::path(const std::string &)>;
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

    explicit PlaybackEngine(ResolvePath, int blockSize = 256);
    ~PlaybackEngine();

    // Message thread only. Stop audio callbacks before prepare(), ~PlaybackEngine(),
    // switching project or sample rate, or recovering after apply() throws.
    void apply(const ProjectSnapshot &, const std::vector<Id> &replacedMedia = {});
    MediaStatus mediaStatus(const Id &) const;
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
