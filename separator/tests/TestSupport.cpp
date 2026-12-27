#include "TestSupport.h"

#include "PlatformFile.h"
#include "WavReader.h"
#include "WavWriter.h"

#include <catch2/catch_test_macros.hpp>
#include <juce_core/juce_core.h>

#include <algorithm>
#include <random>
#include <thread>

namespace deejai::separator::test
{
namespace detail = deejai::media::detail;

TempFolder::TempFolder()
{
    path_ = std::filesystem::temp_directory_path() / ("deejai_separator_" + juce::Uuid().toString().toStdString()) /
            detail::utf8ToPath("Canções do João");
    std::filesystem::create_directories(path_);
}

TempFolder::~TempFolder()
{
    std::error_code ignored;
    std::filesystem::remove_all(path_.parent_path(), ignored);
}

std::vector<std::string> TempFolder::names() const
{
    std::vector<std::string> names;
    for (const auto &entry : std::filesystem::directory_iterator(path_))
        names.push_back(utf8(entry.path().filename()));
    std::ranges::sort(names);
    return names;
}

Song noise(std::int64_t frames, int channels, std::uint32_t seed)
{
    std::mt19937 random(seed);
    Song song;
    song.channels = channels;
    song.samples.resize(static_cast<std::size_t>(frames * channels));
    for (auto &sample : song.samples)
        sample = static_cast<float>(random() / 4294967296.0 - 0.5);
    return song;
}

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
} // namespace deejai::separator::test
