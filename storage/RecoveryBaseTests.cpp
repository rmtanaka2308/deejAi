#include "AtomicFile.h"
#include "Autosave.h"
#include "CommandBus.h"
#include "PathUtils.h"
#include "ProjectCodec.h"
#include "ProjectSession.h"
#include "StorageTypes.h"

#include <algorithm>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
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
#include <sys/stat.h>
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
        path = std::filesystem::temp_directory_path() / utf8ToPath("deejai-recovery-base-test-" + generateId());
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

void writeRawFile(const std::filesystem::path &path, std::string_view content)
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

std::string readRawFile(const std::filesystem::path &path)
{
    auto res = readFileBounded(path, kMaxProjectFileBytes);
    REQUIRE(res.ok);
    return res.content;
}

// Makes an existing regular file unreadable for the duration of its scope so
// tests can verify that storage probes actual read-open ability, not just stat.
class UnreadableFileGuard
{
  public:
    explicit UnreadableFileGuard(const std::filesystem::path &path) : path_(path)
    {
#if defined(_WIN32)
        // Exclusive handle with zero share flags: GetFileAttributesExW / stat still
        // reports a regular file, while opening it for reading fails with sharing violation.
        handle_ = ::CreateFileW(toNativeLongPath(path_).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        active_ = (handle_ != INVALID_HANDLE_VALUE);
#else
        if (::geteuid() != 0)
            active_ = (::chmod(path_.c_str(), 0000) == 0);
#endif
    }

    ~UnreadableFileGuard()
    {
        release();
    }

    UnreadableFileGuard(const UnreadableFileGuard &) = delete;
    UnreadableFileGuard &operator=(const UnreadableFileGuard &) = delete;

    bool active() const noexcept
    {
        return active_;
    }

    void release()
    {
        if (!active_)
            return;
#if defined(_WIN32)
        if (handle_ != INVALID_HANDLE_VALUE)
        {
            ::CloseHandle(handle_);
            handle_ = INVALID_HANDLE_VALUE;
        }
#else
        ::chmod(path_.c_str(), 0644);
#endif
        active_ = false;
    }

  private:
    std::filesystem::path path_;
    bool active_ = false;
#if defined(_WIN32)
    HANDLE handle_ = INVALID_HANDLE_VALUE;
#endif
};

ProjectSession::LoadResult loadProjectSync(ProjectSession &session, const std::filesystem::path &dir)
{
    std::optional<ProjectSession::LoadResult> result;
    session.loadProjectAsync(dir, [&](ProjectSession::LoadResult loaded) {
        REQUIRE_FALSE(result.has_value());
        result = std::move(loaded);
    });
    session.waitForPendingOperations();
    REQUIRE(result.has_value());
    return std::move(*result);
}

std::string serializeOrRequire(const ProjectSnapshot &snap)
{
    auto res = serializeProject(snap);
    REQUIRE(res.ok);
    return std::move(res.jsonText);
}

void writeBackupWithTime(const std::filesystem::path &path, std::string_view content,
                         std::filesystem::file_time_type mtime)
{
    writeRawFile(path, content);
    std::error_code ec;
    std::filesystem::last_write_time(toNativeLongPath(path), mtime, ec);
    REQUIRE_FALSE(ec);
}
} // namespace

// ============================================================================
// 1. Missing and unreadable media detection on project load (#242)
// ============================================================================

TEST_CASE("Opening a project reports unreadable media files alongside missing ones without failing",
          "[storage][recovery-base][missing-media]")
{
    TempDir temp;
    const auto dir = temp.path / "proj-unreadable";
    const auto readablePath = dir / "media" / "readable.wav";
    const auto unreadablePath = dir / "media" / "unreadable.wav";
    const auto missingPath = dir / "media" / "missing.wav";

    const auto mReadable = generateId();
    const auto mUnreadable = generateId();
    const auto mMissing = generateId();

    {
        ProjectSession creator;
        REQUIRE(creator.createProject(dir, {generateId(), "Unreadable Media", 48000, 120.0, {4, 4}}).ok);
        writeRawFile(readablePath, "audio-ok");
        writeRawFile(unreadablePath, "audio-locked");
        REQUIRE(creator.bus().execute(ImportMediaCommand{mReadable, "media/readable.wav", "", 48000}).ok);
        REQUIRE(creator.bus().execute(ImportMediaCommand{mUnreadable, "media/unreadable.wav", "", 48000}).ok);
        REQUIRE(creator.bus().execute(ImportMediaCommand{mMissing, "media/missing.wav", "", 48000}).ok);
        REQUIRE(creator.saveProject().ok);
    }

    UnreadableFileGuard lockGuard(unreadablePath);
    REQUIRE(lockGuard.active());

    SECTION("openProject reports both missing and unreadable media without marking project dirty")
    {
        ProjectSession opener;
        const auto res = opener.openProject(dir);
        REQUIRE(res.ok);
        CHECK_FALSE(opener.hasUnsavedChanges());
        CHECK(opener.bus().snapshot().media.size() == 3);
        REQUIRE(res.missingMedia == opener.missingMedia());
        REQUIRE(res.missingMedia.size() == 2);
        CHECK(res.missingMedia[0].mediaId == mUnreadable);
        CHECK(res.missingMedia[0].storedPath == "media/unreadable.wav");
        CHECK(res.missingMedia[1].mediaId == mMissing);
        CHECK(res.missingMedia[1].storedPath == "media/missing.wav");
    }

    SECTION("loadProjectAsync and replaceProject report unreadable media, and clear once files return")
    {
        {
            ProjectSession opener;
            auto loaded = loadProjectSync(opener, dir);
            REQUIRE(loaded.project != nullptr);
            REQUIRE(opener.replaceProject(*loaded.project).ok);
            CHECK_FALSE(opener.hasUnsavedChanges());
            REQUIRE(opener.missingMedia().size() == 2);
            CHECK(opener.missingMedia()[0].mediaId == mUnreadable);
            CHECK(opener.missingMedia()[1].mediaId == mMissing);
        }

        lockGuard.release();
        writeRawFile(missingPath, "audio-restored");

        ProjectSession reopened;
        const auto res = reopened.openProject(dir);
        REQUIRE(res.ok);
        CHECK(res.missingMedia.empty());
        CHECK(reopened.missingMedia().empty());
    }
}

