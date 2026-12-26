#include "Autosave.h"

#include "AtomicFile.h"
#include "FolderLock.h"
#include "PathUtils.h"
#include "ProjectCodec.h"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <set>
#include <system_error>

namespace deejai::storage
{
namespace
{
bool isDigit(char c)
{
    return c >= '0' && c <= '9';
}

bool parseDigits(std::string_view text, std::size_t pos, std::size_t len, int &out)
{
    if (pos + len > text.size())
        return false;
    int value = 0;
    for (std::size_t i = 0; i < len; ++i)
    {
        const char c = text[pos + i];
        if (!isDigit(c))
            return false;
        value = value * 10 + (c - '0');
    }
    out = value;
    return true;
}

bool toUtcTm(std::time_t secs, std::tm &out)
{
#if defined(_WIN32)
    return ::gmtime_s(&out, &secs) == 0;
#else
    return ::gmtime_r(&secs, &out) != nullptr;
#endif
}
} // namespace

std::string formatAutosaveFileName(SystemTimePoint timePoint)
{
    const auto totalMs = std::chrono::duration_cast<std::chrono::milliseconds>(timePoint.time_since_epoch()).count();
    auto secs = static_cast<std::int64_t>(totalMs / 1000);
    int ms = static_cast<int>(totalMs % 1000);
    if (ms < 0)
    {
        ms += 1000;
        --secs;
    }

    std::tm utc{};
    if (!toUtcTm(static_cast<std::time_t>(secs), utc))
    {
        utc.tm_year = 70;
        utc.tm_mon = 0;
        utc.tm_mday = 1;
        utc.tm_hour = 0;
        utc.tm_min = 0;
        utc.tm_sec = 0;
        ms = 0;
    }

    char buf[64];
    const int n = std::snprintf(buf, sizeof(buf), "autosave-%04d%02d%02d-%02d%02d%02d-%03d.json", utc.tm_year + 1900,
                                utc.tm_mon + 1, utc.tm_mday, utc.tm_hour, utc.tm_min, utc.tm_sec, ms);
    return std::string(buf, n > 0 ? static_cast<std::size_t>(n) : 0U);
}

bool isAutosaveFileName(std::string_view fileName)
{
    // Exact format: "autosave-YYYYMMDD-HHMMSS-mmm.json" (33 chars).
    constexpr std::size_t kExpectedLength = 33;
    if (fileName.size() != kExpectedLength)
        return false;
    if (!fileName.starts_with("autosave-") || !fileName.ends_with(".json"))
        return false;
    if (fileName[17] != '-' || fileName[24] != '-')
        return false;

    int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0, millis = 0;
    if (!parseDigits(fileName, 9, 4, year) || !parseDigits(fileName, 13, 2, month) ||
        !parseDigits(fileName, 15, 2, day) || !parseDigits(fileName, 18, 2, hour) ||
        !parseDigits(fileName, 20, 2, minute) || !parseDigits(fileName, 22, 2, second) ||
        !parseDigits(fileName, 25, 3, millis))
        return false;

    return year >= 1970 && month >= 1 && month <= 12 && day >= 1 && day <= 31 && hour >= 0 && hour <= 23 &&
           minute >= 0 && minute <= 59 && second >= 0 && second <= 59 && millis >= 0 && millis <= 999;
}

std::vector<BackupInfo> listAutosaveFiles(const std::filesystem::path &backupsDir)
{
    std::vector<BackupInfo> backups;
    std::error_code ec;
    // Refuse to follow backups/ if it is a symlink or directory junction.
    if (classifyEntryNoFollow(backupsDir, ec) != EntryKind::Directory || ec)
        return backups;

    const auto longDir = toNativeLongPath(backupsDir);
    std::filesystem::directory_iterator it(longDir, ec);
    const std::filesystem::directory_iterator end;
    for (; !ec && it != end; it.increment(ec))
    {
        const auto entryPath = it->path();
        std::error_code kindEc;
        if (classifyEntryNoFollow(entryPath, kindEc) != EntryKind::RegularFile || kindEc)
            continue;

        const auto maybeName = tryPathToUtf8(entryPath.filename());
        if (!maybeName.has_value() || !isAutosaveFileName(*maybeName))
            continue;

        std::error_code timeEc;
        const auto mtime = std::filesystem::last_write_time(entryPath, timeEc);
        backups.push_back(BackupInfo{backupsDir / utf8ToPath(*maybeName), *maybeName,
                                     timeEc ? std::filesystem::file_time_type{} : mtime});
    }

    std::sort(backups.begin(), backups.end(),
              [](const BackupInfo &a, const BackupInfo &b) { return a.fileName < b.fileName; });
    return backups;
}

void pruneAutosaves(const std::filesystem::path &backupsDir, std::size_t maxKeep, std::string_view protectedFileName)
{
    std::error_code ec;
    if (classifyEntryNoFollow(backupsDir, ec) != EntryKind::Directory || ec)
        return;

    auto backups = listAutosaveFiles(backupsDir);
    if (backups.size() <= maxKeep)
        return;

    std::size_t remaining = backups.size();
    for (const auto &backup : backups)
    {
        if (remaining <= maxKeep)
            break;
        if (!protectedFileName.empty() && backup.fileName == protectedFileName)
            continue;
        std::error_code rmEc;
        if (removeFileLong(backup.path, rmEc) && !rmEc)
            --remaining;
    }
}

std::optional<BackupInfo> findNewerBackup(const std::filesystem::path &projectDir)
{
    const auto projectFile = projectDir / utf8ToPath(kProjectFileName);
    std::error_code ec;
    const auto projectTime = lastWriteTimeLong(projectFile, ec);
    if (!projectTime.has_value())
        return std::nullopt;

    const auto backupsDir = projectDir / utf8ToPath(kBackupsDirName);
    if (classifyEntryNoFollow(backupsDir, ec) != EntryKind::Directory || ec)
        return std::nullopt;

    const auto backups = listAutosaveFiles(backupsDir);
    std::optional<BackupInfo> newest;
    for (const auto &backup : backups)
    {
        if (backup.lastWriteTime <= *projectTime)
            continue;
        if (!newest.has_value() || backup.lastWriteTime > newest->lastWriteTime ||
            (backup.lastWriteTime == newest->lastWriteTime && backup.fileName > newest->fileName))
        {
            newest = backup;
        }
    }
    return newest;
}

OperationResult declineAutosaves(const std::filesystem::path &backupsDir,
                                 const std::vector<std::string> &autosaveFileNames)
{
    if (autosaveFileNames.empty())
        return OperationResult::success();

    for (const auto &name : autosaveFileNames)
    {
        if (!isAutosaveFileName(name))
        {
            return OperationResult::failure({StorageErrorCode::InvalidPath, name, "Invalid autosave filename"});
        }
    }

    std::error_code ec;
    const auto kind = classifyEntryNoFollow(backupsDir, ec);
    if (kind == EntryKind::DirectorySymlinkOrJunction || kind == EntryKind::FileSymlink)
    {
        return OperationResult::failure(
            {StorageErrorCode::PathEscapesProject, pathToUtf8(backupsDir), "backups/ cannot be a symlink or junction"});
    }
    if (kind == EntryKind::Error)
    {
        return OperationResult::failure(
            {StorageErrorCode::IoError, pathToUtf8(backupsDir), "Failed to access backups/: " + ec.message()});
    }
    if (kind == EntryKind::NotFound)
        return OperationResult::success();
    if (kind != EntryKind::Directory)
    {
        return OperationResult::failure(
            {StorageErrorCode::IoError, pathToUtf8(backupsDir), "backups path exists and is not a directory"});
    }

    const auto markerPath = backupsDir / utf8ToPath(kDeclinedAutosaveFileName);
    const auto markerKind = classifyEntryNoFollow(markerPath, ec);
    if (markerKind == EntryKind::FileSymlink || markerKind == EntryKind::DirectorySymlinkOrJunction)
    {
        return OperationResult::failure({StorageErrorCode::PathEscapesProject, pathToUtf8(markerPath),
                                         "Declined autosave marker cannot be a symlink or junction"});
    }

    auto merged = readDeclinedAutosaves(backupsDir);
    merged.insert(merged.end(), autosaveFileNames.begin(), autosaveFileNames.end());
    std::sort(merged.begin(), merged.end());
    merged.erase(std::unique(merged.begin(), merged.end()), merged.end());
    std::erase_if(merged, [&](const std::string &name) {
        std::error_code entryEc;
        return classifyEntryNoFollow(backupsDir / utf8ToPath(name), entryEc) != EntryKind::RegularFile || entryEc;
    });

    if (merged.empty())
    {
        clearDeclinedAutosave(backupsDir);
        return OperationResult::success();
    }

    std::string content;
    for (const auto &name : merged)
    {
        content.append(name);
        content.push_back('\n');
    }

    AtomicWriteOptions opts;
    opts.replaceMode = ReplaceMode::ReplaceExisting;
    return atomicWriteFile(markerPath, content, opts);
}

OperationResult writeDeclinedAutosave(const std::filesystem::path &backupsDir, std::string_view autosaveFileName)
{
    return declineAutosaves(backupsDir, {std::string(autosaveFileName)});
}

std::vector<std::string> readDeclinedAutosaves(const std::filesystem::path &backupsDir)
{
    std::error_code ec;
    if (classifyEntryNoFollow(backupsDir, ec) != EntryKind::Directory || ec)
        return {};

    const auto markerPath = backupsDir / utf8ToPath(kDeclinedAutosaveFileName);
    if (classifyEntryNoFollow(markerPath, ec) != EntryKind::RegularFile || ec)
        return {};

    constexpr std::uint64_t kMaxMarkerBytes = 4096;
    const auto readRes = readFileBounded(markerPath, kMaxMarkerBytes);
    if (!readRes)
        return {};

    std::vector<std::string> names;
    std::size_t pos = 0;
    while (pos < readRes.content.size())
    {
        const std::size_t nl = readRes.content.find('\n', pos);
        const std::size_t end = (nl == std::string::npos) ? readRes.content.size() : nl;
        std::string_view line(readRes.content.data() + pos, end - pos);
        while (!line.empty() && (line.front() == '\r' || line.front() == ' ' || line.front() == '\t'))
            line.remove_prefix(1);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
            line.remove_suffix(1);
        if (isAutosaveFileName(line))
            names.emplace_back(line);
        if (nl == std::string::npos)
            break;
        pos = nl + 1;
    }

    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    return names;
}

std::optional<std::string> readDeclinedAutosave(const std::filesystem::path &backupsDir)
{
    auto names = readDeclinedAutosaves(backupsDir);
    if (names.empty())
        return std::nullopt;
    return names.back();
}

void clearDeclinedAutosave(const std::filesystem::path &backupsDir)
{
    std::error_code ec;
    if (classifyEntryNoFollow(backupsDir, ec) != EntryKind::Directory || ec)
        return;

    const auto markerPath = backupsDir / utf8ToPath(kDeclinedAutosaveFileName);
    if (classifyEntryNoFollow(markerPath, ec) != EntryKind::RegularFile || ec)
        return;

    removeFileLong(markerPath, ec);
}

std::optional<ValidatedBackup> findValidNewerBackup(const std::filesystem::path &projectDir,
                                                    const ProjectSnapshot &savedSnapshot)
{
    const auto projectFile = projectDir / utf8ToPath(kProjectFileName);
    std::error_code ec;
    const auto projectTime = lastWriteTimeLong(projectFile, ec);
    if (!projectTime.has_value())
        return std::nullopt;

    const auto backupsDir = projectDir / utf8ToPath(kBackupsDirName);
    if (classifyEntryNoFollow(backupsDir, ec) != EntryKind::Directory || ec)
        return std::nullopt;

    const auto declined = readDeclinedAutosaves(backupsDir);
    auto candidates = listAutosaveFiles(backupsDir);
    std::erase_if(candidates, [&](const BackupInfo &backup) {
        if (backup.lastWriteTime <= *projectTime)
            return true;
        if (std::binary_search(declined.begin(), declined.end(), backup.fileName))
            return true;
        return false;
    });

    // Evaluate newest first: highest lastWriteTime, breaking ties by filename.
    std::sort(candidates.begin(), candidates.end(), [](const BackupInfo &a, const BackupInfo &b) {
        if (a.lastWriteTime != b.lastWriteTime)
            return a.lastWriteTime > b.lastWriteTime;
        return a.fileName > b.fileName;
    });

    for (const auto &candidate : candidates)
    {
        const auto readRes = readFileBounded(candidate.path, kMaxProjectFileBytes);
        if (!readRes)
            continue;

        auto decoded = deserializeProject(readRes.content);
        if (!decoded)
            continue;

        if (decoded.snapshot.id != savedSnapshot.id)
            continue;

        if (decoded.snapshot == savedSnapshot)
            continue;

        auto validated = CommandBus::validateSnapshotForLoad(std::move(decoded.snapshot));
        if (!validated || !validated.validated.has_value())
            continue;

        return ValidatedBackup{candidate, std::move(*validated.validated)};
    }
    return std::nullopt;
}

std::size_t countMixSongs(const ProjectSnapshot &snapshot)
{
    if (!snapshot.queue.empty())
        return snapshot.queue.size();
    std::set<Id> usedMedia;
    for (const auto &track : snapshot.tracks)
    {
        for (const auto &clip : track.clips)
            usedMedia.insert(clip.mediaId);
    }
    return usedMedia.size();
}

std::optional<ValidatedBackup> findLatestValidUnsavedBackup(const std::filesystem::path &sessionDir,
                                                            bool *latestValidWasEmpty)
{
    if (latestValidWasEmpty != nullptr)
        *latestValidWasEmpty = false;

    std::error_code ec;
    if (classifyEntryNoFollow(sessionDir, ec) != EntryKind::Directory || ec)
        return std::nullopt;

    if (classifyEntryNoFollow(sessionDir / utf8ToPath(kProjectFileName), ec) != EntryKind::NotFound || ec)
        return std::nullopt;

    const auto backupsDir = sessionDir / utf8ToPath(kBackupsDirName);
    if (classifyEntryNoFollow(backupsDir, ec) != EntryKind::Directory || ec)
        return std::nullopt;

    // listAutosaveFiles() sorts ascending by UTC filename timestamp; iterate newest-first without relying on mtime.
    const auto candidates = listAutosaveFiles(backupsDir);
    for (auto it = candidates.rbegin(); it != candidates.rend(); ++it)
    {
        const auto readRes = readFileBounded(it->path, kMaxProjectFileBytes);
        if (!readRes)
            continue;

        auto decoded = deserializeProject(readRes.content);
        if (!decoded)
            continue;

        auto validated = CommandBus::validateSnapshotForLoad(std::move(decoded.snapshot));
        if (!validated || !validated.validated.has_value())
            continue;

        if (countMixSongs(validated.validated->snapshot()) == 0)
        {
            if (latestValidWasEmpty != nullptr)
                *latestValidWasEmpty = true;
            return std::nullopt;
        }
        return ValidatedBackup{*it, std::move(*validated.validated)};
    }
    return std::nullopt;
}

bool isCleanableUnsavedBackups(const std::filesystem::path &backupsDir)
{
    std::error_code ec;
    if (classifyEntryNoFollow(backupsDir, ec) != EntryKind::Directory || ec)
        return false;

    std::vector<BackupInfo> autosaves;
    std::filesystem::directory_iterator it(toNativeLongPath(backupsDir), ec);
    const std::filesystem::directory_iterator end;
    for (; !ec && it != end; it.increment(ec))
    {
        const auto entryPath = it->path();
        std::error_code kindEc;
        if (classifyEntryNoFollow(entryPath, kindEc) != EntryKind::RegularFile || kindEc)
            return false;

        const auto name = tryPathToUtf8(entryPath.filename());
        if (!name)
            return false;

        if (isAutosaveFileName(*name))
        {
            autosaves.push_back(BackupInfo{backupsDir / utf8ToPath(*name), *name, {}});
            continue;
        }
        if (*name == kDeclinedAutosaveFileName || isOwnedAutosaveTempFileName(*name))
            continue;
        // Unknown user file inside backups/: keep the whole folder.
        return false;
    }
    if (ec)
        return false;

    if (autosaves.empty())
        return true;

    std::sort(autosaves.begin(), autosaves.end(),
              [](const BackupInfo &a, const BackupInfo &b) { return a.fileName < b.fileName; });

    // Only clean if we can positively confirm the newest valid autosave has 0 songs.
    // If all autosaves are unreadable/corrupted, err on the side of keeping the folder.
    for (auto rit = autosaves.rbegin(); rit != autosaves.rend(); ++rit)
    {
        const auto readRes = readFileBounded(rit->path, kMaxProjectFileBytes);
        if (!readRes)
            continue;
        auto decoded = deserializeProject(readRes.content);
        if (!decoded)
            continue;
        auto validated = CommandBus::validateSnapshotForLoad(std::move(decoded.snapshot));
        if (!validated || !validated.validated.has_value())
            continue;
        return countMixSongs(validated.validated->snapshot()) == 0;
    }
    return false;
}

void clearUnsavedBackupsDir(const std::filesystem::path &sessionDir)
{
    const auto backupsDir = sessionDir / utf8ToPath(kBackupsDirName);
    std::error_code ec;
    if (classifyEntryNoFollow(backupsDir, ec) != EntryKind::Directory || ec)
        return;

    std::vector<std::filesystem::path> toRemove;
    std::filesystem::directory_iterator it(toNativeLongPath(backupsDir), ec);
    const std::filesystem::directory_iterator end;
    for (; !ec && it != end; it.increment(ec))
    {
        const auto entryPath = it->path();
        std::error_code kindEc;
        if (classifyEntryNoFollow(entryPath, kindEc) != EntryKind::RegularFile || kindEc)
            continue;
        const auto name = tryPathToUtf8(entryPath.filename());
        if (!name)
            continue;
        if (isAutosaveFileName(*name) || *name == kDeclinedAutosaveFileName || isOwnedAutosaveTempFileName(*name))
            toRemove.push_back(backupsDir / utf8ToPath(*name));
    }
    for (const auto &file : toRemove)
    {
        std::error_code rmEc;
        removeFileLong(file, rmEc);
    }
    // Remove backups/ itself only if it is now completely empty so removeOldSessions() can clean the session folder.
    std::error_code dirEc;
    std::filesystem::remove(toNativeLongPath(backupsDir), dirEc);
}

std::vector<RecoverableMix> findRecoverableMixes(const std::filesystem::path &sessionsRoot)
{
    std::vector<RecoverableMix> found;
    std::error_code ec;
    if (classifyEntryNoFollow(sessionsRoot, ec) != EntryKind::Directory || ec)
        return found;

    std::filesystem::directory_iterator it(toNativeLongPath(sessionsRoot), ec);
    const std::filesystem::directory_iterator end;
    for (; !ec && it != end; it.increment(ec))
    {
        const auto entryPath = it->path();
        const auto name = tryPathToUtf8(entryPath.filename());
        if (!name || !isValidUuid(*name))
            continue;

        std::error_code kindEc;
        const auto dir = sessionsRoot / utf8ToPath(*name);
        if (classifyEntryNoFollow(dir, kindEc) != EntryKind::Directory || kindEc)
            continue;

        // Skip folders currently held by another window (or on filesystems that cannot lock).
        const auto attempt = FolderLock::acquire(dir, nullptr);
        if (!attempt.lock || attempt.inUse)
            continue;

        if (auto validated = findLatestValidUnsavedBackup(dir))
        {
            const auto &snap = validated->validated.snapshot();
            found.push_back(RecoverableMix{dir, snap.id, std::move(validated->info), countMixSongs(snap)});
        }
    }

    // Newest first by UTC autosave filename timestamp, with directory path as deterministic tie-breaker.
    std::sort(found.begin(), found.end(), [](const RecoverableMix &a, const RecoverableMix &b) {
        if (a.newestBackup.fileName != b.newestBackup.fileName)
            return a.newestBackup.fileName > b.newestBackup.fileName;
        return pathToUtf8(a.directory) > pathToUtf8(b.directory);
    });
    return found;
}

OperationResult deleteRecoverableMix(const std::filesystem::path &sessionDir)
{
    const auto name = tryPathToUtf8(sessionDir.filename());
    std::error_code ec;
    if (!name || !isValidUuid(*name) || classifyEntryNoFollow(sessionDir, ec) != EntryKind::Directory || ec)
    {
        return OperationResult::failure(
            {StorageErrorCode::InvalidPath, pathToUtf8(sessionDir), "Not a valid unsaved session folder"});
    }

    const auto attempt = FolderLock::acquire(sessionDir, nullptr);
    if (attempt.inUse)
    {
        return OperationResult::failure(
            {StorageErrorCode::ProjectInUse, pathToUtf8(sessionDir), "Session folder is currently in use"});
    }
    if (!attempt.lock)
    {
        return OperationResult::failure(
            {StorageErrorCode::BusyOrLocked, pathToUtf8(sessionDir), "Could not lock session folder before deleting"});
    }

    // Refuse if anything unexpected (such as projeto.json or user files) is inside the folder.
    std::filesystem::directory_iterator it(toNativeLongPath(sessionDir), ec);
    const std::filesystem::directory_iterator end;
    for (; !ec && it != end; it.increment(ec))
    {
        const auto entryName = tryPathToUtf8(it->path().filename());
        if (!entryName)
        {
            return OperationResult::failure(
                {StorageErrorCode::InvalidPath, pathToUtf8(sessionDir), "Unexpected entry in unsaved session folder"});
        }
        if (*entryName == kMediaDirName || *entryName == kStemsDirName || *entryName == kCacheDirName)
            continue;
        if (*entryName == kBackupsDirName)
        {
            const auto backupsDir = sessionDir / utf8ToPath(kBackupsDirName);
            std::error_code bEc;
            if (classifyEntryNoFollow(backupsDir, bEc) != EntryKind::Directory || bEc)
            {
                return OperationResult::failure({StorageErrorCode::PathEscapesProject, pathToUtf8(backupsDir),
                                                 "backups/ is not a regular directory"});
            }
            std::filesystem::directory_iterator bit(toNativeLongPath(backupsDir), bEc);
            for (; !bEc && bit != end; bit.increment(bEc))
            {
                std::error_code kEc;
                if (classifyEntryNoFollow(bit->path(), kEc) != EntryKind::RegularFile || kEc)
                {
                    return OperationResult::failure({StorageErrorCode::InvalidPath, pathToUtf8(backupsDir),
                                                     "Unexpected non-file entry inside backups/"});
                }
                const auto bName = tryPathToUtf8(bit->path().filename());
                if (!bName || (!isAutosaveFileName(*bName) && *bName != kDeclinedAutosaveFileName &&
                               !isOwnedAutosaveTempFileName(*bName)))
                {
                    return OperationResult::failure(
                        {StorageErrorCode::InvalidPath, pathToUtf8(backupsDir), "Unexpected file inside backups/"});
                }
            }
            if (bEc)
            {
                return OperationResult::failure({StorageErrorCode::IoError, pathToUtf8(backupsDir),
                                                 "Failed to inspect backups/: " + bEc.message()});
            }
            continue;
        }
        return OperationResult::failure(
            {StorageErrorCode::InvalidPath, pathToUtf8(sessionDir), "Unexpected entry in unsaved session folder"});
    }
    if (ec)
    {
        return OperationResult::failure(
            {StorageErrorCode::IoError, pathToUtf8(sessionDir), "Failed to inspect session folder: " + ec.message()});
    }

    // Delete backups first so a crash mid-deletion never leaves a mix without its songs in the recovery list.
    clearUnsavedBackupsDir(sessionDir);

    if (!removeAllLong(sessionDir, ec) && ec)
    {
        return OperationResult::failure(
            {StorageErrorCode::IoError, pathToUtf8(sessionDir), "Failed to delete session folder: " + ec.message()});
    }
    return OperationResult::success();
}
} // namespace deejai::storage
