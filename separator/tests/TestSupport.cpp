#include "TestSupport.h"

#include "PlatformFile.h"
#include "WavReader.h"
#include "WavWriter.h"

#include <catch2/catch_test_macros.hpp>
#include <juce_core/juce_core.h>

#include <algorithm>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/resource.h>
#endif

namespace deejai::separator::test
{
namespace detail = deejai::media::detail;

void writeWav(const std::filesystem::path &path, const Song &song)
{
    detail::WavWriter writer;
    std::string message;
    bool rf64 = false;
    INFO(message);
    REQUIRE(writer.open(path, song.sampleRate, song.channels, 0xFFFFFFFFU, std::nullopt, message));
    REQUIRE(writer.writeInterleavedFrames(song.samples.data(), static_cast<std::size_t>(song.frames()), message));
    REQUIRE(writer.finalize(rf64, message));
    REQUIRE(writer.publishNoOverwrite(path, message) == detail::PublishStatus::Ok);
}

Song readWav(const std::filesystem::path &path, std::int64_t first, std::int64_t frames)
{
    detail::WavReader reader;
    std::string message;
    const auto status = reader.open(path, 65536, message);
    INFO(utf8(path) << ": " << message);
    REQUIRE(status == detail::WavOpenStatus::Ok);
    Song song;
    song.sampleRate = reader.sampleRate();
    song.channels = reader.channels();
    if (frames < 0)
        frames = reader.frames() - first;
    REQUIRE(first + frames <= reader.frames());
    std::vector<float> skipped(65536 * static_cast<std::size_t>(song.channels));
    for (auto left = first; left > 0;)
    {
        const auto count = std::min<std::int64_t>(left, 65536);
        REQUIRE(reader.readInterleaved(skipped.data(), static_cast<std::size_t>(count), message));
        left -= count;
    }
    song.samples.resize(static_cast<std::size_t>(frames * song.channels));
    REQUIRE(reader.readInterleaved(song.samples.data(), static_cast<std::size_t>(frames), message));
    return song;
}

std::string utf8(const std::filesystem::path &path)
{
    return detail::pathToUtf8(path);
}

RunningProgram::RunningProgram(const std::string &program, const std::vector<std::string> &arguments)
    : process_(std::make_unique<juce::ChildProcess>())
{
    juce::StringArray command;
    command.add(juce::String::fromUTF8(program.c_str()));
    for (const auto &argument : arguments)
        command.add(juce::String::fromUTF8(argument.c_str()));
    REQUIRE(process_->start(command, juce::ChildProcess::wantStdOut));
}

RunningProgram::~RunningProgram()
{
    process_->kill();
}

std::string RunningProgram::nextLine()
{
    std::string line;
    for (char letter = 0; process_->readProcessOutput(&letter, 1) == 1 && letter != '\n';)
        if (letter != '\r')
            line += letter;
    if (!line.empty())
        lines_.push_back(line);
    return line;
}

void RunningProgram::kill()
{
    REQUIRE(process_->kill());
    REQUIRE(process_->waitForProcessToFinish(2000));
}

Finished RunningProgram::finish()
{
    while (!nextLine().empty())
        ;
    REQUIRE(process_->waitForProcessToFinish(10000));
    return {static_cast<int>(process_->getExitCode()), lines_};
}

std::string separatorProgram()
{
    return DEEJAI_SEPARATOR_PROGRAM;
}

std::string thisProgram()
{
    return juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName().toStdString();
}

std::vector<std::string> falseModel(const std::string &kind, const std::string &failWriteAfter)
{
    return {"--as-program", kind, failWriteAfter};
}

void limitMemory(std::uint64_t bytes)
{
#if defined(_WIN32)
    // It stays with the process until the end.
    static const HANDLE job = [] {
        const HANDLE created = ::CreateJobObjectW(nullptr, nullptr);
        REQUIRE(created);
        REQUIRE(::AssignProcessToJobObject(created, ::GetCurrentProcess()));
        return created;
    }();
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY;
    limits.ProcessMemoryLimit = static_cast<SIZE_T>(bytes);
    REQUIRE(::SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)));
#else
    rlimit limits{};
    REQUIRE(::getrlimit(RLIMIT_AS, &limits) == 0);
    limits.rlim_cur = std::min<rlim_t>(bytes, limits.rlim_max);
    REQUIRE(::setrlimit(RLIMIT_AS, &limits) == 0);
#endif
}
} // namespace deejai::separator::test
