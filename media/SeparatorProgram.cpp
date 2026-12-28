#include "SeparatorProgram.h"

#include "CacheFiles.h"
#include "PlatformFile.h"
#include "Sha256.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <memory>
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

namespace deejai::media
{
namespace
{
namespace fs = std::filesystem;
using Code = SeparationErrorCode;

// How often it looks at the program and at whether someone cancelled.
constexpr int kTurnMs = 50;
// The system ends a program at once, unless a slow disk holds it. Closing the app does not wait for more than this.
constexpr int kLongestEndMs = 3000;

// What the exit codes of separator/Program.h mean, and those of the system when it cannot open the program.
std::optional<Code> problemOf(std::uint32_t exitCode)
{
    switch (exitCode)
    {
    case 0:
        return {};
    case 3:
#if defined(_WIN32)
    case 0xC0000135: // A library is missing
    case 0xC0000139: // or is of another version.
#else
    case 127: // The program or a library is missing.
#endif
        return Code::Unavailable;
    case 4:
        return Code::WriteFailed;
    case 6:
        return Code::NoMemory;
    case 7:
        return Code::UnsupportedDisk;
    default:
        return Code::Failed;
    }
}

// Another program, which ends with this object. It also ends with the app, even when the app is killed.
#if defined(_WIN32)
class Process
{
  public:
    Process() = default;
    ~Process()
    {
        if (!process_)
            return;
        ::TerminateJobObject(job_.get(), 1);
        ::WaitForSingleObject(process_.get(), kLongestEndMs);
    }
    Process(const Process &) = delete;
    Process &operator=(const Process &) = delete;

    // The first word is the program. Returns why the system did not open it.
    std::optional<Code> start(const std::vector<fs::path> &words)
    {
        // Nobody else has this job, so the system closes it when the app goes away, and with it the program.
        job_.reset(::CreateJobObjectW(nullptr, nullptr));
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        HANDLE read = nullptr, write = nullptr;
        if (!job_ ||
            !::SetInformationJobObject(job_.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)) ||
            !::CreatePipe(&read, &write, nullptr, 0))
            return Code::Failed;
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
            return Code::Failed;
        HANDLE job = job_.get();
        bool open = ::UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &job,
                                                sizeof(job), nullptr, nullptr) &&
                    ::UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &write,
                                                sizeof(write), nullptr, nullptr);

        // The program splits this line again. None of the paths ends in a backslash, which would hide the quote after
        // it.
        std::wstring line;
        for (const auto &word : words)
            line += L"\"" + word.native() + L"\" ";
        // The program inherits this. Otherwise Windows may tell the person about a missing library or a crash in a
        // window of its own, and only end the program when that window closes.
        const auto mode = ::SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
        PROCESS_INFORMATION started{};
        open = open && ::CreateProcessW(words[0].c_str(), line.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                                        &startup.StartupInfo, &started);
        ::SetErrorMode(mode);
        ::DeleteProcThreadAttributeList(startup.lpAttributeList);
        if (!open)
            return Code::Unavailable;
        ::CloseHandle(started.hThread);
        process_.reset(started.hProcess);
        return {};
    }

    // Waits for a moment and adds what the program wrote. False when it has ended.
    bool follow(std::string &written)
    {
        const bool ended = ::WaitForSingleObject(process_.get(), kTurnMs) == WAIT_OBJECT_0;
        // Also what it wrote right before it ended.
        for (DWORD waiting = 0;
             ::PeekNamedPipe(output_.get(), nullptr, 0, nullptr, &waiting, nullptr) != 0 && waiting > 0;)
        {
            std::array<char, 4096> block{};
            DWORD count = 0;
            if (!::ReadFile(output_.get(), block.data(), std::min(waiting, static_cast<DWORD>(block.size())), &count,
                            nullptr))
                break;
            written.append(block.data(), count);
        }
        return !ended;
    }

    // Once it has ended.
    std::optional<Code> problem() const
    {
        DWORD code = 1;
        ::GetExitCodeProcess(process_.get(), &code);
        return problemOf(code);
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

    Handle job_, output_, process_;
};
#else
class Process
{
  public:
    Process() = default;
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

