#include "AtomicFile.h"
#include "Autosave.h"
#include "CommandBus.h"
#include "PathUtils.h"
#include "ProjectCodec.h"
#include "ProjectSession.h"
#include "StorageTypes.h"

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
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
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace
{
using namespace deejai;
using namespace deejai::storage;

struct RegTempDir
{
    std::filesystem::path path;

    RegTempDir()
    {
        const auto base = std::filesystem::temp_directory_path();
        path = base / utf8ToPath("deejai-reg-test-" + generateId());
        std::error_code ec;
        createDirectoriesLong(path, ec);
        REQUIRE_FALSE(ec);
    }

    ~RegTempDir()
    {
        std::error_code ec;
        removeAllLong(path, ec);
    }
};

struct RegFakeClock
{
    std::atomic<std::int64_t> steadyMs{0};
    std::atomic<std::int64_t> systemMs{1797696000000LL};

    SessionClock clock()
    {
        return {
            [this] { return SteadyTimePoint(std::chrono::milliseconds(steadyMs.load())); },
            [this] { return SystemTimePoint(std::chrono::milliseconds(systemMs.load())); },
        };
    }

    void advance(std::chrono::milliseconds delta)
    {
        steadyMs.fetch_add(delta.count());
        systemMs.fetch_add(delta.count());
    }
};

void writeFileBytes(const std::filesystem::path &path, std::string_view content)
{
    std::error_code ec;
    createDirectoriesLong(path.parent_path(), ec);
    REQUIRE_FALSE(ec);
    std::ofstream out(toNativeLongPath(path), std::ios::binary | std::ios::trunc);
    REQUIRE(out.good());
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    out.flush();
    REQUIRE(out.good());
}

std::string readFileBytes(const std::filesystem::path &path)
{
    auto res = readFileBounded(path, kMaxProjectFileBytes);
    REQUIRE(res.ok);
    return res.content;
}

#if defined(_WIN32)
bool createDirectoryJunction(const std::filesystem::path &linkPath, const std::filesystem::path &targetPath)
{
    // Use cmd /c mklink /J which requires no elevated privileges on Windows.
    std::wstring cmd =
        L"cmd.exe /c mklink /J \"" + linkPath.wstring() + L"\" \"" + targetPath.wstring() + L"\" >nul 2>&1";
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(L'\0');
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!::CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return false;
    ::WaitForSingleObject(pi.hProcess, 10000);
    DWORD exitCode = 1;
    ::GetExitCodeProcess(pi.hProcess, &exitCode);
    ::CloseHandle(pi.hProcess);
    ::CloseHandle(pi.hThread);
    return exitCode == 0;
}
#endif
} // namespace

TEST_CASE("Defect 1: saving a project whose serialized JSON exceeds 64 MiB fails without overwriting",
          "[regression][d1]")
{
    RegTempDir temp;
    const auto dir = temp.path / "oversized";
    RegFakeClock clk;
    ProjectSession::Options opts;
    opts.clock = clk.clock();
    ProjectSession session(std::move(opts));
    REQUIRE(session.createProject(dir, {generateId(), "Good", 48000, 120.0, {4, 4}}).ok);
    const std::string goodJson = readFileBytes(dir / utf8ToPath(kProjectFileName));

    // 11,200,000 bytes of '\x01' expand to 67,200,000 bytes of "\u0001" (> 64 MiB).
    std::string hugeName(11200000, '\x01');
    hugeName[0] = 'X';
    REQUIRE(session.bus().execute(AddTrackCommand{generateId(), std::move(hugeName)}).ok);

    auto saveRes = session.saveProject();
    REQUIRE_FALSE(saveRes.ok);
    REQUIRE(saveRes.error.has_value());
    REQUIRE(saveRes.error->code == StorageErrorCode::FileTooLarge);
    REQUIRE(session.hasUnsavedChanges());
    REQUIRE(readFileBytes(dir / utf8ToPath(kProjectFileName)) == goodJson);

    // Save As and autosave also refuse > 64 MiB without creating files.
    const auto dstDir = temp.path / "oversized-copy";
    auto saveAsRes = session.saveProjectAs(dstDir);
    REQUIRE_FALSE(saveAsRes.ok);
    REQUIRE(saveAsRes.error->code == StorageErrorCode::FileTooLarge);
    std::error_code ec;
    REQUIRE_FALSE(pathExistsLong(dstDir, ec));

    clk.advance(std::chrono::minutes(2));
    REQUIRE(session.pollAutosave());
    session.waitForPendingOperations();
    REQUIRE(session.lastAutosaveError().has_value());
    REQUIRE(session.lastAutosaveError()->code == StorageErrorCode::FileTooLarge);
    REQUIRE(listAutosaveFiles(dir / "backups").empty());
}

TEST_CASE("Defect 2: sync createProject while openProjectAsync is pending cannot be clobbered by stale open",
          "[regression][d2]")
{
    RegTempDir temp;
    const auto dirA = temp.path / "projA";
    const auto dirB = temp.path / "projB";
    {
        ProjectSession s;
        REQUIRE(s.createProject(dirA, {generateId(), "Project A", 48000, 120.0, {4, 4}}).ok);
    }

    // Use a custom dispatcher so openProjectAsync completion is queued until we pump it.
    std::mutex mu;
    std::vector<std::function<void()>> pendingDispatches;
    ProjectSession::Options opts;
    opts.dispatcher = [&](std::function<void()> fn) {
        std::lock_guard<std::mutex> lock(mu);
        pendingDispatches.push_back(std::move(fn));
    };

    ProjectSession session(std::move(opts));
    OpenResult openARes;
    bool openADone = false;
    session.openProjectAsync(dirA, [&](OpenResult r) {
        openARes = std::move(r);
        openADone = true;
    });

    // While openProjectAsync(A) is still pending, createProject(B) MUST be rejected immediately.
    auto createB = session.createProject(dirB, {generateId(), "Project B", 48000, 120.0, {4, 4}});
    REQUIRE_FALSE(createB.ok);
    REQUIRE(createB.error.has_value());
    REQUIRE(createB.error->code == StorageErrorCode::OperationPending);

    // Wait for worker and run queued dispatches.
    session.waitForPendingOperations();
    {
        std::vector<std::function<void()>> batch;
        {
            std::lock_guard<std::mutex> lock(mu);
            batch.swap(pendingDispatches);
        }
        for (auto &fn : batch)
            fn();
    }
    REQUIRE(openADone);
    REQUIRE(openARes.ok);
    REQUIRE(session.bus().snapshot().name == "Project A");

    // Editing while openProjectAsync / createProjectAsync is pending rejects the
    // completion with SessionChanged and leaves the edited session intact.
    {
        const auto dirC = temp.path / "projC";
        OpenResult openRes;
        bool openDone = false;
        session.openProjectAsync(dirA, [&](OpenResult r) {
            openRes = std::move(r);
            openDone = true;
        });
        REQUIRE(session.bus().execute(AddTrackCommand{generateId(), "Edited While Opening"}).ok);
        session.waitForPendingOperations();
        {
            std::vector<std::function<void()>> batch;
            {
                std::lock_guard<std::mutex> lock(mu);
                batch.swap(pendingDispatches);
            }
            for (auto &fn : batch)
                fn();
        }
        REQUIRE(openDone);
        REQUIRE_FALSE(openRes.ok);
        REQUIRE(openRes.error->code == StorageErrorCode::SessionChanged);
        REQUIRE(session.bus().snapshot().tracks.size() == 1);
        REQUIRE(session.bus().snapshot().tracks[0].name == "Edited While Opening");

        OperationResult createRes;
        bool createDone = false;
        session.createProjectAsync(dirC, {generateId(), "Created C", 48000, 120.0, {4, 4}}, [&](OperationResult r) {
            createRes = std::move(r);
            createDone = true;
        });
        REQUIRE(session.bus().execute(AddTrackCommand{generateId(), "Edited While Creating"}).ok);
        session.waitForPendingOperations();
        {
            std::vector<std::function<void()>> batch;
            {
                std::lock_guard<std::mutex> lock(mu);
                batch.swap(pendingDispatches);
            }
            for (auto &fn : batch)
                fn();
        }
        REQUIRE(createDone);
        REQUIRE_FALSE(createRes.ok);
        REQUIRE(createRes.error->code == StorageErrorCode::SessionChanged);
        REQUIRE(session.bus().snapshot().tracks.size() == 2);
        // Folder C was already created on disk and remains intact.
        std::error_code ec;
        REQUIRE(isRegularFileLong(dirC / utf8ToPath(kProjectFileName), ec));
    }
}

