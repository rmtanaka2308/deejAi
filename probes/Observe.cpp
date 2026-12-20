#include "Observe.h"
#include <cstdlib>
#include <cstring>
#include <juce_core/juce_core.h>
#include <mutex>
#include <new>
#include <ostream>

thread_local Counts *activeCounts = nullptr;
thread_local CountsResolver activeCountsResolver = nullptr;

namespace
{
thread_local bool inObserver = false;

inline Counts *currentCounts() noexcept
{
    if (inObserver)
        return nullptr;
    if (activeCounts)
        return activeCounts;
    if (activeCountsResolver)
        return activeCountsResolver();
    return nullptr;
}

inline void *allocPlain(std::size_t n)
{
    auto *c = currentCounts();
    if (c)
    {
        inObserver = true;
        ++c->allocations;
    }
    void *p = std::malloc(n ? n : 1);
    if (c)
        inObserver = false;
    return p;
}

inline void *allocAligned(std::size_t n, std::size_t align)
{
    auto *c = currentCounts();
    if (c)
    {
        inObserver = true;
        ++c->allocations;
        ++c->alignedAllocations;
    }
    if (align < sizeof(void *))
        align = sizeof(void *);
    const std::size_t size = n ? n : 1;
#if JUCE_WINDOWS
    void *ptr = _aligned_malloc(size, align);
#else
    void *ptr = nullptr;
    if (posix_memalign(&ptr, align, size) != 0)
        ptr = nullptr;
#endif
    if (c)
        inObserver = false;
    return ptr;
}

inline void freeAligned(void *p) noexcept
{
#if JUCE_WINDOWS
    _aligned_free(p);
#else
    std::free(p);
#endif
}

} // namespace

void *operator new(std::size_t n)
{
    if (auto *p = allocPlain(n))
        return p;
    throw std::bad_alloc();
}
void *operator new[](std::size_t n)
{
    if (auto *p = allocPlain(n))
        return p;
    throw std::bad_alloc();
}
void *operator new(std::size_t n, const std::nothrow_t &) noexcept
{
    return allocPlain(n);
}
void *operator new[](std::size_t n, const std::nothrow_t &) noexcept
{
    return allocPlain(n);
}
void *operator new(std::size_t n, std::align_val_t align)
{
    if (auto *p = allocAligned(n, static_cast<std::size_t>(align)))
        return p;
    throw std::bad_alloc();
}
void *operator new[](std::size_t n, std::align_val_t align)
{
    if (auto *p = allocAligned(n, static_cast<std::size_t>(align)))
        return p;
    throw std::bad_alloc();
}
void *operator new(std::size_t n, std::align_val_t align, const std::nothrow_t &) noexcept
{
    return allocAligned(n, static_cast<std::size_t>(align));
}
void *operator new[](std::size_t n, std::align_val_t align, const std::nothrow_t &) noexcept
{
    return allocAligned(n, static_cast<std::size_t>(align));
}

void operator delete(void *p) noexcept
{
    std::free(p);
}
void operator delete[](void *p) noexcept
{
    std::free(p);
}
void operator delete(void *p, std::size_t) noexcept
{
    std::free(p);
}
void operator delete[](void *p, std::size_t) noexcept
{
    std::free(p);
}
void operator delete(void *p, const std::nothrow_t &) noexcept
{
    std::free(p);
}
void operator delete[](void *p, const std::nothrow_t &) noexcept
{
    std::free(p);
}
void operator delete(void *p, std::align_val_t) noexcept
{
    freeAligned(p);
}
void operator delete[](void *p, std::align_val_t) noexcept
{
    freeAligned(p);
}
void operator delete(void *p, std::size_t, std::align_val_t) noexcept
{
    freeAligned(p);
}
void operator delete[](void *p, std::size_t, std::align_val_t) noexcept
{
    freeAligned(p);
}
void operator delete(void *p, std::align_val_t, const std::nothrow_t &) noexcept
{
    freeAligned(p);
}
void operator delete[](void *p, std::align_val_t, const std::nothrow_t &) noexcept
{
    freeAligned(p);
}

#if JUCE_WINDOWS
#include <windows.h>

