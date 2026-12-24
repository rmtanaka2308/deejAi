#include "ProcessTree.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <csignal>
#include <unistd.h>
#endif

namespace deejai
{
ProcessTree::~ProcessTree()
{
    end();
}

#if defined(_WIN32)
bool ProcessTree::adopt(int bridgePid)
{
    end();
    // Not inheritable, so no other process can keep the job open.
    job_ = CreateJobObjectW(nullptr, nullptr);
    if (job_ == nullptr)
        return false;

    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    const HANDLE bridge = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, static_cast<DWORD>(bridgePid));
    const bool adopted =
        bridge != nullptr &&
        SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) != FALSE &&
        AssignProcessToJobObject(job_, bridge) != FALSE;
    if (bridge != nullptr)
        CloseHandle(bridge);
    if (!adopted)
        end();
    return adopted;
}

void ProcessTree::end()
{
    if (job_ == nullptr)
        return;
    TerminateJobObject(job_, 1);
    CloseHandle(job_);
    job_ = nullptr;
}
#else
bool ProcessTree::adopt(int bridgePid)
{
    end();
    if (bridgePid <= 0 || getpgid(bridgePid) != bridgePid)
        return false;
    group_ = bridgePid;
    return true;
}

void ProcessTree::end()
{
    if (group_ == 0)
        return;
    ::kill(-group_, SIGKILL);
    group_ = 0;
}
#endif
} // namespace deejai
