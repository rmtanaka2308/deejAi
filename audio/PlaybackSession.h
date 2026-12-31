#pragma once
#include "CommandBus.h"
#include "CueOutput.h"
#include "PlaybackEngine.h"
#include "Transport.h"
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace juce
{
class AudioDeviceManager;
}

namespace deejai
{
// Keeps a PlaybackEngine in step with the bus and plays it through the default output.
// Message thread only. The bus must outlive the session, and the project must not be
// replaced while the session exists.
class PlaybackSession final : public Transport
{
  public:
    // Uses the system's sound devices.
    PlaybackSession(CommandBus &, PlaybackEngine::ResolvePath, PlaybackEngine::FindStretched = {});
    // Uses the given manager, for example a simulated device in tests.
    PlaybackSession(CommandBus &, PlaybackEngine::ResolvePath, std::unique_ptr<juce::AudioDeviceManager>,
                    PlaybackEngine::FindStretched = {});
    ~PlaybackSession() override;

    // Call it when FindStretched has other answers for the same project. Each new file takes the message thread for
    // tens of milliseconds, so call it once for all that became ready together.
    void stretchedChanged();
    // Call it once before destroying this while the app stays open, or the sound ends with a click. Pauses for good,
    // and calls back on the message thread when all that is left in the device is silence, or after a second if the
    // device does not get there. Without a device, it calls back before returning. The callback may destroy this
    // object.
    void fadeOut(std::function<void()> done);

    // How loud the person hears it, from kMinVolumeDb (silence) to 0 dB. It belongs to the app: the project, its undo
    // and what it renders stay the same. It lasts as long as this object, whatever happens to the engine or the device.
    void setVolume(double volumeDb, bool muted);

    // Lists available output device names from the audio backend.
    std::vector<std::string> outputDevices() const;
    // Configured main output device name, or "" when following the system default.
    std::string mainOutputDevice() const;
    // Selects the main output device ("" = system default) and reopens cleanly.
    bool setMainOutputDevice(const std::string &name);

    // Independent headphone (Cue) output attached to the main output's lock-free mirror tap.
    CueOutput &cue();
    const CueOutput &cue() const;

    // Media items whose source file is currently missing or unreadable according to the engine.
    // Empty optional while the engine has not loaded a snapshot yet (e.g. after apply() threw). Message thread only.
    std::optional<std::vector<Id>> missingMedia() const;
    // Called on the message thread whenever missingMedia() changes after an engine update, seek, or play.
    void setOnMissingMediaChanged(std::function<void()> callback);

    std::optional<CommandError> play() override;
    std::optional<CommandError> pause() override;
    std::optional<CommandError> stop() override;
    std::optional<CommandError> seek(std::int64_t sample) override;
    Status status() const override;

  private:
    friend struct PlaybackSessionTestAccess;
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace deejai
