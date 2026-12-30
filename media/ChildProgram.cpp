#include "ChildProgram.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <chrono>
#include <csignal>
#include <thread>

#include <fcntl.h>
#include <poll.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace deejai::media::detail
{
namespace
{
using Cause = ChildProgram::End::Cause;

// How often whoever follows the program can look at something else, such as whether someone cancelled.
constexpr int kTurnMs = 50;
constexpr std::size_t kMostPerTurn = 1024 * 1024;
// The system ends a program at once, unless a slow disk holds it. Closing the app does not wait for more than this.
constexpr int kLongestEndMs = 3000;
} // namespace

#if defined(_WIN32)
class ChildProgram::Process
{
  public:
    explicit Process(const std::vector<std::filesystem::path> &words) : problem_(start(words))
    {
    }
    ~Process()
    {
        if (!process_)
            return;
        ::TerminateJobObject(job_.get(), 1);
        ::WaitForSingleObject(process_.get(), kLongestEndMs);
    }
    Process(const Process &) = delete;
    Process &operator=(const Process &) = delete;

    bool follow(std::string &written)
    {
        if (problem_)
            return false;
        // Nothing wakes this up when there is something to read. A short wait keeps up with a program that writes much.
        const bool ended = ::WaitForSingleObject(process_.get(), wrote_ ? 1 : kTurnMs) == WAIT_OBJECT_0;
        const auto before = written.size();
        for (DWORD waiting = 0; written.size() < before + kMostPerTurn &&
                                ::PeekNamedPipe(output_.get(), nullptr, 0, nullptr, &waiting, nullptr) != 0 &&
                                waiting > 0;)
        {
            const auto size = written.size();
            written.resize(size + waiting);
            DWORD count = 0;
            const auto read = ::ReadFile(output_.get(), written.data() + size, waiting, &count, nullptr);
            written.resize(size + count);
            if (!read)
                break;
        }
        wrote_ = written.size() > before;
        // What it wrote right before it ended also counts.
        return !ended || wrote_;
    }

    End end() const
    {
        if (problem_)
            return {*problem_};
        DWORD code = 1;
        ::GetExitCodeProcess(process_.get(), &code);
        // A library is missing, or is of another version.
        if (code == 0xC0000135 || code == 0xC0000139)
            return {Cause::Missing};
        return {Cause::Exited, static_cast<int>(code)};
    }

  private:
    struct Close
    {
        void operator()(HANDLE handle) const noexcept
        {
            ::CloseHandle(handle);
        }
    };
    using Handle = std::unique_ptr<void, Close>;

    // Each variable ends in a zero, and so does the list.
    static std::wstring itsEnvironment()
    {
        constexpr std::wstring_view left = L"NODE_OPTIONS=";
        std::wstring kept;
        const auto all = ::GetEnvironmentStringsW();
        for (auto next = all; next != nullptr && *next != L'\0';)
        {
            const std::wstring_view variable(next);
            // Windows does not tell capitals apart in these names.
            if (::_wcsnicmp(next, left.data(), left.size()) != 0)
                kept.append(variable).push_back(L'\0');
            next += variable.size() + 1;
        }
        if (all != nullptr)
            ::FreeEnvironmentStringsW(all);
        // An empty list also needs two.
        kept.append(2, L'\0');
        return kept;
    }

    std::optional<Cause> start(const std::vector<std::filesystem::path> &words)
    {
        // Nobody else has this job, so the system closes it when the app goes away, and with it the program.
        job_.reset(::CreateJobObjectW(nullptr, nullptr));
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        HANDLE read = nullptr, write = nullptr;
        if (!job_ ||
            !::SetInformationJobObject(job_.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)) ||
            !::CreatePipe(&read, &write, nullptr, kMostPerTurn))
            return Cause::Failed;
        output_.reset(read);
        const Handle itsOutput(write);
        ::SetHandleInformation(write, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);

        // It is born inside the job, so there is no instant in which it could be left alone, and it receives none of
        // the other files that the app has open.
        SIZE_T size = 0;
        ::InitializeProcThreadAttributeList(nullptr, 2, 0, &size);
        std::vector<std::byte> memory(size);
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdOutput = write;
        startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(memory.data());
        if (!::InitializeProcThreadAttributeList(startup.lpAttributeList, 2, 0, &size))
            return Cause::Failed;
        HANDLE job = job_.get();
        bool open = ::UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &job,
                                                sizeof(job), nullptr, nullptr) &&
                    ::UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &write,
                                                sizeof(write), nullptr, nullptr);

        // The program splits this line again. None of the words ends in a backslash, which would hide the quote after
        // it.
        std::wstring line;
        for (const auto &word : words)
            line += L"\"" + word.native() + L"\" ";
        auto environment = itsEnvironment();
        // The program inherits this. Otherwise Windows may tell the person about a missing library or a crash in a
        // window of its own, and only end the program when that window closes.
        const auto mode = ::SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
        PROCESS_INFORMATION started{};
        open = open && ::CreateProcessW(words[0].c_str(), line.data(), nullptr, nullptr, TRUE,
                                        BELOW_NORMAL_PRIORITY_CLASS | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT |
                                            EXTENDED_STARTUPINFO_PRESENT,
                                        environment.data(), nullptr, &startup.StartupInfo, &started);
        ::SetErrorMode(mode);
        ::DeleteProcThreadAttributeList(startup.lpAttributeList);
        if (!open)
            return Cause::Missing;
        ::CloseHandle(started.hThread);
        process_.reset(started.hProcess);
        return {};
    }

    Handle job_, output_, process_;
    bool wrote_ = false;
    // The last member, because start() fills the others.
    const std::optional<Cause> problem_;
};
#else
class ChildProgram::Process
{
  public:
    explicit Process(const std::vector<std::filesystem::path> &words) : problem_(start(words))
    {
    }
    ~Process()
    {
        if (pid_ > 0)
        {
            ::kill(-pid_, SIGKILL);
            for (int waited = 0; ::waitpid(pid_, &status_, WNOHANG) == 0 && waited < kLongestEndMs; waited += 5)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (output_ >= 0)
            ::close(output_);
    }
    Process(const Process &) = delete;
    Process &operator=(const Process &) = delete;

    bool follow(std::string &written)
    {
        // Before reading, so that nothing it wrote is left behind.
        if (pid_ > 0 && ::waitpid(pid_, &status_, WNOHANG) != 0)
            pid_ = -1; // Another process may get this number.
        const bool ended = pid_ < 0;
        const auto before = written.size();
        pollfd pipe{output_, POLLIN, 0};
        for (int wait = ended ? 0 : kTurnMs; written.size() < before + kMostPerTurn && ::poll(&pipe, 1, wait) > 0;
             wait = 0)
        {
            std::array<char, 65536> block{};
            const auto count = ::read(output_, block.data(), block.size());
            if (count > 0)
            {
                written.append(block.data(), static_cast<std::size_t>(count));
                continue;
            }
            // It is about to end. Without the pipe, the next poll() only waits.
            ::close(output_);
            output_ = -1;
            break;
        }
        return !ended || written.size() > before;
    }

    End end() const
    {
        if (problem_)
            return {*problem_};
        // Linux ends a program like this when the memory runs out, and the program cannot say anything.
        if (WIFSIGNALED(status_) && WTERMSIG(status_) == SIGKILL)
            return {Cause::NoMemory};
        if (!WIFEXITED(status_))
            return {Cause::Failed};
        // 127 is ours, below, and also what Linux says when a library is missing.
        return WEXITSTATUS(status_) == 127 ? End{Cause::Missing} : End{Cause::Exited, WEXITSTATUS(status_)};
    }

  private:
    // A program that is missing only shows up later, as the end of the new process.
    std::optional<Cause> start(const std::vector<std::filesystem::path> &words)
    {
        std::vector<char *> line;
        for (const auto &word : words)
            line.push_back(const_cast<char *>(word.c_str()));
        line.push_back(nullptr);
        std::vector<char *> environment;
        for (auto variable = environ; variable != nullptr && *variable != nullptr; ++variable)
            if (!std::string_view(*variable).starts_with("NODE_OPTIONS="))
                environment.push_back(*variable);
        environment.push_back(nullptr);
        std::array<int, 2> ends{};
        if (::pipe2(ends.data(), O_CLOEXEC) != 0)
            return Cause::NoMemory;
        output_ = ends[0];
        const auto app = ::getpid();
        pid_ = ::fork();
        if (pid_ == 0)
        {
            // The app has other threads, so from here on only what a signal handler could call.
            ::setpgid(0, 0);
            // The system ends it when the thread that started it goes away. That thread waits for it, so it only goes
            // away with the app, which may have happened already.
            ::prctl(PR_SET_PDEATHSIG, SIGKILL);
            if (::getppid() == app && ::dup2(ends[1], STDOUT_FILENO) >= 0)
                ::execve(line[0], line.data(), environment.data());
            ::_exit(127);
        }
        ::close(ends[1]);
        if (pid_ < 0)
            return Cause::NoMemory;
        // Here too, because the group has to exist before anyone ends it.
        ::setpgid(pid_, pid_);
        return {};
    }

    pid_t pid_ = -1;
    int output_ = -1;
    int status_ = -1;
    // The last member, because start() fills the others.
    const std::optional<Cause> problem_;
};
#endif

ChildProgram::ChildProgram(const std::vector<std::filesystem::path> &words) : process_(std::make_unique<Process>(words))
{
}

ChildProgram::~ChildProgram() = default;

bool ChildProgram::follow(std::string &written)
{
    return process_->follow(written);
}

ChildProgram::End ChildProgram::end() const
{
    return process_->end();
}
} // namespace deejai::media::detail
