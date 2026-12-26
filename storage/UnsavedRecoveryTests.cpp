#include "AtomicFile.h"
#include "Autosave.h"
#include "FolderLock.h"
#include "PathUtils.h"
#include "ProjectCodec.h"
#include "ProjectSession.h"
#include "SessionFolder.h"
#include "StorageTypes.h"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <juce_core/juce_core.h>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

// Acceptance tests for issue #236 (RNF-07): recovering an unsaved mix after an unexpected close or power loss.

namespace
{
using namespace deejai;
using namespace deejai::storage;
using Path = std::filesystem::path;

struct TempDir
{
    Path path = std::filesystem::temp_directory_path() / utf8ToPath("deejai-unsaved-rec-" + generateId());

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

struct CrashChild
{
#if defined(_WIN32)
    HANDLE processHandle = nullptr;
    HANDLE threadHandle = nullptr;
#else
    pid_t pid = -1;
#endif

    bool startUnsaved(const Path &exePath, const Path &sessionDir, const Path &readyFile, int maxIterations)
    {
#if defined(_WIN32)
        auto quote = [](const std::wstring &arg) { return L"\"" + arg + L"\""; };
        std::wstring cmd = quote(exePath.wstring()) + L" " + quote(sessionDir.wstring()) + L" " +
                           quote(readyFile.wstring()) + L" " + std::to_wstring(maxIterations) + L" --unsaved";
        std::vector<wchar_t> mutableCmd(cmd.begin(), cmd.end());
        mutableCmd.push_back(L'\0');

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (!::CreateProcessW(exePath.c_str(), mutableCmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                              nullptr, &si, &pi))
            return false;
        processHandle = pi.hProcess;
        threadHandle = pi.hThread;
        return true;
#else
        pid = ::fork();
        if (pid < 0)
            return false;
        if (pid == 0)
        {
            const auto exeStr = exePath.string();
            const auto dirStr = sessionDir.string();
            const auto readyStr = readyFile.string();
            const auto iterStr = std::to_string(maxIterations);
            char *const argv[] = {const_cast<char *>(exeStr.c_str()),   const_cast<char *>(dirStr.c_str()),
                                  const_cast<char *>(readyStr.c_str()), const_cast<char *>(iterStr.c_str()),
                                  const_cast<char *>("--unsaved"),      nullptr};
            ::execv(exeStr.c_str(), argv);
            ::_exit(127);
        }
        return true;
#endif
    }

    void forceKillAndWait()
    {
#if defined(_WIN32)
        if (processHandle != nullptr)
        {
            ::TerminateProcess(processHandle, 1);
            ::WaitForSingleObject(processHandle, 30000);
            ::CloseHandle(processHandle);
            processHandle = nullptr;
        }
        if (threadHandle != nullptr)
        {
            ::CloseHandle(threadHandle);
            threadHandle = nullptr;
        }
#else
        if (pid > 0)
        {
            ::kill(pid, SIGKILL);
            int status = 0;
            ::waitpid(pid, &status, 0);
            pid = -1;
        }
#endif
    }

    ~CrashChild()
    {
        forceKillAndWait();
    }
};

juce::String toJuce(const Path &path)
{
    return juce::String::fromUTF8(pathToUtf8(path).c_str());
}

class LockHolderChild
{
  public:
    explicit LockHolderChild(const Path &dir)
    {
        juce::StringArray cmd{toJuce(utf8ToPath(STORAGE_PROJECT_HOLDER_PATH)), "--lock", toJuce(dir)};
        REQUIRE(process_.start(cmd, juce::ChildProcess::wantStdOut));
        REQUIRE(readLine() == "ready");
        REQUIRE(readLine() == "locked");
    }

    ~LockHolderChild()
    {
        stop();
    }

    void stop()
    {
        if (!process_.isRunning())
            return;
        process_.kill();
        process_.waitForProcessToFinish(30000);
    }

  private:
    std::string readLine()
    {
        std::string line;
        for (char c = 0; process_.readProcessOutput(&c, 1) == 1 && c != '\n';)
            if (c != '\r')
                line.push_back(c);
        return line;
    }

