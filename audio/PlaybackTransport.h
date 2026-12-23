#pragma once
#include "MasterLimiter.h"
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
    // 39 sample bits cover 48 hours at 192 kHz. They hold the next sample for the graph, and the
    // delay bits how many before it are still inside the limiter. The run bits distinguish runs
    // even when pause and resume at the same sample both happen inside one block.
    static constexpr int sampleShift = 24, delayShift = 5, runShift = 11;
    static constexpr std::int64_t stateMask = 3, pending = 4, suspended = 8, posted = 16;
    static constexpr std::int64_t delayMask = (1 << runShift) - (1 << delayShift);
    static constexpr std::int64_t runMask = (1 << sampleShift) - (1 << runShift);
    static_assert(MasterLimiter::lookAhead <= delayMask >> delayShift);
    static_assert(std::atomic<std::int64_t>::is_always_lock_free);
    std::atomic<std::int64_t> cursor{0};
    static_assert(std::atomic<int>::is_always_lock_free);
    std::atomic<int> outputLatency{0};
    // Message thread only. The queue may still contain audio from a previous seek.
    std::int64_t runStart = 0;

    // Audio thread only after prepare. Workers read the envelope during graph processing.
    std::int64_t entered = 0, before = 0, start = -1, expected = -1;
    // First sample of the sound that is playing without a cut.
    std::int64_t origin = 0;
    // Whether Tracktion has already moved to the requested position.
    bool arrived = false;
    int length = 1, offset = 1;
    float last[2]{}, tail[2]{};

  public:
    // The next sample to be heard.
    Position position() const noexcept
    {
        const auto value = cursor.load();
        return {(value >> sampleShift) - ((value & delayMask) >> delayShift), static_cast<State>(value & stateMask)};
    }

    // The next sample for the graph. What came before it is heard even if playback stops now.
    std::int64_t next() const noexcept
    {
        return cursor.load() >> sampleShift;
    }

    void request(std::int64_t sample, State state) noexcept
    {
        runStart = sample;
        cursor.store((sample << sampleShift) | (cursor.load() & runMask) | pending | static_cast<int>(state));
    }

    // Call after Tracktion received the position of the last request().
    void confirmPosted() noexcept
    {
        auto current = cursor.load();
        while ((current & pending) && !cursor.compare_exchange_weak(current, current | posted))
        {
        }
    }

    // Tracktion must already have received the position.
    void resume(std::int64_t sample) noexcept
    {
        runStart = sample;
        const auto run = (cursor.load() + (1 << runShift)) & runMask;
        cursor.store((sample << sampleShift) | run | pending | posted | static_cast<int>(State::playing));
    }

    // The last seek was counted in samples of the old tempo, so it no longer limits a pause.
    void tempoChanged() noexcept
    {
        runStart = 0;
    }

    void suspendForMediaChange() noexcept
    {
        cursor.fetch_or(suspended);
    }

    void setOutputLatency(int samples) noexcept
    {
        outputLatency.store(std::max(0, samples), std::memory_order_relaxed);
    }

    void pause() noexcept
    {
        auto current = cursor.load();
        // The device may complete one more block as the message thread stops it.
        while ((current & stateMask) == static_cast<int>(State::playing))
        {
            const auto rendered = current >> sampleShift;
            const auto heard = (current & pending)
                                   ? rendered
                                   : std::max(runStart, rendered - outputLatency.load(std::memory_order_relaxed));
            // Without the limiter's delay, because what is inside it still goes out before the fade.
            const auto paused = (heard << sampleShift) | (current & (runMask | pending | posted | suspended)) |
                                static_cast<int>(State::paused);
            if (cursor.compare_exchange_weak(current, paused))
                return;
        }
    }

    void prepare(int rate) noexcept
    {
        setOutputLatency(0);
        length = rate / 250;
        offset = length;
        expected = -1;
        std::fill_n(last, 2, 0.0f);
    }

    void begin() noexcept
    {
        entered = cursor.load();
        start = -1;
    }

    void started(std::int64_t sample) noexcept
    {
        // Tracktion can consume a seek after begin() and before dispatching the graph.
        before = cursor.load();
        start = sample;
        const bool jumped = sample != expected;
        // Playback may reach the target by itself before Tracktion receives the request. Then
        // Tracktion still has to jump there, so arriving by chance does not count. Once the
        // request was posted before this block, Tracktion has consumed it by now.
        arrived = (jumped && sample == before >> sampleShift) || ((before & posted) && before == entered);
        if (jumped)
        {
            offset = 0;
            origin = sample;
        }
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

    // Adds the fading tail of the old sound after a cut. The limiter comes next, so it must hear
    // about the cut first. Tests of the transport alone leave it out.
    void finish(float *const *channels, int frames, MasterLimiter *limiter = nullptr) noexcept
    {
        if (start >= 0)
        {
            const auto playing = (before & runMask) | static_cast<int>(State::playing);
            constexpr auto activeMask = runMask | suspended | stateMask;
            auto current = before;
            if ((before & activeMask) == playing)
            {
                if (!(before & pending) || arrived)
                {
                    if (before & pending)
                        origin = before >> sampleShift;
                    const auto next = start + frames;
                    const auto delay = std::clamp<std::int64_t>(next - origin, 0, MasterLimiter::lookAhead);
                    // The message thread may only be confirming the same request. Any other change wins.
                    while (!cursor.compare_exchange_strong(current,
                                                           (next << sampleShift) | (delay << delayShift) | playing) &&
                           current == (before | posted))
                    {
                    }
                }
                else
                    current = cursor.load();
            }
            // The head may have stopped after dispatch. Discard its silent block
            // even if a new run has already started by the time the graph returns.
            if ((current & activeMask) != playing)
                start = -1;
        }
        if (start < 0 && expected >= 0)
            offset = 0;
        expected = start < 0 ? -1 : start + frames;
        if (offset == 0)
        {
            if (limiter)
                limiter->splice(length, tail);
            else
                std::copy_n(last, 2, tail);
        }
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
