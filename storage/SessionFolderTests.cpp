#include "PathUtils.h"
#include "ProjectModel.h"
#include "SessionFolder.h"

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <juce_core/juce_core.h>
#include <map>
#include <string>
#include <thread>

// Acceptance tests of the cleanup in ADR 0010: opening the app deletes what old sessions left, and nothing else.

namespace
{
using namespace deejai;
using namespace deejai::storage;
using Path = std::filesystem::path;
using std::filesystem::exists;

struct TempDir
{
    const Path path = std::filesystem::temp_directory_path() / ("deejai-session-test-" + generateId());

    TempDir()
    {
        REQUIRE(std::filesystem::create_directories(path));
    }
    ~TempDir()
    {
        std::error_code ec;
        removeAllLong(path, ec);
    }
};

void write(const Path &file)
{
    std::filesystem::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << "written by " << file.filename();
    REQUIRE(std::filesystem::is_regular_file(file));
}

// Another way into the folder `to`.
void makeLink(Path link, const Path &to)
{
#if defined(_WIN32)
    link.make_preferred();     // mklink takes a slash for an option.
    juce::ChildProcess mklink; // A junction needs no special permission, unlike a symbolic link.
    REQUIRE(mklink.start(juce::StringArray{"cmd.exe", "/c", "mklink", "/J", link.c_str(), to.c_str()}));
    REQUIRE(mklink.waitForProcessToFinish(10000));
#else
    std::filesystem::create_directory_symlink(to, link);
#endif
    REQUIRE(std::filesystem::equivalent(link, to));
}

// Every file and folder, with what each file holds.
std::map<Path, std::string> contentsOf(const Path &dir)
{
    std::map<Path, std::string> found;
    for (const auto &entry : std::filesystem::recursive_directory_iterator(dir))
    {
        std::ifstream file(entry.path(), std::ios::binary);
        found[entry.path()] = entry.is_regular_file() ? std::string(std::istreambuf_iterator(file), {}) : "folder";
    }
    return found;
}

// While another thread deletes a folder, Windows denies access to it for an instant. That is not gone yet, and exists()
// would throw or say that it is.
bool isGone(const Path &path)
{
    std::error_code ec;
    return std::filesystem::status(path, ec).type() == std::filesystem::file_type::not_found;
}
} // namespace

TEST_CASE("Opening the app deletes what old sessions left and nothing else", "[storage][sessionFolder]")
{
    const TempDir temp;
    const auto root = temp.path / "Projects", outside = temp.path / "outside";
    const auto newSession = [&] { return root / generateId(); };
    write(outside / "media/theirs.wav");

    const auto saved = newSession(), recoverable = newSession(), touched = newSession(), inUse = newSession();
    for (const auto &dir : {saved, recoverable, touched, inUse, root / "My mixes"})
        write(dir / "media/song.wav");
    write(saved / "projeto.json");
    write(recoverable / "backups/autosave-20261223-210000-000.json");
    write(touched / "notes.txt");
    write(newSession()); // A file, not a folder.
    makeLink(newSession(), outside);
    auto open = FolderLock::acquire(inUse, nullptr).lock;
    REQUIRE(open != nullptr);
    const auto kept = contentsOf(temp.path);

    const auto old = newSession();
    for (const auto *file : {"media/song.wav", "cache/analise/song.json", "stems/voice.wav"})
        write(old / file);
    makeLink(old / "media/link", outside);
    std::filesystem::create_directory(newSession()); // Closed before any song came in.

    removeOldSessions(root, true);
    CHECK(exists(old)); // The app is closing.
    removeOldSessions(root, false);
    CHECK(contentsOf(temp.path) == kept);

    open.reset();
    removeOldSessions(root, false);
    CHECK_FALSE(exists(inUse));
}

TEST_CASE("A session cleans up when it opens and keeps its own folder until it closes", "[storage][sessionFolder]")
{
    const TempDir temp;
    const auto dir = temp.path / generateId(), old = temp.path / generateId();
    write(old / "media/song.wav");
    {
        const SessionFolder session(dir);
        CHECK(exists(dir));
        write(dir / "media/song.wav");
        for (int i = 0; i < 1000 && !isGone(old); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(isGone(old));
        removeOldSessions(temp.path, false);
        CHECK(exists(dir / "media/song.wav"));
    }
    removeOldSessions(temp.path, false);
    CHECK_FALSE(exists(dir));
}

TEST_CASE("Another window never finds a new folder without its lock", "[storage][sessionFolder]")
{
    const TempDir temp;
    int unlocked = 0;
    for (int i = 0; i < 200; ++i)
    {
        const auto dir = temp.path / generateId();
        std::atomic<bool> opened = false;
        std::thread other([&] {
            std::error_code ec;
            while (!exists(dir, ec) && !opened)
            {
            }
            unlocked += !FolderLock::acquire(dir, nullptr).inUse;
        });
        const SessionFolder session(dir);
        opened = true;
        other.join();
    }
    CHECK(unlocked == 0);
}

TEST_CASE("A session keeps what its folder already had", "[storage][sessionFolder]")
{
    const TempDir temp;
    const auto dir = temp.path / generateId();
    write(dir / "media/song.wav");
    const auto before = contentsOf(temp.path);
    const SessionFolder session(dir);
    removeOldSessions(temp.path, false);
    CHECK(contentsOf(temp.path) == before);
}

TEST_CASE("A folder that cannot be renamed is locked all the same", "[storage][sessionFolder]")
{
    const TempDir temp;
    const auto dir = temp.path / generateId();
    auto unnamed = dir;
    unnamed += ".new";
    write(unnamed / "held");
    const std::ifstream held(unnamed / "held"); // Windows does not rename a folder with an open file.
    const SessionFolder session(dir);
    removeOldSessions(temp.path, false);
    CHECK(exists(dir));
}

TEST_CASE("The app opens even when it cannot create the folder or list the others", "[storage][sessionFolder]")
{
    const TempDir temp;
    write(temp.path / "Projects");
    const auto before = contentsOf(temp.path);
    {
        const SessionFolder session(temp.path / "Projects" / generateId());
    }
    removeOldSessions(temp.path / "Projects", false);
    removeOldSessions(temp.path / "missing", false);
    CHECK(contentsOf(temp.path) == before);
}
