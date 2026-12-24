#include "AtomicFile.h"
#include "Autosave.h"
#include "PathUtils.h"
#include "ProjectSession.h"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_tostring.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <juce_core/juce_core.h>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// Acceptance tests of issue #43: two copies of the app never damage the same project. At last, those for reading
// another project before leaving the open one (#117).

// Without this, a failed check prints "{?}" instead of the error code.
template <> struct Catch::StringMaker<std::optional<deejai::StorageErrorCode>>
{
    static std::string convert(const std::optional<deejai::StorageErrorCode> &code)
    {
        return code ? "error " + std::to_string(static_cast<int>(*code)) : "no error";
    }
};

namespace
{
using namespace deejai;
using namespace deejai::storage;
using Path = std::filesystem::path;
using Code = StorageErrorCode;

struct TempDir
{
    Path path = std::filesystem::temp_directory_path() / utf8ToPath("deejai-in-use-test-" + generateId());

    TempDir()
    {
        std::error_code ec;
        createDirectoriesLong(path, ec);
        REQUIRE_FALSE(ec);
    }
    ~TempDir()
    {
        std::error_code ec;
        removeAllLong(path, ec);
    }
};

juce::String toJuce(const Path &path)
{
    return juce::String::fromUTF8(pathToUtf8(path).c_str());
}

// A second copy of the app, in a process of its own.
class OtherApp
{
  public:
    explicit OtherApp(const Path &project, const Path &goFile = {})
    {
        juce::StringArray command{toJuce(utf8ToPath(STORAGE_PROJECT_HOLDER_PATH)), toJuce(project)};
        if (!goFile.empty())
            command.add(toJuce(goFile));
        REQUIRE(process_.start(command, juce::ChildProcess::wantStdOut));
        REQUIRE(readLine() == "ready");
    }
    ~OtherApp()
    {
        crash();
    }

    // Waits for the line, or for the process to end. The process ends by itself after a minute.
    std::string readLine()
    {
        std::string line;
        for (char c = 0; process_.readProcessOutput(&c, 1) == 1 && c != '\n';)
            if (c != '\r')
                line.push_back(c);
        return line;
    }

    void crash()
    {
        if (!process_.isRunning())
            return;
        process_.kill();
        process_.waitForProcessToFinish(5000);
    }

  private:
    juce::ChildProcess process_;
};

std::string readFile(const Path &file)
{
    auto read = readFileBounded(file, kMaxProjectFileBytes);
    REQUIRE(read.ok);
    return read.content;
}

void writeFile(const Path &file, const std::string &content)
{
    std::ofstream out(toNativeLongPath(file), std::ios::binary | std::ios::trunc);
    out << content;
    out.close();
    REQUIRE(out.good());
}

std::string replaced(std::string text, const std::string &from, const std::string &to)
{
    const auto at = text.find(from);
    REQUIRE(at != std::string::npos);
    return text.replace(at, from.size(), to);
}

// Everything in a folder with its dates, one line each, to prove that nobody touched it.
std::vector<std::string> contentsOf(const Path &dir)
{
    std::vector<std::string> found;
    const auto add = [&](const Path &path) {
        const auto date = std::filesystem::last_write_time(path).time_since_epoch().count();
        found.push_back(pathToUtf8(path) + " " + std::to_string(date) + " " +
                        (std::filesystem::is_directory(path) ? "" : readFile(path)));
    };
    add(dir);
    for (const auto &entry : std::filesystem::recursive_directory_iterator(dir))
        add(entry.path());
    std::sort(found.begin(), found.end());
    return found;
}

std::vector<Path> otherPathsTo(const Path &dir)
{
    const auto link = dir.parent_path() / "link";
    std::vector<Path> paths{dir.parent_path() / "x" / ".." / dir.filename(), link};
#if defined(_WIN32)
    juce::ChildProcess mklink; // A junction needs no special permission, unlike a symbolic link.
    REQUIRE(mklink.start(juce::StringArray{"cmd.exe", "/c", "mklink", "/J", toJuce(link), toJuce(dir)}));
    REQUIRE(mklink.waitForProcessToFinish(10000));
    auto upper = dir.wstring();
    std::transform(upper.begin(), upper.end(), upper.begin(), ::towupper);
    paths.push_back(upper);
#else
    std::filesystem::create_directory_symlink(dir, link);
#endif
    REQUIRE(std::filesystem::equivalent(dir, link));
    return paths;
}

ProjectInit named(const std::string &name)
{
    return {generateId(), name, 48000, 120.0, {4, 4}};
}

void makeProject(const Path &dir, const std::string &name = "Original")
{
    ProjectSession session;
    REQUIRE(session.createProject(dir, named(name)).ok);
}

void addTrack(ProjectSession &session, const std::string &name)
{
    REQUIRE(session.bus().execute(AddTrackCommand{generateId(), name}).ok);
}

// Empty when the operation worked.
template <class Result> std::optional<Code> errorOf(const Result &result)
{
    if (result.ok)
        return std::nullopt;
    REQUIRE(result.error.has_value());
    CHECK_FALSE(result.error->message.empty());
    return result.error->code;
}

std::optional<Code> save(ProjectSession &session, bool async,
                         ExternalChangePolicy policy = ExternalChangePolicy::Refuse)
{
    if (!async)
        return errorOf(session.saveProject(policy));
    OperationResult result;
    session.saveProjectAsync([&](OperationResult r) { result = std::move(r); }, policy);
    session.waitForPendingOperations();
    return errorOf(result);
}

struct FakeClock
{
    std::chrono::milliseconds passed{0};

