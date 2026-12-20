#pragma once
#include <cstdint>
#include <iosfwd>

struct Counts
{
    uint64_t frees = 0;
    uint64_t allocations = 0;
    uint64_t alignedAllocations = 0;
    uint64_t mallocCalls = 0;
    uint64_t criticalSections = 0;
    uint64_t srwLocks = 0;
    uint64_t stdMutexes = 0;
    uint64_t waits = 0;

    uint64_t totalLocks() const noexcept
    {
        return criticalSections + srwLocks + stdMutexes;
    }
    uint64_t totalAllocations() const noexcept
    {
        return allocations + mallocCalls;
    }
    void reset() noexcept
    {
        *this = Counts{};
    }
};

struct ControlReport
{
    bool newOk = false;
    bool newArrayOk = false;
    bool alignedNewOk = false;
    bool nothrowNewOk = false;
    bool mallocTracked = false;
    bool criticalSectionEnterOk = false;
    bool criticalSectionTryEnterOk = false;
    bool stdMutexLockOk = false;
    bool stdMutexTryLockOk = false;
    bool srwOrRwLockOk = false;
    bool waitOk = false;

    bool allRequiredPassed() const noexcept
    {
        return newOk && newArrayOk && alignedNewOk && nothrowNewOk && criticalSectionEnterOk &&
               criticalSectionTryEnterOk && stdMutexLockOk && stdMutexTryLockOk && srwOrRwLockOk && waitOk;
    }

    void writeJson(std::ostream &out) const;
};

using CountsResolver = Counts *(*)() noexcept;

extern thread_local Counts *activeCounts;
extern thread_local CountsResolver activeCountsResolver;

void initObserver();
ControlReport runControls();
void writeCountsJson(std::ostream &out, const Counts &counts);
