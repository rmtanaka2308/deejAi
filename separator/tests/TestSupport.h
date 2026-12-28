#pragma once

#include "TempFolder.h"
#include "TestSong.h"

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
// This same executable as the program, with a false model: "gains", "mirror", "slow", "endless", "broken", "memory" or
// "priority". failWriteAfter is in bytes, and "-" never fails.
std::vector<std::string> falseModel(const std::string &kind, const std::string &failWriteAfter = "-");
std::string thisProgram();

// How much memory this whole process may ask for from now on, all that it already has included.
void limitMemory(std::uint64_t bytes);
} // namespace deejai::separator::test
