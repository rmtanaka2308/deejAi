#pragma once
#include "MasterLimiter.h"
#include "PlaybackEngine.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <utility>

namespace deejai
{
class PlaybackTransport
{
    using State = PlaybackEngine::State;
    using Position = PlaybackEngine::Position;
    // 39 sample bits cover 48 hours at 192 kHz. The low bits distinguish runs
    // even when pause and resume at the same sample both happen inside one block.
    static constexpr int sampleShift = 24;
    static constexpr std::int64_t stateMask = 3, pending = 4, suspended = 8;
    static constexpr std::int64_t runMask = (1 << sampleShift) - 16;
    static_assert(std::atomic<std::int64_t>::is_always_lock_free);
    std::atomic<std::int64_t> cursor{0};
    static_assert(std::atomic<int>::is_always_lock_free);
    std::atomic<int> outputLatency{0};
    // Message thread only. The queue may still contain audio from a previous seek.
    std::int64_t runStart = 0;

  public:
    enum class Pass
    {
        silent,
        continuous,
        restarted
    };

  private:
    // Audio thread only after prepare. Workers read the attack envelope during graph processing.
    // The graph runs ahead of the output to feed the limiter, so each side keeps its own count.
    std::int64_t before = 0, start = -1, nextOutput = -1, nextGraph = -1;
    Pass pass = Pass::silent;
    int length = 1, attack = 1, decay = 1;
    float last[2]{}, tail[2]{}, kept[2]{};
    // True peaks of what was just heard. They limit how sharply a new sound may start.
    static constexpr int memory = 12;
    float recent[2][memory]{};
    bool rounded[2]{};

    void cut() noexcept
    {
        decay = 0;
        std::copy_n(last, 2, tail);
        std::fill_n(kept, 2, 1.0f);
    }

    // A sharp step makes the wave overshoot by about a tenth of its height on both sides,
    // including the side that was already heard. The step is unknown until the attack is
    // over, so assume the worst: the tail gives way at once to a full attack of opposite sign.
    bool rings(int ch, float attackPeak) const noexcept
    {
        constexpr float overshoot = 0.1f;
        const float old = std::abs(last[ch]), loudest = *std::max_element(recent[ch], recent[ch] + memory);
        return loudest + overshoot * (MasterLimiter::ceiling + old) > MasterLimiter::ceiling ||
               attackPeak + overshoot * old > MasterLimiter::ceiling;
    }

    // Spreads such an attack over a quarter of a millisecond. Any other starts intact.
    static float rise(int age) noexcept
    {
        return age < memory ? 0.5f - 0.5f * std::cos(3.14159265f * (age + 0.5f) / memory) : 1.0f;
    }

  public:
    Position position() const noexcept
    {
        const auto value = cursor.load();
        return {value >> sampleShift, static_cast<State>(value & stateMask)};
    }

    void request(std::int64_t sample, State state) noexcept
    {
        runStart = sample;
        cursor.store((sample << sampleShift) | (cursor.load() & runMask) | pending | static_cast<int>(state));
    }

    void resume(std::int64_t sample) noexcept
    {
        runStart = sample;
        const auto run = (cursor.load() + 16) & runMask;
        cursor.store((sample << sampleShift) | run | pending | static_cast<int>(State::playing));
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
            const auto paused =
                (heard << sampleShift) | (current & (runMask | pending | suspended)) | static_cast<int>(State::paused);
            if (cursor.compare_exchange_weak(current, paused))
                return;
        }
    }

    void prepare(int rate) noexcept
    {
        setOutputLatency(0);
        length = rate / 250;
        attack = decay = length;
        nextOutput = nextGraph = -1;
        std::fill_n(last, 2, 0.0f);
        for (auto &channel : recent)
            std::fill_n(channel, memory, 0.0f);
    }

    void begin() noexcept
    {
        start = -1;
        pass = Pass::silent;
    }

