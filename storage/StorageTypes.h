#pragma once

#include "ProjectModel.h"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace deejai
{
inline constexpr std::string_view kProjectFileName = "projeto.json";
inline constexpr std::string_view kMediaDirName = "media";
inline constexpr std::string_view kStemsDirName = "stems";
inline constexpr std::string_view kBackupsDirName = "backups";
// File inside `backups/` that records the filename of an autosave the user
// explicitly declined (e.g., by choosing "Don't save").
inline constexpr std::string_view kDeclinedAutosaveFileName = "declined.txt";
inline constexpr std::string_view kCacheDirName = "cache";
inline constexpr std::string_view kAnalysisCacheSubdir = "analise";
// The caches that go along when the project is saved: small, and slow to make again.
inline constexpr std::array<std::string_view, 2> kSavedCacheSubdirs{kAnalysisCacheSubdir, "espectro"};

// Generous limit for projeto.json on disk (unlike the 1 MiB wire command request
// cap): supports huge multitrack projects while preventing accidental OOM when
// pointing openProject() at large binary media files.
inline constexpr std::uint64_t kMaxProjectFileBytes = 64ULL * 1024ULL * 1024ULL;

// Largest integer representable losslessly in IEEE-754 binary64 / JSON / JS.
inline constexpr std::int64_t kMaxSafeJsonInteger = 9007199254740991LL;

inline constexpr std::size_t kMaxAutosaveFiles = 20;
inline constexpr std::chrono::seconds kDefaultAutosaveInterval = std::chrono::minutes(2);
inline constexpr std::chrono::seconds kDefaultTempCleanupMinAge = std::chrono::minutes(10);

enum class StorageErrorCode
{
    IoError,
    BusyOrLocked,
    SwapCompletedWithoutDirSync,
    FileTooLarge,
    EmptyFile,
    InvalidJson,
    InvalidUtf8,
    SchemaViolation,
    UnknownField,
    UnsupportedFormatVersion,
    InvalidFormatVersion,
    ModelValidationFailed,
    UnrepresentableValue,
    TargetNotEmpty,
    DestinationInsideSource,
    PathEscapesProject,
    NoProjectDirectory,
    InvalidPath,
    OperationPending,
    SessionChanged,
    ReentrancyNotAllowed,
    // The folder is open in another copy of the app, or in another session of this one.
    ProjectInUse,
    // The folder is the one of the project that this same session has open.
    AlreadyOpen,
    // The folder has songs that a save brought, but not projeto.json, which is written last.
    UnfinishedSave,
    // projeto.json is not the one this session last read or wrote.
    ProjectChangedOnDisk,
};

// What saving does when projeto.json was changed by someone else since this session last read or wrote it.
enum class ExternalChangePolicy
{
    Refuse,    // Keeps the file and fails with StorageErrorCode::ProjectChangedOnDisk.
    Overwrite, // Only after asking the user: the other version is lost.
};

struct StorageError
{
    StorageErrorCode code = StorageErrorCode::IoError;
    std::string path;
    std::string message;
};

struct MissingMedia
{
    Id mediaId;
    std::string storedPath;
    std::filesystem::path resolvedPath;

    bool operator==(const MissingMedia &) const = default;
};

struct BackupInfo
{
    std::filesystem::path path;
    std::string fileName;
    std::filesystem::file_time_type lastWriteTime{};

    bool operator==(const BackupInfo &) const = default;
};

struct SessionChangeEvent
{
    Id projectId;
    std::uint64_t revision = 0;
    std::vector<Id> affectedIds;
    bool projectReplaced = false;
};

using SessionChangeCallback = std::function<void(const SessionChangeEvent &)>;

struct AutosaveEvent
{
    bool ok = false;
    std::filesystem::path backupPath;
    std::optional<StorageError> error;
    std::uint64_t revision = 0;
};

using AutosaveCallback = std::function<void(const AutosaveEvent &)>;

using SteadyTimePoint = std::chrono::steady_clock::time_point;
using SystemTimePoint = std::chrono::system_clock::time_point;

struct SessionClock
{
    std::function<SteadyTimePoint()> steadyNow;
    std::function<SystemTimePoint()> systemNow;

    static SessionClock system()
    {
        return {[] { return std::chrono::steady_clock::now(); }, [] { return std::chrono::system_clock::now(); }};
    }
};

using MessageDispatcher = std::function<void(std::function<void()>)>;

struct OperationResult
{
    bool ok = false;
    std::optional<StorageError> error;

    static OperationResult success()
    {
        return {true, std::nullopt};
    }

    static OperationResult failure(StorageError err)
    {
        return {false, std::move(err)};
    }

    explicit operator bool() const noexcept
    {
        return ok;
    }
};

struct OpenResult
{
    bool ok = false;
    std::optional<StorageError> error;
    std::vector<MissingMedia> missingMedia;
    std::optional<BackupInfo> newerBackup;

    explicit operator bool() const noexcept
    {
        return ok;
    }
};
} // namespace deejai