    SessionClock clock()
    {
        return {[this] { return SteadyTimePoint(passed); },
                [this] { return SystemTimePoint(std::chrono::seconds(1797696000) + passed); }};
    }
};

// A session whose clock and disk writes the test controls.
struct ControlledSession
{
    FakeClock time;
    std::function<void()> beforeNextSwap; // Runs once, when the new file is ready and about to replace the old one.
    std::optional<StorageError> failDirSync;
    AutosaveEvent lastAutosave;
    std::optional<ProjectSession> session;

    explicit ControlledSession(std::size_t maxAutosaves = kMaxAutosaveFiles)
    {
        ProjectSession::Options options;
        options.clock = time.clock();
        options.maxAutosaveFiles = maxAutosaves;
        options.atomicWriteOptions.faultHook = [this](AtomicWriteStage stage,
                                                      const Path &) -> std::optional<StorageError> {
            if (stage == AtomicWriteStage::Swap && beforeNextSwap)
                std::exchange(beforeNextSwap, nullptr)();
            return stage == AtomicWriteStage::DirSync ? std::exchange(failDirSync, std::nullopt) : std::nullopt;
        };
        session.emplace(std::move(options));
        session->setAutosaveCallback([this](const AutosaveEvent &event) { lastAutosave = event; });
    }

    void editAndAutosave()
    {
        addTrack(*session, "Autosaved");
        time.passed += kDefaultAutosaveInterval;
        REQUIRE(session->pollAutosave());
        session->waitForPendingOperations();
    }
};
} // namespace

TEST_CASE("A project open in another process is refused, and nothing is touched or lost", "[storage][in-use]")
{
    TempDir temp;
    const auto busy = temp.path / "Busy project", mine = temp.path / "mine";
    makeProject(busy);
    ProjectSession session;
    REQUIRE(session.createProject(mine, named("Mine")).ok);
    addTrack(session, "Not saved yet");
    const auto unsaved = session.bus().snapshot();

    auto paths = otherPathsTo(busy);
    paths.push_back(busy);
    const auto untouched = contentsOf(busy);
    OtherApp other(busy);
    REQUIRE(other.readLine() == "open");

    for (const auto &path : paths)
    {
        CAPTURE(pathToUtf8(path));
        CHECK(errorOf(session.openProject(path)) == Code::ProjectInUse);
        CHECK(errorOf(session.createProject(path, named("New"))) == Code::ProjectInUse);
        CHECK(errorOf(session.saveProjectAs(path)) == Code::ProjectInUse);
    }
    std::optional<Code> async;
    session.openProjectAsync(busy, [&](const OpenResult &result) { async = errorOf(result); });
    session.waitForPendingOperations();
    CHECK(async == Code::ProjectInUse);

    CHECK(session.projectDirectory() == mine);
    CHECK(session.hasUnsavedChanges());
    CHECK(session.bus().snapshot() == unsaved);
    CHECK(contentsOf(busy) == untouched);
}

