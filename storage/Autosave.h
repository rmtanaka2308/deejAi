#pragma once

#include "StorageTypes.h"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace deejai::storage
{
// Formats a UTC autosave filename matching `isAutosaveFileName`:
//   autosave-YYYYMMDD-HHMMSS-mmm.json
std::string formatAutosaveFileName(SystemTimePoint timePoint);

// Returns true iff `fileName` strictly matches `autosave-YYYYMMDD-HHMMSS-mmm.json`
// with valid calendar/time digits.
bool isAutosaveFileName(std::string_view fileName);

// Lists all regular files in `backupsDir` matching `isAutosaveFileName`,
// sorted ascending by filename (oldest first). Returns empty if `backupsDir`
// is a symlink or directory junction (never follows links).
std::vector<BackupInfo> listAutosaveFiles(const std::filesystem::path &backupsDir);

// Deletes only the oldest files matching `isAutosaveFileName` when `backupsDir`
// holds more than `maxKeep` autosave files. Never deletes `protectedFileName`
// (the backup just written) even when future-dated backups exist, and never
// follows symlinks/junctions or deletes non-matching files.
void pruneAutosaves(const std::filesystem::path &backupsDir, std::size_t maxKeep = kMaxAutosaveFiles,
                    std::string_view protectedFileName = {});

// Returns the newest autosave file in `projectDir / "backups"` whose last write
// time is strictly newer than `projectDir / "projeto.json"`, or std::nullopt.
// Refuses to follow `backups/` if it is a symlink or junction.
std::optional<BackupInfo> findNewerBackup(const std::filesystem::path &projectDir);
} // namespace deejai::storage