namespace
{

using EnterCSFn = void(WINAPI *)(LPCRITICAL_SECTION);
using TryEnterCSFn = BOOL(WINAPI *)(LPCRITICAL_SECTION);
using AcquireSRWFn = void(WINAPI *)(PSRWLOCK);
using TryAcquireSRWFn = BOOLEAN(WINAPI *)(PSRWLOCK);
using WaitSingleFn = DWORD(WINAPI *)(HANDLE, DWORD);
using WaitSingleExFn = DWORD(WINAPI *)(HANDLE, DWORD, BOOL);
using WaitMultiFn = DWORD(WINAPI *)(DWORD, const HANDLE *, BOOL, DWORD);
using WaitMultiExFn = DWORD(WINAPI *)(DWORD, const HANDLE *, BOOL, DWORD, BOOL);
using SleepFn = void(WINAPI *)(DWORD);
using SleepExFn = DWORD(WINAPI *)(DWORD, BOOL);
using SleepCondCSFn = BOOL(WINAPI *)(PCONDITION_VARIABLE, PCRITICAL_SECTION, DWORD);
using SleepCondSRWFn = BOOL(WINAPI *)(PCONDITION_VARIABLE, PSRWLOCK, DWORD, ULONG);
using MtxLockFn = _Thrd_result(__cdecl *)(_Mtx_t);
using FreeFn = void(__cdecl *)(void *);
using AlignedMallocFn = void *(__cdecl *)(std::size_t, std::size_t);
using MallocFn = void *(__cdecl *)(std::size_t);
using CallocFn = void *(__cdecl *)(std::size_t, std::size_t);
using ReallocFn = void *(__cdecl *)(void *, std::size_t);

struct NativeFns
{
    EnterCSFn enterCS = nullptr;
    TryEnterCSFn tryEnterCS = nullptr;
    AcquireSRWFn acquireSRWExcl = nullptr;
    AcquireSRWFn acquireSRWShared = nullptr;
    TryAcquireSRWFn tryAcquireSRWExcl = nullptr;
    TryAcquireSRWFn tryAcquireSRWShared = nullptr;
    WaitSingleFn waitSingle = nullptr;
    WaitSingleExFn waitSingleEx = nullptr;
    WaitMultiFn waitMulti = nullptr;
    WaitMultiExFn waitMultiEx = nullptr;
    SleepFn sleep = nullptr;
    SleepExFn sleepEx = nullptr;
    SleepCondCSFn sleepCondCS = nullptr;
    SleepCondSRWFn sleepCondSRW = nullptr;
    MtxLockFn mtxLock = nullptr;
    MtxLockFn mtxTryLock = nullptr;
    FreeFn freeFn = nullptr, alignedFreeFn = nullptr;
    AlignedMallocFn alignedMallocFn = nullptr;
    MallocFn mallocFn = nullptr;
    CallocFn callocFn = nullptr;
    ReallocFn reallocFn = nullptr;
};

NativeFns gNative;

template <typename FieldPtr> inline void bump(FieldPtr field) noexcept
{
    if (auto *c = currentCounts())
    {
        inObserver = true;
        ++(c->*field);
        inObserver = false;
    }
}

void WINAPI countedEnterCS(LPCRITICAL_SECTION cs)
{
    bump(&Counts::criticalSections);
    gNative.enterCS(cs);
}
BOOL WINAPI countedTryEnterCS(LPCRITICAL_SECTION cs)
{
    bump(&Counts::criticalSections);
    return gNative.tryEnterCS(cs);
}
void WINAPI countedAcquireSRWExcl(PSRWLOCK lock)
{
    bump(&Counts::srwLocks);
    gNative.acquireSRWExcl(lock);
}
void WINAPI countedAcquireSRWShared(PSRWLOCK lock)
{
    bump(&Counts::srwLocks);
    gNative.acquireSRWShared(lock);
}
BOOLEAN WINAPI countedTryAcquireSRWExcl(PSRWLOCK lock)
{
    bump(&Counts::srwLocks);
    return gNative.tryAcquireSRWExcl(lock);
}
BOOLEAN WINAPI countedTryAcquireSRWShared(PSRWLOCK lock)
{
    bump(&Counts::srwLocks);
    return gNative.tryAcquireSRWShared(lock);
}
DWORD WINAPI countedWaitSingle(HANDLE h, DWORD ms)
{
    bump(&Counts::waits);
    return gNative.waitSingle(h, ms);
}
DWORD WINAPI countedWaitSingleEx(HANDLE h, DWORD ms, BOOL alertable)
{
    bump(&Counts::waits);
    return gNative.waitSingleEx(h, ms, alertable);
}
DWORD WINAPI countedWaitMulti(DWORD count, const HANDLE *h, BOOL all, DWORD ms)
{
    bump(&Counts::waits);
    return gNative.waitMulti(count, h, all, ms);
}
DWORD WINAPI countedWaitMultiEx(DWORD count, const HANDLE *h, BOOL all, DWORD ms, BOOL alertable)
{
    bump(&Counts::waits);
    return gNative.waitMultiEx(count, h, all, ms, alertable);
}
void WINAPI countedSleep(DWORD ms)
{
    bump(&Counts::waits);
    gNative.sleep(ms);
}
DWORD WINAPI countedSleepEx(DWORD ms, BOOL alertable)
{
    bump(&Counts::waits);
    return gNative.sleepEx(ms, alertable);
}
BOOL WINAPI countedSleepCondCS(PCONDITION_VARIABLE cv, PCRITICAL_SECTION cs, DWORD ms)
{
    bump(&Counts::waits);
    return gNative.sleepCondCS(cv, cs, ms);
}
BOOL WINAPI countedSleepCondSRW(PCONDITION_VARIABLE cv, PSRWLOCK lock, DWORD ms, ULONG flags)
{
    bump(&Counts::waits);
    return gNative.sleepCondSRW(cv, lock, ms, flags);
}
_Thrd_result __cdecl countedMtxLock(_Mtx_t mtx)
{
    bump(&Counts::stdMutexes);
    return gNative.mtxLock(mtx);
}
_Thrd_result __cdecl countedMtxTryLock(_Mtx_t mtx)
{
    bump(&Counts::stdMutexes);
    return gNative.mtxTryLock(mtx);
}
void __cdecl countedFree(void *ptr)
{
    if (ptr)
        bump(&Counts::frees);
    gNative.freeFn(ptr);
}
void __cdecl countedAlignedFree(void *ptr)
{
    if (ptr)
        bump(&Counts::frees);
    gNative.alignedFreeFn(ptr);
}
void *__cdecl countedAlignedMalloc(std::size_t n, std::size_t alignment)
{
    bump(&Counts::mallocCalls);
    return gNative.alignedMallocFn(n, alignment);
}
void *__cdecl countedMalloc(std::size_t n)
{
    auto *c = currentCounts();
    if (c)
    {
        inObserver = true;
        ++c->mallocCalls;
    }
    void *p = gNative.mallocFn(n);
    if (c)
        inObserver = false;
    return p;
}
void *__cdecl countedCalloc(std::size_t num, std::size_t size)
{
    auto *c = currentCounts();
    if (c)
    {
        inObserver = true;
        ++c->mallocCalls;
    }
    void *p = gNative.callocFn(num, size);
    if (c)
        inObserver = false;
    return p;
}
void *__cdecl countedRealloc(void *ptr, std::size_t size)
{
    auto *c = currentCounts();
    if (c)
    {
        inObserver = true;
        ++c->mallocCalls;
    }
    void *p = gNative.reallocFn(ptr, size);
    if (c)
        inObserver = false;
    return p;
}

template <typename Fn> void patchIatEntry(const char *name, Fn replacement, Fn &originalOut)
{
    auto *base = reinterpret_cast<std::uint8_t *>(GetModuleHandleW(nullptr));
    if (!base)
        return;
    auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE)
        return;
    auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE)
        return;
    const auto &dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress)
        return;

    for (auto *imp = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR *>(base + dir.VirtualAddress); imp->Name != 0;
         ++imp)
    {
        if (!imp->OriginalFirstThunk || !imp->FirstThunk)
            continue;
        auto *origThunk = reinterpret_cast<const IMAGE_THUNK_DATA *>(base + imp->OriginalFirstThunk);
        auto *iatThunk = reinterpret_cast<IMAGE_THUNK_DATA *>(base + imp->FirstThunk);
        for (; origThunk->u1.AddressOfData != 0; ++origThunk, ++iatThunk)
        {
            if (IMAGE_SNAP_BY_ORDINAL(origThunk->u1.Ordinal))
                continue;
            auto *byName = reinterpret_cast<const IMAGE_IMPORT_BY_NAME *>(base + origThunk->u1.AddressOfData);
            if (std::strcmp(reinterpret_cast<const char *>(byName->Name), name) != 0)
                continue;

            DWORD oldProtect = 0;
            if (!VirtualProtect(&iatThunk->u1.Function, sizeof(iatThunk->u1.Function), PAGE_READWRITE, &oldProtect))
                continue;
            const auto current = reinterpret_cast<Fn>(iatThunk->u1.Function);
            if (current != replacement)
            {
                if (!originalOut)
                    originalOut = current;
                iatThunk->u1.Function = reinterpret_cast<ULONG_PTR>(replacement);
            }
            VirtualProtect(&iatThunk->u1.Function, sizeof(iatThunk->u1.Function), oldProtect, &oldProtect);
        }
    }
}

