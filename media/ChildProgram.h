#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace deejai::media::detail
{
// Another program. It ends with this object, without being asked, and with the app, even when the app is killed. It
// receives the environment of the app, except NODE_OPTIONS, which is meant for the Node of the person: a module that is
// gone, for example, would not let ours start.
class ChildProgram
{
  public:
    struct End
    {
        enum class Cause
        {
            // By itself, with this code.
            Exited,
            // It never started, because it or one of its libraries is missing or cannot be opened.
            Missing,
            NoMemory,
            Failed,
        };
        Cause cause = Cause::Failed;
        int code = 0;
    };

    // The first word is the program. Its errors only show up in end().
    explicit ChildProgram(const std::vector<std::filesystem::path> &words);
    ~ChildProgram();

    ChildProgram(const ChildProgram &) = delete;
    ChildProgram &operator=(const ChildProgram &) = delete;

    // Waits for a moment and adds what the program wrote, a piece at a time. False once it has ended and there is
    // nothing more to read.
    bool follow(std::string &written);

    // Only after that.
    End end() const;

  private:
    class Process;
    const std::unique_ptr<Process> process_;
};
} // namespace deejai::media::detail