TEST_CASE("A project opens normally right after the program that had it open crashed", "[storage][in-use][crash]")
{
    TempDir temp;
    const auto dir = temp.path / "project";
    makeProject(dir);
    const auto before = contentsOf(dir);
    OtherApp other(dir);
    REQUIRE(other.readLine() == "open");

    ProjectSession session;
    CHECK(errorOf(session.openProject(dir)) == Code::ProjectInUse);
    // Nothing on disk says "in use", so nothing outlives a power cut or reaches another computer through a synced
    // folder.
    CHECK(contentsOf(dir) == before);

    other.crash();
    CHECK(errorOf(session.openProject(dir)) == std::nullopt);
    addTrack(session, "After the crash");
    CHECK(save(session, false) == std::nullopt);
}

TEST_CASE("Only one of several processes opening a project at once gets it", "[storage][in-use]")
{
    TempDir temp;
    const auto dir = temp.path / "project";
    makeProject(dir);
    const auto refused = "refused " + std::to_string(static_cast<int>(Code::ProjectInUse));
    for (int round = 0; round < 3; ++round)
    {
        CAPTURE(round);
        const auto go = temp.path / utf8ToPath("go-" + std::to_string(round));
        std::vector<std::unique_ptr<OtherApp>> apps;
        for (int i = 0; i < 4; ++i)
            apps.push_back(std::make_unique<OtherApp>(dir, go));
        writeFile(go, "go");
        std::vector<std::string> answers;
        for (const auto &app : apps)
            answers.push_back(app->readLine());
        std::sort(answers.begin(), answers.end());
        CHECK(answers == std::vector<std::string>{"open", refused, refused, refused});
    }
}

TEST_CASE("Two sessions of one process never share a project, and leaving it frees it", "[storage][in-use]")
{
    TempDir temp;
    const auto a = temp.path / "a", copy = temp.path / "copy", fresh = temp.path / "fresh", b = temp.path / "b";
    makeProject(a);
    makeProject(b);
    std::vector<std::function<void()>> undelivered;
    ProjectSession::Options options;
    options.dispatcher = [&](std::function<void()> completion) { undelivered.push_back(std::move(completion)); };
    auto first = std::make_unique<ProjectSession>(std::move(options));
    ProjectSession second;

    REQUIRE(first->openProject(a).ok);
    CHECK(errorOf(second.openProject(a)) == Code::ProjectInUse);
    for (const auto &path : otherPathsTo(a))
        CHECK(errorOf(first->openProject(path)) == std::nullopt); // Reopening its own project.
    CHECK(errorOf(first->openProject(temp.path / "nothing")) == Code::InvalidPath);
    CHECK(errorOf(second.openProject(a)) == Code::ProjectInUse); // The failed switch kept the project.

    // A program started now, such as an analysis, must not keep the folder in use after the session leaves it.
    OtherApp unrelated(b);
    REQUIRE(unrelated.readLine() == "open");

    CHECK(errorOf(first->saveProjectAs(copy)) == std::nullopt);
    CHECK(errorOf(second.openProject(a)) == std::nullopt);
    CHECK(errorOf(second.openProject(copy)) == Code::ProjectInUse);
    CHECK(errorOf(first->createProject(fresh, named("Fresh"))) == std::nullopt);
    CHECK(errorOf(second.openProject(copy)) == std::nullopt);

    // Destroyed after opening `a`, before the app received the answer.
    first->openProjectAsync(a);
    first.reset();
    CHECK(errorOf(second.openProject(a)) == std::nullopt);
    CHECK(errorOf(second.openProject(fresh)) == std::nullopt);
}

