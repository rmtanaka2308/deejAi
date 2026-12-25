#include "Autosave.h"

#include "PathUtils.h"

#include <algorithm>
#include <cstdio>
#include <ctime>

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

OperationResult writeDeclinedAutosave(const std::filesystem::path &backupsDir, std::string_view /*autosaveFileName*/)
{
    return OperationResult::failure(
        {StorageErrorCode::IoError, pathToUtf8(backupsDir), "writeDeclinedAutosave is not implemented yet"});
}

std::optional<std::string> readDeclinedAutosave(const std::filesystem::path & /*backupsDir*/)
{
    return std::nullopt;
}

void clearDeclinedAutosave(const std::filesystem::path & /*backupsDir*/)
{
}

std::optional<ValidatedBackup> findValidNewerBackup(const std::filesystem::path & /*projectDir*/,
                                                    const ProjectSnapshot & /*savedSnapshot*/)
{
    return std::nullopt;
}
} // namespace deejai::storage