TEST_CASE("Defect 3: rollback on Save As failure never removes third-party files created in parent", "[regression][d3]")
{
    RegTempDir temp;
    const auto srcDir = temp.path / "src";
    const auto newParent = temp.path / "newParent";
    const auto dstDir = newParent / "B";
    const auto thirdPartyFile = newParent / "other.txt";

    {
        ProjectSession s;
        REQUIRE(s.createProject(srcDir, {generateId(), "Src", 48000, 120.0, {4, 4}}).ok);
        writeFileBytes(srcDir / "media" / "a.wav", "aaa");
        writeFileBytes(srcDir / "media" / "b.wav", "bbb");
    }

    std::atomic<int> copyCount{0};
    ProjectSession::Options opts;
    opts.copyFileHook = [&](const std::filesystem::path &from, const std::filesystem::path &to) {
        if (copyCount.fetch_add(1) == 0)
        {
            // Another process creates a file in newParent while Save As is copying.
            writeFileBytes(thirdPartyFile, "do not delete me");
            std::error_code ec;
            copyFileLong(from, to, ec);
            return OperationResult::success();
        }
        return OperationResult::failure({StorageErrorCode::IoError, pathToUtf8(to), "Injected mid-copy error"});
    };

    ProjectSession session(std::move(opts));
    REQUIRE(session.openProject(srcDir).ok);

    auto res = session.saveProjectAs(dstDir);
    REQUIRE_FALSE(res.ok);

    std::error_code ec;
    // The third-party file created concurrently MUST still exist!
    REQUIRE(isRegularFileLong(thirdPartyFile, ec));
    REQUIRE(readFileBytes(thirdPartyFile) == "do not delete me");
    // Our failed destination B must be cleaned up.
    REQUIRE_FALSE(pathExistsLong(dstDir, ec));
}

#if defined(_WIN32)
TEST_CASE("Defect 4: Windows directory junctions in media/backups and loops are refused", "[regression][d4]")
{
    RegTempDir temp;
    const auto outsideDir = temp.path / "outside";
    writeFileBytes(outsideDir / "secret.wav", "secret");
    writeFileBytes(outsideDir / "autosave-20261219-100000-000.json", "{}");

    const auto srcDir = temp.path / "proj";
    {
        ProjectSession s;
        REQUIRE(s.createProject(srcDir, {generateId(), "Junction Test", 48000, 120.0, {4, 4}}).ok);
    }

    SECTION("Junction inside media pointing outside is refused by saveProjectAs")
    {
        REQUIRE(createDirectoryJunction(srcDir / "media" / "outside", outsideDir));
        ProjectSession s;
        REQUIRE(s.openProject(srcDir).ok);
        const auto dstDir = temp.path / "copy1";
        auto res = s.saveProjectAs(dstDir);
        REQUIRE_FALSE(res.ok);
        REQUIRE(res.error->code == StorageErrorCode::PathEscapesProject);
        std::error_code ec;
        REQUIRE_FALSE(pathExistsLong(dstDir, ec));
    }

    SECTION("Self-loop junction inside media does not recurse infinitely")
    {
        REQUIRE(createDirectoryJunction(srcDir / "media" / "loop", srcDir / "media"));
        ProjectSession s;
        REQUIRE(s.openProject(srcDir).ok);
        const auto dstDir = temp.path / "copy2";
        auto res = s.saveProjectAs(dstDir);
        REQUIRE_FALSE(res.ok);
        REQUIRE(res.error->code == StorageErrorCode::PathEscapesProject);
    }

    SECTION("backups as a junction refuses autosave and never prunes outside files")
    {
        std::error_code ec;
        removeAllLong(srcDir / "backups", ec);
        REQUIRE(createDirectoryJunction(srcDir / "backups", outsideDir));

        RegFakeClock clk;
        ProjectSession::Options opts;
        opts.clock = clk.clock();
        opts.maxAutosaveFiles = 1;
        ProjectSession s(std::move(opts));
        REQUIRE(s.openProject(srcDir).ok);
        REQUIRE(s.bus().execute(AddTrackCommand{generateId(), "Dirty"}).ok);
        clk.advance(std::chrono::minutes(2));
        REQUIRE(s.pollAutosave());
        s.waitForPendingOperations();

        REQUIRE(s.lastAutosaveError().has_value());
        REQUIRE(s.lastAutosaveError()->code == StorageErrorCode::PathEscapesProject);
        REQUIRE(isRegularFileLong(outsideDir / "autosave-20261219-100000-000.json", ec));
    }

    SECTION("The project folder itself may be accessed through a Windows junction")
    {
        const auto junctionToProj = temp.path / "proj-via-junction";
        REQUIRE(createDirectoryJunction(junctionToProj, srcDir));
        writeFileBytes(srcDir / "media" / "ok.wav", "audio");

        ProjectSession s;
        REQUIRE(s.openProject(junctionToProj).ok);
        REQUIRE(s.bus().execute(ImportMediaCommand{generateId(), "media/ok.wav", "h", 48000}).ok);
        REQUIRE(s.saveProject().ok);

        const auto dstDir = temp.path / "copy-from-junction";
        REQUIRE(s.saveProjectAs(dstDir).ok);
        REQUIRE(readFileBytes(dstDir / "media" / "ok.wav") == "audio");
    }
}
#else
TEST_CASE("Defect 4 (POSIX): directory symlinks in media/backups and loops are refused; inside file symlink allowed",
          "[regression][d4]")
{
    RegTempDir temp;
    const auto outsideDir = temp.path / "outside";
    writeFileBytes(outsideDir / "secret.wav", "secret");
    writeFileBytes(outsideDir / "autosave-20261219-100000-000.json", "{}");

    const auto srcDir = temp.path / "proj";
    {
        ProjectSession s;
        REQUIRE(s.createProject(srcDir, {generateId(), "Symlink Test", 48000, 120.0, {4, 4}}).ok);
    }

    SECTION("Directory symlink inside media pointing outside is refused")
    {
        std::filesystem::create_directory_symlink(outsideDir, srcDir / "media" / "outside");
        ProjectSession s;
        REQUIRE(s.openProject(srcDir).ok);
        const auto dstDir = temp.path / "copy1";
        auto res = s.saveProjectAs(dstDir);
        REQUIRE_FALSE(res.ok);
        REQUIRE(res.error->code == StorageErrorCode::PathEscapesProject);
    }

    SECTION("Self-loop directory symlink inside media is refused")
    {
        std::filesystem::create_directory_symlink(srcDir / "media", srcDir / "media" / "loop");
        ProjectSession s;
        REQUIRE(s.openProject(srcDir).ok);
        const auto dstDir = temp.path / "copy2";
        auto res = s.saveProjectAs(dstDir);
        REQUIRE_FALSE(res.ok);
        REQUIRE(res.error->code == StorageErrorCode::PathEscapesProject);
    }

    SECTION("File symlink whose target stays inside the project is accepted")
    {
        writeFileBytes(srcDir / "media" / "real.wav", "pcm");
        std::filesystem::create_symlink(srcDir / "media" / "real.wav", srcDir / "media" / "alias.wav");
        ProjectSession s;
        REQUIRE(s.openProject(srcDir).ok);
        const auto dstDir = temp.path / "copy3";
        REQUIRE(s.saveProjectAs(dstDir).ok);
        REQUIRE(readFileBytes(dstDir / "media" / "alias.wav") == "pcm");
    }

    SECTION("backups as a symlink refuses autosave and never prunes outside files")
    {
        std::error_code ec;
        removeAllLong(srcDir / "backups", ec);
        std::filesystem::create_directory_symlink(outsideDir, srcDir / "backups");

        RegFakeClock clk;
        ProjectSession::Options opts;
        opts.clock = clk.clock();
        opts.maxAutosaveFiles = 1;
        ProjectSession s(std::move(opts));
        REQUIRE(s.openProject(srcDir).ok);
        REQUIRE(s.bus().execute(AddTrackCommand{generateId(), "Dirty"}).ok);
        clk.advance(std::chrono::minutes(2));
        REQUIRE(s.pollAutosave());
        s.waitForPendingOperations();

        REQUIRE(s.lastAutosaveError().has_value());
        REQUIRE(s.lastAutosaveError()->code == StorageErrorCode::PathEscapesProject);
        REQUIRE(isRegularFileLong(outsideDir / "autosave-20261219-100000-000.json", ec));
    }
}
#endif