TEST_CASE("Saving keeps a project file changed by someone else until told otherwise", "[storage][in-use]")
{
    enum Change
    {
        Longer,
        SameSizeAndDate,
        RightBeforeTheSwap,
    };
    const auto change = GENERATE(Longer, SameSizeAndDate, RightBeforeTheSwap);
    const bool async = GENERATE(false, true);
    CAPTURE(change, async);

    TempDir temp;
    const auto dir = temp.path / "project", file = dir / utf8ToPath(kProjectFileName);
    ControlledSession controlled;
    auto &session = *controlled.session;
    REQUIRE(session.createProject(dir, named("Original")).ok);
    addTrack(session, "Mine");
    const auto theirs = replaced(readFile(file), "Original", change == Longer ? "Changed outside" : "Changed!");
    const auto changeOutside = [&] {
        const auto date = std::filesystem::last_write_time(file);
        writeFile(file, theirs);
        if (change != Longer)
            std::filesystem::last_write_time(file, date);
    };
    if (change == RightBeforeTheSwap)
        controlled.beforeNextSwap = changeOutside;
    else
        changeOutside();

    CHECK(save(session, async) == Code::ProjectChangedOnDisk);
    CHECK(save(session, async) == Code::ProjectChangedOnDisk); // Insisting is not a confirmation.
    CHECK(readFile(file) == theirs);
    CHECK(session.hasUnsavedChanges());
    for (const auto &entry : std::filesystem::directory_iterator(dir))
        CHECK_FALSE(isOwnedTempFileName(pathToUtf8(entry.path().filename()), kProjectFileName));

    SECTION("overwriting on purpose")
    {
        CHECK(save(session, async, ExternalChangePolicy::Overwrite) == std::nullopt);
        CHECK(readFile(file).find("Mine") != std::string::npos);
        CHECK_FALSE(session.hasUnsavedChanges());
        addTrack(session, "Next");
        CHECK(save(session, async) == std::nullopt);
    }
    SECTION("saving in another folder keeps both versions")
    {
        CHECK(errorOf(session.saveProjectAs(temp.path / "copy")) == std::nullopt);
        CHECK(readFile(file) == theirs);
        addTrack(session, "Next");
        CHECK(save(session, async) == std::nullopt);
    }
    SECTION("reopening takes the other version")
    {
        CHECK(errorOf(session.openProject(dir)) == std::nullopt);
        CHECK(session.bus().snapshot().name != "Original");
        addTrack(session, "Next");
        CHECK(save(session, async) == std::nullopt);
    }
}