void installIatHooks()
{
    static bool installed = false;
    if (installed)
        return;
    installed = true;

    // Resolve fallbacks first for any function used in runControls or probe code.
    if (auto *k32 = GetModuleHandleW(L"kernel32.dll"))
    {
        gNative.enterCS = reinterpret_cast<EnterCSFn>(GetProcAddress(k32, "EnterCriticalSection"));
        gNative.tryEnterCS = reinterpret_cast<TryEnterCSFn>(GetProcAddress(k32, "TryEnterCriticalSection"));
        gNative.acquireSRWExcl = reinterpret_cast<AcquireSRWFn>(GetProcAddress(k32, "AcquireSRWLockExclusive"));
        gNative.acquireSRWShared = reinterpret_cast<AcquireSRWFn>(GetProcAddress(k32, "AcquireSRWLockShared"));
        gNative.tryAcquireSRWExcl =
            reinterpret_cast<TryAcquireSRWFn>(GetProcAddress(k32, "TryAcquireSRWLockExclusive"));
        gNative.tryAcquireSRWShared = reinterpret_cast<TryAcquireSRWFn>(GetProcAddress(k32, "TryAcquireSRWLockShared"));
        gNative.waitSingle = reinterpret_cast<WaitSingleFn>(GetProcAddress(k32, "WaitForSingleObject"));
        gNative.waitSingleEx = reinterpret_cast<WaitSingleExFn>(GetProcAddress(k32, "WaitForSingleObjectEx"));
        gNative.waitMulti = reinterpret_cast<WaitMultiFn>(GetProcAddress(k32, "WaitForMultipleObjects"));
        gNative.waitMultiEx = reinterpret_cast<WaitMultiExFn>(GetProcAddress(k32, "WaitForMultipleObjectsEx"));
        gNative.sleep = reinterpret_cast<SleepFn>(GetProcAddress(k32, "Sleep"));
        gNative.sleepEx = reinterpret_cast<SleepExFn>(GetProcAddress(k32, "SleepEx"));
        gNative.sleepCondCS = reinterpret_cast<SleepCondCSFn>(GetProcAddress(k32, "SleepConditionVariableCS"));
        gNative.sleepCondSRW = reinterpret_cast<SleepCondSRWFn>(GetProcAddress(k32, "SleepConditionVariableSRW"));
    }
    if (auto *msvcp = GetModuleHandleW(L"msvcp140.dll"))
    {
        gNative.mtxLock = reinterpret_cast<MtxLockFn>(GetProcAddress(msvcp, "_Mtx_lock"));
        gNative.mtxTryLock = reinterpret_cast<MtxLockFn>(GetProcAddress(msvcp, "_Mtx_trylock"));
    }
    else if (auto *msvcpd = GetModuleHandleW(L"msvcp140d.dll"))
    {
        gNative.mtxLock = reinterpret_cast<MtxLockFn>(GetProcAddress(msvcpd, "_Mtx_lock"));
        gNative.mtxTryLock = reinterpret_cast<MtxLockFn>(GetProcAddress(msvcpd, "_Mtx_trylock"));
    }
    gNative.mallocFn = &std::malloc;
    gNative.callocFn = &std::calloc;
    gNative.reallocFn = &std::realloc;

    // Patch only this executable's own IAT. Calls made inside external DLLs are not observed.
    patchIatEntry("EnterCriticalSection", countedEnterCS, gNative.enterCS);
    patchIatEntry("TryEnterCriticalSection", countedTryEnterCS, gNative.tryEnterCS);
    patchIatEntry("AcquireSRWLockExclusive", countedAcquireSRWExcl, gNative.acquireSRWExcl);
    patchIatEntry("AcquireSRWLockShared", countedAcquireSRWShared, gNative.acquireSRWShared);
    patchIatEntry("TryAcquireSRWLockExclusive", countedTryAcquireSRWExcl, gNative.tryAcquireSRWExcl);
    patchIatEntry("TryAcquireSRWLockShared", countedTryAcquireSRWShared, gNative.tryAcquireSRWShared);
    patchIatEntry("WaitForSingleObject", countedWaitSingle, gNative.waitSingle);
    patchIatEntry("WaitForSingleObjectEx", countedWaitSingleEx, gNative.waitSingleEx);
    patchIatEntry("WaitForMultipleObjects", countedWaitMulti, gNative.waitMulti);
    patchIatEntry("WaitForMultipleObjectsEx", countedWaitMultiEx, gNative.waitMultiEx);
    patchIatEntry("Sleep", countedSleep, gNative.sleep);
    patchIatEntry("SleepEx", countedSleepEx, gNative.sleepEx);
    patchIatEntry("SleepConditionVariableCS", countedSleepCondCS, gNative.sleepCondCS);
    patchIatEntry("SleepConditionVariableSRW", countedSleepCondSRW, gNative.sleepCondSRW);
    patchIatEntry("_Mtx_lock", countedMtxLock, gNative.mtxLock);
    patchIatEntry("_Mtx_trylock", countedMtxTryLock, gNative.mtxTryLock);
    patchIatEntry("free", countedFree, gNative.freeFn);
    patchIatEntry("_aligned_free", countedAlignedFree, gNative.alignedFreeFn);
    patchIatEntry("_aligned_malloc", countedAlignedMalloc, gNative.alignedMallocFn);
    patchIatEntry("malloc", countedMalloc, gNative.mallocFn);
    patchIatEntry("calloc", countedCalloc, gNative.callocFn);
    patchIatEntry("realloc", countedRealloc, gNative.reallocFn);
}

} // namespace

