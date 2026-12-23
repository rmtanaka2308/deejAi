#include "AtomicFile.h"
#include "PathUtils.h"
#include "ProjectSession.h"
#include "StorageTypes.h"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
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

namespace
{
using namespace deejai;
using namespace deejai::storage;

struct TempDir
{
    std::filesystem::path path;

    TempDir()
    {
        const auto base = std::filesystem::temp_directory_path();
        path = base / utf8ToPath("deejai-crash-test-" + generateId());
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

struct ChildProcess
{
#if defined(_WIN32)
    HANDLE processHandle = nullptr;
    HANDLE threadHandle = nullptr;
#else
    pid_t pid = -1;
#endif

    bool start(const std::filesystem::path &exePath, const std::filesystem::path &projectDir,
               const std::filesystem::path &readyFile, int maxIterations)
    {
#if defined(_WIN32)
        auto quoteArg = [](const std::wstring &arg) { return L"\"" + arg + L"\""; };
        std::wstring cmdLine = quoteArg(exePath.wstring()) + L" " + quoteArg(projectDir.wstring()) + L" " +
                               quoteArg(readyFile.wstring()) + L" " + std::to_wstring(maxIterations);
        std::vector<wchar_t> mutableCmd(cmdLine.begin(), cmdLine.end());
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
            const auto dirStr = projectDir.string();
            const auto readyStr = readyFile.string();
            const auto iterStr = std::to_string(maxIterations);
            char *const argv[] = {const_cast<char *>(exeStr.c_str()), const_cast<char *>(dirStr.c_str()),
                                  const_cast<char *>(readyStr.c_str()), const_cast<char *>(iterStr.c_str()), nullptr};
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
            ::WaitForSingleObject(processHandle, 5000);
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

    ~ChildProcess()
    {
        forceKillAndWait();
    }
};

void verifyValidCrashVersion(const ProjectSnapshot &snap)
{
    REQUIRE(snap.id == "11111111-2222-4333-8444-555555555555");
    REQUIRE(snap.tracks.size() == 1);
    const auto &name = snap.tracks[0].name;
    REQUIRE(name.starts_with("Version "));
    const int version = std::stoi(name.substr(8));
    REQUIRE(version >= 1);
    const double expectedBpm = 100.0 + static_cast<double>(version % 150);
    REQUIRE(snap.tempo.bpm == expectedBpm);
}
} // namespace

TEST_CASE("Force-killing a child writer mid-save never corrupts projeto.json", "[storage][crash]")
{
    TempDir temp;
    const auto projectDir = temp.path / "project";
    std::error_code ec;
    createDirectoriesLong(projectDir, ec);
    REQUIRE_FALSE(ec);

    // Seed an unrelated user file to ensure abandoned-temp cleanup never touches it.
    const auto unrelatedFile = projectDir / "notes.tmp";
    {
        std::ofstream f(toNativeLongPath(unrelatedFile), std::ios::binary);
        f << "keep me";
    }

    const auto writerExe = utf8ToPath(STORAGE_CRASH_WRITER_PATH);
    REQUIRE(isRegularFileLong(writerExe, ec));

    // Repeatedly spawn the writer and kill it at staggered timings mid-loop.
    constexpr int kKills = 12;
    for (int round = 0; round < kKills; ++round)
    {
        const auto readyFile = temp.path / utf8ToPath("ready-" + std::to_string(round) + ".flag");
        ChildProcess child;
        REQUIRE(child.start(writerExe, projectDir, readyFile, 50000));

        // Wait until the child has completed at least one save and is actively looping.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!isRegularFileLong(readyFile, ec) && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        REQUIRE(isRegularFileLong(readyFile, ec));

        // Vary kill timing across rounds (3 ms .. 36 ms) to hit different write stages.
        std::this_thread::sleep_for(std::chrono::milliseconds(3 + (round * 3)));
        child.forceKillAndWait();

        // After every forceful termination, projeto.json must exist and open cleanly
        // to one of the exact valid versions written by the child.
        const auto projectFile = projectDir / utf8ToPath(kProjectFileName);
        REQUIRE(isRegularFileLong(projectFile, ec));

        // In this crash test we just terminated the child writer, so set minTempCleanupAge=0
        // to verify immediate cleanup of abandoned temp files from the dead writer.
        ProjectSession::Options openOpts;
        openOpts.minTempCleanupAge = std::chrono::seconds(0);
        ProjectSession session(std::move(openOpts));
        auto opened = session.openProject(projectDir);
        INFO("Round " << round << " error: " << (opened.error ? opened.error->message : "none"));
        REQUIRE(opened.ok);
        verifyValidCrashVersion(session.bus().snapshot());

        // Opening cleans up any abandoned deejAi temp files while preserving unrelated files.
        REQUIRE(isRegularFileLong(unrelatedFile, ec));
        for (const auto &entry : std::filesystem::directory_iterator(toNativeLongPath(projectDir)))
        {
            const auto name = pathToUtf8(entry.path().filename());
            REQUIRE_FALSE(isOwnedTempFileName(name, kProjectFileName));
        }
    }
}

TEST_CASE("Atomic write fault injection at every stage keeps previous projeto.json intact", "[storage][crash]")
{
    TempDir temp;
    const auto projectFile = temp.path / utf8ToPath(kProjectFileName);
    const std::string originalContent = "{\"marker\":\"original\"}\n";
    REQUIRE(atomicWriteFile(projectFile, originalContent).ok);

    const std::vector<AtomicWriteStage> stages = {
        AtomicWriteStage::Create, AtomicWriteStage::Write, AtomicWriteStage::Sync,
        AtomicWriteStage::Verify, AtomicWriteStage::Swap,
    };

    for (const auto stage : stages)
    {
        AtomicWriteOptions opts;
        opts.maxSwapRetries = 0;
        opts.faultHook = [stage](AtomicWriteStage current,
                                 const std::filesystem::path &) -> std::optional<StorageError> {
            if (current == stage)
                return StorageError{StorageErrorCode::IoError, "test", "Injected failure"};
            return std::nullopt;
        };

        auto res = atomicWriteFile(projectFile, "{\"marker\":\"new\"}\n", opts);
        REQUIRE_FALSE(res.ok);
        REQUIRE(res.error.has_value());

        // Original content must remain byte-for-byte intact.
        auto readBack = readFileBounded(projectFile, 1024);
        REQUIRE(readBack.ok);
        REQUIRE(readBack.content == originalContent);

        // No temporary files may be left behind.
        for (const auto &entry : std::filesystem::directory_iterator(toNativeLongPath(temp.path)))
        {
            const auto name = pathToUtf8(entry.path().filename());
            REQUIRE_FALSE(isOwnedTempFileName(name, kProjectFileName));
        }
    }
}

TEST_CASE("A target that cannot be compared yet is tried again and never replaced blindly", "[storage][crash]")
{
    TempDir temp;
    const auto file = temp.path / utf8ToPath(kProjectFileName);
    REQUIRE(atomicWriteFile(file, "original").ok);

    int busyAnswers = 2;
    AtomicWriteOptions opts;
    opts.maxSwapRetries = 3;
    opts.initialRetryDelayMs = 1;
    opts.confirmReplace = [&]() -> std::optional<StorageError> {
        if (busyAnswers-- > 0)
            return StorageError{StorageErrorCode::BusyOrLocked, "test", "Open in another program"};
        return std::nullopt;
    };
    CHECK(atomicWriteFile(file, "new", opts).ok);
    CHECK(readFileBounded(file, 1024).content == "new");

    busyAnswers = 1000;
    const auto refused = atomicWriteFile(file, "newer", opts);
    REQUIRE(refused.error.has_value());
    CHECK(refused.error->code == StorageErrorCode::BusyOrLocked);
    CHECK(readFileBounded(file, 1024).content == "new");
    CHECK(std::distance(std::filesystem::directory_iterator(temp.path), {}) == 1); // No temporary file left.
}

#if defined(_WIN32)
TEST_CASE("Windows sharing lock retries briefly and preserves original file on failure", "[storage][crash]")
{
    TempDir temp;
    const auto projectFile = temp.path / utf8ToPath(kProjectFileName);
    const std::string originalContent = "{\"marker\":\"v1\"}\n";
    REQUIRE(atomicWriteFile(projectFile, originalContent).ok);

    const auto longPath = toNativeLongPath(projectFile);
    // Hold the file open WITHOUT FILE_SHARE_DELETE to simulate an AV/syncer lock.
    HANDLE lockHandle = ::CreateFileW(longPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(lockHandle != INVALID_HANDLE_VALUE);

    // Permanent lock -> retries exhaust and report BusyOrLocked with original intact.
    {
        AtomicWriteOptions opts;
        opts.maxSwapRetries = 3;
        opts.initialRetryDelayMs = 2;
        auto res = atomicWriteFile(projectFile, "{\"marker\":\"v2\"}\n", opts);
        REQUIRE_FALSE(res.ok);
        REQUIRE(res.error.has_value());
        REQUIRE(res.error->code == StorageErrorCode::BusyOrLocked);

        auto readBack = readFileBounded(projectFile, 1024);
        REQUIRE(readBack.ok);
        REQUIRE(readBack.content == originalContent);
    }

    // Transient lock released shortly after save starts -> succeeds on retry.
    std::thread releaser([lockHandle]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        ::CloseHandle(lockHandle);
    });

    AtomicWriteOptions retryOpts;
    retryOpts.maxSwapRetries = 5;
    retryOpts.initialRetryDelayMs = 10;
    auto retryRes = atomicWriteFile(projectFile, "{\"marker\":\"v2\"}\n", retryOpts);
    releaser.join();

    REQUIRE(retryRes.ok);
    auto readBack = readFileBounded(projectFile, 1024);
    REQUIRE(readBack.ok);
    REQUIRE(readBack.content == "{\"marker\":\"v2\"}\n");
}
#endif
