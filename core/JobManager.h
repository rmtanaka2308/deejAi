#pragma once

#include "CommandBus.h"
#include "SampleRange.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace deejai
{
// Proves the whole path (contract, worker thread, events, page reload) without touching files.
struct SelfTestJob
{
    int steps = 1;
    int stepMs = 0;
    bool fail = false;
};

struct SelfTestResult
{
    int steps = 0;
    bool operator==(const SelfTestResult &) const = default;
};

// Every job kind the contract can start, with its typed result. Keep both in step with JobKind.
struct ImportJob
{
    std::string path;
};

struct ImportResult
{
    Id mediaId;
    std::string warning;
    // The volume for the track of this song, so that it is heard as loud as the others. The page does not get it.
    double gainDb = 0;
    // Where its sound starts, after the silence that the file may have. The page does not get it either.
    std::int64_t firstSoundSample = 0;
    bool operator==(const ImportResult &) const = default;
};

struct AnalyzeJob
{
    Id mediaId;
};

struct AnalyzeJobResult
{
    Id mediaId;
    bool operator==(const AnalyzeJobResult &) const = default;
};

// Prepares a song of the project to play at the speed of one of its clips.
struct StretchJob
{
    Id mediaId;
    double speed = 1;
};

struct StretchJobResult
{
    Id mediaId;
    double speed = 1;
    bool operator==(const StretchJobResult &) const = default;
};

// Splits a song of the project in voice, drums, bass and the rest. Takes minutes for a whole song.
struct StemJob
{
    Id mediaId;
    // All that whoever asks needs of the song, which takes less time. It may pass the ends of the song. Without it, the
    // whole song.
    std::optional<SampleRange> part = std::nullopt;

    auto operator<=>(const StemJob &) const = default;
};

struct StemJobResult
{
    Id mediaId;
    bool operator==(const StemJobResult &) const = default;
};

// Brings the model that separates songs to this computer. It has nothing to do with the project.
struct DownloadStemModelJob
{
    // The person has just accepted the terms of the model. Not needed if they accepted before.
    bool accepted = false;
};

struct DownloadStemModelResult
{
    bool operator==(const DownloadStemModelResult &) const = default;
};

// The app starts these by itself, and nobody can ask for one.
struct MeasureJobResult
{
    Id mediaId;
    bool operator==(const MeasureJobResult &) const = default;
};

using JobRequest = std::variant<SelfTestJob, ImportJob, AnalyzeJob, StretchJob, StemJob, DownloadStemModelJob>;
using JobResult = std::variant<SelfTestResult, ImportResult, AnalyzeJobResult, StretchJobResult, MeasureJobResult,
                               StemJobResult, DownloadStemModelResult>;

enum class JobKind
{
    SelfTest,
    ImportMedia,
    AnalyzeMedia,
    StretchMedia,
    MeasureMedia,
    SeparateStems,
    DownloadStemModel,
};

enum class JobState
{
    Queued,
    Running,
    Done,
    Failed,
    Cancelled,
};

struct JobError
{
    ErrorCode code = ErrorCode::InternalError;
    std::string path;
    std::string message;
    bool operator==(const JobError &) const = default;
};

// What a job works on, for whoever sees it before it ends or when it fails.
struct JobSubject
{
    Id mediaId;
    std::optional<double> speed;
    bool operator==(const JobSubject &) const = default;
};

struct JobStatus
{
    Id id;
    // Increases on every change of any job, so a late event can be told from a newer reading.
    std::uint64_t revision = 0;
    JobKind kind = JobKind::SelfTest;
    std::optional<JobSubject> subject{};
    JobState state = JobState::Queued;
    // False once a cancellation was requested or could no longer have any effect.
    bool cancellable = true;
    std::optional<double> progress;
    std::optional<JobResult> result;
    std::optional<JobError> error;

    bool finished() const noexcept
    {
        return state != JobState::Queued && state != JobState::Running;
    }
};

// `commands` edit the open project, on the message thread, as a single step named `label`. It is an edit of the person,
// or an automatic step if the job is automatic.
struct JobSuccess
{
    JobResult result;
    std::string label;
    std::vector<Command> commands;
};

struct JobCancelled
{
};

using JobOutcome = std::variant<JobSuccess, JobError, JobCancelled>;

// Handed to the job body. Valid only during that call and only on its thread.
class JobContext
{
  public:
    bool cancelRequested() const noexcept;

    // From 0 to 1. Never goes back, and steps below 1% are not announced.
    void setProgress(double fraction);

    // Call right before the first effect that cannot be removed. Returns false if a cancellation
    // came first: clean up and return JobCancelled. Afterwards, cancelling has no effect.
    bool enterFinalStage();

  private:
    friend class JobManager;
    struct Access;
    explicit JobContext(Access &access) : access_(access)
    {
    }
    Access &access_;
};

struct JobDefinition
{
    JobKind kind = JobKind::SelfTest;
    // Required to return commands. If the project is replaced, the job is asked to stop and fails
    // with SessionChanged, whatever it returns.
    bool editsProject = false;
    // Runs once, on a worker thread. Capture an immutable snapshot, never the CommandBus, and poll
    // cancelRequested(). What it returns is the real outcome: a success returned after a
    // cancellation request is still a success. An exception becomes InternalError.
    std::function<JobOutcome(JobContext &)> run;
    // Background jobs run on low-priority threads of their own, so that however heavy, they never hold the other jobs
    // back. The lengthy ones run one at a time in a thread of theirs, the urgent ones in Options::urgentWorkers
    // threads, and the rest one at a time in another.
    bool background = false;
    // Started by the app itself. Waits behind the jobs that someone asked for, and what it changes in the project is
    // never an undo step of its own.
    bool automatic = false;
    // For a background job that the music is about to need, so that it never waits for an analysis.
    bool urgent = false;
    // For a job that takes minutes, so that nothing else waits for it. It runs in the background too.
    bool lengthy = false;
    // For a lengthy job that may turn out to be short. Runs first, in the background, so it does not wait for the other
    // lengthy ones. What it returns ends the job. Without an answer, the same job goes back to waiting, now for `run`.
    std::function<std::optional<JobOutcome>(JobContext &)> tryFirst{};
    // For a job that loses nothing but time when it is stopped halfway. It gives way to one that cannot wait, and runs
    // again later, from the start and with the same id. Only once: from then on nothing stops it. See runFirst().
    bool canStartOver = false;
    // Runs on the message thread right before the commands edit the project, for a job whose edit depends on what the
    // project is like by then. May change them. With an error, the job fails and nothing is edited. Not called when
    // there are no commands or no project to edit.
    std::function<std::optional<JobError>(JobSuccess &)> beforeEdit{};
    // Set it when the id must be known before the job starts. Generated when empty.
    Id id{};
    std::optional<JobSubject> subject{};
};

// Runs long operations (ADR 0006) off the message thread and reports them back on it.
//
// Threading contract:
//   Every public method runs on the message thread and never on the audio thread (RNF-02). Only
//   job bodies run elsewhere. The destructor asks the bodies to stop and waits for them, without
//   announcing anything.
//
// Callback contract:
//   onChange may start, cancel and list jobs, but must not destroy the manager. Exceptions from it
//   are discarded, so one listener cannot hold back the other jobs.
class JobManager
{
  public:
    using StartResult = std::variant<Id, JobError>;
    // The id is of a job in progress that already does what was asked.
    using Preparation = std::variant<JobDefinition, JobError, Id>;

    struct Options
    {
        // Validates the parameters and takes the snapshot, before anything starts.
        std::function<Preparation(const JobRequest &, const CommandBus &)> prepare;
        std::function<void(const JobStatus &)> onChange;
        // Must schedule a call to pump() on the message thread and return without running it.
        // Called from any thread.
        std::function<void()> wake;
        // Threads for the jobs that are not in the background.
        std::size_t workers = 2;
        // Threads for the urgent jobs.
        std::size_t urgentWorkers = 2;
        std::size_t maxFinished = 50;
    };

    JobManager(CommandBus &bus, Options options);
    ~JobManager();

    JobManager(const JobManager &) = delete;
    JobManager &operator=(const JobManager &) = delete;

    // `automatic` is for what the app does by itself. See JobDefinition.
    StartResult start(const JobRequest &request, bool automatic = false);
    StartResult start(JobDefinition definition);

    // Puts those that are still waiting in this order. The first `needed` ones go ahead of everything in their queue,
    // and the others stay behind what someone asked for. A queue that has none of them is left as it is. The needed
    // ones do not even wait for a thread: when all the threads of their queue are busy, the job there that comes last
    // in `ids`, or is not in it, gives way if it can start over. Never one of the needed ones.
    void runFirst(const std::vector<Id> &ids, std::size_t needed = 0);

    // A request only. Returns false for an unknown id; a finished job stays as it is.
    bool cancel(const Id &id);

    // Active jobs and the most recently finished ones, in the order they were started.
    std::vector<JobStatus> list() const;
    std::uint64_t revision() const noexcept;

    void pump();

    // Call when an interactive transaction may have closed: results wait for it, so that an
    // import does not end up inside someone's drag.
    void transactionClosed();

    // Call right after the open project is swapped. The old bus is no longer used.
    void projectReplaced(CommandBus &bus);

  private:
    friend class JobContext;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

JobDefinition selfTestJob(const SelfTestJob &request);
} // namespace deejai