void initObserver()
{
    installIatHooks();
}

#elif defined(__linux__)
#include <pthread.h>
#include <semaphore.h>

extern "C"
{
    int __real_pthread_mutex_lock(pthread_mutex_t *);
    int __real_pthread_mutex_trylock(pthread_mutex_t *);
    int __real_pthread_rwlock_rdlock(pthread_rwlock_t *);
    int __real_pthread_rwlock_wrlock(pthread_rwlock_t *);
    int __real_pthread_rwlock_tryrdlock(pthread_rwlock_t *);
    int __real_pthread_rwlock_trywrlock(pthread_rwlock_t *);
    int __real_pthread_cond_wait(pthread_cond_t *, pthread_mutex_t *);
    int __real_pthread_cond_timedwait(pthread_cond_t *, pthread_mutex_t *, const struct timespec *);
    int __real_sem_wait(sem_t *);
    int __real_sem_trywait(sem_t *);
    void __real_free(void *);
    void __wrap_free(void *ptr)
    {
        if (ptr)
            if (auto *c = currentCounts())
            {
                inObserver = true;
                ++c->frees;
                inObserver = false;
            }
        __real_free(ptr);
    }
    void *__real_malloc(std::size_t);
    void *__real_calloc(std::size_t, std::size_t);
    void *__real_realloc(void *, std::size_t);
    int __real_posix_memalign(void **, std::size_t, std::size_t);

    int __wrap_pthread_mutex_lock(pthread_mutex_t *lock)
    {
        if (auto *c = currentCounts())
        {
            inObserver = true;
            ++c->criticalSections;
            inObserver = false;
        }
        return __real_pthread_mutex_lock(lock);
    }
    int __wrap_pthread_mutex_trylock(pthread_mutex_t *lock)
    {
        if (auto *c = currentCounts())
        {
            inObserver = true;
            ++c->criticalSections;
            inObserver = false;
        }
        return __real_pthread_mutex_trylock(lock);
    }
    int __wrap_pthread_rwlock_rdlock(pthread_rwlock_t *lock)
    {
        if (auto *c = currentCounts())
        {
            inObserver = true;
            ++c->srwLocks;
            inObserver = false;
        }
        return __real_pthread_rwlock_rdlock(lock);
    }
    int __wrap_pthread_rwlock_wrlock(pthread_rwlock_t *lock)
    {
        if (auto *c = currentCounts())
        {
            inObserver = true;
            ++c->srwLocks;
            inObserver = false;
        }
        return __real_pthread_rwlock_wrlock(lock);
    }
    int __wrap_pthread_rwlock_tryrdlock(pthread_rwlock_t *lock)
    {
        if (auto *c = currentCounts())
        {
            inObserver = true;
            ++c->srwLocks;
            inObserver = false;
        }
        return __real_pthread_rwlock_tryrdlock(lock);
    }
    int __wrap_pthread_rwlock_trywrlock(pthread_rwlock_t *lock)
    {
        if (auto *c = currentCounts())
        {
            inObserver = true;
            ++c->srwLocks;
            inObserver = false;
        }
        return __real_pthread_rwlock_trywrlock(lock);
    }
    int __wrap_pthread_cond_wait(pthread_cond_t *cond, pthread_mutex_t *mtx)
    {
        if (auto *c = currentCounts())
        {
            inObserver = true;
            ++c->waits;
            inObserver = false;
        }
        return __real_pthread_cond_wait(cond, mtx);
    }
    int __wrap_pthread_cond_timedwait(pthread_cond_t *cond, pthread_mutex_t *mtx, const struct timespec *ts)
    {
        if (auto *c = currentCounts())
        {
            inObserver = true;
            ++c->waits;
            inObserver = false;
        }
        return __real_pthread_cond_timedwait(cond, mtx, ts);
    }
    int __wrap_sem_wait(sem_t *sem)
    {
        if (auto *c = currentCounts())
        {
            inObserver = true;
            ++c->waits;
            inObserver = false;
        }
        return __real_sem_wait(sem);
    }
    int __wrap_sem_trywait(sem_t *sem)
    {
        if (auto *c = currentCounts())
        {
            inObserver = true;
            ++c->waits;
            inObserver = false;
        }
        return __real_sem_trywait(sem);
    }
    void *__wrap_malloc(std::size_t n)
    {
        auto *c = currentCounts();
        if (c)
        {
            inObserver = true;
            ++c->mallocCalls;
        }
        void *p = __real_malloc(n);
        if (c)
            inObserver = false;
        return p;
    }
    void *__wrap_calloc(std::size_t num, std::size_t size)
    {
        auto *c = currentCounts();
        if (c)
        {
            inObserver = true;
            ++c->mallocCalls;
        }
        void *p = __real_calloc(num, size);
        if (c)
            inObserver = false;
        return p;
    }
    void *__wrap_realloc(void *p, std::size_t size)
    {
        auto *c = currentCounts();
        if (c)
        {
            inObserver = true;
            ++c->mallocCalls;
        }
        void *out = __real_realloc(p, size);
        if (c)
            inObserver = false;
        return out;
    }
    int __wrap_posix_memalign(void **out, std::size_t align, std::size_t size)
    {
        auto *c = currentCounts();
        if (c)
        {
            inObserver = true;
            ++c->mallocCalls;
            ++c->alignedAllocations;
        }
        const int res = __real_posix_memalign(out, align, size);
        if (c)
            inObserver = false;
        return res;
    }
}

