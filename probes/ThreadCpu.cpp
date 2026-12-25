#include "ThreadCpu.h"
#include <algorithm>
#include <chrono>
#include <utility>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <pthread.h>
#include <time.h>
#endif

#ifdef _WIN32
ThreadCpu::ThreadCpu(ThreadCpu &&other) noexcept : handle(std::exchange(other.handle, nullptr))
{
}

ThreadCpu &ThreadCpu::operator=(ThreadCpu &&other) noexcept
{
    std::swap(handle, other.handle);
    return *this;
}

ThreadCpu::~ThreadCpu()
{
    if (handle)
        CloseHandle(handle);
}

ThreadCpu ThreadCpu::ofCurrentThread() noexcept
{
    ThreadCpu cpu;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &cpu.handle,
                         THREAD_QUERY_LIMITED_INFORMATION, FALSE, 0))
        cpu.handle = nullptr;
    return cpu;
}

std::uint64_t ThreadCpu::ticks() const noexcept
{
    ULONG64 cycles = 0;
    return handle && QueryThreadCycleTime(handle, &cycles) ? cycles : 0;
}

std::uint64_t ThreadCpu::currentTicks() noexcept
{
    ULONG64 cycles = 0;
    QueryThreadCycleTime(GetCurrentThread(), &cycles);
    return cycles;
}

const char *ThreadCpu::unit() noexcept
{
    return "cycles";
}

double ThreadCpu::ticksPerMs()
{
    static const double rate = [] {
        using Clock = std::chrono::steady_clock;
        double best = 1.0;
        // Losing the CPU only lowers the rate, so the highest of several short tries is the right one.
        for (int i = 0; i < 10; ++i)
        {
            const auto start = Clock::now();
            const auto before = currentTicks();
            while (Clock::now() - start < std::chrono::milliseconds(2))
            {
            }
            const auto used = static_cast<double>(currentTicks() - before);
            best = std::max(best, used / std::chrono::duration<double, std::milli>(Clock::now() - start).count());
        }
        return best;
    }();
    return rate;
}
#else
namespace
{
std::uint64_t read(clockid_t clock) noexcept
{
    timespec time{};
    if (clock_gettime(clock, &time) != 0)
        return 0;
    return static_cast<std::uint64_t>(time.tv_sec) * 1'000'000'000u + static_cast<std::uint64_t>(time.tv_nsec);
}
} // namespace

ThreadCpu::ThreadCpu(ThreadCpu &&other) noexcept = default;
ThreadCpu &ThreadCpu::operator=(ThreadCpu &&other) noexcept = default;
ThreadCpu::~ThreadCpu() = default;

ThreadCpu ThreadCpu::ofCurrentThread() noexcept
{
    ThreadCpu cpu;
    cpu.valid = pthread_getcpuclockid(pthread_self(), &cpu.clock) == 0;
    return cpu;
}

std::uint64_t ThreadCpu::ticks() const noexcept
{
    return valid ? read(clock) : 0;
}

std::uint64_t ThreadCpu::currentTicks() noexcept
{
    return read(CLOCK_THREAD_CPUTIME_ID);
}

const char *ThreadCpu::unit() noexcept
{
    return "ns";
}

double ThreadCpu::ticksPerMs()
{
    return 1e6;
}
#endif