    // The first word is the program. Returns why there is no other process. A program that is missing shows up later,
    // as the end of that process.
    std::optional<Code> start(const std::vector<fs::path> &words)
    {
        std::vector<char *> line;
        for (const auto &word : words)
            line.push_back(const_cast<char *>(word.c_str()));
        line.push_back(nullptr);
        std::array<int, 2> ends{};
        if (::pipe2(ends.data(), O_CLOEXEC) != 0)
            return Code::NoMemory;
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
                ::execv(line[0], line.data());
            ::_exit(127);
        }
        ::close(ends[1]);
        if (pid_ < 0)
            return Code::NoMemory;
        // Here too, because the group has to exist before anyone ends it.
        ::setpgid(pid_, pid_);
        return {};
    }

    // Waits for a moment and adds what the program wrote. False when it has ended.
    bool follow(std::string &written)
    {
        // Before reading, so that nothing it wrote is left behind.
        const bool ended = ::waitpid(pid_, &status_, WNOHANG) != 0;
        if (ended)
            pid_ = -1; // Another process may get this number.
        pollfd pipe{output_, POLLIN, 0};
        for (int wait = ended ? 0 : kTurnMs; ::poll(&pipe, 1, wait) > 0; wait = 0)
        {
            std::array<char, 4096> block{};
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
        return !ended;
    }

    // Once it has ended.
    std::optional<Code> problem() const
    {
        // Linux ends a program like this when the memory runs out, and the program cannot say anything.
        if (WIFSIGNALED(status_) && WTERMSIG(status_) == SIGKILL)
            return Code::NoMemory;
        return WIFEXITED(status_) ? problemOf(static_cast<std::uint32_t>(WEXITSTATUS(status_))) : Code::Failed;
    }

  private:
    pid_t pid_ = -1;
    int output_ = -1;
    int status_ = -1;
};
#endif

// Where the program writes, because it chooses the names. It goes away with what is still inside.
class WorkFolder
{
  public:
    explicit WorkFolder(fs::path folder) : path(std::move(folder))
    {
        // Without a folder, the program says that it cannot write.
        std::error_code ignored;
        fs::create_directories(detail::toNativeLongPath(path), ignored);
    }
    ~WorkFolder()
    {
        detail::retry([this](std::error_code &error) { fs::remove_all(detail::toNativeLongPath(path), error); });
    }
    WorkFolder(const WorkFolder &) = delete;
    WorkFolder &operator=(const WorkFolder &) = delete;

    const fs::path path;
};

std::optional<double> progressIn(std::string_view line)
{
    constexpr std::string_view start = R"({"type":"progress","value":)";
    double value = 0;
    if (!line.starts_with(start) ||
        std::from_chars(line.data() + start.size(), line.data() + line.size(), value).ec != std::errc{})
        return {};
    return value;
}
} // namespace

SeparatorProgram::SeparatorProgram(std::filesystem::path program, std::filesystem::path weights,
                                   std::string weightsSha256)
    : program_(std::move(program)), weights_(std::move(weights)), weightsSha256_(std::move(weightsSha256))
{
}

SeparatorIdentity SeparatorProgram::identity() const
{
    return {"htdemucs-955717e8", "1", 44100};
}

std::optional<SeparationError> SeparatorProgram::missing(const std::function<void()> &poll) const
{
    // Without arguments it ends at once, but the system had to open it, with its libraries.
    Process process;
    if (const auto problem = process.start({program_}))
        return SeparationError{*problem, "The system did not open the separator"};
    for (std::string ignored; process.follow(ignored);)
        poll();
    if (process.problem() == Code::Unavailable)
        return SeparationError{Code::Unavailable, "The separator or one of its libraries is missing"};

    std::string message;
    const auto hash = detail::hashFile<detail::Sha256>(weights_, [&](double) { poll(); }, message);
    if (!hash)
        return SeparationError{Code::Unavailable, "Cannot read the weights: " + message};
    if (!weightsSha256_.empty() && *hash != weightsSha256_)
        return SeparationError{Code::Unavailable, "The weights are not those of the model"};
    return {};
}

SeparationResult SeparatorProgram::separate(const SeparationRequest &request)
{
    const auto failed = [](Code code, std::string message) {
        return SeparationResult{SeparationStatus::Error, SeparationError{code, std::move(message)}};
    };
    const WorkFolder folder(request.outputs[0].parent_path() / "separator");
    // Ends before the folder goes away.
    Process process;
    if (const auto problem =
            process.start({program_, "--weights", weights_, "--input", request.input, "--output", folder.path}))
        return failed(*problem, "The system did not open the separator");

    std::string written, last;
    for (bool running = true; running;)
    {
        running = process.follow(written);
        for (auto end = written.find('\n'); end != std::string::npos; end = written.find('\n'))
        {
            last = written.substr(0, end);
            written.erase(0, end + 1);
            if (const auto progress = progressIn(last))
                request.onProgress(*progress);
        }
        if (request.isCancelled())
            return {SeparationStatus::Cancelled, {}};
    }
    if (const auto problem = process.problem())
        return failed(*problem, last);

    for (std::size_t i = 0; i < kStemCount; ++i)
    {
        const auto stem = detail::toNativeLongPath(folder.path / (std::string(kStemNames[i]) + ".wav"));
        const auto target = detail::toNativeLongPath(request.outputs[i]);
        if (const auto error = detail::retry([&](std::error_code &e) { fs::rename(stem, target, e); }))
            return failed(Code::Failed, error.message());
    }
    return {SeparationStatus::Ok, {}};
}
} // namespace deejai::media