TEST_CASE("Defect 5: changing current working directory does not redirect saves for relative project path",
          "[regression][d5]")
{
    RegTempDir temp;
    const auto cwdA = temp.path / "cwdA";
    const auto cwdB = temp.path / "cwdB";
    std::error_code ec;
    createDirectoriesLong(cwdA, ec);
    createDirectoriesLong(cwdB, ec);

    const auto originalCwd = std::filesystem::current_path();
    struct CwdRestorer
    {
        std::filesystem::path saved;
        ~CwdRestorer()
        {
            std::error_code e;
            std::filesystem::current_path(saved, e);
        }
    } restore{originalCwd};

    std::filesystem::current_path(cwdA);
    std::optional<ProjectSession> owner(std::in_place);
    auto &session = *owner;
    REQUIRE(session.createProject("relproj", {generateId(), "In Cwd A", 48000, 120.0, {4, 4}}).ok);

    // Create a second project at the same relative path inside cwdB.
    std::filesystem::current_path(cwdB);
    {
        ProjectSession other;
        REQUIRE(other.createProject("relproj", {generateId(), "In Cwd B", 48000, 120.0, {4, 4}}).ok);
    }
    const std::string projBOriginal = readFileBytes(cwdB / "relproj" / utf8ToPath(kProjectFileName));

    // Edit and save the first session while CWD is cwdB.
    REQUIRE(session.bus().execute(AddTrackCommand{generateId(), "Belongs To A"}).ok);
    REQUIRE(session.saveProject().ok);

    // Project B in cwdB MUST NOT have been overwritten!
    REQUIRE(readFileBytes(cwdB / "relproj" / utf8ToPath(kProjectFileName)) == projBOriginal);
    // Project A in cwdA MUST have the new track!
    owner.reset(); // A project opens in one session at a time.
    ProjectSession verifyA;
    REQUIRE(verifyA.openProject(cwdA / "relproj").ok);
    REQUIRE(verifyA.bus().snapshot().tracks.size() == 1);
    REQUIRE(verifyA.bus().snapshot().tracks[0].name == "Belongs To A");
}

TEST_CASE("Defect 6: replacing project inside observer is refused instead of crashing", "[regression][d6]")
{
    RegTempDir temp;
    const auto dirA = temp.path / "a";
    const auto dirB = temp.path / "b";
    {
        ProjectSession s;
        REQUIRE(s.createProject(dirA, {generateId(), "A", 48000, 120.0, {4, 4}}).ok);
        REQUIRE(s.createProject(dirB, {generateId(), "B", 48000, 120.0, {4, 4}}).ok);
    }

    ProjectSession session;
    REQUIRE(session.openProject(dirA).ok);

    OpenResult insideRes;
    bool ran = false;
    session.addObserver([&](const SessionChangeEvent &) {
        if (!ran)
        {
            ran = true;
            insideRes = session.openProject(dirB);
        }
    });

    REQUIRE(session.bus().execute(AddTrackCommand{generateId(), "Trigger"}).ok);
    REQUIRE(ran);
    REQUIRE_FALSE(insideRes.ok);
    REQUIRE(insideRes.error.has_value());
    REQUIRE(insideRes.error->code == StorageErrorCode::ReentrancyNotAllowed);
    REQUIRE(session.bus().snapshot().name == "A");

    // Also refused from a direct CommandBus observer!
    OpenResult busObsRes;
    bool busObsRan = false;
    const auto busTok = session.bus().addObserver([&](const ChangeEvent &) {
        if (!busObsRan)
        {
            busObsRan = true;
            REQUIRE(session.bus().isNotifying());
            busObsRes = session.openProject(dirB);
        }
    });
    REQUIRE(session.bus().execute(AddTrackCommand{generateId(), "Trigger 2"}).ok);
    REQUIRE(busObsRan);
    REQUIRE_FALSE(busObsRes.ok);
    REQUIRE(busObsRes.error->code == StorageErrorCode::ReentrancyNotAllowed);
    session.bus().removeObserver(busTok);

    // Async completion arriving mid-notification is deferred, NOT discarded.
    bool deferredOpenDone = false;
    bool ranDuringNotify = false;
    bool currentlyNotifying = false;
    session.addObserver([&](const SessionChangeEvent &ev) {
        if (ev.projectReplaced && ev.projectId == session.projectId())
            return;
        currentlyNotifying = true;
        session.pumpCompletions();
        currentlyNotifying = false;
    });
    session.openProjectAsync(dirB, [&](OpenResult r) {
        ranDuringNotify = currentlyNotifying;
        deferredOpenDone = true;
        // Edit triggered the observer -> SessionChanged, and completion was NOT discarded!
        REQUIRE_FALSE(r.ok);
        REQUIRE(r.error->code == StorageErrorCode::SessionChanged);
    });
    // Wait for worker to enqueue completion before triggering the observer.
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    REQUIRE(session.bus().execute(AddTrackCommand{generateId(), "Trigger Defer"}).ok);
    // Pump outside notification to deliver deferred completion.
    session.waitForPendingOperations();
    REQUIRE(deferredOpenDone);
    REQUIRE_FALSE(ranDuringNotify);
}

