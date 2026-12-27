#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace juce
{
class ChildProcess;
}

namespace deejai::separator::test
{
class TempFolder
{
  public:
    TempFolder();
    ~TempFolder();
    TempFolder(const TempFolder &) = delete;
    TempFolder &operator=(const TempFolder &) = delete;

    const std::filesystem::path &path() const
    {
        return path_;
    }
    // The names of what is inside, in alphabetical order.
    std::vector<std::string> names() const;

  private:
    std::filesystem::path path_;
};

struct Song
{
    int sampleRate = 44100;
    int channels = 2;
    std::vector<float> samples; // interleaved

    std::int64_t frames() const
    {
        return static_cast<std::int64_t>(samples.size()) / channels;
    }
};

// The same on every system, between -0.5 and 0.5.
Song noise(std::int64_t frames, int channels, std::uint32_t seed = 1);

void writeWav(const std::filesystem::path &path, const Song &song);
// Requires the file to be whole. Reads all of it, or only the frames asked for.
Song readWav(const std::filesystem::path &path, std::int64_t first = 0, std::int64_t frames = -1);

std::string utf8(const std::filesystem::path &path);

struct Finished
{
    int code = -1;
    std::vector<std::string> lines;
};

// Another process running the separator.
class RunningProgram
{
  public:
    RunningProgram(const std::string &program, const std::vector<std::string> &arguments);
    ~RunningProgram();

    // Empty when the program ended.
    std::string nextLine();
    void kill();
    Finished finish();

  private:
    std::unique_ptr<juce::ChildProcess> process_;
    std::vector<std::string> lines_;
};

// The real program.
std::string separatorProgram();
// This same executable as the program, with a false model: "gains", "slow", "endless", "broken" or "priority".
// failWriteAfter is in bytes, and "-" never fails.
std::vector<std::string> falseModel(const std::string &kind, const std::string &failWriteAfter = "-");
std::string thisProgram();

// How much of the song goes to each stem of the "gains" model, in the order of the model.
inline constexpr float kGains[] = {0.5f, 0.25f, -0.125f, 2.0f};
} // namespace deejai::separator::test