// ============================================================================
// 2. Atomic media copy and temp cleanup (#227 / #241)
// ============================================================================

TEST_CASE("isOwnedMediaTempFileName matches only deejAi media temporary filenames",
          "[storage][recovery-base][atomic-media]")
{
    CHECK(isOwnedMediaTempFileName(".deejai-media-0123456789abcdef0123456789abcdef.tmp"));
    CHECK(isOwnedMediaTempFileName(".deejai-media-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.tmp"));

    CHECK_FALSE(isOwnedMediaTempFileName(""));
    CHECK_FALSE(isOwnedMediaTempFileName("song.wav"));
    CHECK_FALSE(isOwnedMediaTempFileName("deejai-media-0123456789abcdef0123456789abcdef.tmp"));
    CHECK_FALSE(isOwnedMediaTempFileName(".deejai-media-0123456789ABCDEF0123456789abcdef.tmp"));
    CHECK_FALSE(isOwnedMediaTempFileName(".deejai-media-0123456789abcdef.tmp"));
    CHECK_FALSE(isOwnedMediaTempFileName(".deejai-media-0123456789abcdef0123456789abcdef0.tmp"));
    CHECK_FALSE(isOwnedMediaTempFileName(".deejai-media-0123456789abcdef0123456789abcdef.wav"));
    CHECK_FALSE(isOwnedMediaTempFileName(".projeto.json.deejai-0123456789abcdef0123456789abcdef.tmp"));
}

TEST_CASE("atomicCopyFile copies via media temp file and never leaves a truncated target on error",
          "[storage][recovery-base][atomic-media]")
{
    TempDir temp;
    const auto src = temp.path / "source.wav";
    const auto dstDir = temp.path / "media";
    std::error_code ec;
    createDirectoriesLong(dstDir, ec);
    REQUIRE_FALSE(ec);

    const std::string payload(128 * 1024, 'M');
    writeRawFile(src, payload);

    SECTION("target path only appears after temp file is fully written, synced, and verified")
    {
        const auto dst = dstDir / "track.wav";
        std::vector<AtomicWriteStage> stages;
        std::filesystem::path seenTemp;

        AtomicWriteOptions opts;
        opts.replaceMode = ReplaceMode::FailIfExists;
        opts.faultHook = [&](AtomicWriteStage stage,
                             const std::filesystem::path &tempPath) -> std::optional<StorageError> {
            stages.push_back(stage);
            seenTemp = tempPath;
            CHECK(tempPath.parent_path() == dstDir);
            CHECK(isOwnedMediaTempFileName(pathToUtf8(tempPath.filename())));
            if (stage != AtomicWriteStage::DirSync)
            {
                std::error_code existsEc;
                CHECK_FALSE(pathExistsLong(dst, existsEc));
            }
            return std::nullopt;
        };

        const auto res = atomicCopyFile(src, dst, opts);
        REQUIRE(res.ok);
        CHECK(std::find(stages.begin(), stages.end(), AtomicWriteStage::Write) != stages.end());
        CHECK(std::find(stages.begin(), stages.end(), AtomicWriteStage::Sync) != stages.end());
        CHECK(std::find(stages.begin(), stages.end(), AtomicWriteStage::Verify) != stages.end());
        CHECK(std::find(stages.begin(), stages.end(), AtomicWriteStage::Swap) != stages.end());
        CHECK(readRawFile(dst) == payload);
        CHECK_FALSE(pathExistsLong(seenTemp, ec));
    }

    SECTION("fault at Write, Sync, Verify, or Swap cleans temp file and leaves no target file")
    {
        for (const auto failStage :
             {AtomicWriteStage::Write, AtomicWriteStage::Sync, AtomicWriteStage::Verify, AtomicWriteStage::Swap})
        {
            const auto dst = dstDir / ("fault-" + std::to_string(static_cast<int>(failStage)) + ".wav");
            std::filesystem::path seenTemp;
            AtomicWriteOptions opts;
            opts.replaceMode = ReplaceMode::FailIfExists;
            opts.faultHook = [&](AtomicWriteStage stage,
                                 const std::filesystem::path &tempPath) -> std::optional<StorageError> {
                seenTemp = tempPath;
                if (stage == failStage)
                    return StorageError{StorageErrorCode::IoError, pathToUtf8(tempPath), "Simulated copy fault"};
                return std::nullopt;
            };

            const auto res = atomicCopyFile(src, dst, opts);
            REQUIRE_FALSE(res.ok);
            CHECK_FALSE(pathExistsLong(dst, ec));
            if (!seenTemp.empty())
                CHECK_FALSE(pathExistsLong(seenTemp, ec));
        }
    }

    SECTION("FailIfExists refuses to overwrite an existing media file and removes temp file")
    {
        const auto dst = dstDir / "existing.wav";
        writeRawFile(dst, "keep-existing");
        std::filesystem::path seenTemp;

        AtomicWriteOptions opts;
        opts.replaceMode = ReplaceMode::FailIfExists;
        opts.faultHook = [&](AtomicWriteStage, const std::filesystem::path &tempPath) -> std::optional<StorageError> {
            seenTemp = tempPath;
            return std::nullopt;
        };

        const auto res = atomicCopyFile(src, dst, opts);
        REQUIRE_FALSE(res.ok);
        REQUIRE(res.error.has_value());
        CHECK(res.error->code == StorageErrorCode::TargetNotEmpty);
        CHECK(readRawFile(dst) == "keep-existing");
        if (!seenTemp.empty())
            CHECK_FALSE(pathExistsLong(seenTemp, ec));
    }
}