#if defined(_WIN32)
TEST_CASE("Defect 7: invalid UTF-16 filename in project folder does not terminate worker thread", "[regression][d7]")
{
    RegTempDir temp;
    const auto dir = temp.path / "badutf16";
    {
        ProjectSession s;
        REQUIRE(s.createProject(dir, {generateId(), "UTF16", 48000, 120.0, {4, 4}}).ok);
    }

    // Create a file with an unpaired UTF-16 high surrogate (0xD800) in project dir.
    std::wstring badName = toNativeLongPath(dir).wstring() + L"\\bad_";
    badName.push_back(static_cast<wchar_t>(0xD800));
    badName += L".tmp";
    HANDLE h = ::CreateFileW(badName.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(h != INVALID_HANDLE_VALUE);
    ::CloseHandle(h);

    ProjectSession session;
    auto opened = session.openProject(dir);
    REQUIRE(opened.ok);
    REQUIRE(session.bus().snapshot().name == "UTF16");
}
#endif

TEST_CASE("Defect 7 (portable): exceptions thrown on the I/O worker become IoError without terminating",
          "[regression][d7]")
{
    RegTempDir temp;
    const auto dir = temp.path / "throwing-worker";
    std::atomic<bool> shouldThrow{false};

    ProjectSession::Options opts;
    opts.beforeWriteHook = [&](const std::filesystem::path &) {
        if (shouldThrow.load())
            throw std::runtime_error("Simulated worker exception");
    };

    ProjectSession session(std::move(opts));
    REQUIRE(session.createProject(dir, {generateId(), "ThrowSafe", 48000, 120.0, {4, 4}}).ok);
    REQUIRE(session.bus().execute(AddTrackCommand{generateId(), "T1"}).ok);

    shouldThrow.store(true);
    auto saveRes = session.saveProject();
    REQUIRE_FALSE(saveRes.ok);
    REQUIRE(saveRes.error.has_value());
    REQUIRE(saveRes.error->code == StorageErrorCode::IoError);

    // Worker and exclusive lock remain completely healthy afterwards.
    shouldThrow.store(false);
    REQUIRE(session.saveProject().ok);
}

TEST_CASE("Defect 8: saveProjectAsync during pending saveProjectAsAsync does not write edits to old folder A",
          "[regression][d8]")
{
    RegTempDir temp;
    const auto dirA = temp.path / "dirA";
    const auto dirB = temp.path / "dirB";

    std::promise<void> inSaveAs;
    std::promise<void> releaseSaveAs;
    auto releaseFut = releaseSaveAs.get_future().share();
    std::atomic<bool> gate{false};

    RegFakeClock clk;
    ProjectSession::Options opts;
    opts.clock = clk.clock();
    opts.beforeWriteHook = [&](const std::filesystem::path &) {
        if (gate.exchange(false))
        {
            inSaveAs.set_value();
            releaseFut.wait();
        }
    };

    ProjectSession session(std::move(opts));
    struct PromiseGuard
    {
        std::promise<void> &p;
        bool released = false;
        void release()
        {
            if (!released)
            {
                released = true;
                p.set_value();
            }
        }
        ~PromiseGuard()
        {
            release();
        }
    } guard{releaseSaveAs};
    REQUIRE(session.createProject(dirA, {generateId(), "A", 48000, 120.0, {4, 4}}).ok);
    const std::string origA = readFileBytes(dirA / utf8ToPath(kProjectFileName));

    gate.store(true);
    OperationResult saveAsRes;
    session.saveProjectAsAsync(dirB, [&](OperationResult r) { saveAsRes = std::move(r); });
    inSaveAs.get_future().wait();

    // Edit while Save As B is in flight, then attempt saveProjectAsync and pollAutosave.
    REQUIRE(session.bus().execute(AddTrackCommand{generateId(), "Edit For B"}).ok);
    OperationResult saveRes;
    bool saveDone = false;
    session.saveProjectAsync([&](OperationResult r) {
        saveRes = std::move(r);
        saveDone = true;
    });

    // Must be rejected while Save As is pending, never writing to A!
    CHECK(saveDone);
    CHECK_FALSE(saveRes.ok);
    CHECK(saveRes.error->code == StorageErrorCode::OperationPending);

    // Autosave must also defer without losing its 2-minute deadline.
    clk.advance(std::chrono::minutes(2));
    CHECK_FALSE(session.pollAutosave());

    guard.release();
    session.waitForPendingOperations();

    REQUIRE(saveAsRes.ok);
    REQUIRE(session.projectDirectory() == dirB);
    REQUIRE(session.hasUnsavedChanges());
    // Folder A must remain completely untouched (no edit, no autosave).
    REQUIRE(readFileBytes(dirA / utf8ToPath(kProjectFileName)) == origA);
    REQUIRE(listAutosaveFiles(dirA / "backups").empty());

    // Now that Save As B is complete, pollAutosave immediately fires for B!
    REQUIRE(session.pollAutosave());
    session.waitForPendingOperations();
    REQUIRE(listAutosaveFiles(dirB / "backups").size() == 1);
    REQUIRE(listAutosaveFiles(dirA / "backups").empty());
}

TEST_CASE("Defect 9: openBackup rejects unrelated project files outside current backups/", "[regression][d9]")
{
    RegTempDir temp;
    const auto dirA = temp.path / "projA";
    const auto dirB = temp.path / "projB";
    {
        ProjectSession s;
        REQUIRE(s.createProject(dirA, {generateId(), "Project A", 48000, 120.0, {4, 4}}).ok);
        REQUIRE(s.createProject(dirB, {generateId(), "Project B", 48000, 120.0, {4, 4}}).ok);
    }

    ProjectSession session;
    REQUIRE(session.openProject(dirA).ok);

    // Reject a valid projeto.json from another folder.
    auto r1 = session.openBackup(dirB / utf8ToPath(kProjectFileName));
    REQUIRE_FALSE(r1.ok);
    REQUIRE(session.bus().snapshot().name == "Project A");

    // Reject a valid autosave filename inside A/backups/ that belongs to a DIFFERENT projectId.
    const auto foreignBackup = dirA / "backups" / "autosave-20261219-200000-000.json";
    writeFileBytes(foreignBackup, readFileBytes(dirB / utf8ToPath(kProjectFileName)));
    auto r2 = session.openBackup(foreignBackup);
    REQUIRE_FALSE(r2.ok);
    REQUIRE(session.bus().snapshot().name == "Project A");
}

TEST_CASE("Defect 10: destroying ProjectSession inside an async callback is safe (with and without dispatcher)",
          "[regression][d10]")
{
    RegTempDir temp;

    SECTION("Without custom dispatcher")
    {
        const auto dir = temp.path / "self-destroy-nodisp";
        auto session = std::make_unique<ProjectSession>();
        REQUIRE(session->createProject(dir, {generateId(), "Destroy", 48000, 120.0, {4, 4}}).ok);
        REQUIRE(session->bus().execute(AddTrackCommand{generateId(), "T"}).ok);

        bool cbRan = false;
        session->saveProjectAsync([&](OperationResult r) {
            REQUIRE(r.ok);
            cbRan = true;
            session.reset();
        });

        session->waitForPendingOperations();
        REQUIRE(cbRan);
        REQUIRE(session == nullptr);
    }

    SECTION("With custom dispatcher")
    {
        const auto dir = temp.path / "self-destroy-disp";
        std::mutex mu;
        std::vector<std::function<void()>> dispatches;
        ProjectSession::Options opts;
        opts.dispatcher = [&](std::function<void()> fn) {
            std::lock_guard<std::mutex> lock(mu);
            dispatches.push_back(std::move(fn));
        };

        auto session = std::make_unique<ProjectSession>(std::move(opts));
        REQUIRE(session->createProject(dir, {generateId(), "DestroyDisp", 48000, 120.0, {4, 4}}).ok);
        REQUIRE(session->bus().execute(AddTrackCommand{generateId(), "T"}).ok);

        bool cb1Ran = false;
        bool cb2Ran = false;
        session->saveProjectAsync([&](OperationResult r) {
            REQUIRE(r.ok);
            cb1Ran = true;
            session.reset();
        });
        session->saveProjectAsync([&](OperationResult) { cb2Ran = true; });
        session->waitForPendingOperations();

        std::vector<std::function<void()>> batch;
        {
            std::lock_guard<std::mutex> lock(mu);
            batch.swap(dispatches);
        }
        for (auto &fn : batch)
            fn();

        REQUIRE(cb1Ran);
        REQUIRE_FALSE(cb2Ran);
        REQUIRE(session == nullptr);
    }
}

TEST_CASE("Defect 11: autosave retention never deletes the newly written backup when future-dated backups exist",
          "[regression][d11]")
{
    RegTempDir temp;
    const auto dir = temp.path / "clock-jump";
    RegFakeClock clk;
    ProjectSession::Options opts;
    opts.clock = clk.clock();
    opts.maxAutosaveFiles = 2;

    ProjectSession session(std::move(opts));
    REQUIRE(session.createProject(dir, {generateId(), "Clock Jump", 48000, 120.0, {4, 4}}).ok);

    // Pre-populate 2 future-dated backups (year 2030).
    const std::string baseJson = readFileBytes(dir / utf8ToPath(kProjectFileName));
    writeFileBytes(dir / "backups" / "autosave-20300101-000000-000.json", baseJson);
    writeFileBytes(dir / "backups" / "autosave-20300101-000200-000.json", baseJson);

    REQUIRE(session.bus().execute(AddTrackCommand{generateId(), "Must Survive"}).ok);
    clk.advance(std::chrono::minutes(2));

    AutosaveEvent lastEv;
    session.setAutosaveCallback([&](const AutosaveEvent &ev) { lastEv = ev; });
    REQUIRE(session.pollAutosave());
    session.waitForPendingOperations();

    REQUIRE(lastEv.ok);
    std::error_code ec;
    // The newly written 2026 autosave MUST still exist on disk!
    REQUIRE(isRegularFileLong(lastEv.backupPath, ec));
    REQUIRE(listAutosaveFiles(dir / "backups").size() == 2);
}

TEST_CASE("Defect 12: createProject and saveProjectAs never overwrite a concurrently created projeto.json",
          "[regression][d12]")
{
    RegTempDir temp;
    const auto dir = temp.path / "race-create";
    const std::string concurrentContent = "{\"concurrent\":\"winner\"}\n";

    ProjectSession::Options opts;
    opts.beforeWriteHook = [&](const std::filesystem::path &targetFile) {
        // Another process creates projeto.json after the empty-dir check and before atomic swap!
        writeFileBytes(targetFile, concurrentContent);
    };

    ProjectSession session(std::move(opts));
    auto res = session.createProject(dir, {generateId(), "Should Not Overwrite", 48000, 120.0, {4, 4}});
    REQUIRE_FALSE(res.ok);
    REQUIRE(res.error->code == StorageErrorCode::TargetNotEmpty);
    REQUIRE(readFileBytes(dir / utf8ToPath(kProjectFileName)) == concurrentContent);

    // Same guarantee for saveProjectAs.
    const auto srcDir = temp.path / "race-src";
    const auto dstDir = temp.path / "race-saveas";
    std::atomic<bool> injectRace{false};
    ProjectSession::Options saOpts;
    saOpts.beforeWriteHook = [&](const std::filesystem::path &targetFile) {
        if (injectRace.load())
            writeFileBytes(targetFile, concurrentContent);
    };
    ProjectSession saSession(std::move(saOpts));
    REQUIRE(saSession.createProject(srcDir, {generateId(), "Src", 48000, 120.0, {4, 4}}).ok);
    injectRace.store(true);
    auto saRes = saSession.saveProjectAs(dstDir);
    REQUIRE_FALSE(saRes.ok);
    REQUIRE(saRes.error->code == StorageErrorCode::TargetNotEmpty);
    REQUIRE(readFileBytes(dstDir / utf8ToPath(kProjectFileName)) == concurrentContent);
    REQUIRE(saSession.projectDirectory() == srcDir);
}

TEST_CASE("Defect 15: post-swap DirSync failure is distinguished from pre-swap rollback failure", "[regression][d15]")
{
    RegTempDir temp;
    const auto target = temp.path / utf8ToPath(kProjectFileName);
    REQUIRE(atomicWriteFile(target, "{\"v\":1}\n").ok);

    AtomicWriteOptions opts;
    opts.faultHook = [](AtomicWriteStage stage, const std::filesystem::path &) -> std::optional<StorageError> {
        if (stage == AtomicWriteStage::DirSync)
            return StorageError{StorageErrorCode::SwapCompletedWithoutDirSync, "test", "Simulated dir fsync failure"};
        return std::nullopt;
    };

    auto res = atomicWriteFile(target, "{\"v\":2}\n", opts);
    REQUIRE_FALSE(res.ok);
    REQUIRE(res.error.has_value());
    REQUIRE(res.error->code == StorageErrorCode::SwapCompletedWithoutDirSync);
    // The new file IS already in place, matching SwapCompletedWithoutDirSync's contract.
    REQUIRE(readFileBytes(target) == "{\"v\":2}\n");
}

TEST_CASE("Defect 13: abandoned autosave temp files with older timestamps are cleaned without touching fresh temps",
          "[regression][d13]")
{
    RegTempDir temp;
    const auto dir = temp.path / "autosave-temps";
    RegFakeClock clk;
    ProjectSession::Options opts;
    opts.clock = clk.clock();

    ProjectSession session(std::move(opts));
    REQUIRE(session.createProject(dir, {generateId(), "Autosave Temps", 48000, 120.0, {4, 4}}).ok);

    // Seed an old abandoned temp file from a previous autosave timestamp.
    const auto oldTemp =
        dir / "backups" / ".autosave-20250101-000000-000.json.deejai-0123456789abcdef0123456789abcdef.tmp";
    writeFileBytes(oldTemp, "partial");
    std::error_code ec;
    const auto pastTime = std::filesystem::file_time_type::clock::now() - std::chrono::hours(2);
    std::filesystem::last_write_time(toNativeLongPath(oldTemp), pastTime, ec);
    REQUIRE_FALSE(ec);

    // Also seed a brand-new temp file simulating another session's in-flight Swap.
    const auto freshTemp =
        dir / "backups" / ".autosave-20261219-160000-000.json.deejai-fedcba9876543210fedcba9876543210.tmp";
    writeFileBytes(freshTemp, "in-flight");

    REQUIRE(session.bus().execute(AddTrackCommand{generateId(), "Dirty"}).ok);
    clk.advance(std::chrono::minutes(2));
    REQUIRE(session.pollAutosave());
    session.waitForPendingOperations();

    // Old abandoned autosave temp must be cleaned; fresh in-flight temp must NOT be deleted!
    REQUIRE_FALSE(pathExistsLong(oldTemp, ec));
    REQUIRE(isRegularFileLong(freshTemp, ec));
}

TEST_CASE("Defect 14: bus cycle validation scales linearly for 800 chained buses", "[regression][d14]")
{
    ProjectSnapshot snap;
    snap.formatVersion = kFormatVersion;
    snap.id = generateId();
    snap.name = "Chain 800";
    snap.sampleRate = 48000;
    snap.tempo = {120.0, {4, 4}};

    std::vector<Id> busIds;
    busIds.reserve(800);
    for (int i = 0; i < 800; ++i)
        busIds.push_back(generateId());
    for (int i = 0; i < 800; ++i)
    {
        Bus b;
        b.id = busIds[static_cast<std::size_t>(i)];
        b.name = "Bus " + std::to_string(i);
        b.mixer.output = (i + 1 < 800) ? busIds[static_cast<std::size_t>(i + 1)] : std::string(kMasterOutputId);
        snap.buses.push_back(std::move(b));
    }

    const auto start = std::chrono::steady_clock::now();
    auto err = CommandBus::validateSnapshot(snap);
    const auto elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();

    REQUIRE_FALSE(err.has_value());
    // Linear validation of 800 buses should finish well below 150 ms even in Debug.
    REQUIRE(elapsedMs < 150);
}

TEST_CASE("Defect 16: saveProjectAs fails when source project folder vanished", "[regression][d16]")
{
    RegTempDir temp;
    const auto srcDir = temp.path / "vanished-src";
    const auto dstDir = temp.path / "dst-after-vanish";

    ProjectSession session;
    REQUIRE(session.createProject(srcDir, {generateId(), "Vanish", 48000, 120.0, {4, 4}}).ok);
    writeFileBytes(srcDir / "media" / "track.wav", "audio");
    REQUIRE(session.bus().execute(ImportMediaCommand{generateId(), "media/track.wav", "h", 48000}).ok);
    REQUIRE(session.saveProject().ok);

    // Source folder disappears externally while session is open.
    std::error_code ec;
    removeAllLong(srcDir, ec);
    REQUIRE_FALSE(pathExistsLong(srcDir, ec));

    auto res = session.saveProjectAs(dstDir);
    REQUIRE_FALSE(res.ok);
    REQUIRE(res.error.has_value());
    REQUIRE(res.error->code == StorageErrorCode::IoError);
    REQUIRE_FALSE(pathExistsLong(dstDir, ec));
    REQUIRE(session.projectDirectory() == srcDir);
}

TEST_CASE("Publishing without a confirmed directory sync never leaves a half rolled back project", "[regression][r1]")
{
    RegTempDir temp;
    const auto source = temp.path / "source";
    {
        ProjectSession s;
        REQUIRE(s.createProject(source, {generateId(), "Source", 48000, 120.0, {4, 4}}).ok);
    }
    writeFileBytes(source / "media" / "a.wav", "audio");

    bool failing = false;
    ProjectSession::Options opts;
    opts.atomicWriteOptions.faultHook = [&](AtomicWriteStage stage,
                                            const std::filesystem::path &) -> std::optional<StorageError> {
        if (failing && stage == AtomicWriteStage::DirSync)
            return StorageError{StorageErrorCode::SwapCompletedWithoutDirSync, "test", "Injected failure"};
        return std::nullopt;
    };
    ProjectSession session(std::move(opts));
    REQUIRE(session.openProject(source).ok);

    failing = true;
    std::error_code ec;
    REQUIRE_FALSE(session.saveProjectAs(temp.path / "copy").ok);
    CHECK_FALSE(pathExistsLong(temp.path / "copy", ec));
    REQUIRE_FALSE(session.createProject(temp.path / "fresh", {generateId(), "Fresh", 48000, 120.0, {4, 4}}).ok);
    CHECK_FALSE(pathExistsLong(temp.path / "fresh", ec));
    CHECK(session.projectDirectory() == source);
}

TEST_CASE("Save As never deletes a media file another program put in the destination", "[regression][r2]")
{
    RegTempDir temp;
    const auto source = temp.path / "source";
    const auto target = temp.path / "copy";
    ProjectSession::Options opts;
    bool first = true;
    opts.copyFileHook = [&](const std::filesystem::path &from, const std::filesystem::path &to) {
        // While the first file is copied, another program creates the second one.
        if (std::exchange(first, false))
            writeFileBytes(to.parent_path() / (to.filename() == "a.wav" ? "b.wav" : "a.wav"), "theirs");
        std::error_code ec;
        copyFileLong(from, to, ec);
        return ec ? OperationResult::failure({StorageErrorCode::IoError, pathToUtf8(to), ec.message()})
                  : OperationResult::success();
    };
    ProjectSession session(std::move(opts));
    REQUIRE(session.createProject(source, {generateId(), "Source", 48000, 120.0, {4, 4}}).ok);
    writeFileBytes(source / "media" / "a.wav", "ours");
    writeFileBytes(source / "media" / "b.wav", "ours");

    REQUIRE_FALSE(session.saveProjectAs(target).ok);
    std::size_t survivors = 0;
    for (const auto *name : {"a.wav", "b.wav"})
    {
        std::error_code ec;
        if (!pathExistsLong(target / "media" / name, ec))
            continue;
        ++survivors;
        CHECK(readFileBytes(target / "media" / name) == "theirs");
    }
    CHECK(survivors == 1);
}

TEST_CASE("An exception in the middle of Save As still rolls back what it created", "[regression][r3]")
{
    RegTempDir temp;
    const auto source = temp.path / "source";
    ProjectSession::Options opts;
    opts.copyFileHook = [](const std::filesystem::path &, const std::filesystem::path &) -> OperationResult {
        throw std::runtime_error("unexpected");
    };
    ProjectSession session(std::move(opts));
    REQUIRE(session.createProject(source, {generateId(), "Source", 48000, 120.0, {4, 4}}).ok);
    writeFileBytes(source / "media" / "a.wav", "audio");

    REQUIRE_FALSE(session.saveProjectAs(temp.path / "copy").ok);
    std::error_code ec;
    CHECK_FALSE(pathExistsLong(temp.path / "copy", ec));
}

TEST_CASE("An exception after a copied file removes that file too", "[regression][r3]")
{
    RegTempDir temp;
    const auto source = temp.path / "source";
    ProjectSession::Options opts;
    int calls = 0;
    opts.copyFileHook = [&](const std::filesystem::path &from, const std::filesystem::path &to) -> OperationResult {
        if (++calls == 2)
            throw std::runtime_error("unexpected");
        std::error_code ec;
        CHECK(copyFileLong(from, to, ec));
        return OperationResult::success();
    };
    ProjectSession session(std::move(opts));
    REQUIRE(session.createProject(source, {generateId(), "Source", 48000, 120.0, {4, 4}}).ok);
    // A copy keeps the read-only attribute, which must not stop the rollback.
    for (const auto *name : {"a.wav", "b.wav"})
    {
        writeFileBytes(source / "media" / name, "audio");
        std::filesystem::permissions(source / "media" / name, std::filesystem::perms::owner_write,
                                     std::filesystem::perm_options::remove);
    }

    REQUIRE_FALSE(session.saveProjectAs(temp.path / "copy").ok);
    CHECK(calls == 2);
    std::error_code ec;
    CHECK_FALSE(pathExistsLong(temp.path / "copy", ec));
    for (const auto *name : {"a.wav", "b.wav"})
    {
        std::filesystem::permissions(source / "media" / name, std::filesystem::perms::owner_write,
                                     std::filesystem::perm_options::add);
    }
}

TEST_CASE("Completions deferred by a notification keep their order", "[regression][r4]")
{
    RegTempDir temp;
    std::mutex mutex;
    std::deque<std::function<void()>> queue;
    auto runNext = [&] {
        std::function<void()> fn;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (queue.empty())
                return false;
            fn = std::move(queue.front());
            queue.pop_front();
        }
        fn();
        return true;
    };

    ProjectSession::Options opts;
    opts.dispatcher = [&](std::function<void()> fn) {
        std::lock_guard<std::mutex> lock(mutex);
        queue.push_back(std::move(fn));
    };
    ProjectSession session(std::move(opts));
    REQUIRE(session.createProject(temp.path / "project", {generateId(), "Order", 48000, 120.0, {4, 4}}).ok);

    std::vector<int> order;
    session.saveProjectAsync([&](OperationResult) { order.push_back(1); });
    session.saveProjectAsync([&](OperationResult) { order.push_back(2); });
    session.waitForPendingOperations();

    // A nested message loop delivers the first completion in the middle of a notification.
    const auto token = session.addObserver([&](const SessionChangeEvent &) { runNext(); });
    REQUIRE(session.bus().execute(AddTrackCommand{generateId(), "Track"}).ok);
    session.removeObserver(token);
    CHECK(order.empty());
    while (runNext())
    {
    }
    CHECK(order == std::vector<int>{1, 2});
}

