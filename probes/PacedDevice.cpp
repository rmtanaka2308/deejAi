#include "PacedDevice.h"
#include <atomic>
#include <cstdint>
#include <thread>
#include <utility>
#if JUCE_WINDOWS
#define NOMINMAX
#include <windows.h>
#else
#include <pthread.h>
#include <sched.h>
#endif

namespace
{
using Clock = BlockTiming::Clock;

#if JUCE_WINDOWS
// What WASAPI asks for in the app. Loaded by hand, so a system without it still runs the probe.
class AudioPriority
{
  public:
    explicit AudioPriority(const std::wstring &libraryName)
        : library(LoadLibraryExW(libraryName.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32))
    {
        if (library)
        {
            const auto set = reinterpret_cast<HANDLE(WINAPI *)(LPCWSTR, LPDWORD)>(
                GetProcAddress(library, "AvSetMmThreadCharacteristicsW"));
            revert =
                reinterpret_cast<BOOL(WINAPI *)(HANDLE)>(GetProcAddress(library, "AvRevertMmThreadCharacteristics"));
            DWORD task = 0;
            if (set && revert)
                handle = set(L"Pro Audio", &task);
        }
        if (!handle)
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    }
    ~AudioPriority()
    {
        if (handle)
            revert(handle);
        if (library)
            FreeLibrary(library);
    }
    AudioPriority(const AudioPriority &) = delete;
    AudioPriority &operator=(const AudioPriority &) = delete;
    bool active() const noexcept
    {
        return handle != nullptr;
    }

  private:
    HMODULE library = nullptr;
    BOOL(WINAPI *revert)(HANDLE) = nullptr;
    HANDLE handle = nullptr;
};

class WaitTimer
{
  public:
    ~WaitTimer()
    {
        if (timer)
            CloseHandle(timer);
    }
    void wait(std::chrono::nanoseconds time)
    {
        LARGE_INTEGER due;
        due.QuadPart = -time.count() / 100;
        if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE))
            WaitForSingleObject(timer, INFINITE);
    }

  private:
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
};
#else
class AudioPriority
{
  public:
    explicit AudioPriority(const std::wstring &)
    {
        sched_param param{};
        param.sched_priority = sched_get_priority_max(SCHED_RR) - 1;
        granted = pthread_setschedparam(pthread_self(), SCHED_RR, &param) == 0;
    }
    bool active() const noexcept
    {
        return granted;
    }

  private:
    bool granted = false;
};

struct WaitTimer
{
    void wait(std::chrono::nanoseconds time)
    {
        std::this_thread::sleep_for(time);
    }
};
#endif
} // namespace

struct PacedDevice::State
{
    PacedDeviceOptions options;
    Callback callback;
    std::atomic<bool> stop{false};
    std::atomic<bool> priorityActive{false};
    std::thread thread;

    void run()
    {
        std::unique_ptr<AudioPriority> priority;
        if (options.audioPriority)
            priority = std::make_unique<AudioPriority>(options.priorityLibrary);
        priorityActive = priority && priority->active();

        WaitTimer timer;
        const auto period =
            std::chrono::nanoseconds(static_cast<std::int64_t>(1e9 * options.blockSize / options.sampleRate));
        juce::AudioBuffer<float> buffer(2, options.blockSize);
        juce::MidiBuffer midi;
        BlockTiming timing;
        timing.due = Clock::now() + period;
        while (!stop)
        {
            // The timer can be late by a fraction of a millisecond, so the end of the wait is a spin.
            const auto wait = timing.due - Clock::now() - std::chrono::microseconds(700);
            if (wait.count() > 0)
                timer.wait(std::chrono::duration_cast<std::chrono::nanoseconds>(wait));
            while (Clock::now() < timing.due)
                std::this_thread::yield();

            if (options.beforeStart)
                options.beforeStart();
            buffer.clear();
            midi.clear();
            timing.start = Clock::now();
            callback(buffer, midi, timing);

            // Periods already over are lost. A late start then always comes from this thread waking up late,
            // never from the block before it.
            timing.due += period;
            timing.missedPeriods = 0;
            for (const auto now = Clock::now(); timing.due < now; timing.due += period)
                ++timing.missedPeriods;
        }
    }
};

PacedDevice::PacedDevice(PacedDeviceOptions options, Callback callback) : state(std::make_unique<State>())
{
    state->options = std::move(options);
    state->callback = std::move(callback);
    state->thread = std::thread([s = state.get()] { s->run(); });
}

PacedDevice::~PacedDevice()
{
    state->stop = true;
    state->thread.join();
}

bool PacedDevice::audioPriorityActive() const noexcept
{
    return state->priorityActive;
}
