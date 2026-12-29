#include "JobManager.h"
#include "ThreadPriority.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <exception>
#include <functional>
#include <iterator>
#include <list>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>

namespace deejai
{
namespace
{
// Cancelling and passing the point of no return race for the same step, so only one can win.
enum class Phase
{
    Open,
    StopRequested,
    Final,
};

struct Ticket
{
    std::atomic<Phase> phase{Phase::Open};
    // A job that cannot wait needs its thread. Not a cancellation: this one runs again later.
    std::atomic<bool> givesWay{false};

    bool advance(Phase next) noexcept
    {
        auto expected = Phase::Open;
        return phase.compare_exchange_strong(expected, next);
    }
    bool stopRequested() const noexcept
    {
        return phase.load() == Phase::StopRequested;
    }
    bool shouldStop() const noexcept
    {
        const auto now = phase.load();
        return now == Phase::StopRequested || (now == Phase::Open && givesWay.load());
    }
};

struct Started
{
};
struct WaitsAgain
{
};
struct FinalStage
{
};
using Content = std::variant<Started, WaitsAgain, double, FinalStage, JobOutcome>;
struct Message
{
    Id id;
    Content content;
};

// Each one has its own threads and its own queue.
enum class Lane
{
    Normal,
    Background,
    Urgent,
    Lengthy,
};

struct QueuedJob
{
    Id id;
    std::shared_ptr<Ticket> ticket;
    std::function<JobOutcome(JobContext &)> run;
    bool automatic = false;
    std::function<std::optional<JobOutcome>(JobContext &)> tryFirst;
    bool canStartOver = false;
    // The highest progress told so far, which stays when the job starts over.
    double announced = -1.0;
};

// What runFirst() asked for.
class Order
{
  public:
    Order(const std::vector<Id> &ids, std::size_t needed) : size_(ids.size()), needed_(std::min(needed, ids.size()))
    {
        for (std::size_t i = 0; i < ids.size(); ++i)
            places_.emplace(ids[i], i);
    }
    bool has(const Id &id) const
    {
        return places_.contains(id);
    }
    // The ones that are not in it come last.
    std::size_t placeOf(const Id &id) const
    {
        const auto it = places_.find(id);
        return it == places_.end() ? size_ : it->second;
    }
    bool isNeeded(const Id &id) const
    {
        return placeOf(id) < needed_;
    }
    void sort(std::deque<QueuedJob> &queue) const
    {
        const auto rank = [this](const QueuedJob &job) {
            if (isNeeded(job.id))
                return std::pair{0, placeOf(job.id)};
            // Between them, those that someone asked for stay in the order in which they came.
            return job.automatic ? std::pair{2, placeOf(job.id)} : std::pair{1, std::size_t(0)};
        };
        if (!std::ranges::is_sorted(queue, {}, rank))
            std::ranges::stable_sort(queue, {}, rank);
    }

  private:
    std::unordered_map<Id, std::size_t> places_;
    std::size_t size_, needed_;
};

struct RunningJob
{
    Id id;
    std::shared_ptr<Ticket> ticket;
    Lane lane = Lane::Normal;
    bool canStartOver = false;
};

struct Record
{
    JobStatus status;
    std::shared_ptr<Ticket> ticket;
    bool editsProject = false;
    bool automatic = false;
    bool projectGone = false;
    std::function<std::optional<JobError>(JobSuccess &)> beforeEdit;
};

struct Finished
{
    Id id;
    JobOutcome outcome;
};

// On Windows, what() may use the system code page, and the contract only carries UTF-8.
JobError unexpected(const std::exception &exception)
{
    std::string message = exception.what();
    std::replace_if(message.begin(), message.end(), [](char c) { return static_cast<unsigned char>(c) > 126; }, '?');
    return {ErrorCode::InternalError, "job", std::move(message)};
}

bool hasCommands(const JobOutcome &outcome)
{
    const auto *success = std::get_if<JobSuccess>(&outcome);
    return success != nullptr && !success->commands.empty();
}
} // namespace

struct JobManager::Impl
{
    CommandBus *bus;
    const Options options;

    // Message thread only.
    std::list<Record> records;
    std::vector<Finished> ready;
    std::uint64_t revision = 0;
    bool pumping = false;
    bool pumpAgain = false;

    // Shared with the workers, under the mutex.
    std::mutex mutex;
    std::condition_variable queueChanged;
    std::array<std::deque<QueuedJob>, 4> queues;
    // The latest one of each lane.
    std::array<std::shared_ptr<const Order>, 4> orders;
    std::vector<RunningJob> running;
    std::vector<Message> inbox;
    bool wakePending = false;
    bool closing = false;

