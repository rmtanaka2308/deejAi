#pragma once

namespace deejai
{
// The bridge and everything it starts, directly or not, so that all of it ends together.
//
// Windows: a Job Object that only the app holds. The system ends the whole job when the app closes it,
// even if the app crashed.
//
// Linux: the process group of the bridge, which start() makes its leader. The app ends the group; if only
// the app dies, the bridge notices and does it (process.ts). Two cases are not covered: the app and the
// bridge dying at the same moment, and a process that moves itself to another group.
class ProcessTree
{
  public:
    ProcessTree() = default;
    ~ProcessTree();
    ProcessTree(const ProcessTree &) = delete;
    ProcessTree &operator=(const ProcessTree &) = delete;

    // Takes a bridge that has not started any agent yet, because only what it starts from now on is
    // included. Returns false if the system refuses.
    bool adopt(int bridgePid);

    // Ends the bridge and everything it started, without waiting.
    void end();

  private:
#if defined(_WIN32)
    void *job_ = nullptr;
#else
    int group_ = 0;
#endif
};
} // namespace deejai