TEST_CASE("A trailing separator does not change the project folder", "[regression][r5]")
{
    RegTempDir temp;
    const auto dir = temp.path / "project";
    ProjectSession session;
    REQUIRE(session.createProject(dir / "", {generateId(), "Slash", 48000, 120.0, {4, 4}}).ok);
    CHECK(session.projectDirectory() == dir);
}

#if defined(_WIN32)
// Reads every date of a file, or sets them all, including the one the system normally controls.
FILE_BASIC_INFO exchangeDates(const std::filesystem::path &file, const FILE_BASIC_INFO *wanted)
{
    const HANDLE handle =
        ::CreateFileW(file.c_str(), FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES,
                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    REQUIRE(handle != INVALID_HANDLE_VALUE);
    FILE_BASIC_INFO dates{};
    const bool ok = wanted != nullptr
                        ? ::SetFileInformationByHandle(handle, FileBasicInfo, const_cast<FILE_BASIC_INFO *>(wanted),
                                                       sizeof(*wanted)) != 0
                        : ::GetFileInformationByHandleEx(handle, FileBasicInfo, &dates, sizeof(dates)) != 0;
    ::CloseHandle(handle);
    REQUIRE(ok);
    return dates;
}
#endif

TEST_CASE("Removing a file of ours compares its content, not only its identity", "[regression][r16]")
{
    RegTempDir temp;
    const auto file = temp.path / "x.wav";
    const auto removed = [&](const std::string &found, const std::string &original) {
        writeFileBytes(file, found);
        const auto identity = fileIdentityLong(file);
        REQUIRE(identity.has_value());
        std::istringstream stream(original);
        const bool result = removeFileIfSameLong(file, *identity, stream);
        std::error_code ec;
        CHECK(pathExistsLong(file, ec) == !result);
        return result;
    };
    const std::string large(200 * 1024, 'a');
    CHECK(removed("ours", "ours"));
    CHECK(removed(large, large));
    CHECK(removed(large, large + "rest of an interrupted copy"));
    CHECK_FALSE(removed("mine", "ours"));
    CHECK_FALSE(removed(large + "b", large + "a"));
    CHECK_FALSE(removed("ours and more", "ours"));

    writeFileBytes(file, "ours");
    std::istringstream failing("our");
    failing.exceptions(std::ios::failbit);
    CHECK_THROWS(removeFileIfSameLong(file, *fileIdentityLong(file), failing));
    // Nothing keeps the file open after the exception.
    writeFileBytes(file, "theirs");
    CHECK(readFileBytes(file) == "theirs");
}

TEST_CASE("A file that changes while its content is compared is not removed", "[regression][r17]")
{
    // Another program acts in the middle of the comparison, right when the original is read.
    struct ChangingBuffer : std::stringbuf
    {
        std::filesystem::path file;
        bool changed = false;

        ChangingBuffer(const std::string &text, std::filesystem::path path)
            : std::stringbuf(text), file(std::move(path))
        {
        }

        std::streamsize xsgetn(char *buffer, std::streamsize count) override
        {
            // Longer than the clock step that file systems use for their dates.
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
#if defined(_WIN32)
            // Denying writes to the file does not cover its alternate streams.
            const HANDLE notes =
                ::CreateFileW((file.native() + L":notes").c_str(), GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS, 0, nullptr);
            DWORD written = 0;
            changed = notes != INVALID_HANDLE_VALUE && ::WriteFile(notes, "mine", 4, &written, nullptr) != 0;
            ::CloseHandle(notes);
#else
            std::filesystem::permissions(file, std::filesystem::perms::owner_all);
            changed = true;
#endif
            return std::stringbuf::xsgetn(buffer, count);
        }
    };
    RegTempDir temp;
    const auto file = temp.path / "x.wav";
    writeFileBytes(file, "ours");
    const auto identity = fileIdentityLong(file);
    REQUIRE(identity.has_value());
    ChangingBuffer buffer("ours", file);
    std::istream original(&buffer);
    CHECK_FALSE(removeFileIfSameLong(file, *identity, original));
    std::error_code ec;
    CHECK(pathExistsLong(file, ec));
    CHECK(buffer.changed);
}

TEST_CASE("Rollback never deletes a file that replaced or changed the copied one", "[regression][r6]")
{
    enum class Change
    {
        Replace,
        Edit,
        EditKeepingSizeAndDate,
        EditKeepingEveryDate,
    };
    const auto change =
        GENERATE(Change::Replace, Change::Edit, Change::EditKeepingSizeAndDate, Change::EditKeepingEveryDate);
#if !defined(_WIN32)
    if (change == Change::EditKeepingEveryDate)
        return; // A program cannot set st_ctim.
#endif
    const std::string theirs = change == Change::Edit ? "longer than ours" : "mine";
    RegTempDir temp;
    const auto source = temp.path / "source";
    const auto target = temp.path / "copy";
    const auto media = target / "media" / "x.wav";
    ProjectSession::Options opts;
    opts.beforeWriteHook = [&](const std::filesystem::path &json) {
        if (json.parent_path() != target)
            return;
        // Longer than the clock step that file systems use for their dates.
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        const auto date = std::filesystem::last_write_time(media);
#if defined(_WIN32)
        FILE_BASIC_INFO dates{};
        if (change == Change::EditKeepingEveryDate)
            dates = exchangeDates(media, nullptr);
#endif
        if (change == Change::Replace)
            std::filesystem::rename(media, temp.path / "moved.wav");
        writeFileBytes(media, theirs);
        if (change != Change::Edit)
            std::filesystem::last_write_time(media, date);
#if defined(_WIN32)
        if (change == Change::EditKeepingEveryDate)
        {
            const auto before = fileIdentityLong(media);
            exchangeDates(media, &dates);
            // Otherwise the dates alone would tell the files apart and this case would test nothing.
            CHECK(before != fileIdentityLong(media));
            CHECK(exchangeDates(media, nullptr).ChangeTime.QuadPart == dates.ChangeTime.QuadPart);
        }
#endif
        writeFileBytes(json, "conflict");
    };
    ProjectSession session(std::move(opts));
    REQUIRE(session.createProject(source, {generateId(), "Source", 48000, 120.0, {4, 4}}).ok);
    writeFileBytes(source / "media" / "x.wav", "ours");

    REQUIRE_FALSE(session.saveProjectAs(target).ok);
    CHECK(readFileBytes(target / "projeto.json") == "conflict");
    std::error_code ec;
    REQUIRE(pathExistsLong(media, ec));
    CHECK(readFileBytes(media) == theirs);
}

TEST_CASE("Save As refuses a folder another program put in the destination", "[regression][r7]")
{
    RegTempDir temp;
    const auto source = temp.path / "source";
    const auto target = temp.path / "copy";
    // In media/, because nothing in stems/ stops a save. The folder that is copied first depends on the system, so the
    // other program makes the other one.
    std::filesystem::path theirs;
    ProjectSession::Options opts;
    opts.copyFileHook = [&](const std::filesystem::path &from, const std::filesystem::path &to) {
        std::error_code ec;
        if (theirs.empty())
        {
            theirs = target / "media" / (from.parent_path().filename() == "one" ? "two" : "one");
            std::filesystem::create_directories(theirs, ec);
        }
        copyFileLong(from, to, ec);
        return OperationResult::success();
    };
    ProjectSession session(std::move(opts));
    REQUIRE(session.createProject(source, {generateId(), "Source", 48000, 120.0, {4, 4}}).ok);
    for (const auto *folder : {"one", "two"})
    {
        std::filesystem::create_directories(source / "media" / folder);
        writeFileBytes(source / "media" / folder / "a.wav", "audio");
    }

    const auto saved = session.saveProjectAs(target);
    REQUIRE_FALSE(saved.ok);
    CHECK(saved.error->code == StorageErrorCode::TargetNotEmpty);
    REQUIRE_FALSE(theirs.empty());
    // Theirs stays as it was, and nothing of ours does.
    std::vector<std::filesystem::path> left;
    for (const auto &item : std::filesystem::recursive_directory_iterator(target / "media"))
        left.push_back(item.path());
    CHECK(left == std::vector{theirs});
}

TEST_CASE("A completion consumed by a nested message loop is still delivered", "[regression][r8]")
{
    RegTempDir temp;
    std::mutex mutex;
    std::deque<std::function<void()>> queue;
    auto runAll = [&] {
        for (;;)
        {
            std::function<void()> fn;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (queue.empty())
                    return;
                fn = std::move(queue.front());
                queue.pop_front();
            }
            fn();
        }
    };
    ProjectSession::Options opts;
    opts.dispatcher = [&](std::function<void()> fn) {
        std::lock_guard<std::mutex> lock(mutex);
        queue.push_back(std::move(fn));
    };
    ProjectSession session(std::move(opts));
    const auto dir = temp.path / "project";
    REQUIRE(session.createProject(dir, {generateId(), "Nested", 48000, 120.0, {4, 4}}).ok);

    std::optional<OpenResult> opened;
    session.openProjectAsync(dir, [&](OpenResult result) { opened = std::move(result); });
    session.waitForPendingOperations();
    const auto token = session.addObserver([&](const SessionChangeEvent &) { runAll(); });
    REQUIRE(session.bus().execute(AddTrackCommand{generateId(), "Track"}).ok);
    session.removeObserver(token);
    CHECK_FALSE(opened.has_value());

    runAll();
    REQUIRE(opened.has_value());
    CHECK_FALSE(opened->ok); // The edit came after the request, so it wins.
    CHECK(session.bus().snapshot().tracks.size() == 1);
    CHECK(session.saveProject().ok);
}