    std::vector<std::thread> threads;

    Impl(CommandBus &project, Options o) : bus(&project), options(std::move(o))
    {
        try
        {
            for (std::size_t i = 0; i < threadsOf(Lane::Normal); ++i)
                threads.emplace_back([this] { work(Lane::Normal); });
            for (const auto lane : {Lane::Background, Lane::Urgent, Lane::Lengthy})
                for (std::size_t i = 0; i < threadsOf(lane); ++i)
                    threads.emplace_back([this, lane] {
                        lowerThreadPriority();
                        work(lane);
                    });
        }
        catch (...)
        {
            close();
            throw;
        }
    }

    ~Impl()
    {
        close();
    }

    void close()
    {
        {
            const std::lock_guard lock(mutex);
            closing = true;
            for (auto &queue : queues)
                queue.clear();
            for (auto &job : running)
                job.ticket->advance(Phase::StopRequested);
        }
        queueChanged.notify_all();
        for (auto &thread : threads)
            thread.join();
        threads.clear();
    }

    // Any thread.

    std::size_t threadsOf(Lane lane) const
    {
        if (lane == Lane::Normal)
            return std::max<std::size_t>(1, options.workers);
        return lane == Lane::Urgent ? std::max<std::size_t>(1, options.urgentWorkers) : 1;
    }

    void wake()
    {
        {
            const std::lock_guard lock(mutex);
            if (wakePending || closing)
                return;
            wakePending = true;
        }
        try
        {
            if (options.wake)
                options.wake();
        }
        catch (...)
        {
            // The message stays in the inbox, and the next one tries to wake again.
            const std::lock_guard lock(mutex);
            wakePending = false;
        }
    }

    void post(const Id &id, Content content)
    {
        {
            const std::lock_guard lock(mutex);
            inbox.push_back({id, std::move(content)});
        }
        wake();
    }

    // Worker threads.

    void work(Lane lane);

    // Under the mutex.
    std::deque<QueuedJob> &queueOf(Lane lane)
    {
        return queues[static_cast<std::size_t>(lane)];
    }

    // What someone asked for goes ahead of what the app started by itself. After a runFirst() that may be ahead of an
    // older request too, until the next runFirst(). Under the mutex.
    void enqueue(Lane lane, QueuedJob job)
    {
        auto &queue = queueOf(lane);
        const auto place = job.automatic ? queue.end() : std::ranges::find(queue, true, &QueuedJob::automatic);
        queue.insert(place, std::move(job));
    }

    // Under the mutex.
    void stopRunning(const QueuedJob &job)
    {
        std::erase_if(running, [&](const RunningJob &other) { return other.ticket == job.ticket; });
    }

    // The first job that waits gets a thread now, if it is one of the needed ones. Under the mutex.
    void makeWay(Lane lane, const Order &order)
    {
        const auto &queue = queueOf(lane);
        if (queue.empty() || !order.isNeeded(queue.front().id))
            return;
        std::size_t busy = 0;
        const RunningJob *last = nullptr;
        for (const auto &job : running)
        {
            if (job.lane != lane)
                continue;
            // Its thread is about to be free.
            if (job.ticket->shouldStop())
                return;
            ++busy;
            if (job.canStartOver && !order.isNeeded(job.id) &&
                (last == nullptr || order.placeOf(job.id) > order.placeOf(last->id)))
                last = &job;
        }
        if (busy >= threadsOf(lane) && last != nullptr)
            last->ticket->givesWay = true;
    }

    // False when someone cancelled it meanwhile. Whoever cancels from here on finds it in the queue.
    bool waitAgain(QueuedJob &job, Lane lane)
    {
        {
            const std::lock_guard lock(mutex);
            if (job.ticket->stopRequested())
                return false;
            stopRunning(job);
            inbox.push_back({job.id, WaitsAgain{}});
            if (!closing)
            {
                auto &queue = queueOf(lane);
                if (job.ticket->givesWay.exchange(false))
                {
                    // Only once, or a queue that never stops changing would never let it end.
                    job.canStartOver = false;
                    // Its thread may take another one before the next runFirst().
                    queue.push_front(std::move(job));
                    orders[static_cast<std::size_t>(lane)]->sort(queue);
                }
                else
                    enqueue(lane, std::move(job));
            }
        }
        wake();
        queueChanged.notify_all();
        return true;
    }

