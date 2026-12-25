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
    // Waits for silence to reach the ear. Stop the engine first, call listenForSilence() once, and then ask isSilent()
    // until it says yes: from there on, closing the device cuts no sound. Without a device it is silent at once.
    void listenForSilence();
    bool isSilent() const;
    // The volume of this output, linear, from 0 (silence) to 1 (the sound of the project, untouched), which is also how
    // it starts. The sound gets there in about 20 ms. Without a device, the next one starts there at once.
    void setGain(float gain);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace deejai
