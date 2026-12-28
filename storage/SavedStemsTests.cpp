#include "PathUtils.h"
#include "ProjectSession.h"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <vector>

// What was separated from the songs goes along when the project is saved (#489), and never stops a save (#445).

namespace
{
using namespace deejai;
using namespace deejai::storage;
using Path = std::filesystem::path;

void write(const Path &file, const std::string &content)
{
    std::filesystem::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << content;
}

std::string read(const Path &file)
{
    std::ifstream stream(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), {}};
}

struct Saving
{
    const Path root = std::filesystem::temp_directory_path() / ("deejai-stems-" + generateId());
    const Path unsaved = root / "unsaved", saved = root / "saved", copy = root / "copy";
    // Runs before each file is copied, and refuses it by returning false.
    std::function<bool(const Path &)> beforeCopy = [](const Path &) { return true; };
    // How many times each song was read to know the name of its stems.
    std::map<std::string, int> asked;
    std::optional<ProjectSession> session;

    Saving()
    {
        ProjectSession::Options options;
        options.stemsFolderOf = [this](const Path &wav) -> std::optional<std::string> {
            const auto sound = read(wav);
            ++asked[sound];
            return "stems-of-" + sound;
        };
        options.copyFileHook = [this](const Path &from, const Path &to) {
            std::error_code error;
            const bool allowed = beforeCopy(from);
            // Like a full disk, it leaves a piece of the file behind.
            if (!allowed)
                write(to, read(from).substr(0, 1));
            if (allowed && copyFileLong(from, to, error))
                return OperationResult::success();
            return OperationResult::failure({StorageErrorCode::IoError, pathToUtf8(to), "Not copied"});
        };
        session.emplace(std::move(options));
        session->setUnsavedFolder(unsaved);
    }
    ~Saving()
    {
        session.reset();
        std::error_code ignored;
        removeAllLong(root, ignored);
    }

    // A song in the queue. Its sound is its name.
    Id add(const std::string &name)
    {
        write(unsaved / "media" / (name + ".wav"), name);
        const auto media = generateId(), entry = generateId();
        REQUIRE(session->bus().execute(ImportMediaCommand{media, "media/" + name + ".wav", "hash", 48000}).ok);
        REQUIRE(session->bus().execute(AddToQueueCommand{entry, name + ".wav"}).ok);
        REQUIRE(session->bus().execute(LinkQueueEntryCommand{entry, media, {}}).ok);
        return entry;
    }
    static void separate(const Path &project, const std::string &folder)
    {
        for (const auto *file : {"bass.flac", "drums.flac", "manifest.json", "other.flac", "vocals.flac"})
            write(project / "stems" / folder / file, folder + " " + file);
    }
    static bool isWhole(const Path &project, const std::string &folder)
    {
        return std::ranges::all_of(
            std::vector{"bass.flac", "drums.flac", "manifest.json", "other.flac", "vocals.flac"},
            [&](const char *file) { return read(project / "stems" / folder / file) == folder + " " + file; });
    }
    // Everything directly in stems/, also what is hidden or half made.
    static std::vector<std::string> stemsIn(const Path &project)
    {
        std::vector<std::string> names;
        for (const auto &item : std::filesystem::directory_iterator(project / "stems"))
            names.push_back(pathToUtf8(item.path().filename()));
        std::ranges::sort(names);
        return names;
    }
    static bool isOf(const Path &file, const std::string &folder)
    {
        return file.parent_path().filename() == folder;
    }
};
using Names = std::vector<std::string>;
} // namespace

TEST_CASE_METHOD(Saving, "The first save takes what was separated from the songs of the mix, and nothing else",
                 "[storage][savedStems]")
{
    add("a");
    const auto left = add("left");
    add("plain");
    separate(unsaved, "stems-of-a");
    // The name of a song whose old folder could not be deleted.
    separate(unsaved, "stems-of-a-2");
    separate(unsaved, "stems-of-left");
    separate(unsaved, "stems-of-ab");
    separate(unsaved, ".deejai-media-0123456789abcdef0123456789abcdef.tmp");
    // The project still knows the song, because an undo may bring it back.
    REQUIRE(session->bus().execute(RemoveFromQueueCommand{left}).ok);

    REQUIRE(session->saveProjectAs(saved).ok);
    CHECK(stemsIn(saved) == Names{"stems-of-a", "stems-of-a-2"});
    CHECK(isWhole(saved, "stems-of-a"));
    CHECK(isWhole(saved, "stems-of-a-2"));
    CHECK(stemsIn(unsaved).size() == 5);

    // This one was being separated during the save, so it ended in the folder of before.
    separate(unsaved, "stems-of-plain");
    // And the cache took this one out to respect its limit.
    std::filesystem::remove_all(saved / "stems" / "stems-of-a-2");
    REQUIRE(session->saveProject().ok);
    CHECK(stemsIn(saved) == Names{"stems-of-a", "stems-of-plain"});
    CHECK(isWhole(saved, "stems-of-plain"));

    // Reading a whole song takes time, so each one is read only once.
    REQUIRE(session->saveProject().ok);
    for (const auto &[song, times] : asked)
    {
        CAPTURE(song);
        CHECK(times == 1);
    }
}