TEST_CASE("An observer that edits the project cannot replace it afterwards", "[regression][r9]")
{
    RegTempDir temp;
    const auto dir = temp.path / "project";
    ProjectSession session;
    bool entered = false;
    int laterCalls = 0;
    ObserverToken removed = 0;
    session.addObserver([&](const SessionChangeEvent &) {
        if (std::exchange(entered, true))
            return;
        session.removeObserver(removed);
        REQUIRE(session.bus().execute(AddTrackCommand{generateId(), "Track"}).ok);
        const auto reopened = session.openProject(dir);
        CHECK_FALSE(reopened.ok);
        CHECK(reopened.error->code == StorageErrorCode::ReentrancyNotAllowed);
    });
    removed = session.addObserver([](const SessionChangeEvent &) { FAIL("This observer was removed"); });
    session.addObserver([&](const SessionChangeEvent &) { ++laterCalls; });

    REQUIRE(session.createProject(dir, {generateId(), "Nested", 48000, 120.0, {4, 4}}).ok);
    CHECK(session.bus().snapshot().tracks.size() == 1);
    CHECK(laterCalls == 2); // Once for the edit and once for the new project.
    CHECK(session.openProject(dir).ok);
}

TEST_CASE("Closing a session releases callbacks that were never delivered", "[regression][r10]")
{
    RegTempDir temp;
    const auto marker = std::make_shared<int>(1);
    {
        ProjectSession session;
        REQUIRE(session.createProject(temp.path / "project", {generateId(), "Leak", 48000, 120.0, {4, 4}}).ok);
        session.saveProjectAsync([marker](OperationResult) {});
    }
    CHECK(marker.use_count() == 1);
}

