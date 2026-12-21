#pragma once
#include "CommandBus.h"
#include "PlaybackEngine.h"
#include "Transport.h"
#include <memory>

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
    PlaybackSession(CommandBus &, PlaybackEngine::ResolvePath);
    // Uses the given manager, for example a simulated device in tests.
    PlaybackSession(CommandBus &, PlaybackEngine::ResolvePath, std::unique_ptr<juce::AudioDeviceManager>);
    ~PlaybackSession() override;

    std::optional<CommandError> play() override;
    std::optional<CommandError> pause() override;
    std::optional<CommandError> stop() override;
    std::optional<CommandError> seek(std::int64_t sample) override;
    Status status() const override;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace deejai