// #537. The name of a part has where it starts and ends in the song.
TEST_CASE_METHOD(Saving, "The first save also takes the parts of a song, and each one keeps its name",
                 "[storage][savedStems]")
{
    add("a");
    const Names parts{"stems-of-a-4800000-5976000", "stems-of-a-4800000-5976000-2", "stems-of-a-96000-1272000"};
    for (const auto &part : parts)
        separate(unsaved, part);
    // Of a song that is not in the project, and what is not of this app.
    separate(unsaved, "stems-of-b-96000-1272000");
    separate(unsaved, "stems-of-a-96000-draft");

    REQUIRE(session->saveProjectAs(saved).ok);
    REQUIRE(std::filesystem::exists(saved / "stems"));
    CHECK(stemsIn(saved) == parts);
    for (const auto &part : parts)
        CHECK(isWhole(saved, part));
}

TEST_CASE_METHOD(Saving, "The first save leaves what the cache would never take for stems", "[storage][savedStems]")
{
    add("a");
    separate(unsaved, "stems-of-a");
    for (const char *numbers :
         {"-2026-12", "-2026", "-5-5", "-0100-0200", "-1", "-100-200-1", "-1-1234567890123456789"})
        separate(unsaved, std::string("stems-of-a") + numbers);

    REQUIRE(session->saveProjectAs(saved).ok);
    CHECK(stemsIn(saved) == Names{"stems-of-a"});
}

TEST_CASE_METHOD(Saving, "Stems that cannot be copied do not stop the first save, and go along in the next one",
                 "[storage][savedStems]")
{
    add("a");
    add("b");
    separate(unsaved, "stems-of-a");
    separate(unsaved, "stems-of-b");
    beforeCopy = [](const Path &file) { return !isOf(file, "stems-of-a") || file.filename() != "manifest.json"; };

    REQUIRE(session->saveProjectAs(saved).ok);
    CHECK_FALSE(session->hasUnsavedChanges());
    CHECK(stemsIn(saved) == Names{"stems-of-b"});
    CHECK(isWhole(saved, "stems-of-b"));

    beforeCopy = [](const Path &) { return true; };
    REQUIRE(session->saveProject().ok);
    CHECK(stemsIn(saved) == Names{"stems-of-a", "stems-of-b"});
    CHECK(isWhole(saved, "stems-of-a"));
}

TEST_CASE_METHOD(Saving, "A song that leaves the stems in the middle of Save As does not stop it",
                 "[storage][savedStems]")
{
    add("a");
    REQUIRE(session->saveProjectAs(saved).ok);
    separate(saved, "stems-of-a");
    separate(saved, "stems-of-b");
    separate(saved, "stems-of-c");
    write(saved / "stems" / "notes.txt", "mine");
    write(saved / "stems" / "mine" / "deep" / "take.wav", "mine");
    int copied = 0;
    beforeCopy = [&](const Path &file) {
        // As the cache does it: the song loses its name at once, and then its files.
        if (isOf(file, "stems-of-b") && ++copied == 3)
        {
            const auto gone = saved / "stems" / ".deejai-media-0123456789abcdef0123456789abcdef.tmp";
            std::filesystem::rename(saved / "stems" / "stems-of-b", gone);
            std::filesystem::remove_all(gone);
        }
        return true;
    };

    const auto result = session->saveProjectAs(copy);
    INFO((result.error ? result.error->message : ""));
    REQUIRE(result.ok);
    CHECK(copied == 3);
    CHECK(session->projectDirectory() == copy);
    // From a folder of the person everything else goes along, and nothing of the song that left.
    CHECK(stemsIn(copy) == Names{"mine", "notes.txt", "stems-of-a", "stems-of-c"});
    CHECK(isWhole(copy, "stems-of-a"));
    CHECK(isWhole(copy, "stems-of-c"));
    CHECK(read(copy / "stems" / "notes.txt") == "mine");
    CHECK(read(copy / "stems" / "mine" / "deep" / "take.wav") == "mine");
}

TEST_CASE_METHOD(Saving, "A song that cannot be copied still stops a save, wherever it is", "[storage][savedStems]")
{
    add("a");
    REQUIRE(session->saveProjectAs(saved).ok);
    // Whoever made the project may have imported a file that was already in stems/.
    write(saved / "stems" / "voice.wav", "voice");
    REQUIRE(session->bus().execute(ImportMediaCommand{generateId(), "stems/voice.wav", "hash", 48000}).ok);
    const std::string refused = GENERATE("a.wav", "voice.wav");
    CAPTURE(refused);
    beforeCopy = [&](const Path &file) { return file.filename() != refused; };

    const auto result = session->saveProjectAs(copy);
    REQUIRE_FALSE(result.ok);
    CHECK(result.error->code == StorageErrorCode::IoError);
    CHECK_FALSE(std::filesystem::exists(copy));
    CHECK(session->projectDirectory() == saved);
}