TEST_CASE("What the session did itself never looks like a change by someone else", "[storage][in-use]")
{
    TempDir temp;
    const auto dir = temp.path / "project", file = dir / utf8ToPath(kProjectFileName);
    ControlledSession controlled;
    auto &session = *controlled.session;
    REQUIRE(session.createProject(dir, named("Original")).ok);
    const auto original = readFile(file);
    addTrack(session, "First");

    SECTION("saves in a row, even before the first answer arrives")
    {
        std::vector<std::optional<Code>> answers;
        for (int i = 0; i < 3; ++i)
        {
            addTrack(session, "Queued");
            session.saveProjectAsync([&](const OperationResult &result) { answers.push_back(errorOf(result)); });
        }
        session.waitForPendingOperations();
        CHECK(answers == std::vector<std::optional<Code>>(3));
        CHECK(save(session, false) == std::nullopt);
    }
    SECTION("a file with only a new date")
    {
        std::filesystem::last_write_time(file, std::filesystem::last_write_time(file) + std::chrono::hours(1));
        CHECK(save(session, false) == std::nullopt);
    }
    SECTION("a recovered backup, which still notices a real change")
    {
        controlled.editAndAutosave();
        const auto backup = controlled.lastAutosave.backupPath;
        CHECK(errorOf(session.openBackup(backup)) == std::nullopt);
        CHECK(save(session, false) == std::nullopt);

        writeFile(file, original);
        CHECK(errorOf(session.openBackup(backup)) == std::nullopt);
        CHECK(save(session, false) == Code::ProjectChangedOnDisk);
        CHECK(readFile(file) == original);
    }
    SECTION("a save that reached the disk but could not be confirmed")
    {
        controlled.failDirSync = StorageError{Code::SwapCompletedWithoutDirSync, "", "Simulated"};
        CHECK(save(session, false) == Code::SwapCompletedWithoutDirSync);
        addTrack(session, "Second");
        CHECK(save(session, false) == std::nullopt);
    }
    SECTION("a missing file is written again, unless another one takes its place first")
    {
        std::filesystem::remove(file);
        CHECK(save(session, false) == std::nullopt);
        CHECK(readFile(file).find("First") != std::string::npos);

        std::filesystem::remove(file);
        controlled.beforeNextSwap = [&] { writeFile(file, original); };
        CHECK(save(session, false) == Code::ProjectChangedOnDisk);
        CHECK(readFile(file) == original);
    }
}

TEST_CASE("Autosave leaves the folder and the backups of another copy alone", "[storage][in-use]")
{
    TempDir temp;
    const auto dir = temp.path / "project", file = dir / utf8ToPath(kProjectFileName);
    ControlledSession controlled(2);
    auto &session = *controlled.session;
    REQUIRE(session.createProject(dir, named("Original")).ok);

    SECTION("after being refused, it keeps saving its own project")
    {
        const auto busy = temp.path / "busy";
        makeProject(busy);
        OtherApp other(busy);
        REQUIRE(other.readLine() == "open");
        const auto untouched = contentsOf(busy);
        CHECK(errorOf(session.openProject(busy)) == Code::ProjectInUse);
        controlled.editAndAutosave();
        CHECK(controlled.lastAutosave.ok);
        CHECK(listAutosaveFiles(dir / "backups").size() == 1);
        CHECK(contentsOf(busy) == untouched);
    }
    SECTION("while the project file is someone else's, no backup is deleted")
    {
        for (const auto *name : {"autosave-20200101-000000-000.json", "autosave-20200101-000200-000.json"})
            writeFile(dir / "backups" / name, readFile(file));
        const auto theirs = replaced(readFile(file), "Original", "Changed!");
        writeFile(file, theirs);

        controlled.editAndAutosave();
        CHECK(controlled.lastAutosave.ok);
        CHECK(listAutosaveFiles(dir / "backups").size() == 3);
        CHECK(readFile(file) == theirs);

        // Once the user decides which version stays, the usual limit is back.
        CHECK(save(session, false, ExternalChangePolicy::Overwrite) == std::nullopt);
        controlled.editAndAutosave();
        CHECK(listAutosaveFiles(dir / "backups").size() == 2);
    }
    SECTION("when another project took the place of the folder, nothing is written there")
    {
        std::filesystem::rename(dir, temp.path / "moved");
        ProjectSession newcomer;
        REQUIRE(newcomer.createProject(dir, named("Newcomer")).ok);
        const auto untouched = contentsOf(dir);

        controlled.editAndAutosave();
        CHECK(errorOf(OperationResult{controlled.lastAutosave.ok, controlled.lastAutosave.error}) ==
              Code::ProjectInUse);
        CHECK(save(session, false, ExternalChangePolicy::Overwrite) == Code::ProjectInUse);
        CHECK(contentsOf(dir) == untouched);
    }
}

