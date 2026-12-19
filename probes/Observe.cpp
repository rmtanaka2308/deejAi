#include "Observe.h"
#include <juce_core/juce_core.h>
#include <cstdlib>
#include <new>
thread_local Counts* activeCounts = nullptr;
void* operator new(std::size_t n) {
    if (activeCounts) ++activeCounts->allocations;
    if (auto* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

#if JUCE_WINDOWS
#include <windows.h>
// Resolve once before the probe. Interpose the import used by JUCE in this executable.
using Enter = void (WINAPI*)(LPCRITICAL_SECTION);
static Enter nativeEnter() {
    static auto enter = reinterpret_cast<Enter>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "EnterCriticalSection"));
    return enter;
}
static void WINAPI countedEnter(LPCRITICAL_SECTION lock) {
    if (activeCounts) ++activeCounts->locks;
    nativeEnter()(lock);
}
extern "C" { Enter __imp_EnterCriticalSection = countedEnter; }
#elif defined(__linux__)
#include <pthread.h>
extern "C" int __real_pthread_mutex_lock(pthread_mutex_t*);
extern "C" int __wrap_pthread_mutex_lock(pthread_mutex_t* lock) {
    if (activeCounts) ++activeCounts->locks;
    return __real_pthread_mutex_lock(lock);
}
#endif

Counts control() {
    juce::CriticalSection mutex;
    Counts result;
    activeCounts = &result;
    auto p = ::operator new(32);
    mutex.enter();
    mutex.exit();
    ::operator delete(p);
    activeCounts = nullptr;
    return result;
}