    // Message thread.

    Record *find(const Id &id)
    {
        const auto it =
            std::find_if(records.begin(), records.end(), [&](const Record &r) { return r.status.id == id; });
        return it == records.end() ? nullptr : &*it;
    }

    void announce(Record &record)
    {
        record.status.revision = ++revision;
        // The callback may start or finish other jobs, so it gets a copy.
        const auto status = record.status;
        try
        {
            if (options.onChange)
                options.onChange(status);
        }
        catch (...)
        {
        }
    }

    JobStatus conclude(const Record &record, JobOutcome &outcome) const
    {
        auto status = record.status;
        status.cancellable = false;
        const auto fail = [&](ErrorCode code, std::string message, std::string path = "job") {
            status.state = JobState::Failed;
            status.error = JobError{code, std::move(path), std::move(message)};
            return status;
        };
        if (record.projectGone)
            return fail(ErrorCode::SessionChanged, "The project was replaced while the job was running");
        if (auto *error = std::get_if<JobError>(&outcome))
            return fail(error->code, std::move(error->message), std::move(error->path));
        if (std::holds_alternative<JobCancelled>(outcome))
        {
            if (!record.ticket->stopRequested())
                return fail(ErrorCode::InternalError, "The job stopped without being asked to");
            status.state = JobState::Cancelled;
            return status;
        }
        auto &success = std::get<JobSuccess>(outcome);
        if (!success.commands.empty())
        {
            if (!record.editsProject)
                return fail(ErrorCode::InternalError, "The job returned commands without declaring it");
            try
            {
                if (auto error = record.beforeEdit ? record.beforeEdit(success) : std::nullopt)
                    return fail(error->code, std::move(error->message), std::move(error->path));
                const auto applied = record.automatic ? bus->executeAutomaticGroup(success.label, success.commands)
                                                      : bus->executeGroup(success.label, success.commands);
                if (applied.error)
                    return fail(applied.error->code, applied.error->message);
            }
            catch (const std::exception &e)
            {
                return fail(ErrorCode::InternalError, unexpected(e).message);
            }
            catch (...)
            {
                return fail(ErrorCode::InternalError, "Unknown error while changing the project");
            }
        }
        status.state = JobState::Done;
        status.progress = 1.0;
        status.result = std::move(success.result);
        return status;
    }

    void finish(const Id &id, JobOutcome outcome)
    {
        auto *record = find(id);
        if (record == nullptr || record->status.finished())
            return;
        record->status = conclude(*record, outcome);
        announce(*record);
        forgetOldest();
    }

    void forgetOldest()
    {
        auto finished =
            std::count_if(records.begin(), records.end(), [](const Record &r) { return r.status.finished(); });
        for (; std::cmp_greater(finished, options.maxFinished); --finished)
        {
            auto oldest = records.end();
            for (auto it = records.begin(); it != records.end(); ++it)
                if (it->status.finished() && (oldest == records.end() || it->status.revision < oldest->status.revision))
                    oldest = it;
            records.erase(oldest);
        }
    }

    // Whoever takes a job out of the queue is the only one allowed to finish it.
    bool takeFromQueue(const Id &id)
    {
        const std::lock_guard lock(mutex);
        return std::ranges::any_of(queues, [&](auto &queue) {
            return std::erase_if(queue, [&](const QueuedJob &job) { return job.id == id; }) > 0;
        });
    }

    void receive(Message message)
    {
        auto *record = find(message.id);
        if (record == nullptr || record->status.finished())
            return;
        if (auto *outcome = std::get_if<JobOutcome>(&message.content))
        {
            ready.push_back({message.id, std::move(*outcome)});
            return;
        }
        if (std::holds_alternative<Started>(message.content))
            record->status.state = JobState::Running;
        else if (std::holds_alternative<WaitsAgain>(message.content))
            record->status.state = JobState::Queued;
        else if (const auto *progress = std::get_if<double>(&message.content))
            record->status.progress = *progress;
        else
            record->status.cancellable = false;
        announce(*record);
    }

    void finishReady()
    {
        const auto waits = [this](const Finished &item) {
            const auto *record = find(item.id);
            return record != nullptr && !record->projectGone && hasCommands(item.outcome) &&
                   bus->hasActiveTransaction();
        };
        // A listener may close the drag or replace the project. What waits stays in `ready`, where
        // transactionClosed() can see it, and every pass starts over to keep the order.
        for (;;)
        {
            const auto next = std::find_if_not(ready.begin(), ready.end(), waits);
            if (next == ready.end())
                return;
            auto item = std::move(*next);
            ready.erase(next);
            finish(item.id, std::move(item.outcome));
        }
    }

