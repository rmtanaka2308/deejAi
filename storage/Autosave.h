#pragma once

#include "CommandBus.h"
#include "StorageTypes.h"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace deejai::storage
{
struct ValidatedBackup
{
    BackupInfo info;
    CommandBus::ValidatedSnapshot validated;
};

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

// Merges `autosaveFileNames` into the declined autosave set in `backupsDir` so
// opening the project skips those exact autosaves without hiding other ones.
// Prunes the merged set to valid filenames that still exist as regular files
// (not symlinks) in `backupsDir`, deduplicated and sorted (removing the marker
// if none remain). Fails if `backupsDir` or the marker is a symlink/junction or
// if any name is not a valid autosave filename.
OperationResult declineAutosaves(const std::filesystem::path &backupsDir,
                                 const std::vector<std::string> &autosaveFileNames);

// Records `autosaveFileName` as declined in `backupsDir` by merging it into the
// existing set. Fails if `backupsDir` is a symlink/junction or if
// `autosaveFileName` is not a valid autosave filename.
OperationResult writeDeclinedAutosave(const std::filesystem::path &backupsDir, std::string_view autosaveFileName);

// Reads all valid declined autosave filenames from `backupsDir`, deduplicated
// and sorted ascending. Returns empty if absent, unreadable, or if `backupsDir`
// is a symlink or junction.
std::vector<std::string> readDeclinedAutosaves(const std::filesystem::path &backupsDir);

// Reads the newest declined autosave filename from `backupsDir`, or
// std::nullopt if absent, invalid, unreadable, or if `backupsDir` is a symlink
// or junction.
std::optional<std::string> readDeclinedAutosave(const std::filesystem::path &backupsDir);

// Removes the declined autosave marker from `backupsDir`, if present.
// Refuses to follow `backupsDir` if it is a symlink or junction.
void clearDeclinedAutosave(const std::filesystem::path &backupsDir);

// Inspects `projectDir / "backups"` for autosave files strictly newer than
// `projectDir / "projeto.json"`. Evaluates candidates from newest to oldest,
// skipping declined, corrupted, schema/model-invalid, foreign-project, and
// content-identical backups. Returns the newest valid candidate or std::nullopt.
// Refuses to follow `backups/` if it is a symlink or junction.
std::optional<ValidatedBackup> findValidNewerBackup(const std::filesystem::path &projectDir,
                                                    const ProjectSnapshot &savedSnapshot);

struct RecoverableMix
{
    std::filesystem::path directory;
    Id projectId;
    BackupInfo newestBackup;
    std::size_t songCount = 0;
};

// Scans `sessionsRoot` for unsaved session folders with a valid autosave containing at least one song,
// skipping folders that are locked (in use), saved (projeto.json), empty, or symlinks/junctions.
// Ordered newest-first without relying solely on file modification times.
std::vector<RecoverableMix> findRecoverableMixes(const std::filesystem::path &sessionsRoot);

// Finds the newest valid non-empty autosave in an unsaved `sessionDir` (no projeto.json),
// ordered by autosave filename timestamp (never relying solely on mtime) and skipping corrupted copies.
// If the newest valid copy has 0 songs, returns std::nullopt and sets `*latestValidWasEmpty = true`.
std::optional<ValidatedBackup> findLatestValidUnsavedBackup(const std::filesystem::path &sessionDir,
                                                            bool *latestValidWasEmpty = nullptr);

// Counts active songs in `snapshot` (queue entries, or unique media referenced by clips if the queue is empty).
std::size_t countMixSongs(const ProjectSnapshot &snapshot);

// Returns true iff `backupsDir` is a regular directory containing only deejAi autosave/marker/temp files
// and holds no recoverable mix (empty directory or newest valid autosave has 0 songs).
bool isCleanableUnsavedBackups(const std::filesystem::path &backupsDir);

// Removes deejAi autosave/marker/temp files inside `sessionDir / "backups"` and removes `backups/` if now empty.
// Never follows symlinks/junctions and never deletes unrelated user files.
void clearUnsavedBackupsDir(const std::filesystem::path &sessionDir);

// Deletes an unlocked unsaved session folder after verifying it has no projeto.json and is not a link.
OperationResult deleteRecoverableMix(const std::filesystem::path &sessionDir);
} // namespace deejai::storage
