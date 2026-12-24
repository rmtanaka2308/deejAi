#include "ThreadPriority.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__linux__)
#include <sys/resource.h>
#endif

namespace deejai
{
void lowerThreadPriority() noexcept
{
    // Best effort: without it the work only competes more.
#if defined(_WIN32)
    ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#elif defined(__linux__)
    // On Linux the nice value belongs to each thread, and the threads that it creates inherit it.
    ::setpriority(PRIO_PROCESS, 0, 10);
#endif
}

BackgroundDisk::BackgroundDisk() noexcept
{
#if defined(_WIN32)
    ::SetThreadPriority(::GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
#endif
}

BackgroundDisk::~BackgroundDisk()
{
#if defined(_WIN32)
    ::SetThreadPriority(::GetCurrentThread(), THREAD_MODE_BACKGROUND_END);
#endif
}
} // namespace deejai
