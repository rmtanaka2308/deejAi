#pragma once
#include "Commands.h"
#include <cstdint>
#include <optional>

namespace deejai
{
// Playback controls for the session. They never change the project, so they bypass the
// CommandBus and the undo history. Message thread only.
class Transport
{
  public:
    enum class State
    {
        stopped,
        playing,
        paused
    };
    struct Status
    {
        State state = State::stopped;
        // Next project sample to play, or the audible resume point when paused.
        std::int64_t sample = 0;
        int sampleRate = 0;
        // False while there is no sound device. Playing is refused until one appears.
        bool outputReady = false;
    };

    virtual ~Transport() = default;
    virtual std::optional<CommandError> play() = 0;
    virtual void pause() = 0;
    virtual void stop() = 0;
    // Clamped to the engine's timeline. Keeps the current state.
    virtual void seek(std::int64_t sample) = 0;
    virtual Status status() const = 0;
};
} // namespace deejai