TEST_CASE("Where folders cannot be locked, a project still opens and saving still protects it", "[storage][in-use]")
{
    TempDir temp;
    const auto dir = temp.path / "project";
    makeProject(dir);
    ProjectSession::Options options;
    options.simulateNoFolderLock = true;
    ProjectSession first(options), second(options);
    REQUIRE(first.openProject(dir).ok);
    REQUIRE(second.openProject(dir).ok);
    addTrack(first, "First");
    addTrack(second, "Second");
    CHECK(save(first, false) == std::nullopt);
    CHECK(save(second, false) == Code::ProjectChangedOnDisk);
}

namespace
{
// Reads the project while `meanwhile` happens to the open one.
ProjectSession::LoadResult load(
    ProjectSession &session, const Path &dir, const std::function<void()> &meanwhile = [] {})
{
    std::optional<ProjectSession::LoadResult> answer;
    session.loadProjectAsync(dir, [&](ProjectSession::LoadResult result) {
        REQUIRE_FALSE(answer);
        answer = std::move(result);
    });
    meanwhile();
    session.waitForPendingOperations();
    REQUIRE(answer);
    REQUIRE((answer->project == nullptr) == answer->error.has_value());
    return std::move(*answer);
}

std::optional<Code> loadError(ProjectSession &session, const Path &dir)
{
    const auto result = load(session, dir);
    return errorOf(OperationResult{result.project != nullptr, result.error});
}

std::vector<std::string> trackNames(const ProjectSession &session)
{
    std::vector<std::string> names;
    for (const auto &track : session.bus().snapshot().tracks)
        names.push_back(track.name);
    return names;
}
} // namespace

TEST_CASE("A project is read while the open one goes on, and then takes its place at once", "[storage][two-steps]")
{
    TempDir temp;
    const auto a = temp.path / "a", b = temp.path / "b";
    makeProject(a, "A");
    makeProject(b, "B");
    // What the app left behind when it crashed: a copy that is newer than the project, and a file written by halves.
    const auto saved = b / utf8ToPath(kProjectFileName);
    const auto backup = b / "backups" / "autosave-20200101-000000-000.json";
    const auto half = b / utf8ToPath(".projeto.json.deejai-" + std::string(32, 'a') + ".tmp");
    writeFile(backup, replaced(readFile(saved), "\"B\"", "\"Newer\""));
    writeFile(half, "{");
    const auto date = std::filesystem::last_write_time(saved);
    std::filesystem::last_write_time(backup, date + std::chrono::hours(1));
    std::filesystem::last_write_time(half, date - std::chrono::hours(24));
    const auto untouched = contentsOf(b);

    ProjectSession session, other;
    REQUIRE(session.openProject(a).ok);
    std::vector<SessionChangeEvent> events;
    session.addObserver([&](const SessionChangeEvent &event) { events.push_back(event); });
    const auto loaded = load(session, b, [&] {
        addTrack(session, "Saved");
        session.saveProjectAsync([](OperationResult result) { CHECK(result.ok); });
        addTrack(session, "Lost");
    });
    REQUIRE(loaded.project);
    CHECK(session.projectDirectory() == a);
    CHECK(trackNames(session) == std::vector<std::string>{"Saved", "Lost"});
    CHECK(events.size() == 2);
    CHECK(errorOf(other.openProject(b)) == Code::ProjectInUse);

    const auto revision = session.bus().revision();
    REQUIRE(errorOf(session.replaceProject(*loaded.project)) == std::nullopt);
    CHECK(session.projectDirectory() == b);
    CHECK(session.files().directory() == b);
    CHECK(session.bus().snapshot().name == "B");
    CHECK(session.bus().revision() > revision + 1);
    CHECK_FALSE(session.bus().canUndo());
    CHECK_FALSE(session.hasUnsavedChanges());
    REQUIRE(events.size() == 3);
    CHECK(events.back().projectReplaced);
    CHECK(events.back().projectId == session.projectId());
    // The person may still want it.
    REQUIRE(session.newerBackup());
    CHECK(session.newerBackup()->path == backup);
    CHECK(contentsOf(b) == untouched);

    CHECK(errorOf(session.replaceProject(*loaded.project)) == Code::SessionChanged);
    CHECK(errorOf(other.openProject(b)) == Code::ProjectInUse);
    REQUIRE(errorOf(other.openProject(a)) == std::nullopt);
    CHECK(trackNames(other) == std::vector<std::string>{"Saved"});
    addTrack(session, "B goes on");
    CHECK(events.size() == 4);
    CHECK(save(session, true) == std::nullopt);
}

