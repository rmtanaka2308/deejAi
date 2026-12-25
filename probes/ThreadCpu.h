#pragma once
// CPU time given to one thread: cycles on Windows, nanoseconds on Linux.
#include <cstdint>

class ThreadCpu
{
  public:
    ThreadCpu() = default;
    ThreadCpu(ThreadCpu &&other) noexcept;
    ThreadCpu &operator=(ThreadCpu &&other) noexcept;
    ~ThreadCpu();

    // Lets other threads read the clock of the caller.
    static ThreadCpu ofCurrentThread() noexcept;
    // Windows may not count yet what a thread still running has used since it was last switched in.
    std::uint64_t ticks() const noexcept;

    static std::uint64_t currentTicks() noexcept;
    static const char *unit() noexcept;
    // Measured on the first call, which takes about 20 ms. Never call it first from the audio thread.
    static double ticksPerMs();

  private:
#ifdef _WIN32
    void *handle = nullptr;
#else
    int clock = 0;
    bool valid = false;
#endif
};