TEST_CASE("atomicCopyFile retries when another handle briefly locks the temporary file",
          "[storage][recovery-base][atomic-media]")
{
    TempDir temp;
    const auto src = temp.path / "source.wav";
    const auto dst = temp.path / "media" / "retried.wav";
    std::error_code ec;
    createDirectoriesLong(dst.parent_path(), ec);
    REQUIRE_FALSE(ec);
    writeRawFile(src, "transient-lock-payload");

    std::thread releaser;
    AtomicWriteOptions opts;
    opts.replaceMode = ReplaceMode::FailIfExists;
    opts.maxSwapRetries = 6;
    opts.initialRetryDelayMs = 15;

#if defined(_WIN32)
    opts.faultHook = [&](AtomicWriteStage stage, const std::filesystem::path &tempPath) -> std::optional<StorageError> {
        if (stage == AtomicWriteStage::Swap)
        {
            // Holding the temp file without FILE_SHARE_DELETE causes MoveFileExW to fail
            // with ERROR_SHARING_VIOLATION until this handle closes.
            HANDLE handle = ::CreateFileW(toNativeLongPath(tempPath).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                          OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (handle != INVALID_HANDLE_VALUE)
            {
                releaser = std::thread([handle] {
                    std::this_thread::sleep_for(std::chrono::milliseconds(40));
                    ::CloseHandle(handle);
                });
            }
        }
        return std::nullopt;
    };
#endif

    const auto res = atomicCopyFile(src, dst, opts);
    if (releaser.joinable())
        releaser.join();

    REQUIRE(res.ok);
    CHECK(readRawFile(dst) == "transient-lock-payload");
}

TEST_CASE("cleanupAbandonedMediaTempFiles removes only old abandoned media temp files",
          "[storage][recovery-base][atomic-media]")
{
    TempDir temp;
    const auto mediaDir = temp.path / "media";
    const auto oldTemp = mediaDir / ".deejai-media-11111111111111111111111111111111.tmp";
    const auto freshTemp = mediaDir / ".deejai-media-22222222222222222222222222222222.tmp";
    const auto unrelatedTmp = mediaDir / "user-notes.tmp";
    const auto realMedia = mediaDir / "song.wav";

    writeRawFile(oldTemp, "half-written");
    writeRawFile(freshTemp, "in-progress");
    writeRawFile(unrelatedTmp, "keep");
    writeRawFile(realMedia, "music");

    std::error_code ec;
    const auto now = std::filesystem::file_time_type::clock::now();
    std::filesystem::last_write_time(toNativeLongPath(oldTemp), now - std::chrono::hours(1), ec);
    REQUIRE_FALSE(ec);

    cleanupAbandonedMediaTempFiles(mediaDir, std::chrono::minutes(10));

    CHECK_FALSE(pathExistsLong(oldTemp, ec));
    CHECK(pathExistsLong(freshTemp, ec));
    CHECK(pathExistsLong(unrelatedTmp, ec));
    CHECK(pathExistsLong(realMedia, ec));
}

TEST_CASE("ProjectSession copies media atomically and cleans abandoned media temp files",
          "[storage][recovery-base][atomic-media]")
{
    TempDir temp;
    const auto unsavedDir = temp.path / "unsaved";
    const auto savedDir = temp.path / "saved";
    writeRawFile(unsavedDir / "media" / "song.wav", "full-song-bytes");

    std::atomic<bool> sawMediaTemp{false};
    std::atomic<bool> failMediaSwap{true};

    ProjectSession::Options opts;
    opts.minTempCleanupAge = std::chrono::minutes(10);
    opts.atomicWriteOptions.faultHook = [&](AtomicWriteStage stage,
                                            const std::filesystem::path &tempPath) -> std::optional<StorageError> {
        if (isOwnedMediaTempFileName(pathToUtf8(tempPath.filename())))
        {
            sawMediaTemp.store(true);
            if (stage == AtomicWriteStage::Swap && failMediaSwap.load())
                return StorageError{StorageErrorCode::IoError, pathToUtf8(tempPath), "Simulated power loss"};
        }
        return std::nullopt;
    };

    {
        ProjectSession session(std::move(opts));
        session.setUnsavedFolder(unsavedDir);
        REQUIRE(session.bus().execute(ImportMediaCommand{generateId(), "media/song.wav", "hash", 48000}).ok);

        // Simulated failure during media swap: target song must never appear truncated.
        const auto failed = session.saveProjectAs(savedDir);
        REQUIRE_FALSE(failed.ok);
        CHECK(sawMediaTemp.load());
        std::error_code ec;
        CHECK_FALSE(pathExistsLong(savedDir / "media" / "song.wav", ec));

        // Succeeding save uses media temp file and publishes full song.
        sawMediaTemp.store(false);
        failMediaSwap.store(false);
        REQUIRE(session.saveProjectAs(savedDir).ok);
        CHECK(sawMediaTemp.load());
        CHECK(readRawFile(savedDir / "media" / "song.wav") == "full-song-bytes");
    }

    // Abandoned media temp left in media/ is cleaned when reopening the project.
    const auto oldTemp = savedDir / "media" / ".deejai-media-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.tmp";
    const auto freshTemp = savedDir / "media" / ".deejai-media-bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb.tmp";
    writeRawFile(oldTemp, "leftover");
    writeRawFile(freshTemp, "active");
    std::error_code ec;
    const auto now = std::filesystem::file_time_type::clock::now();
    std::filesystem::last_write_time(toNativeLongPath(oldTemp), now - std::chrono::hours(1), ec);
    REQUIRE_FALSE(ec);

    ProjectSession::Options openOpts;
    openOpts.minTempCleanupAge = std::chrono::minutes(10);
    ProjectSession opener(std::move(openOpts));
    REQUIRE(opener.openProject(savedDir).ok);
    CHECK_FALSE(pathExistsLong(oldTemp, ec));
    CHECK(pathExistsLong(freshTemp, ec));
}

// ============================================================================
// 3. Validated newer autosave & declined marker (#241)
// ============================================================================

TEST_CASE("findValidNewerBackup skips corrupted, foreign-project, and content-identical backups",
          "[storage][recovery-base][autosave-validation]")
{
    TempDir temp;
    const auto dir = temp.path / "proj-autosave-filter";
    const auto projectId = generateId();
    ProjectSnapshot savedSnap;
    ProjectSnapshot changedSnap;
    ProjectSnapshot foreignSnap;

    {
        ProjectSession creator;
        REQUIRE(creator.createProject(dir, {projectId, "Original", 48000, 120.0, {4, 4}}).ok);
        savedSnap = creator.bus().snapshot();

        REQUIRE(creator.bus().execute(AddTrackCommand{generateId(), "FromBackup"}).ok);
        changedSnap = creator.bus().snapshot();
    }

    {
        auto other = CommandBus::create({generateId(), "Foreign", 48000, 120.0, {4, 4}}, 0);
        REQUIRE(static_cast<bool>(other));
        foreignSnap = other.bus->snapshot();
    }

    const auto savedFile = dir / utf8ToPath(kProjectFileName);
    std::error_code ec;
    const auto baseTime = std::filesystem::last_write_time(toNativeLongPath(savedFile), ec);
    REQUIRE_FALSE(ec);

    const auto backupsDir = dir / utf8ToPath(kBackupsDirName);
    const auto olderBackup = backupsDir / "autosave-20261220-090000-000.json";
    const auto validBackup = backupsDir / "autosave-20261220-100000-000.json";
    const auto equalBackup = backupsDir / "autosave-20261220-100100-000.json";
    const auto foreignBackup = backupsDir / "autosave-20261220-100200-000.json";
    const auto corruptBackup = backupsDir / "autosave-20261220-100300-000.json";

    writeBackupWithTime(olderBackup, serializeOrRequire(changedSnap), baseTime - std::chrono::minutes(5));
    writeBackupWithTime(validBackup, serializeOrRequire(changedSnap), baseTime + std::chrono::minutes(1));
    writeBackupWithTime(equalBackup, serializeOrRequire(savedSnap), baseTime + std::chrono::minutes(2));
    writeBackupWithTime(foreignBackup, serializeOrRequire(foreignSnap), baseTime + std::chrono::minutes(3));
    writeBackupWithTime(corruptBackup, "{corrupted json", baseTime + std::chrono::minutes(4));

    // Must ignore corruptBackup, foreignBackup, and equalBackup, falling back to validBackup.
    const auto found = findValidNewerBackup(dir, savedSnap);
    REQUIRE(found.has_value());
    CHECK(found->info.fileName == "autosave-20261220-100000-000.json");
    CHECK(found->validated.snapshot() == changedSnap);

    // Once validBackup is gone, none of the remaining newer backups qualifies (olderBackup is older than projeto.json).
    removeFileLong(validBackup, ec);
    REQUIRE_FALSE(ec);
    CHECK_FALSE(findValidNewerBackup(dir, savedSnap).has_value());
}

TEST_CASE("Declined autosave marker is persisted in backups/ and suppresses only declined backups",
          "[storage][recovery-base][autosave-validation]")
{
    TempDir temp;
    const auto dir = temp.path / "proj-declined";
    const auto projectId = generateId();
    ProjectSnapshot savedSnap;
    ProjectSnapshot v1Snap;
    ProjectSnapshot v2Snap;
    ProjectSnapshot v3Snap;

    {
        ProjectSession creator;
        REQUIRE(creator.createProject(dir, {projectId, "Decline Test", 48000, 120.0, {4, 4}}).ok);
        savedSnap = creator.bus().snapshot();

        REQUIRE(creator.bus().execute(AddTrackCommand{generateId(), "V1"}).ok);
        v1Snap = creator.bus().snapshot();
        REQUIRE(creator.bus().execute(AddTrackCommand{generateId(), "V2"}).ok);
        v2Snap = creator.bus().snapshot();
        REQUIRE(creator.bus().execute(AddTrackCommand{generateId(), "V3"}).ok);
        v3Snap = creator.bus().snapshot();
    }

    const auto savedFile = dir / utf8ToPath(kProjectFileName);
    std::error_code ec;
    const auto baseTime = std::filesystem::last_write_time(toNativeLongPath(savedFile), ec);
    REQUIRE_FALSE(ec);

    const auto backupsDir = dir / utf8ToPath(kBackupsDirName);
    const std::string name1 = "autosave-20261220-100000-000.json";
    const std::string name2 = "autosave-20261220-100100-000.json";
    const std::string name3 = "autosave-20261220-100200-000.json";

    writeBackupWithTime(backupsDir / name1, serializeOrRequire(v1Snap), baseTime + std::chrono::minutes(1));
    writeBackupWithTime(backupsDir / name2, serializeOrRequire(v2Snap), baseTime + std::chrono::minutes(2));

    CHECK_FALSE(readDeclinedAutosave(backupsDir).has_value());

    // Declining only name2 suppresses name2 while preserving the earlier name1.
    REQUIRE(writeDeclinedAutosave(backupsDir, name2).ok);
    const auto afterDecliningName2 = findValidNewerBackup(dir, savedSnap);
    REQUIRE(afterDecliningName2.has_value());
    CHECK(afterDecliningName2->info.fileName == name1);
    CHECK(afterDecliningName2->validated.snapshot() == v1Snap);

    // Declining name1 merges with the existing marker so both name1 and name2 are hidden.
    REQUIRE(declineAutosaves(backupsDir, {name1, name1}).ok);
    CHECK(readDeclinedAutosaves(backupsDir) == std::vector<std::string>{name1, name2});
    CHECK_FALSE(findValidNewerBackup(dir, savedSnap).has_value());

    // A newer valid autosave created after the declined ones IS offered.
    writeBackupWithTime(backupsDir / name3, serializeOrRequire(v3Snap), baseTime + std::chrono::minutes(3));
    const auto afterNewer = findValidNewerBackup(dir, savedSnap);
    REQUIRE(afterNewer.has_value());
    CHECK(afterNewer->info.fileName == name3);
    CHECK(afterNewer->validated.snapshot() == v3Snap);

    // Clearing the marker removes it cleanly.
    clearDeclinedAutosave(backupsDir);
    CHECK_FALSE(readDeclinedAutosave(backupsDir).has_value());
}

TEST_CASE("loadProjectAsync validates newer backup and replaceProject opens the chosen version",
          "[storage][recovery-base][autosave-validation]")
{
    TempDir temp;
    const auto dir = temp.path / "proj-two-step-version";
    const auto projectId = generateId();
    const auto backupMissingMediaId = generateId();
    ProjectSnapshot backupSnap;

    {
        ProjectSession creator;
        REQUIRE(creator.createProject(dir, {projectId, "Saved Version", 48000, 120.0, {4, 4}}).ok);
        REQUIRE(creator.bus().execute(AddTrackCommand{generateId(), "SavedTrack"}).ok);
        REQUIRE(creator.saveProject().ok);

        REQUIRE(creator.bus().execute(AddTrackCommand{generateId(), "AutosaveTrack"}).ok);
        REQUIRE(
            creator.bus().execute(ImportMediaCommand{backupMissingMediaId, "media/only-in-backup.wav", "", 48000}).ok);
        backupSnap = creator.bus().snapshot();
    }

    const auto savedFile = dir / utf8ToPath(kProjectFileName);
    const std::string savedContent = readRawFile(savedFile);
    std::error_code ec;
    const auto baseTime = std::filesystem::last_write_time(toNativeLongPath(savedFile), ec);
    REQUIRE_FALSE(ec);

    const auto backupsDir = dir / utf8ToPath(kBackupsDirName);
    const auto validBackup = backupsDir / "autosave-20261220-110000-000.json";
    const auto corruptBackup = backupsDir / "autosave-20261220-110500-000.json";
    writeBackupWithTime(validBackup, serializeOrRequire(backupSnap), baseTime + std::chrono::minutes(1));
    writeBackupWithTime(corruptBackup, "{not valid json", baseTime + std::chrono::minutes(5));

    SECTION("choosing NewerBackup opens the validated backup as unsaved without touching projeto.json")
    {
        ProjectSession opener;
        auto loaded = loadProjectSync(opener, dir);
        REQUIRE(loaded.project != nullptr);

        REQUIRE(ProjectSession::newerBackupOf(*loaded.project).has_value());
        CHECK(ProjectSession::newerBackupOf(*loaded.project)->fileName == "autosave-20261220-110000-000.json");
        CHECK(ProjectSession::snapshotOf(*loaded.project, ProjectSession::OpenVersion::Saved).tracks.size() == 1);
        CHECK(ProjectSession::snapshotOf(*loaded.project, ProjectSession::OpenVersion::NewerBackup).tracks.size() == 2);

        REQUIRE(opener.replaceProject(*loaded.project, ProjectSession::OpenVersion::NewerBackup).ok);
        CHECK(opener.hasUnsavedChanges());
        CHECK(opener.bus().snapshot().tracks.size() == 2);
        CHECK(readRawFile(savedFile) == savedContent);
        REQUIRE(opener.missingMedia().size() == 1);
        CHECK(opener.missingMedia()[0].mediaId == backupMissingMediaId);
    }

    SECTION("choosing Saved opens the saved version and keeps the newer backup on disk")
    {
        ProjectSession opener;
        auto loaded = loadProjectSync(opener, dir);
        REQUIRE(loaded.project != nullptr);
        REQUIRE(ProjectSession::newerBackupOf(*loaded.project).has_value());

        REQUIRE(opener.replaceProject(*loaded.project, ProjectSession::OpenVersion::Saved).ok);
        CHECK_FALSE(opener.hasUnsavedChanges());
        CHECK(opener.bus().snapshot().tracks.size() == 1);
        CHECK(opener.missingMedia().empty());
        CHECK(pathExistsLong(validBackup, ec));
    }
}

TEST_CASE("savedLastWriteTimeOf reports the projeto.json timestamp captured during loadProjectAsync",
          "[storage][recovery-base][autosave-validation]")
{
    TempDir temp;
    const auto dir = temp.path / "proj-saved-mtime";
    {
        ProjectSession creator;
        REQUIRE(creator.createProject(dir, {generateId(), "Timestamped", 48000, 120.0, {4, 4}}).ok);
    }

    const auto savedFile = dir / utf8ToPath(kProjectFileName);
    std::error_code ec;
    const auto expectedTime = std::filesystem::last_write_time(toNativeLongPath(savedFile), ec);
    REQUIRE_FALSE(ec);

    ProjectSession opener;
    auto loaded = loadProjectSync(opener, dir);
    REQUIRE(loaded.project != nullptr);
    REQUIRE(ProjectSession::savedLastWriteTimeOf(*loaded.project).has_value());
    CHECK(*ProjectSession::savedLastWriteTimeOf(*loaded.project) == expectedTime);
}

TEST_CASE("declineAutosaves prunes removed backups so declined.txt stays bounded across many sessions",
          "[storage][recovery-base][autosave-validation]")
{
    TempDir temp;
    const auto dir = temp.path / "proj-declined-pruning";
    const auto projectId = generateId();
    ProjectSnapshot savedSnap;
    ProjectSnapshot changedSnap;

    {
        ProjectSession creator;
        REQUIRE(creator.createProject(dir, {projectId, "Prune Declined", 48000, 120.0, {4, 4}}).ok);
        savedSnap = creator.bus().snapshot();

        REQUIRE(creator.bus().execute(AddTrackCommand{generateId(), "Edited"}).ok);
        changedSnap = creator.bus().snapshot();
    }

    const auto savedFile = dir / utf8ToPath(kProjectFileName);
    std::error_code ec;
    const auto baseTime = std::filesystem::last_write_time(toNativeLongPath(savedFile), ec);
    REQUIRE_FALSE(ec);

    const auto backupsDir = dir / utf8ToPath(kBackupsDirName);
    const auto markerPath = backupsDir / utf8ToPath(kDeclinedAutosaveFileName);
    const std::string changedJson = serializeOrRequire(changedSnap);
    const auto startSys = SystemTimePoint{} + std::chrono::hours(24 * 365 * 56);

    std::string latestName;
    for (int i = 0; i < 130; ++i)
    {
        latestName = formatAutosaveFileName(startSys + std::chrono::seconds(i));
        writeBackupWithTime(backupsDir / latestName, changedJson, baseTime + std::chrono::seconds(i + 1));
        pruneAutosaves(backupsDir, kMaxAutosaveFiles, latestName);
        REQUIRE(writeDeclinedAutosave(backupsDir, latestName).ok);

        const auto markerSize = std::filesystem::file_size(toNativeLongPath(markerPath), ec);
        REQUIRE_FALSE(ec);
        REQUIRE(markerSize < 4096);
    }

    const auto declined = readDeclinedAutosaves(backupsDir);
    CHECK(declined.size() == kMaxAutosaveFiles);
    CHECK(std::binary_search(declined.begin(), declined.end(), latestName));
    CHECK_FALSE(findValidNewerBackup(dir, savedSnap).has_value());

    // Invalid filenames are still rejected before touching backups/declined.txt.
    const auto invalidRes = writeDeclinedAutosave(backupsDir, "not-an-autosave.json");
    CHECK_FALSE(invalidRes.ok);
    REQUIRE(invalidRes.error.has_value());
    CHECK(invalidRes.error->code == StorageErrorCode::InvalidPath);

    // Once all backups are gone from disk, declining prunes the marker away.
    for (const auto &backup : listAutosaveFiles(backupsDir))
    {
        removeFileLong(backup.path, ec);
        REQUIRE_FALSE(ec);
    }
    REQUIRE(declineAutosaves(backupsDir, {latestName}).ok);
    CHECK_FALSE(pathExistsLong(markerPath, ec));
    CHECK(readDeclinedAutosaves(backupsDir).empty());
}

TEST_CASE("Discarding an opened backup also declines older backups on disk",
          "[storage][recovery-base][autosave-validation]")
{
    TempDir temp;
    const auto dir = temp.path / "proj-decline-older";
    const auto projectId = generateId();
    ProjectSnapshot savedSnap;
    ProjectSnapshot v1Snap;
    ProjectSnapshot v2Snap;
    ProjectSnapshot v3Snap;

    {
        ProjectSession creator;
        REQUIRE(creator.createProject(dir, {projectId, "Older Backups", 48000, 120.0, {4, 4}}).ok);
        savedSnap = creator.bus().snapshot();

        REQUIRE(creator.bus().execute(AddTrackCommand{generateId(), "V1"}).ok);
        v1Snap = creator.bus().snapshot();
        REQUIRE(creator.bus().execute(AddTrackCommand{generateId(), "V2"}).ok);
        v2Snap = creator.bus().snapshot();
        REQUIRE(creator.bus().execute(AddTrackCommand{generateId(), "V3"}).ok);
        v3Snap = creator.bus().snapshot();
    }

    const auto savedFile = dir / utf8ToPath(kProjectFileName);
    std::error_code ec;
    const auto baseTime = std::filesystem::last_write_time(toNativeLongPath(savedFile), ec);
    REQUIRE_FALSE(ec);

    const auto backupsDir = dir / utf8ToPath(kBackupsDirName);
    const std::string c1 = "autosave-20261220-100000-000.json";
    const std::string c2 = "autosave-20261220-100100-000.json";
    const std::string c3 = "autosave-20261220-100200-000.json";

    writeBackupWithTime(backupsDir / c1, serializeOrRequire(v1Snap), baseTime + std::chrono::minutes(1));
    writeBackupWithTime(backupsDir / c2, serializeOrRequire(v2Snap), baseTime + std::chrono::minutes(2));
    writeBackupWithTime(backupsDir / c3, serializeOrRequire(v3Snap), baseTime + std::chrono::minutes(3));

    SECTION("replaceProject with NewerBackup declines C3 and older C1, C2 on discard")
    {
        {
            ProjectSession opener;
            auto loaded = loadProjectSync(opener, dir);
            REQUIRE(loaded.project != nullptr);
            REQUIRE(ProjectSession::newerBackupOf(*loaded.project).has_value());
            CHECK(ProjectSession::newerBackupOf(*loaded.project)->fileName == c3);

            REQUIRE(opener.replaceProject(*loaded.project, ProjectSession::OpenVersion::NewerBackup).ok);
            CHECK(opener.hasUnsavedChanges());
            opener.declineCopies();
            opener.waitForPendingOperations();
        }

        CHECK(readDeclinedAutosaves(backupsDir) == std::vector<std::string>{c1, c2, c3});
        CHECK_FALSE(findValidNewerBackup(dir, savedSnap).has_value());
    }

    SECTION("openBackup and openBackupAsync decline opened copy and older copies without hiding newer ones")
    {
        {
            ProjectSession opener;
            REQUIRE(opener.openProject(dir).ok);
            REQUIRE(opener.openBackup(backupsDir / c2).ok);
            CHECK(opener.hasUnsavedChanges());
            opener.declineCopies();
            opener.waitForPendingOperations();
        }

        CHECK(readDeclinedAutosaves(backupsDir) == std::vector<std::string>{c1, c2});
        const auto remaining = findValidNewerBackup(dir, savedSnap);
        REQUIRE(remaining.has_value());
        CHECK(remaining->info.fileName == c3);

        {
            ProjectSession opener;
            REQUIRE(opener.openProject(dir).ok);
            std::optional<OpenResult> asyncRes;
            opener.openBackupAsync(backupsDir / c3, [&](OpenResult r) { asyncRes = std::move(r); });
            opener.waitForPendingOperations();
            REQUIRE(asyncRes.has_value());
            REQUIRE(asyncRes->ok);
            opener.declineCopies();
            opener.waitForPendingOperations();
        }

        CHECK(readDeclinedAutosaves(backupsDir) == std::vector<std::string>{c1, c2, c3});
        CHECK_FALSE(findValidNewerBackup(dir, savedSnap).has_value());
    }
}

TEST_CASE("Autosave enqueued for a later revision during an in-flight save is still declined on discard",
          "[storage][recovery-base][autosave-validation]")
{
    TempDir temp;
    const auto dir = temp.path / "proj-save-race-autosave";
    const auto backupsDir = dir / utf8ToPath(kBackupsDirName);

    auto steadyNow = std::make_shared<std::atomic<std::int64_t>>(0);
    auto systemNow = std::make_shared<std::atomic<std::int64_t>>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::hours(24 * 365 * 56)).count());

    auto pauseNextSave = std::make_shared<std::atomic<bool>>(false);
    auto saveEntered = std::make_shared<std::promise<void>>();
    auto releaseSave = std::make_shared<std::promise<void>>();
    auto releaseFuture = releaseSave->get_future().share();

    ProjectSession::Options opts;
    opts.autosaveInterval = std::chrono::minutes(2);
    opts.clock.steadyNow = [steadyNow] { return SteadyTimePoint{std::chrono::milliseconds(steadyNow->load())}; };
    opts.clock.systemNow = [systemNow] { return SystemTimePoint{std::chrono::milliseconds(systemNow->load())}; };
    opts.beforeWriteHook = [pauseNextSave, saveEntered, releaseFuture](const std::filesystem::path &targetPath) {
        if (targetPath.filename() == utf8ToPath(kProjectFileName) && pauseNextSave->exchange(false))
        {
            saveEntered->set_value();
            releaseFuture.wait();
        }
    };

    ProjectSession session(std::move(opts));
    REQUIRE(session.createProject(dir, {generateId(), "Save Race", 48000, 120.0, {4, 4}}).ok);
    REQUIRE(session.bus().execute(AddTrackCommand{generateId(), "SavedEdit"}).ok);
    const auto savedSnap = session.bus().snapshot();

    pauseNextSave->store(true);
    std::optional<OperationResult> saveRes;
    session.saveProjectAsync([&](OperationResult r) { saveRes = std::move(r); });

    // Wait until the background save has captured rev R1 and is in flight on the worker thread.
    saveEntered->get_future().wait();

    // Edit again (rev R2 > R1) and enqueue an autosave before the save finishes.
    REQUIRE(session.bus().execute(AddTrackCommand{generateId(), "LaterUnsavedEdit"}).ok);
    steadyNow->fetch_add(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::minutes(3)).count());
    REQUIRE(session.pollAutosave());

    // Let the save finish, followed FIFO by the autosave for rev R2.
    releaseSave->set_value();
    session.waitForPendingOperations();

    REQUIRE(saveRes.has_value());
    REQUIRE(saveRes->ok);
    CHECK(session.hasUnsavedChanges());

    const auto backups = listAutosaveFiles(backupsDir);
    REQUIRE(backups.size() == 1);

    // Ensure strict mtime ordering regardless of filesystem timestamp granularity.
    std::error_code ec;
    const auto savedTime = std::filesystem::last_write_time(toNativeLongPath(dir / utf8ToPath(kProjectFileName)), ec);
    REQUIRE_FALSE(ec);
    std::filesystem::last_write_time(toNativeLongPath(backups[0].path), savedTime + std::chrono::minutes(1), ec);
    REQUIRE_FALSE(ec);

    session.declineCopies();
    session.waitForPendingOperations();

    CHECK(readDeclinedAutosaves(backupsDir) == std::vector<std::string>{backups[0].fileName});
    CHECK_FALSE(findValidNewerBackup(dir, savedSnap).has_value());
}