void initObserver()
{
}
#else
void initObserver()
{
}
#endif

ControlReport runControls()
{
    initObserver();
    ControlReport report;

    auto measure = [](auto &&fn) {
        Counts c;
        activeCounts = &c;
        fn();
        activeCounts = nullptr;
        return c;
    };

    {
        auto c = measure([] {
            void *p = ::operator new(32);
            ::operator delete(p);
        });
        report.newOk = c.allocations == 1;
    }
    {
        auto c = measure([] {
            auto *p = new int[8];
            delete[] p;
        });
        report.newArrayOk = c.allocations == 1;
    }
    {
        auto c = measure([] {
            void *p = ::operator new(64, std::align_val_t{64});
            ::operator delete(p, std::align_val_t{64});
        });
        report.alignedNewOk = c.allocations == 1 && c.alignedAllocations == 1;
    }
    {
        auto c = measure([] {
            void *p = ::operator new(16, std::nothrow);
            ::operator delete(p, std::nothrow);
        });
        report.nothrowNewOk = c.allocations == 1;
    }
    {
        auto c = measure([] {
            void *volatile p = std::malloc(24);
            std::free(p);
        });
        report.mallocTracked = c.mallocCalls == 1;
    }
    {
        juce::CriticalSection cs;
        auto c = measure([&] {
            cs.enter();
            cs.exit();
        });
        report.criticalSectionEnterOk = c.criticalSections == 1;
    }
    {
        juce::CriticalSection cs;
        auto c = measure([&] {
            if (cs.tryEnter())
                cs.exit();
        });
        report.criticalSectionTryEnterOk = c.criticalSections == 1;
    }
    {
        std::mutex mtx;
        auto c = measure([&] {
            mtx.lock();
            mtx.unlock();
        });
        report.stdMutexLockOk = (c.stdMutexes + c.criticalSections + c.srwLocks) == 1;
    }
    {
        std::mutex mtx;
        auto c = measure([&] {
            if (mtx.try_lock())
                mtx.unlock();
        });
        report.stdMutexTryLockOk = (c.stdMutexes + c.criticalSections + c.srwLocks) == 1;
    }
#if JUCE_WINDOWS
    {
        SRWLOCK srw = SRWLOCK_INIT;
        auto c = measure([&] {
            AcquireSRWLockExclusive(&srw);
            ReleaseSRWLockExclusive(&srw);
            AcquireSRWLockShared(&srw);
            ReleaseSRWLockShared(&srw);
            if (TryAcquireSRWLockExclusive(&srw))
                ReleaseSRWLockExclusive(&srw);
            if (TryAcquireSRWLockShared(&srw))
                ReleaseSRWLockShared(&srw);
        });
        report.srwOrRwLockOk = c.srwLocks == 4;
    }
    {
        HANDLE ev = CreateEventW(nullptr, TRUE, TRUE, nullptr);
        auto c = measure([&] {
            WaitForSingleObject(ev, 0);
            Sleep(0);
        });
        CloseHandle(ev);
        report.waitOk = c.waits == 2;
    }
#elif defined(__linux__)
    {
        pthread_rwlock_t rw = PTHREAD_RWLOCK_INITIALIZER;
        auto c = measure([&] {
            pthread_rwlock_rdlock(&rw);
            pthread_rwlock_unlock(&rw);
            pthread_rwlock_wrlock(&rw);
            pthread_rwlock_unlock(&rw);
        });
        pthread_rwlock_destroy(&rw);
        report.srwOrRwLockOk = c.srwLocks == 2;
    }
    {
        sem_t sem;
        sem_init(&sem, 0, 1);
        auto c = measure([&] { sem_wait(&sem); });
        sem_destroy(&sem);
        report.waitOk = c.waits == 1;
    }
#else
    report.srwOrRwLockOk = true;
    report.waitOk = true;
#endif
    return report;
}