TEST_CASE("A project that cannot be read leaves everything as it was", "[storage][two-steps]")
{
    TempDir temp;
    const auto a = temp.path / "a", b = temp.path / "b", file = b / utf8ToPath(kProjectFileName);
    makeProject(a);
    makeProject(b);
    ProjectSession session, other;
    REQUIRE(session.openProject(a).ok);
    addTrack(session, "Not saved");
    const auto before = session.bus().snapshot();
    const auto revision = session.bus().revision();

    const auto refused = [&](const Path &dir, Code expected) {
        const auto untouched = contentsOf(temp.path);
        CHECK(loadError(session, dir) == expected);
        CHECK(contentsOf(temp.path) == untouched);
    };
    SECTION("because there is no project there")
    {
        refused(temp.path / "nothing", Code::InvalidPath);
        refused({}, Code::InvalidPath);
        std::filesystem::remove(file);
        refused(b, Code::InvalidPath);
    }
    SECTION("because it is damaged")
    {
        writeFile(file, readFile(file).substr(0, 40));
        refused(b, Code::InvalidJson);
    }
    SECTION("because a newer version saved it")
    {
        writeFile(file, replaced(readFile(file), "\"formatVersion\": 1", "\"formatVersion\": 999"));
        refused(b, Code::UnsupportedFormatVersion);
    }
    SECTION("because the disk does not let it")
    {
        std::filesystem::remove(file);
        std::filesystem::create_directory(file);
#if defined(_WIN32)
        refused(b, Code::BusyOrLocked);
#else
        refused(b, Code::IoError);
#endif
    }
    SECTION("because it is open in another window")
    {
        REQUIRE(other.openProject(b).ok);
        refused(b, Code::ProjectInUse);
    }
    SECTION("because it is the open one")
    {
        refused(a, Code::AlreadyOpen);
        for (const auto &path : otherPathsTo(a))
            CHECK(loadError(session, path) == Code::AlreadyOpen);
    }
    CHECK(session.projectDirectory() == a);
    CHECK(session.bus().snapshot() == before);
    CHECK(session.bus().revision() == revision);
    CHECK(session.bus().canUndo());
    CHECK(save(session, true) == std::nullopt);
}

TEST_CASE("A project that was read and not opened is free again", "[storage][two-steps]")
{
    TempDir temp;
    const auto a = temp.path / "a", b = temp.path / "b";
    makeProject(a);
    makeProject(b);
    ProjectSession other;
    {
        ProjectSession session;
        REQUIRE(session.openProject(a).ok);
        auto loaded = load(session, b);
        CHECK(errorOf(other.openProject(b)) == Code::ProjectInUse);
        loaded.project.reset();
        CHECK(errorOf(other.openProject(b)) == std::nullopt);
        CHECK(errorOf(other.openProject(temp.path / "nothing")) == Code::InvalidPath);
        REQUIRE(other.createProject(temp.path / "c", named("C")).ok);
        // The app closes before it receives the answer.
        session.loadProjectAsync(b, [](const auto &) { FAIL("Nobody waits for it anymore"); });
    }
    CHECK(errorOf(other.openProject(b)) == std::nullopt);
}