TEST_CASE("A dispatcher that throws does not lose or repeat a completion", "[regression][r11]")
{
    const bool keepsFunction = GENERATE(false, true);
    RegTempDir temp;
    const auto dir = temp.path / "project";
    std::mutex mutex;
    std::vector<std::function<void()>> kept;
    ProjectSession::Options opts;
    opts.dispatcher = [&](std::function<void()> fn) {
        if (keepsFunction)
        {
            std::lock_guard<std::mutex> lock(mutex);
            kept.push_back(std::move(fn));
        }
        throw std::runtime_error("dispatcher failed");
    };
    ProjectSession session(std::move(opts));
    REQUIRE(session.createProject(dir, {generateId(), "Throwing", 48000, 120.0, {4, 4}}).ok);

    int delivered = 0;
    session.openProjectAsync(dir, [&](OpenResult result) {
        ++delivered;
        CHECK(result.ok);
    });
    session.waitForPendingOperations();
    for (auto &fn : kept)
        fn();
    CHECK(delivered == 1);
    CHECK(session.saveProject().ok);
}

TEST_CASE("A deferred completion that throws does not stop the app or the next ones", "[regression][r12]")
{
    RegTempDir temp;
    ProjectSession session;
    std::vector<int> order;
    bool entered = false;
    session.addObserver([&](const SessionChangeEvent &) {
        if (std::exchange(entered, true))
            return;
        session.saveProjectAsync([&](OperationResult) {
            order.push_back(1);
            throw std::runtime_error("callback failed");
        });
        session.saveProjectAsync([&](OperationResult) { order.push_back(2); });
        session.waitForPendingOperations();
        CHECK(order.empty());
    });
    REQUIRE(session.createProject(temp.path / "project", {generateId(), "Throwing", 48000, 120.0, {4, 4}}).ok);
    CHECK(order == std::vector<int>{1, 2});
    CHECK(session.saveProject().ok);
}