    // True from the moment a start or a jump is requested until its first block goes out.
    bool jumping() const noexcept
    {
        constexpr auto requested = pending | static_cast<std::int64_t>(State::playing);
        return (cursor.load() & (pending | stateMask)) == requested;
    }

    void started(std::int64_t sample) noexcept
    {
        // Tracktion can consume a seek after begin() and before dispatching the graph.
        before = cursor.load();
        // A seek may land exactly where the graph already is, still ahead of the output.
        const bool requested = (before & pending) && (before >> sampleShift) == sample;
        if (sample == nextGraph && !requested)
        {
            pass = Pass::continuous;
            if (start < 0)
                start = nextOutput;
            return;
        }
        pass = Pass::restarted;
        start = nextGraph = sample;
        attack = 0;
        cut();
    }

    // After each graph pass. Several passes may feed the same finish().
    Pass rendered(int frames) noexcept
    {
        const auto result = std::exchange(pass, Pass::silent);
        if (result == Pass::silent)
        {
            start = -1;
            return result;
        }
        nextGraph += frames;
        attack = std::min(length, attack + frames);
        return result;
    }

    bool starting() const noexcept
    {
        return attack == 0;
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
        for (int i = 0; i < std::min(frames, length - attack); ++i)
            data[i] *= float(attack + i) / length;
        if (history && frames >= 2)
            data[0] += impulse;
    }

    // peaks holds the true peak of the new sound around each frame. Returns whether that sound
    // went out. Otherwise only the old tail did.
    bool finish(float *const *channels, int frames, const float *const *peaks = nullptr) noexcept
    {
        if (start >= 0)
        {
            const auto playing = (before & runMask) | static_cast<int>(State::playing);
            constexpr auto activeMask = runMask | suspended | stateMask;
            auto current = before;
            if ((before & activeMask) == playing)
            {
                if (!(before & pending) || (before >> sampleShift) == start)
                    cursor.compare_exchange_strong(current, ((start + frames) << sampleShift) | playing);
                else
                    current = cursor.load();
            }
            // The head may have stopped after dispatch. Discard its silent block
            // even if a new run has already started by the time the graph returns.
            if ((current & activeMask) != playing)
                start = -1;
        }
        if (start < 0)
        {
            if (nextOutput >= 0)
                cut();
            nextOutput = nextGraph = -1;
        }
        else
            nextOutput = start + frames;
        for (int ch = 0; ch < 2; ++ch)
        {
            auto *data = channels[ch];
            const auto *peak = start < 0 ? nullptr : peaks ? peaks[ch] : nullptr;
            if (start < 0)
                std::fill_n(data, frames, 0.0f);
            const float size = std::abs(tail[ch]);
            if (decay == 0)
                rounded[ch] = peak && rings(ch, peak[0]);
            for (int i = 0; i < std::min(frames, length - decay); ++i)
            {
                const int age = decay + i;
                if (peak)
                {
                    float level = peak[i];
                    if (rounded[ch] && age < memory)
                    {
                        data[i] *= rise(age);
                        // The peak also covers the way to the next frame.
                        level *= rise(age + 1);
                    }
                    // Under the ceiling there is room for one of them. The new sound has
                    // priority, and a tail that gave way does not come back.
                    const float room = std::max(0.0f, MasterLimiter::ceiling - level);
                    if (size * kept[ch] > room)
                        kept[ch] = room / size;
                }
                data[i] += tail[ch] * std::min(kept[ch], 1.0f - float(age) / length);
            }
            last[ch] = data[frames - 1];
            const int fresh = std::min(frames, memory);
            std::copy(recent[ch] + fresh, recent[ch] + memory, recent[ch]);
            for (int i = 0; i < fresh; ++i)
            {
                const int from = frames - fresh + i;
                recent[ch][memory - fresh + i] = std::max(std::abs(data[from]), peak ? peak[from] : 0.0f);
            }
        }
        decay = std::min(length, decay + frames);
        return start >= 0;
    }
};
} // namespace deejai