TEST_CASE("A project does not change while others hear about a change or another change is pending",
          "[storage][two-steps]")
{
    TempDir temp;
    const auto a = temp.path / "a", b = temp.path / "b";
    makeProject(b, "B");
    ProjectSession session;
    REQUIRE(session.createProject(a, named("A")).ok);
    const auto loaded = load(session, b);
    REQUIRE(loaded.project);

    std::vector<std::optional<Code>> refusals;
    const auto token = session.addObserver([&](const SessionChangeEvent &) {
        refusals.push_back(errorOf(session.replaceProject(*loaded.project)));
        refusals.push_back(errorOf(session.startNewProject()));
    });
    addTrack(session, "Edit");
    session.removeObserver(token);
    CHECK(refusals == std::vector<std::optional<Code>>(2, Code::ReentrancyNotAllowed));

    session.saveProjectAsAsync(temp.path / "copy");
    CHECK(errorOf(session.replaceProject(*loaded.project)) == Code::OperationPending);
    CHECK(errorOf(session.startNewProject()) == Code::OperationPending);
    session.waitForPendingOperations();
    CHECK(session.projectDirectory() == temp.path / "copy");

    // None of the refusals spent it.
    CHECK(errorOf(session.replaceProject(*loaded.project)) == std::nullopt);
    CHECK(session.bus().snapshot().name == "B");
}

TEST_CASE("What is still being written of the old project ends in its own folder", "[storage][two-steps]")
{
    TempDir temp;
    const auto a = temp.path / "a", b = temp.path / "b", c = temp.path / "c";
    makeProject(b, "B");
    std::promise<void> writing, goOn;
    ControlledSession controlled;
    auto &session = *controlled.session;
    REQUIRE(session.createProject(a, named("A")).ok);
    const auto loaded = load(session, b);
    REQUIRE(loaded.project);
    const auto untouched = contentsOf(b);

    addTrack(session, "Autosaved");
    controlled.time.passed += kDefaultAutosaveInterval;
    controlled.beforeNextSwap = [&] {
        writing.set_value();
        goOn.get_future().wait();
    };
    REQUIRE(session.pollAutosave());
    writing.get_future().wait();
    // Does not wait for the disk.
    REQUIRE(errorOf(session.replaceProject(*loaded.project)) == std::nullopt);
    ProjectSession other;
    CHECK(errorOf(other.openProject(a)) == Code::ProjectInUse);
    goOn.set_value();
    session.waitForPendingOperations();

    CHECK(listAutosaveFiles(a / "backups").size() == 1);
    CHECK(contentsOf(b) == untouched);
    CHECK(errorOf(other.openProject(a)) == std::nullopt);
    addTrack(session, "Other");
    CHECK(save(session, true) == std::nullopt);
    CHECK(errorOf(session.saveProjectAs(c)) == std::nullopt);
    CHECK(errorOf(other.openProject(b)) == std::nullopt);
}

TEST_CASE("A new project starts empty and without a folder, and can be saved", "[storage][two-steps]")
{
    TempDir temp;
    const auto a = temp.path / "a", unsaved = temp.path / "unsaved", b = temp.path / "b";
    ProjectSession session, other;
    REQUIRE(session.createProject(a, named("A")).ok);
    addTrack(session, "Lost");
    const auto id = session.projectId();
    const auto revision = session.bus().revision();

    REQUIRE(errorOf(session.startNewProject()) == std::nullopt);
    CHECK(session.projectId() != id);
    CHECK(session.bus().revision() > revision + 1);
    CHECK_FALSE(session.bus().canUndo());
    CHECK(trackNames(session).empty());
    CHECK(session.projectDirectory() == std::nullopt);
    CHECK(session.hasUnsavedChanges() == other.hasUnsavedChanges());
    CHECK(errorOf(other.openProject(a)) == std::nullopt);

    std::filesystem::create_directories(unsaved / "media");
    writeFile(unsaved / "media" / "song.wav", "song");
    session.setUnsavedFolder(unsaved);
    REQUIRE(session.bus().execute(ImportMediaCommand{generateId(), "media/song.wav", std::string(64, '0'), 1000}).ok);
    REQUIRE(errorOf(session.saveProjectAs(b)) == std::nullopt);
    CHECK(session.projectDirectory() == b);
    CHECK(readFile(b / "media" / "song.wav") == "song");
}