TEST_CASE("A completion that throws or pumps again does not lose the next ones", "[regression][r13]")
{
    const bool throws = GENERATE(false, true);
    const bool failingDispatcher = GENERATE(false, true);
    RegTempDir temp;
    ProjectSession::Options opts;
    if (failingDispatcher)
        opts.dispatcher = [](std::function<void()>) { throw std::runtime_error("dispatcher failed"); };
    ProjectSession session(std::move(opts));
    REQUIRE(session.createProject(temp.path / "project", {generateId(), "Queue", 48000, 120.0, {4, 4}}).ok);

    std::vector<int> order;
    // The worker must finish both before the first delivery, or the second one is never at risk.
    session.saveProjectAsync([&](OperationResult) {
        order.push_back(1);
        if (throws)
            throw std::runtime_error("callback failed");
        session.waitForPendingOperations();
        CHECK(order == std::vector<int>{1, 2});
    });
    session.saveProjectAsAsync(temp.path / "copy", [&](OperationResult result) {
        order.push_back(2);
        CHECK(result.ok);
    });
    if (throws)
        CHECK_THROWS_AS(session.waitForPendingOperations(), std::runtime_error);
    session.waitForPendingOperations();
    CHECK(order == std::vector<int>{1, 2});
    CHECK(session.saveProject().ok);
}

TEST_CASE("A deferred completion that throws asks the dispatcher for the next ones", "[regression][r14]")
{
    RegTempDir temp;
    std::mutex mutex;
    std::deque<std::function<void()>> messages;
    ProjectSession::Options opts;
    opts.dispatcher = [&](std::function<void()> fn) {
        std::lock_guard<std::mutex> lock(mutex);
        messages.push_back(std::move(fn));
    };
    int failures = 0;
    const auto runMessages = [&] {
        for (;;)
        {
            std::function<void()> fn;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (messages.empty())
                    return;
                fn = std::move(messages.front());
                messages.pop_front();
            }
            try
            {
                fn();
            }
            catch (const std::runtime_error &)
            {
                ++failures;
            }
        }
    };
    ProjectSession session(std::move(opts));
    REQUIRE(session.createProject(temp.path / "project", {generateId(), "Nested", 48000, 120.0, {4, 4}}).ok);

    std::vector<int> order;
    session.saveProjectAsync([&](OperationResult) {
        order.push_back(1);
        throw std::runtime_error("callback failed");
    });
    session.saveProjectAsync([&](OperationResult) { order.push_back(2); });
    bool entered = false;
    // This observer runs while the bus is notifying, so both completions are put off.
    const auto token = session.bus().addObserver([&](const ChangeEvent &) {
        if (std::exchange(entered, true))
            return;
        session.waitForPendingOperations();
        runMessages();
        CHECK(order.empty());
    });
    REQUIRE(session.bus().execute(AddTrackCommand{generateId(), "Track"}).ok);
    session.bus().removeObserver(token);
    runMessages();
    CHECK(failures == 1);
    CHECK(order == std::vector<int>{1, 2});
}

#if !defined(_WIN32)
TEST_CASE("A named pipe in place of the project file does not block the session", "[regression][r15]")
{
    RegTempDir temp;
    const auto dir = temp.path / "project";
    ProjectSession session;
    REQUIRE(session.createProject(dir, {generateId(), "Pipe", 48000, 120.0, {4, 4}}).ok);
    REQUIRE(std::filesystem::remove(dir / "projeto.json"));
    REQUIRE(::mkfifo((dir / "projeto.json").c_str(), 0600) == 0);
    CHECK_FALSE(session.openProject(dir).ok);
}
#endif
