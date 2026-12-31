#pragma once
#include "AudioOutput.h"
#include <filesystem>
#include <memory>
#include <string>

namespace juce
{
class AudioDeviceManager;
}

namespace deejai
{
enum class CueIdleMode
{
    Mirror,
    Silent
};

struct CueStatus
{
    bool playing = false;
    std::string songId;
    std::string kind;
    std::string label;
    double startSeconds = 0.0;
    double endSeconds = 0.0;
    double positionSeconds = 0.0;
};

// Independent headphone (Cue) audio output using its own JUCE AudioDeviceManager.
// Message thread only for setup/control; audio callback is strictly lock-free and allocation-free (RNF-02).
class CueOutput
{
  public:
    explicit CueOutput(AudioMirrorTap *mirrorTap = nullptr);
    // Uses the given manager, for example a simulated device in tests.
    CueOutput(std::unique_ptr<juce::AudioDeviceManager> manager, AudioMirrorTap *mirrorTap = nullptr);
    ~CueOutput();

    CueOutput(const CueOutput &) = delete;
    CueOutput &operator=(const CueOutput &) = delete;

    // Attaches or detaches the main output's lock-free mirror tap. Message thread only.
    void setMirrorTap(AudioMirrorTap *tap);

    // "" disables/closes the cue device; otherwise opens the named output device.
    bool setDevice(const std::string &name);
    // Configured cue device name, or "" when disabled.
    std::string currentDevice() const;
    // True while a cue audio device (dedicated or temporary default) is open and running.
    bool isOpen() const;

    // Controls what plays on the cue device when no preview slice is active.
    void setIdleMode(CueIdleMode mode);
    CueIdleMode idleMode() const;

    // Linear gain in [0, 1], smoothed on the audio thread.
    void setGain(float gain);
    float gain() const;

    // Decodes the requested file slice off the audio thread and plays it lock-free.
    // If no dedicated cue device is configured (""), temporarily opens the system default device until stop() or end.
    bool playFileSlice(const std::filesystem::path &path, double startSeconds, double endSeconds,
                       const std::string &songId, const std::string &kind, const std::string &label);

    // Stops preview playback with a short fade-out (or closes the temporary default device) and returns to idle mode.
    void stop();

    CueStatus status() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace deejai