    // Nothing can stop the job earlier any more.
    void stopOffering(Record &record)
    {
        if (!std::exchange(record.status.cancellable, false))
            return;
        announce(record);
    }
};

struct JobContext::Access
{
    JobManager::Impl &impl;
    const Id &id;
    Ticket &ticket;
    double &announced;
};

bool JobContext::cancelRequested() const noexcept
{
    return access_.ticket.shouldStop();
}

void JobContext::setProgress(double fraction)
{
    if (!std::isfinite(fraction))
        return;
    fraction = std::clamp(fraction, 0.0, 1.0);
    // At most about a hundred events per job, however often the body reports.
    const bool completes = fraction == 1.0 && access_.announced < 1.0;
    if (fraction < access_.announced + 0.01 && !completes)
        return;
    access_.announced = fraction;
    access_.impl.post(access_.id, fraction);
}

bool JobContext::enterFinalStage()
{
    if (access_.ticket.advance(Phase::Final))
        access_.impl.post(access_.id, FinalStage{});
    return !access_.ticket.stopRequested();
}

void JobManager::Impl::work(Lane lane)
{
    for (;;)
    {
        QueuedJob job;
        {
            std::unique_lock lock(mutex);
            auto &queue = queueOf(lane);
            queueChanged.wait(lock, [&] { return closing || !queue.empty(); });
            if (closing)
                return;
            job = std::move(queue.front());
            queue.pop_front();
            running.push_back({job.id, job.ticket, lane, job.canStartOver});
            // Here, so that the news come in the order in which the jobs left the queue.
            inbox.push_back({job.id, Started{}});
        }
        wake();
        std::optional<JobOutcome> outcome = JobCancelled{};
        try
        {
            JobContext::Access access{*this, job.id, *job.ticket, job.announced};
            JobContext context(access);
            if (!context.cancelRequested())
                outcome = job.tryFirst ? job.tryFirst(context) : job.run(context);
        }
        catch (const std::exception &e)
        {
            outcome = unexpected(e);
        }
        catch (...)
        {
            outcome = JobError{ErrorCode::InternalError, "job", "Unknown error"};
        }
        if (!outcome)
        {
            job.tryFirst = nullptr;
            if (waitAgain(job, Lane::Lengthy))
                continue;
            outcome = JobCancelled{};
        }
        if (std::holds_alternative<JobCancelled>(*outcome) && job.ticket->givesWay && waitAgain(job, lane))
            continue;
        // Release what the body captured here, not on the message thread.
        job.run = nullptr;
        job.tryFirst = nullptr;
        if (!std::holds_alternative<JobCancelled>(*outcome) && job.ticket->advance(Phase::Final))
            post(job.id, FinalStage{});
        {
            const std::lock_guard lock(mutex);
            stopRunning(job);
        }
        post(job.id, std::move(*outcome));
    }
}

JobManager::JobManager(CommandBus &bus, Options options) : impl_(std::make_unique<Impl>(bus, std::move(options)))
{
}

JobManager::~JobManager() = default;

JobManager::StartResult JobManager::start(const JobRequest &request, bool automatic)
{
    if (!impl_->options.prepare)
        return JobError{ErrorCode::JobUnavailable, "job.kind", "No job can be started here"};
    try
    {
        auto prepared = impl_->options.prepare(request, *impl_->bus);
        if (auto *error = std::get_if<JobError>(&prepared))
            return std::move(*error);
        if (auto *id = std::get_if<Id>(&prepared))
            return std::move(*id);
        auto definition = std::get<JobDefinition>(std::move(prepared));
        definition.automatic |= automatic;
        return start(std::move(definition));
    }
    catch (const std::exception &e)
    {
        return unexpected(e);
    }
    catch (...)
    {
        return JobError{ErrorCode::InternalError, "job", "Unknown error"};
    }
}

JobManager::StartResult JobManager::start(JobDefinition definition)
{
    if (!definition.run)
        return JobError{ErrorCode::InternalError, "job", "The job has no body"};
    Record record;
    record.status.id = definition.id.empty() ? generateId() : std::move(definition.id);
    record.status.kind = definition.kind;
    record.ticket = std::make_shared<Ticket>();
    record.status.subject = std::move(definition.subject);
    record.editsProject = definition.editsProject;
    record.automatic = definition.automatic;
    record.beforeEdit = std::move(definition.beforeEdit);
    const auto id = record.status.id;
    const auto ticket = record.ticket;
    impl_->records.push_back(std::move(record));
    {
        const std::lock_guard lock(impl_->mutex);
        const auto lane = definition.tryFirst      ? Lane::Background
                          : definition.lengthy     ? Lane::Lengthy
                          : !definition.background ? Lane::Normal
                          : definition.urgent      ? Lane::Urgent
                                                   : Lane::Background;
        impl_->enqueue(lane, {id, ticket, std::move(definition.run), definition.automatic,
                              std::move(definition.tryFirst), definition.canStartOver});
    }
    // One may wake a thread that does not take this kind of job.
    impl_->queueChanged.notify_all();
    impl_->announce(impl_->records.back());
    return id;
}

void JobManager::runFirst(const std::vector<Id> &ids, std::size_t needed)
{
    // Before the mutex, which the threads of the jobs wait for.
    const auto order = std::make_shared<const Order>(ids, needed);
    const std::lock_guard lock(impl_->mutex);
    for (const auto lane : {Lane::Normal, Lane::Background, Lane::Urgent, Lane::Lengthy})
    {
        auto &queue = impl_->queueOf(lane);
        // Another list may have put the jobs of this lane in order.
        if (std::ranges::none_of(queue, [&](const QueuedJob &job) { return order->has(job.id); }))
            continue;
        order->sort(queue);
        impl_->orders[static_cast<std::size_t>(lane)] = order;
        impl_->makeWay(lane, *order);
    }
}

bool JobManager::cancel(const Id &id)
{
    auto *record = impl_->find(id);
    if (record == nullptr)
        return false;
    if (record->status.finished() || !record->ticket->advance(Phase::StopRequested))
        return true;
    if (impl_->takeFromQueue(id))
    {
        impl_->finish(id, JobCancelled{});
        return true;
    }
    impl_->stopOffering(*record);
    return true;
}

std::vector<JobStatus> JobManager::list() const
{
    std::vector<JobStatus> result;
    result.reserve(impl_->records.size());
    for (const auto &record : impl_->records)
        result.push_back(record.status);
    return result;
}

std::uint64_t JobManager::revision() const noexcept
{
    return impl_->revision;
}

void JobManager::pump()
{
    // A listener may run a nested message loop. Starting over here would process messages out of
    // order, so the outer call does it.
    if (impl_->pumping)
    {
        impl_->pumpAgain = true;
        return;
    }
    const struct Pumping
    {
        bool &flag;
        explicit Pumping(bool &f) : flag(f)
        {
            flag = true;
        }
        ~Pumping()
        {
            flag = false;
        }
    } guard(impl_->pumping);
    do
    {
        impl_->pumpAgain = false;
        std::vector<Message> batch;
        {
            const std::lock_guard lock(impl_->mutex);
            batch.swap(impl_->inbox);
            impl_->wakePending = false;
        }
        for (auto &message : batch)
            impl_->receive(std::move(message));
        impl_->finishReady();
    } while (impl_->pumpAgain);
}

void JobManager::transactionClosed()
{
    if (!impl_->ready.empty())
        impl_->wake();
}

void JobManager::projectReplaced(CommandBus &bus)
{
    impl_->bus = &bus;
    std::vector<Id> affected;
    for (auto &record : impl_->records)
        if (record.editsProject && !record.status.finished())
        {
            record.projectGone = true;
            record.ticket->advance(Phase::StopRequested);
            affected.push_back(record.status.id);
        }
    for (const auto &id : affected)
    {
        if (impl_->takeFromQueue(id))
            impl_->finish(id, JobCancelled{});
        else if (auto *record = impl_->find(id); record != nullptr && !record->status.finished())
            impl_->stopOffering(*record);
    }
    transactionClosed();
}

JobDefinition selfTestJob(const SelfTestJob &request)
{
    JobDefinition definition;
    definition.kind = JobKind::SelfTest;
    definition.run = [request](JobContext &context) -> JobOutcome {
        for (int step = 0; step < request.steps; ++step)
        {
            if (context.cancelRequested())
                return JobCancelled{};
            std::this_thread::sleep_for(std::chrono::milliseconds(request.stepMs));
            context.setProgress(static_cast<double>(step + 1) / request.steps);
        }
        if (request.fail)
            return JobError{ErrorCode::InvalidValue, "job.fail", "The self-test job was asked to fail"};
        return JobSuccess{SelfTestResult{request.steps}, {}, {}};
    };
    return definition;
}
} // namespace deejai
