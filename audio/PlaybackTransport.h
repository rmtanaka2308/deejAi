#pragma once
#include "PlaybackEngine.h"
#include <algorithm>
#include <atomic>
#include <cmath>

namespace deejai
{
class PlaybackTransport
{
    using State = PlaybackEngine::State;
    using Position = PlaybackEngine::Position;
    // A single CAS publishes a completed block without overwriting a newer command.
    // Even 48 hours at 192 kHz leaves ample space for state and the pending bit.
    static constexpr std::int64_t pending = 4;
    static_assert(std::atomic<std::int64_t>::is_always_lock_free);
    std::atomic<std::int64_t> cursor{0};

    // Audio thread only after prepare. Workers read the envelope during graph processing.
    std::int64_t before = 0, start = -1, expected = -1;
    int length = 1, offset = 1;
    float last[2]{}, tail[2]{};

    void transition() noexcept
    {
        offset = 0;
        std::copy_n(last, 2, tail);
    }

  public:
    Position position() const noexcept
    {
        const auto value = cursor.load();
        return {value >> 3, static_cast<State>(value & 3)};
    }

    void request(std::int64_t sample, State state) noexcept
    {
        cursor.store((sample << 3) | pending | static_cast<int>(state));
    }

    void pause() noexcept
    {
        auto current = cursor.load();
        // The device may complete one more block as the message thread stops it.
        while (!cursor.compare_exchange_weak(current, (current & ~std::int64_t{3}) | static_cast<int>(State::paused)))
        {
        }
    }

    void prepare(int rate) noexcept
    {
        length = rate / 250;
        offset = length;
        expected = -1;
        std::fill_n(last, 2, 0.0f);
    }

    void begin() noexcept
    {
        start = -1;
    }

    void started(std::int64_t sample) noexcept
    {
        // Tracktion can consume a seek after begin() and before dispatching the graph.
        before = cursor.load();
        start = sample;
        if (sample != expected)
            transition();
    }

    bool starting() const noexcept
    {
        return offset == 0;
    }

    void fadeIn(float *data, int frames, const float *history) const noexcept
    {
        // Estimate the background under an isolated impulse from its neighbours.
        // Require four times the local variation to reject normal waveform curvature.
        float impulse = 0;
        if (history && frames >= 2)
        {
            const float residual = data[0] - (history[1] + data[1]) * 0.5f;
            const float variation = std::max(std::abs(history[1] - history[0]), std::abs(data[1] - history[1]));
            if (std::abs(residual) > 4 * variation)
                impulse = residual;
        }
        for (int i = 0; i < std::min(frames, length - offset); ++i)
            data[i] *= float(offset + i) / length;
        if (history && frames >= 2)
            data[0] += impulse;
    }

    void finish(float **channels, int frames) noexcept
    {
        if (start >= 0)
        {
            if ((before & 3) == static_cast<int>(State::playing) && (!(before & pending) || (before >> 3) == start))
                cursor.compare_exchange_strong(before, ((start + frames) << 3) | static_cast<int>(State::playing));
            // A pause that won the race owns the first sample of this block.
            // Do not play it now and repeat it on resume.
            if ((before & 3) != static_cast<int>(State::playing))
                start = -1;
        }
        if (start < 0 && expected >= 0)
            transition();
        expected = start < 0 ? -1 : start + frames;
        for (int ch = 0; ch < 2; ++ch)
        {
            auto *data = channels[ch];
            if (start < 0)
                std::fill_n(data, frames, 0.0f);
            for (int i = 0; i < std::min(frames, length - offset); ++i)
                data[i] += tail[ch] * (1.0f - float(offset + i) / length);
            last[ch] = data[frames - 1];
        }
        offset = std::min(length, offset + frames);
    }
};
} // namespace deejai
