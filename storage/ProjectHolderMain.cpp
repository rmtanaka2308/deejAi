#include "FolderLock.h"
#include "PathUtils.h"
#include "ProjectSession.h"

#include <chrono>
#include <iostream>
#include <string_view>
#include <thread>

// Second copy of the app for the tests about sharing a project:
//   storage_project_holder <project_dir> [<go_file>]
//   storage_project_holder --lock <folder_dir>
// Prints "ready", waits for go_file when there is one, opens the project (or acquires the folder lock with --lock)
// and prints "open" / "locked" or "refused <code>". Keeps it held until the parent kills this process.
int main(int argc, char **argv)
{
    using namespace deejai;
    using namespace deejai::storage;
    if (argc < 2)
        return 2;

    // A parent that crashed must not leave this process behind.
    const auto giveUp = std::chrono::steady_clock::now() + std::chrono::seconds(60);

    if (argc >= 3 && std::string_view(argv[1]) == "--lock")
    {
        std::cout << "ready" << std::endl;
        const auto attempt = FolderLock::acquire(utf8ToPath(argv[2]), nullptr);
        if (!attempt.lock)
        {
            std::cout << "refused " << (attempt.inUse ? "in_use" : "unlocked") << std::endl;
            return 1;
        }
        std::cout << "locked" << std::endl;
        while (std::chrono::steady_clock::now() < giveUp)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        return 0;
    }
    std::cout << "ready" << std::endl;
    std::error_code ec;
    while (argc > 2 && !pathExistsLong(utf8ToPath(argv[2]), ec))
    {
        if (std::chrono::steady_clock::now() > giveUp)
            return 3;
        std::this_thread::yield();
    }

    ProjectSession session;
    const auto opened = session.openProject(utf8ToPath(argv[1]));
    if (!opened)
    {
        std::cout << "refused " << static_cast<int>(opened.error->code) << std::endl;
        return 1;
    }
    std::cout << "open" << std::endl;
    while (std::chrono::steady_clock::now() < giveUp)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    return 0;
}
