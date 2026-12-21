#pragma once
#include <memory>

namespace juce
{
class AudioDeviceManager;
}

namespace deejai
{
class PlaybackEngine;

// Message thread only. Apply the project first. Both objects must outlive the output.
// The manager is dedicated to this output. Destroy the output before changing projects.
class AudioOutput
{
  public:
    AudioOutput(PlaybackEngine &, juce::AudioDeviceManager &);
    ~AudioOutput();
    bool openDefault();
    // True while a device is attached and running. It reopens on its own after a device appears.
    bool isOpen() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace deejai