void ControlReport::writeJson(std::ostream &out) const
{
    auto b = [](bool v) { return v ? "true" : "false"; };
    out << "{\"new\":" << b(newOk) << ",\"new_array\":" << b(newArrayOk) << ",\"aligned_new\":" << b(alignedNewOk)
        << ",\"nothrow_new\":" << b(nothrowNewOk) << ",\"malloc_direct\":" << b(mallocTracked)
        << ",\"critical_section_enter\":" << b(criticalSectionEnterOk)
        << ",\"critical_section_try_enter\":" << b(criticalSectionTryEnterOk)
        << ",\"std_mutex_lock\":" << b(stdMutexLockOk) << ",\"std_mutex_try_lock\":" << b(stdMutexTryLockOk)
        << ",\"srw_or_rwlock\":" << b(srwOrRwLockOk) << ",\"waits\":" << b(waitOk) << "}";
}

void writeCountsJson(std::ostream &out, const Counts &counts)
{
    out << "{\"allocations\":" << counts.allocations << ",\"aligned_allocations\":" << counts.alignedAllocations
        << ",\"malloc_calls\":" << counts.mallocCalls << ",\"critical_sections\":" << counts.criticalSections
        << ",\"srw_locks\":" << counts.srwLocks << ",\"std_mutexes\":" << counts.stdMutexes
        << ",\"waits\":" << counts.waits << "}";
}
