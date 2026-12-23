#include "PathUtils.h"
#include "ProjectSession.h"

#include <chrono>
#include <iostream>
#include <thread>

// Second copy of the app for the tests about sharing a project:
//   storage_project_holder <project_dir> [<go_file>]
// Prints "ready", waits for go_file when there is one, opens the project and prints "open" or "refused <code>".
// Keeps an open project open until the parent kills this process.
int main(int argc, char **argv)
{
    using namespace deejai;
    using namespace deejai::storage;
    if (argc < 2)
        return 2;

    // A parent that crashed must not leave this process behind.
    const auto giveUp = std::chrono::steady_clock::now() + std::chrono::seconds(60);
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