    juce::ChildProcess process_;
};

void writeDummyMedia(const Path &sessionDir, const std::string &relativePath = "media/song.wav")
{
    const auto full = sessionDir / utf8ToPath(relativePath);
    std::error_code ec;
    createDirectoriesLong(full.parent_path(), ec);
    REQUIRE_FALSE(ec);
    std::ofstream out(toNativeLongPath(full), std::ios::binary);
    out << "RIFFdummy";
    REQUIRE(out.good());
}

struct AddedSong
{
    Id mediaId;
    Id trackId;
    Id clipId;
    Id queueId;
};

AddedSong addSongToBus(CommandBus &bus, const std::string &fileName = "Aurora.wav",
                       const std::string &mediaRelPath = "media/song.wav")
{
    const AddedSong ids{generateId(), generateId(), generateId(), generateId()};
    REQUIRE(bus.execute(ImportMediaCommand{ids.mediaId, mediaRelPath, "sha256:0000", 480000}).ok);
    REQUIRE(bus.execute(AddTrackCommand{ids.trackId, fileName}).ok);
    REQUIRE(bus.execute(CreateClipCommand{ids.clipId, ids.trackId, ids.mediaId, 0.0, 0, 96000, 0.25, 0.5}).ok);
    REQUIRE(bus.execute(AddToQueueCommand{ids.queueId, fileName}).ok);
    REQUIRE(bus.execute(LinkQueueEntryCommand{ids.queueId, ids.mediaId, ids.clipId}).ok);
    return ids;
}

void writeSeededUnsavedBackup(const Path &sessionDir, const Id &projectId, const std::string &backupName, bool withSong,
                              double tempo = 124.0)
{
    std::error_code ec;
    createDirectoriesLong(sessionDir / utf8ToPath(kBackupsDirName), ec);
    REQUIRE_FALSE(ec);

    auto created = CommandBus::create({projectId, "Sem titulo", 48000, tempo, {4, 4}});
    REQUIRE(static_cast<bool>(created));
    if (withSong)
    {
        writeDummyMedia(sessionDir);
        addSongToBus(*created.bus, "Aurora.wav");
    }
    auto serialized = serializeProject(created.bus->snapshot());
    REQUIRE(serialized.ok);
    REQUIRE(atomicWriteFile(sessionDir / utf8ToPath(kBackupsDirName) / utf8ToPath(backupName), serialized.jsonText).ok);
}

// Owns the injected clocks together with the session and its folder lock so no reference dangles.
struct UnsavedSessionFixture
{
    SteadyTimePoint steady{};
    SystemTimePoint wall{std::chrono::seconds{1798300000}}; // 2026-12-26T15:46:40Z
    std::unique_ptr<SessionFolder> folder;
    std::unique_ptr<ProjectSession> session;
    AddedSong firstSong;

    explicit UnsavedSessionFixture(const Path &dir)
    {
        ProjectSession::Options opts;
        opts.clock.steadyNow = [this] { return steady; };
        opts.clock.systemNow = [this] { return wall; };

        folder = std::make_unique<SessionFolder>(dir);
        session = std::make_unique<ProjectSession>(std::move(opts));
        session->setUnsavedFolder(dir, folder->lock());
        writeDummyMedia(dir);
        firstSong = addSongToBus(session->bus(), "Aurora.wav");
        session->pollAutosave();
        steady += kDefaultAutosaveInterval;
        wall += kDefaultAutosaveInterval;
        REQUIRE(session->pollAutosave());
        session->waitForPendingOperations();
        REQUIRE(listAutosaveFiles(dir / utf8ToPath(kBackupsDirName)).size() == 1);
    }

    ~UnsavedSessionFixture()
    {
        // Destroy session before folder so pending writes finish while the folder lock is held.
        session.reset();
        folder.reset();
    }
};
} // namespace

TEST_CASE("Force-killing a child writer on an unsaved mix leaves a recoverable mix with songs, queue, and edits",
          "[storage][unsavedRecovery]")
{
    TempDir temp;
    const auto sessionsRoot = temp.path / "Projects";
    const Id lostId = generateId();
    const auto sessionDir = sessionsRoot / utf8ToPath(lostId);
    const auto readyFile = temp.path / "ready.flag";

    const auto writerExe = utf8ToPath(STORAGE_CRASH_WRITER_PATH);
    std::error_code ec;
    REQUIRE(isRegularFileLong(writerExe, ec));

    {
        CrashChild child;
        REQUIRE(child.startUnsaved(writerExe, sessionDir, readyFile, 500));

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (!isRegularFileLong(readyFile, ec) && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        REQUIRE(isRegularFileLong(readyFile, ec));

        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        child.forceKillAndWait();
    }

    // Real app startup runs old-session cleanup before scanning for recoverable mixes.
    removeOldSessions(sessionsRoot, false);

    const auto found = findRecoverableMixes(sessionsRoot);
    REQUIRE(found.size() == 1);
    CHECK(found[0].directory == sessionDir);
    CHECK(found[0].songCount == 1);

    ProjectSession recovered;
    const auto result = recovered.recoverUnsavedMix(found[0].directory);
    REQUIRE(result.ok);
    CHECK(recovered.hasUnsavedChanges());
    CHECK_FALSE(recovered.projectDirectory().has_value());

    const auto snap = recovered.bus().snapshot();
    REQUIRE(snap.media.size() == 1);
    REQUIRE(snap.queue.size() == 1);
    CHECK(snap.queue[0].fileName == "Aurora.wav");
    REQUIRE(snap.tracks.size() == 1);
    CHECK(snap.tracks[0].name.starts_with("Unsaved v"));
    CHECK_FALSE(recovered.files().find("media/song.wav").empty());
    CHECK(std::filesystem::exists(recovered.files().find("media/song.wav")));
    // The recovered folder remains locked while open so another window cannot offer or delete it.
    CHECK(FolderLock::acquire(sessionDir, nullptr).inUse);
}

TEST_CASE("Unsaved folder autosaves every 2 minutes up to 20 copies, writes a final copy on shutdown, and orders "
          "copies beyond file mtime",
          "[storage][unsavedRecovery]")
{
    TempDir temp;
    const auto sessionsRoot = temp.path / "Projects";
    auto steady = SteadyTimePoint{};
    auto wall = SystemTimePoint{std::chrono::seconds{1798300000}}; // 2026-12-26T15:46:40Z

    ProjectSession::Options opts;
    opts.clock.steadyNow = [&] { return steady; };
    opts.clock.systemNow = [&] { return wall; };

    Path sessionDir;
    std::string newestByName;
    {
        ProjectSession session(std::move(opts));
        sessionDir = sessionsRoot / utf8ToPath(session.projectId());
        SessionFolder folder(sessionDir);
        session.setUnsavedFolder(sessionDir, folder.lock());

        writeDummyMedia(sessionDir);
        addSongToBus(session.bus(), "Aurora.wav");

        // First poll starts the 2-minute dirty timer.
        CHECK_FALSE(session.pollAutosave());
        steady += std::chrono::seconds(119);
        wall += std::chrono::seconds(119);
        CHECK_FALSE(session.pollAutosave());

        // At 2 minutes, the first unsaved autosave is written.
        steady += std::chrono::seconds(1);
        wall += std::chrono::seconds(1);
        REQUIRE(session.pollAutosave());
        session.waitForPendingOperations();

        const auto backupsDir = sessionDir / utf8ToPath(kBackupsDirName);
        REQUIRE(listAutosaveFiles(backupsDir).size() == 1);

        // 25 more edits and 2-minute intervals: retention cap stays at 20 copies.
        for (int i = 1; i <= 25; ++i)
        {
            REQUIRE(session.bus().execute(SetProjectTempoCommand{110.0 + i}).ok);
            session.pollAutosave();
            steady += kDefaultAutosaveInterval;
            wall += kDefaultAutosaveInterval;
            REQUIRE(session.pollAutosave());
            session.waitForPendingOperations();
        }
        CHECK(listAutosaveFiles(backupsDir).size() == kMaxAutosaveFiles);

        // flushUnsavedAutosave() can be called multiple times while the session stays open (e.g., WM_QUERYENDSESSION
        // and App::shutdown()).
        REQUIRE(session.bus().execute(SetProjectTempoCommand{145.0}).ok);
        wall += std::chrono::seconds(5);
        REQUIRE(session.flushUnsavedAutosave().ok);
        session.waitForPendingOperations();

        // Calling again with no new edits is a safe no-op.
        REQUIRE(session.flushUnsavedAutosave().ok);
        session.waitForPendingOperations();

        // Calling again after another edit captures the latest change.
        REQUIRE(session.bus().execute(SetProjectTempoCommand{147.0}).ok);
        wall += std::chrono::seconds(5);
        REQUIRE(session.flushUnsavedAutosave().ok);
        session.waitForPendingOperations();

        const auto allBackups = listAutosaveFiles(backupsDir);
        REQUIRE(allBackups.size() == kMaxAutosaveFiles);
        newestByName = allBackups.back().fileName;

        // Invert file mtimes so ordering cannot rely solely on mtime.
        const auto baseTime = std::filesystem::file_time_type::clock::now();
        std::error_code ec;
        for (std::size_t i = 0; i < allBackups.size(); ++i)
        {
            const auto inverted = baseTime + std::chrono::seconds(static_cast<long long>(allBackups.size() - i));
            std::filesystem::last_write_time(toNativeLongPath(allBackups[i].path), inverted, ec);
            REQUIRE_FALSE(ec);
        }
    }

    // After the session closes and releases its lock, recovery still selects the newest copy by filename timestamp.
    const auto found = findRecoverableMixes(sessionsRoot);
    REQUIRE(found.size() == 1);
    CHECK(found[0].directory == sessionDir);
    CHECK(found[0].newestBackup.fileName == newestByName);

    ProjectSession recovered;
    REQUIRE(recovered.recoverUnsavedMix(found[0].directory).ok);
    CHECK(recovered.bus().snapshot().tempo.bpm == 147.0);
}

TEST_CASE("Empty unsaved mixes and mixes held by another app window are not offered for recovery",
          "[storage][unsavedRecovery]")
{
    TempDir temp;
    const auto sessionsRoot = temp.path / "Projects";

    // Empty mix (0 songs) must never be offered.
    const Id emptyId = generateId();
    const auto emptyDir = sessionsRoot / utf8ToPath(emptyId);
    writeSeededUnsavedBackup(emptyDir, emptyId, "autosave-20261226-120000-000.json", false);

    // Valid mix with a song, currently locked by another app window.
    const Id activeId = generateId();
    const auto activeDir = sessionsRoot / utf8ToPath(activeId);
    writeSeededUnsavedBackup(activeDir, activeId, "autosave-20261226-120200-000.json", true);

    {
        LockHolderChild otherWindow(activeDir);
        const auto whileLocked = findRecoverableMixes(sessionsRoot);
        CHECK(whileLocked.empty());
    }

    // Once the other window closes, the mix with songs is offered while the empty one is still skipped.
    const auto afterClose = findRecoverableMixes(sessionsRoot);
    REQUIRE(afterClose.size() == 1);
    CHECK(afterClose[0].directory == activeDir);
    CHECK(afterClose[0].songCount == 1);
}

TEST_CASE("First save, declining unsaved copies, and mixes that became empty allow full folder cleanup",
          "[storage][unsavedRecovery]")
{
    TempDir temp;
    const auto sessionsRoot = temp.path / "Projects";

    SECTION("Declining unsaved copies (Nao salvar) clears backups so removeOldSessions deletes the folder")
    {
        const auto dir = sessionsRoot / utf8ToPath(generateId());
        {
            UnsavedSessionFixture fx(dir);
            fx.session->declineCopies();
            fx.session->waitForPendingOperations();
        }
        CHECK(listAutosaveFiles(dir / utf8ToPath(kBackupsDirName)).empty());
        CHECK(findRecoverableMixes(sessionsRoot).empty());
        removeOldSessions(sessionsRoot, false);
        CHECK_FALSE(std::filesystem::exists(dir));
    }

    SECTION("First save (saveProjectAs) clears unsaved backups so removeOldSessions deletes the folder")
    {
        const auto dir = sessionsRoot / utf8ToPath(generateId());
        const auto savedDir = temp.path / "SavedMix";
        {
            UnsavedSessionFixture fx(dir);
            REQUIRE(fx.session->saveProjectAs(savedDir).ok);
            fx.session->waitForPendingOperations();
        }
        CHECK(listAutosaveFiles(dir / utf8ToPath(kBackupsDirName)).empty());
        CHECK(findRecoverableMixes(sessionsRoot).empty());
        removeOldSessions(sessionsRoot, false);
        CHECK_FALSE(std::filesystem::exists(dir));

        ProjectSession reopen;
        CHECK(reopen.openProject(savedDir).ok);
    }

    SECTION("A mix that became empty is not offered and its folder is removed on cleanup")
    {
        const auto dir = sessionsRoot / utf8ToPath(generateId());
        {
            UnsavedSessionFixture fx(dir);
            // Remove the only song from the mix and flush the empty state.
            REQUIRE(fx.session->bus().execute(RemoveTrackCommand{fx.firstSong.trackId}).ok);
            fx.wall += std::chrono::seconds(5);
            REQUIRE(fx.session->flushUnsavedAutosave().ok);
            fx.session->waitForPendingOperations();
        }
        CHECK(findRecoverableMixes(sessionsRoot).empty());
        removeOldSessions(sessionsRoot, false);
        CHECK_FALSE(std::filesystem::exists(dir));
    }
}

TEST_CASE("Corrupted newest backup falls back to the previous valid copy", "[storage][unsavedRecovery]")
{
    TempDir temp;
    const auto sessionsRoot = temp.path / "Projects";
    const Id projectId = generateId();
    const auto sessionDir = sessionsRoot / utf8ToPath(projectId);

    writeSeededUnsavedBackup(sessionDir, projectId, "autosave-20261226-100000-000.json", true, 121.0);
    // Newer copy is corrupted JSON.
    const auto badCopy = sessionDir / utf8ToPath(kBackupsDirName) / "autosave-20261226-100200-000.json";
    REQUIRE(atomicWriteFile(badCopy, "{\"truncated\":").ok);

    const auto found = findRecoverableMixes(sessionsRoot);
    REQUIRE(found.size() == 1);
    CHECK(found[0].newestBackup.fileName == "autosave-20261226-100000-000.json");

    ProjectSession recovered;
    REQUIRE(recovered.recoverUnsavedMix(found[0].directory).ok);
    CHECK(recovered.bus().snapshot().tempo.bpm == 121.0);
}

TEST_CASE("A recovered unsaved mix continues autosaving in the same folder", "[storage][unsavedRecovery]")
{
    TempDir temp;
    const auto sessionsRoot = temp.path / "Projects";
    const Id projectId = generateId();
    const auto sessionDir = sessionsRoot / utf8ToPath(projectId);

    writeSeededUnsavedBackup(sessionDir, projectId, "autosave-20261226-100000-000.json", true, 118.0);

    {
        auto steady = SteadyTimePoint{};
        auto wall = SystemTimePoint{std::chrono::seconds{1798300000}};
        ProjectSession::Options opts;
        opts.clock.steadyNow = [&] { return steady; };
        opts.clock.systemNow = [&] { return wall; };

        ProjectSession recovered(std::move(opts));
        REQUIRE(recovered.recoverUnsavedMix(sessionDir).ok);
        CHECK(recovered.bus().snapshot().tempo.bpm == 118.0);
        // Folder lock is already held continuously by the recovered session.
        CHECK(FolderLock::acquire(sessionDir, nullptr).inUse);

        // Edit the recovered mix and advance 2 minutes to trigger another autosave in the same folder.
        REQUIRE(recovered.bus().execute(SetProjectTempoCommand{134.0}).ok);
        CHECK_FALSE(recovered.pollAutosave());
        steady += kDefaultAutosaveInterval;
        wall += kDefaultAutosaveInterval;
        REQUIRE(recovered.pollAutosave());
        recovered.waitForPendingOperations();
    }

    // Simulating an unexpected close after the new autosave: next open offers the updated edit.
    const auto found = findRecoverableMixes(sessionsRoot);
    REQUIRE(found.size() == 1);
    CHECK(found[0].directory == sessionDir);

    ProjectSession reopened;
    REQUIRE(reopened.recoverUnsavedMix(found[0].directory).ok);
    CHECK(reopened.bus().snapshot().tempo.bpm == 134.0);
}

TEST_CASE("Unsaved folder without a lock does not autosave, flush, or report errors", "[storage][unsavedRecovery]")
{
    TempDir temp;
    const auto sessionsRoot = temp.path / "Projects";
    auto steady = SteadyTimePoint{};
    auto wall = SystemTimePoint{std::chrono::seconds{1798300000}};

    ProjectSession::Options opts;
    opts.clock.steadyNow = [&] { return steady; };
    opts.clock.systemNow = [&] { return wall; };

    ProjectSession session(std::move(opts));
    const auto sessionDir = sessionsRoot / utf8ToPath(session.projectId());
    SessionFolder folder(sessionDir);
    // Deliberately omit folder.lock(): without the lock, the session must not try to autosave into the folder.
    session.setUnsavedFolder(sessionDir);

    writeDummyMedia(sessionDir);
    addSongToBus(session.bus(), "Aurora.wav");

    CHECK_FALSE(session.pollAutosave());
    steady += kDefaultAutosaveInterval;
    wall += kDefaultAutosaveInterval;
    CHECK_FALSE(session.pollAutosave());
    session.waitForPendingOperations();

    CHECK_FALSE(session.lastAutosaveError().has_value());
    CHECK_FALSE(std::filesystem::exists(sessionDir / utf8ToPath(kBackupsDirName)));

    REQUIRE(session.flushUnsavedAutosave().ok);
    session.waitForPendingOperations();

    CHECK_FALSE(session.lastAutosaveError().has_value());
    CHECK_FALSE(std::filesystem::exists(sessionDir / utf8ToPath(kBackupsDirName)));
}
